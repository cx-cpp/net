// WebSockets over HTTP/2 (RFC 8441) against itda, with Node's HTTP/2 client and frames written here.
// usage: node h2_websocket.js <origin> [ca file]; prints one JSON array [name, sent, got, ok] per check.
const http2 = require('http2'), fs = require('fs'), zlib = require('zlib'), crypto = require('crypto');
const [origin, ca] = process.argv.slice(2);
const report = (name, sent, got, ok) => console.log(JSON.stringify([name, sent, got, ok]));

function frame(opcode, payload, compressed = false) {
  const n = payload.length, mask = crypto.randomBytes(4);
  const head = n < 126 ? [0x80 | (compressed ? 0x40 : 0) | opcode, 0x80 | n]
    : n < 65536 ? [0x80 | (compressed ? 0x40 : 0) | opcode, 0x80 | 126, n >> 8, n & 255]
    : [0x80 | (compressed ? 0x40 : 0) | opcode, 0x80 | 127, 0, 0, 0, 0, (n >>> 24) & 255, (n >> 16) & 255, (n >> 8) & 255, n & 255];
  return Buffer.concat([Buffer.from(head), mask, Buffer.from(payload.map((b, i) => b ^ mask[i % 4]))]);
}
const deflate = data => zlib.deflateRawSync(data, { finishFlush: zlib.constants.Z_SYNC_FLUSH }).subarray(0, -4);
const inflate = data => zlib.inflateRawSync(Buffer.concat([data, Buffer.from([0, 0, 255, 255])]), { finishFlush: zlib.constants.Z_SYNC_FLUSH });

// Opens a stream and collects the server's frames.
function open(session, headers) {
  const stream = session.request({ ':method': 'CONNECT', ':protocol': 'websocket', ':path': '/ws', 'sec-websocket-version': '13', ...headers }, { endStream: false });
  let data = Buffer.alloc(0), waiting = null, ended = false;
  const frames = [];
  const hand = () => { if (waiting && (frames.length || ended)) { const w = waiting; waiting = null; w(frames.shift()); } };
  stream.on('data', piece => {
    data = Buffer.concat([data, piece]);
    while (data.length >= 2) {
      let n = data[1] & 127, at = 2;
      if (n === 126) { if (data.length < 4) break; n = data.readUInt16BE(2); at = 4; }
      else if (n === 127) { if (data.length < 10) break; n = Number(data.readBigUInt64BE(2)); at = 10; }
      if (data.length < at + n) break;
      frames.push({ opcode: data[0] & 15, compressed: !!(data[0] & 64), masked: !!(data[1] & 128), payload: data.subarray(at, at + n) });
      data = data.subarray(at + n);
    }
    hand();
  });
  stream.on('end', () => { ended = true; hand(); });
  stream.on('error', () => { ended = true; hand(); });
  const answer = new Promise(done => { stream.on('response', done); stream.on('close', () => done({ ':status': `reset ${stream.rstCode}` })); });
  return { stream, answer, next: () => new Promise(done => { waiting = done; hand(); }) };
}

const get = (session, path) => new Promise(done => {
  const stream = session.request({ ':path': path });
  let body = '';
  stream.on('data', d => body += d);
  stream.on('end', () => done(body));
});

async function main() {
  const session = http2.connect(origin, ca ? { ca: fs.readFileSync(ca) } : {});
  session.on('error', e => { report('HTTP/2 연결', origin, e.message, false); process.exit(0); });
  const settings = await new Promise(done => session.once('remoteSettings', done));
  report('서버가 WebSocket 터널을 알림', 'HTTP/2 연결', `enableConnectProtocol=${settings.enableConnectProtocol}`, settings.enableConnectProtocol === true);

  const ws = open(session, { 'sec-websocket-protocol': 'other, chat', 'sec-websocket-extensions': 'permessage-deflate' });
  const reply = await ws.answer;
  report('CONNECT로 열기 (서브프로토콜, 압축 협상)', ':protocol=websocket, other, chat', `${reply[':status']}, ${reply['sec-websocket-protocol']}, ${reply['sec-websocket-extensions']}`,
    reply[':status'] === 200 && reply['sec-websocket-protocol'] === 'chat' && /^permessage-deflate/.test(reply['sec-websocket-extensions'] || ''));

  const small = Buffer.from('hello over h2');
  ws.stream.write(frame(1, small));
  let got = await ws.next();
  report('메시지 왕복', "'hello over h2'", `${got && got.payload}`, got && !got.masked && got.payload.equals(small));

  // Larger than the stream window of both sides, so that they have to be opened again on the way.
  const big = crypto.randomBytes(900 * 1024);
  ws.stream.write(frame(2, big));
  got = await ws.next();
  const back = got && (got.compressed ? inflate(got.payload) : got.payload);
  report('900 KiB 바이너리 왕복 (창 갱신)', `${big.length}바이트`, `${back ? back.length : 0}바이트, 내용 ${back && back.equals(big) ? '같음' : '다름'}`, !!back && back.equals(big));
  for (let i = 0; i < 3; i++) {
    ws.stream.write(frame(1, deflate(Buffer.from('abc '.repeat(5000))), true));
    got = await ws.next();
  }
  report('압축 메시지 왕복', '20000바이트를 압축해 3번', got ? `압축 ${got.compressed}, ${got.payload.length}바이트` : '없음', !!got && got.compressed && inflate(got.payload).toString() === 'abc '.repeat(5000));

  const second = open(session, {});
  await second.answer;
  second.stream.write(frame(1, Buffer.from('second')));
  const [other, page] = await Promise.all([second.next(), get(session, '/hello')]);
  report('한 연결에서 WebSocket 두 개와 일반 요청', 'WebSocket 2개 + GET /hello', `'${other && other.payload}', '${page.trim()}'`, !!other && other.payload.toString() === 'second' && page === 'hello\n');

  ws.stream.write(frame(9, Buffer.from('are you there')));
  got = await ws.next();
  report('ping에 pong', 'ping', got ? `opcode ${got.opcode}, ${got.payload}` : '없음', !!got && got.opcode === 10);

  ws.stream.write(frame(8, Buffer.from([0x0f, 0xa1])));
  got = await ws.next();
  const after = await ws.next();
  report('종료 절차', 'close 4001', got ? `close ${got.payload.readUInt16BE(0)}, 그 뒤 ${after ? '프레임' : 'END_STREAM'}` : '없음', !!got && got.opcode === 8 && got.payload.readUInt16BE(0) === 4001 && !after);
  ws.stream.end();

  second.stream.close(http2.constants.NGHTTP2_CANCEL); // gone without a word
  await new Promise(done => setTimeout(done, 100));
  report('스트림을 끊어도 연결은 유지', '두 번째 WebSocket을 RST_STREAM', (await get(session, '/hello')).trim(), (await get(session, '/hello')) === 'hello\n');

  for (const [name, headers, status] of [['WebSocket이 아닌 경로', { ':path': '/hello' }, 404], ['허용하지 않은 Origin', { origin: 'http://elsewhere.example' }, 403], ['버전이 다름', { 'sec-websocket-version': '8' }, 400]]) {
    const refused = open(session, headers);
    const answer = await refused.answer;
    refused.stream.resume();
    report(`${name}은 거절`, JSON.stringify(headers), `${answer[':status']}`, answer[':status'] === status);
  }
  session.close();
  process.exit(0);
}
setTimeout(() => { report('제한 시간', '', '10초 안에 끝나지 않음', false); process.exit(0); }, 10000);
main().catch(e => { report('검사 중 예외', '', e.message, false); process.exit(0); });
