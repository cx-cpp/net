# 1. 설치와 빌드

본 문서는 IEUM을 프로젝트에 추가하고 빌드하는 방법을 설명합니다. 추가 방법은 네 가지입니다. vcpkg와 Conan 패키지는 아직 없습니다.

## FetchContent

CMake가 저장소를 내려받아 함께 빌드합니다.

```cmake
cmake_minimum_required(VERSION 3.22)
project(app LANGUAGES CXX)

include(FetchContent)
FetchContent_Declare(ieum GIT_REPOSITORY https://github.com/ieum-cpp/ieum.git GIT_TAG v0.4.0)
FetchContent_MakeAvailable(ieum)

add_executable(app main.cpp)
target_link_libraries(app PRIVATE ieum::net)
```

이 문서는 릴리스 `v0.4.0`을 기준으로 합니다. 버전별 변경점은 [CHANGELOG](../../../../CHANGELOG.md)에 있습니다. 아직 릴리스하지 않은 코드를 쓰려면 `GIT_TAG`에 `main`이나 커밋 해시를 지정하세요.

## add_subdirectory

저장소를 프로젝트 안에 복사하거나 git submodule로 추가합니다.

```cmake
add_subdirectory(vendor/ieum)
target_link_libraries(app PRIVATE ieum::net)
```

## find_package

설치한 뒤 사용합니다.

```sh
cmake -S ieum -B ieum/build -DCMAKE_BUILD_TYPE=Release
cmake --build ieum/build
cmake --install ieum/build --prefix ~/.local
```

```cmake
find_package(ieum REQUIRED COMPONENTS net)
target_link_libraries(app PRIVATE ieum::net)
```

설치 위치는 `-DCMAKE_PREFIX_PATH=~/.local`로 지정합니다.

## 컴파일러로 직접 빌드

TLS 없이 사용할 때의 명령입니다.

```sh
S=vendor/ieum/libs/net/src
g++ -std=c++20 -O2 -pthread -I vendor/ieum/libs/net/include main.cpp \
    $S/event_loop.cpp $S/tcp.cpp $S/http_message.cpp $S/http_router.cpp $S/http_server.cpp $S/http_client.cpp \
    $S/http_files.cpp $S/http2.cpp $S/hpack.cpp $S/websocket.cpp $S/websocket_client.cpp $S/http2_client.cpp $S/http2_tunnel.cpp \
    $S/udp.cpp $S/affinity.cpp $S/multipart.cpp $S/rate_limit.cpp $S/session.cpp $S/encoding.cpp $S/worker.cpp $S/json.cpp -o app
```

TLS를 사용하면 `$S/tls.cpp $S/password.cpp`를 추가하고 `-lssl -lcrypto`를 링크합니다.

## CMake 대상

| 대상 | 내용 |
|---|---|
| `ieum::net` | TCP, HTTP, JSON |
| `ieum::net_tls` | TLS 모듈. `IEUM_NET_TLS=ON`일 때 생성합니다. |
| `ieum::net_zlib` | 압축 모듈. `IEUM_NET_ZLIB=ON`일 때 생성합니다. |
| `ieum::concurrency` | 스레드 풀. [`net::offload`](04-http-server.md#블로킹-작업-넘기기-netoffload)에 필요합니다. |
| `ieum::all` | 빌드한 모든 라이브러리 |

## CMake 옵션

| 옵션 | 기본값 | 설명 |
|---|---|---|
| `IEUM_NET_TLS` | `OFF` | TLS 모듈을 빌드합니다. OpenSSL 3이 필요합니다. |
| `IEUM_NET_ZLIB` | `OFF` | 압축 모듈을 빌드합니다. zlib이 필요합니다. |
| `IEUM_NET_IOURING` | `OFF` | 평문 TCP의 읽기와 쓰기에 io_uring을 사용합니다. Linux 5.19 이상이 아니거나 커널이 막으면 epoll을 사용합니다. [측정 결과](../benchmarks/iouring.md) |
| `IEUM_BUILD_NET`, `IEUM_BUILD_CONCURRENCY` | `ON` | 해당 라이브러리를 빌드합니다. |
| `IEUM_BUILD_TESTS` | 최상위 프로젝트일 때 `ON` | 테스트를 빌드합니다. |
| `IEUM_BUILD_EXAMPLES` | 최상위 프로젝트일 때 `ON` | 예제를 빌드합니다. |
| `IEUM_INSTALL` | 최상위 프로젝트일 때 `ON` | 설치 규칙을 생성합니다. |
| `IEUM_SANITIZE` | `OFF` | AddressSanitizer와 UBSan을 사용합니다. |
| `IEUM_FUZZ` | `OFF` | libFuzzer 대상을 빌드합니다. clang이 필요합니다. [퍼징](../testing/fuzzing.md) |
| `IEUM_FUZZ_THREADS` | `OFF` | 여러 스레드 대상을 ThreadSanitizer로 빌드합니다. concurrency가 필요합니다. |

성능을 측정할 때는 `-DCMAKE_BUILD_TYPE=Release`를 지정합니다.

## 저장소 빌드와 테스트

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

실행 파일은 `build/` 바로 아래에 생성됩니다. 예제 소스는 [examples](../../examples/)에 있습니다.
