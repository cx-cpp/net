// Request paths and the Range and validator headers against a served directory: only files below the root come back.
// Input lines: path, Range, If-Range, If-None-Match, If-Modified-Since.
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
    std::string_view rest(reinterpret_cast<const char *>(data), size);
    const auto line = [&] {
        const auto end = rest.find('\n');
        const auto out = rest.substr(0, end);
        rest.remove_prefix(end == std::string_view::npos ? rest.size() : end + 1);
        return std::string(out);
    };
    const std::string path = line();
    http::Request request{.method = "GET", .target = "/"};
    for (const char *name : {"range", "if-range", "if-none-match", "if-modified-since"})
        if (!rest.empty()) request.headers.push_back({name, line()});
    const http::Response response = http::detail::file_under(tree.root, path, request);
    if (response.body_stream) itda::block_on(check(response.body_stream));
    return 0;
}
