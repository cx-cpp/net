# 8. 빠르게 만들기

동작하는 서버를 더 빠르게 만드는 방법입니다. 아래 코드는 네 가지를 한 서버에 넣은 것이며, 필요한 것만 골라 쓰면 됩니다.

| 상황 | 방법 |
|---|---|
| 보내는 텍스트·JSON이 커서 전송이 느림 | [응답 압축](#응답-압축) |
| CPU 코어 하나가 가득 참 | [멀티스레드](#멀티스레드) |
| 핸들러가 파일이나 데이터베이스를 오래 기다림 | [블로킹 작업 넘기기](#블로킹-작업-넘기기) |
| 작은 요청이 아주 많음 | [io_uring](#io_uring) |

## 준비

```sh
sudo apt-get install -y g++ cmake git zlib1g-dev   # Ubuntu 기준, 한 번만
mkdir perf && cd perf
```

이 폴더에 `CMakeLists.txt`를 만드세요.

```cmake
cmake_minimum_required(VERSION 3.22)
project(myserver LANGUAGES CXX)

include(FetchContent)
FetchContent_Declare(ieum GIT_REPOSITORY https://github.com/ieum-cpp/ieum.git GIT_TAG v0.4.0)
set(IEUM_NET_ZLIB ON)
FetchContent_MakeAvailable(ieum)

add_executable(myserver main.cpp)
target_link_libraries(myserver PRIVATE ieum::net ieum::net_zlib ieum::concurrency)
```

### 첫 빌드

서버 코드를 쓰기 전에 빈 `main.cpp`로 한 번 빌드합니다. 이때 net을 내려받아 컴파일하므로 시간이 걸립니다.

```sh
echo 'int main() {}' > main.cpp
cmake -S . -B build -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

오류 없이 끝나면 net의 헤더를 쓸 수 있습니다. `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`은 편집기가 헤더를 찾게 해 줍니다.

`-DCMAKE_BUILD_TYPE=Release`를 빼면 최적화 없이 빌드됩니다.

## 코드

`main.cpp`의 내용을 아래 코드로 바꾸세요.

```cpp
#include <ieum/net/http.hpp>
#include <ieum/net/compress.hpp>   // 응답 압축
#include <ieum/net/offload.hpp>    // 블로킹 작업 넘기기
#include <chrono>
#include <string>
#include <thread>
#include <vector>

namespace net = ieum::net;
namespace http = ieum::net::http;

struct Item { int id = 0; std::string name; };
IEUM_JSON(Item, id, name)

http::Response items() {
    std::vector<Item> list;
    for (int i = 0; i < 1000; ++i) list.push_back({i, "item " + std::to_string(i)});
    return http::Response::json(list);   // 1 KiB를 넘으므로 압축해서 보냅니다
}

std::string read_report() {
    std::this_thread::sleep_for(std::chrono::seconds(1));   // 오래 걸리는 작업이라고 가정합니다
    return "report\n";
}

net::Async<http::Response> report(ieum::concurrency::Pool pool) {
    const auto text = co_await net::offload(pool, [] { return read_report(); });
    co_return http::Response::text(text);
}

int main() {
    http::Router router;
    router.get("/items", items);
    router.get("/report", report, ieum::concurrency::Pool(4));
    http::run({.port = 8080, .threads = 4}, router);
}
```

## 빌드와 실행

`main.cpp`를 저장한 뒤 다시 빌드합니다. 코드를 고칠 때마다 이 명령만 실행하면 됩니다.

```sh
cmake --build build -j
./build/myserver
```

## 응답 압축

`<ieum/net/compress.hpp>`를 포함하면 gzip을 받겠다는 클라이언트에게 1 KiB 이상의 텍스트·JSON 응답을 압축해서 보냅니다. 핸들러는 바꾸지 않습니다.

```console
$ curl -s -o /dev/null -w '%{size_download}\n' http://localhost:8080/items
28781
$ curl -s -o /dev/null -w '%{size_download}\n' -H 'Accept-Encoding: gzip' http://localhost:8080/items
4437
```

세션 토큰 같은 비밀 값과 사용자가 보낸 내용이 한 응답에 함께 들어가면 압축을 끄세요(응답에 `Cache-Control: no-transform`). 조건은 [응답 압축](../usage/04-http-server.md#응답-압축)에 있습니다.

## 멀티스레드

`.threads = 4`를 지정하면 이벤트 루프 4개가 각자의 스레드에서 연결을 나눠 받습니다. 코어 수를 넘게 지정해도 빨라지지 않습니다.

핸들러가 함께 쓰는 값(`net::State`)은 여러 스레드에서 동시에 접근하므로 `std::mutex`로 보호해야 합니다. [2번](02-rest-api.md)의 `App`이라면 `std::mutex`를 넣고 핸들러마다 `std::lock_guard`를 잡으세요.

## 블로킹 작업 넘기기

핸들러 안에서 오래 기다리는 함수를 부르면 그 루프의 모든 연결이 함께 멈춥니다. `co_await net::offload(pool, 작업)`은 작업을 다른 스레드에서 실행하고, 그동안 루프는 다른 요청을 처리합니다. `ieum::concurrency`를 함께 링크합니다.

아래 요청이 1초를 기다리는 동안에도 `/items`는 바로 응답합니다.

```console
$ curl http://localhost:8080/report
report
```

## io_uring

`CMakeLists.txt`의 `FetchContent_MakeAvailable` 위에 `set(IEUM_NET_IOURING ON)`을 넣으면, 평문 TCP의 읽기와 쓰기에 io_uring을 사용합니다. 코드는 바꾸지 않습니다. Linux 5.19 이상이 필요하고, 쓸 수 없는 환경(Docker 기본 설정 등)에서는 자동으로 epoll을 사용합니다.

[측정](../benchmarks/iouring.md)에서는 작은 응답과 연결 16~512개에서 11~29% 빨랐고, 연결 2000개에서는 8% 느렸습니다. HTTPS에는 효과가 없습니다. 켜기 전과 후를 직접 재 보고 정하세요.

## 잴 때

- `-DCMAKE_BUILD_TYPE=Release`로 빌드하세요. 지정하지 않으면 최적화 없이 빌드됩니다.
- 부하 도구(`wrk` 등)는 서버와 다른 코어에서 실행하세요.

---

- 이전: [7. 합친 서버](07-all-in-one.md)
- 목차: [서버 만들기 가이드](README.md)
- 다음: [9. 다른 서버 호출하기](09-client.md)
