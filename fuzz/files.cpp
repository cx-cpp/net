// Request paths against a served directory: whatever the path, only files below the root come back.
#include "http_internal.hpp"
#include "tree.hpp"
#include <cstdint>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;

namespace {
itda::Task<> check(std::shared_ptr<http::detail::BodyStream> source) {
    while (auto piece = co_await source->next())
        if (piece->find(Tree::secret) != std::string::npos) std::abort();
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    static const Tree tree;
    const http::Response response = http::detail::file_under(tree.root, {reinterpret_cast<const char *>(data), size});
    if (response.body_stream) itda::block_on(check(response.body_stream));
    return 0;
}
