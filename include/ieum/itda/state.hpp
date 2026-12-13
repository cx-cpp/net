#pragma once
// One object shared by every copy of the handle: declare it once and pass it to handlers by value.
#include <concepts>
#include <memory>
#include <type_traits>
#include <utility>

namespace ieum::itda {

template <class T> class State {
public:
    State() : value_(std::make_shared<T>()) {}
    State(const State &) = default; // declaring the copy operations keeps a moved-from handle from becoming empty
    State &operator=(const State &) = default;

    // State<Db> db("board.db"): the arguments build T; a single State argument stays a copy
    template <class First, class... Rest>
        requires(!std::same_as<std::remove_cvref_t<First>, State>) && std::constructible_from<T, First, Rest...>
    explicit State(First &&first, Rest &&...rest) : value_(std::make_shared<T>(std::forward<First>(first), std::forward<Rest>(rest)...)) {}

    T *operator->() const noexcept { return value_.get(); }
    T &operator*() const noexcept { return *value_; }

private:
    std::shared_ptr<T> value_;
};

} // namespace ieum::itda
