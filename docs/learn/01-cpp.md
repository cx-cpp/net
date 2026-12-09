# 1. C++ 기초

itda 코드를 읽는 데 필요한 C++ 문법과 관용구를 모았습니다. 각 항목에 itda의 실제 코드가 있으니 열어서 함께 보세요.

## 1.1 RAII: 자원은 객체가 소유한다

생성자에서 자원을 얻고 소멸자에서 반납합니다. 예외가 나서 함수가 중간에 끝나도 소멸자는 실행되므로 누수가 없습니다.

| 객체 | 소유하는 자원 | 반납하는 곳 |
|---|---|---|
| `TcpStream` | 소켓 fd | `~TcpStream() { close(); }` |
| `TcpListener` | 리스닝 소켓 fd | `~TcpListener()` |
| `Task<T>` | 코루틴 프레임(힙 메모리) | `~Task() { if (handle_) handle_.destroy(); }` |
| `EventLoop` | epoll fd, eventfd, 남은 코루틴 프레임 | `~EventLoop()` |
| `Active` (http.cpp) | 연결 수 한 칸 | 소멸자가 `--active` |

`session`의 `Active` 가드는 RAII를 **자원이 아닌 것**에 쓴 예입니다. 연결 수를 하나 올렸으면 어떤 경로로 끝나든(정상 종료, 타임아웃, 예외) 반드시 내려가야 하므로, 내리는 일을 소멸자에 맡겼습니다.

## 1.2 복사 금지와 이동

fd를 가진 객체가 복사되면 두 객체가 같은 번호를 들고 있다가 **두 번 닫습니다.** 그래서 복사를 막고 이동만 허용합니다.

```cpp
TcpStream(TcpStream &&other) noexcept : loop_(other.loop_), fd_(std::exchange(other.fd_, -1)), drained_(other.drained_) {}
TcpStream &operator=(TcpStream &&) = delete;
```

- `std::exchange(a, b)`는 `a`의 옛 값을 돌려주고 `a`를 `b`로 바꿉니다. 원본의 `fd_`를 `-1`로 비우면서 값을 가져오는 데 씁니다.
- `close()`는 `fd_ < 0`이면 아무것도 하지 않아서, 이동당한 객체가 소멸해도 안전합니다.
- 이동 대입은 `= delete`로 막았습니다. 기존에 가진 자원을 어떻게 할지(닫을지) 정하지 않았기 때문입니다. 필요해지면 그때 정의합니다.

## 1.3 소유하지 않는 뷰

| 타입 | 의미 | 위험 |
|---|---|---|
| `std::string_view` | 문자열의 일부를 가리키는 (포인터, 길이) | 원본이 바뀌거나 사라지면 무효 |
| `std::span<T>` | 연속 메모리를 가리키는 (포인터, 길이) | 위와 같음 |

`parse_head`는 입력을 `string_view`로 잘라 가며 읽어서 복사를 피하고, `Request`에 저장할 때만 `std::string`으로 복사합니다. 입력 `buffer`가 곧 지워지기 때문입니다.

`Request::header()`는 처음에는 `std::optional<std::string_view>`를 돌려줘서 복사를 피했지만, 그 값이 `Request`가 살아 있는 동안만 유효하다는 점이 사용자에게 함정이었습니다. 그래서 지금은 `std::string` 복사본을 돌려주고(15자 이하는 할당이 없는 SSO), 복사 없는 `header_view()`는 고급용으로 따로 둡니다. 안전한 기본값과 빠른 선택지를 둘 다 두는 설계입니다.

## 1.4 바이트와 문자

- `std::byte`는 문자나 숫자가 아닌 순수한 바이트입니다. `read_some`과 `write_all`이 `span<std::byte>`를 받는 이유입니다.
- 문자열을 바이트로 보려면 `std::as_bytes(std::span(text))`, 바이트 버퍼에 쓰려면 `std::as_writable_bytes(...)`를 씁니다.
- `std::array<std::byte, 4096>`는 크기가 컴파일 시점에 정해진 배열입니다.

## 1.5 오류 처리: 예외와 `std::error_code`

itda는 오류를 예외로 던집니다.

| 타입 | 언제 |
|---|---|
| `std::system_error` | 운영체제 호출 실패. `.code()`로 원인을 비교하고 `.what()`으로 메시지를 읽음 |
| `std::invalid_argument` | 잘못된 인자(IPv4 주소가 아님) |
| `std::logic_error` | 프로그램 사용법 오류(같은 fd 같은 방향을 둘이 기다림) |

```cpp
throw std::system_error(errno, std::system_category(), "recv");            // errno 값으로 만듦
throw std::system_error(std::make_error_code(std::errc::timed_out), "recv"); // 표준 오류 코드로 만듦
if (e.code() != std::errc::timed_out) throw;                                 // 비교하고, 아니면 다시 던짐
```

- `errno`는 마지막 시스템 호출의 오류 번호입니다. 다른 호출을 하기 **전에** 읽어야 하므로 `const int error = errno;`로 먼저 저장하는 코드가 많습니다 (`listen` 실패 처리 등).
- `catch (...) { throw; }`처럼 인자 없는 `throw;`는 잡은 예외를 그대로 다시 던집니다.
- `[[noreturn]]`: 이 함수는 돌아오지 않는다는 표시. `fail(...)`은 항상 던지므로 컴파일러가 그 뒤를 도달 불가로 압니다.
- **코루틴의 `catch` 블록 안에서는 `co_await`를 쓸 수 없습니다.** `serve`가 `exhausted` 플래그를 두고 `catch` 밖에서 `sleep_for`를 `co_await`하는 이유입니다.

## 1.6 시간: `std::chrono`

```cpp
using Clock = std::chrono::steady_clock;      // 시스템 시계가 바뀌어도 영향받지 않는 단조 시계
using Deadline = Clock::time_point;           // 절대 시각
Clock::now() + std::chrono::seconds(5)        // "지금부터 5초 뒤"라는 절대 시각
std::chrono::milliseconds                     // 기간 타입
5s, 200ms                                     // using namespace std::chrono_literals 뒤에 쓰는 리터럴
```

`Timeouts{.idle = std::chrono::seconds(30)}`처럼 다른 단위(초)를 밀리초 필드에 넣으면 자동 변환됩니다(손실이 없을 때만).

## 1.7 자주 나오는 문법

| 문법 | 뜻 | 예 |
|---|---|---|
| 지정 초기화 (C++20) | 필드 이름으로 초기화 | `Response{.status = 404, .body = "x"}` |
| `std::optional<T>` | 값이 있거나 없음 | `Request::header()` |
| `std::function<R(A)>` | 호출 가능한 것을 담는 타입 | `Handler` |
| `std::shared_ptr<T>` | 참조 횟수로 공유, 마지막이 사라지면 해제 | `serve`의 `Shared` (모든 연결이 공유) |
| 람다 `[](const Request &r) { ... }` | 이름 없는 함수 객체. `[]` 안이 캡처 | `http_router.cpp`의 핸들러 |
| `enum class` | 이름이 섞이지 않는 열거형 | `Event::read`, `Status::done` |
| `constexpr`, `inline constexpr` | 컴파일 시점 상수 | `max_head_size` |
| `noexcept` | 예외를 던지지 않겠다는 약속 | `release`, `consume` |
| `[[nodiscard]]` | 반환값을 버리면 경고 | `Task` |
| `[[maybe_unused]]` | 안 써도 경고하지 않음 | `eventfd`의 `write` 반환값 |
| `std::ranges::all_of(범위, 조건)` | 범위의 모든 원소가 조건을 만족하는지 | `is_token`, `valid` |
| `std::from_chars` | 문자열을 숫자로, 예외 없이 | `Content-Length`, chunk 크기 |
| `::close(fd)` | 앞의 `::`는 전역 이름공간(운영체제 API)을 뜻함 | `TcpStream::close` 안에서 같은 이름과 구분 |
| 구조체 안의 `struct Detached;` | 선언만 해 두고 `.cpp`에서 정의 | `EventLoop::Detached` |

## 확인 질문

1. `TcpStream`의 복사를 허용하면 어떤 버그가 생길까요?
2. `serve`가 `Handler`를 `shared_ptr<Shared>` 안에 두는 이유는 무엇일까요?
3. `catch` 블록에서 `sleep_for`를 `co_await`하지 않고 플래그를 쓰는 이유는?
4. `errno`를 곧바로 지역 변수에 저장하는 이유는?

<details>
<summary>정답 힌트</summary>

1. 두 객체가 같은 fd 번호를 가져 한쪽이 닫으면 다른 쪽이 이미 닫힌(또는 다른 연결에 재사용된) fd를 쓰고, 소멸할 때 또 닫아 다른 연결의 fd를 닫을 수 있습니다.
2. 연결마다 `session`이 따로 실행되고 서로 다른 시점에 끝납니다. 모든 세션이 같은 핸들러와 설정, 연결 수 카운터를 공유하되 마지막 세션이 끝나기 전까지 살아 있어야 하기 때문입니다.
3. C++에서 `catch` 블록 안에서는 `co_await`를 쓸 수 없습니다.
4. 이후에 호출하는 함수(예: `::close`)가 `errno`를 덮어쓸 수 있습니다.

</details>
