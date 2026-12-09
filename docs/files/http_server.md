# http_server.cpp

가장 작은 HTTP 서버입니다. `http::run(8080, 핸들러)` 한 번이 전부입니다. `http://127.0.0.1:8080/`은 `hello from itda`를, 다른 경로는 404를 돌려줍니다.

```sh
./build/http_server &
curl -i http://127.0.0.1:8080/        # 200
curl -i http://127.0.0.1:8080/x       # 404
```

## 코드 흐름

| 부분 | 설명 |
|---|---|
| 핸들러 람다 | `Request`를 받아 `Response`를 돌려주는 보통 함수. 경로가 `/`가 아니면 404 |
| `http::run(8080, ...)` | 루프와 리스너를 만들고 서버를 돌림. Ctrl-C(SIGINT)나 SIGTERM이면 멈추고 리턴 (종료 코드 0) |

루프와 리스너를 직접 만드는 낮은 수준의 방법은 [http_router.md](http_router.md)에 있습니다. 이 예제는 [30초 시작](../usage/README.md)에도 쓰입니다.
