# 11. HTTP/2

HTTP/2는 연결 하나에서 여러 요청을 동시에 처리하는 방식입니다. 핸들러, `Router`, `Request`, `Response`는 HTTP/1.1과 같습니다.

현재는 **일반 요청과 응답**을 지원합니다. 파일과 스트리밍 응답을 아직 보내지 못하므로 기본으로 꺼져 있습니다. `Limits::http2`로 켜세요.

## HTTPS

브라우저는 HTTPS에서만 HTTP/2를 사용합니다. `Options`에 인증서와 키 파일을 지정하면 `http::run`이 HTTPS 서버를 실행합니다.

```cpp
#include <ieum/itda/tls.hpp>

namespace http = ieum::itda::http;

http::Response hello() { return http::Response::text("hello\n"); }

int main() {
    http::Router router;
    router.get("/", hello);
    http::run({.port = 8443, .limits = {.http2 = true}, .certificate = "cert.pem", .private_key = "key.pem"}, router);
}
```

- `-DITDA_TLS=ON`으로 빌드하고 `ieum::itda_tls`를 링크하세요.
- HTTP/2를 쓸지는 TLS 연결을 맺을 때 클라이언트와 자동으로 정합니다(ALPN). HTTP/2를 지원하지 않는 클라이언트는 HTTP/1.1을 사용합니다.
- `http::serve_tls`에서도 `Limits::http2`로 켭니다.

```console
$ curl -k https://localhost:8443/
hello
```

## 암호화 없는 연결

`Limits::http2`를 켜면 평문 연결에서도 HTTP/2로 시작하는 클라이언트(리버스 프록시, `curl --http2-prior-knowledge`)를 받습니다. 같은 포트에서 HTTP/1.1도 받습니다. `Upgrade: h2c`는 지원하지 않으며 HTTP/1.1로 응답합니다.

## HTTP/1.1과 다른 점

| 항목 | HTTP/2에서의 동작 |
|---|---|
| `Request::major_version` | 2 (`minor_version`은 0) |
| 헤더 이름 | 소문자로 받습니다. `header()`는 대소문자를 구분하지 않습니다. |
| `Host` | 클라이언트가 보낸 `:authority` 값 |
| `Timeouts::handler` | 시간이 넘은 요청만 503으로 응답합니다. 연결은 유지합니다. |
| 잘못된 요청, 시간 초과 | 연결이 아니라 그 요청만 취소합니다. |

- 연결 하나에서 동시에 처리하는 요청은 100개까지입니다. 취소한 요청의 핸들러가 아직 실행 중이면 개수에 포함합니다.
- 헤더는 최대 8 KiB, 본문은 최대 1 MiB입니다.
- 핸들러는 같은 스레드에서 번갈아 실행됩니다. 클라이언트가 요청을 취소해도 핸들러는 끝까지 실행되고 결과는 버립니다.

## 아직 지원하지 않는 것

| 기능 | HTTP/2에서의 동작 |
|---|---|
| `Response::stream`, `Response::file`, `router.files` | 500을 보냅니다. |
| `http::Body` | 본문을 전부(최대 1 MiB) 받은 뒤 한 조각으로 전달합니다. |

서버 푸시, 우선순위, HTTP/2 클라이언트, HTTP/2 위의 WebSocket도 지원하지 않습니다. WebSocket은 브라우저가 HTTP/1.1 연결을 따로 열어 사용합니다.
