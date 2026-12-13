#pragma once
#include "coroutine_internal.hpp"
#include "http_internal.hpp"
#include <cstdio>
#include <exception>
#include <optional>
#include <string>
#include <string_view>

// Running a request's handler, shared by HTTP/1.1 and HTTP/2.
namespace ieum::itda::http::detail {

struct Outcome {
    Response response;      // always valid: a broken response or an unexpected exception becomes a 500
    bool failed = false;    // the handler threw something other than Error or BadRequest, or its response was not valid
    int handler_status = 0; // the status before a broken response was replaced
    std::string reason{};   // why it failed, for the log; empty after a cancellation
};

// One line for a 500 that is sent. reason may hold what a client sent, so nothing in it can start a line of its own.
inline void log_failure(std::string_view request, std::string_view reason) {
    if (reason.empty()) return;
    std::string line = std::string(request) + ": " + std::string(reason.substr(0, 500));
    for (char &c : line) if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = ' ';
    std::fprintf(stderr, "itda: 500 %s\n", line.c_str());
}

// Awaiting it runs the handler within limit (none when zero): an Outcome, or nothing when the time ran out. An awaiter, not a coroutine, so a request costs no extra frame.
class RunHandler {
public:
    // cancel: where the handler is told to stop; its own when the caller does not need to reach it.
    // probe: the request only asks the middleware about a WebSocket handshake, so 101 is an answer.
    RunHandler(const Handler &handler, Request &&request, std::chrono::milliseconds limit, itda::detail::CancelState *cancel = nullptr, bool probe = false) : limit_(limit), cancel_(cancel ? cancel : &own_), probe_(probe) {
        try {
            work_.emplace(handler(std::move(request)));
            work_->cancel_with(cancel_);
        } catch (...) { error_ = std::current_exception(); }
    }
    RunHandler(const RunHandler &) = delete;
    RunHandler &operator=(const RunHandler &) = delete;

    bool await_ready() const noexcept { return error_ || work_->await_ready(); } // a plain function is already finished here
    bool await_suspend(std::coroutine_handle<> h) {
        const Deadline deadline = Clock::now() + limit_;
        if (!work_->await_suspend(h)) return false; // finished without suspending, so no timer
        if (limit_.count() > 0) timer_ = EventLoop::current().wake_at(deadline, h);
        return true;
    }
    std::optional<Outcome> await_resume() {
        if (timer_) {
            if (!work_->await_ready()) { work_->resume_on_finish(std::noop_coroutine()); return std::nullopt; } // the timer fired
            EventLoop::current().cancel_wake(*timer_);
        }
        Outcome out;
        try {
            if (error_) std::rethrow_exception(error_);
            out.response = work_->await_resume();
        }
        catch (const Error &e) { out.response = Response::json(Json{{"error", e.what()}}, e.status()); }
        catch (const BadRequest &e) { out.response = Response::json(Json{{"error", e.what()}}, 400); }
        catch (const Cancelled &) { out.response = {.status = 500}; out.failed = true; }
        catch (const std::exception &e) { out.response = {.status = 500}; out.failed = true; out.reason = *e.what() ? e.what() : "exception without a message"; }
        catch (...) { out.response = {.status = 500}; out.failed = true; out.reason = "unknown exception"; }
        out.handler_status = out.response.status;
        const bool switching = probe_ && out.response.status == switching_protocols;
        if (switching) out.response.status = 200; // only so that the headers are checked
        if (!valid(out.response)) { out.response = {.status = 500}; out.failed = true; out.reason = "the response has a status or header that cannot be sent"; }
        else if (switching) out.response.status = switching_protocols;
        return out;
    }

    // After a timeout: late(503 response) answers, describe() names the request in the log, then this waits for the handler, which must not be destroyed while it runs.
    template <class Late, class Describe> Task<> give_up(const Late &late, const Describe &describe) {
        Response timed_out = Response::json(Json{{"error", "handler timed out"}}, 503); // a temporary in the co_await crashes GCC 13
        co_await late(std::move(timed_out));
        std::fprintf(stderr, "itda: handler timed out: %s\n", describe().c_str());
        cancel_->cancel(); // what the handler waits on throws itda::Cancelled
        co_await Joined{*work_}; // the connection keeps counting toward max_connections until then
    }

private:
    std::chrono::milliseconds limit_;
    itda::detail::CancelState own_{}; // before work_: the handler's frames are destroyed first
    itda::detail::CancelState *cancel_;
    bool probe_;
    std::optional<Task<Response>> work_;
    std::exception_ptr error_;
    std::optional<EventLoop::Sleepers::iterator> timer_;
};

} // namespace ieum::itda::http::detail
