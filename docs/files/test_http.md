# tests/test_http.cpp

HTTP 파서, chunked 해석기, 서버를 시험합니다. 실행: `itda_http_tests` (제한 시간 60초). 구조와 규칙은 [tests.md](tests.md)와 같습니다.

## 도우미

| 함수 | 역할 |
|---|---|
| `error_of(fields, line)` | 요청 줄과 헤더를 조립해 `parse_head`의 `error`만 돌려줌 |
| `exchange(port, input, piece)` | 입력을 `piece` 바이트씩 보내고 쓰기를 닫은 뒤, 서버가 보낸 것을 연결이 닫힐 때까지 모두 읽어 돌려줌 |
| `expect_close(port, prefix, trickle)` | 일부만 보내고(선택: 20ms마다 1바이트씩) 서버가 연결을 닫을 때까지 기다림. 5초 안에 안 닫으면 실패 |
| `read_response(fd)`, `get(fd)` | `Content-Length`까지 응답 하나를 읽음 / `GET /ok`을 보내고 응답을 읽음 |
| `encode_chunked`, `decode` | 무작위 chunk로 본문을 인코딩 / 무작위 조각 크기로 `ChunkedDecoder`에 공급 |
| `handle` | 시험용 핸들러. `/throw`는 예외, `/inject`는 헤더 값에 CR/LF, 그 외는 `메서드 대상 본문`을 돌려줌 |

## 테스트

| 테스트 | 시나리오 | 지키는 것 |
|---|---|---|
| `test_parser` | 정상 요청, `Content-Length` 앞뒤 공백, keep-alive 규칙(1.0, 1.1, `Connection` 토큰), 잘못된 입력별 상태 코드 30여 개 | 파서의 모든 거절 규칙과 상태 코드 |
| `test_parser_mutations` | 정상 요청의 바이트를 무작위로 바꾸거나 지운 입력 10만 개 | 어떤 입력에도 비정상 종료와 무한 반복이 없음 |
| `test_chunked_decoder` | 무작위 본문 3,000개를 임의 chunk 크기, 대소문자 섞인 16진수, 확장, 트레일러로 인코딩하고 1–40바이트씩 공급해 복원 일치와 뒤에 남은 바이트 확인. 잘못된 입력 12종의 상태 코드. 중간까지만 온 입력은 오류가 아님 | 해석기의 정확성, 조각 경계 독립성, 오류별 상태 코드 |
| `test_chunked_decoder_mutations` | 훼손한 chunk 인코딩 2만 개. 본문이 `max_body_size`를 넘지 않는지 | 훼손된 입력에서의 안전성, 본문 상한 |
| `test_streaming_and_files` | chunked 형식, HTTP/1.0 연결 종료, HEAD, 코루틴 조각, 중간 예외, 끝나지 않는 본문 중의 다른 요청, 파일 전송, `index.html`, 폴더 밖 경로 차단 |
| `test_response_helpers` | `text`, `json`, `html`, `redirect`의 상태와 헤더, `path()`, `query()`(퍼센트 디코딩, `+`, 값 없음, 잘못된 `%`), `url_decode`, `header()`/`has_header()`, `Response::json(Json/문자열)`, `request.json()`(잘못된 JSON은 예외) | `Response` 헬퍼, 요청 접근자 |
| `test_router` | 소켓 없이 `router(std::move(request))`를 코루틴에서 직접 호출: 쿼리 무시, 경로 매개변수(1개, 2개), `HEAD`, 메서드별 분기, `sleep_for`를 쓰는 핸들러, 405와 `Allow`, 404(끝 슬래시, 구간 수 불일치), 잘못된 패턴 예외 | `Router` 매칭 규칙 |
| `test_threads` | `http::run`의 `threads = 4`: 포트를 하나 잡고, 클라이언트 스레드가 서버가 뜰 때까지 기다린 뒤 연결 60개를 보내 응답에 든 스레드 ID가 둘 이상인지 확인하고 `SIGINT`를 보내 `run`이 리턴하는지 | 멀티스레드 서버, 시그널 종료 |
| `test_block_on` | 값, `void`, 예외를 돌려주는 작업, 루프 밖에서 `EventLoop::current()`는 예외 | `block_on`과 현재 루프 |
| `test_client` | 실제 서버에 `get`/`post`/`HEAD`/쿼리, 사용자 헤더, 가짜 서버로 chunked, 길이 없는 본문, `100 Continue` 건너뛰기, 잘못된 응답, 모자란 본문, 무응답 마감, 접속 거절, https와 잘못된 URL, 포트, `Host`와 CR/LF 헤더, 잘못된 메서드 | HTTP 클라이언트와 `connect` |
| `test_server` | 파이프라인 요청 둘(1바이트씩, 한 번에), `HEAD`, 잘못된 요청 400, 헤더 초과 431, 핸들러 예외 500, 헤더 주입 차단(500이며 `Evil`이 응답에 없음), 본문이 모자란 채 끊긴 요청은 응답 없이 닫힘 | 서버 기본 동작과 방어 |
| `test_chunked_server` | 3가지 조각 크기로 chunked 본문 전송(확장과 트레일러 포함), chunked 뒤 파이프라인, 400/413/501 상황 5가지, 잘린 chunked 본문 | chunked가 서버 전체 경로에서 동작 |
| `test_timeouts` | 모든 마감을 200ms로 두고: 아무것도 안 보내는 연결, 헤더를 1바이트씩 흘리는 연결, 본문을 흘리는 연결이 모두 닫히는지. 그 뒤 정상 요청이 처리되는지 | 느린 클라이언트(slowloris) 방어, 마감이 정상 요청을 해치지 않음 |
| `test_destroy_loop_with_waiting_sessions` | 마감이 있는 경우와 사실상 없는 경우 각각: 유휴 연결 하나와 헤더를 반만 보낸 연결 하나를 둔 채 루프를 멈추고 소멸 | **해제된 대기 객체 읽기 회귀** (sanitizer 빌드에서 `heap-use-after-free`) |
| `test_connection_limit` | `max_connections = 2`: 연결 둘은 200, 셋째와 넷째는 `503`과 `Retry-After: 1`. 하나를 닫으면 다시 200 | 연결 수 제한과 자리가 났을 때 복구 |
| `test_accept_recovers_from_fd_exhaustion` | 부모는 `RLIMIT_NOFILE`을 현재 열린 fd + 10으로 낮추고 서버 실행. 자식 프로세스(`fork`)가 연결 20개를 열어 6개를 처리·종료한 뒤 나머지 14개가 모두 200을 받는지 | fd 고갈에서 서버가 죽지 않고 백오프 뒤 복구 |

`test_accept_recovers_from_fd_exhaustion`에서 클라이언트를 **다른 프로세스**로 만드는 이유: 같은 프로세스에서 fd 한도를 낮추면 클라이언트 소켓도 같은 한도를 나눠 써서 상황을 통제할 수 없습니다. `fork`는 한도를 낮추기 **전에** 하므로 자식은 영향받지 않습니다. 자식은 응답을 받은 연결을 바로 닫아, 서버의 fd가 비도록 해서 기다리던 연결이 이어서 처리되게 합니다. 이 점을 처음에 놓쳐서 테스트가 실패했고(17번째 연결), 테스트 설계 문제로 판단해 고쳤습니다.

## 방어 코드가 실제로 필요한지 확인한 방법

아래 방어를 하나씩 제거한 복사본을 만들어 테스트가 **반드시 실패하는지** 확인했습니다 (모두 실패함).

| 제거한 것 | 실패한 테스트 |
|---|---|
| `accept` 실패 복구 (예외를 그대로 던짐) | `test_accept_recovers_from_fd_exhaustion` |
| 연결 수 검사 | `test_connection_limit` |
| chunk 합계의 본문 상한 | chunked 테스트 |
| chunked와 `Content-Length` 동시 거절 | `test_parser` |
| chunk 뒤 CRLF 검사 | chunked 테스트 |
