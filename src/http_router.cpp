#include "http_internal.hpp"
#include <algorithm>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <vector>

// Routing requests to handlers.
namespace ieum::itda::http {

namespace {
std::vector<std::string_view> split_path(std::string_view path) {
    std::vector<std::string_view> parts;
    for (std::size_t at = 0;;) {
        const auto slash = path.find('/', at);
        parts.push_back(path.substr(at, slash == std::string_view::npos ? slash : slash - at));
        if (slash == std::string_view::npos) return parts;
        at = slash + 1;
    }
}

bool match(const std::vector<std::string> &pattern, const std::vector<std::string_view> &parts, std::vector<Header> &params) {
    if (pattern.size() != parts.size()) return false;
    params.clear();
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i].starts_with(':')) {
            if (parts[i].empty()) return false;
            params.push_back({pattern[i].substr(1), std::string(parts[i])});
        } else if (pattern[i] != parts[i]) return false;
    }
    return true;
}
} // namespace

Router &Router::add(std::string method, std::string pattern, Handler handler) {
    if (pattern.empty() || pattern.front() != '/') throw std::invalid_argument("route pattern must start with '/'");
    std::vector<std::string> segments;
    for (const auto part : split_path(pattern)) segments.emplace_back(part);
    const bool dynamic = std::ranges::any_of(segments, [](const std::string &s) { return s.starts_with(':'); });
    const Router *nested = handler.target<Router>();
    special_ = special_ || handler.target<detail::StreamingHandler>() || handler.target<detail::WebSocketHandler>() || (nested && nested->special_);
    routes_.push_back({std::move(method), std::move(pattern), std::move(segments), dynamic, std::move(handler)});
    return *this;
}

Router &Router::subprotocol(std::string name) {
    if (!detail::is_token(name)) throw std::invalid_argument("bad subprotocol name");
    protocols_->push_back(std::move(name));
    return *this;
}

Router &Router::files(std::string prefix, const std::string &directory, std::string cache_control) {
    if (std::ranges::any_of(cache_control, [](unsigned char c) { return c < 0x20 && c != '\t'; })) throw std::invalid_argument("bad Cache-Control value");
    if (prefix.empty() || prefix.front() != '/') throw std::invalid_argument("file prefix must start with '/'");
    if (prefix.back() != '/') prefix += '/';
    std::error_code error;
    const auto root = std::filesystem::canonical(directory, error);
    if (error || !std::filesystem::is_directory(root)) throw std::invalid_argument("not a directory: " + directory);
    mounts_.push_back({std::move(prefix), root.string(), std::move(cache_control)});
    return *this;
}

// The first route for the path and method; when only other methods match the path, they are listed in *allowed.
const Router::Route *Router::find(const Request &request, std::vector<Header> &params, std::string *allowed) const {
    const std::string_view path = request.path_view();
    std::vector<std::string_view> parts; // split once, and only when a pattern has parameters
    bool split = false;
    for (const auto &route : routes_) {
        if (route.dynamic) {
            if (!split) { parts = split_path(path); split = true; }
            if (!match(route.segments, parts, params)) continue;
        } else if (route.pattern != path) continue;
        if (route.method == request.method || (route.method == "GET" && request.method == "HEAD")) return &route;
        if (allowed && allowed->find(route.method) == std::string::npos) *allowed += (allowed->empty() ? "" : ", ") + route.method;
    }
    return nullptr;
}

const Handler *Router::special_handler(const Request &request) const {
    if (!special_) return nullptr;
    std::vector<Header> params;
    const Route *route = find(request, params, nullptr);
    return route ? detail::special_handler(route->handler, request) : nullptr;
}

Task<Response> Router::operator()(Request &&request) const {
    std::vector<Header> params;
    std::string allowed;
    if (const Route *route = find(request, params, &allowed)) {
        if (route->dynamic) request.params = std::move(params);
        return route->handler(std::move(request));
    }
    const std::string_view path = request.path_view();
    if (allowed.empty() && (request.method == "GET" || request.method == "HEAD"))
        for (const auto &mount : mounts_)
            if (path.starts_with(mount.prefix)) return Task<Response>::ready(detail::file_under(mount.root, path.substr(mount.prefix.size()), request, mount.cache_control));
    if (!allowed.empty()) return Task<Response>::ready(Response{.status = 405, .headers = {{"Allow", std::move(allowed)}}, .body = "method not allowed\n"});
    return Task<Response>::ready(Response{.status = 404, .body = "not found\n"});
}

namespace detail {
const Handler *special_handler(const Handler &handler, const Request &request) {
    if (handler.target<StreamingHandler>() || handler.target<WebSocketHandler>()) return &handler;
    const Router *router = handler.target<Router>();
    return router ? router->special_handler(request) : nullptr;
}
namespace {
Task<Response> holding(Task<Response> work, std::unique_ptr<Body>) { co_return co_await std::move(work); }
} // namespace
Task<Response> StreamingHandler::operator()(Request &&request) const {
    auto source = std::move(request.body_source);
    if (!source) {
        source = std::make_shared<BodyStream>();
        source->next = [rest = std::make_shared<std::string>(request.body)] {
            std::optional<std::string> piece;
            if (!rest->empty()) piece = std::exchange(*rest, {});
            return Task<std::optional<std::string>>::ready(std::move(piece));
        };
    }
    // Not a coroutine up to here: call() must take the request now, while the caller still has it.
    auto body = std::make_unique<Body>(std::move(source));
    Task<Response> work = call(std::move(request), std::move(*body));
    return holding(std::move(work), std::move(body));
}
} // namespace detail

} // namespace ieum::itda::http
