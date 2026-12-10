# http_files.cpp

스트리밍 응답과 파일 서빙 예제입니다.

```sh
./build/http_files public &          # 인자는 서빙할 폴더, 생략하면 현재 폴더
curl -N http://127.0.0.1:8084/ticks  # 0.2초마다 한 줄씩 5줄
curl http://127.0.0.1:8084/static/index.html
```

- `/ticks`: 코루틴으로 조각을 만드는 `Response::stream`
- `/static/...`: `Router::files`
