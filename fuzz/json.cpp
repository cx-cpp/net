// Whatever parses must dump to text that parses back to the same value.
#include "ieum/itda/json.hpp"
#include <cstdint>
#include <cstdlib>
#include <stdexcept>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    using ieum::itda::Json;
    Json value;
    try { value = Json::parse({reinterpret_cast<const char *>(data), size}); }
    catch (const std::invalid_argument &) { return 0; }
    if (!(Json::parse(value.dump()) == value) || !(Json::parse(value.dump(2)) == value)) std::abort();
    return 0;
}
