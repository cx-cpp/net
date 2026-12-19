# 11. HTTP/2

HTTP/2는 연결 하나에서 여러 요청을 동시에 처리하는 방식입니다. 핸들러, `Router`, `Request`, `Response`는 HTTP/1.1과 같습니다.

HTTP/2는 **기본으로 켜져 있습니다.** 파일, 스트리밍 응답, `http::Body`도 HTTP/1.1과 같이 동작합니다. 끄려면 `Limits::http2`를 `false`로 지정하세요.

## HTTPS

브라우저는 HTTPS에서만 HTTP/2를 사용합니다. `Options`에 인증서와 키 파일을 지정하면 `http::run`이 HTTPS 서버를 실행합니다.

```cpp
#include <ieum/net/tls.hpp>

namespace http = ieum::net::http;

http::Response hello() { return http::Response::text("hello\n"); }

int main() {
    http::Router router;
    router.get("/", hello);
    http::run({.port = 8443, .certificate = "cert.pem", .private_key = "key.pem"}, router);
}
```

- `-DIEUM_NET_TLS=ON`으로 빌드하고 `ieum::net_tls`를 링크하세요.
- HTTP/2를 쓸지는 TLS 연결을 맺을 때 클라이언트와 자동으로 정합니다(ALPN). HTTP/2를 지원하지 않는 클라이언트는 HTTP/1.1을 사용합니다.
- `http::serve_tls`에서도 같습니다.

```console
$ curl -k https://localhost:8443/
hello
```

## 암호화 없는 연결

평문 연결에서도 HTTP/2로 시작하는 클라이언트(리버스 프록시, `curl --http2-prior-knowledge`)를 받습니다. 같은 포트에서 HTTP/1.1도 받습니다. `Upgrade: h2c`는 지원하지 않으며 HTTP/1.1로 응답합니다.

## HTTP/1.1과 다른 점

| 항목 | HTTP/2에서의 동작 |
|---|---|
| `Request::major_version` | 2 (`minor_version`은 0) |
| 헤더 이름 | 소문자로 받습니다. `header()`는 대소문자를 구분하지 않습니다. |
| `Host` | 클라이언트가 보낸 `:authority` 값 |
| `Timeouts::handler` | 시간이 넘은 요청만 503으로 응답합니다. 연결은 유지합니다. |
| 잘못된 요청, 시간 초과 | 연결이 아니라 그 요청만 취소합니다. |

- 연결 하나에서 동시에 처리하는 요청은 100개까지입니다. 취소한 요청의 핸들러가 아직 실행 중이면 개수에 포함합니다.
- 헤더는 최대 8 KiB, 전부 받는 본문은 최대 1 MiB, `http::Body`로 받는 본문은 `Limits::max_streamed_body`(100 MiB)까지입니다.
- 핸들러는 같은 스레드에서 번갈아 실행됩니다. 클라이언트가 요청을 취소하면 핸들러를 [취소](04-http-server.md#작업-취소)하고 결과는 버립니다.

## 스트리밍

| 기능 | HTTP/2에서의 동작 |
|---|---|
| `Response::stream`, `Response::file`, `router.files` | 조각마다 보냅니다. 본문을 만들다 실패하면 그 요청을 취소(`RST_STREAM`)해 잘렸음을 알립니다. |
| `http::Body` | 도착하는 대로 받습니다. 핸들러가 읽지 않으면 클라이언트의 전송을 늦춥니다(요청당 256 KiB). |
| `Body`의 오류 | 클라이언트의 취소와 시간 초과는 `std::system_error`, 크기 초과는 `http::Error`(413)입니다. 연결은 유지합니다. |
| 본문을 다 읽지 않은 응답 | 남은 본문을 받지 않겠다고 알리고 연결은 계속 사용합니다. |

## 클라이언트

[HTTP 클라이언트](08-http-client.md#http2)에서 `ClientOptions::http2`를 켜세요.

## 지원하지 않는 것

서버 푸시와 우선순위는 지원하지 않습니다. [WebSocket](10-websocket.md#http2)은 서버가 HTTP/2에서도 받으며, 클라이언트(`connect_websocket`)는 `ClientOptions::http2`를 켜면 HTTP/2로 연결합니다.
