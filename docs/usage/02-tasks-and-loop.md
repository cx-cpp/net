# 2. Async와 EventLoop

`Async<T>`는 `T`를 반환하는 코루틴 타입을 의미합니다. `EventLoop`는 코루틴과 입출력을 실행하는 이벤트 루프입니다. 코루틴은 `co_await`에서 실행을 중단하며, 그동안 이벤트 루프는 다른 작업을 실행합니다. 헤더는 `<ieum/itda/event_loop.hpp>`입니다.

## 최소 예제

```cpp
#include <ieum/itda.hpp>
#include <chrono>
#include <cstdio>

namespace itda = ieum::itda;

itda::Async<int> add(int a, int b) { co_return a + b; }

itda::Async<int> job() {
    co_await itda::sleep_for(std::chrono::milliseconds(200));
    co_return co_await add(2, 3);
}

int main() {
    std::printf("%d\n", itda::block_on(job()));
}
```

## Async

| 타입 | 반환하는 값 |
|---|---|
| `itda::Async<>` | 없음 |
| `itda::Async<int>` | `int` |
| `itda::Async<Response>` | `Response` |

`Async<T>`는 `Task<T>`의 별칭입니다.

| 규칙 | 설명 |
|---|---|
| 지연 실행 | 호출만으로는 실행되지 않습니다. `co_await`, `spawn`, `block_on`으로 실행합니다. |
| 값과 예외 | `co_return`한 값은 `co_await`의 결과가 됩니다. 예외는 `co_await`한 곳에서 다시 던져집니다. |
| 소유권 | 복사할 수 없고 이동만 할 수 있습니다. |
| `[[nodiscard]]` | 반환값을 버리면 컴파일러가 경고합니다. |

## 실행

| 함수 | 설명 |
|---|---|
| `itda::block_on(작업)` | 새 루프에서 작업이 끝날 때까지 실행하고 결과를 반환합니다. 호출한 스레드를 막습니다. |
| `loop.spawn(작업)` | `Async<>`를 첫 대기 지점까지 즉시 실행합니다. 루프가 작업을 소유합니다. |
| `loop.run()` | `stop()`을 호출하거나 대기 중인 일이 없을 때까지 실행합니다. |
| `loop.stop()` | `run()`을 끝냅니다. 다른 스레드와 시그널 핸들러에서 호출할 수 있습니다. |

## 대기

| 함수 | 설명 |
|---|---|
| `co_await itda::sleep_for(시간)` | 현재 루프에서 대기합니다. 루프 밖에서 호출하면 `std::logic_error`입니다. |
| `co_await loop.sleep_for(시간)` | 지정한 루프에서 대기합니다. |
| `co_await loop.readable(fd, 마감)` | 읽을 수 있으면 `true`, 마감이 지나면 `false`입니다. |
| `co_await loop.writable(fd, 마감)` | 쓸 수 있으면 `true`, 마감이 지나면 `false`입니다. |
| `loop.forget(fd)` | 직접 만든 fd를 닫기 전에 호출합니다. |

`std::this_thread::sleep_for`는 스레드를 멈추므로 모든 연결이 멈춥니다.

## 종료

HTTP 서버는 `http::run`이 SIGINT와 SIGTERM을 처리하며, [처리 중인 요청을 마친 뒤](12-service.md#종료) 반환합니다. 루프를 직접 사용할 때는 시그널 핸들러에서 `stop()`을 호출합니다.

```cpp
#include <ieum/itda.hpp>
#include <csignal>

namespace itda = ieum::itda;

itda::EventLoop *g_loop = nullptr;

int main() {
    itda::EventLoop loop;
    g_loop = &loop;
    std::signal(SIGINT, [](int) { g_loop->stop(); });
    loop.run();
}
```

`EventLoop`가 소멸하면 끝나지 않은 작업을 해제하고 연결을 닫습니다.

## 오류

- `spawn`한 작업의 처리되지 않은 예외는 `itda: task failed: ...`로 표준 오류에 출력합니다. 해당 작업만 끝납니다.
- `EventLoop` 생성에 실패하면 `std::system_error`를 던집니다.

## 제한 사항

- `stop()` 이외의 함수는 루프를 만든 스레드에서 호출해야 합니다.
- 루프 하나는 스레드 하나에서 실행합니다. HTTP 서버를 여러 코어에서 실행하려면 [멀티스레드](04-http-server.md#멀티스레드)를 사용합니다.
- `TcpListener`와 `TcpStream`은 루프보다 먼저 소멸해야 합니다. 루프를 먼저 선언하면 됩니다.
