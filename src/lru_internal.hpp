#pragma once
#include <cstddef>
#include <list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace ieum::itda::detail {

// A map of at most `most` entries; when a new one would be too many, the one unused for longest goes.
template <class T> class Lru {
public:
    explicit Lru(std::size_t most) : most_(most ? most : 1) {}
    T *find(std::string_view key) { // and marks it as just used
        const auto it = index_.find(key);
        if (it == index_.end()) return nullptr;
        entries_.splice(entries_.begin(), entries_, it->second);
        return &it->second->second;
    }
    T &add(std::string key, T value) { // the key must not be there yet
        if (entries_.size() >= most_) erase(entries_.back().first);
        entries_.emplace_front(std::move(key), std::move(value));
        index_.emplace(entries_.front().first, entries_.begin()); // the view is of the string in the list, which stays put
        return entries_.front().second;
    }
    void erase(std::string_view key) {
        const auto it = index_.find(key);
        if (it == index_.end()) return;
        const auto entry = it->second;
        index_.erase(it); // first: its key points into the entry
        entries_.erase(entry);
    }
    std::size_t size() const noexcept { return entries_.size(); }

private:
    std::size_t most_;
    std::list<std::pair<std::string, T>> entries_; // the most recently used first
    std::unordered_map<std::string_view, typename std::list<std::pair<std::string, T>>::iterator> index_;
};

} // namespace ieum::itda::detail
