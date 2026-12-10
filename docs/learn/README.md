# itda 학습 문서

itda의 코드를 이해하는 데 필요한 지식을 순서대로 정리했습니다. **위에서부터** 읽으세요. 이 폴더는 "왜 그렇게 동작하는가"를 설명하고, 라이브러리를 **쓰는** 방법은 [사용법](../usage/README.md), 파일 하나하나의 구조는 [파일별 설명](../files/README.md)에 있습니다.

| 순서 | 문서 | 다루는 것 | 이해하게 되는 코드 |
|---|---|---|---|
| 1 | [C++ 기초](01-cpp.md) | RAII, 이동, 뷰, 예외와 `error_code`, `chrono`, 자주 나오는 문법 | 전체 |
| 2 | [코루틴](02-coroutines.md) | awaiter, `Task`의 실행 순서(실제 출력), 수명 함정 | `task.hpp` |
| 3 | [소켓과 TCP](03-sockets-tcp.md) | fd, TCP 성질, 서버 소켓 순서, 논블로킹, `accept` 오류 | `tcp.cpp` |
| 4 | [epoll과 이벤트 루프](04-epoll-event-loop.md) | level/edge-triggered, 세 가지 규칙, 겪은 버그 | `event_loop.cpp` |
| 5 | [HTTP/1.1](05-http.md) | 메시지 형식, `Content-Length`와 chunked, keep-alive, smuggling | `http.cpp` |
| 6 | [보안과 타임아웃](06-security.md) | 공격과 방어 표, 절대 마감, 연결 제한, 점검표 | `http.cpp`, `Deadline` |
| 7 | [빌드와 테스트](07-build-test.md) | CMake, sanitizer, 반복 실행과 변이 시험 | `CMakeLists.txt`, `tests/` |
| 8 | [벤치마크](08-benchmarking.md) | 지표, 공정한 비교, 함정, 이 프로젝트의 개선 과정 | `bench/`, `docs/benchmarks/` |
| 9 | [요청 하나의 전체 흐름](09-walkthrough.md) | `curl` 한 번이 코드를 지나가는 21단계, 실습 | 전체 연결 |
| 10 | [TLS](10-tls.md) | 핸드셰이크, 인증서, OpenSSL 논블로킹 규칙, BIO, close_notify, 측정, 다음 단계 | `tls.cpp` |
| 11 | [스트리밍 응답과 파일 서빙](11-streaming-and-files.md) | 개념, 본문 길이 전달 방법, 구현할 때 필요한 사항 | `http_files.cpp` |
| - | [용어집](glossary.md) | | |

## 읽는 방법

1. 문서를 읽고 끝의 **확인 질문**에 먼저 스스로 답해 봅니다. 정답 힌트는 접어 두었습니다.
2. 해당 소스 파일을 열어 [파일별 설명](../files/README.md)과 함께 봅니다.
3. 코드를 조금 바꾸고 테스트가 어떻게 실패하는지 확인합니다. (버그를 일부러 넣어 테스트가 잡는지 보는 것이 가장 빨리 배우는 방법입니다.)
4. 막히면 9번의 흐름도로 돌아와 지금 어느 단계인지 찾아봅니다.

## 선수 지식

C++의 기본 문법(클래스, 템플릿, 표준 라이브러리 컨테이너)은 안다고 가정합니다. 그 밖에 필요한 것은 각 문서에서 설명합니다.
