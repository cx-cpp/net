# 5. HTTP/1.1

`include/ieum/itda/http.hpp`와 `src/http.cpp`를 이해하기 위한 배경입니다. 코드 쪽 설명은 [http.md](../files/http.md)에 있습니다.

## 5.1 메시지 형식

HTTP/1.1은 **텍스트 프로토콜**입니다. 요청은 이렇게 생겼습니다 (`\r\n`은 CR LF 두 바이트).

```
POST /items?sort=asc HTTP/1.1\r\n
Host: example.com\r\n
Content-Length: 5\r\n
\r\n
hello
```

| 부분 | 내용 | itda에서 |
|---|---|---|
| 요청 줄 | `메서드 대상 버전` | `Request::method`, `target`, `minor_version` |
| 헤더 | `이름: 값` 줄들 | `Request::headers` |
| 빈 줄 | 헤더의 끝 | `"\r\n\r\n"`을 찾아 헤더 범위를 정함 |
| 본문 | 있을 수도 없을 수도 있음 | `Request::body` |

응답은 첫 줄이 상태 줄(`HTTP/1.1 200 OK`)입니다. 대상(`target`)에는 쿼리 문자열이 붙어 있고, itda는 퍼센트 디코딩을 하지 않습니다.

직접 보내 보기 (`http_router` 예제 실행 후):

```sh
printf 'GET / HTTP/1.1\r\nHost: x\r\n\r\n' | nc -q1 127.0.0.1 8081
curl -v http://127.0.0.1:8081/           # -v가 주고받는 헤더를 보여 줌
```

## 5.2 헤더 규칙

- 이름은 **토큰 문자**만 쓰고 대소문자를 구분하지 않습니다. 콜론 앞의 공백은 허용하지 않습니다 (`Host : x`는 400). 요청 smuggling의 단골 수법이기 때문입니다.
- 값 앞뒤의 공백과 탭은 잘라내고, 제어 문자는 허용하지 않습니다.
- 줄 접기(다음 줄을 공백으로 시작해 앞 줄을 잇는 옛 문법)는 거절합니다.
- `Host`는 HTTP/1.1 요청에 정확히 하나여야 합니다.

## 5.3 본문의 끝을 아는 방법

TCP에는 메시지 경계가 없으니 서버는 본문이 어디서 끝나는지 알아야 합니다.

**`Content-Length: N`**: 정확히 N바이트가 본문입니다. 가장 흔합니다.

**`Transfer-Encoding: chunked`**: 길이를 미리 모를 때 쓰며, 본문을 조각(chunk)으로 보냅니다.

```
5\r\n
hello\r\n
6;note=x\r\n
 world\r\n
0\r\n
Trailer-Name: value\r\n
\r\n
```

| 줄 | 뜻 |
|---|---|
| `5` | 다음 데이터는 5바이트 (**16진수**) |
| `;note=x` | chunk 확장 (선택). itda는 검사 후 무시 |
| `0` | 마지막 chunk |
| `Trailer-Name: value` | 트레일러 헤더 (선택). itda는 검사 후 버림 |
| 빈 줄 | 본문의 끝 |

`curl -H 'Transfer-Encoding: chunked' -d 'streamed' http://127.0.0.1:8081/echo`로 시험할 수 있고, `/echo`가 이어 붙인 본문 `streamed`를 돌려줍니다.

itda의 `ChunkedDecoder`는 데이터가 **쪼개져 와도** 같은 결과를 내도록 상태 기계로 만들었습니다 (크기 줄 → 데이터 → 데이터 뒤 CRLF → 반복 → 트레일러). 1바이트씩 와도 결과가 같다는 것이 `test_chunked_decoder`의 핵심 시험입니다.

### 둘이 함께 오면: request smuggling

앞단 프록시는 `Content-Length`를 보고 요청 경계를 정하고, 뒤의 서버는 `Transfer-Encoding`을 보고 정하면 같은 바이트가 **서로 다른 요청 목록**으로 해석됩니다. 공격자는 이 차이로 프록시를 우회해 다른 사용자의 요청을 가로챌 수 있습니다. 그래서 itda는 **둘이 함께 오면 400**으로 거절하고, `Transfer-Encoding` 중복, HTTP/1.0의 chunked, `chunked` 외의 인코딩(501)도 거절합니다.

## 5.4 연결 재사용

| 개념 | 설명 | itda |
|---|---|---|
| keep-alive | 한 연결로 여러 요청. HTTP/1.1은 기본, 1.0은 `Connection: keep-alive`로 명시 | `Head::keep_alive` |
| `Connection: close` | 이 요청 뒤 연결을 닫자는 뜻 | 응답 뒤 닫음 |
| pipelining | 응답을 기다리지 않고 요청을 연달아 보냄. 응답은 요청 순서대로 | `exchange`의 `buffer`가 반복문 밖에 있어 함께 도착한 다음 요청이 남음 |
| `Expect: 100-continue` | 큰 본문을 보내기 전에 서버가 받아 줄지 먼저 확인 | 본문이 아직 없으면 `100 Continue`를 보냄 |
| `HEAD` | 헤더는 `GET`과 같고 본문은 없음 | 핸들러는 `GET`처럼 처리, 서버가 본문만 뺌 |

`HEAD` 응답의 `Content-Length`는 `GET`이었다면 보냈을 본문의 크기입니다 (0이 아님). 클라이언트가 리소스 크기를 알 수 있게 하려는 규칙입니다.

## 5.5 상태 코드

| 범위 | 의미 | itda가 직접 보내는 것 |
|---|---|---|
| 2xx | 성공 | 핸들러가 정함 |
| 3xx | 이동 | 핸들러가 정함 |
| 4xx | 클라이언트 잘못 | 400(형식), 413(너무 큼), 431(헤더 너무 큼) |
| 5xx | 서버 잘못 | 500(핸들러 예외), 501(미지원 인코딩), 503(연결 과다), 505(버전) |

사유구(`OK`, `Not Found`)는 사람이 읽는 용도이고 클라이언트는 숫자만 봅니다. 목록에 없는 코드는 `Unknown`으로 나갑니다.

## 5.6 itda가 요청 하나를 처리하는 순서

`exchange`의 흐름입니다 (자세한 의사 코드는 [http.md](../files/http.md)).

1. 첫 바이트를 기다림 (`idle` 마감).
2. `\r\n\r\n`이 올 때까지 읽음 (`header` 마감, 최대 8 KiB).
3. `parse_head`로 해석. 실패하면 해당 상태 코드로 응답하고 연결 종료.
4. 본문을 읽음 (`body` 마감, 최대 1 MiB). `Content-Length`면 그 길이만큼, chunked면 해석기로.
5. 핸들러 호출.
6. 응답을 검사하고 직렬화해 보냄 (`write` 마감).
7. keep-alive면 1번으로.

## 확인 질문

1. `session`의 `buffer`가 반복문 밖에 있는 이유는 무엇일까요?
2. `HEAD` 응답의 `Content-Length`는 왜 0이 아닐까요?
3. `Content-Length`와 `Transfer-Encoding`이 함께 오면 왜 위험할까요?
4. chunked 본문의 크기 줄이 `+5`이면 왜 거절할까요? (힌트: 파서마다 해석이 다르면?)
5. 요청 하나에 `Host` 헤더가 두 개이면 itda는 어떻게 할까요? 왜?

<details>
<summary>정답 힌트</summary>

1. 클라이언트가 파이프라인으로 다음 요청을 이미 보냈다면 이번 요청을 읽을 때 함께 도착해 버퍼에 남습니다. 버퍼를 버리면 그 요청이 사라집니다.
2. 클라이언트가 `GET`을 했다면 받았을 본문의 크기를 알려 주는 것이 규칙입니다.
3. 프록시와 서버가 요청 경계를 다르게 해석해 요청을 끼워 넣거나 가로챌 수 있습니다.
4. 어떤 구현은 `+`를 허용하고 어떤 구현은 거절하면 같은 입력을 다르게 해석합니다. 해석 차이가 smuggling의 원료이므로 가장 엄격한 쪽을 택합니다.
5. 400으로 거절합니다. 어느 `Host`를 쓸지가 구현마다 달라 가상 호스트 혼동을 일으킬 수 있기 때문입니다.

</details>

참고: [RFC 9110 (의미)](https://www.rfc-editor.org/rfc/rfc9110), [RFC 9112 (HTTP/1.1 문법)](https://www.rfc-editor.org/rfc/rfc9112)
