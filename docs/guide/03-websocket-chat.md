# 3. 채팅

WebSocket은 연결을 열어 두고 서버가 먼저 메시지를 보낼 수 있는 방식입니다.

## 준비

```sh
sudo apt-get install -y g++ cmake git   # Ubuntu 기준, 한 번만
mkdir chat && cd chat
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

## 서버

`main.cpp`의 내용을 아래 코드로 바꾸세요.

```cpp
#include <ieum/itda/http.hpp>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;

itda::Async<> chat(http::WebSocket ws, http::Group room) {
    room.add(ws);                            // 연결이 끝나면 저절로 빠집니다
    while (auto message = co_await ws.receive())
        room.post(*message);                 // 모두에게 보냅니다
}

int main() {
    http::Group room;                        // 접속한 사람들의 목록
    http::Router router;
    router.websocket("/chat", chat, room);
    router.files("/page", "public");         // public 폴더의 파일을 보여 줍니다
    http::run({.port = 8080}, router);
}
```

## 페이지

`public/index.html`:

```html
<!DOCTYPE html>
<html lang="ko">
<head><meta charset="utf-8"><title>chat</title></head>
<body>
  <ul id="log"></ul>
  <input id="text" placeholder="메시지를 쓰고 Enter">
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
  </script>
</body>
</html>
```

## 빌드와 실행

`main.cpp`를 저장한 뒤 다시 빌드합니다. 코드를 고칠 때마다 이 명령만 실행하면 됩니다.

```sh
cmake --build build -j
```

실행은 아래 [확인](#확인)에서 합니다.

## 확인

`public` 폴더가 있는 곳에서 `./build/myserver`를 실행하고 http://localhost:8080/page/index.html 을 창 두 개로 여세요. 한쪽에서 쓴 글이 양쪽에 보이면 됩니다.

더 자세한 내용은 [WebSocket 사용법](../usage/10-websocket.md)에 있습니다.

---

- 이전: [2. REST API](02-rest-api.md)
- 목차: [서버 만들기 가이드](README.md)
- 다음: [4. 파일 업로드](04-file-upload.md)
