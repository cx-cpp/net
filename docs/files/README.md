# 파일별 설명

소스 파일마다 "무엇을 하는지, 어떻게 동작하는지, 왜 그렇게 만들었는지, 어떤 테스트가 지키는지"를 정리했습니다. 표와 문서의 경로는 모두 `libs/itda/` 기준입니다. 라이브러리를 **쓰는** 방법은 [사용법](../usage/README.md), 배경 지식은 [학습 문서](../learn/README.md)에 있습니다.

| 소스 | 문서 | 한 줄 설명 |
|---|---|---|
| `include/ieum/itda/task.hpp` | [task.md](task.md) | 지연 실행 코루틴 `Task<T>` |
| `include/ieum/itda/event_loop.hpp`, `src/event_loop.cpp` | [event_loop.md](event_loop.md) | epoll 기반 단일 스레드 이벤트 루프 |
| `include/ieum/itda/tcp.hpp`, `src/tcp.cpp` | [tcp.md](tcp.md) | `TcpListener`, `TcpStream` |
| `include/ieum/itda/http.hpp`, `src/http.cpp`, `src/http_client.cpp`, `src/http_files.cpp` | [http.md](http.md) | HTTP/1.1 서버, 라우터, 클라이언트, 파서, chunked 해석기 |
| `include/ieum/itda/json.hpp`, `src/json.cpp` | [json.md](json.md) | `Json` 값 타입, 해석기, 출력기 |
| `include/ieum/itda.hpp` | [build.md](build.md) | 통합 헤더 (TLS 제외) |
| `include/ieum/itda/tls.hpp`, `src/tls.cpp` | [tls.md](tls.md) | OpenSSL 기반 TLS 서버 (선택 모듈) |
| `examples/echo_server.cpp` | [echo_server.md](echo_server.md) | TCP echo 서버 |
| `examples/tcp_line_server.cpp` | [tcp_line_server.md](tcp_line_server.md) | 마감 시각이 있는 줄 단위 서버 |
| `examples/http_server.cpp` | [http_server.md](http_server.md) | `http::run`으로 만든 가장 작은 HTTP 서버 |
| `examples/http_files.cpp` | [http_files.md](http_files.md) | 스트리밍 응답과 파일 서빙 |
| `examples/http_json.cpp` | [http_json.md](http_json.md) | JSON 요청과 응답, 스레드 2개 |
| `examples/http_client.cpp` | [http_client.md](http_client.md) | `block_on`과 `http::get`으로 만든 클라이언트 |
| `examples/http_run_async.cpp` | [http_run_async.md](http_run_async.md) | `run`에 코루틴 핸들러를 넘기는 예제 |
| `examples/http_router.cpp` | [http_router.md](http_router.md) | `Router`, 경로 매개변수, 제한 설정이 있는 HTTP 서버 |
| `tests/test_main.cpp` | [tests.md](tests.md) | Task, 이벤트 루프, TCP 테스트 |
| `tests/test_http.cpp` | [test_http.md](test_http.md) | HTTP 테스트 |
| `tests/test_json.cpp` | [test_json.md](test_json.md) | JSON 테스트 |
| `tests/test_tls.cpp` | [tls.md](tls.md) | TLS 테스트 (tls.md 끝에 정리) |
| `CMakeLists.txt`, `.clang-format`, `.github/workflows/ci.yml` | [build.md](build.md) | 빌드, 서식, CI |
| `bench/` | [bench.md](bench.md) | 비교 서버, 부하 생성기, 측정 스크립트 |

## 의존 관계

```
task.hpp ← event_loop.hpp ← tcp.hpp ← http.hpp ← tls.hpp (선택)
```

화살표 오른쪽이 왼쪽을 사용합니다. `http`는 `tcp`와 `event_loop`, `task`를 모두 씁니다.

## 문서를 고치는 규칙

소스를 바꾸면 해당 문서도 **같은 커밋**에서 고칩니다. 특히 아래는 문서에 숫자로 적혀 있으므로 값을 바꾸면 함께 고칩니다.

| 값 | 위치 | 적힌 문서 |
|---|---|---|
| 헤더 8 KiB, 본문 1 MiB | `http.hpp` | http.md, usage/04, learn/06 |
| 기본 타임아웃 60/10/30/30초 | `http.hpp` | http.md, usage/04 |
| 연결 수 기본값, 백오프 50ms | `http.hpp`, `http.cpp` | http.md, usage/04 |
| epoll 이벤트 배열 64개 | `event_loop.cpp` | event_loop.md |
| 읽기 버퍼 4096바이트 | `http.cpp` | http.md |
