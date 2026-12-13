# 12. 서비스에서 쓰는 기능

미들웨어, CORS, 쿠키, 파일 업로드, 종료와 인증서 교체를 설명합니다.

## 미들웨어

`Router::use`로 등록한 함수는 라우터의 모든 요청 앞에서 실행됩니다. 404, 파일 서빙, WebSocket 핸드셰이크에도 적용되며 등록한 순서대로 실행됩니다.

통과시키거나 대신 응답만 하면 `std::optional<Response>`를 반환합니다. `std::nullopt`는 통과입니다.

```cpp
std::optional<Response> require_login(http::Request request) {
    if (request.path().starts_with("/private") && request.cookie("session") != "secret")
        return Response::text("login first\n", 401);
    return std::nullopt;
}
```

응답을 보거나 바꾸려면 `http::Next`를 받는 비동기 함수로 작성합니다. `next`를 호출하면 다음 미들웨어와 라우트가 실행됩니다.

```cpp
itda::Async<Response> log(http::Request request, http::Next next) {
    const std::string line = request.method + " " + request.path() + " " + request.remote_address;
    const auto start = itda::Clock::now();
    auto response = co_await next(std::move(request));
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(itda::Clock::now() - start);
    std::printf("%s %d %lldms\n", line.c_str(), response.status, static_cast<long long>(ms.count()));
    co_return response;
}

router.use(log);
router.use(require_login);
```

| 항목 | 동작 |
|---|---|
| 요청 바꾸기 | `next`에 넘기기 전에 바꾼 내용(예: 추가한 헤더)은 핸들러에 전달됩니다. |
| 복사 | 통과만 결정하는 함수가 `http::Request`를 값으로 받으면 요청(본문 포함)을 복사합니다. `const http::Request &`로 받으면 복사하지 않습니다. 요청이 많은 서버에서는 그렇게 하세요. |
| 예외 | 라우트가 던진 `http::Error`는 `co_await next(...)`에서 예외로 나옵니다. 잡지 않으면 평소처럼 오류 응답이 됩니다. |
| WebSocket | 101 응답을 보내기 전에 실행됩니다. `next`를 호출하지 않고 응답을 반환하면 연결을 거절합니다(HTTP/2에서 2xx를 반환하면 403으로 바꿉니다). 통과시키며 추가한 헤더(예: `Set-Cookie`)는 핸드셰이크 응답에 들어갑니다. |
| `http::Body` | 미들웨어는 본문을 받기 전에 실행됩니다. `request.body`는 비어 있습니다. |
| 시간 제한 | 미들웨어 실행 시간도 `Timeouts::handler`에 포함됩니다. |
| 중첩한 라우터 | 라우터를 다른 함수로 감싸면 WebSocket과 `http::Body` 라우트가 그 라우터를 거치지 않을 수 있습니다. 미들웨어는 `run`에 넘기는 라우터에 등록하세요. |

## CORS

다른 출처의 웹 페이지가 API를 호출하게 하려면 `http::cors`를 등록합니다. 다른 미들웨어보다 **먼저** 등록하세요. 그래야 사전 요청(preflight)이 로그인 검사에 걸리지 않고, 거절 응답도 브라우저가 읽을 수 있습니다.

```cpp
router.use(http::cors({.origins = {"https://app.example.com"}, .credentials = true}));
router.use(require_login);
```

| `CorsOptions` | 기본값 | 설명 |
|---|---|---|
| `origins` | 없음 | 허용할 출처. `"*"`는 모든 출처 |
| `methods` | GET, HEAD, POST, PUT, PATCH, DELETE | 사전 요청에 알려 줄 메서드 |
| `headers` | Content-Type, Authorization | 요청에 담을 수 있는 헤더 |
| `credentials` | `false` | 쿠키와 인증 정보 허용. `"*"`와 함께 쓰면 `std::invalid_argument` |
| `max_age` | 600초 | 브라우저가 사전 요청 결과를 기억하는 시간 |

CORS는 브라우저가 지키는 규칙입니다. 다른 프로그램의 접근을 막는 인증이 아닙니다. WebSocket의 출처는 CORS가 아니라 [`allow_origin`](10-websocket.md)으로 정합니다.

## 쿠키

```cpp
const std::string session = request.cookie("session");   // 없으면 빈 문자열

Response response = Response::text("ok\n");
response.set_cookie({.name = "session", .value = token, .max_age = std::chrono::hours(1), .secure = true});
```

| `Cookie` | 기본값 |
|---|---|
| `name`, `value` | 값에는 공백, `"`, `,`, `;`, `\`를 쓸 수 없습니다. 필요하면 인코딩하세요. |
| `path` | `"/"` |
| `domain` | 비어 있음 |
| `max_age` | 없음(브라우저를 닫을 때까지). 0은 삭제 |
| `secure` | `false`. https 서비스에서는 `true`로 지정하세요. |
| `http_only` | `true` |
| `same_site` | `"Lax"`. `"None"`은 `secure`가 필요합니다. |

잘못된 값은 `std::invalid_argument`를 던집니다. itda는 세션을 저장하거나 쿠키를 서명하지 않습니다.

## 클라이언트 주소

`request.remote_address`는 접속한 상대의 IP 주소입니다. Unix 도메인 소켓에서는 비어 있습니다. nginx 같은 프록시 뒤에서는 프록시의 주소이므로, 프록시가 넣어 주는 헤더(`X-Forwarded-For` 등)를 읽으세요. 그 헤더는 누구나 보낼 수 있으므로 프록시를 거치지 않은 접속이 없을 때만 믿으세요.

## 와일드카드 경로

```cpp
router.get("/files/*path", download);   // request.param("path") == "css/site.css"
```

`*이름`은 경로의 마지막에만 쓸 수 있고, `/`를 포함한 나머지 전부를 받습니다. 다른 경로를 먼저 비교하므로 등록 순서와 관계없이 `/files/index`가 `/files/*path`보다 우선합니다. 퍼센트 디코딩하지 않으며, `.`이나 `..` 구간이 있으면 일치하지 않습니다. 디코딩한 값을 파일 경로로 쓸 때는 직접 검사하세요.

## 파일 업로드 (multipart/form-data)

HTML의 `<form enctype="multipart/form-data">`가 보내는 형식입니다.

작은 본문은 `request.multipart()`로 한 번에 나눕니다. 형식이 다르면 400이 됩니다.

```cpp
for (const http::Part &part : request.multipart())
    std::printf("%s %s %zu\n", part.name.c_str(), part.filename.c_str(), part.data.size());
```

큰 파일은 `http::Body`로 받아 `http::Multipart`에 넘깁니다. 메모리에 전부 담지 않습니다.

```cpp
itda::Async<Response> upload(http::Request request, http::Body body) {
    http::Multipart form(request, std::move(body));
    while (auto part = co_await form.next()) {               // part->name, filename, content_type
        std::ofstream file("uploads/" + std::to_string(++uploaded), std::ios::binary);
        while (auto piece = co_await form.read()) file << *piece;
    }
    co_return Response::text("saved\n");
}
```

- `filename`은 클라이언트가 보낸 값입니다. `../`가 들어 있을 수 있으므로 저장할 파일 이름으로 그대로 쓰지 마세요.
- `read()`로 다 읽지 않고 `next()`를 호출하면 나머지는 버립니다.
- 크기 제한은 본문 전체에 적용합니다. `request.multipart()`는 `Limits::max_body`(기본 1 MiB), `http::Multipart`는 `Limits::max_streamed_body`(기본 100 MiB)입니다.
- 파트 하나의 헤더는 8 KiB까지입니다.

## 종료

`http::run`은 SIGINT나 SIGTERM을 받으면 다음 순서로 종료합니다.

1. 새 연결을 받지 않습니다.
2. 요청이 없는 연결을 닫습니다.
3. 처리 중인 요청은 응답하고 `Connection: close`를 붙입니다. HTTP/2에는 `GOAWAY`, WebSocket에는 종료 코드 1001을 보냅니다.
4. 연결이 모두 끝나거나 `Options::shutdown_timeout`(기본 10초)이 지나면 반환합니다.

신호를 한 번 더 보내면 바로 멈춥니다. `shutdown_timeout`을 0으로 지정해도 바로 멈춥니다. 컨테이너에서 실행한다면 강제 종료까지의 대기 시간을 `shutdown_timeout`보다 길게 두세요.

`http::serve`로 루프를 직접 다룰 때는 그 루프에서 `http::shutdown`을 호출합니다.

```cpp
const bool all_done = co_await http::shutdown(std::chrono::seconds(5)); // false: 남은 연결이 있음
loop.stop();
```

## 인증서 교체

`reload_certificate_on_sighup`을 켜면 SIGHUP을 받을 때 인증서와 키 파일을 다시 읽습니다. 서버를 멈추지 않으며, 기존 연결은 유지하고 새 연결부터 새 인증서를 사용합니다.

```cpp
http::run({.port = 443, .certificate = "fullchain.pem", .private_key = "privkey.pem", .reload_certificate_on_sighup = true}, router);
```

```console
$ kill -HUP $(pidof server)
```

새 파일을 읽을 수 없으면 표준 오류에 이유를 적고 이전 인증서를 계속 사용합니다. `serve_tls`를 쓸 때는 [`TlsContext::reload`](07-tls.md#인증서)를 호출합니다.
