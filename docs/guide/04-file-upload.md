# 4. 파일 업로드

파일을 받아 저장하고 다시 내려주는 서버를 만듭니다.

## 준비

```sh
sudo apt-get install -y g++ cmake git   # Ubuntu 기준, 한 번만
mkdir upload && cd upload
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
#include <filesystem>
#include <fstream>
#include <string>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;

// 폴더 밖에 저장하지 못하게 이름을 검사합니다.
bool safe_name(const std::string &name) {
    return !name.empty() && name.front() != '.' && name.find('/') == std::string::npos && name.find('\0') == std::string::npos;
}

itda::Async<http::Response> upload(http::Request request, http::Body body) {
    const std::string name = request.query("name");
    if (!safe_name(name)) co_return http::Response::text("bad name\n", 400);
    const std::string part = "files/." + name + ".part";   // 받는 동안에는 숨긴 이름
    std::ofstream out(part, std::ios::binary);
    while (auto piece = co_await body.next()) out << *piece;
    out.close();
    if (!out) co_return http::Response::text("cannot save\n", 500);
    std::filesystem::rename(part, "files/" + name);
    co_return http::Response::text("ok\n", 201);
}

int main() {
    std::filesystem::create_directory("files");   // router.files보다 먼저 있어야 합니다
    http::Router router;
    router.post("/upload", upload);
    router.files("/files", "files");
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
$ echo hi > note.txt
$ curl --data-binary @note.txt "http://localhost:8080/upload?name=note.txt"
ok
$ curl http://localhost:8080/files/note.txt
hi
```

## 알아 둘 것

- `http::Body`를 받는 핸들러는 본문을 조각으로 받아 파일 전체를 메모리에 담지 않습니다.
- 한 번에 올릴 수 있는 크기는 기본 100 MiB입니다. `.limits = {.max_streamed_body = 바이트}`로 바꿉니다.
- 전송이 중간에 끊기면 `.part` 파일이 남습니다. `.`으로 시작하는 이름은 `safe_name`이 거절하므로 완성된 파일과 섞이지 않습니다.
- 공백이나 한글이 있는 이름은 내려받는 주소가 맞지 않을 수 있습니다. 처음에는 영문 이름으로 시험하세요.
- 로그인이 없어 누구나 올리고 덮어쓸 수 있습니다. 연습용으로만 사용하세요.

HTML 폼으로 올리는 방법(`multipart/form-data`)은 [10. 서비스에 올리기](10-service.md)에 있습니다.

자세한 내용은 [스트리밍 요청 본문](../usage/04-http-server.md#스트리밍-요청-본문)과 [파일 서빙](../usage/04-http-server.md#파일-서빙)에 있습니다.

---

- 이전: [3. 채팅](03-websocket-chat.md)
- 목차: [서버 만들기 가이드](README.md)
- 다음: [5. HTTPS와 공개](05-https.md)
