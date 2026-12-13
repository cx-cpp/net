#include "client_internal.hpp"
#include "encoding_internal.hpp"
#include "http2_tunnel_internal.hpp"
#include "websocket_internal.hpp"
#include <random>

namespace ieum::itda::http {

namespace {

// The stream that ws_session drives; the connection is closed when the session ends and destroys it.
struct ClientStream {
    std::unique_ptr<detail::Connection> connection;
    Task<std::size_t> read_some(std::span<std::byte> buffer, Deadline deadline) { return connection->read_some(buffer, deadline); }
    Task<> write_all(std::span<const std::byte> data, Deadline deadline) { return connection->write_all(data, deadline); }
    void shutdown_send() noexcept { connection->shutdown_send(); }
    void close() noexcept {}
};

Task<Response> until_closed(detail::WsState &state) {
    while (state.open()) co_await state.closing.wait();
    co_return Response{};
}

Task<> client_session(std::unique_ptr<detail::Connection> connection, std::shared_ptr<detail::WsState> state, std::string buffer) {
    ClientStream stream{std::move(connection)};
    co_await detail::ws_session(stream, state, std::move(buffer), Timeouts{}, until_closed(*state));
}

// Held by the copies of the caller's WebSocket: when the last one goes, the connection is closed.
struct Handle {
    std::shared_ptr<detail::WsState> state;
    ~Handle() {
        if (state->on_owner_thread()) state->finish(1000);
        else state->remote.call([state = state] { state->finish(1000); });
    }
};

// The server's choice of subprotocol and extension has to be among what was offered.
void accept_choices(const Response &response, const ClientOptions &options, detail::WsState &state) {
    state.protocol = detail::trim(response.header("sec-websocket-protocol"));
    if (!state.protocol.empty() && std::ranges::find(options.protocols, state.protocol) == options.protocols.end()) detail::malformed("unrequested WebSocket subprotocol");
    const std::string header = response.header("sec-websocket-extensions");
    std::string_view extension = header;
    if (extension.empty()) return;
    if (!detail::codec() || extension.find(',') != std::string_view::npos) detail::malformed("unrequested WebSocket extension");
    bool own_context = false; // without it the server's messages would depend on each other
    for (bool first = true; ; first = false) {
        const auto end = extension.find(';');
        const std::string_view item = detail::trim(extension.substr(0, end)), name = detail::trim(item.substr(0, item.find('=')));
        if (first ? item != "permessage-deflate" : name != "server_no_context_takeover" && name != "client_no_context_takeover" && name != "server_max_window_bits")
            detail::malformed("unrequested WebSocket extension");
        own_context = own_context || name == "server_no_context_takeover";
        if (end == std::string_view::npos) break;
        extension.remove_prefix(end + 1);
    }
    if (!own_context) detail::malformed("unrequested WebSocket extension");
    state.deflate = true;
}

[[noreturn]] void refused(int status) { throw std::runtime_error("itda: WebSocket handshake refused: HTTP " + std::to_string(status)); }

// The handshake is done: the connection is run by a task of its own, and the caller gets a handle to it.
WebSocket start_session(std::unique_ptr<detail::Connection> connection, std::shared_ptr<detail::WsState> state, std::string buffer) {
    auto handle = std::make_shared<Handle>(state);
    EventLoop::current().spawn(client_session(std::move(connection), state, std::move(buffer)));
    return WebSocket(std::shared_ptr<detail::WsState>(std::move(handle), state.get()));
}

std::shared_ptr<detail::WsState> client_state(const detail::Connection &connection, const ClientOptions &options) {
    std::shared_ptr<detail::WsState> state(new detail::WsState{EventLoop::current(), connection.fd(), options.max_response_body, Limits{}.max_send_queue});
    state->client = true;
    return state;
}

constexpr const char *deflate_offer = "permessage-deflate; client_no_context_takeover; server_no_context_takeover";

} // namespace

Task<WebSocket> connect_websocket(std::string url, ClientOptions options) {
    if (!url.starts_with("ws://") && !url.starts_with("wss://")) throw std::invalid_argument("itda: URL must start with ws:// or wss://");
    const detail::Url target = detail::parse_url("http" + url.substr(2)); // ws is http, wss is https
    detail::check_request("GET", options);
    for (const auto &h : options.headers)
        if (detail::iequals(h.name, "upgrade") || detail::iequals(h.name.substr(0, 14), "sec-websocket-")) throw std::invalid_argument("itda: the client sets the " + h.name + " header itself");
    std::string offered;
    for (const auto &name : options.protocols) {
        if (!detail::is_token(name)) throw std::invalid_argument("itda: bad subprotocol name");
        offered += (offered.empty() ? "" : ", ") + name;
    }

    const Deadline deadline = Clock::now() + options.timeout;
    if (options.http2) {
        auto connection = co_await detail::open_connection(target, options, deadline);
        if (!target.tls || connection->negotiated_http2()) {
            std::vector<Header> headers{{"sec-websocket-version", "13"}};
            if (!offered.empty()) headers.push_back({"sec-websocket-protocol", offered});
            if (detail::codec()) headers.push_back({"sec-websocket-extensions", deflate_offer});
            for (Header h : options.headers) {
                for (char &c : h.name) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                if (h.name != "keep-alive" && h.name != "proxy-connection" && h.name != "te") headers.push_back(std::move(h)); // not in HTTP/2
            }
            auto tunnel = co_await detail::open_tunnel(std::move(connection), target, std::move(headers), deadline);
            if (tunnel.stream) {
                if (tunnel.response.status != 200) refused(tunnel.response.status);
                const auto state = client_state(*tunnel.stream, options);
                accept_choices(tunnel.response, options, *state);
                co_return start_session(std::move(tunnel.stream), state, {});
            }
        }
        options.http2 = false; // the server has no WebSockets over HTTP/2: once more over HTTP/1.1
    }

    std::random_device random;
    std::array<std::uint32_t, 4> words{random(), random(), random(), random()};
    const std::string key = detail::base64(std::span(reinterpret_cast<const unsigned char *>(words.data()), sizeof words));
    std::string request = "GET " + target.target + " HTTP/1.1\r\nHost: " + target.authority +
                          "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " + key + "\r\n";
    if (!offered.empty()) request += "Sec-WebSocket-Protocol: " + offered + "\r\n";
    if (detail::codec()) request += std::string("Sec-WebSocket-Extensions: ") + deflate_offer + "\r\n";
    for (const auto &h : options.headers) request += h.name + ": " + h.value + "\r\n";
    request += "\r\n";

    auto connection = co_await detail::open_connection(target, options, deadline);
    co_await connection->write_all(std::as_bytes(std::span(request)), deadline);
    std::string buffer; // what follows the head is the first frames
    std::size_t end;
    while ((end = buffer.find("\r\n\r\n")) == std::string::npos) {
        if (buffer.size() > max_head_size) detail::malformed("head too large");
        if (!co_await detail::fill(*connection, buffer, deadline)) throw std::runtime_error("itda: connection closed before the response head");
    }
    const Response response = detail::parse_response_head(std::string_view(buffer).substr(0, end + 4));
    buffer.erase(0, end + 4);

    if (response.status != 101) refused(response.status);
    if (!detail::iequals(detail::trim(response.header("upgrade")), "websocket") || detail::trim(response.header("sec-websocket-accept")) != detail::websocket_accept(key))
        detail::malformed("bad WebSocket handshake");
    const auto state = client_state(*connection, options);
    accept_choices(response, options, *state);
    co_return start_session(std::move(connection), state, std::move(buffer));
}

} // namespace ieum::itda::http
