# tcp.hpp / tcp.cpp

논블로킹 TCP 소켓 두 개를 코루틴으로 감싼 파일입니다. 사용법은 [usage/03](../usage/03-tcp.md), 소켓 배경은 [learn/03](../learn/03-sockets-tcp.md)입니다.

## `TcpStream`

연결된 소켓입니다. 멤버는 `loop_`, `fd_`, `drained_` 셋입니다.

| 함수 | 동작 |
|---|---|
| `read_some(buffer, deadline)` | 읽기 (아래 알고리즘) |
| `write_all(data, deadline)` | 전부 보낼 때까지 반복 |
| `send_now(data)` | `MSG_NOSIGNAL \| MSG_DONTWAIT`로 한 번 보내고 오류는 무시. 닫힌 객체(`fd_ < 0`)면 아무것도 안 함 |
| `close()` | `loop_->forget(fd_)` 후 `::close`. 이미 닫혔으면 아무것도 안 함 |
| 이동 생성자 | `fd_`를 `std::exchange`로 넘겨받음. 이동 대입은 삭제 |
| 소멸자 | `close()` |

### `read_some` 알고리즘

```
반복:
  drained_ 이고 readable(fd, deadline)이 거짓이면 → timed_out 예외
  drained_ = false
  n = recv(fd, buffer)
  n >= 0 이면: drained_ = (n < buffer.size()); n 반환       (0은 상대의 종료)
  EAGAIN이면: drained_ = true 로 두고 반복                    (다음 바퀴에서 기다림)
  EINTR이면 반복, 그 밖의 오류는 std::system_error
```

`drained_`는 **읽기 힌트**입니다. 직전 `recv`가 버퍼를 다 채우지 못했다면 소켓이 비었을 가능성이 높으므로, 다음 호출은 `recv`를 부르지 않고 바로 준비 상태를 기다립니다. 에코 서버에서 메시지당 `recv` 2회가 1회로 줄었고 처리량이 약 20% 올랐습니다 ([itda-tuning.md](../benchmarks/itda-tuning.md)).

힌트가 안전하려면 이벤트 루프가 두 가지를 보장해야 합니다. 기다리는 사람이 없을 때 온 이벤트를 표시로 기억하는 것과, 상대 종료 표시를 유지하는 것입니다 ([event_loop.md](event_loop.md)). 힌트를 쓰는 대신 이 보장이 깨지면 EOF를 놓쳐 연결이 멈춥니다.

마감이 이미 지났어도 준비 표시가 있으면 `await_ready`가 멈추지 않으므로 데이터는 읽힙니다 (확인함). 기다려야 할 때만 시간이 검사됩니다.

### `write_all` 알고리즘

```
data가 빌 때까지:
  n = send(fd, data, MSG_NOSIGNAL)
  n >= 0: 보낸 만큼 앞에서 자름
  EAGAIN: writable(fd, deadline)이 거짓이면 → timed_out 예외
  EINTR: 반복, 그 밖의 오류는 std::system_error
```

먼저 보내 보고 `EAGAIN`일 때만 기다립니다 (edge-triggered 규칙 1). `MSG_NOSIGNAL` 덕분에 끊긴 연결에 써도 `SIGPIPE`로 프로세스가 죽지 않고 `Broken pipe` 예외가 납니다.

## `connect`

| 단계 | 동작 |
|---|---|
| 이름 조회 | `getaddrinfo(AF_INET, SOCK_STREAM)`. **블로킹이라 루프를 막습니다.** 실패하면 `std::runtime_error("itda: cannot resolve ...")` |
| 소켓 | `socket(NONBLOCK \| CLOEXEC)`를 만들어 바로 `TcpStream`에 담습니다 (이후 예외가 나도 fd가 닫힘) |
| 접속 | `connect(2)`가 `EINPROGRESS`(또는 `EINTR`)면 `writable(fd, deadline)`을 기다립니다. 마감이 지나면 `std::system_error(timed_out)` |
| 결과 | 쓰기 준비가 되면 `getsockopt(SO_ERROR)`를 읽어 0이 아니면 그 오류로 `std::system_error`(`connect: Connection refused` 등) |

`connect(loop, host, port, deadline)`가 본체이고, 루프 없는 `connect(host, port, deadline)`는 `EventLoop::current()`를 넘기는 인라인 함수입니다. 매개변수를 값으로 받는 코루틴이라 호출한 쪽의 문자열이 사라져도 안전합니다. 첫 주소만 시도하고 IPv6는 없습니다.

## `TcpListener`

| 함수 | 동작 |
|---|---|
| 생성자 | IPv4 주소 변환 → `socket(NONBLOCK \| CLOEXEC)` → `SO_REUSEADDR` → (`reuse_port`이면 `SO_REUSEPORT`) → `bind` → `listen` → `getsockname`으로 실제 포트 저장 |
| `accept()` | `accept4(NONBLOCK \| CLOEXEC)`를 먼저 시도. `EAGAIN`이면 `readable(fd)`를 기다렸다 반복 |
| `port()` | 실제 포트 (포트 0을 주면 커널이 고른 값) |
| 소멸자 | `forget` 후 `close` |

- 주소가 IPv4 숫자가 아니면 소켓을 만들기 전에 `std::invalid_argument`.
- `setsockopt`, `bind`, `listen`, `getsockname` 중 하나가 실패하면 fd를 닫고 `std::system_error`를 던집니다. 메시지는 어느 단계였든 `listen: ...`입니다. `SO_REUSEADDR`이 있어도 이미 **듣고 있는** 같은 포트에는 `Address already in use`가 납니다 (확인함).
- `accept4`가 `ECONNABORTED`, `EPROTO`, `ENETDOWN`, `ENOPROTOOPT`, `EHOSTDOWN`, `ENONET`, `EHOSTUNREACH`, `EOPNOTSUPP`, `ENETUNREACH`, `EINTR`을 돌려주면 `accept(2)`가 "연결 하나의 오류이니 `EAGAIN`처럼 다루라"고 한 경우라서 조용히 다음을 받습니다.
- 그 밖의 오류(`EMFILE`, `ENFILE`, `ENOMEM` 등)는 `std::system_error`로 던집니다. HTTP 서버는 이 중 자원 부족을 받아 쉬었다가 다시 시도합니다 ([http.md](http.md)).

## 수명 규칙

- `TcpStream`과 `TcpListener`는 소멸할 때 루프에 알리므로 **루프보다 먼저 소멸**해야 합니다.
- 대기 작업(`read_some`, `write_all`)이 끝나기 전에 객체를 이동하거나 소멸시키면 안 됩니다.
- 같은 스트림의 같은 방향을 두 코루틴이 동시에 기다리면 두 번째가 `std::logic_error`를 받습니다.

## 알려진 한계

IPv4 서버 소켓만 있습니다. 클라이언트 `connect`, 한쪽만 닫는 `shutdown`, IPv6, UDP가 없습니다.

## 테스트

`test_echo`(8개 연결 × 4 MiB), `test_eof_after_data`, `test_no_spin_after_peer_shutdown`, `test_timeout`, `test_bad_address`. [tests.md](tests.md).
