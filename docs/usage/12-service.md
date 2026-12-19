# 12. 서비스에서 쓰는 기능

미들웨어, CORS, 요청 수 제한, 쿠키, 세션, 비밀번호, 파일 업로드, 종료와 인증서 교체를 설명합니다.

## 미들웨어

`Router::use`로 등록한 함수는 라우터의 모든 요청 앞에서 실행됩니다. 404, 파일 서빙, WebSocket 핸드셰이크에도 적용되며 등록한 순서대로 실행됩니다.

통과시키거나 대신 응답만 하면 `std::optional<Response>`를 반환합니다. `std::nullopt`는 통과입니다.

```cpp
std::optional<Response> require_login(http::Request request) {
    if (request.cookie("session") != "secret") return Response::text("login first\n", 401);
    return std::nullopt;
}
```

응답을 보거나 바꾸려면 `http::Next`를 받는 비동기 함수로 작성합니다. `next`를 호출하면 다음 미들웨어와 라우트가 실행됩니다.

```cpp
net::Async<Response> log(http::Request request, http::Next next) {
    const std::string line = request.method + " " + request.path() + " " + request.remote_address;
    const auto start = net::Clock::now();
    auto response = co_await next(std::move(request));
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(net::Clock::now() - start);
    std::printf("%s %d %lldms\n", line.c_str(), response.status, static_cast<long long>(ms.count()));
    co_return response;
}

router.use(log);                        // 모든 요청
router.use("/private", require_login);  // /private와 그 아래만
```

### 경로를 정해서 적용

`use(경로, 함수)`는 그 경로와 아래 경로의 요청에만 함수를 실행합니다. 경로를 직접 비교하지 말고 이 형태를 쓰세요.

| 항목 | 동작 |
|---|---|
| 범위 | `use("/private", f)`는 `/private`, `/private/`, `/private/a/b`에 적용하고 `/privately`에는 적용하지 않습니다. 메서드는 가리지 않습니다. |
| 다르게 쓴 주소 | `%XX`를 풀고 `//`, `.`, `..`을 정리했을 때 그 아래가 되는 주소에도 적용합니다. 파일 서빙이 주소를 그렇게 읽기 때문입니다. |
| 순서 | 경로를 정하지 않은 것과 함께 `use`를 부른 순서대로 실행합니다. |
| 적는 법 | `/`로 시작하는 고정된 경로만 됩니다. `:id`, `*name`, `?`, `%`는 `std::invalid_argument`입니다. |
| 파일 | 같은 파일에 다른 주소로도 갈 수 있으면(심볼릭 링크, `files`를 두 번 등록) 그 주소에는 적용되지 않습니다. |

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

## 요청 수 제한

`http::rate_limit`은 한 클라이언트가 보낼 수 있는 요청 수를 제한합니다. 넘으면 429와 `Retry-After` 헤더로 응답합니다.

```cpp
router.use(http::rate_limit({.requests = 100, .per = std::chrono::seconds(1), .burst = 200}));   // 모든 요청
router.use(http::rate_limit({.requests = 5, .per = std::chrono::minutes(1),                      // 로그인 시도
                             .key = [](const http::Request &r) { return r.path() == "/login" ? r.remote_address : std::string(); }}));
```

| `RateLimit` | 기본값 | 설명 |
|---|---|---|
| `requests`, `per` | 100, 1초 | `per` 동안 평균 `requests`번 |
| `burst` | 0 (`requests`와 같음) | 한꺼번에 보낼 수 있는 수 |
| `key` | 클라이언트 주소 | 누구의 요청인지 정하는 함수. 빈 문자열이면 제한하지 않습니다. |
| `max_keys` | 100,000 | 기억하는 클라이언트 수. 넘으면 가장 오래 오지 않은 것을 잊습니다. |

- 기본 `key`는 `remote_address`이며 IPv6는 앞 64비트(`/64`)를 한 클라이언트로 봅니다. Unix 도메인 소켓은 주소가 없어 제한하지 않습니다.
- **nginx 같은 프록시 뒤에서는 모든 요청의 주소가 프록시입니다.** `key`에서 프록시가 넣은 헤더를 읽으세요. 그러지 않으면 전체가 한 클라이언트로 제한됩니다.
- 스레드가 여러 개여도 세는 값은 하나입니다. 서버가 여러 대면 각자 셉니다.
- 다시 시작하면 처음부터 셉니다.
- 아주 많은 주소에서 오는 공격(DDoS)은 막지 못합니다.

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

잘못된 값은 `std::invalid_argument`를 던집니다. net은 쿠키를 서명하거나 암호화하지 않습니다. 로그인 상태는 아래 세션을 사용하세요.

## 세션

`http::Sessions`는 로그인 정보를 서버 메모리에 두고, 클라이언트에게는 무작위 ID(256비트)만 쿠키로 보냅니다. 복사본은 같은 저장소를 쓰며 여러 스레드에서 사용할 수 있습니다.

```cpp
const http::Sessions sessions;

sessions.start(response, Json{{"user", "kim"}});          // 로그인: 새 세션과 쿠키
const std::optional<Json> session = sessions.get(request); // 누구인지. 없거나 끝났으면 nullopt
sessions.set(request, Json{{"user", "kim"}, {"n", 2}});    // 내용 바꾸기
sessions.end(request, response);                           // 로그아웃: 지우고 쿠키 삭제
```

| `SessionOptions` | 기본값 | 설명 |
|---|---|---|
| `cookie` | `"session"` | 쿠키 이름 |
| `idle` | 30분 | 이 시간 동안 요청이 없으면 끝남 |
| `lifetime` | 24시간 | 계속 사용해도 이 시간이 지나면 끝남 |
| `max_sessions` | 100,000 | 넘으면 가장 오래 쓰지 않은 세션부터 끝남 |
| `secure` | `true` | https에서만 쿠키를 보냄. 평문 http로 시험하면 `false` |
| `same_site`, `path`, `domain` | `"Lax"`, `"/"`, 없음 | 쿠키 속성 |

- 프로그램이 끝나면 세션도 사라집니다. 서버를 다시 시작하면 다시 로그인해야 합니다.
- 서버 여러 대가 세션을 함께 쓸 수 없습니다. 그럴 때는 데이터베이스 같은 공용 저장소를 직접 사용하세요.
- 비밀번호를 바꾼 사용자의 다른 세션을 모두 끝내는 기능은 없습니다. 세션에 비밀번호 변경 번호를 함께 저장해 확인하세요.
- `SameSite=Lax`는 다른 사이트의 `POST`에 쿠키가 실리는 것을 막습니다. `"None"`으로 바꾸면 CSRF 대책을 따로 두세요.

## 비밀번호

`<ieum/net/password.hpp>`는 비밀번호를 scrypt로 저장합니다. TLS 모듈(`IEUM_NET_TLS=ON`, `ieum::net_tls`)에 들어 있습니다.

```cpp
const std::string stored = co_await net::hash_password(password);       // 가입: stored를 저장
const bool ok = co_await net::verify_password(password, stored);        // 로그인
```

- 저장하는 문자열은 `$scrypt$ln=14,r=8,p=5$<salt>$<hash>` 형식이며 salt는 매번 새로 만듭니다.
- **일부러 느립니다.** 확인 한 번에 약 0.2초(i7-9750H)가 걸립니다. 전용 스레드에서 계산하므로 다른 요청은 계속 처리됩니다.
- 동시에 4개까지 계산하며 하나가 16 MiB를 씁니다. 대기가 64개를 넘으면 `http::Error(503)`을 던집니다. 로그인 경로에는 [요청 수 제한](#요청-수-제한)을 함께 거세요.
- 없는 사용자라면 `stored`에 빈 문자열을 넣어 호출하세요. 있는 사용자와 같은 시간이 걸려, 응답 시간으로 가입 여부를 알 수 없습니다.
- 비밀번호는 1024바이트까지입니다. 평문 비밀번호를 기록(로그)에 남기지 마세요.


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
net::Async<Response> upload(http::Request request, http::Body body) {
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

## 접근 로그와 메트릭

`Options::monitor`에 지정합니다. 지정하지 않으면 아무것도 기록하지 않습니다.

```cpp
#include <ieum/net/http.hpp>

namespace http = ieum::net::http;

// /metrics는 같은 컴퓨터에서만 볼 수 있게 합니다.
std::optional<http::Response> local_only(const http::Request &request) {
    if (request.path_view() == "/metrics" && request.remote_address != "127.0.0.1") return http::Response{.status = 404};
    return std::nullopt;
}

http::Response hello() { return http::Response::text("hello\n"); }

int main() {
    http::Metrics metrics;
    http::Router router;
    router.use(local_only);
    router.get("/", hello).get("/metrics", metrics);
    http::run({.host = "0.0.0.0", .monitor = {.log = http::access_log(), .metrics = metrics}}, router);
}
```

프록시 뒤에 두면 모든 요청의 주소가 프록시 주소가 됩니다. 그때는 프록시에서 `/metrics`를 막으세요.

### 접근 로그

`http::access_log(fd)`는 응답마다 한 줄을 씁니다. `fd`를 생략하면 표준 출력(1)입니다.

```
2026-12-14T03:20:00.123Z 203.0.113.7 GET /users/7 200 0.412ms HTTP/1.1
```

시각(UTC), 클라이언트 주소, 메서드, 경로, 상태, 걸린 시간, 프로토콜 순서입니다. 쿼리는 적지 않습니다. 해석하지 못한 요청은 메서드와 경로가 `-`입니다.

- 별도 스레드가 모아서 씁니다(최대 20 ms 지연). 디스크나 파이프가 느려도 서버는 기다리지 않습니다.
- 밀린 로그가 4 MB를 넘으면 새 줄을 버리고 버린 수를 표준 오류에 적습니다.
- 마지막 복사본이 사라질 때 남은 줄을 씁니다. 강제 종료하면 마지막 줄들은 사라질 수 있습니다.

다른 형식이 필요하면 함수를 지정합니다. 이 함수는 이벤트 루프의 스레드에서 실행되므로 블로킹하면 안 되고, `threads`가 2 이상이면 여러 스레드에서 동시에 호출됩니다.

```cpp
void report_errors(const http::LogEntry &entry) {
    if (entry.status >= 500) std::fprintf(stderr, "%d %s %s\n", entry.status, entry.method.c_str(), entry.path.c_str());
}
```

| `LogEntry` | 내용 |
|---|---|
| `method`, `path` | 쿼리를 뺀 경로 |
| `remote_address` | `Request::remote_address`와 같음 |
| `status` | 응답 상태. WebSocket 수락은 101(HTTP/2는 200) |
| `major_version` | 1 또는 2 |
| `duration` | 요청 헤더를 받은 뒤 응답을 다 쓸 때까지 |

핸들러 시간 초과(503), 예외(500), 본문 크기 초과(413), 잘못된 요청(400, 431)도 기록합니다. 연결 수 제한으로 거절한 연결, 요청을 다 보내기 전에 끊은 연결, WebSocket 메시지는 기록하지 않습니다.

### 메트릭

`http::Metrics`는 핸들러로 등록하면 Prometheus 텍스트 형식을 응답합니다. 복사본과 모든 스레드가 값을 공유합니다.

| 이름 | 종류 | 내용 |
|---|---|---|
| `ieum_net_requests_total{status}` | counter | 상태별 응답 수 |
| `ieum_net_request_duration_seconds` | histogram | 걸린 시간. 1 ms, 5 ms, 10 ms, 50 ms, 100 ms, 500 ms, 1초, 5초 |
| `ieum_net_connections` | gauge | 열려 있는 연결 |
| `ieum_net_connections_rejected_total` | counter | `max_connections`를 넘어 거절한 연결 |

경로별 값은 없습니다.

### 비용

서버 스레드 2개에서 작은 응답을 반복했을 때 요청 하나가 쓴 서버 CPU 시간입니다. 2026-12-14, vCPU 6개 가상 머신의 loopback에서 `wrk -c64`로 5초씩 12회 잰 중앙값입니다.

| 설정 | CPU/요청 | 처리량 |
|---|---|---|
| 끔 | 13.9 µs | 143,121 req/s |
| 메트릭 | 14.1 µs | 141,360 req/s |
| 접근 로그(파일) | 14.9 µs | 133,976 req/s |
| 둘 다 | 15.2 µs | 130,659 req/s |

가상 머신의 편차가 커서 0.3 µs 안팎의 차이는 구분하지 못합니다.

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
