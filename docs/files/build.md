# 빌드와 개발 환경 파일

## 루트 `CMakeLists.txt` (컬렉션)

| 항목 | 내용 |
|---|---|
| `project(ieum VERSION 0.1.0 LANGUAGES CXX)` | 최소 CMake 3.22 |
| 옵션 `IEUM_SANITIZE` | 켜면 `-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer`를 모든 대상에 적용. 오류가 나면 계속 진행하지 않고 즉시 종료. clang이면 `-fno-sanitize=vptr`도 더함(아래 CI 절) |
| 옵션 `IEUM_BUILD_TESTS`, `IEUM_BUILD_EXAMPLES`, `IEUM_INSTALL` | 최상위 프로젝트일 때 기본 ON. 다른 프로젝트가 `add_subdirectory`로 가져올 때는 OFF |
| 최상위일 때 실행 파일 위치 | `CMAKE_RUNTIME_OUTPUT_DIRECTORY`를 빌드 폴더로 둬서 모든 라이브러리의 예제와 테스트가 `build/<이름>`에 놓임 |
| `libs/*` 탐색 | `CMakeLists.txt`가 있고 이름이 `_`로 시작하지 않는 폴더마다 옵션 `IEUM_BUILD_<이름 대문자>`(기본 ON)를 만들고 `add_subdirectory` |
| `ieum_register(TARGET .. COMPONENT .. DEPENDENCIES ..)` | 라이브러리가 호출. `TARGET`은 `ieum::all`이 링크하고, `COMPONENT`는 `find_package(ieum COMPONENTS ..)`의 이름이며, `DEPENDENCIES`는 설치된 설정 파일이 `find_dependency`로 찾을 것 |
| `ieum::all` | 빌드된 라이브러리를 모두 링크하는 인터페이스 대상 |
| `IEUM_INSTALL` 안 | `ieumTargets` 내보내기, `include/ieum` 헤더, `ieumConfig.cmake`, `ieumConfigVersion.cmake`(`SameMinorVersion` 호환) |

## `libs/itda/CMakeLists.txt`

| 항목 | 내용 |
|---|---|
| 옵션 `ITDA_TLS` | 켜면 OpenSSL 3을 찾아 `ieum::itda_tls`(`src/tls.cpp`)와 `itda_tls_tests`, `https_server`를 만듦. 기본값 OFF |
| 대상 `ieum_itda` (별칭 `ieum::itda`) | `src/event_loop.cpp`, `src/tcp.cpp`, `src/http.cpp`, `src/http_client.cpp`, `src/http_files.cpp`, `src/json.cpp`로 만든 정적 라이브러리. `EXPORT_NAME itda` |
| `target_include_directories(.. PUBLIC $<BUILD_INTERFACE:...include> $<INSTALL_INTERFACE:include>)` | 링크하는 쪽에서 `#include <ieum/itda/...>`가 보임 (소스 트리에서도, 설치한 뒤에도) |
| `target_compile_features(.. PUBLIC cxx_std_20)`, `Threads::Threads` | 링크하는 쪽도 C++20으로 컴파일. 멀티스레드 서버(`threads`)가 `std::thread`를 쓰므로 Threads도 함께 링크 |
| `-Wall -Wextra -Wpedantic` | 라이브러리 자체(`PRIVATE`)만. 경고가 없는 상태를 유지 |
| 예제 | 8개(`echo_server`, `http_server`, `http_files`, `http_json`, `http_client`, `http_run_async`, `http_router`, `tcp_line_server`), TLS를 켜면 `https_server`도 |
| 테스트 | `itda_tests`, `itda_http_tests`, `itda_json_tests`(TLS면 `itda_tls_tests`). 제한 시간 60초 |

## `libs/_template`와 `tools/new-lib.py`

새 라이브러리의 틀입니다. 파일 이름과 내용의 `__name__`을 라이브러리 이름으로 바꿔 `libs/<이름>/`을 만듭니다. `include/ieum/<이름>.hpp`, 예제 1개, 테스트 1개, `CMakeLists.txt`, README, docs가 들어 있고 `tools/new-lib.py <이름>`이 복사와 치환을 하며 `include/ieum/ieum.hpp`에 `__has_include` 블록을 붙입니다. 이름은 소문자로 시작하고 소문자, 숫자, 밑줄만 쓸 수 있으며 이미 있는 이름은 거부합니다. `_`로 시작하는 폴더는 루트가 빌드하지 않으므로 틀 자체는 빌드되지 않습니다. 저장소 복사본에서 `memory`라는 라이브러리를 만들어 빌드, 테스트, 설치, `find_package(ieum COMPONENTS itda memory)`와 `ieum::all`, `IEUM_BUILD_ITDA=OFF`까지 확인했습니다.

## 설치와 `find_package`

`IEUM_INSTALL`이 켜져 있으면 각 라이브러리가 자기 대상과 `include/ieum`을 같은 `ieumTargets` 집합에 설치하고, 루트가 `ieum::all`과 설정 파일을 만듭니다.

| 항목 | 내용 |
|---|---|
| 설치되는 대상 | `ieum::itda`, TLS를 켰다면 `ieum::itda_tls`, `ieum::all` |
| `cmake/ieumConfig.cmake.in` → `ieumConfig.cmake` | 등록된 `DEPENDENCIES`(`Threads`, TLS면 `OpenSSL 3.0`)를 `find_dependency`로 찾고, 설치된 컴포넌트마다 `ieum_<이름>_FOUND`를 켬 |
| 없는 컴포넌트 | `COMPONENTS`에 설치하지 않은 이름을 적으면 `find_package`가 실패함 (확인함) |

설치와 `find_package(ieum COMPONENTS itda)`로 새 프로젝트를 빌드해 보았습니다 ([usage/01](../usage/01-install.md)).

## .clang-format

LLVM 기반에 들여쓰기 4, 열 제한 120, 그리고 **한 줄에 쓸 수 있는 함수, `if`, 반복문, 블록은 한 줄로 유지**하는 설정(`AllowShort...OnASingleLine`)입니다. 코드 스타일 규칙(주석은 한 줄, 한 줄로 쓸 수 있는 코드를 늘려 쓰지 않기)을 서식 도구가 지키도록 한 것입니다.

## .github/workflows/ci.yml

`push`와 `pull_request`마다 `ubuntu-24.04`에서 컴파일러(`g++`, `clang++`) × sanitizer(`OFF`, `ON`)의 4가지 조합을 빌드하고 `ctest`를 실행합니다 (`fail-fast: false`라 한 조합이 실패해도 나머지를 계속 돌림).

**확인한 것:** 4가지 조합을 로컬에서 같은 명령(`-DITDA_TLS=ON`, 빌드 종류 지정 없음)으로 IEUM 구조로 옮긴 뒤에 다시 모두 돌려 전부 통과했습니다. 컴파일러는 GCC 13.3과 clang 18.1.3입니다 (로컬에 clang이 없어서 Ubuntu 저장소의 `clang-18`과 `libclang-rt-18-dev` 패키지를 풀어서 썼습니다). 경고도 없었습니다.

**실행 결과:** GitHub Actions에서 두 번 실행했고(`main`의 `eab2621`, 브랜치 `claude-20261210`의 `11c68c0`) 모두 성공으로 끝났습니다. 러너의 컴파일러 버전은 이 문서에 기록하지 않았습니다.

**clang과 sanitizer의 충돌 (고친 것):** clang으로 `IEUM_SANITIZE=ON`을 켜면 `itda_http_tests`의 fd 고갈 시험(`test_accept_recovers_from_fd_exhaustion`)이 `member call ... does not point to an object of type 'std::system_error'`(`invalid vptr`)로 실패했습니다. 코드 결함이 아니라 도구 문제였습니다. UBSan의 `vptr` 검사는 객체를 읽을 수 있는지 확인하려고 내부에서 `pipe()`를 여는데, 그 시험은 일부러 fd를 거의 다 써서 `pipe()`가 실패하고 정상 객체도 잘못된 것으로 보고합니다. 구분한 방법은 아래와 같습니다. 그래서 `CMakeLists.txt`는 clang일 때만 `-fno-sanitize=vptr`을 추가합니다. GCC는 이 문제가 없어 vptr 검사를 그대로 둡니다.

| 조합 (clang) | 결과 |
|---|---|
| ASan만 | 통과 |
| UBSan, vptr 제외 | 통과 |
| ASan+UBSan, vptr 제외 | 통과 |
| UBSan, vptr 포함 | 실패 |
| `exception_ptr` 재던지기와 `Task`에서 `catch`하는 최소 예제, vptr 포함 | 통과 (예외 처리 자체의 문제가 아님) |

## .gitignore

`build*/`만 무시합니다 (벤치마크 빌드 폴더 `libs/itda/build-bench` 포함).

## LICENSE, CONTRIBUTING.md

MIT 라이선스(저작권자는 프로젝트 이름 `ieum-net`). `CONTRIBUTING.md`는 기여 절차와 첫 기여로 좋은 작업(IPv6, 비동기 `connect`)을 안내합니다.
