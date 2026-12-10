# 6. API 레퍼런스

모두 `namespace ieum::itda`(HTTP는 `ieum::itda::http`)에 있습니다. 짧게 쓰려면 `namespace itda = ieum::itda;`로 별칭을 만드세요(문서의 예제는 이 별칭을 쓴다고 보면 됩니다). `#include <ieum/itda.hpp>`는 task, event_loop, tcp, http를 한 번에 가져옵니다(TLS 제외). 동작 설명은 각 장을 참고하세요.

## `ieum/itda/task.hpp`

| 항목 | 설명 |
|---|---|
| `Task<T = void>` | 지연 실행 코루틴 타입. 이동만 가능하고 `[[nodiscard]]` |
| `Async<T = void>` | `Task<T>`의 별칭. 이 문서와 예제는 `Async`를 씁니다. |
| `co_await task` | 시작하고 끝날 때까지 기다린 뒤 `T`를 돌려줌. 예외는 다시 던져짐 |
| `Async<T>::ready(value)` | 이미 끝난 작업. 코루틴 프레임을 할당하지 않음 (`T`가 `void`가 아닐 때) |

## `ieum/itda/state.hpp`

| 이름 | 설명 |
|---|---|
| `State<T>` | 선언하면 `T` 객체를 하나 만듭니다. 복사본은 모두 같은 객체를 가리킵니다. 멤버는 `->`로 접근합니다. `T`는 기본 생성할 수 있어야 합니다. `http.hpp`가 포함합니다. |

## `ieum/itda/event_loop.hpp`

| 항목 | 설명 |
|---|---|
| `Clock` | `std::chrono::steady_clock` |
| `Deadline` | `Clock::time_point` |
| `no_deadline` | 마감 없음 (`Deadline::max()`) |
| `EventLoop()` | 생성. 실패하면 `std::system_error`. 복사 불가 |
| `spawn(Async<> task)` | 작업을 즉시 첫 대기 지점까지 실행하고 루프가 소유 |
| `run()` | 이벤트 처리. `stop()` 호출 또는 대기 중인 일이 없으면 반환. 다시 호출 가능 |
| `stop()` | 종료 요청. **다른 스레드와 시그널 핸들러에서 호출 가능한 유일한 함수** |
| `sleep_for(std::chrono::milliseconds)` | `co_await`용. fd 없이 대기 |
| `suspend_until(start)` | `start(done)`을 호출하고 멈춥니다. 어느 스레드에서든 `done()`을 정확히 한 번 호출하면 원래 루프에서 이어 실행합니다. 스레드 풀 연결은 아래 `offload` |
| `readable(int fd, Deadline = no_deadline)` | `co_await`하면 읽기 준비 시 `true`, 마감이 지나면 `false` |
| `writable(int fd, Deadline = no_deadline)` | 쓰기 준비 시 `true`, 마감이 지나면 `false` |
| `forget(int fd)` | 직접 관리하는 fd를 닫기 전에 감시 해제 |
| `static EventLoop &current()` | 이 스레드에서 도는(또는 `spawn` 중인) 루프. 없으면 `std::logic_error` |
| `itda::sleep_for(std::chrono::milliseconds)` | 현재 루프에서 `co_await`용 대기 |
| `T itda::block_on(Async<T>)` | 새 루프에서 작업이 끝날 때까지 돌리고 결과를 돌려줌. 예외는 다시 던짐 |

## `ieum/itda/offload.hpp` (dure 필요)

| 이름 | 설명 |
|---|---|
| `co_await offload(pool, work)` | `work`를 [dure](../../../dure/README.md) 풀에서 실행하고 결과를 받습니다. `work`의 예외는 다시 던집니다. |

## `ieum/itda/tcp.hpp`

| 항목 | 설명 |
|---|---|
| `TcpListener(EventLoop&, const std::string &host, std::uint16_t port, int backlog = 1024)` | IPv4 서버 소켓. 포트 0은 빈 포트 선택. 복사 불가 |
| `Async<TcpStream> accept()` | 연결 하나를 받음 |
| `TcpListener(..., int backlog = 1024, bool reuse_port = false)` | `reuse_port`가 참이면 여러 리스너가 같은 포트를 나눠 받음 (`SO_REUSEPORT`) |
| `std::uint16_t port() const` | 실제로 열린 포트 |
| `TcpStream` | 연결된 논블로킹 소켓. 이동만 가능, 소멸 시 닫음 |
| `Async<std::size_t> read_some(std::span<std::byte>, Deadline = no_deadline)` | 읽은 바이트 수. 0은 상대가 닫음. 마감이 지나면 `std::system_error(timed_out)` |
| `Async<> write_all(std::span<const std::byte>, Deadline = no_deadline)` | 전부 보냄. 마감이 지나면 `std::system_error(timed_out)` |
| `void send_now(std::span<const std::byte>) noexcept` | 기다리지 않고 한 번 보냄. 오류 무시 |
| `void close() noexcept` | 닫기. 여러 번 호출해도 안전 |
| `Async<TcpStream> connect(std::string host, std::uint16_t port, Deadline = no_deadline)` | 현재 루프에서 IPv4로 접속. 이름 조회는 루프를 막음. 루프를 지정하는 `connect(EventLoop&, ...)`도 있음 |

## `ieum/itda/http.hpp`

| 항목 | 설명 |
|---|---|
| `max_head_size` | 8 KiB. 요청 줄과 헤더의 최대 크기 |
| `max_body_size` | 1 MiB. 요청 본문의 최대 크기 |
| `Header { std::string name, value; }` | 헤더 한 줄 |
| `Request` | `method`, `target`, `body`, `minor_version`, `headers`, `params`. `header(name, 기본값)`, `param(name, 기본값)`, `query(name, 기본값)`는 `std::string`을 돌려줌. `has_header`, `has_param`, `has_query`, `path()`. 고급용 `header_view(name)`, `path_view()` |
| `Response` | `status`(기본 200), `headers`, `body`. `header(name, 기본값)`. `stream(타입, 함수)`, `file(경로)`([4장](04-http-server.md)). 정적 헬퍼 `text(body, status=200)`, `html(body, status=200)`, `json(body, status=200)`, `redirect(location, status=302)` |
| `Router::files(접두사, 폴더)` | 폴더의 파일을 `GET`, `HEAD`로 서빙. 폴더 밖 경로는 404 |
| `router.get(경로, 함수, 값...)`, `run(포트, 함수, 값...)` | 값을 저장해 두고 `함수(request, 값...)`으로 호출 ([4장](04-http-server.md)) |
| `Error(상태, 메시지)`, `BadRequest` | 핸들러에서 던지면 해당 상태, 400. `Request::param_int`, `query_int`, `itda::attempt`는 [4장](04-http-server.md) |
| `Router` | `get`, `post`, `put`, `patch`, `del`(`pattern`, 핸들러)로 경로를 등록(체인 가능). 객체 자체를 `run`에 넘기거나 `router(std::move(request))`로 호출. 패턴이 `/`로 시작하지 않으면 `std::invalid_argument` |
| `Handler` | `std::function<Async<Response>(Request &&)>`. 핸들러는 `Request`를 값이나 `const Request &`로 받아도 됨 |
| `url_decode(text, plus_as_space = false)` | `%XX` 디코딩. 잘못된 표기는 그대로 둠 |
| `Timeouts` | `idle` 60초, `header` 10초, `body` 30초, `write` 30초, `handshake` 10초 (TLS 전용). 모두 `std::chrono::milliseconds` |
| `Options::threads` | 1보다 크면 스레드마다 루프와 리스너와 핸들러 복사본을 둠 ([4장](04-http-server.md#여러-스레드로-threads)) |
| `Limits` | `max_connections`(0 = 자동), `accept_backoff`(50ms) |
| `Options` | `host`("127.0.0.1"), `port`(8080), `timeouts`, `limits` |
| `void run(const Options&, F handler)`, `void run(std::uint16_t port, F handler)` | 루프와 리스너를 만들어 서버를 띄우고 SIGINT/SIGTERM에서 멈춰 리턴. `F`는 `Response`나 `Async<Response>`를 돌려주는 `f(Request)`, `f(const Request &)`, `f(loop, request)` |
| `ClientOptions` | `timeout`(30초, 접속 포함 전체), `headers`, `ca_file`(https 전용) |
| `Async<Response> fetch(method, url, body = {}, ClientOptions = {})`, `get(url, opts)`, `post(url, body, opts)` | http:// 클라이언트 ([8장](08-http-client.md)) |
| `Async<> serve(EventLoop&, TcpListener&, Handler, Timeouts = {}, Limits = {})` | 연결을 받아 요청마다 핸들러를 호출. `spawn`해서 쓰며 루프가 멈출 때까지 돎 |
| `Head parse_head(std::string_view)` | 요청 줄과 헤더 해석. `Head`는 `error`, `request`, `content_length`, `chunked`, `keep_alive` |
| `ChunkedDecoder` | chunked 본문 증분 해석기. `feed(buffer, body)`는 `Status::need_more`, `done`, `error`를 돌려주고 `error()`는 응답할 상태 코드 |

## `ieum/itda/tls.hpp` (`-DITDA_TLS=ON`)

| 항목 | 설명 |
|---|---|
| `TlsContext(const std::string &certificate_chain_pem, const std::string &private_key_pem)` | 서버 TLS 설정 (최소 TLS 1.2). 인자는 PEM **파일 경로**. 실패하면 `std::runtime_error`. 복사 불가 |
| `ssl_ctx_st *native() const` | OpenSSL `SSL_CTX` 핸들 |
| `TlsStream(TcpStream, TlsContext &)` | 서버 쪽 TLS 연결. 이동·복사 불가 |
| `Async<> handshake(Deadline = no_deadline)` | 핸드셰이크. 실패나 마감 시 `std::system_error` |
| `Async<std::size_t> read_some(std::span<std::byte>, Deadline = no_deadline)` | 읽은 바이트 수. 0은 상대가 닫음 |
| `Async<> write_all(std::span<const std::byte>, Deadline = no_deadline)` | 전부 보냄 |
| `Async<> http::serve_tls(EventLoop&, TcpListener&, TlsContext&, Handler, Timeouts = {}, Limits = {})` | `serve`와 같되 모든 연결이 TLS. `Timeouts::handshake`가 핸드셰이크를 제한 |

## `ieum/itda/json.hpp`

| 항목 | 설명 |
|---|---|
| `Json` | JSON 값 (null, bool, int64, double, string, array, object). 값 의미, 복사는 깊은 복사 |
| `Json{{"k", v}, ...}`, `Json::array({...})`, `Json::object()` | 만들기 |
| `Json::parse(text)` | 해석. 잘못되면 `std::invalid_argument` |
| `dump(indent = -1)` | 문자열로. 음수면 한 줄 |
| `as_bool/as_int/as_double/as_string(기본값)` | 타입이 다르면 기본값 (던지지 않음) |
| `type()`, `is_*()`, `size()`, `contains(key)` | 조회 |
| `operator[](key)`, `operator[](index)` | const는 없으면 null, 쓰기는 만들어 가며 접근 |
| `push_back(item)`, `items()`, `members()` | 배열 추가, 순회 |

## `ieum/itda/tls.hpp` (클라이언트 쪽 추가분)

| 항목 | 설명 |
|---|---|
| `TlsContext(TlsContext::client, ca_file = "")` | 클라이언트용. 서버 인증서와 이름을 검증. `ca_file`이 비면 시스템 저장소 |
| `TlsStream(TcpStream, TlsContext &, const std::string &server_name)` | 클라이언트 쪽 연결. SNI를 보내고 인증서를 이 이름(또는 주소)으로 검증 |
| 이 헤더를 포함 | `http::get`, `post`, `fetch`가 `https://`를 열게 됨 |

## 던지는 예외 요약

| 예외 | 언제 |
|---|---|
| `std::system_error` | 운영체제 호출 실패, 타임아웃(`std::errc::timed_out`) |
| `std::invalid_argument` | `TcpListener`에 IPv4 주소가 아닌 값 |
| `std::logic_error` | 같은 fd의 같은 방향을 동시에 둘 기다림 |
| `Task`를 통해 전달되는 예외 | `co_await`한 쪽으로 그대로 전달 |
