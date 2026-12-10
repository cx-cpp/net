# 4. HTTP 서버

헤더는 `#include <ieum/itda/http.hpp>`이고 `itda::http` 이름공간을 씁니다.

## 가장 쉬운 방법: `http::run`

```cpp
itda::http::run(8080, [](const itda::http::Request &request) {
    return itda::http::Response{.headers = {{"Content-Type", "text/plain"}}, .body = "hello\n"};
});
```

`run`은 이벤트 루프와 리스너를 만들고, SIGINT/SIGTERM(Ctrl-C)을 받으면 서버를 멈춘 뒤 **리턴**합니다. 리턴할 때 시그널 처리는 원래대로 돌려 놓습니다. 서버가 도는 동안 호출한 스레드를 막습니다.

핸들러는 요청을 **값으로**(`Request`) 받는 함수입니다. 서버가 요청을 이동시켜 넘기므로 복사 비용이 없고, 핸들러가 코루틴이어도 요청의 수명을 걱정할 필요가 없습니다. 아래 모양 중 아무거나 됩니다.

| 모양 | 용도 |
|---|---|
| `Response f(Request)` | 기다릴 일이 없는 보통 핸들러 |
| `Async<Response> f(Request)` | `co_await`가 필요한 핸들러 |
| `... f(const Request &)` | 요청을 읽기만 할 때. 이동도 복사도 없이 가장 가볍습니다 |
| `... f(EventLoop &, Request)` | 루프가 꼭 필요할 때(보통은 `itda::sleep_for`로 충분합니다) |

```cpp
itda::http::run({.host = "0.0.0.0", .port = 8082, .limits = {.max_connections = 10'000}},
    [](itda::http::Request) -> itda::Async<itda::http::Response> {
        co_await itda::sleep_for(std::chrono::milliseconds(200));
        co_return itda::http::Response{.body = "done after 200 ms\n"};
    });
```

([examples/http_run_async.cpp](../../examples/http_run_async.cpp))

`Options`:

| 필드 | 기본값 | 설명 |
|---|---|---|
| `host` | `"127.0.0.1"` | 이 컴퓨터에서만 접속됩니다. 다른 컴퓨터에서 받으려면 `"0.0.0.0"` (인터넷 노출 주의는 아래 수칙) |
| `port` | 8080 | `run(port, handler)`는 이 값만 바꾼 단축형 |
| `threads` | 1 | 1보다 크면 스레드마다 이벤트 루프를 하나씩 돌립니다 ([여러 스레드로](#여러-스레드로-threads)) |
| `timeouts` | 기본 `Timeouts` | 아래 Timeouts 절 |
| `limits` | 기본 `Limits` | 아래 Limits 절 |

- 핸들러는 `run`이 보관합니다. 코루틴 람다는 **캡처가 없을 때만** 쓰세요 (아래 "람다로 상태나 루프를 넘길 때" 참고). 상태가 필요하면 전역이나 `static` 객체를 쓰거나 일반 코루틴 함수를 부르는 얇은 람다를 쓰세요.
- `run`은 한 번에 하나만 쓸 수 있습니다 (시그널 처리가 프로세스 전체에 걸리기 때문). 포트를 열지 못하면 `std::system_error`를 던집니다.
- 시작 메시지는 출력하지 않습니다. 필요하면 `run` 전에 직접 출력하세요.

## 여러 스레드로: `threads`

```cpp
itda::http::run({.port = 8080, .threads = 4}, router);   // CPU 코어 수만큼 두는 것이 보통입니다
```

| 동작 | 설명 |
|---|---|
| 구조 | 스레드마다 **자기 이벤트 루프와 리스너**를 가집니다. 모든 리스너가 같은 포트를 `SO_REUSEPORT`로 열어서 커널이 새 연결을 나눠 줍니다. 연결 하나는 끝까지 한 스레드에서 처리됩니다 |
| 핸들러 | **스레드마다 복사본**을 씁니다 (`Router`도 복사). 람다가 값으로 캡처한 상태는 스레드마다 따로 있습니다 |
| 공유 상태 | 핸들러들이 같은 데이터(전역 변수, `State`, `shared_ptr`, 참조 캡처)를 만지면 **직접 보호해야 합니다** (`std::atomic`, `std::mutex`). itda가 대신 잠그지 않습니다 |
| `max_connections` | 전체 값을 스레드 수로 나눠(올림) 스레드마다 적용합니다. 0이면 자동 기본값을 나눕니다 |
| 종료 | Ctrl-C(SIGINT)나 SIGTERM이면 모든 루프를 멈추고 스레드를 합친 뒤 `run`이 리턴합니다. 한 스레드에서 예외가 나도 모든 루프가 멈추고 그 예외가 `run`에서 다시 던져집니다 |
| `itda::sleep_for` | 스레드마다 현재 루프가 다르므로 그대로 동작합니다 |

연결이 고르게 나뉘는지는 커널의 해시에 달려서, 연결이 적으면 한 스레드에 몰릴 수 있습니다. 한 연결 안의 요청은 순서대로 한 스레드에서 처리됩니다.

스레드 수별 처리량과 다른 서버와의 비교는 [threads.md](../benchmarks/threads.md)에 있습니다.

## 낮은 수준: `http::serve`

루프를 직접 다루거나 같은 루프에 다른 작업(TCP 서버 등)을 함께 돌릴 때 씁니다. 핸들러는 요청을 받아 응답을 돌려주는 코루틴 함수입니다.

```cpp
itda::Async<itda::http::Response> handle(const itda::http::Request &request) {
    co_return itda::http::Response{.headers = {{"Content-Type", "text/plain"}}, .body = "hello\n"};
}

itda::EventLoop loop;
itda::TcpListener listener(loop, "127.0.0.1", 8080);
loop.spawn(itda::http::serve(loop, listener, handle));
loop.run();
```

`Handler`는 `std::function<Async<Response>(Request &&)>`이므로 `Request`를 값이나 `const Request &`로 받는 코루틴 함수, 람다, 함수 객체를 모두 쓸 수 있습니다. (`Task`를 돌려줘야 하므로 보통 함수는 `run`을 쓰는 편이 쉽습니다.) 서버는 연결마다 요청을 읽어 해석하고, 핸들러를 부르고, 돌려받은 응답을 보냅니다. 한 연결에서 요청 여러 개가 올 수 있고(keep-alive), 응답은 요청 순서대로 나갑니다. 이 절의 나머지(요청, 응답, 제한)는 `run`과 `serve`에 똑같이 적용됩니다.

## Request: 받은 요청

| 필드 | 타입 | 설명 |
|---|---|---|
| `method` | `std::string` | `"GET"`, `"POST"` 등. 대소문자 그대로 |
| `target` | `std::string` | 요청 대상 전체. 쿼리 문자열이 붙어 있습니다 (`/a?x=1`) |
| `minor_version` | `int` | HTTP/1.1이면 1, HTTP/1.0이면 0 |
| `headers` | `std::vector<Header>` | 받은 순서와 대소문자 그대로. `Header`는 `name`, `value` |
| `body` | `std::string` | 본문. `Content-Length`든 chunked든 이미 다 읽은 상태입니다 |
| `params` | `std::vector<Header>` | `Router`가 채운 경로 매개변수 |

값을 읽는 함수는 모두 **복사본(`std::string`)**을 돌려줘서 댕글링 걱정이 없습니다. 없으면 두 번째 인자(기본 빈 문자열)를 돌려줍니다.

| 함수 | 설명 |
|---|---|
| `header(name, 기본값 = "")` | 이름의 대소문자를 구분하지 않고 **첫 번째** 값 |
| `param(name, 기본값 = "")` | `Router` 경로 매개변수 (`/users/:id`의 `id`) |
| `query(name, 기본값 = "")` | 쿼리 문자열의 첫 `name=값`. **퍼센트 디코딩하고 `+`는 공백으로** 바꿉니다 |
| `has_header(name)`, `has_param(name)`, `has_query(name)` | 있는지 확인. `?flag`처럼 값이 없어도 있는 것으로 봅니다 |
| `path()` | 쿼리를 뺀 경로 (복사본) |
| `header_view(name)`, `path_view()` | **고급용**: 복사 없이 `string_view`를 돌려줌. 이 `Request`가 살아 있는 동안만 유효합니다 |

```cpp
auto page = request.query("page", "1");        // "/list?page=3&q=a%20b" -> "3"
auto type = request.header("content-type");    // 없으면 ""
```

- 핸들러 밖으로 가져가야 하는 값은 위의 `std::string` 함수로 읽으세요. `Request`를 값으로 받았다면 핸들러 안에서는 코루틴이 `co_await`로 멈춘 뒤에도 안전하게 쓸 수 있습니다.
- 본문이 JSON이면 `request.json()`이 `Json`을 돌려줍니다 ([9장](09-json.md)). 잘못된 JSON이면 서버가 400으로 응답합니다.
- `Request`를 값 대신 `const Request &`로 받아도 됩니다. 서버가 핸들러 작업이 끝날 때까지 요청을 들고 있으므로 `co_await` 뒤에도 안전하고, 이동조차 하지 않아 가장 가볍습니다. 다만 요청을 다른 곳(다른 작업이나 저장소)으로 넘길 계획이면 값으로 받아 소유하세요.
- 퍼센트 디코딩이 필요한 다른 문자열은 `http::url_decode(text, plus_as_space = false)`를 쓰세요. 잘못된 `%` 표기는 그대로 둡니다.

## Response: 보낼 응답

| 필드 | 기본값 | 설명 |
|---|---|---|
| `status` | 200 | **200–599만 허용합니다.** 그 밖(100번대 등)이면 500으로 바뀝니다 |
| `headers` | 비어 있음 | 추가할 헤더 |
| `body` | 빈 문자열 | 본문. 응답 전체를 메모리에 만들어 한 번에 보냅니다 |

```cpp
co_return Response{.status = 201, .headers = {{"Location", "/items/7"}}, .body = "created\n"};
```

서버가 알아서 하는 것:

| 항목 | 동작 |
|---|---|
| 상태 줄 | `HTTP/1.1 <코드> <사유구>`. 요청이 1.0이어도 응답은 1.1로 시작합니다 |
| `Content-Length` | 항상 서버가 붙입니다. 204와 304에서는 붙이지 않고 본문도 보내지 않습니다 |
| `Connection` | 서버가 `keep-alive` 또는 `close`로 붙입니다 |
| `HEAD` 요청 | 핸들러는 `GET`처럼 처리하고, 서버가 본문만 빼고 보냅니다. `Content-Length`는 본문 크기 그대로입니다 |
| `Expect: 100-continue` | 본문이 아직 안 왔으면 서버가 `100 Continue`를 먼저 보냅니다 |
| `Date`, `Server` | **붙이지 않습니다.** 필요하면 직접 헤더에 넣으세요 |

직접 넣을 수 **없는** 헤더: `Content-Length`, `Transfer-Encoding`, `Connection`. 헤더 이름이 토큰 문자가 아니거나, 값에 CR/LF 같은 제어 문자가 있어도 안 됩니다(응답 분할 공격 방지). 위반하면 응답을 500으로 바꾸고 연결을 닫습니다.

알려진 사유구: 200, 201, 204, 301, 302, 304, 400, 401, 403, 404, 405, 413, 431, 500, 501, 503, 505. 그 밖의 코드는 사유구가 `Unknown`으로 나갑니다(상태 코드는 정상).

## 응답 만들기: 헬퍼

```cpp
Response::text("hello\n");              // 200, text/plain; charset=utf-8
Response::html("<h1>hi</h1>", 201);     // 상태 코드는 두 번째 인자
Response::json(R"({"ok":true})");       // application/json. 문자열은 그대로 보냅니다
Response::json(Json{{"ok", true}});      // Json 값은 dump()해서 보냅니다 (9장)
Response::redirect("/login");           // 302 + Location (두 번째 인자로 301 등)
```

모두 `Response`를 돌려주는 정적 함수이고, 필드를 직접 채우는 `Response{...}` 방식도 그대로 됩니다.

## 스트리밍 응답: `Response::stream`

본문을 조각으로 나누어 보냅니다. 함수는 다음 조각(`std::optional<std::string>`)을 반환하고, `std::nullopt`를 반환하면 본문이 끝납니다. 앞 조각의 전송이 끝난 뒤에 다시 호출합니다.

```cpp
router.get("/count", [](Request) {
    return Response::stream("text/plain", [n = 0]() mutable -> std::optional<std::string> {
        if (n == 3) return std::nullopt;
        return std::to_string(++n) + "\n";
    });
});
```

조각을 만들 때 기다려야 하면 `itda::Async<std::optional<std::string>>`을 반환하는 코루틴을 사용합니다.

```cpp
return Response::stream("text/plain", [n = 0]() mutable -> itda::Async<std::optional<std::string>> {
    if (n == 5) co_return std::nullopt;
    co_await itda::sleep_for(std::chrono::milliseconds(200));
    co_return "tick " + std::to_string(++n) + "\n";
});
```

- HTTP/1.1에는 chunked로 보냅니다. HTTP/1.0에는 그대로 보내고 연결을 닫아 끝을 알립니다.
- 쓰기 제한(`Timeouts::write`)은 조각마다 적용합니다. 조각을 만드는 시간은 제한하지 않습니다.
- 함수가 예외를 던지면 마지막 조각 없이 연결을 닫습니다. 상태 코드는 이미 전송되어 바꿀 수 없습니다.
- 클라이언트가 연결을 끊은 것은 다음 조각을 보낼 때 알 수 있습니다.
- `HEAD` 요청에는 헤더만 보내고 함수를 호출하지 않습니다.
- 빈 문자열 조각은 건너뜁니다.
- itda의 HTTP 클라이언트는 응답 본문을 1 MiB까지만 받고, 본문을 다 받은 뒤에 반환합니다.

## 파일 서빙: `Router::files`, `Response::file`

```cpp
router.files("/static", "public");          // GET /static/app.css -> public/app.css
router.get("/download", [](Request) { return Response::file("data/report.pdf"); });
http::run(8080, router);
```

- 파일은 64 KiB씩 읽어 보냅니다. `Content-Length`를 설정하고, `Content-Type`은 확장자로 정합니다.
- `files`는 `GET`과 `HEAD`만 처리합니다. 폴더 요청에는 `index.html`을 보냅니다. 등록한 라우트가 파일보다 우선합니다.
- 접두사 자체(`/static`)는 404입니다. `/static/`을 사용합니다.
- 폴더 밖을 가리키는 경로(`..`, `%2e%2e`, 심볼릭 링크)는 404입니다. 등록할 때 폴더가 없으면 `std::invalid_argument`를 던집니다.
- **`Response::file`에는 요청에서 받은 값을 넣지 마십시오.** 경로를 검사하지 않습니다. 요청에 따라 파일을 고를 때는 `files`를 사용합니다.
- 파일 읽기는 이벤트 루프를 블로킹합니다. 느린 디스크나 네트워크 파일 시스템에서는 다른 연결이 지연됩니다.
- 캐시 헤더(`ETag`, `Last-Modified`), 부분 요청(`Range`), `sendfile`은 지원하지 않습니다.

예제: [examples/http_files.cpp](../../examples/http_files.cpp)

## 라우팅: `http::Router`

```cpp
http::Router router;
router.get("/", [](const Request &) { return Response::text("home\n"); })
    .get("/users/:id", [](const Request &r) { return Response::text("user " + std::string(*r.param("id")) + "\n"); })
    .post("/echo", [](const Request &r) { return Response{.body = r.body}; });
http::run(8081, router);
```

| 규칙 | 설명 |
|---|---|
| 등록 | `get`, `post`, `put`, `patch`, `del`. 핸들러 모양은 `run`과 같고(`f(request)`, `f(loop, request)`, `Response` 또는 `Async<Response>`), 체인으로 이어 씁니다 |
| 패턴 | 정확한 경로, 또는 `:name` 구간이 들어간 경로(`/users/:id`). `:name`은 비어 있지 않은 한 구간에만 맞고 `request.param("name")`으로 읽습니다 |
| 쿼리 | 경로 비교에서 제외됩니다. `request.query("이름")`으로 읽습니다 |
| 디코딩 | 경로 매개변수는 퍼센트 디코딩을 하지 않은 원문입니다 |
| 순서 | 먼저 등록한 경로가 먼저 맞습니다 (`/users/me`를 `/users/:id`보다 먼저 등록) |
| 405 | 경로는 맞지만 메서드가 없으면 `405`와 `Allow: GET, POST`처럼 가능한 메서드 목록 |
| 404 | 맞는 경로가 없으면 `404` |
| HEAD | `GET` 경로로 처리됩니다 (서버가 본문만 뺌) |
| 끝 슬래시 | `/a`와 `/a/`는 다른 경로입니다. `/users/`는 `:id`에 맞지 않아 404입니다 |
| 와일드카드 | 없습니다 |

`Router`는 요청을 복사하지 않고 그대로 핸들러에 넘깁니다(고정 경로는 문자열 비교만 하고, 경로 매개변수가 있는 패턴일 때만 경로를 구간으로 나눕니다). `Router`는 복사해서 `run`에 넘기므로, `run`을 부른 뒤에 경로를 더 등록해도 반영되지 않습니다. 낮은 수준 `serve`에는 `[&loop](const Request &r) { return router(loop, r); }`로 연결합니다. `router`가 서버보다 오래 살아야 합니다.

아래는 경로 매개변수, 본문 되돌리기, 대기, 제한 설정을 보여 주는 예제입니다 ([examples/http_router.cpp](../../examples/http_router.cpp)).

```cpp
#include <ieum/itda/http.hpp>
#include <chrono>

using namespace itda;
using http::Request, http::Response;

int main() {
    http::Router router;
    router.get("/", [](Request) { return Response::text("itda router example\n"); })
        .post("/echo", [](Request request) { return Response{.headers = {{"Content-Type", request.header("content-type", "application/octet-stream")}}, .body = std::move(request.body)}; })
        .get("/hello/:name", [](Request request) { return Response::text("hello, " + request.param("name") + "\n"); })
        .get("/search", [](Request request) { return Response::text("q=" + request.query("q", "(none)") + "\n"); })
        .get("/slow", [](Request) -> Async<Response> {
            co_await sleep_for(std::chrono::milliseconds(200));
            co_return Response::text("done after 200 ms\n");
        })
        .get("/headers", [](Request request) {
            std::string out;
            for (const auto &h : request.headers) out += h.name + ": " + h.value + "\n";
            return Response::text(out);
        });
    http::run({.port = 8081, .timeouts = {.idle = std::chrono::seconds(30), .header = std::chrono::seconds(5)}, .limits = {.max_connections = 10'000}}, router);
}
```

직접 확인한 결과입니다.

| 요청 | 결과 |
|---|---|
| `GET /` | 200, `itda router example` |
| `GET /hello/amy?x=1` | 200, `hello, amy` |
| `GET /search?q=a%20b%2Bc` | 200, `q=a b+c` (퍼센트 디코딩). `q`가 없으면 `q=(none)` |
| `DELETE /` | 405, `Allow: GET` |
| `POST /echo` (JSON) | 보낸 본문과 `Content-Type`을 그대로 돌려줌 |
| `POST /echo` (`Transfer-Encoding: chunked`) | 이어 붙인 본문을 돌려줌 |
| `GET /slow` | 0.2초 뒤 응답. 그동안 다른 요청은 계속 처리됨 |
| `GET /nope` | 404 |
| `HEAD /` | 200, 본문 없음 |

### 람다로 상태나 루프를 넘길 때

`run`과 `Router`는 핸들러를 서버가 도는 동안 보관하므로 일반 람다는 안전합니다. 다만 **코루틴 자체를 람다로 쓸 때**(`[&](...) -> Async<Response> { co_await ...; }`)는 캡처가 있으면 피하세요. 캡처는 코루틴 프레임이 아니라 람다 객체에 있어서 위험합니다. 캡처가 없는 코루틴 람다나, 일반 코루틴 함수를 부르는 얇은 람다가 안전합니다.

### 상태 넘기기: 뒤에 값을 적기

함수 뒤에 적은 값은 요청 다음의 인자로 전달됩니다. 람다와 캡처가 필요 없습니다.

```cpp
Response list_todos(Request, itda::State<App> app);
itda::Async<Response> add_todo(Request request, itda::State<App> app);

itda::State<App> app;                 // App 객체를 하나 만듭니다
router.get("/todos", list_todos, app)
      .post("/todos", add_todo, app);
http::run(8080, hello, app);          // run도 같습니다
```

- 값은 등록할 때 한 번 저장합니다. 값으로 받는 매개변수에는 요청마다 복사합니다. 여러 요청이 같은 데이터를 바꾸려면 `itda::State<T>`를 넘깁니다. 복사본은 모두 같은 객체를 가리키고, 멤버는 `app->todos`처럼 접근합니다. `std::shared_ptr`도 그대로 사용할 수 있습니다.
- 함수는 `handler(Request, 값...)` 형태여야 합니다. `EventLoop &`를 받는 형태와는 함께 쓸 수 없습니다.
- 코루틴은 값을 값 매개변수로 받으면 안전합니다.

### 오류 응답: `try`/`catch` 없이

| 코드 | 결과 |
|---|---|
| `throw http::Error(404, "no such todo");` | 404와 `{"error":"no such todo"}` |
| 잘못된 본문에 `request.json()` | 400 |
| `request.param_int("id")`가 정수가 아님 | 400 |
| `request.query_int("page", 1)`가 있는데 정수가 아님 (없으면 1) | 400 |

위의 경우에는 연결을 유지합니다. 그 밖의 예외는 500이고 연결을 닫습니다.

그 밖의 코드에서 실패를 값으로 받으려면 `itda::attempt`를 사용합니다. 예외가 나면 `std::nullopt`를 반환합니다(반환값이 없는 함수는 `false`). `co_await`는 안에서 쓸 수 없습니다.

```cpp
const auto number = itda::attempt([&] { return std::stod(text); });
if (!number) throw http::Error(400, "not a number");
```

요청을 쓰지 않는 함수는 인자를 생략합니다: `Response hello()`, `Response list_todos(itda::State<App> app)`.

### 블로킹 작업 넘기기: `itda::offload`

핸들러의 블로킹 호출은 모든 연결을 멈춥니다. `co_await itda::offload(pool, 작업)`은 작업을 [dure](../../../dure/README.md)의 스레드 풀에서 실행합니다. 이벤트 루프는 그동안 다른 연결을 처리합니다. `<ieum/itda/offload.hpp>`를 포함하고 `ieum::itda`, `ieum::dure`를 링크합니다. 전체 코드는 [offload.cpp](../../examples/offload.cpp)에 있습니다.

```cpp
itda::Async<Response> slow(Request, dure::Pool pool) {
    const auto text = co_await itda::offload(pool, [] { return read_slowly(); });
    co_return Response::text(text);
}

router.get("/slow", slow, dure::Pool(4));
```

- 작업은 필요한 데이터를 값으로 가져야 합니다. 이벤트 루프가 먼저 없어지면 코루틴의 지역 변수는 사라지고 작업은 계속 실행될 수 있습니다.
- 작업의 예외는 `offload`를 호출한 쪽에 다시 던집니다.
- 작업 취소와 타임아웃을 지원하지 않습니다.

## 본문 읽기

- `Content-Length`가 있으면 그 크기만큼, `Transfer-Encoding: chunked`면 chunk를 이어 붙여 `request.body`에 담아서 핸들러를 부릅니다. 핸들러는 둘을 구분할 필요가 없습니다.
- 본문은 최대 **1 MiB**(`http::max_body_size`)이고 넘으면 413으로 거절합니다. 헤더는 최대 **8 KiB**(`http::max_head_size`)입니다. 이 값은 상수라서 바꾸려면 헤더를 고쳐야 합니다.
- chunk 확장은 검사 후 무시하고, 트레일러는 검사 후 버립니다(핸들러에 전달되지 않습니다).
- 스트리밍 수신은 없습니다. 본문을 다 받은 뒤에 핸들러가 불립니다.

## 서버가 먼저 거절하는 요청

핸들러까지 오지 않고 서버가 바로 응답한 뒤 연결을 닫습니다.

| 상황 | 응답 |
|---|---|
| 요청 줄이 잘못됨, 헤더 이름 뒤 공백, 줄 접기, LF 단독, 제어 문자 | 400 |
| HTTP/1.1인데 `Host`가 없거나 둘 이상 | 400 |
| `Content-Length`가 숫자가 아니거나 중복 | 400 |
| `Transfer-Encoding`과 `Content-Length`를 함께 보냄, `Transfer-Encoding` 중복, HTTP/1.0에서 chunked | 400 |
| chunk 크기가 16진수가 아님, chunk 뒤에 CRLF가 없음 | 400 |
| 본문이 1 MiB 초과, chunk 크기 숫자 넘침 | 413 |
| 헤더가 8 KiB 초과, 트레일러가 8 KiB 초과 | 431 |
| `Transfer-Encoding`이 `chunked`가 아님 (`gzip` 등) | 501 |
| `HTTP/2.0` 등 지원하지 않는 버전 | 505 |

## 핸들러에서 오류가 나면

| 상황 | 서버의 동작 |
|---|---|
| 핸들러가 예외를 던짐 | 500을 보내고 연결을 닫습니다. 예외 내용은 출력하지 않습니다 |
| 응답이 규칙을 어김 (금지된 헤더, 상태 코드 범위 밖 등) | 500을 보내고 연결을 닫습니다 |
| 핸들러가 오래 걸림 | **제한이 없습니다.** 느린 핸들러는 그 연결만 붙잡고, 블로킹 호출은 모든 연결을 멈춥니다 |

예외를 직접 처리하고 싶다면 핸들러 안에서 `try`/`catch`로 원하는 응답을 만드세요.

## Timeouts: 느린 클라이언트 막기

마감이 지나면 응답 없이 연결을 닫습니다. 기본값은 모두 **절대 마감**이라 조금씩 보내도 늘어나지 않습니다.

| 항목 | 기본값 | 마감 기준 |
|---|---|---|
| `idle` | 60초 | 다음 요청의 첫 바이트를 기다리는 시간 |
| `header` | 10초 | 헤더 전체. 첫 바이트가 온 때부터 |
| `body` | 30초 | 본문 전체 |
| `write` | 30초 | 응답 전체 (`100 Continue`와 오류 응답도 각각) |

```cpp
const http::Timeouts timeouts{.idle = std::chrono::seconds(30), .header = std::chrono::seconds(5)};
loop.spawn(http::serve(loop, listener, handle, timeouts));
```

`run`에서는 `Options`에 넣습니다: `http::run({.port = 8080, .timeouts = timeouts}, handle)`.

지정하지 않은 항목은 기본값입니다. **핸들러 실행 시간에는 적용되지 않습니다.**

## Limits: 연결 수와 fd 고갈

| 항목 | 기본값 | 동작 |
|---|---|---|
| `max_connections` | 0 | 0이면 `RLIMIT_NOFILE`(`ulimit -n`) 소프트 한도에서 32를 뺀 값(한도가 64 이하면 32, 무제한이면 100,000) |
| `accept_backoff` | 50ms | fd나 메모리가 모자라 `accept`가 실패하면 이만큼 쉬고 다시 받음 |

```cpp
const http::Limits limits{.max_connections = 10'000};
loop.spawn(http::serve(loop, listener, handle, http::Timeouts{}, limits));
```

`run`에서는 `http::run({.limits = limits}, handle)`입니다.

- 동시 연결이 `max_connections`에 도달하면 새 연결에는 `503 Service Unavailable`과 `Retry-After: 1`을 보내고 닫습니다. 기존 연결이 닫혀 자리가 나면 다시 받습니다.
- `accept`가 fd 고갈(`EMFILE`, `ENFILE`)이나 메모리 부족으로 실패해도 서버는 죽지 않습니다. 쉬었다가 다시 시도하고, 쉬는 동안에는 fd가 필요 없는 `sleep_for`를 씁니다.
- `max_connections`는 `ulimit -n`보다 작아야 합니다. 핸들러가 파일을 열거나 다른 소켓을 쓰면 fd가 더 필요하기 때문입니다. 한도를 올리려면 `ulimit -n 65536`처럼 서버를 시작하기 전에 올리세요.

## 서버 안전 수칙

- 인터넷에 직접 노출하지 마세요. 핸들러 시간 제한이 없습니다. TLS는 [7. TLS](07-tls.md)의 `serve_tls`로 켤 수 있습니다. 리버스 프록시(nginx 등) 뒤에서 쓰세요.
- 핸들러에서 블로킹 호출(동기 DB, `sleep`, 큰 파일 읽기)을 하지 마세요. 모든 연결이 멈춥니다.
- `body`에 담은 응답은 전부 메모리에 만든 뒤 보냅니다. 큰 응답에는 `Response::stream`이나 `Response::file`을 사용합니다.

## 파서만 따로 쓰기

HTTP 해석 부분은 소켓과 분리되어 있어 다른 곳에서도 쓸 수 있습니다.

| 함수 | 설명 |
|---|---|
| `http::parse_head(text)` | 요청 줄과 헤더(끝의 빈 줄 포함)를 해석합니다. 실패하면 `Head::error`에 응답할 상태 코드가 들어 있고, 성공하면 0입니다 |
| `http::ChunkedDecoder` | 지금까지 읽은 바이트를 `feed(buffer, body)`로 넘기면 해석한 만큼 소비합니다. `need_more`, `done`, `error`를 돌려주고, 본문 뒤의 바이트는 `buffer`에 남습니다 |
