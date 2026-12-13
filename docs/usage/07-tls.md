# 7. TLS

TLS(Transport Layer Security)는 통신 내용을 암호화하고 상대를 인증하는 프로토콜입니다. itda의 TLS 모듈은 HTTPS 서버와 TLS 연결을 지원합니다. 이 모듈은 선택 사항이며 OpenSSL 3을 기반으로 합니다. 헤더는 `<ieum/itda/tls.hpp>`입니다.

## 최소 예제

```cpp
#include <ieum/itda/tls.hpp>

namespace itda = ieum::itda;
using itda::http::Request, itda::http::Response;

itda::Async<Response> handle(Request) { co_return Response::text("hello over tls\n"); }

int main() {
    itda::EventLoop loop;
    itda::TlsContext context("cert.pem", "key.pem");
    itda::TcpListener listener(loop, "127.0.0.1", 8443);
    loop.spawn(itda::http::serve_tls(loop, listener, context, handle));
    loop.run();
}
```

```sh
curl --cacert cert.pem https://localhost:8443/
```

## 빌드

```sh
sudo apt-get install -y libssl-dev
```

`add_subdirectory` 또는 `FetchContent`를 호출하기 전에 옵션을 켜고 `ieum::itda_tls`를 링크합니다.

```cmake
set(ITDA_TLS ON)
FetchContent_MakeAvailable(ieum)
target_link_libraries(app PRIVATE ieum::itda_tls)
```

옵션 없이 헤더만 포함하면 링크 오류가 발생합니다.

## 인증서

시험용 자체 서명 인증서를 만드는 명령입니다.

```sh
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes \
  -keyout key.pem -out cert.pem -days 30 -subj "/CN=localhost" \
  -addext "subjectAltName=DNS:localhost,IP:127.0.0.1"
chmod 600 key.pem
```

서비스에는 인증 기관이 발급한 인증서를 사용합니다. 서버 인증서와 중간 인증서를 이어 붙인 체인 파일을 지정합니다.

| 조건 | 설명 |
|---|---|
| 형식 | PEM만 지원합니다. |
| 키 | 암호가 없는 키를 사용합니다. |
| 갱신 | `context.reload()`가 같은 경로의 파일을 다시 읽습니다. 서비스 중에 어느 스레드에서나 호출할 수 있고, 읽지 못하면 `std::runtime_error`를 던지며 이전 것을 유지합니다. `native()`로 바꾼 설정은 옮기지 않습니다. `http::run`은 [SIGHUP](12-service.md#인증서-교체)을 사용합니다. |

## 도메인별 인증서 (SNI)

서버 하나에서 도메인 여러 개를 받으려면 `add_certificate`로 이름마다 인증서를 추가하세요. 클라이언트가 보낸 SNI 이름으로 인증서를 고릅니다.

```cpp
itda::TlsContext context("default.pem", "default.key");
context.add_certificate("example.com", "example.pem", "example.key");
context.add_certificate("*.example.org", "org.pem", "org.key");
```

- 정확히 일치하는 이름을 먼저 찾고, 없으면 와일드카드를 찾습니다.
- `*.`는 한 단계만 대신합니다. `*.example.org`는 `a.example.org`에 맞고, `example.org`와 `a.b.example.org`에는 맞지 않습니다.
- 일치하는 이름이 없거나 SNI를 보내지 않으면 생성자에 지정한 인증서를 사용합니다.
- 이름은 대소문자를 구분하지 않습니다. 같은 이름을 다시 추가하면 새 인증서로 바뀝니다.
- 서버를 시작하기 전에 호출하세요. 실행 중에는 호출할 수 없습니다.
- `http::run`은 인증서를 하나만 받습니다. 여러 개를 쓰려면 `serve_tls`를 사용하세요.

## 클라이언트 인증서 (mTLS)

`require_client_certificate`를 호출하면 지정한 CA가 서명한 인증서를 가진 클라이언트만 접속할 수 있습니다. 핸들러에서는 `Request::client_name`으로 인증서의 CN을 읽습니다.

```cpp
itda::Async<Response> handle(Request request) { co_return Response::text("hello " + request.client_name); }

itda::TlsContext context("server.pem", "server.key");
context.require_client_certificate("client-ca.pem");
```

- 인증서가 없거나 검증에 실패하면 핸드셰이크에서 연결을 끊습니다. 핸들러를 호출하지 않습니다.
- `add_certificate`로 추가한 이름에도 똑같이 적용합니다.
- 인증서에 CN이 없거나 CN에 NUL 문자가 있으면 `client_name`은 빈 문자열입니다.
- 서버를 시작하기 전에 호출하세요.
- 인증서가 없는 클라이언트도 받으려면 `request_client_certificate`를 사용하세요. 이때 `client_name`은 빈 문자열이며, 인증서를 냈는데 검증에 실패하면 끊습니다.

클라이언트는 `ClientOptions`에 인증서와 키를 지정합니다.

```cpp
itda::http::ClientOptions options;
options.certificate = "client.pem";
options.private_key = "client.key";
auto response = co_await itda::http::get("https://example.com/", options);
```

## 인증서 폐기 목록 (CRL)

`add_revocation_list`에 PEM 형식의 CRL 파일을 지정하면 목록에 있는 인증서를 거부합니다.

```cpp
context.require_client_certificate("client-ca.pem");
context.add_revocation_list("client-ca.crl");
```

- 서버에서는 클라이언트 인증서를, 클라이언트 설정에서는 서버 인증서를 확인합니다. `http::get`에는 `ClientOptions::crl_file`을 지정합니다.
- 목록을 하나라도 추가하면, 상대 인증서를 발급한 곳의 CRL이 없거나 만료된 경우에도 거부합니다. 만료 전에 CRL 파일을 새것으로 바꾸고 `reload()`를 호출하세요.
- 상대 인증서만 확인하고 중간 인증서는 확인하지 않습니다.
- 서버가 보낸 OCSP 응답도 확인합니다. 아래 [OCSP](#ocsp-stapling)를 참고하세요.

## OCSP stapling

서버가 자기 인증서의 상태(OCSP 응답)를 핸드셰이크에 함께 보냅니다. 클라이언트는 인증 기관에 따로 묻지 않아도 폐기 여부를 알 수 있습니다.

```cpp
context.staple_ocsp("server.ocsp");                                          // 생성자의 인증서
context.add_certificate("example.com", "ex.pem", "ex.key", "ex.ocsp");       // 이름별 인증서
http::run({.port = 8443, .certificate = "cert.pem", .private_key = "key.pem", .ocsp_response = "server.ocsp"}, router);
```

응답 파일(DER)은 인증 기관에서 받아 둡니다. itda는 가져오지 않습니다.

```sh
openssl ocsp -issuer chain.pem -cert cert.pem -url <인증서에 적힌 OCSP 주소> -respout server.ocsp
```

- 응답에는 유효 기간이 있으므로 `cron` 같은 것으로 갱신하세요. 파일이 바뀌면 다시 읽습니다(1초에 한 번까지 확인). 새 파일이 OCSP 응답이 아니면 이전 것을 계속 보냅니다.
- 파일은 임시 이름으로 쓴 뒤 `mv`로 바꾸세요.

클라이언트의 동작입니다.

| 서버가 보낸 것 | 기본 | `require_ocsp = true` |
|---|---|---|
| 유효한 `good` | 접속 | 접속 |
| 서명이 맞는 `revoked` | 실패 | 실패 |
| 응답 없음, 만료, 서명 불일치, `unknown` | 접속 | 실패 |

`http::get`에는 `ClientOptions::require_ocsp`를, `TlsContext`를 직접 쓸 때는 `require_ocsp_staple()`을 지정합니다. 기본 설정은 공격자가 응답을 빼는 것을 막지 못합니다.

## kTLS

Linux 커널이 암호화하게 해서, 64 KiB 이상의 파일을 HTTPS에서도 `sendfile`로 보냅니다. 기본은 꺼짐입니다.

```cpp
context.enable_ktls();                                  // serve_tls를 쓸 때
http::run({.port = 8443, .certificate = "cert.pem", .private_key = "key.pem", .ktls = true}, router);
```

- 커널의 `tls` 모듈이 필요합니다(`sudo modprobe tls`). OpenSSL이 kTLS 없이 빌드됐으면 `enable_ktls`가 `false`를 돌려주고 평소처럼 동작합니다.
- 커널이나 암호 방식이 지원하지 않는 연결은 평소처럼 암호화합니다. 걸렸는지는 `/proc/net/tls_stat`의 `TlsTxSw`로 확인합니다.
- `sendfile`은 HTTP/1.1 연결에만 사용합니다. HTTP/2 연결도 커널이 암호화하지만 파일은 읽어서 보냅니다.
- **켜기 전에 직접 재 보세요.** 커널 6.8, OpenSSL 3.0.13에서 잰 결과는 켰을 때 처리량이 9~22% 낮았습니다. [측정 기록](../benchmarks/ktls.md)

## `http::serve_tls`

```cpp
Async<> serve_tls(EventLoop &, TcpListener &, TlsContext &, Handler, Timeouts = {}, Limits = {}, Monitor = {});
```

`http::serve`에 `TlsContext`를 추가한 형태입니다.

- `context`는 루프가 실행되는 동안 살아 있어야 합니다.
- `Timeouts::handshake`가 핸드셰이크를 제한합니다. 기본값은 10초입니다.
- 핸드셰이크 중인 연결도 `max_connections`에 포함합니다.
- [핸들러 실행 시간 제한](04-http-server.md#핸들러-실행-시간-제한)은 HTTPS에도 같게 적용합니다.

## `TlsStream`

직접 만든 프로토콜을 TLS로 전송할 때 사용합니다.

```cpp
itda::Async<> session(itda::TcpStream tcp, itda::TlsContext &context) {
    itda::TlsStream stream(std::move(tcp), context);
    co_await stream.handshake(itda::Clock::now() + std::chrono::seconds(5));
    std::array<std::byte, 4096> buffer;
    while (auto n = co_await stream.read_some(buffer)) co_await stream.write_all(std::span(buffer).first(n));
}
```

| 함수 | 설명 |
|---|---|
| `handshake(마감)` | 먼저 호출해야 합니다. |
| `read_some(버퍼, 마감)` | 0은 상대가 닫음 |
| `write_all(데이터, 마감)` | 전부 전송. 바이트 span이나 문자열 |
| `close()` | 정상 상태면 `close_notify`를 보내고 소켓을 닫음 |

`TlsStream`은 이동하거나 복사할 수 없습니다. 정상 상태에서 소멸하면 `close_notify`를 보냅니다.

클라이언트 쪽은 서버 이름을 지정합니다. 이 이름으로 SNI를 보내고 인증서를 검증합니다.

```cpp
itda::TlsContext context(itda::TlsContext::client);   // 시스템 인증서 저장소
itda::TcpStream tcp = co_await itda::connect("example.com", 443);
itda::TlsStream stream(std::move(tcp), context, "example.com");
co_await stream.handshake();
```

HTTP 요청은 [`http::get`](08-http-client.md#https)을 사용합니다.

## 오류

| 호출 | 상황 | 예외 |
|---|---|---|
| `TlsContext(cert, key)` | 파일 없음, 형식 오류, 인증서와 키 불일치 | `std::runtime_error` |
| `add_certificate` | 위와 같은 파일 오류, 빈 이름, 클라이언트 설정에서 호출 | `std::runtime_error` |
| `require_client_certificate` | CA 파일을 읽지 못함, 클라이언트 설정에서 호출 | `std::runtime_error` |
| `TlsContext(client, ...)` | 인증서나 키 파일을 읽지 못함 | `std::runtime_error` |
| `handshake` | 서버 인증서 검증 실패 | `std::runtime_error` |
| `handshake` | 마감 지남, 상대가 닫음 | `std::system_error` |
| `handshake`, `read_some`, `write_all` | 프로토콜 오류, 소켓 오류 | `std::system_error` |

`serve_tls`는 연결 오류를 직접 처리해 연결을 닫습니다. 로그를 남기지 않습니다.

## 제한 사항

- 포트 하나에서 평문과 TLS를 함께 받을 수 없습니다.
- `max_connections`를 초과한 연결에는 503 없이 연결을 닫습니다.
- `http::run`에 인증서와 키를 지정하면 HTTPS를 실행합니다. [HTTP/2](11-http2.md#https) 문서를 확인하세요.
- 클라이언트 인증서는 OCSP로 확인하지 않습니다(CRL을 사용하세요). OCSP 서버에 직접 묻지 않습니다. ALPN은 [HTTP/2](11-http2.md) 협상에만 사용합니다.
- 인증서 재적재, 핸드셰이크 속도 제한, 암호 목록 설정을 지원하지 않습니다.
- 핸드셰이크는 비용이 큽니다. 클라이언트는 keep-alive를 사용하는 것이 좋습니다.
