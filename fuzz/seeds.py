#!/usr/bin/env python3
"""Writes the starting inputs: seeds.py <dir>, one sub-directory per target."""
import pathlib, struct, sys

out = pathlib.Path(sys.argv[1])

def write(target, *inputs):
    (out / target).mkdir(parents=True, exist_ok=True)
    for i, data in enumerate(inputs, len(list((out / target).iterdir()))):
        (out / target / f"seed{i}").write_bytes(data)

def request(line, headers=b"", body=b""):
    return line + b" HTTP/1.1\r\nHost: x\r\n" + headers + b"\r\n" + body

def frame(kind, flags, stream, payload=b""):
    return struct.pack(">I", len(payload))[1:] + bytes([kind, flags]) + struct.pack(">I", stream) + payload

def ws(first, payload):
    return bytes([first, 0x80 | len(payload)]) + b"\0\0\0\0" + payload

preface = b"PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n" + frame(4, 0, 0)
get = b"\x82\x86\x84\x41\x01x"  # :method GET, :scheme http, :path /, :authority x
post = b"\x83\x86\x44\x07/upload\x41\x01x"
upgrade = request(b"GET /ws", b"Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n")
chunked = b"Transfer-Encoding: chunked\r\n"

# The first byte is the size of each read, 0 for as much as fits.
write("server", *(bytes([piece]) + data for piece in (0, 7) for data in [
    request(b"GET /a/1?q=%41+b", b"x: y\r\n") + request(b"GET /stream", b"Connection: close\r\n"),
    request(b"POST /json", b"Content-Length: 9\r\n", b'{"a":[1]}'),
    request(b"GET /w/a/b?v=1", b"Cookie: c=1; d=\"2\"\r\nOrigin: http://ok\r\n") + request(b"OPTIONS /w/a", b"Origin: http://ok\r\nAccess-Control-Request-Method: PUT\r\n"),
    request(b"POST /form", b"Content-Type: multipart/form-data; boundary=b\r\nContent-Length: 58\r\n", b'--b\r\nContent-Disposition: form-data; name=a\r\n\r\nvalue\r\n--b--'),
    request(b"POST /parts", b"Content-Type: multipart/form-data; boundary=b\r\nContent-Length: 58\r\n", b'--b\r\nContent-Disposition: form-data; name=a\r\n\r\nvalue\r\n--b--'),
    request(b"POST /json", chunked, b"3;e=1\r\n[1,\r\n2\r\n2]\r\n0\r\nT: v\r\n\r\n"),
    request(b"POST /upload", chunked + b"Expect: 100-continue\r\n", b"3\r\nabc\r\n0\r\n\r\n"),
    upgrade + ws(0x01, b"he") + ws(0x89, b"p") + ws(0x80, b"llo") + ws(0x88, b"\x03\xe8"),
    preface + frame(1, 5, 1, get) + frame(8, 0, 0, struct.pack(">I", 100000)) + frame(6, 0, 0, b"12345678"),
    preface + frame(1, 4, 1, post) + frame(0, 0, 1, b"abc") + frame(0, 1, 1, b"def") + frame(7, 0, 0, bytes(8)),
    preface + frame(1, 0, 1, get[:2]) + frame(9, 5, 1, get[2:]) + frame(3, 0, 1, struct.pack(">I", 8)),
]))
write("hpack", bytes([len(get)]) + get + b"\x01\xbe", b"\x12\x40\x0acustom-key\x05value\x01\xbe", b"\x0e\x00\x84\x62\x7b\x7b\xff\x07content\x01\x20")
write("json", b'{"a":[1,-2.5e3,true,null,"\\u00e9\\ud83d\\ude00"]}', b"[[[[0]]]]", b"9223372036854775808", b'"\\n"')
write("client", b"\0http://[::1]:8080/a?b#c\nHTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok",
      b"\x03https://example.com\nHTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nok\r\n0\r\n\r\n", b"\x02http://a\nHTTP/1.0 200 OK\r\n\r\nrest")

for piece in (0, 7, 0x80):
    for i, data in enumerate([
        request(b"GET /static/big.bin") + request(b"GET /static/sub"), request(b"HEAD /static/a.txt"),
        request(b"GET /reflect?v=%0d%0a&n=3", b"x: y\r\n") + request(b"GET /n/12"), request(b"GET /slow"),
        request(b"PUT /ignore", b"Content-Length: 4\r\n", b"abcd"),
        upgrade.replace(b"/ws", b"/talk") + b"".join(ws(0x81, o) for o in (b"s", b"b", b"g", b"x", b"p", b"c")) + ws(0x88, b"\x03\xe8"),
        upgrade.replace(b"/ws", b"/shout") + ws(0x82, bytes(120)) * 12,
        upgrade.replace(b"\r\n\r\n", b"\r\nOrigin: http://ok\r\n\r\n") + ws(0x89, b""),
    ]):
        (out / "server" / f"more{piece}-{i}").write_bytes(bytes([piece]) + data)
write("socket", *(bytes([how]) + data for how in (0, 5, 0x40, 0x80) for data in [
    request(b"GET /static/big.bin") * 3, request(b"POST /", b"Content-Length: 3\r\n", b"abc") + request(b"GET /static/a.txt")]))
write("files", b"big.bin\nbytes=0-1,5-9,-3", b"a.txt\nbytes=1-3", b"big.bin\nbytes=-70000\nSun, 06 Nov 1994 08:49:37 GMT", b"a.txt\n\n\n*\nSun, 06 Nov 2094 08:49:37 GMT", b"a.txt", b"sub", b"big.bin", b"link.txt", b"up/secret.txt", b"%2e%2e/secret.txt", b"sub/../a.txt")
write("split", b"\x003\r\nabc\r\n0\r\nT: v\r\n\r\nrest", b"\x01" + ws(0x01, b"he") + ws(0x80, b"llo") + ws(0x88, b"\x03\xe8"))
form = b"--b\r\nContent-Disposition: form-data; name=\"a\"; filename=\"f%22\"\r\nContent-Type: x/y\r\n\r\n\r\n--\r\n--b \r\nContent-Disposition: form-data; name=n\r\n\r\nv\r\n--b--"
write("multipart", b"\0" + form, b"\x07pre\r\n" + form + b"rest", b"\x03multipart/form-data; boundary=\"b\"")
write("message", b"http://a:8/p?q=1\x01GET\x01X-A\x01b", b"https://[::1]/\x01POST\x01Accept\x01*/*")

import zlib
def packed(data, bits):
    c = zlib.compressobj(wbits=bits)
    return c.compress(data) + c.flush()
write("compress", b"\0\xcb\x48\xcd\xc9\xc9\x07\x00", b"\x01" + packed(b"a" * 500, -15), b"\x05" + packed(b"a" * 500, 31), b"\x01" + packed(b"hi" * 90, 15), b"\x02" + b"hello " * 50,
      b"\x03permessage-deflate; server_max_window_bits=\"10\"; client_max_window_bits, x, chat, v2")

get = request(b"GET /", b"Connection: close\r\n")
write("tls", *(bytes([client, name, damage]) + get for client in (0, 0x80, 0x81, 0x82, 0x83, 0x84, 0x85) for name in (0, 1, 2) for damage in (0,)),
      *(bytes([0x80, name, 0]) + preface + frame(1, 5, 1, get[:0] + b"\x82\x87\x84\x41\x01x") for name in (0x81, 0x85)),
      *(bytes([0x80, 1, damage]) + get for damage in (1, 20, 60, 200)), b"\x70\x00\x00" + get)
answer = b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok"
write("fetch", *(bytes([how]) + b"GET\x01a?b\x01v\x01\x01" + reply for how in (0, 1, 2, 3, 4, 5, 16, 17, 49, 64, 65, 73) for reply in (answer, b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nok\r\n0\r\n\r\n")))
write("threads", bytes([3]) + bytes(range(64)), bytes([0x87]) + bytes(range(64, 128)), bytes([5]) + bytes([0x12, 0x25, 0x38, 0x4b] * 16))
# HTTP/2 answers (SETTINGS, HEADERS with :status 200, DATA; then the same with trailers and GOAWAY) and WebSocket frames.
def h2(kind, flags, stream, payload=b""):
    return len(payload).to_bytes(3, "big") + bytes([kind, flags]) + stream.to_bytes(4, "big") + payload
ok = h2(4, 0, 0) + h2(1, 4, 1, b"\x88") + h2(0, 1, 1, b"ok")
more = h2(4, 0, 0) + h2(8, 0, 0, b"\0\1\0\0") + h2(1, 4, 1, b"\x88") + h2(0, 0, 1, b"ok") + h2(6, 0, 0, b"12345678") + h2(1, 5, 1, b"\x40\x01x\x01y") + h2(7, 0, 0, b"\0\0\0\1\0\0\0\0")
frames = b"\x81\x02hi\x89\x01p\x01\x01a\x80\x01b\x82\x00\x88\x02\x03\xe8"
write("fetch", *(bytes([how]) + b"POST\x01a\x01v\x01body\x01" + reply for how in (128, 129, 192) for reply in (ok, more)))
write("fetch", *(bytes([how]) + b"WS\x01a\x01v\x01\x01" + frames for how in (0, 1, 64)))
# A WebSocket over HTTP/2: SETTINGS allowing extended CONNECT, the answer to it, then frames in DATA.
tunnel = h2(4, 0, 0, b"\0\x08\0\0\0\x01") + h2(1, 4, 1, b"\x88") + h2(8, 0, 1, b"\0\0\x10\0") + h2(0, 0, 1, frames) + h2(0, 1, 1)
write("fetch", *(bytes([how]) + b"WS\x01a\x01v\x01\x01" + tunnel for how in (128, 129, 192)))
