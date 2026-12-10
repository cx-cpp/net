# 7. TLS

HTTPS 서버를 띄우는 방법입니다. TLS는 선택 모듈이며 OpenSSL 3이 필요합니다. 개념은 [학습 10](../learn/10-tls.md), 코드 구조는 [파일별 설명](../files/tls.md)입니다.

## 준비

### 1. OpenSSL 3 개발 파일

```sh
sudo apt-get install -y libssl-dev      # Ubuntu 24.04는 OpenSSL 3.0.13
```

### 2. 빌드에 넣기

CMake (이 저장소에서 예제와 테스트까지):

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DITDA_TLS=ON
cmake --build build
./build/https_server cert.pem key.pem      # https://127.0.0.1:8443
```

내 프로젝트의 CMake에서는 `add_subdirectory(itda)` 전에 옵션을 켜고 `ieum::itda_tls`에 링크합니다.

```cmake
set(ITDA_TLS ON)
add_subdirectory(third_party/itda)
target_link_libraries(myapp PRIVATE ieum::itda_tls)     # ieum::itda와 OpenSSL을 함께 끌어옵니다
```

`g++`로 직접 컴파일할 때는 `libs/itda/src/*.cpp`에 `tls.cpp`가 들어 있으므로 OpenSSL만 더 링크합니다 (확인함).

```sh
g++ -std=c++20 -O2 -pthread -I libs/itda/include main.cpp libs/itda/src/*.cpp -lssl -lcrypto -o server
```

`ITDA_TLS`를 켜지 않고 `ieum/itda/tls.hpp`를 쓰면 `tls.cpp`가 빌드되지 않아 링크 오류가 납니다.

### 3. 인증서와 키 (PEM)

**시험용 자체 서명 인증서** (확인함). SAN을 넣어야 `curl --cacert`로 검증할 수 있습니다.

```sh
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes \
  -keyout key.pem -out cert.pem -days 30 -subj "/CN=localhost" \
  -addext "subjectAltName=DNS:localhost,IP:127.0.0.1"
chmod 600 key.pem
```

**실제 서비스**는 인증 기관이 발급한 인증서를 씁니다. 서버 인증서 **다음에 중간 인증서를 이어 붙인 체인 파일**(흔히 `fullchain.pem`)과 개인 키(`privkey.pem`)를 넘기세요.

| 주의 | 설명 |
|---|---|
| 암호 없는 키만 | 암호가 걸린 키는 OpenSSL이 터미널에서 암호를 묻습니다 (확인함). 서버에서는 쓸 수 없습니다 |
| 형식 | PEM만. DER, PKCS#12(`.p12`)는 `openssl`로 PEM으로 바꿔서 쓰세요 |
| 갱신 | 인증서를 바꾸면 **서버를 다시 시작**해야 합니다 |

## 가장 쉬운 방법: `http::serve_tls`

`http::serve`와 같은 모양이고 `TlsContext` 하나만 더 받습니다. 전체 예제는 [examples/https_server.cpp](../../examples/https_server.cpp)입니다.

```cpp
#include <ieum/itda/tls.hpp>

itda::Async<itda::http::Response> handle(const itda::http::Request &) {
    co_return itda::http::Response{.body = "hello over tls\n"};
}

int main() {
    itda::EventLoop loop;
    itda::TlsContext context("cert.pem", "key.pem");           // 체인 파일, 키 파일
    itda::TcpListener listener(loop, "127.0.0.1", 8443);
    loop.spawn(itda::http::serve_tls(loop, listener, context, handle));
    loop.run();
}
```

확인하기 (모두 확인함):

```sh
curl -k https://127.0.0.1:8443/                          # 인증서 검증 끔
curl --cacert cert.pem https://localhost:8443/           # 인증서 검증 (SAN 필요)
curl -k --tls-max 1.2 https://127.0.0.1:8443/            # TLS 1.2로 접속
openssl s_client -connect 127.0.0.1:8443 -CAfile cert.pem   # 인증서와 협상 내용 보기
```

`serve_tls`의 매개변수는 `serve`에 `TlsContext`가 추가된 것입니다.

```cpp
Async<> serve_tls(EventLoop &, TcpListener &, TlsContext &, Handler, Timeouts = {}, Limits = {});
```

| 항목 | 설명 |
|---|---|
| `TlsContext` | `loop.run()`이 도는 동안 살아 있어야 합니다. `serve_tls`는 참조로 받고 연결을 받을 때마다 읽습니다 |
| `Timeouts::handshake` | 핸드셰이크 마감 (기본 10초). 연결만 하고 말이 없는 클라이언트를 이 시간 뒤에 끊습니다. 평문 `serve`는 이 값을 쓰지 않습니다 |
| 나머지 `Timeouts`, `Limits` | `serve`와 같음. 핸드셰이크가 끝난 뒤에 적용됩니다 |
| 연결 수 제한 | 핸드셰이크 중인 연결도 `max_connections`에 **포함**됩니다 |

## 낮은 수준: `TlsStream`

HTTP 말고 직접 만든 프로토콜을 TLS로 보낼 때 씁니다 (확인함: 컴파일과 에코 동작). `TcpStream`을 받아서 `TlsStream`으로 감싸고, 핸드셰이크한 뒤 평소처럼 `read_some`과 `write_all`을 씁니다.

```cpp
itda::Async<> session(itda::TcpStream tcp, itda::TlsContext &context) {
    try {
        itda::TlsStream stream(std::move(tcp), context);
        co_await stream.handshake(itda::Clock::now() + std::chrono::seconds(5));
        std::array<std::byte, 4096> buffer;
        while (auto n = co_await stream.read_some(buffer)) co_await stream.write_all(std::span(buffer).first(n));
    } catch (const std::system_error &) {}
}
```

| 항목 | 설명 |
|---|---|
| 핸드셰이크 | **항상** `handshake()`를 먼저 `co_await`하세요. 건너뛰면 OpenSSL이 첫 읽기에서 암묵적으로 핸드셰이크할 수 있지만 마감이 적용되지 않고, 종료할 때 close_notify도 보내지 않습니다 (코드 기준 추론, **미확인**) |
| `read_some` | 0은 상대가 닫음 (close_notify든 그냥 소켓 종료든). `TcpStream`과 같은 규칙 |
| `write_all` | 전부 보낼 때까지 반복. 상대가 이미 정상 종료했으면 `broken_pipe` |
| 이동 불가 | `TlsStream`은 옮기거나 복사할 수 없습니다. 코루틴 안의 지역 변수로 두세요 |
| 소멸 | 정상 상태면 close_notify를 한 번 보내고 소켓을 닫습니다 |
| 마감 | 세 함수 모두 `Deadline`을 받고 지나면 `timed_out` |

## https 클라이언트

`http::get("https://...")`는 이 모듈이 처리합니다. 사용법과 인증서 검증 규칙은 [8장](08-http-client.md#https)에 있습니다. 직접 쓰려면 클라이언트용 `TlsContext`와 이름을 받는 `TlsStream` 생성자를 씁니다.

```cpp
itda::TlsContext context(itda::TlsContext::client);                 // 시스템 인증서 저장소
itda::TlsContext pinned(itda::TlsContext::client, "ca.pem");        // 이 PEM 파일의 인증서만 믿음
itda::TcpStream tcp = co_await itda::connect("example.com", 443, deadline);
itda::TlsStream stream(std::move(tcp), context, "example.com");     // SNI를 보내고 이 이름으로 검증
co_await stream.handshake(deadline);                                 // 검증 실패는 std::runtime_error
```

`TlsContext`는 여러 스레드가 함께 써도 됩니다. `TlsStream`은 서버용과 같은 `read_some`, `write_all`을 씁니다.

## 오류

| 어디서 | 상황 | 던지는 것 |
|---|---|---|
| `TlsContext(...)` | 파일이 없음, 인증서와 키가 안 맞음, 암호 걸린 키, 형식 오류 | `std::runtime_error` (`itda: loading the certificate and key: error:...`) |
| `TlsContext(TlsContext::client, ca_file)` | 믿을 인증서 파일을 읽지 못함 | `std::runtime_error` (`itda: loading the trusted certificates: ...`) |
| `TlsStream(...)` | 메모리 부족 | `std::bad_alloc` |
| `handshake` (클라이언트) | 서버 인증서 검증 실패: 만료, 모르는 발급자, 이름 불일치 | `std::runtime_error` (`itda: tls certificate verification failed: ...`) |
| `handshake` | 마감이 지남 | `std::system_error`, `std::errc::timed_out` |
| `handshake` | 클라이언트가 중간에 닫음 | `std::system_error`, `std::errc::connection_reset` |
| `handshake`, `read_some`, `write_all` | 프로토콜 오류 (평문 접속, 지원하지 않는 버전, 잘못된 레코드) | `std::system_error`, `std::errc::protocol_error` |
| `read_some`, `write_all` | 소켓 오류 | `std::system_error`(`errno`) |
| `write_all` | 상대가 이미 close_notify를 보냄 | `std::system_error`, `std::errc::broken_pipe` |

`serve_tls`는 이 오류들을 모두 스스로 처리해 연결만 조용히 닫고 로그를 남기지 않습니다. 로그가 필요하면 `TlsStream`을 직접 쓰는 낮은 수준 방식으로 `catch`에서 남기세요.

## 흔한 실수와 제약

1. **같은 포트에서 평문과 TLS를 함께 받을 수 없습니다.** 포트마다 리스너를 따로 만들고, 필요하면 `serve`와 `serve_tls`를 각각 `spawn`하세요. TLS 포트에 `http://`로 접속하면 응답 없이 닫힙니다 (curl 종료 코드 56, 확인함).
2. **연결 수 제한에 걸려도 503을 보내지 않습니다.** 평문 `serve`는 `503`과 `Retry-After`를 보내지만, TLS 포트에서 평문 응답을 보내면 클라이언트가 해석하지 못하므로 그냥 닫습니다.
3. **`http::run`에는 TLS 옵션이 없습니다.** 루프와 리스너를 직접 만드는 `serve_tls`를 쓰세요 (현재 작업 트리 기준).
4. **인증서를 갱신하면 재시작.** 재적재 기능은 없습니다.
5. **핸드셰이크는 비쌉니다.** 한 코어에서 요청마다 새 연결을 맺으면 초당 약 2천 건이 한계였습니다 ([학습 10.10](../learn/10-tls.md#1010-참고-측정)). 클라이언트가 keep-alive를 쓰게 하세요. 핸드셰이크 속도 제한은 없습니다.
6. **여전히 직접 노출하지 마세요.** TLS가 있어도 핸들러 실행 시간 제한이 없습니다 ([학습 6](../learn/06-security.md)). 리버스 프록시 뒤를 권합니다.
7. **자체 서명 인증서는 시험용입니다.** 브라우저와 클라이언트가 거부합니다. 시험할 때는 `curl -k`나 `--cacert`를 쓰세요.

## 지원하는 것과 아직 없는 것

| 있음 | 없음 (다음 단계) |
|---|---|
| TLS 1.2, 1.3 서버와 클라이언트 | SNI (서버가 호스트 이름별 인증서를 고르기) |
| PEM 인증서 체인과 개인 키 | ALPN, HTTP/2 |
| 핸드셰이크 마감, 재협상 거부 | 클라이언트 인증서 (mTLS) |
| `serve_tls`, `TlsStream` | kTLS, 인증서 재적재, 핸드셰이크 속도 제한 |
| | 클라이언트 인증서를 내는 쪽의 mTLS (클라이언트가 인증서를 보내기) |
| | 암호 목록, 세션 재개 설정 (OpenSSL 기본값) |

이유와 구현 메모는 [학습 10.12](../learn/10-tls.md#1012-다음-단계)에 있습니다.
