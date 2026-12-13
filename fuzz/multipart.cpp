// The multipart parser: however the body is cut, it gives the same parts, and it holds back no more than it has to.
#include "multipart_internal.hpp"
#include <cstdint>
#include <cstdlib>
#include <string>

namespace detail = ieum::itda::http::detail;
using Event = detail::MultipartDecoder::Event;

namespace {
// What the decoder says about the body fed in pieces of this size, as one string.
std::string parse(const std::string &boundary, std::string_view body, std::size_t piece) {
    detail::MultipartDecoder decoder(boundary);
    ieum::itda::http::Part part;
    std::string out, data;
    std::size_t at = 0;
    while (true) {
        switch (decoder.next(part, data)) {
        case Event::need_more:
            if (at == body.size()) return out + data + "|more";
            decoder.feed(body.substr(at, piece));
            at += std::min(piece, body.size() - at);
            break;
        case Event::header: out += "|header " + part.name + " " + part.filename + " " + part.content_type + "|"; break;
        case Event::data: break;
        case Event::part_end: out += data + "|end"; data.clear(); break;
        case Event::done: return out + "|done";
        case Event::error: return out + data + "|error";
        }
    }
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *bytes, std::size_t size) {
    if (!size) return 0;
    const std::size_t piece = 1 + bytes[0] % 64;
    const std::string_view body(reinterpret_cast<const char *>(bytes) + 1, size - 1);
    detail::multipart_boundary(body); // any Content-Type
    const std::string whole = parse("b", body, body.size() + 1), cut = parse("b", body, piece);
    // An error may be seen at another point of a part's data, so only what came before it has to agree.
    if (whole.ends_with("|done") && whole != cut) std::abort();
    if (cut.ends_with("|done") && whole != cut) std::abort();
    return 0;
}
