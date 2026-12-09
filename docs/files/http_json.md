# http_json.cpp

JSON 요청과 응답, 라우터, 스레드 2개를 보여 주는 서버입니다. `http://127.0.0.1:8083/`에서 대기합니다.

```sh
./build/http_json &
curl http://127.0.0.1:8083/                                              # {"ok":true,"service":"itda"}
curl -d '{"name":"amy"}' http://127.0.0.1:8083/greet                     # 201 {"hello":"amy","tags":["a","b"]}
curl -i -d '{}' http://127.0.0.1:8083/greet                              # 400 {"error":"name is required"}
curl -i -d 'not json' http://127.0.0.1:8083/greet                        # 500 (request.json()이 던짐)
```

## 알아둘 점

- `request.json()`은 잘못된 본문에서 `std::invalid_argument`를 던지고, 핸들러가 잡지 않으면 서버가 500으로 응답합니다. 400으로 돌려주려면 `try`/`catch`를 쓰세요.
- 객체 키는 정렬되어 출력됩니다 (`ok`가 `service`보다 앞).
- `Json::array({"a", "b"})`처럼 배열은 `Json::array`로 만듭니다 (중괄호만 쓰면 객체 초기화로 읽힙니다).
- `threads = 2`라서 핸들러(`Router`)가 스레드마다 복사됩니다. 이 예제의 핸들러는 공유 상태가 없어 잠금이 필요 없습니다.
