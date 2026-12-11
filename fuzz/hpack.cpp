// Header blocks of one connection, so that the dynamic table carries over: each block is a length byte and its bytes.
#include "hpack.hpp"
#include <algorithm>
#include <cstdlib>

namespace detail = ieum::itda::http::detail;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    std::string_view input(reinterpret_cast<const char *>(data), size);
    detail::HpackDecoder decoder;
    while (!input.empty()) {
        const std::size_t length = std::min<std::size_t>(static_cast<std::uint8_t>(input[0]), input.size() - 1);
        std::vector<ieum::itda::http::Header> fields;
        bool too_large = false;
        if (!decoder.decode(input.substr(1, length), fields, 16 * 1024, too_large)) break;
        input.remove_prefix(1 + length);
        std::string encoded; // what we encode, we decode back
        for (const auto &f : fields) detail::hpack_encode(encoded, f.name, f.value);
        std::vector<ieum::itda::http::Header> again;
        detail::HpackDecoder fresh;
        if (!fresh.decode(encoded, again, 1 << 20, too_large) || again.size() != fields.size()) std::abort();
        for (std::size_t i = 0; i < fields.size(); ++i)
            if (again[i].name != fields[i].name || again[i].value != fields[i].value) std::abort();
    }
    return 0;
}
