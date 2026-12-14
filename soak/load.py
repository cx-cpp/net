#!/usr/bin/env python3
"""Mixed load for the soak server: normal traffic and clients that misbehave. Run: SOAK_CA=www/cert.pem load.py SECONDS"""
import asyncio, base64, collections, gzip, os, random, struct, sys, time

HOST, PORT = "127.0.0.1", 9100
CA = os.environ.get("SOAK_CA", "www/cert.pem")
stats = collections.Counter()
rnd = random.Random(1)


def ok(name): stats[name] += 1
def bad(name): stats["BAD " + name] += 1


async def connect():
    return await asyncio.open_connection(HOST, PORT)


def drop(w, reset=False):
    if reset:
        import socket
        w.get_extra_info("socket").setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
    w.transport.abort() if reset else w.close()


async def read_response(r, head_only=False):
    head = await asyncio.wait_for(r.readuntil(b"\r\n\r\n"), 10)
    status = int(head.split(b" ", 2)[1])
    lower = head.lower()
    if b"content-length:" in lower:
        n = int(lower.split(b"content-length:")[1].split(b"\r\n")[0])
        body = await asyncio.wait_for(r.readexactly(n), 10)
    elif b"chunked" in lower:
        body = b""
        while True:
            size = int((await asyncio.wait_for(r.readline(), 10)).strip(), 16)
            if size == 0:
                await r.readline()
                break
            body += await asyncio.wait_for(r.readexactly(size + 2), 10)
    else:
        body = b""
    return status, body


async def keepalive(expect={"/hello/x": 200, "/data": 200, "/fail": 418, "/slow": 200, "/static/small.txt": 200}):
    r, w = await connect()
    try:
        for _ in range(rnd.randint(5, 50)):
            path = rnd.choice(list(expect))
            w.write(f"GET {path} HTTP/1.1\r\nHost: x\r\n\r\n".encode())
            status, _ = await read_response(r)
            ok("keepalive") if status == expect[path] else bad(f"keepalive {path} {status}")
            if rnd.random() < 0.3:
                body = os.urandom(rnd.randint(0, 50000))
                w.write(f"POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: {len(body)}\r\n\r\n".encode() + body)
                status, got = await read_response(r)
                ok("echo") if status == 200 and got == body else bad(f"echo {status}")
    finally:
        drop(w)


async def one_shot():
    r, w = await connect()
    path = rnd.choice(["/hello/a", "/data", "/self", "/static/big.bin", "/ticks"])
    w.write(f"GET {path} HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n".encode())
    status, _ = await read_response(r)
    ok("one_shot") if status == 200 else bad(f"one_shot {path} {status}")
    drop(w)


async def stuck():
    r, w = await connect()
    w.write(b"GET /stuck HTTP/1.1\r\nHost: x\r\n\r\n")
    status, _ = await read_response(r)
    ok("stuck 503") if status == 503 else bad(f"stuck {status}")
    drop(w)


async def half_request():
    r, w = await connect()
    kind = rnd.randint(0, 5)
    if kind == 0: w.write(b"GET /hel")
    elif kind == 1: w.write(b"POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 1000\r\n\r\nabc")
    elif kind == 2: w.write(b"POST /echo HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nabc")
    elif kind == 3: w.write(b"POST /upload HTTP/1.1\r\nHost: x\r\nContent-Length: 1000000\r\n\r\n" + os.urandom(70000))
    elif kind == 4: pass
    else: w.write(b"\x00\xff garbage \r\n\r\n")
    await w.drain()
    await asyncio.sleep(rnd.choice([0, 0, 0.05, 1]))
    drop(w, reset=rnd.random() < 0.5)
    ok("half_request")


async def slow_client():  # holds the connection until the server's timeout closes it
    r, w = await connect()
    w.write(b"GET /hello/slowloris HTTP/1.1\r\nHost: x\r\n")
    try:
        data = await asyncio.wait_for(r.read(100), 12)
        ok("slow closed by server") if data is not None else None
    except asyncio.TimeoutError:
        bad("slow client not closed by server")
    drop(w)


async def uploads():
    r, w = await connect()
    path = rnd.choice(["/upload", "/peek"])
    size = rnd.choice([10, 5000, 300000, 3_000_000])
    body = os.urandom(65536)
    w.write(f"POST {path} HTTP/1.1\r\nHost: x\r\nContent-Length: {size}\r\n\r\n".encode())
    sent = 0
    abandon = rnd.random() < 0.3
    try:
        while sent < size:
            piece = body[: min(len(body), size - sent)]
            w.write(piece)
            await w.drain()
            sent += len(piece)
            if abandon and sent > 100000: break
        if not abandon:
            status, got = await read_response(r)
            ok("upload") if status == 200 else bad(f"upload {path} {status}")
    except (ConnectionError, asyncio.IncompleteReadError):
        ok("upload connection ended")  # /peek answers early and closes, expected
    drop(w, reset=abandon)


async def partial_read():
    r, w = await connect()
    path = rnd.choice(["/static/big.bin", "/ticks"])
    w.write(f"GET {path} HTTP/1.1\r\nHost: x\r\n\r\n".encode())
    await r.read(rnd.choice([1, 100, 20000]))
    drop(w, reset=rnd.random() < 0.7)
    ok("partial_read")


async def not_reading():  # asks for a big file and never reads: the write timeout has to free it
    r, w = await connect()
    for _ in range(20): w.write(b"GET /static/big.bin HTTP/1.1\r\nHost: x\r\n\r\n")
    await w.drain()
    await asyncio.sleep(rnd.choice([0.2, 7]))
    drop(w)
    ok("not_reading")


def frame(payload, opcode=1):
    mask = os.urandom(4)
    n = len(payload)
    head = bytes([0x80 | opcode]) + (bytes([0x80 | n]) if n < 126 else bytes([0x80 | 126]) + struct.pack(">H", n))
    return head + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(payload))


async def ws_open(path):
    r, w = await connect()
    key = base64.b64encode(os.urandom(16)).decode()
    w.write(f"GET {path} HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n".encode())
    head = await asyncio.wait_for(r.readuntil(b"\r\n\r\n"), 10)
    if b" 101 " not in head.split(b"\r\n")[0] + b" ": raise RuntimeError(head[:40])
    return r, w


async def ws_read(r):
    h = await asyncio.wait_for(r.readexactly(2), 10)
    n = h[1] & 0x7f
    if n == 126: n = struct.unpack(">H", await r.readexactly(2))[0]
    return h[0] & 0xf, await asyncio.wait_for(r.readexactly(n), 10)


async def websocket():
    r, w = await ws_open("/echo")
    for _ in range(rnd.randint(1, 20)):
        msg = os.urandom(rnd.choice([1, 100, 1000]))
        w.write(frame(msg, 2))
        op, got = await ws_read(r)
        if op == 9: continue
        ok("ws echo") if got == msg else bad("ws echo mismatch")
    how = rnd.randint(0, 2)
    if how == 0: w.write(frame(struct.pack(">H", 1000), 8)); await w.drain()
    drop(w, reset=how == 2)


async def chat():
    sockets = [await ws_open(f"/chat/u{i}") for i in range(rnd.randint(2, 6))]
    for _ in range(5):
        r, w = rnd.choice(sockets)
        w.write(frame(b"hi"))
        await w.drain()
        await asyncio.sleep(0.01)
    for i, (r, w) in enumerate(sockets):
        drop(w, reset=i % 2 == 0)
    ok("chat")


async def ws_idle():  # does nothing: ping, then the server closes it
    r, w = await ws_open("/echo")
    try:
        while True:
            op, _ = await asyncio.wait_for(ws_read(r), 20)
            if op == 8: break
    except (asyncio.IncompleteReadError, ConnectionError): pass
    except asyncio.TimeoutError: bad("ws idle not closed")
    drop(w)
    ok("ws idle")


async def request(r, w, method, path, headers=b"", body=b""):
    w.write(f"{method} {path} HTTP/1.1\r\nHost: x\r\nContent-Length: {len(body)}\r\n".encode() + headers + b"\r\n" + body)
    head = await asyncio.wait_for(r.readuntil(b"\r\n\r\n"), 30)
    lower = head.lower()
    n = int(lower.split(b"content-length:")[1].split(b"\r\n")[0]) if b"content-length:" in lower else 0
    return int(head.split(b" ", 2)[1]), lower, await asyncio.wait_for(r.readexactly(n), 30)


async def account():  # login (slow on purpose), use the session, log out, or leave it to run out
    r, w = await connect()
    try:
        right = rnd.random() < 0.7
        status, head, _ = await request(r, w, "POST", "/login", body=b"open sesame" if right else b"open says me")
        if status == 503: ok("login busy"); return
        if status != (200 if right else 401): bad(f"login {status}"); return
        ok("login" if right else "login refused")
        if not right: return
        cookie = b"Cookie: " + head.split(b"set-cookie: ")[1].split(b";")[0] + b"\r\n"
        for _ in range(rnd.randint(1, 30)):
            status, _, _ = await request(r, w, "GET", "/me", cookie)
            ok("session") if status == 200 else bad(f"me {status}")
        if rnd.random() < 0.5:
            await request(r, w, "POST", "/logout", cookie)
            status, _, _ = await request(r, w, "GET", "/me", cookie)
            ok("logout") if status == 401 else bad(f"after logout {status}")
    finally:
        drop(w)


async def service():  # the gates, CORS, wildcard routes and rate limiting
    r, w = await connect()
    try:
        status, head, body = await request(r, w, "GET", "/w/a/b", b"Cookie: c=1\r\nOrigin: https://app.example\r\n")
        ok("wildcard") if status == 200 and body == b"a/b 127.0.0.1 1\n" and b"x-around: 1" in head and b"access-control-allow-origin" in head else bad(f"wild {status} {body}")
        status, _, _ = await request(r, w, "OPTIONS", "/me", b"Origin: https://app.example\r\nAccess-Control-Request-Method: PUT\r\n")
        ok("preflight") if status == 204 else bad(f"preflight {status}")
        status, _, _ = await request(r, w, "GET", "/hello/x", b"x-deny: 1\r\n")
        ok("denied") if status == 403 else bad(f"denied {status}")
        client = f"x-client: {rnd.randint(0, 5000)}\r\n".encode()
        codes = collections.Counter([(await request(r, w, "GET", "/limited", client))[0] for _ in range(rnd.choice([3, 80]))])
        ok("limited") if set(codes) <= {200, 429} else bad(f"limited {dict(codes)}")  # all 429: a client drawn again
        if codes[429]: ok("429")
    finally:
        drop(w)


def multipart(sizes):
    body = b"".join(f'--b0\r\nContent-Disposition: form-data; name="p{i}"; filename="f{i}"\r\n\r\n'.encode() + os.urandom(n) + b"\r\n" for i, n in enumerate(sizes))
    return body + b"--b0--\r\n"


async def forms():
    r, w = await connect()
    kind = b"Content-Type: multipart/form-data; boundary=b0\r\n"
    try:
        sizes = [rnd.choice([0, 10, 5000, 300000]) for _ in range(rnd.randint(1, 4))]
        status, _, body = await request(r, w, "POST", "/form", kind, multipart(sizes))
        ok("form") if status == 200 and body == f"{len(sizes)} {sum(sizes)}\n".encode() else bad(f"form {status} {body[:40]}")
        status, _, body = await request(r, w, "POST", "/parts", kind, multipart([100, 2000]))
        ok("parts") if status == 200 and body == b"2\n" else bad(f"parts {status}")
        how = rnd.random()
        whole = multipart([300000])
        head = f"POST /form HTTP/1.1\r\nHost: x\r\nContent-Length: {len(whole)}\r\n".encode() + kind + b"\r\n"
        if how < 0.3:  # leaves in the middle
            w.write(head + whole[:rnd.randint(1, len(whole) - 1)])
            await w.drain()
            drop(w, reset=how < 0.15)
            ok("form abandoned")
        elif how < 0.4:  # not a multipart body after all
            status, _, _ = await request(r, w, "POST", "/parts", kind, b"nonsense")
            ok("bad form") if status == 400 else bad(f"bad form {status}")
    finally:
        drop(w)


async def https():
    path = rnd.choice(["/hello/a", "/data", "/static/big.bin", "/ticks", "/w/x", "/self"])
    version = rnd.choice(["--http1.1", "--http2"])
    p = await asyncio.create_subprocess_exec("curl", "-s", "-o", "/dev/null", "-w", "%{http_code}", "--cacert", CA, version, f"https://localhost:9101{path}", stdout=asyncio.subprocess.PIPE)
    out, _ = await p.communicate()
    ok("https") if out == b"200" else bad(f"https {path} {out}")
    status = None
    r, w = await connect()
    try:
        status, _, body = await request(r, w, "GET", "/self-tls")
        ok("client over TLS") if status == 200 else bad(f"self-tls {status}")
    finally:
        drop(w)


async def tls_broken():  # a handshake that never happens, or stops half way
    r, w = await asyncio.open_connection(HOST, 9101)
    try:
        w.write(rnd.choice([b"", b"GET / HTTP/1.1\r\n\r\n", b"\x16\x03\x01\x02\x00\x01\x00", os.urandom(200)]))
        await w.drain()
        await asyncio.sleep(rnd.choice([0, 0.1, 3]))
        drop(w, reset=rnd.random() < 0.5)
    except OSError:  # the server has hung up already, as it should
        pass
    ok("tls broken")


async def h2():
    p = await asyncio.create_subprocess_exec("curl", "-s", "-o", "/dev/null", "-w", "%{http_code}", "--http2-prior-knowledge", f"http://{HOST}:{PORT}/data", stdout=asyncio.subprocess.PIPE)
    out, _ = await p.communicate()
    ok("h2") if out == b"200" else bad(f"h2 {out}")


plain_big = None


async def compressed():  # a large gzipped response; some leave while it is being compressed
    global plain_big
    r, w = await connect()
    try:
        if plain_big is None:
            status, _, plain_big = await request(r, w, "GET", "/big")
        w.write(b"GET /big HTTP/1.1\r\nHost: x\r\nAccept-Encoding: gzip\r\n\r\n")
        if rnd.random() < 0.3:
            await asyncio.sleep(rnd.choice([0, 0.001, 0.005]))
            drop(w, reset=True)
            ok("gzip abandoned")
            return
        status, body = await read_response(r)
        ok("gzip") if status == 200 and gzip.decompress(body) == plain_big else bad(f"gzip {status} {len(body)}")
    finally:
        drop(w)


class Echoed(asyncio.DatagramProtocol):
    def __init__(self): self.queue = asyncio.Queue()
    def datagram_received(self, data, address): self.queue.put_nowait(data)


async def udp():
    transport, protocol = await asyncio.get_running_loop().create_datagram_endpoint(Echoed, remote_addr=(HOST, 9102))
    try:
        for _ in range(rnd.randint(5, 50)):
            data = os.urandom(rnd.choice([1, 64, 1400, rnd.randint(1, 60000)]))  # asyncio does not send an empty one
            transport.sendto(data)
            try:
                got = await asyncio.wait_for(protocol.queue.get(), 2)
            except asyncio.TimeoutError:
                ok("udp lost")  # allowed: the socket buffer can fill
                return
            ok("udp") if got == data else bad("udp mismatch")
    finally:
        transport.close()


WORKERS = [(keepalive, 40), (one_shot, 25), (stuck, 2), (half_request, 20), (slow_client, 1), (uploads, 8),
           (partial_read, 10), (not_reading, 2), (websocket, 10), (chat, 3), (ws_idle, 1), (h2, 2),
           (account, 3), (service, 6), (forms, 6), (https, 4), (tls_broken, 2), (compressed, 4), (udp, 4)]


async def worker(fn, end):
    while time.time() < end:
        try:
            await fn()
        except (ConnectionError, asyncio.IncompleteReadError, asyncio.TimeoutError, OSError) as e:
            bad(f"{fn.__name__} {type(e).__name__}")
        except Exception as e:
            bad(f"{fn.__name__} {type(e).__name__} {e}")
        await asyncio.sleep(rnd.random() * 0.05)


async def report(end):
    while time.time() < end:
        await asyncio.sleep(60)
        print(time.strftime("%H:%M:%S"), dict(sorted(stats.items())), flush=True)


async def main(seconds):
    end = time.time() + seconds
    tasks = [asyncio.create_task(worker(fn, end)) for fn, n in WORKERS for _ in range(n)]
    tasks.append(asyncio.create_task(report(end)))
    await asyncio.gather(*tasks)
    print("final", dict(sorted(stats.items())), flush=True)


asyncio.run(main(float(sys.argv[1])))
