# 7. 합친 서버

2–6번의 기능을 프로그램 하나에 넣습니다. 이런 구조를 모놀리식 서버라고 합니다. OpenSSL 3([5번](05-https.md))과 zlib 개발 패키지(`sudo apt-get install -y zlib1g-dev`)가 필요합니다.

| 포트 | 경로 | 하는 일 |
|---|---|---|
| 8443 (HTTPS) | `/todos` | REST API |
| | `/chat` | WebSocket 채팅 |
| | `/upload`, `/files/이름` | 업로드와 내려받기 |
| | `/page/index.html` | 채팅 페이지 |
| 9000 (TCP) | | 줄 단위 echo |

HTTP가 아닌 TCP 서버는 포트를 따로 씁니다. 두 서버를 한 이벤트 루프에서 돌리려고 `http::run` 대신 `http::serve_tls`를 사용합니다.

## 준비

```sh
sudo apt-get install -y g++ cmake git libssl-dev zlib1g-dev   # Ubuntu 기준, 한 번만
mkdir all && cd all
```

이 폴더에 `CMakeLists.txt`를 만드세요.

```cmake
cmake_minimum_required(VERSION 3.22)
project(myserver LANGUAGES CXX)

include(FetchContent)
FetchContent_Declare(ieum GIT_REPOSITORY https://github.com/ieum-cpp/ieum.git GIT_TAG v0.4.0)
set(ITDA_TLS ON)
set(ITDA_ZLIB ON)
FetchContent_MakeAvailable(ieum)

add_executable(myserver main.cpp)
target_link_libraries(myserver PRIVATE ieum::itda ieum::itda_tls ieum::itda_zlib)
```

### 첫 빌드

서버 코드를 쓰기 전에 빈 `main.cpp`로 한 번 빌드합니다. 이때 itda를 내려받아 컴파일하므로 시간이 걸립니다.

```sh
echo 'int main() {}' > main.cpp
cmake -S . -B build -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build -j
```

오류 없이 끝나면 itda의 헤더를 쓸 수 있습니다. `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`은 편집기가 헤더를 찾게 해 줍니다.

시험용 인증서:

```sh
openssl req -x509 -newkey rsa:2048 -nodes -keyout key.pem -out cert.pem -days 30 \
  -subj /CN=localhost -addext "subjectAltName=DNS:localhost,IP:127.0.0.1"
```

## 서버 코드

`main.cpp`의 내용을 아래 코드로 바꾸세요.

```cpp
#include <ieum/itda/http.hpp>
#include <ieum/itda/tls.hpp>
#include <ieum/itda/compress.hpp>   // 큰 텍스트·JSON 응답을 gzip으로 보냅니다
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;
using http::Request, http::Response;

// ---- REST API ----
struct Todo {
    std::int64_t id = 0;
    std::string title;
};
ITDA_JSON(Todo, id, title)
struct NewTodo {
    std::string title;
};
ITDA_JSON(NewTodo, title)

struct App {
    std::map<std::int64_t, Todo> todos;
    std::int64_t next_id = 1;
};

Response list_todos(itda::State<App> app) {
    std::vector<Todo> list;
    for (const auto &[id, todo] : app->todos) list.push_back(todo);
    return Response::json(list);
}

Response add_todo(Request request, itda::State<App> app) {
    const std::string title = request.json<NewTodo>().title;
    if (title.empty()) throw http::Error(400, "title is required");
    const Todo todo{app->next_id++, title};
    app->todos[todo.id] = todo;
    return Response::json(todo, 201);
}

Response delete_todo(Request request, itda::State<App> app) {
    if (!app->todos.erase(request.param_int("id"))) throw http::Error(404, "no such todo");
    return Response::text("", 204);
}

// ---- 채팅 ----
itda::Async<> chat(http::WebSocket ws, http::Group room) {
    room.add(ws);
    while (auto message = co_await ws.receive()) room.post(*message);
}

// ---- 파일 업로드 ----
bool safe_name(const std::string &name) {
    return !name.empty() && name.front() != '.' && name.find('/') == std::string::npos && name.find('\0') == std::string::npos;
}

itda::Async<Response> upload(Request request, http::Body body, http::Group room) {
    const std::string name = request.query("name");
    if (!safe_name(name)) co_return Response::text("bad name\n", 400);
    const std::string part = "files/." + name + ".part";
    std::ofstream out(part, std::ios::binary);
    while (auto piece = co_await body.next()) out << *piece;
    out.close();
    if (!out) co_return Response::text("cannot save\n", 500);
    std::filesystem::rename(part, "files/" + name);
    room.post("파일이 올라왔습니다: /files/" + name);   // 채팅으로 알립니다
    co_return Response::text("ok\n", 201);
}

// ---- TCP (줄 단위 echo) ----
itda::Async<> session(itda::TcpStream stream) {
    std::array<char, 1024> chunk;
    std::string pending;
    while (auto n = co_await stream.read_some(std::as_writable_bytes(std::span(chunk)), itda::Clock::now() + std::chrono::seconds(60))) {
        pending.append(chunk.data(), n);
        for (auto end = pending.find('\n'); end != std::string::npos; end = pending.find('\n')) {
            const std::string line = pending.substr(0, end + 1);
            pending.erase(0, end + 1);
            co_await stream.write_all(line);
        }
        if (pending.size() > 4096) co_return;
    }
}

itda::Async<> serve_tcp(itda::EventLoop &loop, itda::TcpListener &listener) {
    while (true) loop.spawn(session(co_await listener.accept()));
}

int main() {
    std::filesystem::create_directory("files");

    itda::State<App> app;
    http::Group room;
    http::Router router;
    router.get("/todos", list_todos, app)
          .post("/todos", add_todo, app)
          .del("/todos/:id", delete_todo, app)
          .websocket("/chat", chat, room)
          .post("/upload", upload, room);
    router.files("/files", "files");
    router.files("/page", "public");

    itda::EventLoop loop;
    itda::TlsContext context("cert.pem", "key.pem");
    itda::TcpListener web(loop, "127.0.0.1", 8443);
    itda::TcpListener raw(loop, "127.0.0.1", 9000);
    loop.spawn(http::serve_tls(loop, web, context, router));
    loop.spawn(serve_tcp(loop, raw));
    loop.run();
}
```

## 페이지

`public/index.html`:

```html
<!DOCTYPE html>
<html lang="ko">
<head><meta charset="utf-8"><title>myserver</title></head>
<body>
  <ul id="log"></ul>
  <input id="text" placeholder="메시지를 쓰고 Enter">
  <p><input id="file" type="file"></p>
  <script>
    const log = document.getElementById("log");
    const text = document.getElementById("text");
    const scheme = location.protocol === "https:" ? "wss://" : "ws://";
    const socket = new WebSocket(scheme + location.host + "/chat");

    function show(event) {
      const line = document.createElement("li");
      line.textContent = event.data;
      log.appendChild(line);
    }
    function send(event) {
      if (event.key !== "Enter" || !text.value) return;
      socket.send(text.value);
      text.value = "";
    }
    socket.onmessage = show;
    text.onkeydown = send;

    const file = document.getElementById("file");
    function upload() {
      const chosen = file.files[0];
      if (chosen) fetch("/upload?name=" + encodeURIComponent(chosen.name), { method: "POST", body: chosen });
    }
    file.onchange = upload;
  </script>
</body>
</html>
```

## 확인

```sh
cmake --build build -j
./build/myserver
```

브라우저로 https://localhost:8443/page/index.html 을 창 두 개로 여세요. 인증서 경고는 "고급"에서 계속 진행하세요. 채팅을 쓰거나 파일을 올리면 양쪽에 보입니다.

다른 터미널에서:

```console
$ curl --cacert cert.pem -d '{"title":"우유 사기"}' https://localhost:8443/todos
{"id":1,"title":"우유 사기"}
$ printf 'hello\n' | nc -q1 127.0.0.1 9000
hello
```

## 알아 둘 것

- 루프 하나, 스레드 하나로 돌아서 `App`에 잠금이 필요 없습니다. 오래 걸리는 작업을 넣으면 두 포트가 함께 멈춥니다.
- `Ctrl+C`로 끄면 처리 중인 요청도 바로 끊깁니다.
- 로그인이 없습니다. 연습용으로만 사용하세요.
- 기능이 늘어나면 `main.cpp`를 기능별 파일로 나누세요.

압축은 [8번](08-performance.md#응답-압축)에 설명이 있습니다. 기능별 설명은 [2. REST API](02-rest-api.md), [3. 채팅](03-websocket-chat.md), [4. 파일 업로드](04-file-upload.md), [5. HTTPS와 공개](05-https.md), [6. TCP와 UDP 서버](06-tcp-server.md)에 있습니다.

---

- 이전: [6. TCP와 UDP 서버](06-tcp-server.md)
- 목차: [서버 만들기 가이드](README.md)
- 다음: [8. 빠르게 만들기](08-performance.md)
