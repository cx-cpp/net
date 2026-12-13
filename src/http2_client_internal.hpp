#pragma once
#include "client_internal.hpp"
#include "hpack.hpp"
#include <map>
#include <memory>

// The client side of an HTTP/2 connection. Requests share it; a reading and a writing task run only while there is work,
// and an idle connection is parked, so that it does not keep the loop running.
namespace ieum::itda::http::detail {

class H2Client : public std::enable_shared_from_this<H2Client> {
public:
    explicit H2Client(std::unique_ptr<Connection> connection); // the connection is open, with "h2" agreed for TLS

    // Whether to keep it. An idle one is dropped once it is older than keep or the server has closed it or sent something.
    bool alive(Clock::duration keep) const noexcept;
    // Whether another request may be sent from a coroutine of loop.
    bool usable(const EventLoop &loop) const noexcept;
    // One request and its response. repeat is set when it failed and may safely be sent again on another connection.
    Task<Response> send(std::string method, Url url, const std::string &body, const ClientOptions &options, Deadline deadline, bool &repeat);

private:
    struct Stream {
        Response response{};
        std::exception_ptr failure{};
        bool headers = false, done = false, head = false, refused = false; // refused: the server did not process it
        std::int64_t send_window = 0;
        std::size_t max_body = 0;
        Deadline deadline = no_deadline;
        EventLoop *loop = nullptr;
        std::coroutine_handle<> waiter{};
        void wake() noexcept { if (auto h = std::exchange(waiter, {})) loop->resume_later(h); }
    };
    struct Wait; // suspends a request until its stream is woken or it is cancelled

    void frame(int type, int flags, std::uint32_t id, std::string_view payload);
    void process();                  // handles every complete frame in in_
    void handle(int type, int flags, std::uint32_t id, std::string_view payload);
    void header_block();
    void finish(Stream &stream);     // the response is complete
    void abort(std::uint32_t id, const char *why, int code); // one stream fails, and the server is told
    void broken(std::exception_ptr why) noexcept;            // the connection is of no more use
    void error(int code, const char *why);                   // the server broke the protocol
    bool waiting() const noexcept;   // some request has no complete response yet
    void activate();
    void flush();
    void start_reading();
    void rest() noexcept;            // parks the connection once nothing runs on it
    static Task<> write(std::shared_ptr<H2Client> self);
    static Task<> read(std::shared_ptr<H2Client> self);

    std::unique_ptr<Connection> connection_;
    EventLoop *active_ = nullptr;    // the loop the connection is on, null while parked
    Clock::time_point idle_since_{};
    std::map<std::uint32_t, std::shared_ptr<Stream>> streams_;
    HpackDecoder decoder_;
    std::string in_, out_, block_;
    std::uint32_t next_id_ = 1, continuing_ = 0;
    int block_flags_ = 0;
    std::int64_t send_window_ = 65535, initial_window_ = 65535;
    std::size_t max_frame_ = 16384, max_streams_ = 100;
    bool reading_ = false, writing_ = false, dead_ = false, goaway_ = false;
};

} // namespace ieum::itda::http::detail
