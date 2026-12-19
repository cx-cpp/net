#pragma once
// Link ieum::net and ieum::concurrency. Lets an net coroutine wait for pool work without blocking its event loop.
#include "ieum/concurrency/pool.hpp"
#include "ieum/net/event_loop.hpp"
#include <exception>
#include <optional>

namespace ieum::net {

// co_await offload(pool, work): work runs on a worker, the coroutine continues on its own loop with the result or exception.
// work must own what it uses: if the loop is destroyed, the coroutine is gone while the job may still run.
template <class F, class R = std::invoke_result_t<F &>>
Task<R> offload(concurrency::Pool pool, F work) {
    struct State {
        F work;
        std::optional<std::conditional_t<std::is_void_v<R>, char, R>> value{};
        std::exception_ptr error{};
    };
    auto state = std::make_shared<State>(State{std::move(work)});
    co_await suspend_until([pool, state](std::function<void()> done) {
        pool.post([state, done = std::move(done)] {
            try {
                if constexpr (std::is_void_v<R>) state->work();
                else state->value.emplace(state->work());
            } catch (...) { state->error = std::current_exception(); }
            done();
        });
    });
    if (state->error) std::rethrow_exception(state->error);
    if constexpr (!std::is_void_v<R>) co_return std::move(*state->value);
}

} // namespace ieum::net
