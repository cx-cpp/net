# 4. HTTP 서버

itda의 HTTP 서버는 경로에 등록한 함수를 요청마다 호출합니다. 이 함수를 핸들러(handler)라고 합니다. 서버는 HTTP/2, HTTP/1.1, HTTP/1.0을 지원합니다. keep-alive(연결 하나로 여러 요청 처리)와 pipelining(응답을 기다리지 않고 보낸 요청 처리)을 지원합니다.

요청 해석, 응답 전송, 제한 시간 관리는 서버가 수행합니다. 핸들러는 `Request`를 받아 `Response`를 반환하는 부분만 담당합니다. 헤더는 `<ieum/itda/http.hpp>`입니다.

## 최소 예제

```cpp
#include <ieum/itda/http.hpp>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;
using itda::Json;
using http::Request, http::Response;

struct App {
    Json todos = Json::array();
};

Response hello() { return Response::text("hello\n"); }
Response list_todos(itda::State<App> app) { return Response::json(app->todos); }

Response add_todo(Request request, itda::State<App> app) {
    app->todos.push_back(request.json());
    return Response::json(app->todos, 201);
}

int main() {
    itda::State<App> app;

    http::Router router;
    router.get("/", hello)
          .get("/todos", list_todos, app)
          .post("/todos", add_todo, app);
    http::run(8080, router);
}
```

## 핸들러

핸들러는 요청을 받아 응답을 반환하는 함수입니다.

| 형태 | 용도 |
|---|---|
| `Response f()` | 요청을 사용하지 않습니다. |
| `Response f(Request)` | 요청을 사용합니다. |
| `itda::Async<Response> f(Request)` | `co_await`를 사용합니다. |
| `... f(Request, 값...)` 또는 `... f(값...)` | 등록할 때 지정한 값을 받습니다. |
| `... f(itda::EventLoop &, Request)` | 이벤트 루프를 사용합니다. |
| `itda::Async<Response> f(Request, http::Body)` | [본문을 조각으로 받습니다](#스트리밍-요청-본문). |

`Request`는 값 또는 `const Request &`로 받을 수 있습니다.

기다리는 작업이 있으면 `Async<Response>`를 반환합니다.

```cpp
itda::Async<Response> slow(Request) {
    co_await itda::sleep_for(std::chrono::milliseconds(200));
    co_return Response::text("done\n");
}
```

## 값 전달과 상태

`router.get(경로, 함수, 값...)`과 `http::run(포트, 함수, 값...)`은 함수 뒤의 값을 저장해 두고 요청 다음의 인자로 전달합니다.

- 값으로 받는 인자는 요청마다 복사합니다.
- 여러 요청이 같은 객체를 사용하려면 `itda::State<T>`를 전달합니다.
- `State<T>`는 선언할 때 `T` 객체 하나를 만듭니다. 복사본은 모두 같은 객체를 가리킵니다. 멤버는 `->`로 접근합니다.
- 생성자에 값이 필요하면 `itda::State<Db> db("board.db");`처럼 선언합니다(`v0.3.0`에는 없습니다).
- 추가 값을 받는 함수는 `EventLoop &` 인자를 받을 수 없습니다.
- 핸들러를 람다로 작성할 때, `co_await`를 사용하는 람다는 캡처를 사용하면 안 됩니다. 캡처는 코루틴에 복사되지 않습니다.

## 라우터

| 함수 | 설명 |
|---|---|
| `get`, `post`, `put`, `patch`, `del` | 메서드별로 경로를 등록합니다. 이어서 호출할 수 있습니다. |
| `route(메서드, 경로, 핸들러)` | `OPTIONS`처럼 위에 없는 메서드를 등록합니다. 메서드는 대문자로 적습니다. `HEAD`는 따로 등록하지 않으면 `GET` 경로가 처리합니다. CORS를 켠 경우 사전 요청(preflight)은 `cors`가 먼저 답합니다. |
| `websocket(경로, 함수)` | [WebSocket](10-websocket.md) 핸들러를 등록합니다. |
| `files(접두사, 폴더)` | 폴더의 파일을 제공합니다. |
| `use(함수)` | 모든 요청 앞에서 실행할 [미들웨어](12-service.md#미들웨어)를 등록합니다. |
| `use(경로, 함수)` | [그 경로와 아래 경로](12-service.md#경로를-정해서-적용)에만 적용합니다. |

| 규칙 | 설명 |
|---|---|
| 경로 매개변수 | `/users/:id`의 `:id`는 비어 있지 않은 구간 하나에 일치합니다. 퍼센트 디코딩하지 않습니다. |
| 순서 | 먼저 등록한 경로가 우선합니다. `/users/me`는 `/users/:id`보다 먼저 등록합니다. |
| 쿼리 | 경로 비교에서 제외합니다. |
| 끝 슬래시 | `/a`와 `/a/`는 다른 경로입니다. |
| 404, 405 | 일치하는 경로가 없으면 404, 메서드만 다르면 405와 `Allow` 헤더를 보냅니다. |
| HEAD | `GET` 경로로 처리하고 본문을 보내지 않습니다. |
| 와일드카드 | `/files/*path`는 [나머지 경로 전부](12-service.md#와일드카드-경로)를 받습니다. 다른 경로보다 나중에 비교합니다. |

`run`은 라우터를 복사합니다. `run`을 호출한 뒤에 등록한 경로는 반영되지 않습니다.

## Request

| 필드 | 설명 |
|---|---|
| `method` | `"GET"`, `"POST"` 등 |
| `target` | 쿼리를 포함한 요청 대상 |
| `major_version` | HTTP/2면 2, 그 외에는 1 |
| `minor_version` | HTTP/1.1이면 1, HTTP/2면 0 |
| `client_name` | 검증한 클라이언트 인증서의 CN. [mTLS](07-tls.md#클라이언트-인증서-mtls)를 쓰지 않으면 빈 문자열 |
| `headers` | 받은 순서대로의 헤더 |
| `remote_address` | 상대의 IP 주소. [클라이언트 주소](12-service.md#클라이언트-주소) |
| `body` | 전체 본문. chunked 요청은 이어 붙인 결과입니다. [`http::Body`](#스트리밍-요청-본문)를 받는 핸들러에서는 비어 있습니다. |

| 함수 | 반환 |
|---|---|
| `header(이름, 기본값)` | 첫 번째 헤더 값. 이름의 대소문자를 구분하지 않습니다. |
| `param(이름, 기본값)` | 경로 매개변수 |
| `param_int(이름)` | 경로 매개변수의 정수 값. 정수가 아니면 400 |
| `query(이름, 기본값)` | 퍼센트 디코딩한 쿼리 값. `+`는 공백으로 바꿉니다. |
| `query_int(이름, 기본값)` | 쿼리의 정수 값. 없으면 기본값, 정수가 아니면 400 |
| `form(이름, 기본값)` | HTML 폼 본문(`application/x-www-form-urlencoded`)의 값. 쿼리처럼 디코딩합니다. 폼 본문이 아니면 기본값 |
| `json()` | 본문을 해석한 [`Json`](09-json.md). 잘못된 본문이면 400 |
| `cookie(이름, 기본값)` | [쿠키](12-service.md#쿠키) 값 |
| `multipart()` | [`multipart/form-data`](12-service.md#파일-업로드-multipartform-data) 본문의 파트 |
| `has_header`, `has_param`, `has_query`, `has_form`, `has_cookie` | 존재 여부 |
| `path()` | 쿼리를 제외한 경로 |

문자열을 반환하는 함수는 복사본을 반환합니다. `header_view`, `path_view`는 `string_view`를 반환하며 `Request`가 살아 있는 동안만 유효합니다.

## Response

| 필드 | 기본값 | 설명 |
|---|---|---|
| `status` | 200 | 200–599 |
| `headers` | 없음 | 추가할 헤더 |
| `body` | 빈 문자열 | 본문 |

| 함수 | 응답 |
|---|---|
| `Response::text(문자열, 상태)` | `text/plain; charset=utf-8` |
| `Response::html(문자열, 상태)` | `text/html` |
| `Response::json(값, 상태)` | `application/json`. `Json` 값 또는 문자열 |
| `Response::redirect(위치, 상태)` | `Location` 헤더. 상태의 기본값은 302 |
| `Response::file(경로)` | 파일 내용 |
| `Response::stream(타입, 함수)` | 조각 단위 본문 |

쿠키는 `response.set_cookie(...)`로 [추가합니다](12-service.md#쿠키).

서버는 `Content-Length`와 `Connection`을 설정합니다. `Date`와 `Server`는 설정하지 않습니다. 핸들러가 `Content-Length`, `Transfer-Encoding`, `Connection`을 설정하거나 헤더에 제어 문자를 넣으면 500으로 바꾸고 연결을 닫습니다.

## 스트리밍 응답

스트리밍 응답은 본문 전체를 만들기 전에 조각 단위로 전송하는 방식입니다. HTTP/1.1에서는 chunked 전송(조각마다 크기를 표시하는 방식)을 사용합니다. `Response::stream`은 함수가 반환하는 조각을 순서대로 보냅니다. `std::nullopt`를 반환하면 본문이 끝납니다.

```cpp
Response count() {
    return Response::stream("text/plain", [n = 0]() mutable -> std::optional<std::string> {
        if (n == 3) return std::nullopt;
        return std::to_string(++n) + "\n";
    });
}
```

- 조각을 만들 때 대기하려면 함수가 `itda::Async<std::optional<std::string>>`을 반환합니다.
- HTTP/1.1에는 chunked로 보냅니다. HTTP/1.0에는 연결을 닫아 끝을 알립니다.
- 앞 조각을 보낸 뒤에 함수를 다시 호출합니다. 빈 문자열 조각은 건너뜁니다.
- 함수가 예외를 던지면 마지막 조각 없이 연결을 닫습니다.
- `HEAD` 요청에는 함수를 호출하지 않습니다.

## 응답 압축

[압축 모듈](01-install.md)(`ITDA_ZLIB=ON`)을 링크하고 `<ieum/itda/compress.hpp>`를 포함하면, gzip을 받겠다고 한 클라이언트에게 응답을 압축해서 보냅니다. 핸들러 코드는 바꾸지 않습니다. HTTP/1.1과 HTTP/2에 적용합니다.

```cpp
#include <ieum/itda/compress.hpp>   // 파일 하나에서 포함하면 됩니다
```

다음을 모두 만족하는 응답을 압축합니다.

| 조건 | 내용 |
|---|---|
| 요청 | `Accept-Encoding`에 `gzip`이나 `*`가 있고 `q=0`이 아님. HTTP/1.1 이상 |
| 종류 | `text/*`, `application/json`, `application/javascript`, `application/xml`, `application/wasm`, `+json`, `+xml` |
| 크기 | `Limits::min_compress_size`(기본 1 KiB) 이상. 길이를 모르는 스트리밍 응답은 항상 |
| 상태 | 204, 206, 304가 아님 |
| 헤더 | `Content-Encoding`, `Content-Range`, `Cache-Control: no-transform`이 없음 |

- 압축 대상 응답에는 `Vary: Accept-Encoding`을 붙입니다.
- 압축 수준은 1입니다. 시간이 가장 적게 들고, 크기는 수준 6보다 조금 큽니다.
- `ETag`는 약한 태그(`W/"..."`)로 바꿉니다. `If-None-Match`에는 그대로 쓸 수 있습니다.
- 스트리밍 응답은 조각마다 바로 내보냅니다. 파일은 chunked로 보내며 `sendfile`을 사용하지 않습니다.
- `Range` 요청(206)은 압축하지 않습니다.
- 64 KiB 이상의 본문은 보조 스레드(최대 4개)에서 압축합니다. 그동안 루프는 다른 요청을 처리합니다. 그보다 작은 본문과 스트리밍 응답은 루프 스레드에서 압축합니다. 압축용 스레드는 `hash_password`, `verify_password`의 스레드와 따로 있습니다.
- 비밀 값(세션 토큰 등)과 요청에서 받은 내용이 한 응답에 함께 들어가면, 압축된 크기로 비밀이 드러날 수 있습니다(BREACH). 그런 응답에는 `Cache-Control: no-transform`을 붙이세요. 전부 끄려면 `min_compress_size`를 0으로 하세요.

## 스트리밍 요청 본문

핸들러에 `http::Body` 인자가 있으면 서버는 헤더를 받은 직후 핸들러를 호출합니다. 핸들러는 본문을 도착하는 대로 조각 단위로 읽습니다. 큰 업로드를 메모리에 모두 담지 않을 때 사용합니다. 인자가 없는 핸들러는 본문을 전부 받은 뒤에 호출합니다.

```cpp
itda::Async<Response> upload(Request request, http::Body body) {
    std::size_t size = 0;
    while (auto piece = co_await body.next()) size += piece->size();   // piece는 std::string
    co_return Response::text("received " + std::to_string(size) + " bytes\n");
}

router.post("/upload", upload);
```

- `next()`는 조각을 `std::optional<std::string>`으로 반환하고, 본문이 끝나면 `std::nullopt`를 반환합니다. 조각의 크기는 정해져 있지 않으며 빈 조각은 없습니다.
- `Content-Length` 본문과 chunked 본문, HTTP와 HTTPS에서 동작합니다.
- 등록할 때 지정한 값은 `Body` 다음의 인자로 받습니다: `router.post("/upload", save, dir)`는 `save(request, body, dir)`을 호출합니다.
- `Body`는 값 또는 `http::Body &&`로 받습니다. 이동만 가능합니다.
- 본문은 핸들러가 반환하기 전까지만 읽을 수 있습니다. 반환한 뒤에 `next()`를 호출하면 `std::logic_error`를 던집니다. 따라서 `Response::stream`의 함수에서는 읽을 수 없습니다.
- `next()`는 한 번에 하나만 호출할 수 있습니다. 앞 호출이 대기 중일 때 호출하면 `std::logic_error`를 던집니다.
- 따로 띄운 작업이 읽는 중에 핸들러가 반환하면, 서버는 그 읽기가 끝난 뒤(최대 `Timeouts::body`)에 응답을 보냅니다.
- `Router`나 `http::run`에 등록해야 조각으로 받습니다. `Router`를 다른 함수로 감싸면 본문을 전부(최대 `Limits::max_body`) 받은 뒤 한 조각으로 전달합니다.

### 크기와 시간 제한

- 본문은 최대 `Limits::max_streamed_body`(기본 100 MiB)입니다. 넘으면 413을 보냅니다. `Content-Length`가 이미 넘으면 핸들러를 호출하지 않습니다.
- `Timeouts::body`(30초)는 `next()` 한 번마다 적용합니다.
- 최소 전송 속도는 `Limits::min_body_rate`(기본 초당 1 KiB)입니다. `next()`가 데이터를 기다린 시간만 셉니다. 클라이언트는 `Timeouts::body_rate_window`(10초)만큼 기다리게 할 수 있고, 보낸 바이트만큼 그 여유를 되돌려 받습니다. 여유를 다 쓰면 `Timeouts::body`와 같이 처리합니다. 핸들러가 읽지 않고 처리하는 시간은 세지 않습니다. 0을 지정하면 속도를 검사하지 않습니다.
- `Timeouts::handler`는 적용하지 않습니다. 업로드가 끝난 뒤에 핸들러가 오래 멈춰도 제한이 없습니다.

### 본문을 끝까지 받지 못한 경우

`next()`는 `std::nullopt` 대신 예외를 던지므로, 반복문 뒤의 코드는 본문을 모두 받은 경우에만 실행됩니다.

| 상황 | 예외 | 응답 |
|---|---|---|
| 클라이언트가 연결을 끊음, 시간 초과, 최소 속도 미달 | `std::system_error` | 없이 연결을 닫음 |
| 본문 크기 초과 | `http::Error` (413) | 413 |
| 잘못된 chunk | `http::Error` (400, 431) | 해당 상태 |

받던 파일을 지우는 등의 정리가 필요하면 예외를 잡거나 소멸자를 사용하세요. 예외를 잡아도 연결은 닫습니다. 본문 오류(413, 400, 431)에서 핸들러가 400 이상의 응답을 반환하면 그 응답을, 그 밖에는 해당 오류 상태를 보냅니다.

### 본문을 다 읽지 않은 경우

인증 실패처럼 본문을 다 읽지 않고 응답해도 됩니다. 서버는 응답을 보낸 뒤 연결을 닫으므로 남은 본문을 다음 요청으로 해석하지 않습니다. 클라이언트가 응답을 받을 수 있도록 닫기 전에 최대 `Timeouts::body` 동안 남은 본문을 읽어서 버립니다. `Expect: 100-continue` 요청에는 처음 `next()`를 호출할 때 `100 Continue`를 보냅니다.

## 파일 서빙

```cpp
router.files("/static", "public");   // GET /static/app.css -> public/app.css
router.files("/assets", "dist", "public, max-age=31536000");   // 세 번째 인자는 Cache-Control
```

- `GET`과 `HEAD`를 처리합니다. 폴더 요청에는 `index.html`을 보냅니다.
- 등록한 라우트가 파일보다 우선합니다.
- 접두사만 요청하면(`/static`) 404입니다.
- 폴더 밖을 가리키는 경로(`..`, 심볼릭 링크 포함)는 404입니다.
- 폴더가 없으면 등록할 때 `std::invalid_argument`를 던집니다.
- `Response::file`은 경로를 검사하지 않습니다. 요청에서 받은 값을 전달하면 안 됩니다.

### 캐시 검증과 부분 요청

`router.files`는 파일의 크기와 수정 시각으로 `ETag`를 만들고 `Last-Modified`, `Accept-Ranges`와 함께 보냅니다. 핸들러에서 `Response::file`로 보내는 응답에는 적용하지 않습니다.

| 요청 | 응답 |
|---|---|
| `If-None-Match`에 현재 `ETag`나 `*` | 304, 본문 없음 |
| `If-Modified-Since`가 수정 시각 이후 (`If-None-Match`가 없을 때) | 304, 본문 없음 |
| `Range: bytes=0-99`, `bytes=100-`, `bytes=-100` | 206과 `Content-Range` |
| 파일 크기를 벗어난 범위 | 416 |
| 범위 여러 개 (최대 16개) | 206, `multipart/byteranges` |
| 잘못된 형식, 범위의 합이 파일보다 큼 | 200, 전체 파일 |

- `Range`는 `GET`에만 적용합니다. `If-Range`가 현재 `ETag`나 `Last-Modified`와 다르면 전체를 보냅니다.
- `Cache-Control`은 `files`의 세 번째 인자로 지정한 값을 파일과 304 응답에 보냅니다. 지정하지 않으면 보내지 않습니다.

예제: [http_files.cpp](../../examples/http_files.cpp)

## 블로킹 작업 넘기기: `itda::offload`

블로킹 호출은 이벤트 루프를 멈춥니다. `co_await itda::offload(pool, 작업)`은 작업을 [dure](../../../dure/README.md)의 스레드 풀에서 실행합니다. `<ieum/itda/offload.hpp>`를 포함하고 `ieum::itda`, `ieum::dure`를 링크합니다.

```cpp
std::string read_slowly();

itda::Async<Response> slow(Request, ieum::dure::Pool pool) {
    const auto text = co_await itda::offload(pool, [] { return read_slowly(); });
    co_return Response::text(text);
}

router.get("/slow", slow, ieum::dure::Pool(4));
```

- 작업은 사용하는 데이터를 값으로 가져야 합니다.
- 작업의 예외는 `offload`를 호출한 곳에 다시 던집니다.
- 작업 취소와 타임아웃을 지원하지 않습니다.

예제: [offload.cpp](../../examples/offload.cpp)

## 서버 설정

```cpp
http::run({.host = "0.0.0.0", .port = 8080, .threads = 4}, router);
```

| 필드 | 기본값 | 설명 |
|---|---|---|
| `host` | `"127.0.0.1"` | `"0.0.0.0"`(IPv4) 또는 `"::"`(IPv4와 IPv6)는 다른 컴퓨터의 접속을 허용합니다. |
| `port` | 8080 | |
| `threads` | 1 | 이벤트 루프를 실행할 스레드 수 |
| `timeouts` | 아래 표 | |
| `limits` | 아래 표 | |
| `certificate`, `private_key` | 없음 | PEM 파일 경로. 지정하면 [HTTPS](11-http2.md#https) |
| `shutdown_timeout` | 10초 | [종료](12-service.md#종료)할 때 처리 중인 요청을 기다리는 시간 |
| `reload_certificate_on_sighup` | `false` | SIGHUP에 [인증서를 다시 읽습니다](12-service.md#인증서-교체). |

`http::run`은 SIGINT 또는 SIGTERM을 받으면 처리 중인 요청을 [마친 뒤](12-service.md#종료) 반환합니다. 한 프로세스에서 `run` 하나만 실행할 수 있습니다.

## 멀티스레드

`threads`가 2 이상이면 스레드마다 이벤트 루프, 리스너, 핸들러 복사본을 둡니다. 연결 하나는 한 스레드에서 처리합니다. 커널이 `SO_REUSEPORT`로 연결을 나누므로 연결이 적으면 고르게 나뉘지 않을 수 있습니다.

`State`, `shared_ptr`, 전역 변수처럼 스레드가 함께 쓰는 데이터는 `std::mutex`나 `std::atomic`으로 보호해야 합니다.

처리량은 [멀티스레드 비교](../benchmarks/threads.md)에 있습니다.

## Timeouts

`handler`를 제외한 항목은 마감이 지나면 응답 없이 연결을 닫습니다. 마감은 데이터를 받아도 늘어나지 않습니다.

| 필드 | 기본값 | 대상 |
|---|---|---|
| `idle` | 60초 | 다음 요청의 첫 바이트 대기 |
| `header` | 10초 | 헤더 전체 |
| `body` | 30초 | 본문 전체. [스트리밍 요청 본문](#스트리밍-요청-본문)은 `next()`마다 |
| `body_rate_window` | 10초 | `http::Body`만. 최소 속도보다 느린 본문이 기다리게 할 수 있는 시간 |
| `write` | 30초 | 응답 전체. 스트리밍은 조각마다 |
| `handshake` | 10초 | TLS 핸드셰이크 |
| `ping` | 30초 | [WebSocket](10-websocket.md#제한과-시간) 연결 확인 |
| `handler` | 30초 | 핸들러 실행. 0은 제한 없음. `http::Body`를 받는 핸들러에는 적용하지 않음 |

### 핸들러 실행 시간 제한

```cpp
using namespace std::chrono_literals;
http::run({.port = 8080, .timeouts = {.handler = 10s}}, router);
```

시간이 넘으면 503과 `{"error":"handler timed out"}`을 보내고 연결을 닫은 뒤, 표준 오류에 메서드와 경로를 한 줄 남깁니다.

```text
itda: handler timed out: GET /report
```

- 503을 보낸 뒤 핸들러를 [취소](#작업-취소)합니다. 반환값과 예외는 버립니다.
- 끝날 때까지 그 연결은 `max_connections`에 포함됩니다.
- `co_await`에서 멈춘 핸들러에만 적용합니다. 일반 함수와, `co_await` 없이 계산하거나 블로킹하는 구간은 중간에 끊지 못합니다.
- 스트리밍 응답은 핸들러가 `Response`를 반환할 때까지만 제한합니다.

### 작업 취소

핸들러가 시간 제한을 넘기거나, HTTP/2 클라이언트가 요청을 취소하거나 연결을 닫으면 핸들러를 취소합니다. 핸들러가 기다리던 itda 작업은 `itda::Cancelled`를 던지고, 그 뒤의 대기도 모두 같은 예외를 던집니다.

```cpp
itda::Async<Response> report(Request) {
    try {
        co_await itda::sleep_for(std::chrono::seconds(60));
    } catch (const itda::Cancelled &) {
        // 정리할 것이 있으면 여기서 합니다
        throw;
    }
    co_return Response::text("done");
}
```

- 취소되는 대기: `sleep_for`, 소켓 읽기와 쓰기, `connect`, `http::get` 같은 클라이언트 호출, `readable`, `writable`. 핸들러가 `co_await`하는 `Async` 함수 안의 대기도 포함합니다.
- `offload`는 스레드의 작업을 멈추지 못합니다. 작업이 끝난 뒤에 예외를 던집니다.
- 취소 중에도 끝내야 하는 작업은 `itda::EventLoop::current().spawn(...)`으로 따로 띄우세요. 띄운 작업은 취소하지 않습니다.
- HTTP/1.1에서 클라이언트가 먼저 연결을 끊은 것은 핸들러가 반환할 때까지 알지 못합니다. 이 경우는 시간 제한으로 취소합니다.
- WebSocket 핸들러는 취소하지 않습니다.

## Limits

| 필드 | 기본값 | 설명 |
|---|---|---|
| `max_connections` | 0 | 동시 연결 수. 0은 `ulimit -n`을 기준으로 정합니다. 초과한 연결에는 503을 보냅니다. `threads`가 2 이상이면 스레드 수로 나눠 스레드마다 적용합니다. |
| `accept_backoff` | 50ms | fd나 메모리가 부족할 때 `accept`를 쉬는 시간 |
| `max_body` | 1 MiB | 전부 받는 본문(`request.body`)의 최대 크기 |
| `max_streamed_body` | 100 MiB | `http::Body`로 받는 본문의 최대 크기 |
| `min_body_rate` | 1024 | `http::Body`로 받는 본문의 최소 속도(초당 바이트). 0은 검사하지 않음 |
| `max_message_size` | 1 MiB | 받는 WebSocket 메시지의 최대 크기 |
| `max_send_queue` | 4 MiB | WebSocket 전송 대기열의 최대 크기 |
| `http2` | `true` | [HTTP/2](11-http2.md) 사용 |
| `min_compress_size` | 1024 | [압축 모듈](#응답-압축)이 있을 때 압축할 응답의 최소 크기. 0은 압축하지 않음 |

헤더는 최대 8 KiB입니다.

## 오류 응답

| 상황 | 응답 | 연결 |
|---|---|---|
| `throw http::Error(404, "no such todo");` | 404와 `{"error":"no such todo"}` | 유지 |
| `request.json()`, `param_int`, `query_int`의 해석 실패 | 400 | 유지 |
| 그 밖의 예외 | 500 | 닫음 |

500을 보낼 때는 원인을 표준 오류에 한 줄 남깁니다. 쿼리는 적지 않고, 예외 메시지의 줄바꿈 같은 제어 문자는 공백으로 바꿉니다. 예외 메시지가 그대로 남으므로 비밀 값을 넣지 마세요.

```text
itda: 500 GET /report: database is closed
```

예외를 값으로 받으려면 `itda::attempt`를 사용합니다. `std::exception`이 발생하면 `std::nullopt`를 반환합니다. 반환값이 없는 함수는 `false`를 반환합니다. 함수 안에서 `co_await`는 사용할 수 없습니다.

```cpp
const auto number = itda::attempt([&] { return std::stod(text); });
if (!number) throw http::Error(400, "not a number");
```

서버가 거절하는 요청은 다음과 같습니다. 응답 후 연결을 닫습니다. `http::Body`를 받는 핸들러에서는 본문 오류를 읽는 도중에 알 수 있습니다.

| 상황 | 응답 |
|---|---|
| 잘못된 요청 줄이나 헤더, `Host` 누락 또는 중복 | 400 |
| 잘못된 `Content-Length`, `Transfer-Encoding`과 `Content-Length` 동시 사용, 잘못된 chunk | 400 |
| 본문이 `max_body` 초과 (`http::Body`는 `max_streamed_body` 초과) | 413 |
| 헤더 또는 트레일러가 8 KiB 초과 | 431 |
| chunked가 아닌 `Transfer-Encoding` | 501 |
| 지원하지 않는 HTTP 버전 | 505 |

## 루프를 직접 사용하기: `http::serve`

같은 루프에서 다른 작업을 함께 실행할 때 사용합니다. 핸들러는 `itda::Async<Response>`를 반환해야 합니다.

```cpp
#include <ieum/itda/http.hpp>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;
using http::Request, http::Response;

itda::Async<Response> handle(Request) { co_return Response::text("hello\n"); }

int main() {
    itda::EventLoop loop;
    itda::TcpListener listener(loop, "127.0.0.1", 8080);
    loop.spawn(http::serve(loop, listener, handle));
    loop.run();
}
```

## 요청 해석기

해석기는 소켓 없이 사용할 수 있습니다.

| 이름 | 설명 |
|---|---|
| `http::parse_head(문자열)` | 요청 줄과 헤더를 해석합니다. 실패하면 `Head::error`에 상태 코드가 들어갑니다. |
| `http::ChunkedDecoder` | chunked 본문을 나누어 해석합니다. `feed(buffer, body)`는 `need_more`, `done`, `error`를 반환합니다. |

## 제한 사항

- [핸들러 실행 시간 제한](#핸들러-실행-시간-제한)은 `co_await` 없이 계산하거나 블로킹하는 핸들러를 멈추지 못합니다. 인터넷에 직접 노출하지 말고 리버스 프록시 뒤에서 실행하세요.
- 응답을 보내는 동안에는 요청 본문을 읽을 수 없습니다.
- 파일의 내용은 페이지 캐시에 있으면 바로, 없으면 별도 스레드에서 읽습니다. 파일 열기와 경로 확인은 루프에서 합니다.
- `http::run`으로 HTTPS를 실행하려면 인증서와 키를 지정하고 TLS 모듈을 포함하세요. 루프를 직접 다루려면 [`serve_tls`](07-tls.md)를 사용합니다.
