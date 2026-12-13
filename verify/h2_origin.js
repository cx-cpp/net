// The HTTP/2 server that itda's client is checked against: Node's own, h2c on one port and TLS on another.
// Two more TLS ports echo WebSockets: one over HTTP/2 (extended CONNECT), one that takes them over HTTP/1.1 only.
// usage: node h2_origin.js <certificate dir>; prints the four ports.
const http2 = require('http2'), fs = require('fs'), zlib = require('zlib'), crypto = require('crypto');
const dir = process.argv[2];
let sessions = 0, resets = [], refused = false;

function serve(stream, headers) {
  const path = headers[':path'], session = stream.session.id;
  const reply = (body, extra = {}) => { stream.respond({ ':status': 200, 'x-session': String(session), ...extra }); stream.end(body); };
  stream.on('error', () => {});
  stream.on('close', () => { if (stream.rstCode) resets.push(`${path}:${stream.rstCode}`); });
  if (path === '/hello') reply(`hello ${headers[':method']} ${headers['x-token'] || '-'}`);
  else if (path === '/echo') {
    let size = 0, sum = 0;
    stream.on('data', d => { size += d.length; for (const b of d) sum = (sum + b) % 65536; });
    stream.on('end', () => reply(`received ${size} sum ${sum}`));
  } else if (path === '/big') reply(Buffer.alloc(3 * 1024 * 1024, 'b'));
  else if (path === '/gzip') reply(zlib.gzipSync('plain words '.repeat(100)), { 'content-encoding': 'gzip' });
  else if (path === '/slow') setTimeout(() => reply('slow'), 300);
  else if (path === '/never') {}
  else if (path === '/refused-once') {
    if (!refused) { refused = true; stream.close(http2.constants.NGHTTP2_REFUSED_STREAM); } else reply('second time');
  } else if (path === '/goaway') { reply('last one'); stream.session.goaway(); }
  else if (path === '/seen') reply(JSON.stringify({ sessions, resets }));
  else { stream.respond({ ':status': 404 }); stream.end(); }
}

const listen = server => new Promise(done => {
  server.on('session', s => { s.id = ++sessions; s.on('error', () => {}); });
  if (!server.listenerCount('stream')) server.on('stream', serve);
  server.listen(0, '127.0.0.1', () => done(server.address().port));
});
const ws = []; // what the WebSocket servers saw

// Sends every data frame back (unmasked, as a server does) and answers close.
function echoFrames(socket, note) {
  let data = Buffer.alloc(0);
  socket.on('error', () => {});
  socket.on('data', piece => {
    data = Buffer.concat([data, piece]);
    while (data.length >= 2) {
      let n = data[1] & 127, at = 2;
      if (n === 126) { if (data.length < 4) break; n = data.readUInt16BE(2); at = 4; }
      else if (n === 127) { if (data.length < 10) break; n = Number(data.readBigUInt64BE(2)); at = 10; }
      if (data.length < at + 4 + n) break;
      const mask = data.subarray(at, at + 4), payload = Buffer.from(data.subarray(at + 4, at + 4 + n).map((b, i) => b ^ mask[i % 4]));
      const opcode = data[0] & 15;
      data = data.subarray(at + 4 + n);
      const head = n < 126 ? Buffer.from([0x80 | opcode, n]) : n < 65536 ? Buffer.from([0x80 | opcode, 126, n >> 8, n & 255]) : Buffer.from([0x80 | opcode, 127, 0, 0, 0, 0, n >>> 24, (n >> 16) & 255, (n >> 8) & 255, n & 255]);
      socket.write(Buffer.concat([head, payload]));
      if (opcode === 8) { note('closed'); socket.end(); }
    }
  });
}

const certificate = { key: fs.readFileSync(`${dir}/server.key`), cert: fs.readFileSync(`${dir}/server.pem`) };
function webSocketServer(overHttp2) {
  const server = http2.createSecureServer({ ...certificate, allowHTTP1: true, settings: { enableConnectProtocol: overHttp2 } });
  server.on('stream', (stream, headers) => {
    stream.on('error', () => {});
    if (headers[':method'] === 'GET') { stream.respond({ ':status': 200 }); return stream.end(JSON.stringify(ws)); } // the log
    if (headers[':method'] !== 'CONNECT' || headers[':protocol'] !== 'websocket') { stream.respond({ ':status': 404 }); return stream.end(); }
    stream.respond({ ':status': 200, 'sec-websocket-protocol': 'chat' });
    echoFrames(stream, what => ws.push(`h2 ${what}`));
    ws.push('h2');
  });
  server.on('upgrade', (request, socket) => {
    const accept = crypto.createHash('sha1').update(request.headers['sec-websocket-key'] + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').digest('base64');
    socket.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\nSec-WebSocket-Protocol: chat\r\n\r\n`);
    echoFrames(socket, what => ws.push(`h1 ${what}`));
    ws.push('h1');
  });
  return server;
}
const settings = { maxConcurrentStreams: 20, initialWindowSize: 65535 };
Promise.all([
  listen(http2.createServer({ settings })),
  listen(http2.createSecureServer({ settings, ...certificate })),
  listen(webSocketServer(true)),
  listen(webSocketServer(false)),
]).then(ports => console.log(ports.join(' ')));
