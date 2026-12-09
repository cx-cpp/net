# echo_server.cpp

받은 데이터를 그대로 돌려주는 TCP 서버입니다. `127.0.0.1:9000`에서 대기합니다. 이 서버의 구조가 `bench/cpp/itda_echo.cpp`와 같아 벤치마크 기준이 됩니다.

```sh
./build/echo_server &
printf 'hello' | nc -q1 127.0.0.1 9000     # hello
```

## 코드 흐름

| 함수 | 역할 |
|---|---|
| `session(TcpStream stream)` | `read_some`이 0을 돌려줄 때(상대가 닫음)까지 읽은 만큼 `write_all`. 스트림을 **값으로** 받아 코루틴 프레임이 소유 |
| `serve(loop, listener)` | 무한 반복하며 `accept` 결과를 `session`에 넘겨 `spawn` |
| `main` | 루프와 리스너를 만들고 `serve`를 `spawn`한 뒤 `run` |

## 알아둘 점

- 마감 시각이 없으므로 말없이 연결을 붙잡는 클라이언트를 끊지 않습니다. 마감 처리는 [tcp_line_server.md](tcp_line_server.md)에 있습니다.
- `std::fflush(stdout)`는 `nc`나 스크립트가 시작 메시지를 기다릴 때 줄이 바로 보이도록 합니다.
- 연결이 오류로 끊기면 `session`이 예외로 끝나고 `spawn`이 `itda: task failed: ...`를 출력합니다. 서버는 계속 돕니다.
- 연결 수 제한이 없습니다 (제한은 `http::serve`에만 있음).
