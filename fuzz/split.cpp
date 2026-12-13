// Where TCP cuts the bytes must not matter: the chunked decoder and the WebSocket frame parser give the same result for the
// whole input and for the input in pieces (the first byte picks their sizes).
#include "http_internal.hpp"
#include "websocket_internal.hpp"
#include <algorithm>
#include <cstdlib>

namespace detail = ieum::itda::http::detail;
using ChunkedDecoder = ieum::itda::http::ChunkedDecoder;

namespace {
struct Result {
    int status = 0;
    std::string body, rest;
    bool operator==(const Result &) const = default;
};

Result chunked(std::string_view input, std::size_t piece) {
    ChunkedDecoder decoder(4096);
    Result r;
    auto status = ChunkedDecoder::Status::need_more;
    while (!input.empty() && status == ChunkedDecoder::Status::need_more) {
        const std::size_t n = std::min(piece, input.size());
        r.rest.append(input.substr(0, n));
        input.remove_prefix(n);
        status = decoder.feed(r.rest, r.body);
    }
    r.status = static_cast<int>(status);
    if (status == ChunkedDecoder::Status::done) r.rest.append(input);
    else r.rest.clear(); // unfinished or bad: the connection closes
    if (status == ChunkedDecoder::Status::error) r.status = 1000 + decoder.error(), r.body.clear();
    return r;
}

Result frames(std::string_view input, std::size_t piece) {
    Result r;
    std::string buffer;
    while (!input.empty()) {
        const std::size_t n = std::min(piece, input.size());
        buffer.append(input.substr(0, n));
        input.remove_prefix(n);
        while (auto frame = detail::parse_frame(buffer, 4096, false, true)) {
            if (frame->status) { r.status = frame->status; return r; }
            r.body += std::to_string(frame->opcode) + (frame->fin ? "." : "+") + std::to_string(frame->payload.size()) + ':' + frame->payload;
        }
    }
    r.rest = buffer;
    return r;
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    if (!size) return 0;
    const std::string_view input(reinterpret_cast<const char *>(data) + 1, size - 1);
    const std::size_t piece = 1 + data[0] % 32;
    if (!(chunked(input, input.size() + 1) == chunked(input, piece)) || !(frames(input, input.size() + 1) == frames(input, piece))) std::abort();
    return 0;
}
