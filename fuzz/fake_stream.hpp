#pragma once
#include "ieum/itda/http.hpp"
#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>

// A connection whose peer is the fuzz input: the first byte picks how much each read returns, the rest is what arrives, then it closes.
struct FakeStream {
    std::string_view input;
    std::size_t piece = 1;

    FakeStream(const std::uint8_t *data, std::size_t size) {
        if (!size) return;
        input = {reinterpret_cast<const char *>(data) + 1, size - 1};
        piece = data[0] ? data[0] : 4096;
    }
    ieum::itda::Task<std::size_t> read_some(std::span<std::byte> buffer, ieum::itda::Deadline = ieum::itda::no_deadline) {
        co_await ieum::itda::sleep_for(std::chrono::milliseconds(0)); // as a socket does, let the writer and the handlers run
        const std::size_t n = std::min({buffer.size(), piece, input.size()});
        if (n) std::memcpy(buffer.data(), input.data(), n);
        input.remove_prefix(n);
        co_return n;
    }
    ieum::itda::Task<> write_all(std::span<const std::byte>, ieum::itda::Deadline = ieum::itda::no_deadline) { co_return; }
    int fd() const noexcept { return -1; }
    void hold(bool) noexcept {}
    void shutdown_send() noexcept {}
    void close() noexcept {}
    std::string client_name() const { return {}; }
};
