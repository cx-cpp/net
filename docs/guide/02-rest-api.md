# 2. REST API

할 일 목록을 다루는 API를 만듭니다.

| 요청 | 하는 일 |
|---|---|
| `GET /todos` | 전체 조회 |
| `GET /todos/:id` | 하나 조회 |
| `POST /todos` | 추가 |
| `PUT /todos/:id` | 수정 |
| `DELETE /todos/:id` | 삭제 |

## 준비

```sh
sudo apt-get install -y g++ cmake git   # Ubuntu 기준, 한 번만
mkdir todo && cd todo
```

이 폴더에 `CMakeLists.txt`를 만드세요.

```cmake
cmake_minimum_required(VERSION 3.22)
project(myserver LANGUAGES CXX)

include(FetchContent)
FetchContent_Declare(ieum GIT_REPOSITORY https://github.com/ieum-cpp/ieum.git GIT_TAG v0.4.0)
FetchContent_MakeAvailable(ieum)

add_executable(myserver main.cpp)
target_link_libraries(myserver PRIVATE ieum::itda)
```

### 첫 빌드

서버 코드를 쓰기 전에 빈 `main.cpp`로 한 번 빌드합니다. 이때 itda를 내려받아 컴파일하므로 시간이 걸립니다.

```sh
echo 'int main() {}' > main.cpp
cmake -S . -B build -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build -j
```

오류 없이 끝나면 itda의 헤더를 쓸 수 있습니다. `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`은 편집기가 헤더를 찾게 해 줍니다.

## 코드

`main.cpp`의 내용을 아래 코드로 바꾸세요.

```cpp
#include <ieum/itda/http.hpp>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;
using http::Request, http::Response;

// 응답과 저장에 쓰는 할 일입니다. ITDA_JSON에 적은 멤버가 JSON의 키가 됩니다.
struct Todo {
    std::int64_t id = 0;
    std::string title;
};
ITDA_JSON(Todo, id, title)

// 추가와 수정 요청의 본문입니다.
struct NewTodo {
    std::string title;
};
ITDA_JSON(NewTodo, title)

struct App {
    std::map<std::int64_t, Todo> todos;
    std::int64_t next_id = 1;
};

// 본문의 title을 꺼냅니다. 본문이 NewTodo 모양이 아니거나 title이 비어 있으면 400으로 응답합니다.
std::string title_of(const Request &request) {
    const std::string title = request.json<NewTodo>().title;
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
    std::vector<Todo> list;
    for (const auto &[id, todo] : app->todos) list.push_back(todo);
    return Response::json(list);
}

Response get_todo(Request request, itda::State<App> app) { return Response::json(app->todos[id_of(request, app)]); }

Response add_todo(Request request, itda::State<App> app) {
    const Todo todo{app->next_id, title_of(request)};
    ++app->next_id;
    app->todos[todo.id] = todo;
    return Response::json(todo, 201);
}

Response update_todo(Request request, itda::State<App> app) {
    Todo &todo = app->todos[id_of(request, app)];
    todo.title = title_of(request);
    return Response::json(todo);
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

## 빌드와 실행

`main.cpp`를 저장한 뒤 다시 빌드합니다. 코드를 고칠 때마다 이 명령만 실행하면 됩니다.

```sh
cmake --build build -j
./build/myserver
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
- `ITDA_JSON(타입, 멤버...)`를 적은 구조체는 `request.json<타입>()`으로 읽고 `Response::json(값)`으로 보냅니다. 멤버가 빠졌거나 타입이 다르면 저절로 400입니다. 구조체로 만들지 않고 `request.json()["title"].as_string()`처럼 읽을 수도 있습니다.
- `throw http::Error(상태, 메시지)`는 그 상태와 `{"error": 메시지}`로 응답합니다. 잘못된 JSON과 정수가 아닌 `:id`는 저절로 400이 됩니다.
- 할 일은 메모리에만 있어 서버를 끄면 사라집니다.
- `http::run`에 `.threads`를 2 이상 지정하면 `App`을 `std::mutex`로 보호해야 합니다.
- 데이터베이스처럼 기다려야 하는 블로킹 호출은 [`itda::offload`](../usage/04-http-server.md#블로킹-작업-넘기기-itdaoffload)로 넘기세요.

자세한 내용은 [HTTP 서버 사용법](../usage/04-http-server.md)과 [JSON 사용법](../usage/09-json.md)에 있습니다.

---

- 이전: [1. 첫 서버](01-first-server.md)
- 목차: [서버 만들기 가이드](README.md)
- 다음: [3. 채팅](03-websocket-chat.md)
