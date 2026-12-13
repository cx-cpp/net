# 5. 오류 처리

본 문서는 itda가 던지는 예외와 사용할 때 유의할 사항을 설명합니다. itda는 오류를 C++ 예외로 전달합니다. HTTP 핸들러의 오류 응답은 [4장](04-http-server.md#오류-응답)에 있습니다.

## 예외 목록

| 호출 | 상황 | 예외 |
|---|---|---|
| `EventLoop()` | epoll, eventfd 생성 실패 | `std::system_error` |
| `TcpListener(...)` | IPv4, IPv6 주소가 아님 | `std::invalid_argument` |
| `TcpListener(...)` | 포트 사용 중, 권한 없음 | `std::system_error` |
| `accept()` | fd 고갈, 메모리 부족 | `std::system_error` |
| `connect(...)` | 거절, 도달 불가, 마감 지남 | `std::system_error` |
| `connect(...)` | 이름 조회 실패 | `std::runtime_error` |
| `read_some`, `write_all` | 마감 지남, 연결 재설정, 상대가 끊음 | `std::system_error` |
| `read_some`, `write_all`, `readable`, `writable` | 같은 fd의 같은 방향을 동시에 대기 | `std::logic_error` |
| `sleep_for`, `EventLoop::current()` | 실행 중인 루프가 없음 | `std::logic_error` |
| 핸들러 안의 대기 | [취소](04-http-server.md#작업-취소)됨 | `itda::Cancelled` |
| `Json::parse` | JSON이 아님, 중첩이 200단계 초과 | `std::invalid_argument` |
| `request.json()`, `param_int`, `query_int` | 해석 실패 | `http::BadRequest` (`std::invalid_argument`의 하위 타입) |
| `Json::operator[]` 쓰기 | 객체나 배열이 아닌 값 | `std::logic_error` |
| `http::get`, `post`, `fetch` | [8장](08-http-client.md#오류) | |
| TLS 함수 | [7장](07-tls.md#오류) | |

## 처리되지 않은 예외

| 위치 | 동작 |
|---|---|
| HTTP 핸들러 | [4장](04-http-server.md#오류-응답)의 응답을 보냅니다. 500이면 `itda: 500 ...`을 표준 오류에 출력합니다. |
| `spawn`한 작업 | `itda: task failed: ...`를 표준 오류에 출력하고 해당 작업만 끝냅니다. |
| `http::serve`의 연결 오류와 타임아웃 | 연결을 닫습니다. 로그를 남기지 않습니다. |

## 연결 오류 처리

연결 하나를 담당하는 코루틴은 연결 오류를 직접 처리합니다.

```cpp
itda::Async<> session(itda::TcpStream stream) {
    try {
        // read_some, write_all
    } catch (const std::system_error &error) {
        if (error.code() != std::errc::timed_out) std::fprintf(stderr, "%s\n", error.what());
    }
}
```

## 주의 사항

### `co_await` 누락

`co_await`가 없으면 함수가 실행되지 않습니다. 컴파일러 경고가 발생합니다.

```cpp
stream.write_all(data);            // 아무것도 보내지 않습니다
co_await stream.write_all(data);   // 보냅니다
```

### 코루틴의 참조 인자

`spawn`한 코루틴이 대기하는 동안 호출한 쪽의 지역 변수는 사라질 수 있습니다. 코루틴 인자는 값으로 받습니다.

```cpp
itda::Async<> greet(std::string name);   // 안전
itda::Async<> greet(const std::string &name);   // 위험
```

### 블로킹 호출

동기 DB 호출, 파일 읽기, `std::this_thread::sleep_for`, 긴 계산은 모든 연결을 멈춥니다. [`itda::offload`](04-http-server.md#블로킹-작업-넘기기-itdaoffload)로 스레드 풀에 넘깁니다.

### 쓰기 마감

`write_all`의 기본 마감은 없습니다. 외부 클라이언트와 통신할 때는 마감을 지정합니다.

### 직접 만든 fd

`readable(fd)`로 대기한 fd는 닫기 전에 `loop.forget(fd)`를 호출합니다. 호출하지 않으면 같은 번호의 새 fd가 계속 대기할 수 있습니다.

## 디버깅

- `-DIEUM_SANITIZE=ON` 또는 `-fsanitize=address,undefined -g`로 수명 오류를 찾습니다.
- `curl -v`, `nc`로 연결을 확인합니다.
- 서버가 연결을 닫으면 [거절 응답](04-http-server.md#오류-응답)과 [Timeouts](04-http-server.md#timeouts)를 확인합니다.
