// The sample app in a real browser (headless Chromium through Playwright): page, chat over WebSocket, upload, download, API.
// usage: node browser.js <port> [screenshot.png]; prints one JSON array [name, sent, got, ok] per check.
// Needs the playwright package where node finds it (NODE_PATH).
const { chromium } = require('playwright');
const crypto = require('crypto'), { execSync } = require('child_process');
const port = process.argv[2], shot = process.argv[3], origin = `https://localhost:${port}`;
const report = (name, sent, got, ok) => console.log(JSON.stringify([name, sent, got, ok]));
const connections = () => Number(execSync(`ss -Htn state established '( dport = :${port} )' | wc -l`).toString());

async function run(http2) {
  const label = http2 ? 'HTTP/2' : 'HTTP/1.1';
  const browser = await chromium.launch({ args: http2 ? [] : ['--disable-http2'] });
  const context = await browser.newContext({ ignoreHTTPSErrors: true }); // the certificate is made for the test
  const page = await context.newPage();
  const problems = [], handshakes = [];
  page.on('pageerror', e => problems.push(e.message));
  page.on('console', m => { if (m.type() === 'error' && !m.text().includes('favicon') && !m.text().includes('404')) problems.push(m.text()); });
  const devtools = await context.newCDPSession(page);
  await devtools.send('Network.enable');
  devtools.on('Network.webSocketHandshakeResponseReceived', e => handshakes.push(e.response.status));

  await page.goto(origin + '/');
  const protocol = await page.evaluate(() => performance.getEntriesByType('navigation')[0].nextHopProtocol);
  report(`${label}: 페이지 열기`, `Chromium ${browser.version()}`, `${await page.title()}, ${protocol}`, protocol === (http2 ? 'h2' : 'http/1.1'));

  await page.waitForFunction(() => ws.readyState === 1, null, { timeout: 5000 });
  const socket = await page.evaluate(() => [ws.protocol, ws.extensions]);
  report(`${label}: WebSocket 연결`, 'wss /chat/browser, chat.v1', `${socket[0]}, ${socket[1]}, 핸드셰이크 상태 ${handshakes}, 서버로의 TCP 연결 ${connections()}개`,
    socket[0] === 'chat.v1' && socket[1].startsWith('permessage-deflate') && (!http2 || connections() === 1));

  const other = await context.newPage();
  await other.goto(origin + '/');
  await other.waitForFunction(() => ws.readyState === 1, null, { timeout: 5000 });
  await page.fill('#say', '안녕하세요, 브라우저입니다');
  await page.press('#say', 'Enter');
  const heard = await other.waitForFunction(() => document.body.innerText.includes('browser: 안녕하세요, 브라우저입니다'), null, { timeout: 5000 }).then(() => true, () => false);
  report(`${label}: 입력창으로 보낸 말이 다른 탭에 보임`, '두 탭', heard ? '보임' : '안 보임', heard);

  const long = await page.evaluate(() => new Promise(done => {
    const text = '압축되는 긴 문장 '.repeat(20000);
    ws.addEventListener('message', function check(e) { if (e.data.length > 1000) { ws.removeEventListener('message', check); done([e.data === 'browser: ' + text, e.data.length]); } });
    ws.send(text);
  }));
  report(`${label}: 긴 메시지 (압축)`, '약 22만 자', `${long[1]}자, 내용 ${long[0] ? '같음' : '다름'}`, long[0]);

  const data = crypto.randomBytes(5 << 20), name = `browser-${http2 ? 2 : 1}.bin`;
  await page.setInputFiles('#file', { name, mimeType: 'application/octet-stream', buffer: data });
  const uploaded = await page.waitForFunction(n => [...document.querySelectorAll('li')].map(l => l.textContent).find(t => t.startsWith('{') && t.includes(n)), name, { timeout: 15000 }).then(h => h.jsonValue(), () => 'no reply');
  report(`${label}: 파일 선택해서 업로드`, '5 MiB', uploaded, uploaded.includes(`"size":${data.length}`));
  const got = await page.evaluate(async n => {
    const bytes = await (await fetch('/download/' + n)).arrayBuffer();
    return [...new Uint8Array(await crypto.subtle.digest('SHA-256', bytes))].map(b => b.toString(16).padStart(2, '0')).join('');
  }, name);
  const same = got === crypto.createHash('sha256').update(data).digest('hex');
  report(`${label}: 내려받기`, `fetch /download/${name}`, same ? 'sha256 같음' : 'sha256 다름', same);

  const notes = await page.evaluate(async () => {
    const made = await (await fetch('/api/notes', { method: 'POST', body: JSON.stringify({ text: '브라우저 메모' }) })).json();
    const list = await (await fetch('/api/notes')).json();
    const gone = (await fetch(`/api/notes/${made.id}`, { method: 'DELETE' })).status;
    return [list.some(n => n.id === made.id && n.text === '브라우저 메모'), gone];
  });
  report(`${label}: 메모 API`, 'fetch POST, GET, DELETE', `목록에 ${notes[0] ? '있음' : '없음'}, 삭제 ${notes[1]}`, notes[0] && notes[1] === 204);

  if (shot && http2) await page.screenshot({ path: shot });
  await other.close();
  const left = await page.waitForFunction(() => document.body.innerText.includes('browser left'), null, { timeout: 5000 }).then(() => true, () => false);
  report(`${label}: 탭을 닫으면 퇴장 알림`, '다른 탭 닫기', left ? '"browser left" 받음' : '알림 없음', left);
  report(`${label}: 브라우저 콘솔 오류`, '-', problems.join(' | ') || '없음', problems.length === 0);
  await browser.close();
}

(async () => {
  for (const http2 of [true, false]) await run(http2).catch(e => report(http2 ? 'HTTP/2' : 'HTTP/1.1', '', e.message.slice(0, 300), false));
})();
