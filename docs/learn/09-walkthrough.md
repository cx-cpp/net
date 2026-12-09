# 9. 요청 하나의 전체 흐름

`examples/http_server.cpp`(`http::run` 한 번)를 실행하고 `curl http://127.0.0.1:8080/`을 보낼 때, 코드가 어떤 순서로 실행되는지 따라갑니다. 소스 파일을 옆에 열어 두고 읽으세요.

## 9.1 서버 시작

1. `http::run`(`run_impl`)이 `EventLoop`와 `TcpListener`를 만들고 SIGINT/SIGTERM 처리를 겁니다. 리스너는 `socket → setsockopt → bind → listen`까지 하고 `getsockname`으로 포트를 읽습니다.
2. `loop.spawn(http::serve(loop, listener, ...))`: `serve` 코루틴을 `Detached`로 감싸 `roots_`에 등록하고 **즉시 실행**합니다.
3. `serve`가 `Shared`(핸들러, 타임아웃, 연결 수 카운터)를 만들고 `listener.accept()`를 `co_await`합니다.
4. `accept4`가 `EAGAIN`을 돌려주면 `co_await loop.readable(listener_fd)`로 이어지고, `await_ready`가 거짓이라 `watch`가 fd를 **처음** epoll에 등록(`EPOLLET`)하고 코루틴이 멈춥니다.
5. `spawn`이 돌아오고 `run_impl`이 `loop.run()`에 들어가 `epoll_wait`에서 기다립니다.

## 9.2 연결이 도착

6. `curl`이 연결하면 커널이 리스너 fd에 `EPOLLIN` 이벤트를 올립니다.
7. `run()`이 깨어나 `read_ready`를 켜고, 읽기 대기자(`serve`)를 `release`해 재개합니다.
8. `accept` 코루틴이 `accept4`를 다시 불러 이번에는 새 fd를 받아 `TcpStream`을 만들어 `co_return`합니다.
9. `serve`는 `active >= max_connections`인지 확인합니다. 아니면 `++active`하고 `session(TcpStream, shared)`를 **`spawn`**합니다. `spawn`은 `session`을 즉시 실행합니다.
10. `serve`는 반복문으로 돌아가 다시 `accept()`를 기다립니다. 그동안 `session`은 자기 일을 합니다.

## 9.3 요청 처리

11. `session` → `exchange`가 `buffer`가 비었으니 `fill(..., idle 마감)`을 부르고, `read_some`이 `drained_`가 거짓이라 바로 `recv`를 시도합니다. 아직 요청 바이트가 도착하지 않았다면 `EAGAIN`, `drained_ = true`로 두고 `readable`을 기다립니다 (curl은 연결 직후 바로 보내므로 이미 와 있을 수도 있습니다).
12. 요청이 오면 `recv`가 `GET / HTTP/1.1\r\nHost: ...\r\n\r\n`을 읽습니다. 버퍼(4096바이트)보다 적게 읽었으므로 `drained_ = true`.
13. `exchange`가 `"\r\n\r\n"`을 찾고, `parse_head`가 요청 줄과 헤더를 `Head`로 해석합니다. 본문이 없으므로(`content_length == 0`, chunked 아님) 바로 다음으로 갑니다.
14. `handler(std::move(head.request))`를 `co_await`합니다. 핸들러가 `Response`를 `co_return`합니다 (`/`이면 200, 아니면 404).
15. `valid(response)`로 응답을 검사하고 `serialize`가 문자열로 만듭니다: 상태 줄, 헤더, `Content-Length`, `Connection: keep-alive`, 빈 줄, 본문.
16. `send` → `write_all`이 `send(MSG_NOSIGNAL)`로 보냅니다. 작은 응답이라 한 번에 전부 나갑니다 (송신 버퍼가 차면 `EAGAIN`이 나고 `writable`을 기다림).
17. keep-alive이므로 반복문 맨 위로 돌아가 다음 요청의 첫 바이트를 기다립니다 (`idle` 마감 60초).

## 9.4 연결 종료

18. `curl`이 끝나고 연결을 닫으면 FIN이 도착해 `EPOLLRDHUP` 이벤트가 옵니다. 루프가 `read_closed`를 켜고 대기 중이던 `session`을 깨웁니다.
19. `recv`가 0을 돌려주고 `fill`이 `false`를 반환해 `exchange`가 `co_return`합니다.
20. `session`이 끝나며 `Active` 가드가 `--active`, `TcpStream` 소멸자가 `loop.forget(fd)` 후 `close`합니다.
21. `Detached`가 프레임을 해제하고 `roots_`에서 자신을 지웁니다.

## 9.5 호출 계층

```
Detached → session → exchange → fill → read_some → IoAwaiter
```

가장 안쪽 `IoAwaiter`가 멈추면 바깥의 모든 코루틴이 줄줄이 멈추고(각 단계는 `Task`로 이어져 있음) 제어는 `epoll_wait`로 돌아갑니다. 이벤트가 오면 가장 안쪽 코루틴이 재개되고, 끝날 때마다 바로 바깥을 재개합니다.

## 9.6 다른 경로

| 상황 | 달라지는 점 |
|---|---|
| 본문이 있는 POST | 13단계 뒤 `Content-Length`만큼 더 읽음 (`body` 마감) |
| chunked POST | `ChunkedDecoder`가 읽은 조각을 해석 (`need_more`이면 더 읽음) |
| `Expect: 100-continue` | 본문을 읽기 전에 `100 Continue`를 보냄 |
| 잘못된 요청 | 13단계에서 `error`가 0이 아님 → 해당 상태 코드로 응답하고 `co_return` (연결 종료) |
| 핸들러가 예외를 던짐 | 14단계에서 잡아 500으로 응답하고 연결을 닫음 |
| 클라이언트가 멈춤 | `idle`, `header`, `body` 마감이 지나 `system_error(timed_out)` → `session`이 조용히 종료 |
| 연결이 상한에 도달 | 9단계에서 `session`을 만들지 않고 503을 `send_now`로 보내고 닫음 |
| fd 고갈 | 8단계 `accept`가 `EMFILE` 예외 → `serve`가 `sleep_for(50ms)` 후 재시도 |

## 직접 해보기

1. `/time` 경로(`router.get("/time", ...)`)를 `http_router.cpp`에 추가해 현재 시각을 돌려줍니다. 다시 빌드하고 `curl`로 확인하세요.
2. `idle` 타임아웃을 1초로 줄이고 `nc 127.0.0.1 8081`로 접속해 아무것도 보내지 않아 1초 뒤 연결이 닫히는 것을 확인합니다.
3. `strace -f ./build/http_server`로 시스템 호출 순서를 관찰합니다 (`strace` 설치 필요). 9장의 단계와 맞춰 보세요. `epoll_ctl(ADD)`가 연결마다 한 번만 나오고(닫을 때 `DEL`), 읽을 때마다 반복되지 않는 것을 확인합니다.
4. `Content-Length: 5`를 보내고 본문 3바이트만 보낸 채 가만히 둡니다. 30초(`body` 마감) 뒤 연결이 닫히나요?
5. `ulimit -n 20`으로 낮춘 셸에서 `http_server`를 시작하고 연결을 40개 열어 요청을 보내 봅니다. 직접 시험한 결과, 서버는 죽지 않고 14개만 응답했으며(나머지는 서버가 `accept`하지 못해 대기), 연결을 모두 닫자 새 요청이 다시 200을 받았습니다. 8단계의 `EMFILE` 복구가 이런 모습입니다.

## 확인 질문

1. 9단계에서 `session`을 `spawn`하는 순간 `serve`는 어떤 상태일까요?
2. 11단계에서 `drained_`가 거짓이면 왜 `recv`를 먼저 시도할까요?
3. 한 번도 요청을 보내지 않는 연결은 언제까지 서버에 남을까요?

<details>
<summary>정답 힌트</summary>

1. `spawn`은 `session`을 즉시 첫 대기 지점까지 실행하고 돌아옵니다. `session`이 멈춘 뒤에야 `serve`가 이어서 다음 `accept`로 갑니다.
2. edge-triggered라서 기다리기 전에 이미 도착한 데이터를 놓치지 않으려면 먼저 시도하고 `EAGAIN`일 때만 기다려야 합니다 (규칙 1).
3. `idle` 마감(기본 60초)까지입니다. 그 뒤 `timed_out`으로 연결이 닫힙니다.

</details>
