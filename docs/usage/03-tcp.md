# 3. TCP

헤더는 `#include <ieum/itda/tcp.hpp>`입니다.

## TcpListener: 연결 받기

```cpp
itda::TcpListener listener(loop, "127.0.0.1", 9001);   // 주소, 포트, 선택: backlog(기본 1024)
std::uint16_t port = listener.port();                  // 포트 0을 주면 빈 포트를 골라 줍니다
itda::TcpStream stream = co_await listener.accept();
```

| 상황 | 결과 |
|---|---|
| IPv4 주소 형식이 아님 (`"localhost"`, `"::1"` 포함) | `std::invalid_argument` |
| 이미 쓰는 포트이거나 권한 없음 | `std::system_error` (`listen: Address already in use` 등) |
| 모든 인터페이스에서 받기 | 주소에 `"0.0.0.0"` |
| `accept()` 중 연결 하나에 국한된 오류 (`ECONNABORTED`, `EPROTO` 등) | 알아서 건너뛰고 다음 연결을 받습니다 |
| `accept()`에서 fd 고갈(`EMFILE` 등) | `std::system_error`를 던집니다 (HTTP 서버는 이것을 알아서 처리합니다) |

호스트 이름은 해석하지 않습니다. IPv4 숫자 주소만 받습니다.

## TcpStream: 읽고 쓰기

`accept()`가 돌려준 객체입니다. 소멸하면 소켓을 닫습니다.

```cpp
std::array<std::byte, 4096> buffer;
std::size_t n = co_await stream.read_some(buffer);                    // 1바이트 이상 읽거나, 0이면 상대가 닫음
co_await stream.write_all(std::as_bytes(std::span(text)));            // 전부 보낼 때까지 기다림
stream.close();                                                       // 직접 닫기 (여러 번 불러도 안전)
```

| 함수 | 설명 |
|---|---|
| `read_some(span<byte>, deadline)` | 지금 읽을 수 있는 만큼 읽습니다. **요청한 크기를 채우지 않을 수 있습니다.** 반환값 0은 상대가 보내기를 끝냈다는 뜻입니다 |
| `write_all(span<const byte>, deadline)` | 전부 보낼 때까지 반복합니다. 상대가 읽지 않으면 마감까지 기다립니다 |
| `send_now(span<const byte>)` | 기다리지 않고 한 번만 보내고 오류는 무시합니다. "서버가 바쁨" 같은 마지막 메시지용입니다 |
| `close()` | 소켓을 닫습니다. 소멸자도 호출하므로 보통 부를 필요가 없습니다 |

**TCP에는 메시지 경계가 없습니다.** `read_some` 한 번이 "한 메시지"라는 보장이 없으니, 직접 만든 프로토콜은 구분자나 길이로 경계를 찾아야 합니다. [line_server 예제](../../examples/tcp_line_server.cpp)가 줄 단위로 모으는 방법을 보여 줍니다.

`TcpStream`은 이동만 되고 복사할 수 없습니다. 코루틴에 넘길 때는 **값으로** 받으세요(`Async<> session(TcpStream stream)`). 참조로 받으면 호출한 쪽이 먼저 사라질 때 위험합니다. 읽기나 쓰기가 끝나기 전에 객체를 옮기거나 소멸시키면 안 됩니다. 같은 스트림에서 읽기를 동시에 둘 기다리면 두 번째가 `std::logic_error`(`itda: fd already awaited for this event`)를 받습니다. 쓰기도 마찬가지입니다. 한 연결은 한 코루틴이 맡는 것이 원칙입니다.

## 마감 시각(Deadline)

`read_some`과 `write_all`은 마지막 인자로 **절대 시각**을 받습니다. 기본값은 `itda::no_deadline`(영원히 기다림)입니다.

```cpp
try {
    auto n = co_await stream.read_some(buffer, itda::Clock::now() + std::chrono::seconds(5));
} catch (const std::system_error &e) {
    if (e.code() != std::errc::timed_out) throw;   // 마감이 지남
}
```

- 마감이 지나면 `std::system_error`(`std::errc::timed_out`, 메시지는 `recv: Connection timed out`)를 던집니다.
- **절대 시각이라서** 같은 마감을 여러 번 읽기에 재사용하면 "전체 대화를 몇 초 안에"라는 뜻이 되고, 호출마다 `now() + 5초`를 새로 만들면 "각 읽기마다 5초"가 됩니다. 후자는 1바이트씩 천천히 보내는 상대(slowloris)를 막지 못합니다.
- 마감 시각이 이미 지난 상태로 불러도, 바로 읽을 수 있는 데이터가 있으면 읽습니다. 기다려야 할 때만 시간이 검사됩니다.
- 시간 측정은 `itda::Clock`(`std::chrono::steady_clock`)입니다.

## connect: 서버에 접속하기

```cpp
itda::Async<> talk() {
    itda::TcpStream stream = co_await itda::connect("127.0.0.1", 9000, deadline);   // 현재 루프에서
    // stream.write_all(...), stream.read_some(...)
}
```

| 호출 | 설명 |
|---|---|
| `connect(host, port, deadline = 없음)` | 이 스레드의 루프에서 접속합니다 |
| `connect(loop, host, port, deadline = 없음)` | 루프를 직접 지정합니다 |

- IPv4만 지원합니다. `host`는 주소나 이름입니다. **이름 조회(`getaddrinfo`)는 루프를 막습니다.** 지연이 중요하면 주소나 `localhost`를 쓰세요.
- 접속은 기다리지 않고 진행되며, `deadline`이 지나면 `std::system_error`(`std::errc::timed_out`)를 던집니다. 거절당하면 `std::system_error`(`connect: Connection refused`), 이름을 못 찾으면 `std::runtime_error`입니다.
- 돌려받은 `TcpStream`은 서버가 `accept`로 받은 것과 같아서 `read_some`, `write_all`을 그대로 씁니다.

## 예제 1: echo 서버

받은 것을 그대로 돌려줍니다 ([examples/echo_server.cpp](../../examples/echo_server.cpp)).

```cpp
#include <ieum/itda/tcp.hpp>
#include <array>
#include <cstdio>

itda::Async<> session(itda::TcpStream stream) {
    std::array<std::byte, 4096> buffer;
    while (auto n = co_await stream.read_some(buffer)) co_await stream.write_all(std::span(buffer).first(n));
}

itda::Async<> serve(itda::EventLoop &loop, itda::TcpListener &listener) {
    while (true) loop.spawn(session(co_await listener.accept()));
}

int main() {
    itda::EventLoop loop;
    itda::TcpListener listener(loop, "127.0.0.1", 9000);
    std::printf("echo server on 127.0.0.1:%u\n", unsigned{listener.port()});
    std::fflush(stdout);
    loop.spawn(serve(loop, listener));
    loop.run();
}
```

```sh
./build/echo_server &
printf 'hello' | nc -q1 127.0.0.1 9000
```

`serve` 코루틴이 연결을 받을 때마다 `session`을 `spawn`합니다. `spawn`한 작업이 연결 하나를 맡고, 상대가 닫아 `read_some`이 0을 돌려주면 `session`이 끝나면서 `TcpStream`이 소켓을 닫습니다.

## 예제 2: 마감 시각과 오류 처리가 있는 줄 단위 서버

한 줄을 받을 때마다 대문자로 바꿔 돌려주고, 5초간 말이 없으면 연결을 끊습니다 ([examples/tcp_line_server.cpp](../../examples/tcp_line_server.cpp)).

```cpp
#include <ieum/itda/tcp.hpp>
#include <array>
#include <cstdio>
#include <string>
#include <system_error>

using namespace itda;

// Upper-cases each line; a client that stays silent for 5 seconds is disconnected.
Async<> session(TcpStream stream) {
    std::array<std::byte, 1024> chunk;
    std::string pending;
    try {
        while (true) {
            const auto n = co_await stream.read_some(chunk, Clock::now() + std::chrono::seconds(5));
            if (n == 0) co_return; // the peer closed
            pending.append(reinterpret_cast<const char *>(chunk.data()), n);
            for (auto end = pending.find('\n'); end != std::string::npos; end = pending.find('\n')) {
                std::string line = pending.substr(0, end + 1);
                pending.erase(0, end + 1);
                for (auto &c : line) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                co_await stream.write_all(std::as_bytes(std::span(line)), Clock::now() + std::chrono::seconds(5));
            }
        }
    } catch (const std::system_error &e) {
        if (e.code() != std::errc::timed_out) std::fprintf(stderr, "connection error: %s\n", e.what());
    }
}

Async<> accept_loop(EventLoop &loop, TcpListener &listener) {
    while (true) loop.spawn(session(co_await listener.accept()));
}

int main() {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 9001);
    std::printf("line server on 127.0.0.1:%u\n", unsigned{listener.port()});
    std::fflush(stdout);
    loop.spawn(accept_loop(loop, listener));
    loop.run();
}
```

직접 확인한 동작: `hello\nsecond li` 와 `ne\n`을 나눠 보내면 `HELLO\nSECOND LINE\n`을 받고, 이후 5초 동안 침묵하면 연결이 닫혀 약 4.8초 만에 빈 읽기(EOF)를 받았습니다.

## 아직 없는 것

- 한쪽만 닫기(`shutdown`): 없습니다. `close()`는 양쪽을 모두 닫습니다.
- IPv6, UDP, Unix 도메인 소켓.
