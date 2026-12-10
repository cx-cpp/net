# itda 사용법

itda를 가져다 쓰는 사람을 위한 문서입니다. 라이브러리 내부가 궁금하면 [학습 문서](../learn/README.md)와 [파일별 설명](../files/README.md)을 보세요.

| 순서 | 문서 | 내용 |
|---|---|---|
| 1 | [설치와 빌드](01-install.md) | 프로젝트에 넣는 방법, 요구 사항 |
| 2 | [Task와 EventLoop](02-tasks-and-loop.md) | 코루틴을 만들고 실행하는 법, 종료, 시그널 |
| 3 | [TCP](03-tcp.md) | 서버 소켓, 읽기와 쓰기, 타임아웃 |
| 4 | [HTTP 서버](04-http-server.md) | 핸들러, 요청과 응답, 라우팅, 제한 |
| 5 | [오류와 흔한 실수](05-errors-and-pitfalls.md) | 어디서 어떤 예외가 나는지, 지켜야 할 규칙 |
| 6 | [API 레퍼런스](06-api-reference.md) | 공개 타입과 함수 전체 |
| 7 | [TLS](07-tls.md) | HTTPS 서버, 인증서 준비, `TlsStream`, 오류와 제약 |
| 8 | [HTTP 클라이언트](08-http-client.md) | `http::get`, `post`, `fetch`, `block_on`, `connect`, https |
| 9 | [JSON](09-json.md) | `Json` 만들기, 읽기, 문자열 변환, 요청과 응답에서 쓰기 |

## 원칙: 참조와 포인터 없이

자주 쓰는 길에서는 참조, 포인터, `string_view`를 직접 다루지 않아도 됩니다.

| 하고 싶은 일 | 쓰는 것 |
|---|---|
| 요청 받기 | 핸들러가 `Request`를 **값으로** 받음 (서버가 이동시켜 주므로 복사 비용이 없음) |
| 헤더, 경로 매개변수, 쿼리 읽기 | `request.header("x")`, `param("id")`, `query("q")`가 `std::string`을 돌려줌 |
| 기다리기 | `co_await itda::sleep_for(200ms)`. `EventLoop &`를 넘길 필요가 없음 |
| 코루틴을 `main`에서 실행 | `itda::block_on(task)` |

헤더 하나(`#include <ieum/itda.hpp>`)로 task, 루프, TCP, HTTP가 모두 들어옵니다 (TLS 제외).

## 30초 시작

이 문서의 예제는 `namespace itda = ieum::itda;` 별칭을 쓴다고 보면 됩니다. 라이브러리는 별칭을 만들지 않으니 소스 맨 위에 직접 적으세요.

HTTP 서버 전체입니다 ([examples/http_server.cpp](../../examples/http_server.cpp)). 루프, 리스너, Ctrl-C 처리는 `http::run`이 해 줍니다.

```cpp
#include <ieum/itda/http.hpp>

int main() {
    itda::http::run(8080, [](const itda::http::Request &request) {
        if (request.target != "/") return itda::http::Response{.status = 404, .body = "not found\n"};
        return itda::http::Response{.headers = {{"Content-Type", "text/plain"}}, .body = "hello from itda\n"};
    });
}
```

```sh
g++ -std=c++20 -O2 -pthread -I libs/itda/include main.cpp libs/itda/src/{event_loop,tcp,http,http_client,json}.cpp -o server && ./server
curl http://127.0.0.1:8080/        # hello from itda
curl -i http://127.0.0.1:8080/x    # 404
```

코루틴(`co_await`)이 필요하거나 루프를 직접 다루고 싶으면 [HTTP 서버](04-http-server.md)의 낮은 수준 API(`http::serve`)를 쓰세요.

## 핵심 개념

| 개념 | 설명 |
|---|---|
| `Async<T>` | `co_await`로 이어 쓰는 코루틴. 만들기만 해서는 실행되지 않습니다 |
| `EventLoop` | 한 스레드에서 연결들을 돌리는 반복문. `spawn`으로 작업을 넣고 `run`으로 돌립니다 (`http::run`은 `threads`로 여러 개를 돌림) |
| `TcpListener`, `TcpStream` | 연결을 받는 소켓과 연결된 소켓 |
| `http::run` | 서버를 한 번에 띄우는 함수. 루프, 리스너, Ctrl-C 종료까지 처리 |
| `http::get`, `http::post` | HTTP 클라이언트. `itda::block_on`으로 바로 실행 |
| `http::serve` | `run`이 안에서 쓰는 낮은 수준 `Task`. 루프와 리스너를 직접 다룰 때 씀 |

## 지금 할 수 있는 것과 없는 것

| 있음 | 없음 |
|---|---|
| IPv4 TCP 서버와 `connect`, http와 https 클라이언트 | IPv6, UDP, Unix 소켓, 연결 재사용, 리다이렉트 |
| HTTP/1.0, 1.1 서버 (keep-alive, pipelining, chunked 요청), 스트리밍 응답, 파일 서빙 | HTTP/2, 스트리밍 요청 본문, 웹소켓 |
| 읽기와 쓰기 마감 시각, 연결 수 제한 | 작업 취소, 핸들러 실행 시간 제한 |
| TLS 1.2/1.3 서버와 https 클라이언트 (OpenSSL 3, 선택 모듈, [7](07-tls.md)) | 서버 쪽 SNI, ALPN, 클라이언트 인증서 |
| 스레드마다 이벤트 루프 (`http::run`의 `threads`) | 한 연결을 여러 스레드로 나누기, 작업을 다른 스레드에 맡기는 도구 |
| JSON 값 타입 ([9](09-json.md)) | 구조체 자동 변환 |

핸들러 실행 시간 제한이 없으므로 인터넷에 직접 노출하지 말고 리버스 프록시 뒤에서 쓰세요. TLS는 선택 모듈이며 [7. TLS](07-tls.md)에 있습니다.

## 요구 사항

- Linux (epoll, `accept4`, `eventfd`를 씁니다)
- C++20 컴파일러. GCC 13.3과 clang 18.1.3(Ubuntu 24.04)에서 빌드와 테스트를 확인했습니다. 다른 컴파일러와 버전은 확인하지 못했습니다.
- CMake 3.22 이상 (CMake를 쓸 때)
