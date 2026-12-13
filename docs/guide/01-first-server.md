# 1. 첫 서버

## 프로젝트 만들기

```sh
mkdir myserver && cd myserver
```

`CMakeLists.txt`를 만드세요. CMake가 itda를 내려받아 함께 빌드합니다.

```cmake
cmake_minimum_required(VERSION 3.22)
project(myserver LANGUAGES CXX)

include(FetchContent)
FetchContent_Declare(ieum GIT_REPOSITORY https://github.com/dvdsvds/ieum.git GIT_TAG v0.3.0)
FetchContent_MakeAvailable(ieum)

add_executable(myserver main.cpp)
target_link_libraries(myserver PRIVATE ieum::itda)
```

## 코드 작성

`main.cpp`를 만드세요.

```cpp
#include <ieum/itda/http.hpp>

namespace http = ieum::itda::http;

http::Response hello() { return http::Response::text("hello\n"); }

int main() {
    http::Router router;
    router.get("/", hello);
    http::run({.port = 8080}, router);
}
```

요청이 오면 호출되는 함수를 핸들러라고 합니다. `router.get(경로, 함수)`로 연결합니다.

## 실행

```sh
cmake -S . -B build
cmake --build build -j
./build/myserver
```

다른 터미널에서 확인하세요.

```console
$ curl http://localhost:8080/
hello
```

`Ctrl+C`로 끕니다. 코드를 고치면 다시 빌드하고 실행하세요.

## 막힐 때

| 증상 | 확인할 것 |
|---|---|
| `address already in use` | 서버가 이미 켜져 있습니다. 끄거나 포트를 바꾸세요. |
| 다른 컴퓨터에서 접속이 안 됨 | 기본은 이 컴퓨터에서만 접속됩니다. [5번](05-https.md#다른-컴퓨터에서-접속하기)을 보세요. |
| 편집기에서 헤더에 빨간 줄 | `cmake -S . -B build -DCMAKE_EXPORT_COMPILE_COMMANDS=ON`을 실행하고 언어 서버를 다시 시작하세요. |

함수와 옵션은 [설치와 빌드](../usage/01-install.md), [HTTP 서버 사용법](../usage/04-http-server.md)에 있습니다.

---

- 목차: [서버 만들기 가이드](README.md)
- 다음: [2. REST API](02-rest-api.md)
