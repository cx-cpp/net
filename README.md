# itda

**IEUM**의 첫 번째 라이브러리로, C++20 코루틴 기반 네트워크 라이브러리입니다 (Linux, epoll). 초기 개발 단계이며 API는 바뀔 수 있습니다. 이름은 "잇다(연결하다)"에서 왔습니다. 빌드와 설치는 [IEUM 루트 README](../../README.md)에 있습니다.

```cpp
#include <ieum/itda/http.hpp>

namespace itda = ieum::itda;   // 별칭은 직접 만듭니다. 이 문서의 나머지 예제도 같습니다

int main() {
    itda::http::run(8080, [](const itda::http::Request &) { return itda::http::Response{.body = "hello from itda\n"}; });
}
```

HTTP 서버는 이 정도면 됩니다 ([http_server.cpp](examples/http_server.cpp)). 요청은 값으로 받고, 헤더와 쿼리는 `std::string`으로 읽으므로 참조나 포인터를 다룰 일이 없습니다. 클라이언트도 한 줄이고, JSON과 멀티스레드도 옵션 하나입니다.

```cpp
auto response = itda::block_on(itda::http::get("http://127.0.0.1:8080/"));          // https://는 ieum/itda/tls.hpp를 포함하면 됨
itda::http::run({.port = 8080, .threads = 4}, [](itda::http::Request request) {      // 스레드 4개
    return itda::http::Response::json(itda::Json{{"hello", request.json()["name"].as_string()}});
});
```

코루틴으로 TCP를 직접 다루는 낮은 수준 API도 있습니다.

```cpp
itda::Task<> session(itda::TcpStream stream) {
    std::array<std::byte, 4096> buffer;
    while (auto n = co_await stream.read_some(buffer)) co_await stream.write_all(std::span(buffer).first(n));
}
```

전체 예제: [examples/echo_server.cpp](examples/echo_server.cpp)

## 빌드와 사용

저장소 루트에서 `cmake -S . -B build && cmake --build build`로 빌드하고 `ctest --test-dir build`로 테스트합니다. 내 프로젝트에서 쓰는 방법은 [사용법](docs/usage/README.md)에 있습니다. `cmake --install` 뒤 `find_package(ieum COMPONENTS itda)`, `add_subdirectory`/`FetchContent`, `g++`로 소스 직접 컴파일 중에서 고르면 되고, 소스에서는 `#include <ieum/itda.hpp>` 하나면 됩니다. 예제 실행 파일은 `build/` 바로 아래에 놓입니다.

```sh
./build/echo_server        # 127.0.0.1:9000
./build/http_server        # http://127.0.0.1:8080 (http::run 한 줄 진입점)
./build/http_run_async     # http://0.0.0.0:8082 (코루틴 핸들러)
./build/http_client http://127.0.0.1:8080/   # HTTP 클라이언트
./build/http_json          # http://127.0.0.1:8083 (JSON, 스레드 2개)
./build/http_router        # http://127.0.0.1:8081 (라우팅, 제한, Ctrl-C 종료)
./build/tcp_line_server    # 127.0.0.1:9001 (마감 시각, 줄 단위)
./build/https_server cert.pem key.pem   # https://127.0.0.1:8443 (-DITDA_TLS=ON 필요)
```

## 로드맵

- [x] `Task` 코루틴, epoll 이벤트 루프, TCP 서버
- [x] HTTP/1.1 서버 (keep-alive, pipelining, chunked 요청)
- [x] 벤치마크 ([방법과 결과](docs/benchmarks/README.md))
- [x] 한 줄 진입점 `http::run`
- [x] 참조와 포인터 없는 API (값으로 받는 핸들러, `sleep_for`, `std::string` 접근자), 쿼리 문자열
- [x] `connect`, http:// 클라이언트, `block_on`
- [x] 통합 헤더 `ieum/itda.hpp`, `cmake --install`과 `find_package(ieum COMPONENTS itda)`
- [x] `Json` 값 타입, `request.json()`, `Response::json(Json)`
- [x] 멀티스레드 서버 (`Options::threads`, 스레드마다 루프와 `SO_REUSEPORT` 리스너)
- [x] https 클라이언트 (인증서와 이름 검증, SNI)
- [x] `http::Router` (경로 매개변수, 405/404)와 `Response::text/html/json/redirect` 헬퍼
- [x] TLS 서버 (OpenSSL, 선택 모듈 `-DITDA_TLS=ON`)
- [ ] TLS 확장: 서버 쪽 SNI, ALPN, 클라이언트 인증서, kTLS
- [ ] HTTP/2, io_uring
- [ ] 백엔드 라이브러리, 백엔드 플랫폼

## 현재 한계

- IPv4만 지원. 클라이언트는 연결 재사용과 리다이렉트가 없음. 이름 조회(`getaddrinfo`)가 루프를 막음
- 작업 취소 없음, 핸들러 실행 시간은 제한하지 않음
- 한 연결은 한 스레드에서 처리됨. 서버는 `threads`로 스레드마다 루프를 두지만 작업을 다른 스레드에 맡기는 도구는 없음. 핸들러가 공유하는 상태는 직접 보호해야 함
- 핸들러 실행 시간 제한이 없으므로 인터넷에 직접 노출하지 말 것 (리버스 프록시 뒤에서 사용). TLS는 선택 모듈이며 서버 쪽 SNI, ALPN, 클라이언트 인증서는 아직 없음
- 스트리밍 응답 미지원 (응답은 한 번에 메모리에 만들어 보냄)
- 오류 응답 직후 연결을 닫아, 큰 본문을 보내던 클라이언트는 응답을 못 받을 수 있음
- 데이터가 계속 준비된 연결은 다른 작업에 실행 기회를 넘기지 않음
- GCC 13.3과 clang 18.1.3에서 확인함. CI 워크플로(GitHub Actions)는 아직 GitHub에서 실행해 보지 않음

## 문서

사용법: [docs/usage](docs/usage/README.md) · 학습 문서: [docs/learn](docs/learn/README.md) · 파일별 설명: [docs/files](docs/files/README.md) · 벤치마크: [docs/benchmarks](docs/benchmarks/README.md) · 기여 방법: [CONTRIBUTING.md](../../CONTRIBUTING.md) · 라이선스: [MIT](../../LICENSE)
