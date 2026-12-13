// The unpacking of compressed data from a peer, and the reading of its WebSocket offers.
#include "ieum/itda/compress.hpp"
#include "http_internal.hpp"
#include "websocket_internal.hpp"
#include <cstdint>
#include <cstdlib>

using namespace ieum::itda;
namespace ws = ieum::itda::http::detail;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *bytes, std::size_t size) {
    if (!size) return 0;
    const std::string_view data(reinterpret_cast<const char *>(bytes) + 1, size - 1);
    const auto *codec = ws::codec();
    constexpr std::size_t max = 100'000;
    std::string out;
    switch (bytes[0] % 4) {
    case 0: codec->inflate_message(data, out, max); break;
    case 1: codec->inflate_body(bytes[0] & 4 ? "gzip" : "deflate", data, out, max); break;
    case 2: { // what is packed comes back
        const std::string packed = codec->deflate_message(data, 9 + (bytes[0] >> 2) % 7);
        if (!packed.empty() && (codec->inflate_message(packed, out, data.size()) != ws::Inflated::ok || out != data)) std::abort();
        return 0;
    }
    default: {
        EventLoop loop;
        ws::WsState state{loop, -1, max, max};
        http::Request request;
        request.headers = {{"Sec-WebSocket-Extensions", std::string(data)}, {"Sec-WebSocket-Protocol", std::string(data)}};
        const std::vector<std::string> protocols{"chat", "v2"};
        ws::negotiate(request, &protocols, state);
    }
    }
    if (out.size() > max) std::abort();
    return 0;
}
