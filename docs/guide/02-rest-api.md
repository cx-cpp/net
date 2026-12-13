# 2. REST API

할 일 목록을 다루는 API를 만듭니다. 프로젝트 설정은 [1번](01-first-server.md)과 같습니다.

| 요청 | 하는 일 |
|---|---|
| `GET /todos` | 전체 조회 |
| `GET /todos/:id` | 하나 조회 |
| `POST /todos` | 추가 |
| `PUT /todos/:id` | 수정 |
| `DELETE /todos/:id` | 삭제 |

## 코드

`main.cpp`:

```cpp
#include <ieum/itda/http.hpp>
#include <cstdint>
#include <map>
#include <string>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;
using itda::Json;
using http::Request, http::Response;

struct App {
    std::map<std::int64_t, std::string> todos;
    std::int64_t next_id = 1;
};

Json to_json(std::int64_t id, std::string title) { return Json{{"id", id}, {"title", title}}; }

// 본문의 title을 꺼냅니다. 없으면 400으로 응답합니다.
std::string title_of(const Request &request) {
    const std::string title = request.json()["title"].as_string();
    if (title.empty()) throw http::Error(400, "title is required");
    return title;
}

// 경로의 :id를 꺼냅니다. 그런 할 일이 없으면 404로 응답합니다.
std::int64_t id_of(const Request &request, itda::State<App> app) {
    const std::int64_t id = request.param_int("id");
    if (!app->todos.contains(id)) throw http::Error(404, "no such todo");
    return id;
}

Response list_todos(itda::State<App> app) {
    Json list = Json::array();
    for (const auto &[id, title] : app->todos) list.push_back(to_json(id, title));
    return Response::json(list);
}

Response get_todo(Request request, itda::State<App> app) {
    const auto id = id_of(request, app);
    return Response::json(to_json(id, app->todos[id]));
}

Response add_todo(Request request, itda::State<App> app) {
    const auto title = title_of(request);
    const auto id = app->next_id++;
    app->todos[id] = title;
    return Response::json(to_json(id, title), 201);
}

Response update_todo(Request request, itda::State<App> app) {
    const auto id = id_of(request, app);
    app->todos[id] = title_of(request);
    return Response::json(to_json(id, app->todos[id]));
}

Response delete_todo(Request request, itda::State<App> app) {
    app->todos.erase(id_of(request, app));
    return Response::text("", 204);
}

int main() {
    itda::State<App> app;

    http::Router router;
    router.get("/todos", list_todos, app)
          .get("/todos/:id", get_todo, app)
          .post("/todos", add_todo, app)
          .put("/todos/:id", update_todo, app)
          .del("/todos/:id", delete_todo, app);
    http::run({.port = 8080}, router);
}
```

## 확인

```console
$ curl -d '{"title":"우유 사기"}' http://localhost:8080/todos
{"id":1,"title":"우유 사기"}
$ curl http://localhost:8080/todos
[{"id":1,"title":"우유 사기"}]
$ curl -X PUT -d '{"title":"빵 사기"}' http://localhost:8080/todos/1
{"id":1,"title":"빵 사기"}
$ curl -i -X DELETE http://localhost:8080/todos/1
HTTP/1.1 204 No Content
$ curl http://localhost:8080/todos/1
{"error":"no such todo"}
```

## 알아 둘 것

- `itda::State<App>`은 모든 핸들러가 함께 쓰는 객체입니다. 등록할 때 함수 뒤에 넘깁니다.
- `throw http::Error(상태, 메시지)`는 그 상태와 `{"error": 메시지}`로 응답합니다. 잘못된 JSON과 정수가 아닌 `:id`는 저절로 400이 됩니다.
- 할 일은 메모리에만 있어 서버를 끄면 사라집니다.
- `http::run`에 `.threads`를 2 이상 지정하면 `App`을 `std::mutex`로 보호해야 합니다.
- 데이터베이스처럼 기다려야 하는 블로킹 호출은 [`itda::offload`](../usage/04-http-server.md#블로킹-작업-넘기기-itdaoffload)로 넘기세요.

자세한 내용은 [HTTP 서버 사용법](../usage/04-http-server.md)과 [JSON 사용법](../usage/09-json.md)에 있습니다.

---

- 이전: [1. 첫 서버](01-first-server.md)
- 목차: [서버 만들기 가이드](README.md)
- 다음: [3. 채팅](03-websocket-chat.md)
