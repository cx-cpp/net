# 8. HTTP 클라이언트

`#include <ieum/itda/http.hpp>`로 `itda::http`의 `get`, `post`, `fetch`를 씁니다. `Async<Response>`를 돌려주므로 서버처럼 코루틴 안에서 `co_await`하거나, `main`에서는 `itda::block_on`으로 바로 실행합니다.

## 가장 쉬운 방법

```cpp
#include <ieum/itda/http.hpp>
#include <cstdio>

int main() {
    auto response = itda::block_on(itda::http::get("http://127.0.0.1:8080/hello?name=amy"));
    std::printf("%d %s\n", response.status, response.body.c_str());
}
```

([examples/http_client.cpp](../../examples/http_client.cpp): `./build/http_client http://127.0.0.1:8080/`)

코루틴 안에서는 그대로 `co_await`합니다.

```cpp
itda::Async<> job() {
    auto created = co_await itda::http::post("http://127.0.0.1:8081/echo", R"({"a":1})", {.headers = {{"Content-Type", "application/json"}}});
    auto answer = co_await itda::http::get("http://127.0.0.1:8081/hello/amy");
}
```

## 함수

| 함수 | 설명 |
|---|---|
| `get(url, options = {})` | `GET` |
| `post(url, body, options = {})` | `POST`. `Content-Length`를 자동으로 붙입니다 |
| `fetch(method, url, body = {}, options = {})` | 아무 메서드. `PUT`, `PATCH`, `DELETE`, `HEAD` 등 |

반환값은 서버의 `Response`와 같은 타입입니다: `status`, `headers`, `body`. 헤더는 `response.header("content-type")`처럼 대소문자 구분 없이 `std::string`으로 읽고, 없으면 두 번째 인자(기본 빈 문자열)를 돌려줍니다.

## ClientOptions

| 필드 | 기본값 | 설명 |
|---|---|---|
| `timeout` | 30초 | 접속, 요청 전송, 응답 수신을 합친 **전체** 마감 |
| `headers` | 없음 | 추가할 요청 헤더 |
| `ca_file` | 빈 문자열 | https 전용. 믿을 인증서(CA)가 든 PEM 파일. 비우면 시스템 인증서 저장소를 씁니다 |

`Host`, `Content-Length`, `Transfer-Encoding`, `Connection`은 클라이언트가 직접 정하므로 넣으면 `std::invalid_argument`입니다. 헤더 이름이나 값에 제어 문자(CR/LF 등)가 있어도 마찬가지입니다(헤더 주입 방지).

## 동작과 한계

| 항목 | 내용 |
|---|---|
| 프로토콜 | `http://host[:포트]/경로?쿼리`와 `https://...`. https는 TLS 모듈이 필요합니다 ([아래](#https)) |
| 연결 | 요청마다 새로 접속하고 `Connection: close`로 보냅니다. 연결 재사용(풀)은 없습니다 |
| 리다이렉트 | 따라가지 않습니다. 301/302 응답이 그대로 돌아오고 `Location` 헤더는 직접 읽습니다 |
| 응답 본문 | `Content-Length`, `Transfer-Encoding: chunked`, 연결이 닫힐 때까지 읽기 세 가지를 처리합니다. 크기는 `http::max_body_size`(1 MiB)까지이고 넘으면 `std::runtime_error`입니다 |
| 본문 없는 응답 | `HEAD` 요청과 204, 304, 1xx는 본문을 읽지 않습니다. 중간의 `100 Continue` 같은 1xx는 건너뜁니다 |
| 이름 조회 | `getaddrinfo`를 쓰므로 **루프를 막습니다**. 서버 안에서 쓸 때는 주소나 `localhost`를 권장합니다 |
| 압축 | 요청하지도 풀지도 않습니다 |
| IPv6 | 지원하지 않습니다 (`[::1]` 형식 URL은 `std::invalid_argument`) |

## https

```cpp
#include <ieum/itda/tls.hpp>        // 이 헤더를 포함하는 것이 https를 켭니다
auto response = itda::block_on(itda::http::get("https://example.com/"));
```

- 빌드에 TLS 모듈을 넣어야 합니다: `-DITDA_TLS=ON`으로 빌드하고 `ieum::itda_tls`를 링크 ([7장](07-tls.md)). 소스에서는 `ieum/itda/tls.hpp`를 한 번 포함하면 `http::get`, `post`, `fetch`가 `https://` URL을 엽니다. 포함하지 않으면 `std::invalid_argument("itda: https needs the TLS module ...")`입니다.
- **서버 인증서와 이름을 항상 검사합니다.** 검증을 끄는 옵션은 없습니다. 실패하면 `std::runtime_error("itda: tls certificate verification failed: <이유>")`입니다 (만료, 모르는 발급자, 이름 불일치 등).
- 이름 검사는 URL의 호스트로 합니다. 호스트가 주소(`127.0.0.1`)면 인증서에 그 **주소**가 들어 있어야 하고, 이름이면 인증서의 이름(SAN, 없으면 CN)과 맞아야 합니다. SNI도 이름일 때 보냅니다.
- 믿을 인증서는 기본적으로 시스템 저장소입니다. 자체 서명 서버를 시험하려면 `ca_file`에 그 인증서 PEM을 주세요: `http::get(url, {.ca_file = "cert.pem"})`.
- 최소 TLS 1.2입니다. 포트를 생략하면 443입니다. `timeout`은 접속, 핸드셰이크, 요청, 응답을 합친 전체 마감입니다.
- 서버 쪽과 달리 클라이언트 인증서(mTLS)와 세션 재개는 없습니다.

## 오류

| 상황 | 던지는 것 |
|---|---|
| URL이 http://나 https://가 아님, 포트 범위 밖, 잘못된 메서드나 헤더, https인데 TLS 모듈이 없음 | `std::invalid_argument` |
| 접속 거절, 연결 끊김, 마감 지남(`std::errc::timed_out`), TLS 프로토콜 오류(`std::errc::protocol_error`) | `std::system_error` |
| 이름을 못 찾음, 응답이 규칙을 어김, 본문이 모자란 채 끊김, 본문이 너무 큼, **인증서 검증 실패**, `ca_file`을 못 읽음 | `std::runtime_error` |

```cpp
try {
    auto response = itda::block_on(itda::http::get(url, {.timeout = std::chrono::seconds(5)}));
} catch (const std::system_error &error) {
    if (error.code() == std::errc::timed_out) { /* 마감 */ }
}
```

## TCP를 직접 쓰기: `connect`

HTTP가 아니라 다른 프로토콜이라면 `itda::connect(host, port, deadline)`로 `TcpStream`을 받아 `read_some`, `write_all`을 씁니다 ([3장](03-tcp.md#connect-서버에-접속하기)).
