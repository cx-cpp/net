# 3. 소켓과 TCP

`include/ieum/itda/tcp.hpp`와 `src/tcp.cpp`를 이해하기 위한 배경입니다.

## 3.1 파일 디스크립터(fd)

리눅스는 파일, 소켓, 파이프, `eventfd`, `epoll` 객체를 모두 **작은 정수(fd)**로 다룹니다.

- 프로세스마다 열 수 있는 fd 수에 한도가 있습니다 (`ulimit -n`, 코드에서는 `RLIMIT_NOFILE`). 연결 하나가 fd 하나이므로 **동시 연결 수의 상한**이기도 합니다.
- 번호는 가장 작은 빈 번호부터 재사용됩니다. 닫은 번호를 다른 연결이 곧바로 받을 수 있어서, 닫은 fd를 계속 쓰는 버그는 **엉뚱한 연결에 쓰는** 보안 문제가 됩니다. itda가 닫기 전에 `loop.forget(fd)`를 부르는 것도 번호 재사용 때문입니다. 루프는 fd 번호별로 상태를 기억하므로, 지우지 않으면 같은 번호를 받은 새 연결이 옛 상태를 물려받습니다.
- fd가 바닥나면 `accept`가 `EMFILE`로 실패합니다. 서버가 이때 죽지 않고 쉬었다가 다시 받는 것이 [연결 수 제한과 복구](06-security.md)입니다.

## 3.2 TCP의 성질

- 순서와 전달이 보장되는 **바이트 흐름**입니다.
- **메시지 경계가 없습니다.** 보낸 쪽이 100바이트를 한 번에 보내도 받는 쪽은 40바이트, 60바이트로 나눠 받을 수도 있고, 두 번 보낸 것이 한꺼번에 올 수도 있습니다. 그래서 HTTP 서버는 `\r\n\r\n`이 올 때까지 버퍼에 모으고, `tcp_line_server`는 `\n`이 올 때까지 모읍니다.
- **연결 종료는 방향별입니다.** 한쪽이 보내기를 끝내면(FIN) 상대의 `recv`가 `0`을 돌려줍니다. 반대 방향은 여전히 열려 있을 수 있습니다(half-close). 이것을 잘못 다루면 [연결이 영원히 멈추는 버그](04-epoll-event-loop.md)가 생깁니다.
- **리셋(RST)**은 비정상 종료입니다. 이후 `recv`는 `ECONNRESET`, `send`는 `EPIPE`로 실패합니다 (itda에서는 `Connection reset by peer`, `Broken pipe` 예외).

## 3.3 서버 소켓의 순서

| 호출 | 하는 일 | itda에서 |
|---|---|---|
| `socket(AF_INET, SOCK_STREAM \| SOCK_NONBLOCK \| SOCK_CLOEXEC)` | 소켓 생성 | `TcpListener` 생성자 |
| `setsockopt(SO_REUSEADDR)` | 서버를 재시작할 때 `TIME_WAIT` 상태의 옛 연결 때문에 같은 포트가 막히지 않게 함 | 〃 |
| `bind` | 주소와 포트 지정 | 〃 |
| `listen(backlog)` | 연결 대기열 시작. `backlog`는 아직 `accept`하지 않은 연결을 몇 개까지 쌓아 둘지 | 〃 (기본 1024) |
| `getsockname` | 포트 0으로 열었을 때 커널이 고른 포트를 알아냄 | `port()` |
| `accept4(NONBLOCK \| CLOEXEC)` | 대기열에서 연결 하나를 새 fd로 꺼냄 | `accept()` |
| `recv`, `send` | 데이터 주고받기 | `read_some`, `write_all` |
| `close` | 소켓 해제 | 소멸자 |

- `SOCK_CLOEXEC`: `exec`로 다른 프로그램을 실행할 때 이 fd가 새 프로그램에 상속되지 않게 합니다.
- 포트는 **네트워크 바이트 순서**(big-endian)라서 `htons`, `ntohs`로 바꿉니다. `inet_pton`은 `"127.0.0.1"` 같은 문자열을 4바이트 주소로 바꿉니다 (IPv4 숫자 주소만 해석하고 호스트 이름은 모릅니다).
- `SO_REUSEADDR`이 있어도 **이미 듣고 있는** 같은 포트를 또 열 수는 없습니다 (`Address already in use`).
- `127.0.0.1`은 자기 자신에게만 열린 주소(loopback)이고, `0.0.0.0`은 모든 인터페이스입니다.

## 3.4 논블로킹 I/O

`SOCK_NONBLOCK` 소켓은 지금 할 수 없는 일이 있으면 기다리지 않고 `-1`과 `EAGAIN`(= `EWOULDBLOCK`)을 돌려줍니다. 그러면 "이 fd가 준비되면 알려 달라"고 이벤트 루프에 부탁하고 다른 일을 합니다.

| `recv` 결과 | 의미 | itda의 처리 |
|---|---|---|
| 양수 | 받은 바이트 수 | 그만큼 반환. 버퍼보다 적으면 `drained_` 힌트 설정 |
| 0 | 상대가 보내기를 끝냄(FIN) | 0 반환 |
| -1, `EAGAIN` | 지금은 데이터 없음 | 준비될 때까지 기다림 |
| -1, `EINTR` | 시그널에 끊김 | 다시 시도 |
| -1, `ECONNRESET` 등 | 오류 | `std::system_error` |

`send`는 **요청한 것보다 적게 보낼 수 있고**(소켓 송신 버퍼가 가득 차면), 이때 `write_all`이 남은 부분을 반복해서 보냅니다. 송신 버퍼가 가득 찼는데 상대가 읽지 않으면 `EAGAIN`이 나고, 마감이 없으면 영원히 기다립니다 (`write_all`에 마감을 주는 이유).

끊긴 연결에 `send`하면 기본적으로 `SIGPIPE` 시그널이 프로세스를 종료시킵니다. `MSG_NOSIGNAL`로 막고 `EPIPE` 오류로 받습니다.

## 3.5 `accept`의 오류

`accept`는 대기열의 연결 하나를 꺼내는데, 그 연결에 문제가 있으면 오류를 냅니다.

| 오류 | 뜻 | itda의 처리 |
|---|---|---|
| `EAGAIN` | 대기 중인 연결 없음 | 준비될 때까지 기다림 |
| `ECONNABORTED`, `EPROTO` 등 (`accept(2)`가 나열한 것) | 연결 하나가 대기열에서 이미 깨짐 | 건너뛰고 다음 연결을 받음 |
| `EMFILE`, `ENFILE` | fd 고갈 | `std::system_error`. `http::serve`는 쉬었다가 다시 시도 |
| `ENOMEM`, `ENOBUFS` | 메모리 부족 | 〃 |

## 3.6 직접 해보기

```sh
./build/echo_server &
printf 'hello' | nc -q1 127.0.0.1 9000        # 보낸 것이 그대로 돌아옴
ss -tlnp | grep 9000                            # 듣고 있는 소켓 (설치되어 있다면)
ulimit -n                                       # 이 셸의 fd 한도
```

`tcp_line_server`에 `nc 127.0.0.1 9001`로 접속해 `abc`를 줄바꿈 없이 보내 보세요. 줄바꿈을 보낼 때까지 응답이 없고, 5초 동안 아무것도 안 보내면 연결이 닫힙니다.

## 확인 질문

1. `read_some`을 한 번 호출해 요청 전체를 받았다고 가정하면 왜 틀릴까요?
2. 상대가 받지 않으면 `send`는 결국 어떻게 될까요? 그것을 막으려면 무엇을 해야 할까요?
3. `recv`가 0을 돌려줬을 때와 -1(`ECONNRESET`)을 돌려줬을 때의 차이는?
4. `SO_REUSEADDR`이 없으면 서버를 재시작할 때 어떤 일이 생길 수 있을까요?

<details>
<summary>정답 힌트</summary>

1. TCP에는 경계가 없어서 요청이 여러 번에 나눠 오거나 다음 요청이 붙어 올 수 있습니다. 구분자나 길이로 경계를 찾아야 합니다.
2. 송신 버퍼가 차서 `EAGAIN`이 나고 기다리게 됩니다. `write_all`에 마감 시각을 주면 `timed_out`으로 끝낼 수 있습니다.
3. 0은 상대가 정상적으로 보내기를 끝낸 것(우리는 아직 보낼 수 있음), -1 `ECONNRESET`은 연결이 비정상적으로 끊긴 것입니다.
4. 이전 실행의 연결이 `TIME_WAIT`로 남아 있는 동안 같은 포트로 `bind`가 `Address already in use`로 실패할 수 있습니다.

</details>

참고: `man 7 socket`, `man 7 tcp`, `man 2 accept`, `man 2 recv`
