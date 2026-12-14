# itda

## 개요

itda는 C++20 표준을 기반으로 개발한 네트워크 라이브러리이며, [IEUM](../../README.ko.md)에 속합니다. TCP 통신, HTTP 서버와 클라이언트, TLS, JSON 처리를 지원합니다. 이름은 "잇다"에서 왔습니다.

내부적으로 Linux의 epoll을 사용하는 이벤트 루프 구조로 다수의 연결을 처리합니다. 공개 API는 사용자가 참조와 포인터를 직접 관리하지 않도록 설계했습니다.

현재 개발 초기 단계이며 API가 변경될 수 있습니다. 지원 플랫폼은 Linux입니다.

## 사용 예

```cpp
#include <ieum/itda/http.hpp>

namespace itda = ieum::itda;
using itda::http::Request, itda::http::Response;

Response hello() { return Response::text("hello\n"); }
Response greet(Request request) { return Response::text("hello, " + request.param("name") + "\n"); }

int main() {
    itda::http::Router router;
    router.get("/", hello).get("/hello/:name", greet);
    itda::http::run(8080, router);
}
```

## 기능

| 영역 | 내용 |
|---|---|
| 코루틴 | `Async<T>`, epoll 이벤트 루프, io_uring (빌드 옵션) |
| TCP, UDP | `TcpListener`, `TcpStream`, `connect`, `UdpSocket`, Unix 도메인 소켓, 마감 시각 |
| HTTP 서버 | HTTP/1.1, 라우터, 미들웨어, CORS, 쿠키, 세션, 요청 수 제한, 파일 업로드(multipart), 스트리밍 요청 본문과 응답, 파일 서빙, 안전한 종료, 인증서 교체, 타임아웃, 요청 크기와 연결 수 제한, 멀티스레드 |
| HTTP/2 서버 | 기본으로 사용. HTTPS(ALPN)와 평문, 파일과 스트리밍 포함 ([지원 범위](docs/usage/11-http2.md)) |
| WebSocket 서버 | `ws://`, `wss://`, ping/pong, `Group`으로 여러 명에게 보내기, Origin 확인, 크기 제한 |
| HTTP 클라이언트 | `http://`, `https://`, HTTP/2 (선택), 연결 재사용, 리다이렉트, WebSocket |
| TLS | TLS 1.2, TLS 1.3 서버와 클라이언트, SNI, 클라이언트 인증서(mTLS), CRL, OCSP stapling, kTLS (선택, OpenSSL 3) |
| 비밀번호 | scrypt 해시와 확인 (TLS 모듈) |
| 압축 | 서버의 gzip 응답, 클라이언트의 gzip·deflate 해제, WebSocket permessage-deflate (선택, zlib) |
| JSON | 외부 의존성이 없는 `Json` 타입, 구조체 변환(`ITDA_JSON`) |

## 요구 사항

- Linux
- C++20 컴파일러 (GCC 13.3, clang 18.1.3에서 확인)
- OpenSSL 3 (TLS 모듈을 사용할 때)
- zlib (압축 모듈을 사용할 때)

## 문서

| 문서 | 내용 |
|---|---|
| [서버 만들기 가이드](docs/guide/README.md) | 첫 서버, REST API, 채팅, 파일 업로드, HTTPS, TCP, 합친 서버 |
| [사용법](docs/usage/README.md) | 설치, 서버, 클라이언트, TLS, JSON |
| [API 레퍼런스](docs/usage/06-api-reference.md) | 공개 타입과 함수 |
| [벤치마크](docs/benchmarks/README.md) | 비교 결과와 측정 방법 |
| [퍼징](docs/testing/fuzzing.md) | 대상, 결과, 퍼징하지 않은 범위 |
| [장시간 부하 시험](docs/testing/soak.md) | 4시간 동안의 메모리, fd, 연결 변화 |
| [확인하지 못한 것](docs/testing/untested.md) | 개발 환경에서 시험할 수 없었던 항목과 확인 방법 |

## 예제

예제 실행 파일은 `build/` 바로 아래에 생성됩니다.

| 실행 파일 | 포트 | 내용 |
|---|---|---|
| `echo_server` | 9000 | TCP echo |
| `tcp_line_server` | 9001 | 줄 단위 처리, 마감 시각 |
| `http_server` | 8080 | `http::run` |
| `http_router` | 8081 | 라우팅, 제한 |
| `http_run_async` | 8082 | 코루틴 핸들러 |
| `http_json` | 8083 | JSON, 스레드 2개 |
| `http_files public` | 8084 | 스트리밍, 파일 서빙 |
| `offload` | 8085 | 스레드 풀에 작업 넘기기 |
| `websocket_chat` | 8086 | WebSocket 에코, 채팅 |
| `http_client <URL>` | | HTTP 클라이언트 |
| `https_server cert.pem key.pem` | 8443 | HTTPS (`ITDA_TLS=ON`) |

## 구현 상태

| 상태 | 항목 |
|---|---|
| 지원합니다 | 위 [기능](#기능) 표의 항목 |
| 향후 지원 예정 | Linux 외 플랫폼 |

## 제한 사항

- [작업 취소](docs/usage/04-http-server.md#작업-취소)는 `co_await`에서 기다리는 핸들러에만 적용합니다. `co_await` 없이 계산하는 코드는 시간 제한으로도 멈추지 않습니다. 인터넷에 직접 노출하지 말고 리버스 프록시 뒤에서 사용하세요.
- 블로킹 호출은 이벤트 루프를 멈춥니다. [`itda::offload`](docs/usage/04-http-server.md#블로킹-작업-넘기기-itdaoffload)를 사용합니다.
- `http::Body`로 본문을 받는 핸들러에는 핸들러 실행 시간 제한이 적용되지 않습니다. 대신 조각마다의 시간 제한과 [최소 전송 속도](docs/usage/04-http-server.md#크기와-시간-제한)를 적용합니다.
- [세션](docs/usage/12-service.md#세션)과 [요청 수 제한](docs/usage/12-service.md#요청-수-제한)은 프로세스의 메모리에 둡니다. 다시 시작하면 사라지고 서버끼리 공유하지 않습니다.
- 압축은 `ITDA_ZLIB=ON`인 선택 모듈입니다. 서버는 [gzip](docs/usage/04-http-server.md#응답-압축)만 지원합니다(br, zstd 없음).
- HTTP 클라이언트는 응답 본문을 전부 메모리에 받습니다. HTTP/2는 `ClientOptions::http2`를 켜야 사용합니다. 최대 크기는 `ClientOptions::max_response_body`(기본 1 MiB)입니다.
- 파일의 내용은 페이지 캐시에 없으면 별도 스레드에서 읽습니다. 파일 열기와 경로 확인은 루프에서 합니다.
- 오류 응답을 보낸 직후 연결을 닫는 경우, 큰 본문을 전송 중인 클라이언트는 응답을 받지 못할 수 있습니다.
- `co_await` 없이 오래 계산하는 코드는 다른 작업에 실행 기회를 넘기지 않습니다. 한 연결의 읽기와 쓰기는 32번마다 다른 작업에 차례를 넘깁니다.

## 라이선스

[MIT](../../LICENSE)
