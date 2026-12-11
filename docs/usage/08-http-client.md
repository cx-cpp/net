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

`Host`, `Content-Length`, `Transfer-Encoding`, `Connection`은 클라이언트가 설정하므로 지정할 수 없습니다.

## 응답 처리

- `Content-Length`, chunked, 연결 종료로 끝나는 본문을 처리합니다.
- 본문은 최대 1 MiB입니다.
- `HEAD` 응답과 204, 304 응답은 본문을 읽지 않습니다.
- 압축을 요청하거나 해제하지 않습니다.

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

- 요청마다 새로 접속합니다. 연결 재사용을 지원하지 않습니다.
- 리다이렉트를 따라가지 않습니다. `Location` 헤더를 직접 읽습니다.
- IPv6 주소는 `http://[::1]:8080/`처럼 대괄호로 씁니다.
- 이름 조회는 이벤트 루프를 블로킹합니다.
- 클라이언트 인증서와 TLS 세션 재개를 지원하지 않습니다.
