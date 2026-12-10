# 5. 오류와 흔한 실수

## 어떤 오류가 어디서 나는가

| 어디서 | 상황 | 던지는 것 | 이름 |
|---|---|---|---|
| `EventLoop()` | epoll, eventfd 생성 실패 (fd 한도 등) | `std::system_error` | |
| `TcpListener(...)` | IPv4 주소가 아님 | `std::invalid_argument` | `itda: bad IPv4 address: ...` |
| `TcpListener(...)` | 포트 사용 중, 권한 없음 | `std::system_error` | `listen: Address already in use` |
| `connect(host, port, deadline)` | 마감이 지남 | `std::system_error`, 코드 `std::errc::timed_out` | `connect: Connection timed out` |
| `connect(...)` | 거절됨, 도달 불가 | `std::system_error` | `connect: Connection refused` |
| `connect(...)` | 이름을 찾지 못함 | `std::runtime_error` | `itda: cannot resolve ...` |
| `http::get`, `post`, `fetch` | URL이 http://가 아님(https 포함), 포트나 메서드나 헤더가 잘못됨 | `std::invalid_argument` | `itda: the client does not support https` |
| `http::get`, `post`, `fetch` | 응답이 잘못됨, 본문이 `max_body_size` 초과, 본문이 모자란 채 끊김 | `std::runtime_error` | `itda: malformed response: ...` |
| `http::get`, `post`, `fetch` | 접속 실패, 마감(`timeout`) 지남 | `std::system_error` | `connect: ...`, `timed_out` |
| `Json::parse`, `request.json()` | JSON이 아님, 너무 깊음 | `std::invalid_argument` (`request.json()`은 `http::BadRequest`, 핸들러에서 잡지 않으면 400) | `itda: bad JSON at offset N: ...` |
| `Json::operator[]` (쓰기) | 객체나 배열이 아닌 값에 씀 | `std::logic_error` | `itda: Json is not an object` |
| `http::get("https://...")` | 인증서 검증 실패 | `std::runtime_error` | `itda: tls certificate verification failed: ...` |
| `EventLoop::current()`, `itda::sleep_for` | 이 스레드에 도는 루프가 없음 | `std::logic_error` | `itda: no EventLoop is running on this thread` |
| `listener.accept()` | fd 고갈 (`EMFILE`, `ENFILE`), 메모리 부족 | `std::system_error` | `accept4: ...` |
| `stream.read_some(buf, deadline)` | 마감이 지남 | `std::system_error`, 코드 `std::errc::timed_out` | `recv: Connection timed out` |
| `stream.read_some(...)` | 상대가 연결을 리셋함 등 | `std::system_error` | `recv: Connection reset by peer` |
| `stream.write_all(data, deadline)` | 마감이 지남 | `std::system_error`, 코드 `std::errc::timed_out` | `send: Connection timed out` |
| `stream.write_all(...)` | 상대가 이미 끊음 | `std::system_error` | `send: Broken pipe` (프로세스는 종료되지 않습니다) |
| `read_some`, `write_all`, `readable`, `writable` | 같은 fd의 같은 방향을 동시에 둘 기다림 | `std::logic_error` | `itda: fd already awaited for this event` |
| `TlsContext(...)` | 인증서/키 파일 오류, 안 맞음, 암호 걸린 키 | `std::runtime_error` | `itda: loading the certificate and key: ...` |
| `TlsStream::handshake` 등 | 마감 지남, 프로토콜 오류, 상대가 닫음 | `std::system_error` | `timed_out`, `protocol_error`, `connection_reset` ([7](07-tls.md#오류)) |
| 핸들러 | 예외를 던짐 | (서버가 처리) | 500 응답 후 연결 닫힘 |
| `spawn`한 작업 | 처리하지 않은 예외 | (루프가 처리) | `itda: task failed: ...`를 표준 오류에 출력하고 그 작업만 끝남 |

### 오류를 처리하는 기본형

연결 하나를 맡는 코루틴은 **연결 오류를 그 안에서 잡아야** 합니다. 안 잡으면 `spawn`이 표준 오류에 한 줄 출력하고 끝내므로 서버는 살아 있지만 로그가 지저분해집니다.

```cpp
itda::Async<> session(itda::TcpStream stream) {
    try {
        // ... read_some, write_all ...
    } catch (const std::system_error &e) {
        if (e.code() != std::errc::timed_out) std::fprintf(stderr, "connection error: %s\n", e.what());
    }
}
```

`std::system_error::code()`를 `std::errc`와 비교하면 오류 종류를 구분할 수 있습니다 (`std::errc::connection_reset`, `std::errc::broken_pipe` 등). 전체 예제는 [tcp_line_server.cpp](../../examples/tcp_line_server.cpp)입니다.

HTTP 서버(`http::serve`)는 연결 오류와 타임아웃을 스스로 처리하고 **로그를 남기지 않습니다.** 로그가 필요하면 핸들러에서 직접 남기세요.

## 흔한 실수

### 1. `co_await`를 빠뜨림

```cpp
itda::Async<> bad(itda::TcpStream &s)  { s.write_all(data); }              // 아무것도 보내지 않습니다
itda::Async<> good(itda::TcpStream &s) { co_await s.write_all(data); }
```

`Task`는 `[[nodiscard]]`라 컴파일러가 경고를 냅니다. 경고를 무시하지 마세요.

### 2. 참조 매개변수를 받는 코루틴을 `spawn`

코루틴이 처음 멈추는 순간 호출한 쪽의 지역 변수는 사라질 수 있습니다. 직접 확인한 실패 예입니다.

```cpp
// 잘못됨: name은 start()가 끝나면 사라지는데 코루틴은 50ms 뒤에 읽습니다
itda::Async<> greet(itda::EventLoop &loop, const std::string &name) {
    co_await loop.sleep_for(std::chrono::milliseconds(50));
    std::printf("hello %s\n", name.c_str());
}
void start(itda::EventLoop &loop) { std::string name = "temporary"; loop.spawn(greet(loop, name)); }
```

AddressSanitizer가 `stack-use-after-return`으로 잡았습니다. **값으로 받으면** 코루틴 프레임이 복사본을 소유해서 안전합니다 (`std::string name`). `EventLoop &`처럼 프로그램 내내 사는 객체의 참조는 괜찮습니다.

`TcpStream`을 값으로 받는 이유도 같습니다. `Async<> session(TcpStream stream)`.

### 3. 블로킹 호출

```cpp
std::this_thread::sleep_for(std::chrono::seconds(1));   // 모든 연결이 1초 멈춥니다
co_await loop.sleep_for(std::chrono::seconds(1));        // 이 작업만 쉽니다
```

동기 DB 호출, 파일 읽기, `getaddrinfo`, 오래 걸리는 계산도 모두 같습니다. 지금은 이런 일을 다른 스레드에 맡기는 도구가 없습니다.

### 4. `read_some` 한 번을 "메시지 한 개"로 착각

TCP는 바이트 흐름입니다. 보낸 쪽이 한 번에 보내도 받는 쪽은 나눠 받을 수 있고, 두 번 보낸 것이 한꺼번에 올 수도 있습니다. 구분자나 길이로 경계를 찾으세요.

### 5. 루프보다 오래 사는 소켓 객체

`EventLoop`를 먼저 선언하고 `TcpListener`를 그다음에 선언하세요. 소켓 객체는 소멸할 때 루프를 부르기 때문에 루프가 먼저 사라지면 안 됩니다.

### 6. 상대가 읽지 않는데 마감 없이 쓰기

`write_all`의 마감 기본값은 무한입니다. 상대가 받지 않으면 영원히 기다리는 작업이 쌓입니다. 외부 클라이언트와 통신할 때는 항상 마감을 주세요.

### 7. 한 연결을 두 코루틴이 동시에 읽음

두 번째가 `std::logic_error`를 받습니다. 한 연결은 한 코루틴이 맡으세요.

### 8. 소켓을 닫지 않은 채 fd를 직접 쓰기

`readable(fd)`로 직접 만든 fd를 기다렸다면 닫기 **전에** `loop.forget(fd)`를 부르세요. 루프는 fd 번호별로 상태(epoll 등록 여부, "준비됨" 표시)를 기억하는데, `forget` 없이 닫으면 이 상태가 남아서 같은 번호를 받은 새 fd가 epoll에 등록되지 않고 영원히 기다릴 수 있습니다. `TcpStream`과 `TcpListener`는 이것을 알아서 합니다.

### 9. 느린 핸들러가 서버를 멈춘다고 착각하지 않기

`co_await`로 기다리는 핸들러는 다른 연결을 막지 않습니다(`/slow` 예제처럼). 막는 것은 **블로킹 호출과 긴 계산**뿐입니다.

## 디버깅

- sanitizer 빌드: `-fsanitize=address,undefined -g`. 코루틴 수명 오류의 대부분을 잡습니다.
- 시스템 호출 관찰: `strace -f ./my_server` (설치 필요).
- 연결 확인: `curl -v`, `nc 127.0.0.1 포트`.
- 연결이 닫히는 이유를 모르겠다면 [HTTP 문서의 거절 표](04-http-server.md)와 타임아웃 값을 먼저 보세요. 서버는 연결을 닫을 때 로그를 남기지 않습니다.
