# http_run_async.cpp

`http::run`에 **코루틴 핸들러**를 넘기는 예제입니다. 핸들러가 `itda::sleep_for`로 0.2초 기다린 뒤 응답합니다(루프를 받지 않습니다). 기다리는 동안 다른 연결은 계속 처리됩니다. `0.0.0.0:8082`에서 받으므로 같은 네트워크의 다른 컴퓨터에서도 접속됩니다.

```sh
./build/http_run_async &
curl http://127.0.0.1:8082/           # 0.2초 뒤 "done after 200 ms"
```

## 알아둘 점

- 루프가 정말 필요하면 `f(EventLoop &, Request)` 모양도 되며 `run`이 `EventLoop::current()`를 넘겨 줍니다.
- 코루틴 람다는 **캡처가 없을 때만** 안전합니다. 캡처는 코루틴 프레임이 아니라 람다 객체에 있기 때문입니다 ([사용법 4장](../usage/04-http-server.md)).
