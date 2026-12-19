# 10. WebSocket

WebSocket은 연결 하나를 열어 두고 서버와 클라이언트가 아무 때나 메시지를 보내는 방식입니다. 채팅, 알림처럼 서버가 먼저 보내야 하는 서비스에 사용합니다. itda는 WebSocket(RFC 6455) 서버와 [클라이언트](#클라이언트)를 지원합니다. 헤더는 `<ieum/itda/http.hpp>`입니다.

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

브라우저에서 `http://localhost:8080`을 연 뒤 개발자 도구의 콘솔에서 확인할 수 있습니다.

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
- `WebSocket`의 복사본은 같은 연결입니다. 보관해 두고 다른 핸들러나 다른 스레드에서 보낼 수 있습니다.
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

`receive()`는 그 연결의 핸들러에서 한 번에 하나만 호출할 수 있습니다. 다른 스레드나 동시에 호출하면 `std::logic_error`를 던집니다. 나머지 함수 중 `send`, `post`, `close`, `is_open`, `close_code`는 어느 스레드에서든 호출할 수 있습니다.

다른 스레드의 `co_await send`는 연결이 속한 루프가 응답해야 끝납니다. 루프를 직접 실행한다면, `run()`이 끝난 뒤 그 스레드를 `join`하기 전에 루프를 소멸시키세요. 멈추기만 하고 살아 있는 루프를 두고 `join`하면 교착 상태가 됩니다. `http::run`을 쓰면 해당하지 않습니다.

## 여러 명에게 보내기: `http::Group`

```cpp
itda::Async<> chat(http::Request request, http::WebSocket ws, http::Group room) {
    const std::string name = request.param("name");
    room.add(ws);                                   // 연결이 끝나면 저절로 빠집니다
    while (auto message = co_await ws.receive())
        room.post(name + ": " + *message);          // 모두에게 보냅니다
}

http::Group room;
router.websocket("/chat/:name", chat, room);
http::run({.port = 8080, .threads = 4}, router);    // 스레드가 여러 개여도 됩니다
```

| 함수 | 설명 |
|---|---|
| `add(ws)`, `remove(ws)` | 넣고 뺍니다. 이미 있으면 다시 넣지 않습니다. |
| `post(글)`, `post_binary(데이터)` | 모든 연결에 보냅니다. 보낸 연결 수를 반환합니다. |
| `members()`, `size()` | 열려 있는 연결 목록과 수 |

- `Group`의 복사본은 같은 목록입니다. 잠금 없이 어느 스레드에서든 사용할 수 있습니다. 서버 밖의 스레드에서 알림을 보낼 때도 사용합니다.
- `Group::post`는 다른 스레드마다 한 번만 전달하고 메시지도 스레드마다 다시 복사하지 않습니다. 연결이 많을 때는 `members()`를 돌며 `post`하는 것보다 가볍습니다.
- 다른 스레드에서 `post`한 메시지가 그 연결의 스레드에 아직 도착하지 않은 양도 `Limits::max_send_queue`까지입니다. 그 스레드가 따라오지 못해 넘으면 연결을 끊습니다.
- 다른 스레드의 연결에 `post`하면 그 연결의 스레드에 전달합니다. 반환값은 전달할 때 연결이 열려 있었다는 뜻입니다.

## 다른 사이트의 연결 차단 (Origin)

브라우저는 다른 사이트의 페이지에서도 WebSocket 연결을 시도하고 쿠키를 함께 보냅니다. 그래서 서버는 `Origin` 헤더의 주소가 `Host` 헤더와 다르면 403으로 거절합니다. 브라우저가 아닌 클라이언트는 `Origin`을 보내지 않으므로 영향이 없습니다.

```cpp
router.allow_origin("https://app.example.com");   // 이 사이트의 페이지도 허용
router.allow_origin("*");                         // 모두 허용
```

- 리버스 프록시 뒤에서는 원래의 `Host`를 전달해야 합니다. nginx는 `proxy_set_header Host $http_host;`를 설정하세요.
- `file://`이나 샌드박스 페이지의 `Origin`은 `null`입니다. 필요하면 `allow_origin("null")`을 호출하세요.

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
- 받은 메시지가 `max_message_size`만큼 쌓이면 읽기를 멈춰 상대의 전송을 늦춥니다. `Timeouts::write` 동안 `receive()`가 없으면 다시 읽습니다.
  - `receive()`를 한 번도 호출하지 않은 핸들러(보내기 전용)는 받은 메시지를 버립니다.
  - 호출한 적이 있는 핸들러는 1008로 연결을 닫습니다. 메시지를 몰래 버리지 않습니다.

## 클라이언트

`connect_websocket`은 서버와 같은 `WebSocket`을 돌려줍니다. 실행 중인 루프의 코루틴에서 호출하세요.

```cpp
auto ws = co_await http::connect_websocket("ws://example.com/echo");
co_await ws.send("hello");
if (auto reply = co_await ws.receive()) std::puts(reply->c_str());
ws.close();
```

- `ws://`와 `wss://`를 받습니다. `wss://`는 TLS 모듈이 필요합니다.
- `ClientOptions`에서 `headers`, TLS 파일, `timeout`(연결 절차), `protocols`, `max_response_body`(받는 메시지의 최대 크기)를 사용합니다.
- 서버가 거절하면 `std::runtime_error`를 던집니다. 리다이렉트는 따라가지 않습니다.
- `WebSocket`의 마지막 복사본이 사라지면 연결을 닫습니다.
- 서버가 연결을 닫아도, 그 전에 받은 메시지는 `receive()`로 읽을 수 있습니다.

## 하위 프로토콜

```cpp
router.subprotocol("chat.v2").subprotocol("chat.v1");   // 서버가 아는 것, 선호하는 순서
// 클라이언트
auto ws = co_await http::connect_websocket(url, {.protocols = {"chat.v2"}});
std::string agreed = ws.protocol();                      // 합의하지 않았으면 빈 문자열
```

클라이언트가 제안한 것 중 라우터에 먼저 등록한 것을 고릅니다. 맞는 것이 없으면 하위 프로토콜 없이 연결합니다. 설정은 라우터의 모든 WebSocket 경로에 적용합니다.

## 압축

[압축 모듈](01-install.md)(`ITDA_ZLIB=ON`)을 링크하고 `<ieum/itda/compress.hpp>`를 포함하면, 상대가 지원할 때 permessage-deflate(RFC 7692)를 사용합니다. 서버와 클라이언트 모두 적용하며 코드는 바꾸지 않습니다.

- 메시지마다 따로 압축합니다. 연결마다 압축 상태를 보관하지 않으므로 메모리가 늘지 않지만, 비슷한 짧은 메시지를 반복하면 압축률이 낮습니다.
- 64바이트보다 짧거나 압축해도 줄지 않는 메시지는 그대로 보냅니다.
- `max_message_size`는 푼 뒤의 크기에 적용합니다. 넘으면 1009로 닫습니다.
- `Group::post`는 연결마다 따로 압축합니다.
- 비밀 값과 상대가 넣은 내용을 한 메시지에 섞으면 압축된 크기로 비밀이 드러날 수 있습니다(CRIME 계열). 그런 서비스에는 모듈을 사용하지 마세요.

## HTTP/2

서버는 HTTP/2 연결에서도 WebSocket을 받습니다(RFC 8441). 브라우저는 HTTPS에서 이미 열린 HTTP/2 연결로 WebSocket을 열며, 핸들러는 HTTP/1.1과 같습니다. `Limits::http2`를 끄면 HTTP/1.1만 사용합니다.

- 연결 하나의 동시 스트림 100개에 WebSocket도 포함됩니다.
- `connect_websocket`은 기본으로 HTTP/1.1을 씁니다. `{.http2 = true}`를 주면 HTTP/2로 엽니다. `wss://`는 서버가 HTTP/2나 extended CONNECT를 지원하지 않으면 HTTP/1.1로 다시 연결합니다. `ws://`는 처음부터 HTTP/2로 말하므로 서버가 지원해야 합니다.
- WebSocket마다 연결을 따로 씁니다. `http::Client`의 연결을 함께 쓰지 않습니다.

예제: [websocket_chat.cpp](../../examples/websocket_chat.cpp)
