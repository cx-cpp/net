# 1. 설치와 빌드

itda는 IEUM 컬렉션의 첫 번째 라이브러리입니다. 컬렉션 전체를 받아서 필요한 것만 쓰는 방식이고, 세 가지 방법을 모두 새 프로젝트로 직접 확인했습니다. 어느 방법이든 소스에서는 `#include <ieum/itda.hpp>` 하나로 시작할 수 있습니다. vcpkg와 Conan 패키지는 아직 없습니다.

이 문서의 예제 코드는 `namespace itda = ieum::itda;` 별칭을 쓴다고 보면 됩니다. 라이브러리는 별칭을 만들지 않으니 필요하면 소스 맨 위에 직접 적으세요.

## 방법 0: 설치하고 `find_package`

```sh
cmake -S ieum-net -B ieum-net/build -DCMAKE_BUILD_TYPE=Release
cmake --build ieum-net/build
cmake --install ieum-net/build --prefix ~/.local     # 또는 /usr/local
```

```cmake
find_package(ieum REQUIRED COMPONENTS itda)
add_executable(my_server main.cpp)
target_link_libraries(my_server PRIVATE ieum::itda)    # TLS를 켰다면 ieum::itda_tls도, 설치된 것 전부는 ieum::all
```

내 프로젝트를 설정할 때 `-DCMAKE_PREFIX_PATH=~/.local`을 주면 설치 위치를 찾습니다. 설치하지 않은 컴포넌트를 `COMPONENTS`에 적으면 `find_package`가 실패합니다. TLS를 켜고(`-DITDA_TLS=ON`) 설치했다면 `find_package`가 OpenSSL도 함께 찾습니다. 설치 규칙은 IEUM이 최상위 프로젝트일 때만 켜지며(`IEUM_INSTALL`), 다른 프로젝트에 `add_subdirectory`로 넣을 때는 만들지 않습니다.

## 방법 1: CMake `add_subdirectory` 또는 `FetchContent`

저장소를 `vendor/ieum`에 복사하거나 git submodule로 넣습니다.

```cmake
cmake_minimum_required(VERSION 3.22)
project(my_server CXX)

add_subdirectory(vendor/ieum)

add_executable(my_server main.cpp)
target_link_libraries(my_server PRIVATE ieum::itda)
```

- `ieum::itda`를 링크하면 `include` 경로, C++20 설정, Threads가 따라옵니다.
- 다른 프로젝트에 포함될 때는 테스트, 예제, 설치 규칙을 만들지 않습니다(`PROJECT_IS_TOP_LEVEL`).
- 컬렉션의 다른 라이브러리가 필요 없으면 `-DIEUM_BUILD_<이름>=OFF`로 끌 수 있습니다 (지금은 `IEUM_BUILD_ITDA` 하나).

`FetchContent`로 받아도 같습니다.

```cmake
include(FetchContent)
FetchContent_Declare(ieum GIT_REPOSITORY <저장소 주소> GIT_TAG <태그나 커밋>)
FetchContent_MakeAvailable(ieum)
target_link_libraries(my_server PRIVATE ieum::itda)
```

## 방법 2: 컴파일러로 직접

```sh
g++ -std=c++20 -O2 -pthread -I vendor/ieum/libs/itda/include main.cpp vendor/ieum/libs/itda/src/*.cpp -o my_server
```

itda의 소스는 `src/event_loop.cpp`, `src/tcp.cpp`, `src/http.cpp`, `src/http_client.cpp`, `src/http_files.cpp`, `src/json.cpp` 여섯 개입니다. TCP만 쓰면 나머지는 빼도 됩니다. TLS까지 쓰려면 `src/tls.cpp`를 더하고 `-lssl -lcrypto`를 링크하세요.

## IEUM을 직접 빌드하고 테스트하기

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

| 옵션 | 뜻 |
|---|---|
| `-DCMAKE_BUILD_TYPE=Release` | 최적화 빌드. 성능을 잴 때는 반드시 이것으로 |
| `-DITDA_TLS=ON` | itda의 TLS 모듈(`ieum::itda_tls`)을 빌드. OpenSSL 3 필요 |
| `-DIEUM_BUILD_ITDA=OFF` | itda를 빌드하지 않음 (기본 ON) |
| `-DIEUM_BUILD_TESTS=OFF`, `-DIEUM_BUILD_EXAMPLES=OFF` | 테스트나 예제를 빌드하지 않음 (최상위일 때 기본 ON) |
| `-DIEUM_INSTALL=OFF` | 설치 규칙을 만들지 않음 (최상위일 때 기본 ON) |
| `-DIEUM_SANITIZE=ON` | AddressSanitizer와 UBSan. 개발 중 테스트용이며 느림 |

빌드되는 실행 파일은 `build/` 바로 아래에 `echo_server`, `http_server`, `http_json`, `http_client`, `http_run_async`, `http_router`, `tcp_line_server`와 테스트 세 개(`itda_tests`, `itda_http_tests`, `itda_json_tests`)로 놓입니다. 예제 설명은 [파일별 설명](../files/README.md)에 있습니다.

## 내 프로그램도 sanitizer로 돌려 보기

코루틴은 참조 수명 실수가 잦아서 개발 중에는 sanitizer를 켜는 것이 좋습니다.

```sh
g++ -std=c++20 -g -fsanitize=address,undefined -pthread -I vendor/ieum/libs/itda/include main.cpp vendor/ieum/libs/itda/src/*.cpp -o my_server
```
