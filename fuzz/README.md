# 퍼징

libFuzzer로 파서와 서버 연결 처리를 무작위 입력으로 시험합니다. clang이 필요합니다.

```sh
cmake -S . -B build-fuzz -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=RelWithDebInfo -DIEUM_FUZZ=ON -DIEUM_BUILD_TESTS=OFF -DIEUM_BUILD_EXAMPLES=OFF
cmake --build build-fuzz -j
python3 libs/itda/fuzz/seeds.py corpus
build-fuzz/libs/itda/itda_fuzz_server -max_total_time=600 -timeout=10 corpus/server
```

| 대상 | 시험하는 것 |
|---|---|
| `server` | 서버 연결 하나 전체: HTTP/1.1, HTTP/2, WebSocket (소켓 없이 가짜 스트림 사용) |
| `hpack` | HTTP/2 헤더 압축 해제와 재압축 |
| `json` | `Json::parse`와 `dump` 왕복 |
| `client` | 클라이언트의 URL과 응답 파싱 |

문제를 찾으면 입력이 `crash-...` 파일로 남습니다. 대상 프로그램에 그 파일을 인자로 주면 재현됩니다. TLS와 소켓 입출력(`sendfile` 포함)은 퍼징 대상이 아닙니다.
