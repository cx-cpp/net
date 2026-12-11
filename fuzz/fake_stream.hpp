#pragma once
#include "ieum/itda/http.hpp"
#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>
#include <system_error>

// A connection whose peer is the fuzz input. The first byte picks how much each read returns (low 7 bits) and whether the peer
// goes quiet twice before it closes (high bit); the rest is what arrives.
struct FakeStream {
    std::string_view input;
    std::size_t piece = 1;
    int quiet = 0;     // reads that still time out once the input is used up
    std::string sent{}; // everything written to the peer

    FakeStream(const std::uint8_t *data, std::size_t size) {
        if (!size) return;
        input = {reinterpret_cast<const char *>(data) + 1, size - 1};
        piece = data[0] & 0x7f ? data[0] & 0x7f : 4096;
        quiet = data[0] & 0x80 ? 2 : 0;
    }
    ieum::itda::Task<std::size_t> read_some(std::span<std::byte> buffer, ieum::itda::Deadline deadline = ieum::itda::no_deadline) {
        co_await ieum::itda::sleep_for(std::chrono::milliseconds(0)); // as a socket does, let the writer and the handlers run
        if (input.empty() && quiet && deadline != ieum::itda::no_deadline) {
            --quiet;
            throw std::system_error(std::make_error_code(std::errc::timed_out), "fuzz");
        }
        const std::size_t n = std::min({buffer.size(), piece, input.size()});
        if (n) std::memcpy(buffer.data(), input.data(), n);
        input.remove_prefix(n);
        co_return n;
    }
    ieum::itda::Task<> write_all(std::span<const std::byte> data, ieum::itda::Deadline = ieum::itda::no_deadline) {
        sent.append(reinterpret_cast<const char *>(data.data()), data.size());
        co_return;
    }
    int fd() const noexcept { return -1; }
    void hold(bool) noexcept {}
    void shutdown_send() noexcept {}
    void close() noexcept {}
    std::string client_name() const { return {}; }
};
