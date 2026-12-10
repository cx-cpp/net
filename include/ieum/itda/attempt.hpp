#pragma once
#include <exception>
#include <optional>
#include <type_traits>
#include <utility>

namespace ieum::itda {

// try/catch as a value: the result of work(), or std::nullopt if it threw a std::exception (false for void work).
// For plain functions only: work() cannot co_await.
template <class F> auto attempt(F work) {
    using R = std::invoke_result_t<F &>;
    if constexpr (std::is_void_v<R>) {
        try { work(); return true; } catch (const std::exception &) { return false; }
    } else {
        try { return std::optional<std::decay_t<R>>(work()); } catch (const std::exception &) { return std::optional<std::decay_t<R>>(); }
    }
}

} // namespace ieum::itda
