# 1. 첫 서버

## 프로젝트 만들기

```sh
sudo apt-get install -y g++ cmake git   # Ubuntu 기준, 한 번만
mkdir myserver && cd myserver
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

## 코드 작성

`main.cpp`의 내용을 아래 코드로 바꾸세요.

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

다시 빌드하고 실행합니다.

```sh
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
| `ieum/itda/http.hpp: No such file or directory` | `g++ main.cpp`를 직접 실행하면 헤더를 찾지 못합니다. `cmake --build build`로 빌드하세요. |
| `address already in use` | 서버가 이미 켜져 있습니다. 끄거나 포트를 바꾸세요. |
| 다른 컴퓨터에서 접속이 안 됨 | 기본은 이 컴퓨터에서만 접속됩니다. [5번](05-https.md#다른-컴퓨터에서-접속하기)을 보세요. |
| 편집기에서 헤더에 빨간 줄 | `build/compile_commands.json`이 생겼는지 확인하고 언어 서버를 다시 시작하세요. |

함수와 옵션은 [설치와 빌드](../usage/01-install.md), [HTTP 서버 사용법](../usage/04-http-server.md)에 있습니다.

---

- 목차: [서버 만들기 가이드](README.md)
- 다음: [2. REST API](02-rest-api.md)
