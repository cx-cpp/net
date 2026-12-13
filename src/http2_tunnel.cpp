#include "http2_tunnel_internal.hpp"
#include "coroutine_internal.hpp"
#include "hpack.hpp"
#include "http2_frames_internal.hpp"
#include <array>
#include <charconv>
#include <cstring>

namespace ieum::itda::http::detail {

namespace {
using namespace h2;

constexpr std::uint32_t stream_window = 1024 * 1024;

[[noreturn]] void broken(const char *why) { throw std::runtime_error(std::string("itda: ") + why); }

// One task may read and another write at the same time, as on a socket. Whoever queues a frame sends the queue unless the
// other side is already doing so.
class H2Stream final : public Connection {
public:
    explicit H2Stream(std::unique_ptr<Connection> connection) noexcept : connection_(std::move(connection)) {}

    int fd() const noexcept override { return connection_->fd(); }
    void park() noexcept override { connection_->park(); }
    void resume(EventLoop &loop) noexcept override { connection_->resume(loop); }

    Task<std::size_t> read_some(std::span<std::byte> buffer, Deadline deadline) override {
        while (data_.empty()) {
            if (ended_) co_return 0;
            co_await step(deadline);
            co_await send(deadline, false);
        }
        const std::size_t n = std::min(buffer.size(), data_.size());
        std::memcpy(buffer.data(), data_.data(), n);
        data_.erase(0, n);
        // The server may send more only as fast as it is taken here.
        if (!ended_) append_frame(out_, window_frame, 0, 1, u32(static_cast<std::uint32_t>(n)));
        append_frame(out_, window_frame, 0, 0, u32(static_cast<std::uint32_t>(n)));
        co_await send(deadline, false);
        co_return n;
    }

    Task<> write_all(std::span<const std::byte> data, Deadline deadline) override {
        while (!data.empty()) {
            const std::int64_t window = std::min(connection_window_, window_);
            if (ended_ || failed_) broken("HTTP/2 stream closed");
            if (window <= 0) { // until the reading side sees a WINDOW_UPDATE
                if (Clock::now() >= deadline) throw std::system_error(std::make_error_code(std::errc::timed_out), "send");
                co_await sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            const std::size_t n = std::min({data.size(), max_frame, static_cast<std::size_t>(window)});
            append_frame(out_, data_frame, 0, 1, {reinterpret_cast<const char *>(data.data()), n});
            window_ -= static_cast<std::int64_t>(n);
            connection_window_ -= static_cast<std::int64_t>(n);
            data = data.subspan(n);
            co_await send(deadline, true);
        }
    }

    // Preface and SETTINGS, then the server's SETTINGS; false when it does not allow extended CONNECT.
    Task<bool> greet(Deadline deadline) {
        out_ = preface;
        append_frame(out_, settings_frame, 0, 0, std::string("\0\2", 2) + u32(0) + std::string("\0\4", 2) + u32(stream_window));
        append_frame(out_, window_frame, 0, 0, u32(stream_window - default_window));
        co_await send(deadline, true);
        while (!greeted_) co_await step(deadline);
        co_await send(deadline, true);
        co_return extended_connect_;
    }

    Task<Response> connect(const Url &url, const std::vector<Header> &headers, Deadline deadline) {
        std::string block;
        hpack_encode(block, ":method", "CONNECT");
        hpack_encode(block, ":protocol", "websocket");
        hpack_encode(block, ":scheme", url.tls ? "https" : "http");
        hpack_encode(block, ":authority", url.authority);
        hpack_encode(block, ":path", url.target);
        for (const auto &h : headers) hpack_encode(block, h.name, h.value);
        for (std::size_t at = 0; at < block.size(); at += max_frame)
            append_frame(out_, at == 0 ? headers_frame : continuation_frame, at + max_frame >= block.size() ? end_headers : 0, 1, std::string_view(block).substr(at, max_frame));
        opened_ = true;
        co_await send(deadline, true);
        while (!response_.status) {
            if (ended_) broken("the server closed the WebSocket stream without a response");
            co_await step(deadline);
            co_await send(deadline, true);
        }
        co_return std::move(response_);
    }

private:
    // Sends what is queued. wait: also when the other side is sending, until it is done.
    Task<> send(Deadline deadline, bool wait) {
        while (sending_) {
            if (!wait) co_return;
            co_await sent_.wait();
        }
        if (out_.empty()) co_return;
        struct Done {
            H2Stream &s;
            bool ok = false;
            ~Done() {
                s.sending_ = false;
                if (!ok) s.failed_ = true;
                if (s.loop_) s.sent_.notify(*s.loop_);
            }
        } done{*this};
        sending_ = true;
        loop_ = &EventLoop::current();
        while (!out_.empty()) {
            std::string batch;
            batch.swap(out_);
            co_await connection_->write_all(std::as_bytes(std::span(batch)), deadline);
        }
        done.ok = true;
    }

    // Reads and handles one frame.
    Task<> step(Deadline deadline) {
        while (in_.size() < 9 || in_.size() < 9 + (read_u32(in_) >> 8)) {
            if (in_.size() >= 9 && (read_u32(in_) >> 8) > max_frame) broken("HTTP/2 frame too large");
            std::array<char, 16384> chunk;
            const std::size_t n = co_await connection_->read_some(std::as_writable_bytes(std::span(chunk)), deadline);
            if (!n) { ended_ = true; if (!greeted_) broken("connection closed before the HTTP/2 settings"); co_return; }
            in_.append(chunk.data(), n);
        }
        const std::size_t length = read_u32(in_) >> 8;
        if (length > max_frame) broken("HTTP/2 frame too large");
        const std::string frame = in_.substr(0, 9 + length);
        in_.erase(0, 9 + length);
        handle(static_cast<unsigned char>(frame[3]), static_cast<unsigned char>(frame[4]), read_u32(frame, 5) & 0x7fffffff, std::string_view(frame).substr(9));
        if (out_.size() > 1024 * 1024) broken("the server floods the connection");
    }

    void handle(int type, int flags, std::uint32_t id, std::string_view payload) {
        const auto wrong = [] { broken("HTTP/2 protocol error"); };
        if (continuing_ && (type != continuation_frame || id != 1)) wrong();
        if (!greeted_ && (type != settings_frame || (flags & ack))) wrong(); // SETTINGS comes first
        switch (type) {
        case settings_frame:
            if (id || payload.size() % 6) wrong();
            if (flags & ack) return;
            for (std::size_t at = 0; at < payload.size(); at += 6) {
                const int name = static_cast<unsigned char>(payload[at]) << 8 | static_cast<unsigned char>(payload[at + 1]);
                const std::uint32_t value = read_u32(payload, at + 2);
                if (name == 4) {
                    if (value > max_window) wrong();
                    window_ += static_cast<std::int64_t>(value) - initial_window_;
                    initial_window_ = value;
                }
                if (name == 8) extended_connect_ = value == 1;
            }
            greeted_ = true;
            append_frame(out_, settings_frame, ack, 0, {});
            return;
        case ping_frame:
            if (id || payload.size() != 8) wrong();
            if (!(flags & ack)) append_frame(out_, ping_frame, ack, 0, payload);
            return;
        case window_frame: {
            if (payload.size() != 4) wrong();
            const std::int64_t increment = read_u32(payload) & 0x7fffffff;
            std::int64_t &window = id ? window_ : connection_window_;
            if (id > 1 || !increment || window + increment > max_window) wrong();
            window += increment;
            return;
        }
        case data_frame: {
            const std::size_t size = payload.size();
            if (id != 1 || !response_seen_ || !unpad(flags, payload)) wrong();
            if (data_.size() + payload.size() > stream_window) broken("HTTP/2 flow control error");
            data_ += payload;
            if (const auto extra = static_cast<std::uint32_t>(size - payload.size())) { // padding is taken at once
                append_frame(out_, window_frame, 0, 1, u32(extra));
                append_frame(out_, window_frame, 0, 0, u32(extra));
            }
            ended_ = ended_ || (flags & end_stream);
            return;
        }
        case headers_frame:
            if (id != 1 || !opened_ || !unpad(flags, payload)) wrong();
            if (flags & with_priority) {
                if (payload.size() < 5) wrong();
                payload.remove_prefix(5);
            }
            continuing_ = true;
            block_flags_ = flags;
            block_ = payload;
            if (flags & end_headers) headers();
            return;
        case continuation_frame:
            if (!continuing_) wrong();
            block_ += payload;
            if (block_.size() > 64 * 1024) broken("head too large");
            if (flags & end_headers) headers();
            return;
        case rst_frame:
            if (id != 1) wrong();
            broken("the server reset the WebSocket stream");
        case goaway_frame: // a stream already accepted goes on until the connection closes
            if (id || payload.size() < 8) wrong();
            if ((read_u32(payload) & 0x7fffffff) < 1) broken("the server is closing the connection");
            return;
        case push_frame: wrong(); return;
        default: return;
        }
    }

    void headers() {
        continuing_ = false;
        std::vector<Header> fields;
        bool too_large = false;
        if (!decoder_.decode(std::exchange(block_, {}), fields, max_head_size, too_large) || too_large) broken("bad HTTP/2 header block");
        ended_ = ended_ || (block_flags_ & end_stream);
        if (response_seen_) return; // trailers
        int status = 0;
        for (const auto &[name, value] : fields)
            if (name == ":status") std::from_chars(value.data(), value.data() + value.size(), status);
        if (status < 100 || status > 999) broken("malformed response: no status");
        if (status < 200) return;
        response_seen_ = true;
        response_.status = status;
        for (auto &[name, value] : fields)
            if (!name.starts_with(':')) response_.headers.push_back({std::move(name), std::move(value)});
    }

    std::unique_ptr<Connection> connection_;
    HpackDecoder decoder_;
    Response response_{.status = 0};
    std::string in_, out_, data_, block_;
    std::int64_t window_ = default_window, initial_window_ = default_window, connection_window_ = default_window;
    int block_flags_ = 0;
    bool greeted_ = false, extended_connect_ = false, opened_ = false, response_seen_ = false, continuing_ = false, ended_ = false, sending_ = false, failed_ = false;
    Signal sent_{};
    EventLoop *loop_ = nullptr;
};

} // namespace

Task<Tunnel> open_tunnel(std::unique_ptr<Connection> connection, Url url, std::vector<Header> headers, Deadline deadline) {
    auto stream = std::make_unique<H2Stream>(std::move(connection));
    Tunnel tunnel;
    if (!co_await stream->greet(deadline)) co_return tunnel;
    tunnel.response = co_await stream->connect(url, headers, deadline);
    tunnel.stream = std::move(stream);
    co_return tunnel;
}

} // namespace ieum::itda::http::detail
