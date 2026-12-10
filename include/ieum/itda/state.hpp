#pragma once
// One object shared by every copy of the handle: declare it once and pass it to handlers by value.
#include <memory>

namespace ieum::itda {

template <class T> class State {
public:
    State() : value_(std::make_shared<T>()) {}
    State(const State &) = default; // declaring the copy operations keeps a moved-from handle from becoming empty
    State &operator=(const State &) = default;

    T *operator->() const noexcept { return value_.get(); }
    T &operator*() const noexcept { return *value_; }

private:
    std::shared_ptr<T> value_;
};

} // namespace ieum::itda
