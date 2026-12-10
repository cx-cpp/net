# itda

itda는 C++20 코루틴 기반 네트워크 라이브러리입니다. [IEUM](../../README.md) 컬렉션의 첫 번째 라이브러리입니다. Linux의 epoll을 사용합니다. 이름은 "잇다(연결하다)"에서 왔습니다.

현재 개발 초기 단계이며 API가 변경될 수 있습니다. 빌드와 설치 방법은 [IEUM 루트 README](../../README.md)에 있습니다.

## 기능

- 코루틴 `Task`와 epoll 이벤트 루프
- TCP 서버와 클라이언트 (`TcpListener`, `TcpStream`, `connect`)
- HTTP/1.1 서버: keep-alive, pipelining, chunked 요청, 타임아웃, 요청 크기 제한, 연결 수 제한
- HTTP 라우터: 경로 매개변수, 405와 404 응답
- HTTP 클라이언트: `http://`과 `https://`
- 멀티스레드 서버: 스레드마다 이벤트 루프와 `SO_REUSEPORT` 리스너
- 스트리밍 응답(`Response::stream`)과 파일 서빙(`Response::file`, `Router::files`)
- 쿼리 문자열 해석과 응답 헬퍼: `Response::text`, `html`, `json`, `redirect`
- 의존성 없는 `Json` 값 타입
- TLS 모듈 (OpenSSL 3, 선택): 서버와 클라이언트
- 핸들러 인자는 값으로 전달합니다. 헤더와 쿼리는 `std::string`으로 반환합니다. 참조나 포인터를 다룰 필요가 없습니다.

## 요구 사항

- C++20을 지원하는 컴파일러 (GCC 13.3, clang 18.1.3에서 확인)
- Linux
- OpenSSL 3 (TLS 모듈을 사용할 때만 필요)

## 사용 예

HTTP 서버를 시작합니다. 전체 코드는 [http_server.cpp](examples/http_server.cpp)에 있습니다.

```cpp
#include <ieum/itda/http.hpp>

namespace itda = ieum::itda;   // 별칭은 사용하는 쪽에서 선언합니다. 이 문서의 나머지 예제도 같습니다.

int main() {
    itda::http::run(8080, [](const itda::http::Request &) {
        return itda::http::Response{.body = "hello from itda\n"};
    });
}
```

HTTP 클라이언트 요청과 JSON, 멀티스레드 서버입니다. `https://` 주소는 `<ieum/itda/tls.hpp>`를 포함하면 사용할 수 있습니다.

```cpp
auto response = itda::block_on(itda::http::get("http://127.0.0.1:8080/"));

itda::http::run({.port = 8080, .threads = 4}, [](itda::http::Request request) {
    return itda::http::Response::json(itda::Json{{"hello", request.json()["name"].as_string()}});
});
```

코루틴으로 TCP를 직접 다루는 API입니다. 전체 코드는 [echo_server.cpp](examples/echo_server.cpp)에 있습니다.

```cpp
itda::Async<> session(itda::TcpStream stream) {
    std::array<std::byte, 4096> buffer;
    while (auto n = co_await stream.read_some(buffer)) co_await stream.write_all(std::span(buffer).first(n));
}
```

## 빌드

저장소 루트에서 빌드하고 테스트합니다.

```sh
cmake -S . -B build && cmake --build build
ctest --test-dir build
```

내 프로젝트에서 사용하는 방법은 [사용법](docs/usage/README.md)에 있습니다. `cmake --install` 후 `find_package(ieum COMPONENTS itda)`, `add_subdirectory` 또는 `FetchContent`, `g++`로 소스 직접 컴파일 중에서 선택합니다. 소스에서는 `#include <ieum/itda.hpp>` 하나로 TLS를 제외한 모든 기능을 포함합니다.

## 예제

예제 실행 파일은 `build/` 바로 아래에 생성됩니다.

```sh
./build/echo_server        # 127.0.0.1:9000
./build/http_server        # http://127.0.0.1:8080, http::run
./build/http_run_async     # http://0.0.0.0:8082, 코루틴 핸들러
./build/http_client http://127.0.0.1:8080/
./build/http_files public  # http://127.0.0.1:8084, 스트리밍과 파일 서빙
./build/http_json          # http://127.0.0.1:8083, JSON, 스레드 2개
./build/http_router        # http://127.0.0.1:8081, 라우팅, 제한, Ctrl-C 종료
./build/tcp_line_server    # 127.0.0.1:9001, 마감 시각, 줄 단위
./build/https_server cert.pem key.pem   # https://127.0.0.1:8443, -DITDA_TLS=ON 필요
```

## 구현 상태

구현 완료:

- `Task` 코루틴, epoll 이벤트 루프, TCP 서버
- HTTP/1.1 서버, `http::run`, `http::Router`, 응답 헬퍼
- `connect`, HTTP 클라이언트(`http://`, `https://`), `block_on`
- 스트리밍 응답, 파일 서빙
- `Json` 값 타입, `request.json()`, `Response::json(Json)`
- 멀티스레드 서버 (`Options::threads`)
- TLS 모듈 (`-DITDA_TLS=ON`): 서버, 클라이언트(인증서와 이름 검증, SNI)
- 통합 헤더 `ieum/itda.hpp`, `cmake --install`, `find_package(ieum COMPONENTS itda)`
- 벤치마크 ([방법과 결과](docs/benchmarks/README.md))

향후 지원 예정:

- TLS 확장: 서버 쪽 SNI, ALPN, 클라이언트 인증서, kTLS
- HTTP/2, io_uring
- 백엔드 라이브러리, 백엔드 플랫폼

## 제한 사항

- IPv4만 지원합니다.
- HTTP 클라이언트는 연결 재사용과 리다이렉트를 지원하지 않습니다.
- 이름 조회(`getaddrinfo`)는 이벤트 루프를 블로킹합니다.
- 핸들러가 같이 쓰는 객체는 `itda::State<App> app;`으로 만들어 넘깁니다.
- 블로킹 작업은 `co_await itda::offload(pool, 작업)`으로 [dure](../dure/README.md)의 스레드 풀에 넘길 수 있습니다.
- 작업 취소를 지원하지 않습니다. 핸들러 실행 시간을 제한하지 않습니다.
- 한 연결은 한 스레드에서 처리합니다. 핸들러 사이에 공유하는 상태는 직접 보호해야 합니다.
- 요청 본문의 스트리밍 수신을 지원하지 않습니다.
- 파일 서빙은 `Range` 요청과 캐시 헤더를 지원하지 않습니다. 파일 읽기는 이벤트 루프를 블로킹합니다.
- 오류 응답을 보낸 직후 연결을 닫습니다. 큰 본문을 전송 중인 클라이언트는 응답을 받지 못할 수 있습니다.
- 데이터가 계속 준비되는 연결은 다른 작업에 실행 기회를 넘기지 않습니다.
- 핸들러 실행 시간 제한이 없으므로 인터넷에 직접 노출하지 말고 리버스 프록시 뒤에서 사용하십시오.

## 문서

- [사용법](docs/usage/README.md)
- [학습 문서](docs/learn/README.md)
- [파일별 설명](docs/files/README.md)
- [벤치마크](docs/benchmarks/README.md)
- [기여 방법](../../CONTRIBUTING.md)

## 라이선스

[MIT](../../LICENSE)
