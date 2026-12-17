// Heads that are sent: whatever the client accepts as URL, method and header, and the server as a response header, the head
// has exactly the lines it should, so nothing can add one.
#include "client_internal.hpp"
#include "http_internal.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <stdexcept>

namespace detail = ieum::itda::http::detail;

namespace {
void check_head(std::string_view head, std::size_t lines) {
    if (static_cast<std::size_t>(std::count(head.begin(), head.end(), '\n')) != lines || static_cast<std::size_t>(std::count(head.begin(), head.end(), '\r')) != lines ||
        head.find('\0') != std::string_view::npos || head.find("\r\n\r\n") + 4 != head.size())
        std::abort();
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    std::string_view input(reinterpret_cast<const char *>(data), size);
    const auto next = [&input] { // the fields are separated by byte 1
        const auto field = input.substr(0, input.find('\1'));
        input.remove_prefix(std::min(input.size(), field.size() + 1));
        return std::string(field);
    };
    const std::string url = next(), method = next();
    ieum::itda::http::ClientOptions options;
    const std::string name = next(), value = next(); // in this order
    options.headers.push_back({name, value});
    const ieum::itda::http::Response response{.headers = {{name, value}}};
    if (detail::valid(response)) { // status, ours, length, blank, then Connection: close, or keep-alive for HTTP/1.0
        for (const bool keep_alive : {false, true})
            for (const bool http10 : {false, true}) check_head(detail::serialize_head(response, keep_alive, 0, false, 0, http10), 4 + (!keep_alive || http10));
    }
    try {
        const detail::Url target = detail::parse_url(url);
        detail::check_request(method, options);
        for (const bool keep_alive : {false, true}) {
            const std::string request = detail::build_request(method, target, "", options, keep_alive);
            // request line, Host, ours, blank, then Connection: close without keep-alive and Content-Length for a method with a body
            check_head(request, 4 + !keep_alive + (method == "POST" || method == "PUT" || method == "PATCH"));
            if (std::count(request.begin(), request.begin() + static_cast<std::ptrdiff_t>(request.find('\r')), ' ') != 2) std::abort();
        }
    } catch (const std::invalid_argument &) {}
    return 0;
}
