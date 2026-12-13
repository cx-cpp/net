# 9. 다른 서버 호출하기

itda로 다른 서버의 API를 호출합니다. 프로젝트 설정은 [1번](01-first-server.md)과 같습니다. 호출을 받을 서버로 [2번](02-rest-api.md)의 할 일 API를 8080에 켜 두세요.

## 명령줄 프로그램에서

`main.cpp`:

```cpp
#include <ieum/itda/http.hpp>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;

struct Todo {
    std::int64_t id = 0;
    std::string title;
};
ITDA_JSON(Todo, id, title)

itda::Async<> run() {
    const http::Client client({.timeout = std::chrono::seconds(5)});   // 연결을 다시 씁니다
    const std::string url = "http://127.0.0.1:8080/todos";

    const auto added = co_await client.post(url, R"({"title":"우유 사기"})");
    std::printf("추가: %d %s\n", added.status, added.body.c_str());

    const auto reply = co_await client.get(url);
    for (const Todo &todo : itda::Json::parse(reply.body).as<std::vector<Todo>>())
        std::printf("%lld. %s\n", static_cast<long long>(todo.id), todo.title.c_str());
}

int main() {
    try { itda::block_on(run()); }
    catch (const std::exception &error) { std::fprintf(stderr, "%s\n", error.what()); return 1; }
}
```

```console
$ ./build/myserver
추가: 201 {"id":1,"title":"우유 사기"}
1. 우유 사기
```

- `block_on`은 코루틴을 끝까지 실행합니다. `main`처럼 이벤트 루프 밖에서 씁니다.
- 404나 500 응답은 예외가 아닙니다. `status`를 확인하세요. 접속 실패와 시간 초과는 예외입니다.
- 응답 본문은 기본 1 MiB까지 받습니다. `.max_response_body`로 바꿉니다.
- `https://` 주소는 [5번](05-https.md)의 TLS 설정을 하고 `<ieum/itda/tls.hpp>`를 포함하면 됩니다.

## 내 서버의 핸들러에서

서버 안에서는 `block_on`을 쓰지 말고 `co_await`로 호출하세요. 기다리는 동안 다른 요청을 처리합니다.

```cpp
#include <ieum/itda/http.hpp>
#include <exception>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;

// 8080의 할 일 목록을 그대로 전달합니다.
itda::Async<http::Response> todos(http::Client client) {
    try {
        const auto reply = co_await client.get("http://127.0.0.1:8080/todos");
        co_return http::Response::json(reply.body, reply.status);
    } catch (const std::exception &) {
        throw http::Error(502, "todo server unavailable");
    }
}

int main() {
    const http::Client client({.timeout = std::chrono::seconds(5)});
    http::Router router;
    router.get("/todos", todos, client);
    http::run({.port = 8081}, router);
}
```

```console
$ curl http://localhost:8081/todos
[{"id":1,"title":"우유 사기"}]
```

## WebSocket으로 접속하기

[3번](03-websocket-chat.md)의 채팅 서버에 접속해 메시지를 보냅니다.

```cpp
#include <ieum/itda/http.hpp>
#include <cstdio>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;

itda::Async<> run() {
    auto ws = co_await http::connect_websocket("ws://127.0.0.1:8080/chat");
    co_await ws.send("안녕하세요");
    if (auto message = co_await ws.receive()) std::printf("%s\n", message->c_str());
}

int main() { itda::block_on(run()); }
```

```console
$ ./build/myserver
안녕하세요
```

자세한 내용은 [HTTP 클라이언트 사용법](../usage/08-http-client.md)과 [WebSocket 사용법](../usage/10-websocket.md#클라이언트)에 있습니다.

---

- 이전: [8. 빠르게 만들기](08-performance.md)
- 목차: [서버 만들기 가이드](README.md)
- 다음: [10. 서비스에 올리기](10-service.md)
