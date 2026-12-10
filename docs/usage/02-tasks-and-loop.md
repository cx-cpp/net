# 2. Task와 EventLoop

## Task: 코루틴 함수 만들기

반환 타입이 `Async<T>`이고 본문에 `co_await` 또는 `co_return`이 있으면 코루틴입니다.

```cpp
itda::Async<int> add(int a, int b) { co_return a + b; }
itda::Async<> use_add(int &out) { out = co_await add(2, 3); }
```

| 규칙 | 설명 |
|---|---|
| 지연 실행 | `add(2, 3)`을 호출만 해서는 아무 일도 일어나지 않습니다. `co_await`하거나 `spawn`해야 시작합니다 |
| 값과 예외 | `co_return`한 값은 `co_await`의 결과가 되고, 던진 예외는 `co_await`한 곳에서 다시 던져집니다 |
| 이동만 가능 | `Task`는 복사할 수 없습니다. 코루틴 프레임은 `Task` 객체가 소유하고, 소멸할 때 해제합니다 |
| `[[nodiscard]]` | 반환값을 버리면 컴파일러가 경고합니다. 대부분 `co_await`를 빠뜨린 실수입니다 |
| 반환 타입 | `Async<>`는 `Async<void>`입니다 |

`Task`는 한 스레드에서만 쓸 수 있습니다.

## EventLoop: 코루틴을 돌리는 곳

```cpp
itda::EventLoop loop;           // epoll 객체를 만듭니다. 실패하면 std::system_error
loop.spawn(my_task(loop));      // 작업을 지금 시작합니다
loop.run();                     // 기다리는 일이 없거나 stop()이 호출될 때까지 돕니다
```

| 함수 | 설명 |
|---|---|
| `spawn(Async<>)` | 작업을 **즉시** 첫 대기 지점까지 실행하고, 끝날 때까지 루프가 소유합니다. 반환값이 없는 `Async<>`만 받습니다 |
| `run()` | 이벤트를 처리하며 돕니다. `stop()`이 호출되거나, 기다리는 입출력과 `sleep_for`가 모두 없으면 반환합니다 |
| `stop()` | `run()`을 끝내라고 요청합니다. **다른 스레드와 시그널 핸들러에서 호출해도 안전합니다** |
| `sleep_for(ms)` | `co_await loop.sleep_for(std::chrono::milliseconds(200))`. fd를 쓰지 않는 대기입니다. 루프를 들고 있지 않아도 `co_await itda::sleep_for(...)`를 쓸 수 있습니다 (아래) |
| `EventLoop::current()` | 이 스레드에서 돌고 있는(또는 `spawn` 중인) 루프. 없으면 `std::logic_error` |
| `readable(fd, 마감)`, `writable(fd, 마감)` | 직접 만든 fd를 기다릴 때 씁니다. 준비되면 `true`, 마감이 지나면 `false`입니다 |
| `forget(fd)` | 직접 만든 fd를 닫기 **전에** 호출합니다 (`TcpStream`은 알아서 합니다) |

확인한 동작:

- `spawn`한 작업은 첫 `co_await`에서 멈출 때까지 `spawn` 안에서 바로 실행됩니다. I/O 없이 끝나는 작업은 `spawn`이 돌아올 때 이미 끝나 있습니다.
- `stop()` 뒤에도 `run()`을 다시 호출할 수 있습니다. 대기 중이던 작업은 그대로 남아 이어서 실행됩니다.
- `spawn`한 작업이 처리하지 않은 예외를 던지면 `itda: task failed: ...`를 표준 오류에 출력하고 그 작업만 끝납니다. 프로그램은 계속됩니다.
- `EventLoop`가 소멸할 때 끝나지 않은 작업도 모두 해제합니다.

### 작업 안에서 기다리기

```cpp
itda::Async<> nap() {
    co_await itda::sleep_for(std::chrono::milliseconds(200));
    // 200ms 뒤에 이어서 실행됩니다. 그동안 다른 연결은 계속 처리됩니다
}
```

`itda::sleep_for`는 지금 이 스레드에서 도는 루프를 알아서 찾습니다(스레드마다 하나, 루프 밖에서 부르면 `std::logic_error`). 루프를 직접 들고 있다면 `loop.sleep_for(...)`도 같습니다.

### 코루틴을 `main`에서 바로 실행: `block_on`

```cpp
auto response = itda::block_on(itda::http::get("http://127.0.0.1:8080/"));   // 끝날 때까지 이 스레드를 막음
itda::block_on(nap());                                                        // Async<>도 됩니다
```

`block_on(Async<T>)`는 새 루프를 만들어 작업이 끝날 때까지 돌리고 결과를 돌려줍니다. 작업이 던진 예외는 그대로 다시 던집니다. 스크립트나 `main`에서 한 번 쓰기에 좋고, 서버처럼 여러 일을 동시에 돌릴 때는 `spawn`과 `run`을 쓰세요.

`std::this_thread::sleep_for`는 **쓰면 안 됩니다.** 한 스레드가 모든 연결을 처리하므로 모든 연결이 멈춥니다.

## 종료하기

`stop()`은 시그널 핸들러에서 호출할 수 있어서 Ctrl-C로 깔끔하게 끝낼 수 있습니다.

```cpp
itda::EventLoop *g_loop = nullptr;

int main() {
    itda::EventLoop loop;
    g_loop = &loop;
    std::signal(SIGINT, [](int) { g_loop->stop(); });
    std::signal(SIGTERM, [](int) { g_loop->stop(); });
    // ... listener, serve ...
    loop.run();   // Ctrl-C가 오면 반환합니다
}
```

HTTP 서버라면 `http::run`이 이 시그널 처리를 대신 해 줍니다([4장](04-http-server.md)). `http_router` 예제를 실행하고 `Ctrl-C`(SIGINT)나 SIGTERM을 보내면 종료 코드 0으로 끝나는 것을 확인했습니다.

`run()`이 반환한 뒤에는 `EventLoop`의 소멸자가 남은 연결을 모두 닫습니다. 진행 중이던 요청의 응답은 보내지 않습니다.

## 스레드 규칙

- `stop()`을 제외한 모든 함수는 `EventLoop`를 만든 **같은 스레드**에서 호출해야 합니다.
- 한 `EventLoop`는 한 스레드입니다. 여러 코어를 쓰려면 스레드마다 루프를 따로 두면 되고, HTTP 서버는 `http::run`의 `threads`가 이것을 해 줍니다 ([4장](04-http-server.md#여러-스레드로-threads)). 루프끼리는 아무것도 공유하지 않습니다.
- 핸들러와 작업은 서로 다른 연결 사이에서 `co_await` 지점마다 번갈아 실행됩니다. 같은 변수를 공유해도 데이터 경쟁은 없지만, `co_await`를 사이에 두고 값이 바뀔 수 있습니다.

## 수명 규칙

```cpp
itda::EventLoop loop;                              // 1. 가장 먼저 만들고
itda::TcpListener listener(loop, "127.0.0.1", 0);  // 2. 루프를 참조하는 객체는 그다음에
```

`TcpListener`와 `TcpStream`은 소멸할 때 루프에 알립니다. 그래서 **루프보다 먼저 소멸**해야 하고, 선언 순서를 위처럼 하면 자연히 지켜집니다.
