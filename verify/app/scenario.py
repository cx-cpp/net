#!/usr/bin/env python3
"""Starts itda_verify_app and uses it the way people would, printing what was done and what came back.

usage: scenario.py [path to itda_verify_app] [--soak MINUTES | --browser [SCREENSHOT.png]]

--browser uses a real headless Chromium instead (browser.js; NODE_PATH has to reach the playwright package).
"""
import concurrent.futures, hashlib, http.client, json, os, shutil, socket, ssl, subprocess, sys, tempfile, time

here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(here))
from check import check, make_certificates, results, run, section  # noqa: E402

args = sys.argv[1:]
minutes = float(args[args.index("--soak") + 1]) if "--soak" in args else 0
binary = os.path.abspath(args[0] if args and not args[0].startswith("--") else "build/itda_verify_app")
PORT = 9400

class Service:
    def __init__(self, work):
        self.certs, self.files = f"{work}/certs", f"{work}/files"
        os.makedirs(self.certs); os.makedirs(self.files)
        make_certificates(self.certs)
        self.ca = f"{self.certs}/ca.pem"
        self.context = ssl.create_default_context(cafile=self.ca)
        self.process = subprocess.Popen([binary, str(PORT), self.certs, self.files], stdout=subprocess.PIPE, text=True)
        if "listening" not in self.process.stdout.readline(): sys.exit("the service did not start (port 9400 in use?)")

    def curl(self, path, *options):
        r = subprocess.run(["curl", "-sS", "--max-time", "60", "--cacert", self.ca, "-w", "\n%{http_code} %{http_version}", *options, f"https://localhost:{PORT}{path}"], capture_output=True)
        body, _, last = r.stdout.rpartition(b"\n")
        status, version = last.decode().split()
        return (int(status) if r.returncode == 0 else None), version, body

    def tls(self):
        return self.context.wrap_socket(socket.create_connection(("127.0.0.1", PORT), timeout=30), server_hostname="localhost")

    def usage(self):
        memory = next(int(l.split()[1]) for l in open(f"/proc/{self.process.pid}/status") if l.startswith("VmRSS:"))
        return memory // 1024, len(os.listdir(f"/proc/{self.process.pid}/fd"))

def chat(service):
    r = subprocess.run(["node", f"{here}/chat.js", str(PORT)], env={**os.environ, "NODE_EXTRA_CA_CERTS": service.ca}, capture_output=True, text=True, timeout=60)
    for line in r.stdout.splitlines():
        check(*json.loads(line))
    if r.returncode or not r.stdout: check("채팅", "node chat.js", r.stderr[-300:], False)

def files(service, work, size):
    data = os.urandom(size)
    open(f"{work}/up.bin", "wb").write(data)
    digest = hashlib.sha256(data).hexdigest()[:16]
    for option in ("--http2", "--http1.1"):
        status, version, body = service.curl(f"/files/data{option[6]}.bin", option, "--data-binary", f"@{work}/up.bin", "-H", "Content-Type: application/octet-stream")
        check(f"{size >> 20} MiB 업로드 (HTTP/{version})", "POST /files/<이름>", f"{status} {body.decode()}", status == 201 and f'"size":{size}' in body.decode())
        status, version, body = service.curl(f"/download/data{option[6]}.bin", option)
        check(f"다시 내려받기 (HTTP/{version})", "GET /download/<이름>", f"{status}, sha256 {hashlib.sha256(body).hexdigest()[:16]} (원본 {digest})", status == 200 and body == data)
    partial = f"{work}/resume.bin"
    open(partial, "wb").write(data[:size // 3])
    r = subprocess.run(["curl", "-sS", "--cacert", service.ca, "-C", "-", "-o", partial, "-w", "%{http_code}", f"https://localhost:{PORT}/download/data2.bin"], capture_output=True, text=True)
    check("끊긴 내려받기 이어받기", f"curl -C - ({size // 3}바이트부터)", f"{r.stdout}, 합친 파일이 원본과 {'같음' if open(partial, 'rb').read() == data else '다름'}", r.stdout == "206" and open(partial, "rb").read() == data)

def leftovers(service):
    return [f for f in os.listdir(service.files) if f.endswith(".part")]

def bad_uploads(service, slow):
    for name in ("..%2Fescape", ".hidden"):
        status, _, _ = service.curl(f"/files/{name}", "--path-as-is", "-d", "x")
        check(f"위험한 파일 이름 거절 ({name})", f"POST /files/{name}", f"{status}", status in (400, 404))
    s = service.tls()
    s.sendall(b"POST /files/cut.bin HTTP/1.1\r\nHost: x\r\nContent-Length: 1000000\r\n\r\n" + b"x" * 5000)
    time.sleep(0.2)
    s.close()
    time.sleep(0.5)
    check("업로드 도중에 끊기", "1 MB 중 5000바이트만 보내고 종료", f"남은 .part 파일 {leftovers(service)}, 저장된 파일 {os.path.exists(service.files + '/cut.bin')}",
          not leftovers(service) and not os.path.exists(service.files + "/cut.bin"))
    if not slow: return
    s = service.tls()
    s.sendall(b"POST /files/slow.bin HTTP/1.1\r\nHost: x\r\nContent-Length: 1000000\r\n\r\n")
    start, answer = time.time(), b""
    s.settimeout(0.5)
    during = None
    while time.time() - start < 40:
        try:
            s.sendall(b"x" * 100)  # about 200 bytes a second, under Limits::min_body_rate
            if during is None: during = service.curl("/api/notes")[0]
            piece = s.recv(1000)
            answer += piece
            if not piece: break
        except socket.timeout: continue
        except OSError: break
    taken = time.time() - start
    s.close()
    time.sleep(0.5)
    check("너무 느린 업로드는 끊음", "초당 약 200바이트", f"{taken:.0f}초 뒤 {answer[:12]!r}, 그동안 다른 요청 {during}, .part {leftovers(service)}",
          taken < 30 and during == 200 and not leftovers(service))

def notes(service):
    status, _, body = service.curl("/api/notes", "-d", json.dumps({"text": "우유 사기"}))
    made = json.loads(body)["id"] if status == 201 else None
    listed = service.curl("/api/notes")[2].decode()
    gone = service.curl(f"/api/notes/{made}", "-X", "DELETE")[0]
    again = service.curl(f"/api/notes/{made}", "-X", "DELETE")[0]
    check("메모 만들기, 조회, 삭제", "POST, GET, DELETE /api/notes", f"{status}, 목록에 {'있음' if '우유 사기' in listed else '없음'}, 삭제 {gone}, 다시 {again}",
          status == 201 and "우유 사기" in listed and gone == 204 and again == 404)
    got = [service.curl("/api/notes", "-d", "{oops")[0], service.curl("/api/notes", "-d", "{}")[0], service.curl("/api/notes/abc", "-X", "DELETE")[0], service.curl("/api/notes", "-X", "PUT")[0]]
    check("잘못된 요청", "깨진 JSON, 빈 객체, 숫자 아닌 id, PUT", f"{got}", got == [400, 400, 400, 405])

def mirror(service, count):
    expected = sum(open(f"{service.files}/data2.bin", "rb").read())
    size = os.path.getsize(f"{service.files}/data2.bin")
    with concurrent.futures.ThreadPoolExecutor(count) as pool:
        got = list(pool.map(lambda _: service.curl("/api/mirror/data2.bin"), range(count)))
    right = sum(1 for status, _, body in got if status == 200 and json.loads(body) == {"status": 200, "size": size, "sum": expected})
    check(f"서버가 자기 파일을 HTTP/2 클라이언트로 받기, 동시 {count}개", "GET /api/mirror/<이름>", f"{right}/{count}개가 크기와 합계 일치", right == count)

def admin(service):
    who = lambda name: ("--cert", f"{service.certs}/{name}.pem", "--key", f"{service.certs}/{name}.key")
    nobody = service.curl("/admin")[0]
    status, _, body = service.curl("/admin", *who("alice"))
    revoked = service.curl("/admin", *who("bob"))[0]
    check("관리 페이지", "인증서 없이, alice, 폐기된 bob", f"{nobody}, {status} {body.decode().strip()}, {revoked}", nobody == 403 and status == 200 and revoked is None)

def abort_downloads(service, count):
    for i in range(count):
        s = service.tls()
        s.sendall(b"GET /download/data2.bin HTTP/1.1\r\nHost: x\r\n\r\n")
        s.recv(100)
        if i % 2: s.shutdown(socket.SHUT_WR); time.sleep(0.02)
        s.close()
    status = service.curl("/api/notes")[0] if service.process.poll() is None else None
    check(f"내려받다가 {count}번 끊기", "GET 도중에 연결 종료", f"다음 요청 {status}", status == 200)

def load(service, total, workers):
    def work(n):
        connection = http.client.HTTPSConnection("localhost", PORT, context=service.context, timeout=30)
        good = 0
        for i in range(n):
            path = ("/", "/api/notes", "/download/data1.bin")[i % 3] if i % 30 == 2 else ("/", "/api/notes")[i % 2]
            connection.request("GET", path)
            reply = connection.getresponse()
            reply.read()
            good += reply.status == 200
        connection.close()
        return good
    start = time.time()
    with concurrent.futures.ThreadPoolExecutor(workers) as pool:
        good = sum(pool.map(work, [total // workers] * workers))
    check(f"요청 {total}개, 연결 {workers}개", "GET /, /api/notes, /download", f"{good}개 성공, {time.time() - start:.1f}초", good == total)

def once(service, work, soaking):
    section("페이지")
    for option in ("--http2", "--http1.1"):
        status, version, body = service.curl("/", option)
        check(f"첫 페이지 (HTTP/{version})", "GET /", f"{status}, {len(body)}바이트", status == 200 and b"itda app" in body)
    section("채팅 (상대: Node 내장 WebSocket, HTTP/2 클라이언트)")
    chat(service)
    section("파일 공유")
    files(service, work, (4 if soaking else 20) << 20)
    bad_uploads(service, slow=not soaking)
    section("메모 API")
    notes(service)
    section("서버 간 요청, 관리 페이지")
    mirror(service, 10)
    admin(service)
    section("거친 사용")
    abort_downloads(service, 40)
    load(service, 3000, 30)

def soak(service, work):
    import builtins, contextlib, io
    end, rounds, samples = time.time() + minutes * 60, 0, []
    while time.time() < end:
        before, quiet = len(results), io.StringIO()
        with contextlib.redirect_stdout(quiet):
            once(service, work, soaking=True)
        rounds += 1
        samples.append(service.usage())
        failed = results[before:].count(False)
        builtins.print(f"{rounds}회차: {len(results) - before - failed}개 통과, {failed}개 실패, 메모리 {samples[-1][0]} MB, fd {samples[-1][1]}", flush=True)
        if failed:
            builtins.print("\n".join(l for block in quiet.getvalue().split("\n[") if block.startswith("실패") for l in ["[" + block]))
        if service.process.poll() is not None: break
    section("soak 정리")
    check(f"{minutes:g}분 동안 {rounds}회 반복", "위 시나리오 (느린 업로드 제외)", f"실패 {results.count(False)}개, 서버 {'살아 있음' if service.process.poll() is None else '죽음'}",
          not results.count(False) and service.process.poll() is None)
    if len(samples) >= 4 and service.process.poll() is None:
        early, late = samples[len(samples) // 4], samples[-1]
        check("메모리와 파일 핸들이 계속 늘지 않음", "1/4 지점과 마지막 비교", f"메모리 {early[0]} -> {late[0]} MB, fd {early[1]} -> {late[1]}", late[0] < early[0] * 1.3 + 5 and late[1] <= early[1] + 2)

def browser(service):
    section("실제 브라우저 (headless Chromium)")
    at = args.index("--browser")
    shot = [os.path.abspath(args[at + 1])] if len(args) > at + 1 else []
    r = subprocess.run(["node", f"{here}/browser.js", str(PORT), *shot], capture_output=True, text=True, timeout=180)
    for line in r.stdout.splitlines():
        check(*json.loads(line))
    if r.returncode or not r.stdout: check("브라우저 실행", "node browser.js", r.stderr[-600:], False)

def main():
    work = tempfile.mkdtemp(prefix="itda-app-", dir=os.path.dirname(binary))
    service = Service(work)
    try:
        if "--browser" in args:
            browser(service)
        elif minutes:
            soak(service, work)
        else:
            start = service.usage()
            once(service, work, soaking=False)
            time.sleep(12)  # past the HTTP/2 client's last reads
            end = service.usage()
            section("자원")
            # The app's HTTP client keeps the connections its first 10 requests at once opened to itself: two descriptors each.
            check("끝난 뒤의 파일 핸들", "시작과 비교", f"fd {start[1]} -> {end[1]}, 메모리 {start[0]} -> {end[0]} MB, .part {leftovers(service)}", end[1] <= start[1] + 24 and not leftovers(service))
        check("서버가 끝까지 살아 있음", "-", f"종료 코드 {service.process.poll()}", service.process.poll() is None)
        print(f"\n결과: {results.count(True)}개 통과, {results.count(False)}개 실패")
        return 1 if results.count(False) else 0
    finally:
        service.process.terminate()
        service.process.wait()
        shutil.rmtree(work)

sys.exit(main())
