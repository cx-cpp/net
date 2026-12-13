# 6. API 레퍼런스

본 문서는 itda의 공개 API를 헤더별로 정리합니다. 공개 타입은 `ieum::itda`, HTTP 타입은 `ieum::itda::http`에 있습니다. `<ieum/itda.hpp>`는 TLS와 `offload`를 제외한 헤더를 모두 포함합니다.

## `<ieum/itda/task.hpp>`

| 이름 | 설명 |
|---|---|
| `Task<T = void>` | 지연 실행 코루틴. 이동만 가능, `[[nodiscard]]` |
| `Async<T = void>` | `Task<T>`의 별칭 |
| `co_await task` | 실행하고 결과를 반환합니다. 예외를 다시 던집니다. |
| `Task<T>::ready(value)` | 이미 끝난 작업. 코루틴 프레임을 할당하지 않습니다. |
| `Cancelled` | 취소된 핸들러의 대기가 던지는 예외. [작업 취소](04-http-server.md#작업-취소) |

## `<ieum/itda/state.hpp>`

| 이름 | 설명 |
|---|---|
| `State<T>` | `T` 객체 하나를 공유하는 핸들. 선언할 때 객체를 만들며 괄호 안의 인자는 `T`의 생성자에 넘깁니다. `->`, `*`로 접근합니다. |

## `<ieum/itda/attempt.hpp>`

| 이름 | 설명 |
|---|---|
| `attempt(work)` | `work()`의 결과를 `std::optional`로 반환합니다. `std::exception`이 발생하면 `std::nullopt`, 반환값이 없는 함수는 `bool` |

## `<ieum/itda/event_loop.hpp>`

| 이름 | 설명 |
|---|---|
| `Clock` | `std::chrono::steady_clock` |
| `Deadline`, `no_deadline` | `Clock::time_point`, 마감 없음 |
| `EventLoop` | 이벤트 루프. 복사할 수 없습니다. |
| `spawn(Async<>)` | 작업을 시작하고 루프가 소유합니다. |
| `run()`, `stop()` | 실행, 종료 요청 |
| `sleep_for(ms)` | 대기 |
| `readable(fd, 마감)`, `writable(fd, 마감)` | fd 대기. 준비되면 `true` |
| `forget(fd)` | fd 감시 해제 |
| `wake_at(마감, handle)`, `cancel_wake(timer)` | 취소할 수 있는 타이머 |
| `remote()` | 어느 스레드에서든 `call(함수)`로 루프에 작업을 넘기는 핸들 |
| `resume_later(handle)` | 다음 poll 뒤에 코루틴을 이어 실행합니다. |
| `suspend_until(start)` | `start(done)`을 호출하고 멈춥니다. `done()`을 한 번 호출하면 원래 루프에서 이어 실행합니다. |
| `EventLoop::current()` | 현재 스레드의 루프 |
| `itda::sleep_for(ms)` | 현재 루프에서 대기 |
| `itda::block_on(task)` | 새 루프에서 실행하고 결과를 반환합니다. |

## `<ieum/itda/offload.hpp>` (dure 필요)

| 이름 | 설명 |
|---|---|
| `offload(pool, work)` | `work`를 스레드 풀에서 실행하고 결과를 `co_await`로 받습니다. |

## `<ieum/itda/tcp.hpp>`

| 이름 | 설명 |
|---|---|
| `TcpListener(loop, host, port, backlog = 1024, reuse_port = false)` | IPv4, IPv6 서버 소켓 |
| `Async<TcpStream> accept()` | 연결 수락 |
| `port()` | 열린 포트 |
| `TcpStream` | 연결된 소켓. 이동만 가능 |
| `Async<std::size_t> read_some(span<std::byte>, Deadline)` | 읽은 바이트 수. 0은 상대가 닫음 |
| `Async<> write_all(span<const std::byte>, Deadline)` | 전부 전송 |
| `Async<> write_all(std::string, Deadline)` | 문자열 전부 전송 |
| `send_now(span<const std::byte>)` | 대기 없이 한 번 전송 |
| `hold(bool)` | `true`면 곧 더 보낼 것이므로 덜 찬 패킷을 잠시 붙잡아 합칩니다. 응답을 여러 번에 나눠 쓸 때 사용합니다. |
| `loop()`, `fd()` | 소속 루프, 소켓 번호. TLS처럼 직접 입출력하는 계층용 |
| `shutdown_send()` | 쓰기만 닫습니다. 상대는 끝을 읽고, 읽기는 계속할 수 있습니다. |
| `close()` | 닫기 |
| `park()`, `resume(loop)` | 유휴 연결을 루프에서 떼었다가 다시 붙입니다. 루프가 끝난 뒤에도 보관할 때 씁니다. |
| `Async<TcpStream> connect(host, port, Deadline)` | 접속. `EventLoop &`를 첫 인자로 받는 형태도 있습니다. |

## `<ieum/itda/http.hpp>`

### 요청과 응답

| 이름 | 설명 |
|---|---|
| `Header { name, value }` | 헤더 한 줄 |
| `Request` | `method`, `target`, `body`, `major_version`, `minor_version`, `headers`, `params`, `client_name` |
| `Body` | 조각으로 받는 요청 본문. `Async<std::optional<std::string>> next()` |
| `Request`의 함수 | `header`, `param`, `param_int`, `query`, `query_int`, `json`, `has_header`, `has_param`, `has_query`, `form`, `has_form`, `cookie`, `has_cookie`, `multipart`, `path`, `header_view`, `path_view` |
| `Response` | `status`, `headers`, `body`, `header(name)`, `set_cookie(cookie)` |
| `Cookie`, `Part` | [쿠키](12-service.md#쿠키), [업로드](12-service.md#파일-업로드-multipartform-data) |
| `Multipart(request, body)` | `next`, `read`. [업로드](12-service.md#파일-업로드-multipartform-data) |
| `Response`의 정적 함수 | `text`, `html`, `json`, `redirect`, `file`, `stream` |
| `Error(status, message)` | 핸들러에서 던지면 해당 상태로 응답합니다. |
| `BadRequest` | 400 |

### 서버

| 이름 | 설명 |
|---|---|
| `Router` | `get`, `post`, `put`, `patch`, `del`, `route`, `websocket`, `allow_origin`, `subprotocol`, `files`, `use`(경로를 정하는 형태 포함) |
| `Next`, `Middleware`, `cors(options)`, `CorsOptions` | [미들웨어](12-service.md#미들웨어) |
| `Gate rate_limit(RateLimit)` | [요청 수 제한](12-service.md#요청-수-제한) |
| `Sessions(SessionOptions)` | `start`, `get`, `set`, `end`, `size`. [세션](12-service.md#세션) |
| `Task<bool> shutdown(timeout)` | 이 루프의 서버를 [마무리합니다](12-service.md#종료). |
| `WebSocket` | `receive`, `binary`, `protocol`, `send`, `send_binary`, `post`, `post_binary`, `close`, `is_open`, `close_code`. [10장](10-websocket.md) |
| `connect_websocket(url, options)` | `ws://`, `wss://`에 연결해 `WebSocket`을 돌려줍니다. [10장](10-websocket.md#클라이언트) |
| `Group` | `add`, `remove`, `post`, `post_binary`, `members`, `size`. 모든 함수는 스레드에 안전합니다. |
| `run(port, handler, args...)` | 서버 실행. SIGINT, SIGTERM에서 반환합니다. |
| `run(options, handler, args...)` | 설정을 지정해 실행 |
| `Async<> serve(loop, listener, handler, timeouts, limits, monitor)` | 지정한 루프에서 연결을 처리합니다. |
| `Handler` | `std::function<Task<Response>(Request &&)>` |
| `Options` | `host`, `port`, `threads`, `timeouts`, `limits`, `certificate`, `private_key`, `ktls`, `ocsp_response`, `shutdown_timeout`, `reload_certificate_on_sighup`, `monitor` |
| `Monitor`, `LogEntry`, `access_log(fd)`, `Metrics` | `log`, `metrics`. [접근 로그와 메트릭](12-service.md#접근-로그와-메트릭) |
| `Timeouts` | `idle`, `header`, `body`, `body_rate_window`, `write`, `handshake`, `handler`, `ping` |
| `Limits` | `max_connections`, `accept_backoff`, `max_body`, `max_streamed_body`, `min_body_rate`, `max_message_size`, `max_send_queue`, `http2`, `min_compress_size` |
| `max_head_size`, `max_body_size` | 8 KiB, 1 MiB |

### 클라이언트

| 이름 | 설명 |
|---|---|
| `Async<Response> get(url, options)` | `GET` |
| `Async<Response> post(url, body, options)` | `POST` |
| `Async<Response> fetch(method, url, body, options)` | 지정한 메서드 |
| `ClientOptions` | `timeout`, `headers`, `ca_file`, `certificate`, `private_key`, `crl_file`, `require_ocsp`, `unix_socket`, `max_redirects`, `max_response_body`, `protocols`, `http2` |
| `Client(options)` | 연결을 재사용하는 클라이언트. `get`, `post`, `fetch`, [`with(이름, 값)`](08-http-client.md#요청마다-다른-헤더). [8장](08-http-client.md#연결-재사용-httpclient) |

### 해석기

| 이름 | 설명 |
|---|---|
| `Head parse_head(text, max_length = max_body_size)` | `error`, `request`, `content_length`, `chunked`, `keep_alive` |
| `ChunkedDecoder` | `ChunkedDecoder(max_size = max_body_size)`, `feed(buffer, body)`, `error()` |
| `url_decode(text, plus_as_space = false)` | 퍼센트 디코딩 |

## `<ieum/itda/tls.hpp>` (`ITDA_TLS=ON`)

| 이름 | 설명 |
|---|---|
| `TlsContext(certificate_chain_pem, private_key_pem)` | 서버 설정. 인자는 파일 경로입니다. |
| `TlsContext::reload()` | 인증서, 키, CA, CRL, OCSP 파일을 다시 읽습니다. |
| `TlsStream::reuse_session(key)`, `resumed()` | 클라이언트의 TLS 세션 재사용 |
| `hash_password(password)`, `verify_password(password, stored)` | `<ieum/itda/password.hpp>`. [비밀번호](12-service.md#비밀번호) |
| `TlsContext(TlsContext::client, ca_file = "", certificate = "", private_key = "")` | 클라이언트 설정 |
| `add_certificate(name, certificate_chain_pem, private_key_pem)` | 서버 설정에 SNI 이름별 인증서를 추가합니다. |
| `require_client_certificate(ca_file)` | 클라이언트 인증서를 요구합니다. 핸들러는 `Request::client_name`으로 CN을 읽습니다. |
| `request_client_certificate(ca_file)` | 인증서가 없어도 받고, 있으면 검증합니다. |
| `staple_ocsp(file)`, `require_ocsp_staple()` | OCSP 응답을 함께 보냅니다(서버) / 요구합니다(클라이언트). [7장](07-tls.md#ocsp-stapling) |
| `add_revocation_list(crl_file)` | 폐기 목록(CRL)을 추가합니다. [7장](07-tls.md#인증서-폐기-목록-crl) |
| `native()` | OpenSSL `SSL_CTX` |
| `TlsStream(TcpStream, TlsContext &)` | 서버 쪽 연결 |
| `offer_http2()`, `negotiated_http2()`, `shutdown_send()` | ALPN으로 `h2` 협상, 쓰기 종료 |
| `TlsStream(TcpStream, TlsContext &, server_name)` | 클라이언트 쪽 연결 |
| `handshake`, `read_some`, `write_all`, `close` | `TlsStream`의 함수 |
| `client_name()`, `hold(bool)`, `fd()` | 서버 쪽에서 검증한 클라이언트 인증서의 CN, `TcpStream::hold`와 같음, 소켓 번호 |
| `Async<> http::serve_tls(loop, listener, context, handler, timeouts, limits)` | HTTPS 서버 |

이 헤더를 포함하면 HTTP 클라이언트가 `https://`를 지원합니다.

## `<ieum/itda/compress.hpp>` (`ITDA_ZLIB=ON`)

함수는 없습니다. 포함하면 [HTTP 서버의 응답 압축](04-http-server.md#응답-압축), [HTTP 클라이언트](08-http-client.md)의 gzip·deflate 해제, [WebSocket](10-websocket.md#압축)의 permessage-deflate가 켜집니다.

## `<ieum/itda/json.hpp>`

[9장](09-json.md)에 있습니다.
