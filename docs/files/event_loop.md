# event_loop.hpp / event_loop.cpp

epoll 기반 **단일 스레드** 이벤트 루프입니다. 코루틴이 "이 fd가 준비되면 깨워 줘"라고 등록하고, 루프가 준비된 fd를 찾아 코루틴을 재개합니다.

사용법은 [usage/02](../usage/02-tasks-and-loop.md), 배경은 [learn/04](../learn/04-epoll-event-loop.md)입니다.

## 데이터 구조

| 멤버 | 타입 | 역할 |
|---|---|---|
| `epoll_fd_` | `int` | epoll 객체 |
| `wake_fd_` | `int` | `eventfd`. 다른 스레드의 `stop()`이 `epoll_wait`를 깨우는 통로 |
| `stopped_` | `std::atomic<bool>` | `stop()` 요청 표시 |
| `watches_` | `unordered_map<int, Watch>` | fd별 감시 상태 |
| `timers_` | `multimap<Deadline, IoAwaiter*>` | 마감 시각이 있는 입출력 대기자 |
| `sleepers_` | `multimap<Deadline, coroutine_handle<>>` | `sleep_for`로 쉬는 코루틴 |
| `pending_` | `size_t` | 입출력을 기다리는 작업 수 (`run`의 종료 판단) |
| `roots_` | `unordered_set<void*>` | `spawn`한 최상위 코루틴 프레임 주소 (소멸 시 해제용) |

`Watch`(fd 하나의 상태):

| 필드 | 뜻 |
|---|---|
| `reader`, `writer` (`Slot`) | 읽기 대기자와 쓰기 대기자. 각각 최대 하나 |
| `registered` | epoll에 이미 등록했는지 |
| `read_ready`, `write_ready` | 받았지만 아직 아무도 쓰지 않은 "준비됨" 표시 |
| `read_closed`, `write_closed` | 상대 종료나 오류. **새 이벤트가 오지 않으므로 계속 준비된 것으로 취급** |

`Slot`은 `waiter`(대기자 포인터), `timer`(`timers_` 안의 위치), `timed`(마감이 있는지)를 가집니다. `timed`를 슬롯에 따로 두는 이유는 아래 "수명 문제"에 있습니다.

## 대기 객체 `IoAwaiter`

`co_await loop.readable(fd, deadline)`가 만드는 awaiter입니다.

| 함수 | 동작 |
|---|---|
| `await_ready()` | `consume(fd, event)`: 기다리기 전에 이미 온 이벤트(표시)가 있으면 **멈추지 않음** |
| `await_suspend(h)` | `watch(*this)`로 등록 |
| `await_resume()` | `!timed_out`. 마감이 지나서 깨어났으면 `false` |

## 주요 함수

**`watch(waiter)`**
1. fd의 해당 방향 슬롯에 이미 대기자가 있으면 `std::logic_error`.
2. 마감이 있으면 `timers_`에 넣고 슬롯에 위치와 `timed`를 기록.
3. 슬롯에 대기자를 넣고 `pending_`를 올림.
4. fd를 처음 기다리는 것이면 `epoll_ctl(ADD)`로 `EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET`을 **한 번만** 등록. 실패하면 슬롯을 되돌리고 `std::system_error`.

**`release(slot)`**: 슬롯에서 대기자를 꺼내고, `timed`이면 `timers_`에서 지우고, `pending_`를 줄임. 대기자가 없으면 `nullptr`.

**`consume(fd, event)`**: 종료 표시(`*_closed`)가 있으면 참. 없으면 준비됨 표시를 꺼내며(`exchange`) 그 값을 돌려줌. 감시 정보가 없는 fd는 거짓.

**`forget(fd)`**: `epoll_ctl(DEL)` 후 두 슬롯을 `release`하고 정보를 지움. **대기 중이던 작업은 깨우지 않고 버립니다.** 그래서 `TcpStream::close()`는 대기 작업이 없을 때 불러야 합니다.

**`next_timeout()`**: `timers_`와 `sleepers_` 중 가장 이른 마감까지 남은 시간을 밀리초로 올림. 둘 다 비었으면 `-1`(무한 대기).

**`expire()`**: 마감이 지난 `timers_` 항목을 `release`하고 `timed_out = true`로 표시한 뒤 재개. 이어서 지난 `sleepers_`를 재개. 재개 중에 맵이 바뀔 수 있어 매번 맨 앞을 다시 읽음.

**`stop()`**: `stopped_ = true` 후 eventfd에 씀. 시그널 핸들러에서도 안전(`write`는 async-signal-safe).

**`current()`**: thread-local 포인터(`t_current`)가 가리키는 루프. 없으면 `std::logic_error`. `run()`과 `spawn()`이 시작할 때 `CurrentGuard`로 자신을 넣고 끝날 때 이전 값을 복원하므로 루프가 중첩돼도 안전합니다. 자유 함수 `itda::sleep_for(ms)`가 이것으로 `loop.sleep_for`를 부릅니다.

**`block_on(task)`** (헤더 안 템플릿): 새 `EventLoop`를 만들고, `block_on_task`(작업을 `co_await`해 결과나 예외를 바깥 변수에 넣고 `loop.stop()`)를 `spawn`한 뒤 `run()`합니다. 끝나면 예외를 다시 던지거나 값을 돌려줍니다.

**`spawn(task)`**: `detach(task)`로 최상위 코루틴을 만들고, `roots_`에 등록하고, 즉시 `resume()`.

## `run()` 한 바퀴

1. 종료 조건: `stopped_`이거나, `pending_ == 0`이고 `sleepers_`도 비었음.
2. `epoll_wait(최대 64개, next_timeout())`. `EINTR`은 무시.
3. 이벤트마다:
   - eventfd면 값을 읽어 비우고 다음으로.
   - `EPOLLERR | EPOLLHUP`이면 읽기와 쓰기 모두 종료로 표시, `EPOLLRDHUP`이면 읽기만 종료로 표시.
   - `EPOLLIN | EPOLLRDHUP`(또는 오류)이면 `read_ready`, `EPOLLOUT`(또는 오류)이면 `write_ready`.
   - 준비됐고 기다리는 사람이 있으면 `release`하고 표시를 지움.
   - **`resume()` 전에 두 핸들을 먼저 복사**합니다. 재개된 코드가 `watches_`를 바꿔 참조가 무효가 될 수 있기 때문입니다. 그 뒤 읽기 대기자, 쓰기 대기자 순으로 재개.
4. `expire()`.
5. 반환 직전에 `stopped_ = false`로 되돌려 `run()`을 다시 부를 수 있게 함.

## edge-triggered의 규칙 세 가지

fd는 `EPOLLET`으로 한 번만 등록하므로 변화가 있을 때만 알림이 옵니다. 놓치지 않으려고 호출자와 루프가 다음을 지킵니다.

1. **먼저 시도하고, `EAGAIN`일 때만 기다립니다.** (`tcp.cpp`)
2. **기다리는 사람이 없을 때 온 이벤트는 표시로 기억**합니다. 나중에 `await_ready`가 표시를 보고 멈추지 않습니다.
3. **상대 종료와 오류는 표시를 계속 유지**합니다. 읽어도 사라지지 않고 새 이벤트도 오지 않기 때문입니다. 쓰기는 오류일 때만 유지합니다 (상대가 쓰기를 닫아도 우리는 보낼 수 있음).

깨어난 뒤에도 표시가 오래된 것일 수 있으므로 호출자는 **다시 시도**해야 합니다.

### 왜 edge-triggered인가

처음에는 level-triggered에 `EPOLLONESHOT`으로 매번 `epoll_ctl`을 불렀습니다. 에코 서버에서 메시지당 `epoll_ctl` 1회가 낭비였고, 등록을 유지하는 level-triggered로 바꾸면 처리량은 올랐지만 연결 처리 순서가 불공정해져 p99 지연이 tokio보다 1.5배 높았습니다. edge-triggered로 바꾸자 p99가 tokio와 같아졌습니다. 과정과 수치는 [p99 지연 분석](../benchmarks/p99-analysis.md)에 있습니다.

### 바꾸는 중 잡은 버그 두 가지

| 버그 | 원인 | 지금의 방어 |
|---|---|---|
| 연결이 영원히 멈춤 (일반 빌드 15번 중 1번, sanitizer 4번) | 마지막 데이터와 종료 신호가 한 이벤트로 합쳐져 옴. 데이터만 읽고 "비었다"고 보고 새 이벤트를 기다렸으나 종료 신호는 다시 오지 않음 | `read_closed` 유지 (규칙 3) |
| 루프가 CPU를 쓰며 헛돎 | 상대가 쓰기를 닫았을 뿐인데 쓰기까지 "종료"로 취급해 `write_ready`가 계속 참 | 쓰기 종료는 `EPOLLERR | EPOLLHUP`에서만 (`write_closed`) |

## 수명 문제 (`Slot::timed`)

루프가 소멸할 때 `roots_`의 프레임을 `destroy()`하면 코루틴이 대기하던 `IoAwaiter`가 먼저 사라집니다. 이때 `TcpStream::~TcpStream`이 `forget`을 부르고 `release`가 대기자를 읽는데, 예전에는 `waiter->deadline`을 읽어 **해제된 메모리를 읽었습니다.** 슬롯이 `timed`를 직접 기억하게 해서 해결했습니다. sanitizer 빌드에서 간헐적으로만 드러났고, 지금은 `test_destroy_loop_with_waiting_sessions`가 결정적으로 재현합니다.

## 최상위 코루틴 `Detached`

`spawn`이 `Task<>`를 감싸는 코루틴입니다.
- `final_suspend`가 `suspend_never`라 끝나면 프레임이 스스로 해제됩니다.
- 프로미스 소멸자가 자신을 `roots_`에서 지웁니다.
- `try { co_await task; }`로 모든 예외를 받아 `itda: task failed: ...`를 표준 오류에 출력하므로 예외가 밖으로 나가지 않습니다.

`EventLoop::~EventLoop`는 `roots_`가 빌 때까지 남은 프레임을 `destroy()`한 뒤 eventfd와 epoll fd를 닫습니다. 소켓 객체가 소멸하며 `forget`을 부르므로 `watches_`는 그때까지 살아 있어야 합니다.

## 알려진 한계

- 한 연결에서 데이터가 계속 준비되어 있으면 그 작업이 다른 작업에 실행 기회를 넘기지 않습니다 (양보 지점 없음).
- 한 fd의 한 방향은 작업 하나만 기다릴 수 있습니다.
- 한 번에 최대 64개 이벤트를 처리합니다.
- 작업 취소가 없습니다.

## 테스트

`test_eof_after_data`(종료 신호 유실), `test_no_spin_after_peer_shutdown`(헛돎), `test_stop_with_pending_task`, `test_timeout`, `test_sleep`, `test_destroy_loop_with_waiting_sessions`. [tests.md](tests.md), [test_http.md](test_http.md).

## 다른 스레드의 완료 알림 (`suspend_until`)

`ExternalAwaiter`는 `pending_`을 늘려 루프가 끝나지 않게 한 뒤 `start(done)`을 호출합니다. `done`은 코루틴 핸들을 `Inbox`의 목록에 넣고 eventfd에 씁니다. 루프는 eventfd가 깨어나면 목록을 꺼내 이어 실행합니다.

`Inbox`는 `shared_ptr`로 루프와 `done`이 함께 소유합니다. 루프가 먼저 소멸하면 `wake_fd`를 -1로 바꾸고, 늦게 온 `done`은 아무것도 하지 않습니다.
