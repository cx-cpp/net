# 8. HTTP 클라이언트

HTTP 클라이언트는 서버에 요청을 보내고 응답을 수신합니다. `http://`와 `https://` 주소를 지원합니다. 헤더는 `<ieum/itda/http.hpp>`입니다.

## 최소 예제

```cpp
#include <ieum/itda.hpp>
#include <cstdio>

namespace itda = ieum::itda;

int main() {
    auto response = itda::block_on(itda::http::get("http://127.0.0.1:8080/"));
    std::printf("%d %s\n", response.status, response.body.c_str());
}
```

코루틴 안에서는 `co_await`를 사용합니다.

```cpp
itda::Async<> job() {
    auto created = co_await itda::http::post("http://127.0.0.1:8081/echo", R"({"a":1})", {.headers = {{"Content-Type", "application/json"}}});
    auto answer = co_await itda::http::get("http://127.0.0.1:8081/hello/amy");
}
```

## 함수

| 함수 | 설명 |
|---|---|
| `get(url, options)` | `GET` |
| `post(url, body, options)` | `POST` |
| `fetch(method, url, body, options)` | `PUT`, `PATCH`, `DELETE` 등 |

반환 타입은 `Response`입니다. `status`, `headers`, `body`를 읽습니다. `response.header("content-type")`은 대소문자를 구분하지 않습니다.

## ClientOptions

| 필드 | 기본값 | 설명 |
|---|---|---|
| `timeout` | 30초 | 접속부터 응답 수신까지의 전체 마감 |
| `headers` | 없음 | 추가할 요청 헤더 |
| `ca_file` | 빈 문자열 | 신뢰할 인증서 PEM 파일. 비어 있으면 시스템 저장소 |
| `certificate`, `private_key` | 빈 문자열 | 클라이언트 인증서와 키 PEM 파일. [mTLS](07-tls.md#클라이언트-인증서-mtls)를 요구하는 서버에 사용 |

`max_redirects`(기본 0)는 [리다이렉트](#리다이렉트)에서 설명합니다.

`max_response_body`(기본 1 MiB)는 받을 응답 본문의 최대 크기입니다.

`Host`, `Content-Length`, `Transfer-Encoding`, `Connection`은 클라이언트가 설정하므로 지정할 수 없습니다.

## 연결 재사용: `http::Client`

`get`, `post`, `fetch`는 요청마다 새로 접속합니다. 같은 서버에 여러 번 요청하려면 `http::Client`를 사용하세요.

```cpp
itda::Async<> job() {
    itda::http::Client client({.timeout = std::chrono::seconds(5)});
    auto first = co_await client.get("https://example.com/a");
    auto second = co_await client.get("https://example.com/b");   // 같은 연결을 씁니다
}
```

- 옵션은 생성할 때 지정하며 모든 요청에 적용합니다. 헤더는 [`with`](#요청마다-다른-헤더)로 요청마다 더할 수 있습니다.
- 서버마다 유휴 연결을 8개까지, 30초 동안 보관합니다.
- 복사본은 같은 보관 목록을 씁니다. 루프를 실행하는 어느 스레드에서든 사용할 수 있고, 보관한 연결은 루프가 끝난 뒤에도 유지됩니다.
- 서버가 닫은 연결은 사용하기 전에 확인해 버립니다. 사용하는 순간에 닫힌 경우 `GET`, `HEAD`, `PUT`, `DELETE`, `OPTIONS`, `TRACE`는 새 연결로 다시 보내고, `POST`와 `PATCH`는 예외를 던집니다.

### 요청마다 다른 헤더

`client.with(이름, 값)`은 그 헤더를 함께 보내는 `Client` 복사본을 돌려줍니다. 원래 `client`는 바뀌지 않고, 연결은 함께 씁니다.

```cpp
itda::Async<> add(itda::http::Client client, std::string token) {
    co_await client.with("Content-Type", "application/json").post("https://example.com/todos", R"({"title":"a"})");
    co_await client.with("Authorization", "Bearer " + token).with("X-Trace", "1").get("https://example.com/todos");
}
```

- `ClientOptions::headers`나 앞의 `with`에 같은 이름이 있으면 새 값을 대신 보냅니다. 이름의 대소문자는 구분하지 않습니다.
- `ClientOptions::headers`와 같은 규칙을 따릅니다. `Host`, `Content-Length` 등을 넣으면 요청할 때 `std::invalid_argument`를 던지고, 리다이렉트로 서버가 바뀌면 `Authorization`과 `Cookie`를 뺍니다.
- `Client` 없이 `http::get`, `post`, `fetch`를 쓸 때는 `ClientOptions::headers`에 지정합니다. GCC 13에서는 옵션을 `co_await` 앞 줄에서 만드세요. `co_await` 안에 `{...}` 목록을 적으면 컴파일러가 내부 오류로 멈춥니다.

## 리다이렉트

`ClientOptions::max_redirects`를 지정하면 301, 302, 303, 307, 308 응답의 `Location`을 따라갑니다. 기본값 0은 첫 응답을 그대로 반환합니다.

```cpp
auto response = co_await itda::http::get("http://example.com/", {.max_redirects = 5});
```

| 상황 | 동작 |
|---|---|
| 303, 또는 301·302에 대한 `POST` | 본문 없는 `GET`으로 바꿉니다. |
| 307, 308 | 메서드와 본문을 유지합니다. |
| 스킴, 호스트, 포트가 달라짐 | `Authorization`, `Cookie`, `Proxy-Authorization` 헤더와 클라이언트 인증서를 뺍니다. |
| `https`에서 `http`로, 또는 다른 스킴으로 | 따라가지 않고 그 응답을 반환합니다. |
| 횟수 초과 | 마지막 3xx 응답을 반환합니다. |

`timeout`은 따라가는 요청 전체에 적용합니다.

## TLS 세션 재사용

같은 서버에 다시 접속하면 이전 TLS 세션을 재사용해 핸드셰이크 비용을 줄입니다. 설정은 필요 없습니다. 인증서나 CA 파일이 바뀌면 새로 시작합니다. 서버가 OCSP 응답을 붙여 주거나 `require_ocsp`를 지정하면 해지 여부를 매번 확인하기 위해 재사용하지 않습니다.

## 응답 처리

- `Content-Length`, chunked, 연결 종료로 끝나는 본문을 처리합니다.
- 본문은 최대 `max_response_body`(기본 1 MiB)입니다. 넘으면 `std::runtime_error`를 던집니다. 본문은 전부 메모리에 담습니다.
- `HEAD` 응답과 204, 304 응답은 본문을 읽지 않습니다.
- [압축 모듈](01-install.md)이 없으면 압축을 요청하거나 해제하지 않습니다. `<ieum/itda/compress.hpp>`를 포함하면 `Accept-Encoding: gzip, deflate`를 보내고 본문을 풀어서 돌려줍니다. 이때 `Content-Encoding`과 `Content-Length` 헤더는 지웁니다. `max_response_body`는 푼 뒤의 크기에도 적용합니다. `Accept-Encoding`이나 `Range` 헤더를 직접 넣으면 받은 그대로 돌려줍니다.

## https

TLS 모듈을 빌드하고(`ITDA_TLS=ON`) `ieum::itda_tls`를 링크합니다. 소스에서 `<ieum/itda/tls.hpp>`를 포함하면 `https://` URL을 사용할 수 있습니다.

```cpp
#include <ieum/itda/tls.hpp>

auto response = itda::block_on(itda::http::get("https://example.com/"));
```

- 서버 인증서와 이름을 항상 검증합니다. 검증을 끄는 옵션은 없습니다.
- 자체 서명 인증서를 시험할 때는 `{.ca_file = "cert.pem"}`을 지정합니다.
- 최소 버전은 TLS 1.2, 기본 포트는 443입니다.

## 오류

| 상황 | 예외 |
|---|---|
| 잘못된 URL, 포트, 메서드, 헤더. TLS 모듈 없이 `https://` 사용 | `std::invalid_argument` |
| 접속 실패, 연결 끊김, 마감 지남, TLS 프로토콜 오류 | `std::system_error` |
| 이름 조회 실패, 잘못된 응답, 본문 초과, 인증서 검증 실패 | `std::runtime_error` |

```cpp
try {
    auto response = itda::block_on(itda::http::get(url, {.timeout = std::chrono::seconds(5)}));
} catch (const std::system_error &error) {
    if (error.code() == std::errc::timed_out) { /* 마감 */ }
}
```

## 제한 사항

- 파이프라이닝을 지원하지 않습니다.

## HTTP/2

`ClientOptions::http2`를 켜면 HTTP/2를 사용합니다. 기본은 꺼짐입니다.

```cpp
const itda::http::Client client({.http2 = true});
auto response = co_await client.get("https://example.com/");
```

- `https://`는 서버가 HTTP/2를 지원하면 사용하고, 아니면 HTTP/1.1을 사용합니다(ALPN).
- `http://`는 처음부터 HTTP/2로 보냅니다. HTTP/2를 받지 않는 서버에는 실패합니다.
- 같은 스레드에서 `Client`가 보내는 요청은 연결 하나를 함께 사용합니다. 연결을 처음 맺는 동안 동시에 보낸 요청은 각자 연결을 만듭니다. 서버가 허용하는 동시 요청 수(최대 100)를 넘어도 새 연결을 만듭니다.
- `http::get` 같은 함수는 요청마다 연결을 새로 맺으므로 얻는 것이 거의 없습니다.
- 서버 푸시는 받지 않으며, 트레일러는 버립니다.
- 상대 `Location`의 `.`과 `..`은 정리하지 않고 그대로 보냅니다.
- IPv6 주소는 `http://[::1]:8080/`처럼 대괄호로 씁니다.
- TLS 옵션으로 `crl_file`(폐기된 인증서 목록)을 지정할 수 있습니다. 서버가 보낸 OCSP 응답이 `revoked`이면 실패합니다. `require_ocsp`는 [OCSP](07-tls.md#ocsp-stapling)를 참고하세요.
- TLS 세션 재개를 지원하지 않습니다.
