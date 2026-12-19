#include "websocket_internal.hpp"
#include "encoding_internal.hpp"
#include "http_internal.hpp"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstring>
#include <mutex>
#include <random>
#include <stdexcept>
#include <sys/socket.h>

namespace ieum::itda::http {

namespace {
bool sendable(int code) noexcept { return (code >= 1000 && code <= 1003) || (code >= 1007 && code <= 1014) || (code >= 3000 && code <= 4999); }

Task<bool> write_message(std::shared_ptr<detail::WsState> state, int opcode, std::string data) {
    if (!state->enqueue(opcode, data)) co_return false;
    const auto mark = state->queued;
    while (state->written < mark && !state->dead) co_await state->sent.wait();
    co_return state->written >= mark;
}

struct Reply { // resumes the sender once the last owner is gone, whether the work ran or its loop was destroyed
    std::function<void()> done;
    ~Reply() { done(); }
};

Task<> deliver(std::shared_ptr<detail::WsState> state, int opcode, std::string data, std::shared_ptr<bool> written, std::shared_ptr<Reply>) {
    *written = co_await write_message(std::move(state), opcode, std::move(data));
}

Task<bool> send_message(std::shared_ptr<detail::WsState> state, int opcode, std::string data) {
    if (state->on_owner_thread()) co_return co_await write_message(std::move(state), opcode, std::move(data));
    if (state->ended) co_return false;
    const auto written = std::make_shared<bool>(false);
    co_await suspend_until([&](std::function<void()> done) {
        const auto reply = std::make_shared<Reply>(std::move(done));
        state->remote.call([state, opcode, data = std::move(data), written, reply] { EventLoop::current().spawn(deliver(state, opcode, data, written, reply)); });
    });
    co_return *written;
}

constexpr std::size_t posted_cost(std::size_t size) noexcept { return size + 64; } // empty messages take memory too

// Called by another thread before it hands over a message. A loop that does not keep up must not collect them without
// bound: past max_queue the connection is ended, like one whose peer does not read.
bool reserve(const std::shared_ptr<detail::WsState> &state, std::size_t size) {
    const std::size_t cost = posted_cost(size), before = state->posted.fetch_add(cost);
    if (before == 0 || before + cost <= state->max_queue) return true; // one large message on its own is fine
    state->posted.fetch_sub(cost);
    int open = 0;
    if (state->ended.compare_exchange_strong(open, 1006)) state->remote.call([state] { state->fail(); });
    return false;
}

bool post_message(const std::shared_ptr<detail::WsState> &state, int opcode, std::string data) {
    if (state->on_owner_thread()) return state->enqueue(opcode, data);
    if (state->ended || !reserve(state, data.size())) return false;
    return state->remote.call([state, opcode, data = std::move(data)] { state->arrived(opcode, data); });
}

void close_on_owner(detail::WsState &state, int code, std::string_view reason) {
    if (!state.open()) return;
    state.discard = true;
    state.inbox.clear();
    state.inbox_size = 0;
    state.close(code, reason);
}

Task<std::optional<std::string>> receive_message(std::shared_ptr<detail::WsState> state) {
    state->check_thread();
    if (state->receiving) throw std::logic_error("itda: WebSocket::receive() called while another call is waiting");
    state->receiving = state->received = true;
    state->unwanted = false;
    while (state->inbox.empty() && state->open()) co_await state->incoming.wait();
    state->receiving = false;
    if (state->inbox.empty()) co_return std::nullopt;
    auto message = std::move(state->inbox.front());
    state->inbox.pop_front();
    state->inbox_size -= message.data.size() + 64;
    state->binary = message.binary;
    state->wake_reader();
    co_return std::move(message.data);
}
} // namespace

namespace detail {

namespace { std::atomic<const Codec *> g_codec{nullptr}; }
void set_codec(const Codec *codec) noexcept { g_codec = codec; }
const Codec *codec() noexcept { return g_codec; }

std::string websocket_accept(std::string_view key) {
    const auto digest = sha1(std::string(key) + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    return base64(digest);
}

void WsState::check_thread() const {
    if (std::this_thread::get_id() != owner) throw std::logic_error("itda: a WebSocket can only be used on the thread of its connection");
}

void WsState::push(int opcode, std::string_view payload) { // opcode may carry 0x40, the compression bit
    const std::size_t before = out.size(), n = payload.size();
    const int masked = client ? 0x80 : 0;
    out += static_cast<char>(0x80 | opcode);
    if (n < 126) out += static_cast<char>(masked | static_cast<int>(n));
    else {
        const int bytes = n <= 0xffff ? 2 : 8;
        out += static_cast<char>(masked | (bytes == 2 ? 126 : 127));
        for (int i = bytes - 1; i >= 0; --i) out += static_cast<char>(static_cast<std::uint64_t>(n) >> (8 * i));
    }
    if (client) {
        thread_local std::random_device random; // a client's mask must not be predictable
        const std::uint32_t key = random();
        std::array<char, 4> mask;
        std::memcpy(mask.data(), &key, 4);
        out.append(mask.data(), 4);
        const std::size_t at = out.size();
        out += payload;
        for (std::size_t i = 0; i < n; ++i) out[at + i] = static_cast<char>(out[at + i] ^ mask[i % 4]);
    } else out += payload;
    queued += out.size() - before;
    outgoing.notify(loop);
}

bool WsState::enqueue(int opcode, std::string_view data) {
    check_thread();
    if (!open()) return false;
    std::string packed;
    if (deflate && data.size() >= 64) { // shorter ones do not get smaller
        packed = codec()->deflate_message(data, window_bits);
        if (!packed.empty() && packed.size() < data.size()) data = packed, opcode |= 0x40;
    }
    const std::uint64_t waiting = queued - written;
    if (waiting > 0 && waiting + data.size() > max_queue) { fail(); return false; } // one large message on its own is fine
    push(opcode, data);
    return true;
}

void WsState::arrived(int opcode, std::string_view data) {
    posted.fetch_sub(posted_cost(data.size()));
    enqueue(opcode, data);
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
    ended = code;
    notify_all();
}

void WsState::finish(int status) {
    discard = true;
    inbox.clear();
    inbox_size = 0;
    close(status);
    wake_reader();
}

void WsState::fail() noexcept {
    if (dead) return;
    dead = true;
    if (!code) code = 1006;
    ended = code;
    if (fd >= 0) ::shutdown(fd, SHUT_RDWR); // wakes a pending read or write
    else if (interrupt) interrupt();
    notify_all();
}

void WsState::notify_all() noexcept {
    incoming.notify(loop);
    wake_reader();
    outgoing.notify(loop);
    sent.notify(loop);
    closing.notify(loop);
}

void WsState::wake_reader() noexcept {
    if (!paused) return;
    loop.cancel_wake(paused->timer);
    loop.resume_later(paused->handle);
    paused.reset();
}

std::optional<Frame> parse_frame(std::string &buffer, std::size_t max_message, bool from_server, bool deflate) {
    if (buffer.size() < 2) return std::nullopt;
    const auto first = static_cast<unsigned char>(buffer[0]), second = static_cast<unsigned char>(buffer[1]);
    Frame frame{.fin = (first & 0x80) != 0, .opcode = first & 0x0f};
    std::uint64_t length = second & 0x7f;
    const bool control = frame.opcode >= 8;
    const bool known = frame.opcode <= ws_binary || (control && frame.opcode <= ws_pong);
    frame.compressed = deflate && (first & 0x40) && (frame.opcode == ws_text || frame.opcode == ws_binary);
    const bool masked = (second & 0x80) != 0;
    if ((first & (frame.compressed ? 0x30 : 0x70)) || !known || masked == from_server || (control && (!frame.fin || length > 125))) { frame.status = 1002; return frame; }
    std::size_t at = 2;
    if (length >= 126) {
        const std::size_t bytes = length == 126 ? 2 : 8;
        if (buffer.size() < at + bytes) return std::nullopt;
        length = 0;
        for (std::size_t i = 0; i < bytes; ++i) length = length << 8 | static_cast<unsigned char>(buffer[at++]);
        if (length >> 63) { frame.status = 1002; return frame; }
    }
    const std::uint64_t slack = deflate ? max_message / 1000 + 64 : 0; // a compressed message can be a little longer than its content
    if (!control && length > max_message + slack) { frame.status = 1009; return frame; } // before waiting for the payload
    const std::size_t keyed = masked ? 4 : 0;
    if (buffer.size() < at + keyed + length) return std::nullopt;
    frame.payload = buffer.substr(at + keyed, static_cast<std::size_t>(length));
    if (masked)
        for (std::size_t i = 0; i < frame.payload.size(); ++i) frame.payload[i] = static_cast<char>(frame.payload[i] ^ buffer[at + i % 4]);
    buffer.erase(0, at + keyed + static_cast<std::size_t>(length));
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
    if (frame.opcode != ws_continuation) opcode_ = frame.opcode, compressed_ = frame.compressed;
    const std::size_t limit = state.max_message + (compressed_ ? state.max_message / 1000 + 64 : 0);
    if (message_.size() > limit || frame.payload.size() > limit - message_.size()) return violate(1009);
    message_ += frame.payload;
    if (!frame.fin) return true;
    const bool binary = std::exchange(opcode_, 0) == ws_binary;
    std::string message = std::exchange(message_, {});
    if (compressed_) {
        std::string plain;
        const Inflated result = codec()->inflate_message(message, plain, state.max_message);
        if (result != Inflated::ok) return violate(result == Inflated::too_large ? 1009 : 1007);
        message = std::move(plain);
    }
    if (!binary && !valid_utf8(message)) return violate(1007);
    if (state.discard || state.unwanted || !state.open()) return true;
    state.inbox_size += message.size() + 64; // the 64 bounds a flood of empty messages
    state.inbox.push_back({std::move(message), binary});
    state.incoming.notify(state.loop);
    return true;
}

namespace {
// Calls use(item) for every item of a list header, however it is split over lines.
template <class F> void each_item(const Request &request, std::string_view name, char separator, F use) {
    for (const auto &h : request.headers) {
        if (!iequals(h.name, name)) continue;
        std::string_view rest = h.value;
        while (!rest.empty()) {
            const auto end = rest.find(separator);
            use(trim(rest.substr(0, end)));
            rest.remove_prefix(end == std::string_view::npos ? rest.size() : end + 1);
        }
    }
}

// The reply to one permessage-deflate offer (RFC 7692), empty when it cannot be taken.
std::string accept_deflate(std::string_view offer, int &window_bits) {
    std::string reply = "permessage-deflate; server_no_context_takeover; client_no_context_takeover";
    int bits = 15;
    for (bool first = true; ; first = false) {
        const auto end = offer.find(';');
        const std::string_view item = trim(offer.substr(0, end));
        const auto equals = item.find('=');
        const std::string_view name = trim(item.substr(0, equals));
        std::string_view value = equals == std::string_view::npos ? std::string_view{} : trim(item.substr(equals + 1));
        if (value.size() > 1 && value.front() == '"' && value.back() == '"') value = value.substr(1, value.size() - 2);
        if (first) { if (item != "permessage-deflate") return {}; }
        else if (name == "server_max_window_bits") {
            const auto [last, error] = std::from_chars(value.data(), value.data() + value.size(), bits);
            if (error != std::errc{} || last != value.data() + value.size() || bits < 9 || bits > 15) return {}; // zlib cannot write 8
            reply += "; server_max_window_bits=" + std::to_string(bits);
        } else if (name != "server_no_context_takeover" && name != "client_no_context_takeover" && name != "client_max_window_bits") return {};
        if (end == std::string_view::npos) break;
        offer.remove_prefix(end + 1);
    }
    window_bits = bits;
    return reply;
}

Task<Response> holding(Task<> work, std::unique_ptr<WebSocket>) {
    co_await std::move(work);
    co_return Response{};
}
} // namespace

std::vector<Header> negotiate(const Request &request, const std::vector<std::string> *protocols, WsState &state) {
    std::vector<Header> lines;
    std::size_t best = protocols ? protocols->size() : 0;
    each_item(request, "sec-websocket-protocol", ',', [&](std::string_view offered) {
        for (std::size_t i = 0; i < best; ++i)
            if (offered == (*protocols)[i]) best = i;
    });
    if (protocols && best < protocols->size()) {
        state.protocol = (*protocols)[best];
        lines.push_back({"sec-websocket-protocol", state.protocol});
    }
    if (codec())
        each_item(request, "sec-websocket-extensions", ',', [&](std::string_view offer) {
            if (state.deflate) return;
            const std::string reply = accept_deflate(offer, state.window_bits);
            if (reply.empty()) return;
            state.deflate = true;
            lines.push_back({"sec-websocket-extensions", reply});
        });
    return lines;
}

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
std::string WebSocket::protocol() const { return state_->protocol; }
Task<bool> WebSocket::send(std::string text) { return send_message(state_, detail::ws_text, std::move(text)); }
Task<bool> WebSocket::send_binary(std::string data) { return send_message(state_, detail::ws_binary, std::move(data)); }
bool WebSocket::post(std::string text) { return post_message(state_, detail::ws_text, std::move(text)); }
bool WebSocket::post_binary(std::string data) { return post_message(state_, detail::ws_binary, std::move(data)); }
bool WebSocket::is_open() const noexcept { return state_->ended == 0; }
int WebSocket::close_code() const noexcept { return state_->ended; }

void WebSocket::close(int code, std::string reason) {
    if (!sendable(code)) throw std::invalid_argument("itda: bad WebSocket close code");
    // A control frame holds 125 bytes; cut between UTF-8 characters.
    std::size_t n = std::min<std::size_t>(reason.size(), 123);
    while (n < reason.size() && n > 0 && (static_cast<unsigned char>(reason[n]) & 0xc0) == 0x80) --n;
    reason.resize(n);
    if (state_->on_owner_thread()) close_on_owner(*state_, code, reason);
    else state_->remote.call([state = state_, code, reason = std::move(reason)] { close_on_owner(*state, code, reason); });
}

namespace detail {
struct GroupState {
    std::mutex mutex;
    std::vector<WebSocket> members;
    void prune() { std::erase_if(members, [](const WebSocket &s) { return !s.is_open(); }); } // with the mutex held
};
} // namespace detail

Group::Group() : state_(std::make_shared<detail::GroupState>()) {}

void Group::add(WebSocket socket) {
    const std::lock_guard lock(state_->mutex);
    state_->prune();
    if (std::ranges::find(state_->members, socket) == state_->members.end()) state_->members.push_back(std::move(socket));
}

void Group::remove(const WebSocket &socket) {
    const std::lock_guard lock(state_->mutex);
    std::erase(state_->members, socket);
}

std::vector<WebSocket> Group::members() const {
    const std::lock_guard lock(state_->mutex);
    state_->prune();
    return state_->members;
}

// One call and one copy of the message for each other thread, however many members it has.
std::size_t Group::post_all(int opcode, const std::string &data) {
    struct Batch {
        const EventLoop *loop;
        EventLoop::Remote remote;
        std::vector<std::shared_ptr<detail::WsState>> states;
    };
    std::vector<Batch> batches;
    std::size_t count = 0;
    for (auto &member : members()) {
        auto &state = member.state_;
        if (state->on_owner_thread()) { count += state->enqueue(opcode, data); continue; }
        if (state->ended || !reserve(state, data.size())) continue;
        auto batch = std::ranges::find(batches, &state->loop, &Batch::loop);
        if (batch == batches.end()) batch = batches.insert(batch, {&state->loop, state->remote, {}});
        batch->states.push_back(std::move(state));
    }
    if (batches.empty()) return count;
    const auto shared = std::make_shared<const std::string>(data);
    for (auto &batch : batches) {
        const std::size_t size = batch.states.size();
        const bool handed = batch.remote.call([states = std::move(batch.states), shared, opcode] {
            for (const auto &state : states)
                if (state->on_owner_thread()) state->arrived(opcode, *shared);
        });
        if (handed) count += size;
    }
    return count;
}

std::size_t Group::post(const std::string &text) { return post_all(detail::ws_text, text); }
std::size_t Group::post_binary(const std::string &data) { return post_all(detail::ws_binary, data); }

} // namespace ieum::itda::http
