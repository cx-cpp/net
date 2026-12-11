# 10. WebSocket

WebSocket은 연결 하나를 열어 두고 서버와 클라이언트가 아무 때나 메시지를 보내는 방식입니다. 채팅, 알림처럼 서버가 먼저 보내야 하는 서비스에 사용합니다. itda는 HTTP 서버의 라우터에서 WebSocket 서버(RFC 6455)를 지원합니다. 헤더는 `<ieum/itda/http.hpp>`입니다.

## 최소 예제

```cpp
#include <ieum/itda/http.hpp>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;

itda::Async<> echo(http::WebSocket ws) {
    while (auto message = co_await ws.receive())   // 연결이 끝나면 std::nullopt
        co_await ws.send("echo: " + *message);
}

int main() {
    http::Router router;
    router.websocket("/echo", echo);
    http::run(8080, router);
}
```

브라우저 개발자 도구의 콘솔에서 확인할 수 있습니다.

```js
const ws = new WebSocket("ws://localhost:8080/echo");
ws.onmessage = (event) => console.log(event.data);
ws.onopen = () => ws.send("hello");
```

## 핸들러

| 형태 | 용도 |
|---|---|
| `Async<> f(http::WebSocket)` | 메시지를 주고받습니다. |
| `Async<> f(Request, http::WebSocket)` | 경로 매개변수, 헤더, 쿼리를 함께 사용합니다. |
| `... f(..., 값...)` | `router.websocket(경로, f, 값...)`으로 지정한 값을 받습니다. |

- 핸들러가 반환하면 연결을 정상 종료(1000)합니다. 예외를 던지면 1011로 종료합니다.
- `WebSocket`의 복사본은 같은 연결입니다. 목록에 담아 두고 다른 연결의 핸들러에서 보낼 수 있습니다.
- `Router`에 등록해야 합니다. `Router`를 다른 함수로 감싸면 426을 보냅니다.

## 함수

| 함수 | 설명 |
|---|---|
| `co_await receive()` | 다음 메시지(`std::optional<std::string>`). 연결이 끝나면 `std::nullopt` |
| `binary()` | 마지막으로 받은 메시지가 바이너리인지 |
| `co_await send(글)`, `send_binary(데이터)` | 전송이 끝날 때까지 기다립니다. 연결이 끝났으면 `false` |
| `post(글)`, `post_binary(데이터)` | 대기열에 넣고 바로 반환합니다. 연결이 끝났으면 `false` |
| `close(코드, 이유)` | 종료합니다. 이후 `receive()`는 `std::nullopt`입니다. 코드는 1000–1003, 1007–1014, 3000–4999 |
| `is_open()`, `close_code()` | 연결 상태. 코드가 없이 닫으면 1005, 갑자기 끊기면 1006 |

연결이 갑자기 끊겨도 `receive()`는 예외 없이 `std::nullopt`를 반환합니다. 반복문 뒤의 정리 코드는 항상 실행됩니다. 잘린 메시지는 전달하지 않습니다.

`receive()`는 한 번에 하나만 호출할 수 있습니다. 동시에 호출하면 `std::logic_error`를 던집니다.

## 여러 명에게 보내기

```cpp
struct Room { std::vector<http::WebSocket> members; };

itda::Async<> chat(http::Request request, http::WebSocket ws, itda::State<Room> room) {
    const std::string name = request.param("name");
    room->members.push_back(ws);
    while (auto message = co_await ws.receive())
        for (auto &member : room->members) member.post(name + ": " + *message);
    std::erase(room->members, ws);
}

router.websocket("/chat/:name", chat, room);
```

- 여러 명에게 보낼 때는 `post`를 사용하세요. `co_await send`를 쓰면 느린 한 명 때문에 모두가 기다리고, 기다리는 동안 목록이 바뀔 수 있습니다.
- `WebSocket`은 연결을 처리하는 스레드에서만 사용할 수 있습니다. 다른 스레드에서 호출하면 `std::logic_error`를 던집니다. 서로 보내는 서버는 `threads = 1`(기본값)로 실행하세요.

## 서버가 처리하는 것

- 연결 전환(handshake). 올바른 전환 요청이 아니면 426을 보냅니다.
- ping과 pong, 나뉜 메시지 합치기, 종료 절차
- 텍스트 메시지의 UTF-8 검사. 규약을 어긴 클라이언트는 1002, 1007, 1009로 종료합니다.

## 제한과 시간

| 설정 | 기본값 | 설명 |
|---|---|---|
| `Timeouts::ping` | 30초 | 이 시간 동안 받은 것이 없으면 ping을 보내고, 같은 시간 동안 응답이 없으면 연결을 끊습니다. 0은 사용하지 않음 |
| `Timeouts::write` | 30초 | 전송 한 번, 종료 절차의 대기 |
| `Limits::max_message_size` | 1 MiB | 받는 메시지의 크기. 넘으면 1009 |
| `Limits::max_send_queue` | 4 MiB | 보내지 못하고 쌓인 크기. 넘으면 연결을 끊습니다. 대기열이 비어 있으면 더 큰 메시지 하나는 보냅니다. |

- `Timeouts::handler`는 적용하지 않습니다. 연결은 `max_connections`에 포함됩니다.
- 핸들러가 `receive()`를 호출하지 않아 받은 메시지가 `max_message_size`만큼 쌓이면 읽기를 멈춥니다. 그동안에는 ping과 종료 요청도 처리하지 않습니다. 보내기만 하는 핸들러라도 `send`가 `false`를 반환하면 끝내세요.

## 보안: Origin 확인

브라우저는 다른 사이트의 페이지에서도 WebSocket 연결을 허용하고 쿠키를 함께 보냅니다. 쿠키로 로그인을 확인한다면 `Origin` 헤더를 검사하세요.

```cpp
itda::Async<> account(http::Request request, http::WebSocket ws) {
    if (request.header("origin") != "https://example.com") { ws.close(1008, "origin not allowed"); co_return; }
    // ...
}
```

## 지원하지 않는 것

- WebSocket 클라이언트
- 메시지 압축(permessage-deflate), 하위 프로토콜
- HTTP/2 위의 WebSocket
- 스레드 사이의 전송

예제: [websocket_chat.cpp](../../examples/websocket_chat.cpp)
