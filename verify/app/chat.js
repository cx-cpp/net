// Three people in the chat: two with Node's own WebSocket (HTTP/1.1), one over HTTP/2 with frames written here.
// usage: NODE_EXTRA_CA_CERTS=ca.pem node chat.js <port>; prints one JSON array [name, sent, got, ok] per check.
const http2 = require('http2'), crypto = require('crypto');
const port = process.argv[2], origin = `https://localhost:${port}`;
const report = (name, sent, got, ok) => console.log(JSON.stringify([name, sent, got, ok]));
const sleep = ms => new Promise(done => setTimeout(done, ms));
const until = async (test, ms = 5000) => { for (const end = Date.now() + ms; Date.now() < end; await sleep(10)) if (test()) return true; return false; };

function person(name) {
  const ws = new WebSocket(`wss://localhost:${port}/chat/${name}`, ['chat.v1']);
  const me = { name, ws, heard: [], closed: null, say: text => ws.send(text), leave: () => ws.close(1000) };
  ws.onmessage = e => me.heard.push(e.data);
  ws.onclose = e => me.closed = e.code;
  return new Promise((done, failed) => { ws.onopen = () => done(me); ws.onerror = e => failed(new Error(`${name}: ${e.message || 'cannot connect'}`)); });
}

function overHttp2(name) {
  const session = http2.connect(origin);
  const me = { name, heard: [] };
  return new Promise((done, failed) => {
    session.on('error', failed);
    session.once('remoteSettings', () => {
      const stream = session.request({ ':method': 'CONNECT', ':protocol': 'websocket', ':path': `/chat/${name}`, 'sec-websocket-version': '13', 'sec-websocket-protocol': 'chat.v1' }, { endStream: false });
      let data = Buffer.alloc(0);
      const send = (opcode, payload) => {
        const mask = crypto.randomBytes(4), n = payload.length;
        const head = n < 126 ? [0x80 | opcode, 0x80 | n] : [0x80 | opcode, 0xfe, n >> 8, n & 255];
        stream.write(Buffer.concat([Buffer.from(head), mask, Buffer.from(payload.map((b, i) => b ^ mask[i % 4]))]));
      };
      stream.on('data', piece => {
        data = Buffer.concat([data, piece]);
        while (data.length >= 2) {
          let n = data[1] & 127, at = 2;
          if (n === 126) { if (data.length < 4) break; n = data.readUInt16BE(2); at = 4; }
          if (data.length < at + n) break;
          if ((data[0] & 15) === 1) me.heard.push(data.subarray(at, at + n).toString());
          data = data.subarray(at + n);
        }
      });
      stream.on('response', headers => {
        me.say = text => send(1, Buffer.from(text));
        me.leave = () => { send(8, Buffer.from([3, 232])); stream.end(); setTimeout(() => session.close(), 200); };
        headers[':status'] === 200 ? done(me) : failed(new Error(`${name}: ${headers[':status']}`));
      });
    });
  });
}

async function main() {
  const alice = await person('alice'), bob = await person('bob'), carol = await overHttp2('carol');
  report('세 명 입장 (HTTP/1.1 둘, HTTP/2 하나)', 'wss /chat/<이름>, chat.v1', `alice: ${alice.ws.protocol}, 확장 [${alice.ws.extensions}]`, alice.ws.protocol === 'chat.v1');
  const all = [alice, bob, carol];
  report('입장 알림', '-', `alice가 들은 것: ${alice.heard.join(' / ')}`, await until(() => alice.heard.includes('carol joined')));
  for (const p of all) p.heard.length = 0;
  for (let i = 0; i < 200; i++) for (const p of all) p.say(`${i} ${'가나다 abc '.repeat(20)}`);
  const complete = await until(() => all.every(p => p.heard.length === 600), 15000);
  const ordered = all.every(p => all.every(from => p.heard.filter(m => m.startsWith(`${from.name}: `)).every((m, i) => m.startsWith(`${from.name}: ${i} `))));
  report('동시에 200개씩 보내기', '600개 메시지', `받은 수 ${all.map(p => p.heard.length).join(', ')}, 보낸 사람별 순서 ${ordered ? '맞음' : '틀림'}`, complete && ordered);
  bob.leave();
  report('한 명 퇴장', 'bob close', alice.heard.at(-1), await until(() => alice.heard.includes('bob left') && carol.heard.includes('bob left')));
  carol.leave();
  report('HTTP/2 사용자 퇴장', 'carol close', alice.heard.at(-1), await until(() => alice.heard.includes('carol left')));
  alice.leave();
  await sleep(200);
  process.exit(0);
}
setTimeout(() => { report('채팅', '', '30초 안에 끝나지 않음', false); process.exit(0); }, 30000);
main().catch(e => { report('채팅', '', e.message, false); process.exit(0); });
