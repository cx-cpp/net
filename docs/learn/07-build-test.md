# 7. 빌드와 테스트

## 7.1 컴파일 과정

전처리(`#include`를 펼침) → 컴파일(`.cpp` 하나가 목적 파일 하나) → 링크(목적 파일과 라이브러리를 묶어 실행 파일). 헤더에는 선언, `.cpp`에는 정의를 둡니다. 템플릿(`Task<T>`)은 사용하는 곳에서 정의가 보여야 해서 헤더에 모두 있습니다 (그래서 `task.hpp`에는 `.cpp`가 없습니다).

## 7.2 CMake

| 구문 | 의미 |
|---|---|
| `add_library(itda ...)`, `add_executable(...)` | 만들 대상 |
| `target_link_libraries(a PRIVATE b)` | a가 b를 씀. `PRIVATE`는 a의 구현에서만 쓰고 a를 쓰는 쪽에는 전파하지 않음, `PUBLIC`은 전파함 |
| `target_include_directories(itda PUBLIC include)` | itda를 링크하는 쪽에서 `#include <ieum/itda/...>`가 보이도록 |
| `target_compile_features(itda PUBLIC cxx_std_20)` | 링크하는 쪽도 C++20으로 컴파일 |
| `PROJECT_IS_TOP_LEVEL` | 다른 프로젝트가 `add_subdirectory`로 가져올 때는 예제와 테스트를 만들지 않음 |
| `add_test`, `set_tests_properties(... TIMEOUT 60)` | `ctest`가 실행할 테스트와 제한 시간 |

설정(`cmake -S . -B build`)과 빌드(`cmake --build build`)를 나눠서 하고, 빌드 종류는 설정 때 정합니다.

| 빌드 종류 | 용도 |
|---|---|
| `-DCMAKE_BUILD_TYPE=Release` | 최적화. **성능 측정은 반드시 이것으로** |
| (지정 없음) | 최적화 없음. 디버깅용 |
| `-DITDA_TLS=ON` | TLS 모듈과 테스트를 빌드 (OpenSSL 3 필요) |
| `-DIEUM_SANITIZE=ON` | 아래 sanitizer를 켬 |

## 7.3 sanitizer

실행 중에 오류를 찾아 즉시 알려 주는 컴파일러 기능입니다. 둘을 함께 씁니다.

| 도구 | 잡는 것 |
|---|---|
| AddressSanitizer(ASan) | 해제된 메모리 읽기·쓰기(use-after-free), 범위 밖 접근, 스택 수명 오류, 메모리 누수 |
| UndefinedBehaviorSanitizer(UBSan) | 정수 넘침, 잘못된 정렬, null 역참조 등 정의되지 않은 동작 |

`-fno-sanitize-recover=all`을 붙여서 오류가 나면 계속 진행하지 않고 바로 종료합니다. 코루틴 수명 오류는 평소에는 조용히 지나가다 가끔 터지는 경우가 많은데, 이 프로젝트에서도 **루프 소멸 때 해제된 대기 객체를 읽는 버그**가 일반 빌드에서는 드러나지 않았고 sanitizer 빌드에서만 간헐적으로(수십 번 중 한 번꼴) 잡혔습니다.

sanitizer 빌드는 몇 배 느려서 **성능 측정에는 쓰지 않습니다.**

## 7.4 이 프로젝트의 테스트 방식

- 외부 프레임워크 없이 `CHECK(조건)` 매크로: 거짓이면 파일과 줄을 출력하고 종료 코드 1로 끝납니다.
- 서버는 메인 스레드의 `EventLoop`에서, 클라이언트는 별도 스레드(또는 `fork`한 프로세스)에서 일반 블로킹 소켓으로 접속합니다. 진짜 소켓으로 진짜 서버를 시험합니다.
- 포트 0을 써서 빈 포트를 받으므로 다른 프로그램, 다른 테스트와 부딪히지 않습니다.
- 파서와 chunk 해석기는 **무작위로 훼손한 입력**으로도 시험합니다 (시드를 고정해 재현 가능).
- 테스트 목록과 시나리오는 [tests.md](../files/tests.md), [test_http.md](../files/test_http.md)에 있습니다.

```sh
ctest --test-dir build --output-on-failure                 # 전체
./build/itda_http_tests                                     # 하나만 직접 실행
ctest --test-dir build --repeat until-fail:20               # 20번 반복, 실패하면 멈춤
```

### 반복 실행과 변이 시험

- **반복 실행**: 타이밍에 따라 가끔 실패하는 문제(경쟁, 이벤트 유실)는 한 번 통과해도 안심할 수 없습니다. 일반, sanitizer, Release 세 빌드를 각각 20번 반복해서 통과해야 "통과"로 칩니다.
- **변이 시험**: 방어 코드를 일부러 망가뜨린 복사본에서 테스트가 **실패하는지** 확인합니다. 실패하지 않으면 그 테스트는 쓸모가 없습니다 ([6.4](06-security.md)).
- **고치기 전에 실패 확인**: 버그를 고치는 테스트는 고치기 전 코드에서 먼저 실패시켜 봅니다.

## 7.5 CI

`.github/workflows/ci.yml`이 `push`와 `pull_request`마다 `g++`와 `clang++`, sanitizer 켬/끔의 4가지 조합으로 빌드하고 `ctest`를 돌리도록 되어 있습니다. 4가지 조합은 로컬에서도 모두 통과했고, GitHub Actions의 실행 두 번(`main`의 `eab2621`, 브랜치의 `11c68c0`)도 성공으로 끝났습니다 ([build.md](../files/build.md)).

## 확인 질문

1. sanitizer 빌드로 성능을 재면 왜 안 될까요?
2. 테스트가 포트 0을 쓰는 이유는?
3. 버그를 고친 뒤 테스트가 통과했다는 것만으로 충분하지 않은 이유는?
4. `PRIVATE`과 `PUBLIC`의 차이는?

<details>
<summary>정답 힌트</summary>

1. 모든 메모리 접근에 검사가 들어가 몇 배 느려지고 메모리도 더 씁니다. 측정 값이 제품의 성능이 아닙니다.
2. 커널이 빈 포트를 골라 주므로 이미 쓰는 포트와의 충돌이나 테스트 간 충돌이 없습니다.
3. 그 테스트가 버그를 애초에 잡지 못하는 테스트일 수 있습니다. 고치기 전 코드에서 실패하는지 확인해야 테스트가 의미를 가집니다.
4. `PRIVATE`은 그 대상 내부에서만 쓰고, `PUBLIC`은 그 대상을 링크하는 쪽에도 같은 설정(포함 경로, 기능)이 전파됩니다.

</details>
