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

bool under_prefix(std::string_view path, std::string_view prefix) noexcept {
    return path.starts_with(prefix) && (path.size() == prefix.size() || path[prefix.size()] == '/');
}

// The path as a file path would be read: decoded, without empty, "." and ".." segments.
std::string plain_path(std::string_view path) {
    const std::string decoded = url_decode(path);
    std::vector<std::string_view> kept;
    for (const auto part : split_path(decoded)) {
        if (part == "..") { if (!kept.empty()) kept.pop_back(); }
        else if (!part.empty() && part != ".") kept.push_back(part);
    }
    std::string out;
    for (const auto part : kept) (out += '/') += part;
    return out;
}

bool match(const std::vector<std::string> &pattern, const std::vector<std::string_view> &parts, std::vector<Header> &params) {
    const bool rest = pattern.back().starts_with('*');
    if (rest ? parts.size() < pattern.size() : parts.size() != pattern.size()) return false;
    params.clear();
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (rest && i + 1 == pattern.size()) { // parts are views into one path: the rest of it runs to the end of the last one
            // A handler may well make a file name of it, so it cannot lead upwards.
            if (std::ranges::any_of(parts.begin() + static_cast<std::ptrdiff_t>(i), parts.end(), [](std::string_view s) { return s == "." || s == ".."; })) return false;
            const char *end = parts.back().data() + parts.back().size();
            params.push_back({pattern[i].substr(1), std::string(parts[i].data(), end)});
        } else if (pattern[i].starts_with(':')) {
            if (parts[i].empty()) return false;
            params.push_back({pattern[i].substr(1), std::string(parts[i])});
        } else if (pattern[i] != parts[i]) return false;
    }
    return true;
}
} // namespace

Router &Router::add(std::string method, std::string pattern, Handler handler) {
    if (!detail::is_token(method) || std::ranges::any_of(method, [](char c) { return c >= 'a' && c <= 'z'; }))
        throw std::invalid_argument("itda: a method is an upper-case word such as \"OPTIONS\": " + method);
    if (pattern.empty() || pattern.front() != '/') throw std::invalid_argument("route pattern must start with '/'");
    std::vector<std::string> segments;
    for (const auto part : split_path(pattern)) segments.emplace_back(part);
    const bool dynamic = std::ranges::any_of(segments, [](const std::string &s) { return s.starts_with(':') || s.starts_with('*'); });
    for (std::size_t i = 0; i + 1 < segments.size(); ++i)
        if (segments[i].starts_with('*')) throw std::invalid_argument("\"*\" must be the last segment: " + pattern);
    const Router *nested = handler.target<Router>();
    special_ = special_ || handler.target<detail::StreamingHandler>() || handler.target<detail::WebSocketHandler>() || (nested && nested->special_);
    routes_.push_back({std::move(method), std::move(pattern), std::move(segments), dynamic, std::move(handler)});
    // Routes with "*" are tried after all others, and a HEAD route before the GET route that would answer HEAD too.
    std::ranges::stable_sort(routes_, {}, [](const Route &route) { return std::pair(route.segments.back().starts_with('*'), route.method != "HEAD"); });
    return *this;
}

bool Router::Step::covers(const Request &request) const {
    if (under.empty()) return true;
    const std::string_view path = request.path_view();
    if (under_prefix(path, under)) return true; // as routes compare it
    const bool plain = path.find('%') == std::string_view::npos && path.find("//") == std::string_view::npos && path.find("/.") == std::string_view::npos;
    return !plain && under_prefix(plain_path(path), under);
}

std::string Router::scope(std::string prefix) {
    if (prefix.empty() || prefix.front() != '/') throw std::invalid_argument("itda: a middleware prefix must start with '/': " + prefix);
    if (prefix.back() == '/') prefix.pop_back();
    bool fixed = prefix.find('?') == std::string::npos && prefix.find('%') == std::string::npos && (prefix.empty() || plain_path(prefix) == prefix);
    for (const auto part : split_path(prefix)) fixed = fixed && !part.starts_with(':') && !part.starts_with('*');
    if (!fixed) throw std::invalid_argument("itda: a middleware prefix must be a plain path such as \"/admin\": " + prefix);
    return prefix;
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
        if (allowed && (", " + *allowed + ",").find(", " + route.method + ",") == std::string::npos) *allowed += (allowed->empty() ? "" : ", ") + route.method;
    }
    return nullptr;
}

const Handler *Router::special_handler(Request &request) const {
    if (!special_) return nullptr;
    std::vector<Header> params;
    const Route *route = find(request, params, nullptr);
    if (!route) return nullptr;
    if (route->dynamic) request.params = std::move(params);
    return detail::special_handler(route->handler, request);
}

Task<Response> Next::operator()(Request request) const { return Router::run(router_, at_, std::move(request)); }

// The frame keeps the request and the Next of the step after, so a middleware may take either by reference.
Task<Response> Router::run(const Router *router, std::size_t at, Request request) {
    for (; at < router->steps_.size(); ++at) {
        const Step &step = router->steps_[at];
        if (!step.covers(request)) continue;
        if (!step.gate) break;
        if (auto answer = step.gate(request)) co_return std::move(*answer);
    }
    if (at == router->steps_.size()) co_return co_await router->dispatch(std::move(request));
    const Next next(*router, at + 1);
    co_return co_await router->steps_[at].around(std::move(request), next);
}

Task<Response> Router::operator()(Request &&request) const {
    std::size_t at = 0; // gates in front run here, so a router with only those costs no coroutine
    for (; at < steps_.size(); ++at) {
        const Step &step = steps_[at];
        if (!step.covers(request)) continue;
        if (!step.gate) break;
        if (auto answer = step.gate(request)) return Task<Response>::ready(std::move(*answer));
    }
    return at == steps_.size() ? dispatch(std::move(request)) : run(this, at, std::move(request));
}

Task<Response> Router::dispatch(Request &&request) const {
    std::vector<Header> params;
    std::string allowed;
    if (const Route *route = find(request, params, &allowed)) {
        if (route->dynamic) request.params = std::move(params);
        // A handshake is only asking whether the middleware lets it through; the server runs the route itself.
        if (request.probe && route->handler.target<detail::WebSocketHandler>()) {
            Request *back = std::exchange(request.probe, nullptr);
            *back = std::move(request); // with what the middleware changed
            return Task<Response>::ready(Response{.status = detail::switching_protocols});
        }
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
const Handler *special_handler(const Handler &handler, Request &request) {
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

Middleware cors(CorsOptions options) {
    const bool any = std::ranges::find(options.origins, "*") != options.origins.end();
    if (any && options.credentials) throw std::invalid_argument("itda: cors: credentials need the origins to be named");
    const auto join = [](const std::vector<std::string> &values) {
        std::string out;
        for (const auto &value : values) out += (out.empty() ? "" : ", ") + value;
        return out;
    };
    const std::string methods = join(options.methods), headers = join(options.headers);
    return [options = std::move(options), any, methods, headers](Request &&request, const Next &next) -> Task<Response> {
        const std::string origin = request.header("origin");
        const bool allowed = !origin.empty() && (any || std::ranges::any_of(options.origins, [&](const std::string &o) { return detail::iequals(o, origin); }));
        const auto grant = [&](Response &response) {
            if (!any) response.headers.push_back({"Vary", "Origin"}); // the answer differs from one origin to the next
            if (!allowed) return;
            response.headers.push_back({"Access-Control-Allow-Origin", any ? std::string("*") : origin});
            if (options.credentials) response.headers.push_back({"Access-Control-Allow-Credentials", "true"});
        };
        if (request.method == "OPTIONS" && !origin.empty() && request.has_header("access-control-request-method")) { // a preflight
            Response response{.status = 204};
            grant(response);
            if (allowed) {
                response.headers.push_back({"Access-Control-Allow-Methods", methods});
                response.headers.push_back({"Access-Control-Allow-Headers", headers});
                response.headers.push_back({"Access-Control-Max-Age", std::to_string(options.max_age.count())});
            }
            co_return response;
        }
        Response response;
        try { response = co_await next(std::move(request)); }
        catch (const Error &e) { response = Response::json(Json{{"error", e.what()}}, e.status()); } // the page has to be able to read it
        catch (const BadRequest &e) { response = Response::json(Json{{"error", e.what()}}, 400); }
        grant(response);
        co_return response;
    };
}

} // namespace ieum::itda::http
