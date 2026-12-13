# itda 사용법

## 개요

itda는 C++20 표준을 기반으로 개발한 네트워크 라이브러리입니다. TCP 통신, HTTP 서버와 클라이언트, TLS, JSON 처리를 지원합니다.

입출력은 이벤트 루프(event loop)를 기반으로 처리합니다. 이벤트 루프는 여러 연결의 입출력 준비 상태를 감시하고, 준비된 연결의 작업을 실행하는 반복 구조입니다. 대기가 필요한 작업은 코루틴(coroutine)으로 작성합니다. 코루틴은 실행을 중단했다가 이어서 실행할 수 있는 함수입니다.

공개 API는 사용자가 참조와 포인터를 직접 관리하지 않도록 설계했습니다.

## 최소 예제

```cpp
#include <ieum/itda/http.hpp>

namespace itda = ieum::itda;
using itda::http::Response;

Response hello() { return Response::text("hello\n"); }

int main() {
    itda::http::run(8080, hello);
}
```

```console
$ curl localhost:8080/
hello
```

이 문서의 예제는 별칭 `namespace itda = ieum::itda;`를 사용합니다. 라이브러리는 별칭을 선언하지 않습니다.

## 목차

서버를 처음 만든다면 [서버 만들기 가이드](../guide/README.md)부터 읽으세요.

| 문서 | 내용 |
|---|---|
| [1. 설치와 빌드](01-install.md) | 프로젝트에 추가하는 방법, CMake 옵션 |
| [2. Async와 EventLoop](02-tasks-and-loop.md) | 코루틴 작성과 실행, 종료 |
| [3. TCP](03-tcp.md) | `TcpListener`, `TcpStream`, `connect`, 마감 시각 |
| [4. HTTP 서버](04-http-server.md) | 핸들러, 라우터, 요청과 응답, 제한 |
| [5. 오류 처리](05-errors-and-pitfalls.md) | 예외 목록, 주의 사항 |
| [6. API 레퍼런스](06-api-reference.md) | 공개 타입과 함수 |
| [7. TLS](07-tls.md) | HTTPS 서버, `TlsStream` |
| [8. HTTP 클라이언트](08-http-client.md) | `get`, `post`, `fetch` |
| [9. JSON](09-json.md) | `Json` 타입 |
| [10. WebSocket](10-websocket.md) | 핸들러, 보내기, 제한 |
| [11. HTTP/2](11-http2.md) | HTTPS 실행, 지원 범위 |
| [12. 서비스에서 쓰는 기능](12-service.md) | 미들웨어, CORS, 요청 수 제한, 세션, 비밀번호, 업로드, 접근 로그와 메트릭, 종료, 인증서 교체 |

## 지원 범위

| 영역 | 지원 | 미지원 |
|---|---|---|
| 전송 | IPv4, IPv6의 TCP와 UDP, Unix 도메인 소켓(스트림) | UDP 멀티캐스트·브로드캐스트, Unix 데이터그램 |
| HTTP 서버 | HTTP/1.0, HTTP/1.1, keep-alive, pipelining, chunked 요청, 스트리밍 요청 본문과 응답, 파일 서빙, 미들웨어, CORS, 쿠키, 세션, 요청 수 제한, `multipart/form-data`, WebSocket 서버와 클라이언트, HTTP/2 서버 | h2c `Upgrade`, 서버 푸시 |
| HTTP 클라이언트 | `http://`, `https://`, 연결 재사용(`http::Client`), 리다이렉트(선택), HTTP/2(선택), HTTP/2 위의 WebSocket(선택) | 파이프라이닝 |
| TLS | TLS 1.2, TLS 1.3, SNI, 필수·선택 클라이언트 인증서(mTLS), CRL, OCSP stapling, kTLS(선택) | OCSP 서버에 직접 조회, 클라이언트 인증서의 OCSP |
| 동시성 | 스레드별 이벤트 루프, 스레드 풀로 작업 넘기기, 핸들러 실행 시간 제한, 핸들러의 대기 취소 | 임의 작업의 취소 |
| JSON | 값 타입, 구조체 변환(`ITDA_JSON`) | 멤버를 적지 않는 자동 변환 |

## 요구 사항

- Linux
- C++20 컴파일러. GCC 13.3과 clang 18.1.3에서 확인했습니다.
- CMake 3.22 이상 (CMake를 사용할 때)
- OpenSSL 3 (TLS 모듈을 사용할 때)
