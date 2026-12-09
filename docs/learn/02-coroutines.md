# 2. 코루틴

## 2.1 왜 필요한가

네트워크 코드는 대부분의 시간을 **기다립니다**. 연결마다 스레드를 세워 두면 연결이 수만 개일 때 스레드도 수만 개가 필요하고, 콜백으로 쓰면 하나의 흐름이 여러 함수로 조각납니다. 코루틴은 **중간에 멈췄다가 나중에 그 자리에서 이어서 실행하는 함수**입니다. 순서대로 읽히는 코드로 여러 연결을 한 스레드에서 처리합니다.

```cpp
while (auto n = co_await stream.read_some(buffer)) co_await stream.write_all(std::span(buffer).first(n));
```

`co_await`는 "결과가 준비될 때까지 여기서 멈추고, 그동안 다른 코루틴을 실행하세요"입니다. 함수 안에 `co_await`, `co_return`, `co_yield` 중 하나가 있으면 코루틴이 됩니다.

## 2.2 구성 요소

| 이름 | 역할 | itda에서 |
|---|---|---|
| 코루틴 프레임 | 지역 변수와 멈춘 위치를 담는 메모리. 보통 힙에 만들어짐 | 컴파일러가 생성, `Task`가 소유 |
| `promise_type` | 시작과 끝의 동작, 반환값, 예외를 정의하는 약속 객체 | `detail::Promise<T>` |
| `coroutine_handle` | 프레임을 `resume()`(재개)하거나 `destroy()`(해제)하는 손잡이 | `Task::handle_`, `IoAwaiter::handle` |
| awaiter | `co_await`가 어떻게 멈추고 깨어나는지를 정하는 객체 | `Task`, `IoAwaiter`, `SleepAwaiter` |

## 2.3 awaiter의 세 함수

`co_await x`는 대략 이렇게 동작합니다.

| 함수 | 호출 시점 | 의미 |
|---|---|---|
| `await_ready()` | 멈추기 전 | `true`면 멈추지 않고 바로 `await_resume`으로 |
| `await_suspend(h)` | 멈춘 직후 | "나중에 `h`를 깨워 줄 사람"을 등록. `bool`을 돌려주면 `false`일 때 멈추지 않고 바로 재개 |
| `await_resume()` | 재개될 때 | `co_await` 식 전체의 결과값 |

itda의 `IoAwaiter`:
- `await_ready`: 기다리기 전에 이미 온 이벤트가 있으면 `true` (멈추지 않음).
- `await_suspend`: 이벤트 루프에 "이 fd가 준비되면 `h`를 깨워 주세요"라고 등록.
- `await_resume`: 마감이 지나서 깨어났으면 `false`, 준비돼서 깨어났으면 `true`.

## 2.4 `Task<T>` 읽기

1. `initial_suspend`가 `suspend_always`라서 **만들기만 하면 실행되지 않습니다** (지연 실행).
2. `co_await task`를 하면 `Task::await_suspend`가 자식을 `resume()`합니다.
3. 자식이 I/O 없이 바로 끝나면 `false`를 돌려주어 부모는 **멈추지 않고** 이어갑니다.
4. 자식이 I/O를 기다리며 멈추면 부모 핸들을 `continuation`에 저장하고 `true`를 돌려주어 부모도 멈춥니다. 제어는 이벤트 루프로 돌아갑니다.
5. 자식이 나중에 끝나면 `final_suspend`가 `continuation`을 돌려주어 부모가 재개됩니다.
6. `await_resume`가 값을 꺼내거나 저장된 예외를 다시 던집니다.

### 실제 실행 순서

아래 프로그램을 돌려 얻은 출력입니다 (부모가 자식 `Task`를 만들고 `co_await`함, `sleep_for(50ms)`는 I/O 대기의 대용).

```
== 자식이 바로 끝남
main: spawn(parent)
  parent: started
  parent: child() called, nothing printed by child yet     ← 호출만으로는 자식 본문이 실행되지 않음
    [child frame created]
  child: started                                           ← co_await하는 순간 시작
  child: returning 7
    [child frame destroyed]                                ← 자식의 지역 변수는 끝나면 바로 소멸
  parent: got 7
main: spawn returned                                       ← 모두 spawn 안에서 끝났음
main: run returned

== 자식이 50ms 기다림
main: spawn(parent)
  parent: started
  parent: child() called, nothing printed by child yet
    [child frame created]
  child: started
main: spawn returned                                       ← 자식이 멈추자 부모도 멈추고 spawn이 돌아옴
  child: returning 7                                       ← 50ms 뒤 run() 안에서 재개됨
    [child frame destroyed]
  parent: got 7
main: run returned
```

두 번째 경우에서 `spawn returned`가 `child: returning` 앞에 나오는 것이 코루틴의 핵심입니다. 멈춘 코루틴은 호출 스택을 점유하지 않고, 나중에 이벤트 루프가 깨웁니다.

### 바로 끝나는 자식을 직접 `resume`하는 이유

자식에게 제어를 넘기는 표준 방법(symmetric transfer, `await_suspend`가 자식 핸들을 반환)은 컴파일러가 꼬리 호출 최적화를 해 줘야 스택이 자라지 않습니다. GCC 13의 `-O0`, `-O1`에서는 최적화가 일어나지 않아 I/O 없이 끝나는 `co_await`를 1천만 번 반복하면 스택이 넘쳐 segfault가 났습니다. 지금 방식(직접 `resume()` 후 `done()`이면 `false` 반환)은 같은 시험을 `-O0`–`-O3`에서 통과하며, 이것이 `test_task`(100만 번 반복)의 존재 이유입니다. 대가는 `Task`를 한 스레드에서만 써야 한다는 점입니다.

## 2.5 프레임과 수명

- 코루틴 호출은 **프레임을 힙에 만들고** `Task`를 돌려줍니다. `Task`가 프레임의 소유자이고 소멸할 때 `destroy()`합니다.
- 프레임 안에는 **값으로 받은 매개변수의 복사본**과 지역 변수가 들어 있습니다. 참조 매개변수는 **참조만** 들어 있습니다.
- `spawn`한 최상위 코루틴은 `Detached`가 감싸서 끝나면 프레임이 스스로 해제됩니다.

## 2.6 자주 하는 실수

| 실수 | 결과 | 해결 |
|---|---|---|
| `co_await` 없이 `Task`를 버림 | 아무 일도 안 일어남 (`[[nodiscard]]` 경고) | `co_await` 또는 `spawn` |
| 참조 매개변수 코루틴을 `spawn` | 코루틴이 멈춘 사이 원본이 사라져 잘못된 메모리를 읽음 (ASan이 `stack-use-after-return`으로 잡음) | 값으로 받기 |
| 코루틴 자체를 람다로 작성 | 캡처는 프레임이 아니라 람다 객체에 있어서, 람다가 먼저 사라지면 위험 | 일반 코루틴 함수를 부르는 얇은 람다 |
| `catch` 안에서 `co_await` | 컴파일 오류 | 플래그를 세우고 `catch` 밖에서 |
| 블로킹 호출 (`std::this_thread::sleep_for`) | 스레드 하나가 모든 연결을 처리하므로 전부 멈춤 | `co_await loop.sleep_for(...)` |

## 확인 질문

1. `co_await`하지 않고 버린 `Task`는 실행될까요?
2. 예외는 어떤 경로로 자식에서 부모에게 전달될까요?
3. 위 출력의 두 번째 경우에서 `main: spawn returned`가 먼저 나오는 이유는?
4. `session`이 `TcpStream`을 값으로 받는 이유는?

<details>
<summary>정답 힌트</summary>

1. 실행되지 않습니다. `initial_suspend`가 `suspend_always`라서 `co_await`나 `spawn`이 있어야 시작합니다.
2. 자식의 `unhandled_exception`이 `error`에 저장하고, 부모의 `await_resume`가 `result()`에서 `rethrow_exception`합니다.
3. 자식이 I/O(대기)에서 멈추면 부모도 같이 멈추고 제어가 `spawn`을 호출한 쪽으로 돌아옵니다. 나중에 `run()`이 깨웁니다.
4. 참조면 호출한 쪽의 변수가 먼저 사라질 때 코루틴 프레임이 사라진 객체를 가리키게 됩니다. 값으로 받으면 프레임이 소유합니다.

</details>

참고: [cppreference coroutines](https://en.cppreference.com/w/cpp/language/coroutines)
