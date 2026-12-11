#include "websocket_internal.hpp"
#include "http_internal.hpp"
#include <algorithm>
#include <bit>
#include <stdexcept>
#include <sys/socket.h>

namespace ieum::itda::http {

namespace {
bool valid_utf8(std::string_view s) noexcept {
    for (std::size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) { ++i; continue; }
        const std::size_t n = c >= 0xc2 && c <= 0xdf ? 2 : c >= 0xe0 && c <= 0xef ? 3 : c >= 0xf0 && c <= 0xf4 ? 4 : 0;
        if (n == 0 || s.size() - i < n) return false;
        for (std::size_t k = 1; k < n; ++k) if ((static_cast<unsigned char>(s[i + k]) & 0xc0) != 0x80) return false;
        const auto second = static_cast<unsigned char>(s[i + 1]);
        if ((c == 0xe0 && second < 0xa0) || (c == 0xed && second > 0x9f) || (c == 0xf0 && second < 0x90) || (c == 0xf4 && second > 0x8f)) return false; // overlong, surrogate, too large
        i += n;
    }
    return true;
}

bool sendable(int code) noexcept { return (code >= 1000 && code <= 1003) || (code >= 1007 && code <= 1014) || (code >= 3000 && code <= 4999); }

std::array<unsigned char, 20> sha1(std::string data) {
    std::array<std::uint32_t, 5> h{0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    const std::uint64_t bits = data.size() * 8;
    data += '\x80';
    while (data.size() % 64 != 56) data += '\0';
    for (int i = 7; i >= 0; --i) data += static_cast<char>(bits >> (8 * i));
    for (std::size_t block = 0; block < data.size(); block += 64) {
        std::array<std::uint32_t, 80> w{};
        for (std::size_t i = 0; i < 64; ++i) w[i / 4] = w[i / 4] << 8 | static_cast<unsigned char>(data[block + i]);
        for (std::size_t i = 16; i < 80; ++i) w[i] = std::rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        auto [a, b, c, d, e] = h;
        for (std::size_t i = 0; i < 80; ++i) {
            const std::uint32_t f = i < 20 ? (b & c) | (~b & d) : i < 40 ? b ^ c ^ d : i < 60 ? (b & c) | (b & d) | (c & d) : b ^ c ^ d;
            const std::uint32_t k = i < 20 ? 0x5A827999 : i < 40 ? 0x6ED9EBA1 : i < 60 ? 0x8F1BBCDC : 0xCA62C1D6;
            const std::uint32_t next = std::rotl(a, 5) + f + e + k + w[i];
            e = d; d = c; c = std::rotl(b, 30); b = a; a = next;
        }
        h = {h[0] + a, h[1] + b, h[2] + c, h[3] + d, h[4] + e};
    }
    std::array<unsigned char, 20> out{};
    for (std::size_t i = 0; i < 20; ++i) out[i] = static_cast<unsigned char>(h[i / 4] >> (24 - 8 * (i % 4)));
    return out;
}

std::string base64(std::span<const unsigned char> data) {
    static constexpr char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t i = 0; i < data.size(); i += 3) {
        const std::size_t n = std::min<std::size_t>(3, data.size() - i);
        std::uint32_t group = 0;
        for (std::size_t k = 0; k < 3; ++k) group = group << 8 | (k < n ? data[i + k] : 0u);
        for (std::size_t k = 0; k < 4; ++k) out += k <= n ? digits[group >> (18 - 6 * k) & 63] : '=';
    }
    return out;
}

Task<bool> send_message(std::shared_ptr<detail::WsState> state, int opcode, std::string data) {
    if (!state->enqueue(opcode, data)) co_return false;
    const auto mark = state->queued;
    while (state->written < mark && !state->dead) co_await state->sent.wait();
    co_return state->written >= mark;
}

Task<std::optional<std::string>> receive_message(std::shared_ptr<detail::WsState> state) {
    state->check_thread();
    if (state->receiving) throw std::logic_error("itda: WebSocket::receive() called while another call is waiting");
    state->receiving = true;
    while (state->inbox.empty() && state->open()) co_await state->incoming.wait();
    state->receiving = false;
    if (state->inbox.empty()) co_return std::nullopt;
    auto message = std::move(state->inbox.front());
    state->inbox.pop_front();
    state->inbox_size -= message.data.size() + 64;
    state->binary = message.binary;
    state->room.notify(state->loop);
    co_return std::move(message.data);
}
} // namespace

namespace detail {

std::string websocket_accept(std::string_view key) {
    const auto digest = sha1(std::string(key) + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    return base64(digest);
}

void WsState::check_thread() const {
    if (std::this_thread::get_id() != owner) throw std::logic_error("itda: a WebSocket can only be used on the thread of its connection");
}

void WsState::push(int opcode, std::string_view payload) {
    const std::size_t before = out.size(), n = payload.size();
    out += static_cast<char>(0x80 | opcode);
    if (n < 126) out += static_cast<char>(n);
    else {
        const int bytes = n <= 0xffff ? 2 : 8;
        out += static_cast<char>(bytes == 2 ? 126 : 127);
        for (int i = bytes - 1; i >= 0; --i) out += static_cast<char>(static_cast<std::uint64_t>(n) >> (8 * i));
    }
    out += payload;
    queued += out.size() - before;
    outgoing.notify(loop);
}

bool WsState::enqueue(int opcode, std::string_view data) {
    check_thread();
    if (!open()) return false;
    const std::uint64_t waiting = queued - written;
    if (waiting > 0 && waiting + data.size() > max_queue) { fail(); return false; } // one large message on its own is fine
    push(opcode, data);
    return true;
}

void WsState::close(int status, std::string_view reason) {
    if (!open()) return;
    std::string payload;
    if (status != 1005) {
        payload = {static_cast<char>(status >> 8), static_cast<char>(status)};
        payload += reason;
    }
    push(ws_close, payload);
    close_sent = true;
    if (!code) code = status;
    notify_all();
}

void WsState::finish(int status) {
    discard = true;
    inbox.clear();
    inbox_size = 0;
    close(status);
    room.notify(loop);
}

void WsState::fail() noexcept {
    if (dead) return;
    dead = true;
    if (!code) code = 1006;
    if (fd >= 0) ::shutdown(fd, SHUT_RDWR); // wakes a pending read or write
    notify_all();
}

void WsState::notify_all() noexcept {
    incoming.notify(loop);
    room.notify(loop);
    outgoing.notify(loop);
    sent.notify(loop);
}

std::optional<Frame> parse_frame(std::string &buffer, std::size_t max_message) {
    if (buffer.size() < 2) return std::nullopt;
    const auto first = static_cast<unsigned char>(buffer[0]), second = static_cast<unsigned char>(buffer[1]);
    Frame frame{.fin = (first & 0x80) != 0, .opcode = first & 0x0f};
    std::uint64_t length = second & 0x7f;
    const bool control = frame.opcode >= 8;
    const bool known = frame.opcode <= ws_binary || (control && frame.opcode <= ws_pong);
    if ((first & 0x70) || !known || !(second & 0x80) || (control && (!frame.fin || length > 125))) { frame.status = 1002; return frame; }
    std::size_t at = 2;
    if (length >= 126) {
        const std::size_t bytes = length == 126 ? 2 : 8;
        if (buffer.size() < at + bytes) return std::nullopt;
        length = 0;
        for (std::size_t i = 0; i < bytes; ++i) length = length << 8 | static_cast<unsigned char>(buffer[at++]);
        if (length >> 63) { frame.status = 1002; return frame; }
    }
    if (!control && length > max_message) { frame.status = 1009; return frame; } // before waiting for the payload
    if (buffer.size() < at + 4 + length) return std::nullopt;
    const std::array<char, 4> mask{buffer[at], buffer[at + 1], buffer[at + 2], buffer[at + 3]};
    frame.payload = buffer.substr(at + 4, static_cast<std::size_t>(length));
    for (std::size_t i = 0; i < frame.payload.size(); ++i) frame.payload[i] = static_cast<char>(frame.payload[i] ^ mask[i % 4]);
    buffer.erase(0, at + 4 + static_cast<std::size_t>(length));
    return frame;
}

bool MessageReader::handle(WsState &state, Frame frame) {
    const auto violate = [&state](int status) { state.close(status); return false; };
    if (frame.status) return violate(frame.status);
    switch (frame.opcode) {
    case ws_ping: if (state.open()) state.push(ws_pong, frame.payload); return true;
    case ws_pong: return true;
    case ws_close: {
        int status = 1005;
        if (frame.payload.size() == 1) return violate(1002);
        if (!frame.payload.empty()) {
            status = static_cast<unsigned char>(frame.payload[0]) << 8 | static_cast<unsigned char>(frame.payload[1]);
            if (!sendable(status)) return violate(1002);
            if (!valid_utf8(std::string_view(frame.payload).substr(2))) return violate(1007);
        }
        state.close_received = true;
        if (!state.code) state.code = status;
        state.close(status); // echoes it, unless a close was sent already
        return true;
    }
    default: break;
    }
    if ((frame.opcode == ws_continuation) != (opcode_ != 0)) return violate(1002);
    if (frame.opcode != ws_continuation) opcode_ = frame.opcode;
    if (frame.payload.size() > state.max_message - message_.size()) return violate(1009);
    message_ += frame.payload;
    if (!frame.fin) return true;
    const bool binary = std::exchange(opcode_, 0) == ws_binary;
    std::string message = std::exchange(message_, {});
    if (!binary && !valid_utf8(message)) return violate(1007);
    if (state.discard) return true;
    state.inbox_size += message.size() + 64; // the 64 bounds a flood of empty messages
    state.inbox.push_back({std::move(message), binary});
    state.incoming.notify(state.loop);
    return true;
}

namespace {
Task<Response> holding(Task<> work, std::unique_ptr<WebSocket>) {
    co_await std::move(work);
    co_return Response{};
}
} // namespace

Task<Response> WebSocketHandler::operator()(Request &&request) const {
    if (!request.upgrade)
        return Task<Response>::ready(Response{.status = 426, .headers = {{"Upgrade", "websocket"}, {"Sec-WebSocket-Version", "13"}}, .body = "websocket required\n"});
    // Not a coroutine: call() must take the request now, and the WebSocket object lives as long as the handler.
    auto socket = std::make_unique<WebSocket>(std::move(request.upgrade));
    Task<> work = call(std::move(request), std::move(*socket));
    return holding(std::move(work), std::move(socket));
}

} // namespace detail

Task<std::optional<std::string>> WebSocket::receive() { return receive_message(state_); }
bool WebSocket::binary() const noexcept { return state_->binary; }
Task<bool> WebSocket::send(std::string text) { return send_message(state_, detail::ws_text, std::move(text)); }
Task<bool> WebSocket::send_binary(std::string data) { return send_message(state_, detail::ws_binary, std::move(data)); }
bool WebSocket::post(std::string text) { return state_->enqueue(detail::ws_text, text); }
bool WebSocket::post_binary(std::string data) { return state_->enqueue(detail::ws_binary, data); }
bool WebSocket::is_open() const noexcept { return state_->open(); }
int WebSocket::close_code() const noexcept { return state_->open() ? 0 : state_->code; }

void WebSocket::close(int code, std::string reason) {
    state_->check_thread();
    if (!sendable(code)) throw std::invalid_argument("itda: bad WebSocket close code");
    if (!state_->open()) return;
    // A control frame holds 125 bytes; cut between UTF-8 characters.
    std::size_t n = std::min<std::size_t>(reason.size(), 123);
    while (n < reason.size() && n > 0 && (static_cast<unsigned char>(reason[n]) & 0xc0) == 0x80) --n;
    state_->discard = true;
    state_->inbox.clear();
    state_->inbox_size = 0;
    state_->close(code, std::string_view(reason).substr(0, n));
}

} // namespace ieum::itda::http
