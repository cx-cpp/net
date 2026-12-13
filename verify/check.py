#!/usr/bin/env python3
"""Starts itda_verify_server and checks it with curl and with the small peers below, printing what was sent and received.

usage: check.py [path to itda_verify_server] [--serve]
--serve leaves the server running afterwards, so that requests can be sent by hand.
"""
import base64, gzip, hashlib, json, os, shutil, socket, socketserver, ssl, subprocess, sys, tempfile, threading, time, urllib.parse, zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

args = [a for a in sys.argv[1:] if not a.startswith("--")]
binary = os.path.abspath(args[0] if args else "build/itda_verify_server")
PORT = 9300
results = []

def check(name, sent, got, ok):
    results.append(ok)
    mark = "통과" if ok else ("확인 불가" if ok is None else "실패")
    print(f"[{mark}] {name}\n    보냄: {sent}\n    받음: {got}")

def section(title):
    print(f"\n== {title}")

def run(*command, **kw):
    return subprocess.run(command, check=True, capture_output=True, **kw).stdout

# ---- certificates: a CA, two server certificates (one revoked), clients alice and bob (revoked), and a stranger

def make_certificates(d):
    def openssl(*a): run("openssl", *a, cwd=d)
    openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", "ca.key", "-out", "ca.pem", "-days", "2", "-subj", "/CN=verify-ca",
            "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign,cRLSign")
    open(f"{d}/ca.cnf", "w").write("[ca]\ndefault_ca=d\n[d]\ndatabase=index.txt\ncrlnumber=crlnumber\ndefault_md=sha256\ndefault_crl_days=2\n")
    open(f"{d}/index.txt", "w").close()
    open(f"{d}/crlnumber", "w").write("01\n")
    open(f"{d}/san.cnf", "w").write("subjectAltName=DNS:localhost,IP:127.0.0.1\n")
    for name, serial in (("server", "10"), ("revoked", "11"), ("alice", "12"), ("bob", "13")):
        openssl("req", "-newkey", "rsa:2048", "-nodes", "-keyout", f"{name}.key", "-out", f"{name}.csr", "-subj", f"/CN={name}")
        extra = ["-extfile", "san.cnf"] if name in ("server", "revoked") else []
        openssl("x509", "-req", "-in", f"{name}.csr", "-CA", "ca.pem", "-CAkey", "ca.key", "-set_serial", "0x" + serial, "-days", "2", "-out", f"{name}.pem", *extra)
    openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", "mallory.key", "-out", "mallory.pem", "-days", "2", "-subj", "/CN=mallory")
    openssl("ca", "-config", "ca.cnf", "-keyfile", "ca.key", "-cert", "ca.pem", "-valid", "server.pem")
    shutil.copy(f"{d}/server.pem", f"{d}/live.pem")
    shutil.copy(f"{d}/server.key", f"{d}/live.key")
    for name in ("bob", "revoked"):
        openssl("ca", "-config", "ca.cnf", "-keyfile", "ca.key", "-cert", "ca.pem", "-revoke", f"{name}.pem")
    openssl("ca", "-config", "ca.cnf", "-keyfile", "ca.key", "-cert", "ca.pem", "-gencrl", "-out", "ca.crl")
    for name in ("server", "revoked"):  # OCSP responses about the two server certificates, signed by the CA
        openssl("ocsp", "-index", "index.txt", "-CA", "ca.pem", "-rsigner", "ca.pem", "-rkey", "ca.key", "-issuer", "ca.pem", "-cert", f"{name}.pem", "-ndays", "2", "-respout", f"{name}.ocsp")

# ---- a WebSocket peer written from RFC 6455 and 7692, sharing no code with itda

def read_exact(sock, n):
    data = b""
    while len(data) < n:
        piece = sock.recv(n - len(data))
        if not piece: raise ConnectionError("closed")
        data += piece
    return data

def read_head(sock):
    data = b""
    while b"\r\n\r\n" not in data: data += read_exact(sock, 1)
    lines = data.decode().split("\r\n")
    return lines[0], {k.lower(): v.strip() for k, v in (l.split(":", 1) for l in lines[1:] if l)}

def read_frame(sock):
    first, second = read_exact(sock, 2)
    n = second & 0x7f
    if n >= 126: n = int.from_bytes(read_exact(sock, 2 if n == 126 else 8), "big")
    mask = read_exact(sock, 4) if second & 0x80 else None
    payload = read_exact(sock, n)
    if mask: payload = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
    return {"opcode": first & 0x0f, "compressed": bool(first & 0x40), "masked": mask is not None, "payload": payload}

def frame(opcode, payload, masked, compressed=False):
    n = len(payload)
    out = bytes([0x80 | (0x40 if compressed else 0) | opcode])
    flag = 0x80 if masked else 0
    out += bytes([flag | n]) if n < 126 else bytes([flag | 126]) + n.to_bytes(2, "big")
    if not masked: return out + payload
    mask = os.urandom(4)
    return out + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(payload))

def deflate(data):
    c = zlib.compressobj(wbits=-15)
    return (c.compress(data) + c.flush(zlib.Z_SYNC_FLUSH))[:-4]

def inflate(data):
    return zlib.decompressobj(wbits=-15).decompress(data + b"\0\0\xff\xff")

def accept_of(key):
    return base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()

seen = {}  # what the python WebSocket server got from itda's client

class WsPeer(socketserver.BaseRequestHandler):
    def handle(self):
        _, headers = read_head(self.request)
        seen.clear()
        seen["offer"] = headers.get("sec-websocket-extensions", "")
        seen["protocol"] = headers.get("sec-websocket-protocol", "")
        self.request.sendall(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                              f"Sec-WebSocket-Accept: {accept_of(headers['sec-websocket-key'])}\r\nSec-WebSocket-Protocol: chat\r\n"
                              "Sec-WebSocket-Extensions: permessage-deflate; server_no_context_takeover; client_no_context_takeover\r\n\r\n").encode())
        got = read_frame(self.request)
        seen.update(masked=got["masked"], compressed=got["compressed"], wire=len(got["payload"]))
        text = inflate(got["payload"]) if got["compressed"] else got["payload"]
        seen["size"] = len(text)
        self.request.sendall(frame(1, deflate(text), masked=False, compressed=True))
        try:
            while read_frame(self.request)["opcode"] != 8: pass
            self.request.sendall(frame(8, b"\x03\xe8", masked=False))
        except ConnectionError: pass

class HalfPeer(socketserver.BaseRequestHandler):
    def handle(self):
        data = b""
        while piece := self.request.recv(100): data += piece  # ends only when the other side stops sending
        self.request.sendall(b"got " + data.strip() + b" then end of stream")

class Origin(BaseHTTPRequestHandler):
    def do_GET(self):
        body, encoding = b"plain words " * 100, None
        if self.path == "/gzip": body, encoding = gzip.compress(body), "gzip"
        if self.path == "/bomb": body, encoding = gzip.compress(bytes(5 * 1024 * 1024)), "gzip"
        if self.path == "/big": body = b"b" * (2 * 1024 * 1024)
        seen_accept[self.path] = self.headers.get("accept-encoding", "")
        self.send_response(200)
        if encoding: self.send_header("Content-Encoding", encoding)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        try: self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError): pass
    def log_message(self, *a): pass

seen_accept = {}

def start(server):
    server.daemon_threads = True
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server.server_address[1]

# ---- curl

def curl(path, *options, port=PORT, scheme="http", host="127.0.0.1"):
    r = subprocess.run(["curl", "-sS", "-i", "--max-time", "5", *options, f"{scheme}://{host}:{port}{path}"], capture_output=True)
    if r.returncode: return None, {}, r.stderr.decode().strip()
    head, _, body = r.stdout.partition(b"\r\n\r\n")
    lines = head.decode().split("\r\n")
    headers = {k.lower(): v.strip() for k, v in (l.split(":", 1) for l in lines[1:] if ":" in l)}
    return int(lines[0].split()[1]), headers, body

def ask(path, **query):
    return curl(path + "?" + urllib.parse.urlencode(query))[2].decode(errors="replace")

def main():
    work = tempfile.mkdtemp(prefix="itda-verify-", dir=os.path.dirname(binary))
    certs, public = f"{work}/certs", f"{work}/public"
    os.makedirs(certs); os.makedirs(public)
    make_certificates(certs)
    content = "".join(f"{i:07d}\n" for i in range(130_000)).encode()  # 1 MiB of numbered lines
    with open(f"{public}/data.txt", "wb") as f:
        f.write(content); f.flush(); os.fsync(f.fileno())
    servers = []
    def restart():  # a fresh process has one thread, so that new ones can be seen
        if servers:
            servers[-1].terminate()
            servers[-1].wait()
        servers.append(subprocess.Popen([binary, str(PORT), certs, public], stdout=subprocess.PIPE, text=True))
        global ktls_built
        ktls_built = servers[-1].stdout.readline().strip() == "ktls yes"
        if "listening" not in servers[-1].stdout.readline(): sys.exit("the server did not start (ports 9300-9304 in use?)")
        return servers[-1]
    try:
        checks(restart, certs, public, content)
        restart()
        service_checks(restart, certs, content, work)
        if "--serve" in sys.argv: restart()
        failed, unknown = results.count(False), results.count(None)
        print(f"\n결과: {results.count(True)}개 통과, {failed}개 실패, {unknown}개 확인 불가")
        print("""
이 스크립트로 확인되지 않는 것:
  - 느린 DNS나 느린 디스크에서 루프가 멈추지 않는지 (작업이 다른 스레드에서 실행되는 것만 확인)
  - 실제 브라우저와의 WebSocket 압축·서브프로토콜
  - 부하·장시간 동작, 잘못된 입력 (퍼징과 soak에서 따로 확인)""")
        if "--serve" in sys.argv:
            print(f"""
서버를 켜 둡니다 (Ctrl+C로 종료). 이 VM 안에서:
  curl -i -H 'Range: bytes=0-7,16-23' http://127.0.0.1:{PORT}/static/data.txt
  curl -i --cacert {certs}/ca.pem --cert {certs}/alice.pem --key {certs}/alice.key https://localhost:{PORT + 1}/whoami
  curl 'http://127.0.0.1:{PORT}/get?url=http://127.0.0.1:{PORT}/hello'""")
            try: servers[-1].wait()
            except KeyboardInterrupt: pass
        return 1 if failed else 0
    finally:
        for server in servers[-1:]:
            server.terminate()
            server.wait()
        shutil.rmtree(work)

class ResumedPeer(BaseHTTPRequestHandler):
    def do_GET(self):
        body = f"reused={self.connection.session_reused}".encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)
    def log_message(self, *a): pass

def service_checks(restart, certs, content, work):
    section("경로, 쿠키, 미들웨어, CORS (상대: curl)")
    status, _, body = curl("/files/css/site.css")
    check("와일드카드 경로", "GET /files/css/site.css", f"{status} {body!r}", status == 200 and body == b"path=[css/site.css]\n")
    status, _, _ = curl("/files/../hello", "--path-as-is")
    check("와일드카드는 '..'을 받지 않음", "GET /files/../hello", status, status == 404)
    status, _, body = curl("/private/me")
    check("미들웨어가 막음", "GET /private/me (쿠키 없음)", f"{status} {body!r}", status == 401)
    jar = f"{work}/jar"
    status, h, _ = curl("/login", "-X", "POST", "-c", jar)
    cookie = h.get("set-cookie", "")
    check("로그인 쿠키", "POST /login", cookie, all(x in cookie for x in ("session=ok", "Path=/", "Max-Age=3600", "Secure", "HttpOnly", "SameSite=Lax")))
    status, _, body = curl("/private/me", "-b", "session=ok")
    check("쿠키가 있으면 통과", "Cookie: session=ok", f"{status} {body!r}", status == 200 and body == b"yours\n")
    status, _, body = curl("/address")
    check("클라이언트 주소", "GET /address", body.decode(), body == b"127.0.0.1")
    status, h, _ = curl("/private/me", "-X", "OPTIONS", "-H", "Origin: https://app.example", "-H", "Access-Control-Request-Method: DELETE")
    check("사전 요청은 로그인 없이 204", "OPTIONS /private/me", f"{status} {h.get('access-control-allow-origin')} {h.get('access-control-allow-methods')}",
          status == 204 and h.get("access-control-allow-origin") == "https://app.example" and "DELETE" in h.get("access-control-allow-methods", ""))
    status, h, _ = curl("/hello", "-H", "Origin: https://evil.example")
    check("다른 출처에는 허용 헤더 없음", "Origin: https://evil.example", h.get("access-control-allow-origin"), status == 200 and "access-control-allow-origin" not in h)

    section("비밀번호와 세션 (상대: curl, 파이썬 hashlib)")
    status, _, body = curl("/signup", "-d", "open sesame")
    line = body.decode()
    parts = line.split("$")
    pad = lambda t: base64.b64decode(t + "=" * (-len(t) % 4))
    again = hashlib.scrypt(b"open sesame", salt=pad(parts[3]), n=2 ** 14, r=8, p=5, dklen=32, maxmem=2 ** 26) if len(parts) == 5 else b""
    check("저장할 해시는 파이썬의 scrypt와 같음", "POST /signup 'open sesame'", line, parts[1:3] == ["scrypt", "ln=14,r=8,p=5"] and again == pad(parts[4]))
    started = time.time()
    status, _, body = curl("/enter", "-d", "open says me")
    check("틀린 비밀번호", "POST /enter", f"{status}, {(time.time() - started) * 1000:.0f} ms", status == 401)
    jar = f"{work}/sid"
    status, h, _ = curl("/enter", "-d", "open sesame", "-c", jar)
    cookie = h.get("set-cookie", "")
    check("맞으면 세션 쿠키", "POST /enter", cookie, status == 200 and cookie.startswith("sid=") and len(cookie.split(";")[0]) == 4 + 64 and "HttpOnly" in cookie)
    status, _, body = curl("/me", "-b", jar)
    check("쿠키로 누구인지 확인", "GET /me", f"{status} {body.decode()}", status == 200 and json.loads(body) == {"user": "kim"})
    status, _, _ = curl("/me", "-b", "sid=" + "0" * 64)
    check("지어낸 쿠키는 거절", "Cookie: sid=000...", status, status == 401)
    curl("/leave", "-X", "POST", "-b", jar)
    status, _, _ = curl("/me", "-b", jar)
    check("로그아웃 뒤에는 같은 쿠키가 안 통함", "POST /leave 뒤 GET /me", status, status == 401)

    section("요청 수 제한 (상대: curl)")
    codes = [curl("/limited") for _ in range(4)]
    check("분당 3번, 4번째는 429", "GET /limited 4번", f"{[c[0] for c in codes]}, Retry-After {codes[3][1].get('retry-after')}",
          [c[0] for c in codes] == [200, 200, 200, 429] and codes[3][1].get("retry-after") == "20")
    status, _, _ = curl("/hello")
    check("다른 경로는 제한하지 않음", "GET /hello", status, status == 200)

    section("파일 업로드 (상대: curl -F)")
    blob = os.urandom(3 * 1024 * 1024)
    with open(f"{work}/blob.bin", "wb") as f: f.write(blob)
    expected = f"title||5|{sum(b'hello')}\nfile|blob.bin|{len(blob)}|{sum(blob)}\n"
    for version in ("--http1.1", "--http2-prior-knowledge"):
        status, _, body = curl("/upload", version, "-F", "title=hello", "-F", f"file=@{work}/blob.bin")
        if status == 100: body = body.partition(b"\r\n\r\n")[2]
        check(f"multipart {version[2:]}", "title=hello, file=3 MiB", body.decode(errors="replace"), body.decode(errors="replace").endswith(expected))

    section("인증서 다시 읽기 (상대: 파이썬 ssl, openssl)")
    def shown():
        context = ssl.create_default_context(cafile=f"{certs}/ca.pem")
        with socket.create_connection(("127.0.0.1", PORT + 4), timeout=5) as raw, context.wrap_socket(raw, server_hostname="localhost") as s:
            return dict(x[0] for x in s.getpeercert()["subject"])["commonName"]
    before = shown()
    run("openssl", "req", "-newkey", "rsa:2048", "-nodes", "-keyout", "live.key", "-out", "live.csr", "-subj", "/CN=renewed", cwd=certs)
    run("openssl", "x509", "-req", "-in", "live.csr", "-CA", "ca.pem", "-CAkey", "ca.key", "-set_serial", "0x20", "-days", "2", "-out", "live.pem", "-extfile", "san.cnf", cwd=certs)
    unread = shown()
    said = ask("/reload")
    after = shown()
    check("reload 뒤 새 연결은 새 인증서", "live.pem 교체 후 reload()", f"{before} -> (교체만) {unread} -> ({said}) {after}", (before, unread, after) == ("server", "server", "renewed"))
    with open(f"{certs}/live.pem", "w") as f: f.write("broken")
    said = ask("/reload")
    check("읽지 못하면 이전 것 유지", "깨진 live.pem", f"{said[:60]} / {shown()}", said.startswith("error=") and shown() == "renewed")
    shutil.copy(f"{certs}/server.pem", f"{certs}/live.pem")
    shutil.copy(f"{certs}/server.key", f"{certs}/live.key")

    section("TLS 세션 재사용 (itda 클라이언트 -> 파이썬 서버)")
    peer = ThreadingHTTPServer(("127.0.0.1", 0), ResumedPeer)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(f"{certs}/server.pem", f"{certs}/server.key")
    peer.socket = context.wrap_socket(peer.socket, server_side=True)
    port = start(peer)
    got = [ask("/get", url=f"https://localhost:{port}/", ca=f"{certs}/ca.pem") for _ in range(2)]
    check("두 번째 접속은 세션 재사용", "같은 서버에 GET 두 번", " / ".join(g.split("start=")[-1] for g in got), "reused=False" in got[0] and "reused=True" in got[1])
    peer.shutdown()

    section("종료 (상대: curl, 소켓)")
    server = restart()
    idle = socket.create_connection(("127.0.0.1", PORT), timeout=5)
    answers = []
    slow = threading.Thread(target=lambda: answers.append(curl("/slow")))
    slow.start()
    time.sleep(0.15)
    started = time.time()
    curl("/drain")
    idle_closed = idle.recv(1) == b""
    check("요청 없는 연결은 바로 닫음", "접속만 하고 대기", f"{(time.time() - started) * 1000:.0f} ms 뒤 닫힘", idle_closed and time.time() - started < 0.3)
    status, _, _ = curl("/hello")
    check("새 연결은 거절", "GET /hello", "연결 거부" if status is None else status, status is None)
    slow.join()
    status, h, body = answers[0]
    check("처리 중인 요청은 끝까지", "GET /slow (500 ms) 도중 종료", f"{status} {body!r}, Connection: {h.get('connection')}", status == 200 and body == b"finished\n" and h.get("connection") == "close")
    said = server.stdout.readline().strip()
    check("모두 끝나면 반환", "shutdown(3s)", said, said == "shutdown complete")
    server.wait(timeout=5)

def h2_checks(certs):
    section("HTTP/2 클라이언트 (itda -> Node의 HTTP/2 서버)")
    node = subprocess.Popen(["node", os.path.join(os.path.dirname(os.path.abspath(__file__)), "h2_origin.js"), certs], stdout=subprocess.PIPE, text=True)
    try:
        plain, secure, sockets, old = node.stdout.readline().split()
        h2c, h2 = f"http://127.0.0.1:{plain}", f"https://localhost:{secure}"
        ca = f"{certs}/ca.pem"
        got = ask("/get", url=h2 + "/hello", http2=1, ca=ca)
        check("https: ALPN으로 HTTP/2", "get https://.../hello, http2", got, got == "status=200 bytes=13 start=hello GET abc")
        got = ask("/get", url=h2c + "/hello", http2=1)
        check("http: 처음부터 HTTP/2 (h2c)", "get http://.../hello, http2", got, got == "status=200 bytes=13 start=hello GET abc")
        got = ask("/get", url=h2c + "/echo", http2=1, send=1000000)
        check("1 MB 업로드 (서버 창 65535바이트)", "POST 1000000바이트", got, f"received 1000000 sum {1000000 * ord('u') % 65536}" in got)
        got = ask("/get", url=h2c + "/big", http2=1, max=4 * 1024 * 1024)
        check("3 MiB 내려받기", "get .../big, max 4 MiB", got[:40], got.startswith(f"status=200 bytes={3 * 1024 * 1024}"))
        got = ask("/get", url=h2c + "/big", http2=1)
        check("응답 크기 제한", "get .../big, max 1 MiB", got, "larger than max_response_body" in got)
        got = ask("/get", url=h2c + "/gzip", http2=1)
        check("HTTP/2 응답의 gzip 해제", "get .../gzip", got, got.startswith("status=200 bytes=1200"))
        got = ask("/get", url=h2c + "/never", http2=1, timeout=300)
        check("응답이 없으면 timeout", "get .../never, timeout 300 ms", got, got.startswith("error=") and "timed out" in got)
        got = ask("/burst", url=h2 + "/slow", n=20)
        ms = int(got.split("ms=")[1].split()[0])
        check("동시 요청 20개가 연결 하나를 함께 씀", "각각 300 ms 걸리는 요청 20개", got, got.count("[") == 1 and ms < 1500)
        ask("/burst", url=h2c + "/hello", n=0)  # leaves a connection to reuse
        got = ask("/burst", url=h2c + "/refused-once", n=0)
        check("거부된 요청(REFUSED_STREAM)은 다시 보냄", "쓰던 연결에서 서버가 첫 시도를 거부", got, "second time" in got and "error=" not in got)
        got = ask("/burst", url=h2c + "/goaway", n=3)
        check("GOAWAY 뒤에는 새 연결", "응답마다 GOAWAY를 보내는 서버에 4번", got, got.count("error=") == 0 and "requests=4" in got)
        got = curl("/seen", "--http2-prior-knowledge", port=int(plain))[2].decode()
        check("서버가 본 것", "Node 서버의 기록", got, "/never:8" in got and "/big:8" in got)

        section("HTTP/2 위의 WebSocket 클라이언트 (itda -> Node의 HTTP/2 서버)")
        for port, way, label in ((sockets, "h2", "extended CONNECT"), (old, "h1", "extended CONNECT를 끈 서버에는 HTTP/1.1로 다시 연결")):
            got = ask("/ws-client", url=f"wss://localhost:{port}/", http2=1, ca=ca)
            time.sleep(0.3)
            r = subprocess.run(["curl", "-sS", "--max-time", "5", "--cacert", ca, f"https://localhost:{port}/"], capture_output=True, text=True).stdout
            seen_by_node = json.loads(r or "[]")
            check(f"wss + http2: {label}", "connect_websocket, 5000바이트 왕복 후 닫기", f"{got}; Node 서버 기록 {seen_by_node}",
                  got == "protocol=chat echoed=yes" and seen_by_node[-2:] == [way, f"{way} closed"])
    finally:
        node.terminate()
        node.wait()

def ocsp_checks(certs):
    section("OCSP stapling: itda 서버 (상대: openssl s_client)")
    for port, name, expected in ((PORT + 1, "정상 인증서", "Cert Status: good"), (PORT + 2, "폐기된 인증서", "Cert Status: revoked")):
        r = subprocess.run(["openssl", "s_client", "-connect", f"127.0.0.1:{port}", "-status", "-CAfile", f"{certs}/ca.pem"], input="", capture_output=True, text=True, timeout=20)
        got = next((l.strip() for l in r.stdout.splitlines() if "Cert Status" in l), "응답 없음")
        check(f"{name}의 응답을 함께 보냄", f"s_client -status, 포트 {port}", got, expected in got)

    section("OCSP 확인: itda 클라이언트 -> openssl s_server")
    ca = f"{certs}/ca.pem"
    cases = (("good 응답", "server", "server.ocsp", "status=200", "status=200"), ("응답 없음", "server", None, "status=200", "no current OCSP response"),
             ("revoked 응답", "revoked", "revoked.ocsp", "revoked (OCSP)", "revoked (OCSP)"), ("다른 인증서에 관한 응답", "server", "revoked.ocsp", "status=200", "no current OCSP response"))
    for label, certificate, staple, plain, required in cases:
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            port = probe.getsockname()[1]
        command = ["openssl", "s_server", "-accept", f"127.0.0.1:{port}", "-cert", f"{certs}/{certificate}.pem", "-key", f"{certs}/{certificate}.key", "-www"]
        if staple: command += ["-status_file", f"{certs}/{staple}"]
        server = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        try:
            while "ACCEPT" not in server.stdout.readline():
                if server.poll() is not None: break
            url = f"https://localhost:{port}/"
            got = [ask("/get", url=url, ca=ca, **extra).split(" bytes=")[0] for extra in ({}, {"ocsp": 1})]
            check(label, "get (기본), get (require_ocsp)", " | ".join(got), plain in got[0] and required in got[1])
        finally:
            server.terminate()
            server.wait()

def kernel_sends():
    """How many connections have had the kernel encrypt their output, since boot; None without the tls module."""
    try:
        return sum(int(l.split()[1]) for l in open("/proc/net/tls_stat") if l.split()[0] in ("TlsTxSw", "TlsTxDevice"))
    except FileNotFoundError: return None

def ktls_checks(certs, public, content):
    section("kTLS: 커널 암호화와 TLS 위의 sendfile (상대: curl, 파이썬 TLS)")
    if not ktls_built or kernel_sends() is None:
        return check("kTLS", "OpenSSL 또는 커널이 지원하지 않음", "건너뜀 (커널은 modprobe tls)", None)
    url = dict(port=PORT + 3, scheme="https", host="localhost")
    for version, option in (("TLS 1.3", ["--tlsv1.3"]), ("TLS 1.2", ["--tls-max", "1.2"])):
        before = kernel_sends()
        status, _, body = curl("/static/data.txt", "--cacert", f"{certs}/ca.pem", "--http1.1", *option, **url)
        check(f"{version}: 커널이 암호화해서 파일 전송", "GET /static/data.txt", f"{status}, 원본과 {'같음' if body == content else '다름'}, /proc/net/tls_stat의 송신 {before} -> {kernel_sends()}",
              status == 200 and body == content and kernel_sends() > before)
    status, _, body = curl("/static/data.txt", "--cacert", f"{certs}/ca.pem", "--http1.1", "-H", "Range: bytes=100000-300007", **url)
    check("sendfile로 범위 요청", "Range: bytes=100000-300007", f"{status}, {len(body)}바이트", status == 206 and body == content[100000:300008])
    status, _, body = curl("/static/data.txt", "--cacert", f"{certs}/ca.pem", "--http2", **url)
    check("kTLS 연결의 HTTP/2", "GET (HTTP/2)", f"{status}, {len(body)}바이트", status == 200 and body == content)
    context = ssl.create_default_context(cafile=f"{certs}/ca.pem")
    with context.wrap_socket(socket.create_connection(("127.0.0.1", PORT + 3), timeout=5), server_hostname="localhost") as s:
        for _ in range(3):  # several requests on the connection
            s.sendall(b"GET /static/data.txt HTTP/1.1\r\nHost: x\r\n\r\n")
        got = b""
        while got.count(content[-64:]) < 3:
            piece = s.recv(65536)
            if not piece: break
            got += piece
    check("한 연결에서 파일 3번", "GET 3개를 이어 보냄", f"{len(got)}바이트", got.count(content) == 3)
    with open(f"{public}/huge.bin", "wb") as f:
        f.truncate(32 * 1024 * 1024)  # more than the socket buffers take
    try:
        for _ in range(3):
            # FIN first, then a close with data unread: the server's next write gets EPIPE, which would raise SIGPIPE.
            s = context.wrap_socket(socket.create_connection(("127.0.0.1", PORT + 3), timeout=5), server_hostname="localhost")
            s.sendall(b"GET /static/huge.bin HTTP/1.1\r\nHost: x\r\n\r\n")
            s.recv(100)
            s.shutdown(socket.SHUT_WR)
            time.sleep(0.1)
            s.close()
    except OSError:
        pass  # the server is gone; the next request says so
    time.sleep(0.3)
    status = curl("/hello", "--cacert", f"{certs}/ca.pem", **url)[0]
    check("전송 중에 끊겨도 서버가 살아 있음", "파일을 받다가 3번 강제 종료", f"다음 요청 {status or '실패 (서버가 죽었습니다)'}", status == 200)

def checks(restart, certs, public, content):
    server = restart()
    def threads():
        for line in open(f"/proc/{server.pid}/status"):
            if line.startswith("Threads:"): return int(line.split()[1])

    section("JSON과 구조체 변환 (상대: curl)")
    sent = '{"customer":"amy","lines":[{"item":"tea","count":2},{"item":"cake","count":1,"note":"no nuts"}]}'
    status, _, body = curl("/orders", "-d", sent)
    got = json.loads(body) if status == 200 else {}
    check("구조체로 받아 다시 JSON으로", sent, f"{status} {body.decode()}", got == {"order": json.loads(sent), "total": 3})
    for wrong, where in (('{"customer":"amy","lines":[{"item":"tea","count":"2"}]}', ".lines[0].count: expected a whole number"), ('{"lines":[]}', ".customer: is missing")):
        status, _, body = curl("/orders", "-d", wrong)
        check("맞지 않는 본문은 400과 위치", wrong, f"{status} {body.decode()}", status == 400 and where in body.decode())

    section("Unix 도메인 소켓 (상대: curl)")
    local = ("--unix-socket", f"{certs}/itda.sock")
    status, _, body = curl("/hello", *local)
    check("소켓 파일로 요청", "curl --unix-socket itda.sock /hello", f"{status} {body!r}", status == 200 and body == b"hello\n")
    status, _, body = curl("/static/data.txt", *local)
    check("파일 전송", "GET /static/data.txt", f"{status}, {len(body)}바이트, 원본과 {'같음' if body == content else '다름'}", status == 200 and body == content)
    status, _, body = curl("/get?" + urllib.parse.urlencode({"url": "http://localhost/hello", "unix": f"{certs}/itda.sock"}))
    check("itda 클라이언트 -> 소켓 파일", "http://localhost/hello, ClientOptions::unix_socket", body.decode(), b"status=200 bytes=6" in body)

    section("UDP (상대: 파이썬 소켓)")
    for family, address in ((socket.AF_INET, "127.0.0.1"), (socket.AF_INET6, "::1")):
        with socket.socket(family, socket.SOCK_DGRAM) as udp:
            udp.settimeout(3)
            sizes = (1, 0, 1200, 60000)
            right = 0
            for size in sizes:
                data = os.urandom(size)
                udp.sendto(data, (address, PORT))
                try: right += udp.recvfrom(70000)[0] == data
                except socket.timeout: pass
        check(f"데이터그램 되돌려 받기 ({address})", f"{', '.join(map(str, sizes))}바이트", f"{right}/{len(sizes)}개가 같음", right == len(sizes))

    section("파일 서빙: 범위 요청, Cache-Control (상대: curl)")
    before = threads()
    fd = os.open(f"{public}/data.txt", os.O_RDONLY)
    os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED)
    os.close(fd)
    status, h, body = curl("/static/data.txt")
    check("페이지 캐시에 없는 1 MiB 파일", "GET /static/data.txt (캐시에서 내린 뒤)", f"{status}, {len(body)}바이트, 원본과 {'같음' if body == content else '다름'}", status == 200 and body == content)
    after = threads()
    check("디스크 읽기를 다른 스레드에서 함", "서버 프로세스의 스레드 수 관찰", f"{before}개 -> {after}개", True if after > before else None)
    check("Cache-Control", "위와 같은 요청", f"Cache-Control: {h.get('cache-control')}", h.get("cache-control") == "max-age=60")
    status, h2, _ = curl("/static/data.txt", "-H", f"If-None-Match: {h.get('etag')}")
    check("304에도 Cache-Control", "If-None-Match: <받은 ETag>", f"{status}, Cache-Control: {h2.get('cache-control')}", status == 304 and h2.get("cache-control") == "max-age=60")
    status, h, body = curl("/static/data.txt", "-H", "Range: bytes=0-7")
    check("범위 하나", "Range: bytes=0-7", f"{status}, {h.get('content-range')}, {body!r}", status == 206 and body == content[:8])
    status, h, body = curl("/static/data.txt", "-H", "Range: bytes=0-7,800-807,-8")
    mark = b"--" + h.get("content-type", "=").split("=", 1)[1].encode()
    parts = [p.split(b"\r\n\r\n", 1)[1][:-2] for p in body.split(mark)[1:-1]]
    check("범위 여러 개", "Range: bytes=0-7,800-807,-8", f"{status}, {h.get('content-type', '').split(';')[0]}, 조각 {parts}", status == 206 and parts == [content[:8], content[800:808], content[-8:]])

    section("서버의 응답 압축 (상대: curl)")
    status, h, plain = curl("/report")
    check("요청하지 않으면 그대로", "GET /report", f"{len(plain)}바이트, Content-Encoding: {h.get('content-encoding')}, Vary: {h.get('vary')}",
          status == 200 and "content-encoding" not in h and h.get("vary") == "Accept-Encoding")
    status, h, packed = curl("/report", "-H", "Accept-Encoding: gzip")
    check("gzip으로 JSON 받기", "Accept-Encoding: gzip", f"{len(plain)} -> {len(packed)}바이트, Content-Length: {h.get('content-length')}",
          h.get("content-encoding") == "gzip" and gzip.decompress(packed) == plain and h.get("content-length") == str(len(packed)))
    for label, url, extra in (("HTTP/1.1", {}, ["--http1.1"]), ("HTTPS의 HTTP/2", dict(port=PORT + 1, scheme="https", host="localhost"), ["--cacert", f"{certs}/ca.pem", "--http2"])):
        status, h, body = curl("/static/data.txt", "--compressed", *extra, **url)
        check(f"1 MiB 텍스트 파일을 curl이 풀기, {label}", "curl --compressed /static/data.txt", f"{status}, Content-Encoding: {h.get('content-encoding')}, {len(body)}바이트, ETag: {h.get('etag')}",
              status == 200 and h.get("content-encoding") == "gzip" and body == content and h.get("etag", "").startswith("W/"))
        status, h2, _ = curl("/static/data.txt", "-H", "Accept-Encoding: gzip", "-H", f"If-None-Match: {h.get('etag')}", *extra, **url)
        check(f"받은 W/ ETag로 304, {label}", "If-None-Match: <받은 ETag>", f"{status}", status == 304)
        status, h, body = curl("/static/data.txt", "-H", "Accept-Encoding: gzip", "-H", "Range: bytes=0-4095", *extra, **url)
        check(f"범위 요청은 압축하지 않음, {label}", "Range: bytes=0-4095 + Accept-Encoding: gzip", f"{status}, Content-Encoding: {h.get('content-encoding')}, {len(body)}바이트",
              status == 206 and "content-encoding" not in h and body == content[:4096])
    status, h, body = curl("/hello", "-H", "Accept-Encoding: gzip")
    check("1 KiB보다 작으면 그대로", "GET /hello", f"{body!r}, Content-Encoding: {h.get('content-encoding')}", "content-encoding" not in h and body == b"hello\n")

    section("TLS: 선택적 클라이언트 인증서와 폐기 목록 (상대: curl)")
    tls = lambda *o, port=PORT + 1: curl("/whoami", "--cacert", f"{certs}/ca.pem", *o, port=port, scheme="https", host="localhost")
    who = lambda name: ("--cert", f"{certs}/{name}.pem", "--key", f"{certs}/{name}.key")
    status, _, body = tls()
    check("인증서 없는 클라이언트는 받음", "인증서 없이", f"{status} {body}", status == 200 and body == b"client=[]\n")
    status, _, body = tls(*who("alice"))
    check("올바른 인증서는 이름이 전달됨", "alice의 인증서", f"{status} {body}", status == 200 and body == b"client=[alice]\n")
    for name, why, alert in (("bob", "폐기된 인증서", "certificate revoked"), ("mallory", "다른 곳에서 발급한 인증서", "unknown ca")):
        status, _, body = tls(*who(name))
        check(f"{why}는 거부", f"{name}의 인증서", body, status is None and alert in body)

    ktls_checks(certs, public, content)

    ocsp_checks(certs)

    section("HTTP 클라이언트 (itda -> 파이썬 서버)")
    origin = start(ThreadingHTTPServer(("127.0.0.1", 0), Origin))
    base = f"http://127.0.0.1:{origin}"
    server = restart()
    before = threads()
    got = ask("/get", url=f"http://localhost:{origin}/plain")
    check("이름(localhost)으로 접속", "get http://localhost:.../plain", got[:40], got.startswith("status=200"))
    after = threads()
    check("이름 조회를 다른 스레드에서 함", "새로 띄운 서버의 스레드 수 관찰", f"{before}개 -> {after}개", before == 1 and after > before)
    got = ask("/get", url=base + "/gzip")
    check("gzip 응답을 풀어서 전달", f"서버에 간 Accept-Encoding: {seen_accept.get('/gzip')}", got, got.startswith("status=200 bytes=1200 start=plain words"))
    got = ask("/get", url=base + "/bomb")
    check("풀면 5 MiB인 gzip은 1 MiB 제한에 걸림", "get .../bomb", got, "larger than max_response_body" in got)
    got = ask("/get", url=base + "/big")
    check("2 MiB 응답은 기본 제한에 걸림", "get .../big", got, "larger than max_response_body" in got)
    got = ask("/get", url=base + "/big", max=3 * 1024 * 1024)
    check("제한을 3 MiB로 올리면 받음", "max_response_body = 3 MiB", got[:40], got.startswith(f"status=200 bytes={2 * 1024 * 1024}"))
    got = ask("/get", url=f"https://localhost:{PORT + 2}/hello", ca=f"{certs}/ca.pem")
    check("서버가 보낸 OCSP revoked만으로도 거부", "폐기된 서버 인증서, crl_file 없음", got, "revoked (OCSP)" in got)
    got = ask("/get", url=f"https://localhost:{PORT + 2}/hello", ca=f"{certs}/ca.pem", crl=f"{certs}/ca.crl")
    check("클라이언트 crl_file은 폐기된 서버를 거부", "같은 요청에 crl_file 추가", got, got.startswith("error="))

    if shutil.which("node"):
        h2_checks(certs)
        here = os.path.dirname(os.path.abspath(__file__))
        for label, origin, extra in (("h2c", f"http://127.0.0.1:{PORT}", []), ("HTTPS", f"https://localhost:{PORT + 1}", [f"{certs}/ca.pem"])):
            section(f"HTTP/2 위의 WebSocket, {label} (상대: Node의 HTTP/2 클라이언트)")
            lines = run("node", f"{here}/h2_websocket.js", origin, *extra, timeout=30).decode().splitlines()
            for line in lines:
                check(*json.loads(line))
    else:
        check("HTTP/2 클라이언트", "node 명령이 없음", "건너뜀", None)

    section("TCP: 쓰기만 닫기 (itda -> 파이썬 서버)")
    half = start(socketserver.ThreadingTCPServer(("127.0.0.1", 0), HalfPeer))
    got = ask("/half", port=half)
    check("shutdown_send 뒤에도 응답을 읽음", "'question' 전송 후 shutdown_send", got, got == "answer=got question then end of stream")

    section("WebSocket 서버 (상대: 파이썬으로 따로 짠 클라이언트)")
    def connect(extensions, protocol):
        s = socket.create_connection(("127.0.0.1", PORT), timeout=5)
        key = base64.b64encode(os.urandom(16)).decode()
        s.sendall((f"GET /ws HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: {key}\r\n"
                   f"Sec-WebSocket-Protocol: {protocol}\r\nSec-WebSocket-Extensions: {extensions}\r\n\r\n").encode())
        return s, read_head(s)[1]
    s, h = connect("permessage-deflate; client_max_window_bits", "other, chat")
    check("서브프로토콜 선택", "Sec-WebSocket-Protocol: other, chat", f"Sec-WebSocket-Protocol: {h.get('sec-websocket-protocol')}", h.get("sec-websocket-protocol") == "chat")
    check("압축 협상", "Sec-WebSocket-Extensions: permessage-deflate; client_max_window_bits", h.get("sec-websocket-extensions"), h.get("sec-websocket-extensions", "").startswith("permessage-deflate"))
    text = b"the same words again and again " * 200
    packed = deflate(text)
    s.sendall(frame(1, packed, masked=True, compressed=True))
    got = read_frame(s)
    same = got["compressed"] and inflate(got["payload"]) == text
    check("압축 메시지 왕복", f"{len(text)}바이트를 {len(packed)}바이트로 압축해 전송", f"opcode {got['opcode']}, 압축 {got['compressed']}, {len(got['payload'])}바이트, 풀면 원본과 {'같음' if same else '다름'}", same)
    s.close()
    s, _ = connect("permessage-deflate", "chat")
    s.sendall(frame(1, deflate(bytes(2 * 1024 * 1024)), masked=True, compressed=True))
    got = read_frame(s)
    check("풀면 2 MiB인 메시지는 끊음", "압축된 0 바이트 2 MiB", f"close {int.from_bytes(got['payload'][:2], 'big')}", got["opcode"] == 8 and got["payload"][:2] == b"\x03\xf1")
    s.close()

    section("WebSocket 클라이언트 (itda -> 파이썬 서버, itda 서버)")
    peer = start(socketserver.ThreadingTCPServer(("127.0.0.1", 0), WsPeer))
    got = ask("/ws-client", url=f"ws://127.0.0.1:{peer}/")
    check("연결하고 5000바이트 왕복", "connect_websocket, protocols={chat}", got, got == "protocol=chat echoed=yes")
    check("클라이언트가 보낸 프레임", "(파이썬 서버가 받은 것)", f"마스크 {seen.get('masked')}, 압축 {seen.get('compressed')}, {seen.get('size')}바이트가 {seen.get('wire')}바이트로, 제안: {seen.get('offer')}",
          seen.get("masked") is True and seen.get("compressed") is True and seen.get("size") == 5000)
    got = ask("/ws-client", url=f"wss://localhost:{PORT + 1}/ws", ca=f"{certs}/ca.pem")
    check("wss 연결", "connect_websocket wss://", got, got == "protocol=chat echoed=yes")

if __name__ == "__main__":
    sys.exit(main())
