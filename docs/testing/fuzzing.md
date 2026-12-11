# itda 퍼징

libFuzzer로 itda에 무작위 입력을 넣어 크래시, 메모리 오류, 잘못된 결과를 찾은 기록입니다. 측정일은 2026-12-11입니다.

## 요약

- 대상 8개를 각각 1시간 실행했습니다.
- 라이브러리 버그 1건을 찾아 고쳤습니다. 크기 줄과 트레일러 제한이 데이터가 나뉘어 도착하는 방식에 따라 다르게 적용됐습니다.
- 그 밖의 크래시, 메모리 오류, 누수, 10초를 넘는 입력은 없었습니다.
- 이 결과는 "이 조건에서 찾지 못했다"는 뜻입니다. [퍼징하지 않은 범위](#퍼징하지-않은-범위)를 함께 확인하세요.

## 대상

| 대상 | 시험하는 것 | 크래시와 sanitizer 외의 검사 |
|---|---|---|
| `server` | 서버 연결 하나 전체: HTTP/1.1, HTTP/2, WebSocket, 라우터, 파일 서빙. 소켓 없이 가짜 스트림을 사용합니다. 읽기 시간 초과도 흉내 냅니다. | - |
| `socket` | 실제 소켓 위의 HTTP/1.1 서버: 이벤트 루프, 부분 전송, `sendfile`, 중간에 끊거나 읽지 않는 클라이언트 | - |
| `files` | 서빙 디렉터리에 대한 요청 경로 | 루트 밖 파일의 내용이 나오면 실패 |
| `split` | chunked 해석기와 WebSocket 프레임 해석기 | 한 번에 준 결과와 나눠 준 결과가 다르면 실패 |
| `hpack` | HTTP/2 헤더 압축 해제 | 다시 압축해 푼 결과가 다르면 실패 |
| `json` | `Json::parse`와 `dump` | 왕복한 값이 다르면 실패 |
| `client` | 클라이언트의 URL과 응답 해석 | - |
| `message` | 클라이언트가 보내는 요청 헤더와 서버가 보내는 응답 헤더 | 받아들인 값 때문에 줄이 늘어나면(헤더 주입) 실패 |

모든 대상은 AddressSanitizer(누수 검사 포함)와 UBSan으로 빌드합니다.

## 결과

CPU는 Intel i7-9750H(6코어), 컴파일러는 clang 18.1.3입니다. 8개를 동시에 실행했습니다.

| 대상 | 실행 횟수 | 시간 | 커밋 | 발견 |
|---|---|---|---|---|
| `server` | 5,868,765 | 1시간 | `e9292bb` | 없음 |
| `socket` | 416,931 | 1시간 | `e9292bb` | 없음 |
| `files` | 65,538,112 | 1시간 | `e9292bb` | 없음 |
| `split` | 약 19,800,000 | 약 30분(발견하고 중단) | `e9292bb` | [chunked 제한](#chunked-제한이-나눠-받는-방식에-따라-달랐음) |
| `split` (수정 후) | 188,152,150 | 1시간 | `ccf1bf6` | 없음 |
| `hpack` | 29,045,219 | 1시간 | `e9292bb` | 없음 |
| `json` | 16,628,366 | 1시간 | `e9292bb` | 없음 |
| `client` | 5,475,492 | 1시간 | `e9292bb` | 없음 |
| `message` | 47,056,998 | 1시간 | `e9292bb` | 없음 |

`e9292bb`와 `ccf1bf6`의 라이브러리 차이는 chunked 제한 수정뿐입니다.

## 커버리지

위 실행으로 늘어난 입력 모음을 다시 실행해 측정한 줄 커버리지입니다. 전체는 `libs/itda/src`의 89.6%입니다(TLS 제외).

| 파일 | 줄 | 파일 | 줄 |
|---|---|---|---|
| `http1_internal.hpp` | 100% | `websocket.cpp` | 90% |
| `hpack.cpp` | 100% | `json.cpp` | 89% |
| `http_files.cpp` | 100% | `http_router.cpp` | 88% |
| `websocket_internal.hpp` | 94% | `http_client.cpp` | 85% |
| `http_message.cpp` | 93% | `event_loop.cpp` | 78% |
| `http2.cpp` | 92% | `tcp.cpp` | 30% |

코루틴 일부는 측정 도구가 실행하지 않은 것으로 표시합니다(예: `send_file`).

## 발견한 문제

### chunked 제한이 나눠 받는 방식에 따라 달랐음

- **증상:** 1024바이트를 넘는 크기 줄(`0;aaaa...`)이 한 번에 도착하면 받아들이고, 나눠 도착하면 400으로 거부했습니다. 트레일러가 제한에 정확히 맞을 때는 반대로 나눠 받으면 431이 됐습니다.
- **원인:** 크기 줄 제한을 줄이 아직 덜 도착했을 때만 검사했습니다. 트레일러는 마지막 빈 줄의 CR만 먼저 도착한 경우를 제한 초과로 셌습니다.
- **영향:** 메모리 안전 문제는 아닙니다. 제한을 읽기 한 번 크기만큼 넘길 수 있었고, 같은 요청의 결과가 TCP 분할에 따라 달라졌습니다.
- **수정:** 커밋 `ccf1bf6`. 회귀 테스트는 `test_chunked_limits_when_split`이며 수정 전 코드에서 실패합니다.

### 퍼저의 검사 조건이 틀렸던 경우

`server` 대상에 "보낸 응답에 특정 문자열이 있으면 실패"하는 검사를 넣었더니 두 번 실패했습니다. 요청 값을 본문에 그대로 돌려주는 핸들러 때문이었고, 라이브러리 문제는 아니었습니다. 검사를 `message`와 `files` 대상으로 옮겼습니다.

## 퍼징하지 않은 범위

| 범위 | 이유와 영향 |
|---|---|
| TLS 모듈 (SNI, mTLS, `TlsStream`) | 대상이 없습니다. 핸드셰이크 해석은 OpenSSL이 하지만, itda의 인증서 선택과 CN 읽기는 단위 테스트만 있습니다. |
| 클라이언트 `connect`와 `fetch` | 해석 함수만 시험합니다. 실제 연결 과정은 시험하지 않습니다. |
| 여러 스레드 | `WebSocket`의 다른 스레드 `send`/`post`/`close`, `Group` 동시 사용, 여러 루프는 시험하지 않습니다. |
| `offload` (dure 연동) | 대상이 없습니다. |
| 시간에 따른 동작 | 가짜 스트림의 시간 초과만 흉내 냅니다. 긴 시간의 누수와 자원 고갈은 장시간 부하 테스트가 필요합니다. |
| 큰 입력 | libFuzzer 기본 설정은 입력이 수 KB입니다. 큰 본문과 많은 스트림은 드물게 시험합니다. |

## 실행 방법

clang과 libFuzzer가 필요합니다.

```sh
sudo apt-get install -y clang libclang-rt-18-dev
cmake -S . -B build-fuzz -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=RelWithDebInfo -DIEUM_FUZZ=ON -DIEUM_BUILD_TESTS=OFF -DIEUM_BUILD_EXAMPLES=OFF
cmake --build build-fuzz -j
python3 libs/itda/fuzz/seeds.py corpus
build-fuzz/libs/itda/itda_fuzz_server -max_total_time=3600 -timeout=10 -dict=libs/itda/fuzz/http.dict corpus/server
```

- 대상 이름을 바꿔 가며 실행하세요: `server`, `socket`, `files`, `split`, `hpack`, `json`, `client`, `message`.
- 문제를 찾으면 `crash-...` 파일이 남습니다. 대상 프로그램에 그 파일을 인자로 주면 재현됩니다.
- 고친 뒤에는 `libs/itda/tests`에 회귀 테스트를 추가하세요.
- CI는 push마다 대상별로 45초씩 실행합니다. 코드를 크게 바꾼 뒤에는 길게 실행하세요.
- 입력 모음(`corpus`)은 저장소에 넣지 않았습니다. 새로 실행하면 `seeds.py`의 시작 입력부터 다시 늘어납니다.
