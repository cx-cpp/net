# 3. TCP

`TcpListener`는 연결 요청을 수락하는 서버 소켓입니다. `TcpStream`은 연결 하나의 읽기와 쓰기를 수행합니다. 두 타입은 비동기 방식으로 동작하며 `co_await`로 사용합니다. 헤더는 `<ieum/itda/tcp.hpp>`입니다.

## 최소 예제

받은 데이터를 그대로 돌려주는 echo 서버입니다.

```cpp
#include <ieum/itda/tcp.hpp>
#include <array>

namespace itda = ieum::itda;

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
    loop.spawn(serve(loop, listener));
    loop.run();
}
```

```sh
printf 'hello' | nc -q1 127.0.0.1 9000
```

## TcpListener

| 함수 | 설명 |
|---|---|
| `TcpListener(loop, 주소, 포트, backlog = 1024, reuse_port = false)` | 서버 소켓을 엽니다. 포트 0은 빈 포트를 선택합니다. |
| `co_await listener.accept()` | 연결 하나를 받아 `TcpStream`을 반환합니다. |
| `listener.port()` | 열린 포트를 반환합니다. |

주소는 IPv4 또는 IPv6 숫자 형식만 받습니다. 모든 인터페이스에서 받으려면 `"0.0.0.0"`(IPv4) 또는 `"::"`(IPv4와 IPv6)를 지정하세요.

## Unix 도메인 소켓

주소를 `"unix:/경로"`로 쓰면 TCP 대신 Unix 도메인 소켓을 사용합니다. 같은 컴퓨터의 프로세스끼리 통신할 때 씁니다(예: 리버스 프록시 뒤의 서버).

```cpp
itda::TcpListener listener(loop, "unix:/run/app/app.sock", 0);
itda::TcpStream stream = co_await itda::connect("unix:/run/app/app.sock", 0);
itda::http::run({.host = "unix:/run/app/app.sock", .threads = 4}, router);
auto reply = co_await itda::http::get("http://localhost/hello", {.unix_socket = "/run/app/app.sock"});
```

- 포트는 사용하지 않고 `listener.port()`는 0입니다. 경로는 107바이트까지입니다.
- 아무도 받지 않는 소켓 파일이 남아 있으면 새 것으로 바꿉니다. 사용 중인 소켓이나 일반 파일이 있으면 실패합니다. 리스너가 사라질 때 파일을 지웁니다.
- 접근 권한은 디렉터리 권한과 `umask`로 정합니다.

## UDP

`UdpSocket`은 헤더 `<ieum/itda/udp.hpp>`에 있습니다(`<ieum/itda.hpp>`에 포함).

```cpp
itda::Async<> echo(itda::EventLoop &loop) {
    itda::UdpSocket socket(loop, "::", 9000);           // IPv4와 IPv6를 모두 받음
    while (true) {
        const itda::Datagram in = co_await socket.receive();
        co_await socket.send_to(in.data, in.host, in.port);
    }
}
```

| 함수 | 설명 |
|---|---|
| `UdpSocket(loop, 주소, 포트)` | 소켓을 엽니다. 클라이언트는 포트 0을 씁니다. |
| `co_await socket.receive(마감)` | 데이터그램 하나를 `{data, host, port}`로 받습니다. |
| `co_await socket.send_to(데이터, 주소, 포트, 마감)` | 데이터그램 하나를 보냅니다. |
| `socket.port()` | 열린 포트를 반환합니다. |

- 주소는 숫자 형식만 받습니다. 이름은 조회하지 않습니다.
- UDP는 도착과 순서를 보장하지 않습니다. 잃어버릴 수 있으므로 `receive`에 마감을 주세요.
- 약 65,500바이트를 넘으면 `std::system_error`(`std::errc::message_size`)를 던집니다.
- 멀티캐스트와 브로드캐스트는 지원하지 않습니다.

## TcpStream

| 함수 | 설명 |
|---|---|
| `co_await stream.read_some(버퍼, 마감)` | 읽은 바이트 수를 반환합니다. 버퍼를 채우지 않을 수 있습니다. 0은 상대가 전송을 끝냈다는 뜻입니다. |
| `co_await stream.write_all(데이터, 마감)` | 전부 보낼 때까지 대기합니다. 데이터는 `std::span<const std::byte>`나 문자열(`std::string`, `"hello\n"`)입니다. |
| `stream.send_now(데이터)` | 한 번만 보내고 오류를 무시합니다. |
| `stream.close()` | 소켓을 닫습니다. 소멸자도 닫습니다. |

`TcpStream`은 이동만 할 수 있습니다. 코루틴에는 값으로 전달합니다.

## 마감 시각

마감 시각(deadline)은 작업이 끝나야 하는 시점을 의미합니다.

`read_some`, `write_all`, `connect`의 마지막 인자는 절대 시각입니다. 기본값은 `itda::no_deadline`(마감 없음)입니다.

```cpp
auto n = co_await stream.read_some(buffer, itda::Clock::now() + std::chrono::seconds(5));
```

- 마감이 지나면 `std::system_error`(`std::errc::timed_out`)를 던집니다.
- 같은 마감을 여러 호출에 사용하면 전체 시간을 제한합니다.
- 호출마다 새 마감을 만들면 호출 하나의 시간만 제한합니다. 데이터를 조금씩 보내는 상대는 막지 못합니다.

## connect: 서버에 접속하기

```cpp
itda::TcpStream stream = co_await itda::connect("127.0.0.1", 9000, itda::Clock::now() + std::chrono::seconds(3));
```

| 호출 | 설명 |
|---|---|
| `connect(host, port, deadline)` | 현재 루프에서 접속합니다. |
| `connect(loop, host, port, deadline)` | 지정한 루프에서 접속합니다. |

`host`는 IPv4 주소, IPv6 주소 또는 이름입니다. 이름에 주소가 여러 개면 차례로 연결을 시도합니다. 이름 조회(`getaddrinfo`)는 별도 스레드에서 하므로 루프를 멈추지 않고, 마감도 적용합니다. 숫자 주소는 스레드를 거치지 않습니다.

## 오류

| 상황 | 예외 |
|---|---|
| `TcpListener`의 주소가 IPv4, IPv6 형식이 아니거나 소켓 경로가 너무 김 | `std::invalid_argument` |
| 포트 사용 중, 권한 없음 | `std::system_error` |
| 접속 거절, 연결 재설정, 마감 지남 | `std::system_error` |
| `connect`의 이름 조회 실패 | `std::runtime_error` |
| `accept` 중 fd 고갈 | `std::system_error` |
| 같은 연결의 같은 방향을 동시에 두 곳에서 대기 | `std::logic_error` |

연결 하나에만 해당하는 `accept` 오류(`ECONNABORTED` 등)는 건너뛰고 다음 연결을 받습니다.

## 제한 사항

- TCP에는 메시지 경계가 없습니다. 구분자나 길이로 경계를 나눠야 합니다. [tcp_line_server.cpp](../../examples/tcp_line_server.cpp)가 줄 단위 처리 예제입니다.
- `shutdown_send()`는 쓰기만 닫습니다. 상대는 끝(0)을 읽고, 이쪽은 계속 읽을 수 있습니다.
