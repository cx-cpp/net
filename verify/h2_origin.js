// The HTTP/2 server that itda's client is checked against: Node's own, h2c on one port and TLS on another.
// usage: node h2_origin.js <certificate dir>; prints the two ports.
const http2 = require('http2'), fs = require('fs'), zlib = require('zlib');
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
  server.on('stream', serve);
  server.listen(0, '127.0.0.1', () => done(server.address().port));
});
const settings = { maxConcurrentStreams: 20, initialWindowSize: 65535 };
Promise.all([
  listen(http2.createServer({ settings })),
  listen(http2.createSecureServer({ settings, key: fs.readFileSync(`${dir}/server.key`), cert: fs.readFileSync(`${dir}/server.pem`) })),
]).then(ports => console.log(ports.join(' ')));
