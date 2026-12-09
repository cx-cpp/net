# task.hpp

`Task<T>`는 `co_await`로 이어 쓰는 **지연 실행** 코루틴 타입입니다. 이 파일만 헤더 단독이며 `.cpp`가 없습니다.

사용법은 [usage/02](../usage/02-tasks-and-loop.md), 코루틴 개념은 [learn/02](../learn/02-coroutines.md)에 있습니다.

## 구성

| 이름 | 역할 |
|---|---|
| `detail::PromiseBase` | 모든 `Task`의 공통 약속 객체. `continuation`(나를 기다리는 코루틴)과 `error`(던져진 예외)를 가짐 |
| `detail::PromiseBase::FinalAwaiter` | 코루틴이 끝날 때 `continuation`으로 제어를 넘김 |
| `detail::Promise<T>` | 값을 `std::optional<T>`에 보관. `return_value`로 받고 `result()`가 꺼냄 |
| `detail::Promise<void>` | 값이 없는 버전. `return_void` |
| `Task<T>` | 코루틴 핸들의 소유자이자 awaiter. `Task<T>::ready(value)`는 핸들 없이 값만 가진 이미 끝난 작업 (`await_ready()`가 참이라 중단 없이 값을 돌려주고, 코루틴 프레임을 할당하지 않음). `T`가 `void`이면 없음 |

## 코루틴이 도는 순서

1. 코루틴 함수를 호출하면 프레임이 만들어지고, `initial_suspend`가 `suspend_always`라서 **본문을 실행하지 않고** `Task`만 돌려줍니다 (지연 실행).
2. 누군가 `co_await task`를 하면 `Task::await_suspend(caller)`가 불립니다.
3. `await_suspend`는 자식을 **직접** `resume()`합니다.
4. 자식이 I/O를 기다리지 않고 끝났다면 `handle_.done()`이 참이므로 `false`를 돌려주고, 부모는 멈추지 않고 계속 실행합니다.
5. 자식이 중간에 멈췄다면 부모의 핸들을 `continuation`에 저장하고 `true`를 돌려줍니다. 부모는 멈춥니다.
6. 나중에 이벤트 루프가 자식을 재개하고 자식이 끝나면, `FinalAwaiter::await_suspend`가 `continuation`을 돌려주어 부모가 이어집니다 (symmetric transfer).
7. `await_resume`가 `result()`를 불러, 저장된 예외가 있으면 다시 던지고 없으면 값을 꺼냅니다.

`continuation`의 초기값은 `std::noop_coroutine()`입니다. 자식이 3번 중에 바로 끝나면 `FinalAwaiter`가 이 빈 코루틴을 돌려주어 아무 일도 일어나지 않고, 부모는 4번에서 계속됩니다.

## 소유권

| 동작 | 결과 |
|---|---|
| `Task(Task &&other)` | 핸들을 넘겨받고 원본은 비움 (`std::exchange`) |
| `operator=(Task &&)` | **삭제**. 기존 프레임을 어떻게 처리할지 모호하므로 허용하지 않음 |
| 복사 | 막힘 (이동 생성자만 정의됨) |
| `~Task()` | 핸들이 있으면 `destroy()`로 프레임 해제 |
| `[[nodiscard]]` | `co_await` 없이 버리면 컴파일러 경고 |

`co_await`한 `Task`는 완료된 뒤에도 `Task` 객체가 프레임을 소유하다가 소멸할 때 해제됩니다.

## 설계 이유와 이력

**`await_suspend`가 자식을 직접 `resume()`하는 이유.** 처음에는 `await_suspend`가 자식 핸들을 돌려주는 symmetric transfer 방식이었습니다. 이 방식은 자식이 I/O 없이 바로 끝나는 호출이 쌓이면 GCC 13의 `-O0`, `-O1`에서 꼬리 호출 최적화가 일어나지 않아 스택이 계속 자랐고, 동기 완료를 1천만 번 반복하는 시험에서 segfault가 났습니다. 현재 방식은 같은 시험을 `-O0`~`-O3`에서 통과합니다.

**대가: 한 스레드 전제.** `continuation`은 자식이 `resume()`에서 돌아온 **뒤에** 저장합니다. 그 사이에 다른 스레드가 자식을 끝내면 경쟁이 생기므로, `Task`는 한 스레드에서만 써야 합니다 (이벤트 루프가 단일 스레드라 문제가 없습니다).

**`final_suspend`에서는 symmetric transfer를 씁니다.** 끝나는 시점에는 호출 스택에 자식이 더 남아 있지 않아 안전하고, 깊은 `co_await` 체인이 끝날 때 스택이 자라지 않습니다.

## 코루틴 프레임 풀 (`detail::FramePool`)

코루틴 프레임은 작고 짧게 살지만 `co_await`되는 작업마다 하나씩 할당되어서, HTTP 요청 하나에 힙 할당이 여러 번 생겼습니다. 그래서 `PromiseBase`가 `operator new`/`delete`를 정의해 프레임을 **스레드마다** 크기별 자유 목록에 모아 다시 씁니다 (Asio가 코루틴 프레임에 하는 방식과 같습니다).

| 항목 | 내용 |
|---|---|
| 크기 | 64바이트 단위 16개 클래스(1 KiB까지). 그보다 큰 프레임은 그냥 힙 |
| 보관 | 클래스마다 최대 64개. 넘으면 힙에 돌려줌 |
| 스레드 | 자유 목록은 만든 스레드만 만지므로 잠금이 없음. 한 스레드에서 할당한 프레임을 다른 스레드가 해제해도 그 스레드의 목록에 들어가 재사용될 뿐임. 스레드가 끝나면 보관 중인 프레임을 해제하고, 그 뒤에 해제되는 프레임은 곧장 힙으로 감 |
| sanitizer 빌드 | `-fsanitize=address`이면 풀을 **끔** (`IEUM_ITDA_NO_FRAME_POOL`). 풀이 메모리를 재사용하면 ASan이 해제된 프레임의 사용(use-after-free)을 못 잡기 때문 |

`bench/profile/count.c`로 센 결과 요청당 힙 할당이 12회에서 3회로 줄었고 (자세한 수치는 [itda-vs-beast.md](../benchmarks/itda-vs-beast.md)), `test_frame_pool`이 지킵니다.

## 예외

`unhandled_exception`이 `std::current_exception()`을 `error`에 저장하고, `await_resume`가 `co_await`한 쪽에서 `std::rethrow_exception`합니다. `co_await` 없이 `spawn`한 최상위 작업의 예외는 [event_loop.md](event_loop.md)의 `detach`가 받아 표준 오류에 출력합니다.

## 테스트

`tests/test_main.cpp`의 `test_task`: 값 전달 100만 번 반복(스택 증가 회귀), 예외 전달. `test_frame_pool`: 살아 있는 프레임이 겹치지 않음, 같은 크기를 반복해도 힙 할당이 늘지 않음(전역 `operator new`를 세어 확인. 풀을 끈 sanitizer 빌드에서는 이 검사를 건너뜀), 큰 프레임은 매번 힙, 한 스레드에서 할당해 다른 스레드가 해제, 짧게 사는 스레드에서 작업 실행. 풀의 캐시를 끄는 변이와 자유 목록을 앞으로 보내지 않는 변이를 모두 잡습니다. [tests.md](tests.md).
