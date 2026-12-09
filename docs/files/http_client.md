# http_client.cpp

URL을 하나 받아 `GET`하고 상태 코드와 본문을 출력하는 클라이언트입니다. 인자가 없으면 `http://127.0.0.1:8080/`을 요청합니다.

```sh
./build/http_server &
./build/http_client                      # 200 과 hello from itda
./build/http_client http://127.0.0.1:8080/x   # 404
./build/http_client http://127.0.0.1:1/       # failed: connect: Connection refused (종료 코드 1)
```

## 코드 흐름

| 부분 | 설명 |
|---|---|
| `itda::block_on(itda::http::get(url))` | 새 루프에서 요청을 끝까지 실행하고 `Response`를 돌려줌. 루프, `spawn`, `run`을 직접 쓰지 않음 |
| `try`/`catch` | 접속 실패, 마감, 잘못된 응답은 예외라서 `what()`을 출력하고 종료 코드 1 |

한계는 [usage/08](../usage/08-http-client.md)에 있습니다 (http://만, 연결 재사용과 리다이렉트 없음).
