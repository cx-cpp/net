#include "http_internal.hpp"
#include <algorithm>
#include <charconv>
#include <stdexcept>

// Parsing and writing HTTP/1.1 messages, and the accessors of Request and Response.
namespace ieum::itda::http {

using detail::failed, detail::iequals, detail::is_token, detail::is_value, detail::is_target, detail::lower, detail::trim;

namespace {

// True if a comma-separated header value contains the token.
bool has_token(std::string_view list, std::string_view token) noexcept {
    while (true) {
        const auto comma = list.find(',');
        if (iequals(trim(list.substr(0, comma)), token)) return true;
        if (comma == std::string_view::npos) return false;
        list.remove_prefix(comma + 1);
    }
}

std::string_view reason(int status) noexcept {
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 206: return "Partial Content";
    case 416: return "Range Not Satisfiable";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Content Too Large";
    case 426: return "Upgrade Required";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    case 501: return "Not Implemented";
    case 505: return "HTTP Version Not Supported";
    default: return "Unknown";
    }
}

} // namespace

namespace detail {
Head failed(int status) { Head head; head.error = status; return head; }

// Rejects values that would allow response splitting or conflicting framing.
bool valid(const Response &r) noexcept {
    return r.status >= 200 && r.status <= 599 && std::ranges::all_of(r.headers, [](const Header &h) {
        return is_token(h.name) && is_value(h.value) && !iequals(h.name, "content-length") && !iequals(h.name, "transfer-encoding") && !iequals(h.name, "connection");
    });
}

std::string serialize_head(const Response &r, bool keep_alive, std::optional<std::uint64_t> length, bool chunked, std::size_t extra, bool http10) {
    const auto phrase = reason(r.status);
    std::size_t size = 128 + phrase.size() + extra; // 128 holds the status line and the framing headers, so out is allocated once
    for (const auto &h : r.headers) size += h.name.size() + h.value.size() + 4;
    std::string out;
    out.reserve(size);
    char digits[20];
    const auto number = [&digits](auto n) { return std::string_view(digits, std::to_chars(digits, digits + sizeof digits, n).ptr); };
    out.append("HTTP/1.1 ").append(number(r.status)).append(" ").append(phrase).append("\r\n");
    for (const auto &h : r.headers) out.append(h.name).append(": ").append(h.value).append("\r\n");
    const bool bodiless = r.status == 204 || r.status == 304;
    if (!bodiless && length) out.append("Content-Length: ").append(number(*length)).append("\r\n");
    if (!bodiless && chunked) out.append("Transfer-Encoding: chunked\r\n");
    if (!keep_alive) out.append("Connection: close\r\n");
    else if (http10) out.append("Connection: keep-alive\r\n"); // HTTP/1.1 keeps the connection without being told
    out.append("\r\n");
    return out;
}

std::string serialize(const Response &r, bool keep_alive, bool head_only, bool http10) {
    const bool send_body = r.status != 204 && r.status != 304 && !head_only;
    std::string out = serialize_head(r, keep_alive, r.body.size(), false, send_body ? r.body.size() : 0, http10);
    if (send_body) out += r.body;
    return out;
}

std::string chunk_frame(std::string_view data) {
    char size[20];
    const auto end = std::to_chars(size, size + sizeof size, data.size(), 16).ptr;
    std::string out(size, end);
    out.append("\r\n").append(data).append("\r\n");
    return out;
}
bool origin_allowed(const Request &request, const std::vector<std::string> *allowed) {
    const auto origin = request.header_view("origin");
    if (!origin) return true;
    const auto scheme = origin->find("://");
    const auto host = request.header_view("host");
    if (scheme != std::string_view::npos && host && iequals(origin->substr(scheme + 3), *host)) return true;
    return allowed && std::ranges::any_of(*allowed, [&](const std::string &a) { return a == "*" || iequals(a, *origin); });
}
std::string upgrade_reply(const Head &head) {
    const Request &r = head.request;
    if (r.method != "GET" || r.minor_version != 1 || head.chunked || head.content_length) return {};
    bool upgrade = false, connection = false;
    for (const auto &h : r.headers) {
        upgrade = upgrade || (iequals(h.name, "upgrade") && has_token(h.value, "websocket"));
        connection = connection || (iequals(h.name, "connection") && has_token(h.value, "upgrade"));
    }
    const auto key = r.header_view("sec-websocket-key");
    const auto version = r.header_view("sec-websocket-version");
    // The key is 16 bytes in base64.
    if (!upgrade || !connection || !version || *version != "13" || !key || key->size() != 24 || !key->ends_with("==") ||
        !std::ranges::all_of(key->substr(0, 22), [](char c) { return is_alnum(c) || c == '+' || c == '/'; })) return {};
    return "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + websocket_accept(*key) + "\r\n\r\n";
}
} // namespace detail

Json Request::json() const {
    try { return Json::parse(body); }
    catch (const std::invalid_argument &e) { throw BadRequest(e.what()); }
}

namespace {
std::int64_t whole_number(std::string_view name, const std::string &text) {
    std::int64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || error != std::errc{} || end != text.data() + text.size()) throw BadRequest("itda: '" + std::string(name) + "' is not a whole number");
    return value;
}
} // namespace

std::int64_t Request::param_int(std::string_view name) const { return whole_number(name, param(name)); }
std::int64_t Request::query_int(std::string_view name, std::int64_t fallback) const { return has_query(name) ? whole_number(name, query(name)) : fallback; }

std::optional<std::string_view> Request::header_view(std::string_view name) const noexcept {
    for (const auto &h : headers) if (iequals(h.name, name)) return h.value;
    return std::nullopt;
}

std::string Request::header(std::string_view name, std::string fallback) const {
    const auto found = header_view(name);
    return found ? std::string(*found) : std::move(fallback);
}
bool Request::has_header(std::string_view name) const noexcept { return header_view(name).has_value(); }

std::string Request::param(std::string_view name, std::string fallback) const {
    for (const auto &p : params) if (p.name == name) return p.value;
    return fallback;
}
bool Request::has_param(std::string_view name) const noexcept {
    return std::ranges::any_of(params, [&](const Header &p) { return p.name == name; });
}

namespace {
// The value of name among the "a=1; b=2" pairs of the Cookie headers.
std::optional<std::string_view> find_cookie(const Request &request, std::string_view name) {
    for (const auto &h : request.headers) {
        if (!iequals(h.name, "cookie")) continue;
        for (std::string_view rest = h.value; !rest.empty();) {
            const auto semicolon = rest.find(';');
            const auto pair = trim(rest.substr(0, semicolon));
            rest = semicolon == std::string_view::npos ? std::string_view{} : rest.substr(semicolon + 1);
            const auto equals = pair.find('=');
            if (equals == std::string_view::npos || pair.substr(0, equals) != name) continue;
            auto value = pair.substr(equals + 1);
            if (value.size() >= 2 && value.front() == '"' && value.back() == '"') value = value.substr(1, value.size() - 2);
            return value;
        }
    }
    return std::nullopt;
}
} // namespace

std::string Request::cookie(std::string_view name, std::string fallback) const {
    const auto found = find_cookie(*this, name);
    return found ? std::string(*found) : std::move(fallback);
}
bool Request::has_cookie(std::string_view name) const { return find_cookie(*this, name).has_value(); }

void Response::set_cookie(const Cookie &c) {
    // RFC 6265: the value takes no spaces, quotes, commas, semicolons or backslashes; a path or domain no semicolon.
    const auto plain = [](unsigned char ch) { return ch > 0x20 && ch < 0x7f && ch != '"' && ch != ',' && ch != ';' && ch != '\\'; };
    const auto attribute = [](unsigned char ch) { return ch >= 0x20 && ch < 0x7f && ch != ';'; };
    if (!is_token(c.name) || !std::ranges::all_of(c.value, plain)) throw std::invalid_argument("itda: bad cookie name or value (encode other characters)");
    if (!std::ranges::all_of(c.path, attribute) || !std::ranges::all_of(c.domain, attribute)) throw std::invalid_argument("itda: bad cookie path or domain");
    if (!c.same_site.empty() && c.same_site != "Lax" && c.same_site != "Strict" && !(c.same_site == "None" && c.secure))
        throw std::invalid_argument("itda: same_site is Strict, Lax, None (with secure) or empty");
    std::string out = c.name + "=" + c.value;
    if (!c.path.empty()) out += "; Path=" + c.path;
    if (!c.domain.empty()) out += "; Domain=" + c.domain;
    if (c.max_age) out += "; Max-Age=" + std::to_string(c.max_age->count());
    if (c.secure) out += "; Secure";
    if (c.http_only) out += "; HttpOnly";
    if (!c.same_site.empty()) out += "; SameSite=" + c.same_site;
    headers.push_back({"Set-Cookie", std::move(out)});
}

std::string Response::header(std::string_view name, std::string fallback) const {
    for (const auto &h : headers) if (iequals(h.name, name)) return h.value;
    return fallback;
}

namespace {
int hex_value(char c) noexcept { return c >= '0' && c <= '9' ? c - '0' : lower(c) >= 'a' && lower(c) <= 'f' ? lower(c) - 'a' + 10 : -1; }

// Finds name among "a=1&b=2" pairs; the decoded value goes to *value when it is not null.
bool find_pair(std::string_view pairs, std::string_view name, std::string *value) {
    for (std::string_view rest = pairs; !rest.empty();) {
        const auto amp = rest.find('&');
        const std::string_view pair = rest.substr(0, amp);
        rest = amp == std::string_view::npos ? std::string_view{} : rest.substr(amp + 1);
        const auto eq = pair.find('=');
        if (url_decode(pair.substr(0, eq), true) != name) continue;
        if (value) *value = eq == std::string_view::npos ? std::string() : url_decode(pair.substr(eq + 1), true);
        return true;
    }
    return false;
}

std::string_view query_of(std::string_view target) noexcept {
    const auto mark = target.find('?');
    return mark == std::string_view::npos ? std::string_view{} : target.substr(mark + 1);
}

// The body when it is an urlencoded form, else nothing.
std::string_view form_of(const Request &request) noexcept {
    const auto type = request.header_view("content-type");
    const bool is_form = type && iequals(trim(type->substr(0, type->find(';'))), "application/x-www-form-urlencoded");
    return is_form ? std::string_view(request.body) : std::string_view{};
}
} // namespace

std::string url_decode(std::string_view text, bool plus_as_space) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size() && hex_value(text[i + 1]) >= 0 && hex_value(text[i + 2]) >= 0) {
            out += static_cast<char>(hex_value(text[i + 1]) * 16 + hex_value(text[i + 2]));
            i += 2;
        } else out += plus_as_space && text[i] == '+' ? ' ' : text[i];
    }
    return out;
}

std::string Request::query(std::string_view name, std::string fallback) const {
    std::string value;
    return find_pair(query_of(target), name, &value) ? value : fallback;
}
bool Request::has_query(std::string_view name) const { return find_pair(query_of(target), name, nullptr); }

std::string Request::form(std::string_view name, std::string fallback) const {
    std::string value;
    return find_pair(form_of(*this), name, &value) ? value : fallback;
}
bool Request::has_form(std::string_view name) const { return find_pair(form_of(*this), name, nullptr); }

Head parse_head(std::string_view text, std::size_t max_length) {
    if (!text.ends_with("\r\n\r\n")) return failed(400);
    text.remove_suffix(2);
    auto next_line = [&text] {
        const auto end = text.find("\r\n");
        const auto line = text.substr(0, end);
        text.remove_prefix(end + 2);
        return line;
    };

    Head head;
    const auto line = next_line();
    const auto first = line.find(' ');
    const auto last = line.rfind(' ');
    if (first == std::string_view::npos || first == last) return failed(400);
    const auto method = line.substr(0, first), target = line.substr(first + 1, last - first - 1), version = line.substr(last + 1);
    if (!is_token(method) || !is_target(target)) return failed(400);
    if (version != "HTTP/1.1" && version != "HTTP/1.0") return failed(version.starts_with("HTTP/") ? 505 : 400);
    head.request.method = method;
    head.request.target = target;
    head.request.minor_version = version.back() - '0';

    bool has_length = false, has_encoding = false, close = false, keep = false;
    int hosts = 0;
    while (!text.empty()) {
        const auto field = next_line();
        const auto colon = field.find(':');
        if (colon == std::string_view::npos) return failed(400);
        const auto name = field.substr(0, colon), value = trim(field.substr(colon + 1));
        if (!is_token(name) || !is_value(value)) return failed(400);
        if (iequals(name, "transfer-encoding")) {
            if (has_encoding) return failed(400);
            has_encoding = true;
            if (!iequals(value, "chunked")) return failed(501); // only the chunked coding is understood
            head.chunked = true;
        }
        if (iequals(name, "content-length")) {
            const auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), head.content_length);
            if (has_length || value.empty() || ptr != value.data() + value.size()) return failed(400);
            if (ec != std::errc{} || head.content_length > max_length) return failed(413);
            has_length = true;
        }
        if (iequals(name, "host")) ++hosts;
        if (iequals(name, "connection")) { close |= has_token(value, "close"); keep |= has_token(value, "keep-alive"); }
        head.request.headers.push_back({std::string(name), std::string(value)});
    }
    if (hosts > 1 || (head.request.minor_version == 1 && hosts == 0)) return failed(400);
    if (head.chunked && (has_length || head.request.minor_version == 0)) return failed(400); // ambiguous framing
    head.keep_alive = !close && (head.request.minor_version == 1 || keep);
    return head;
}

ChunkedDecoder::Status ChunkedDecoder::feed(std::string &buffer, std::string &body) {
    constexpr std::size_t max_size_line = 1024;
    while (true) {
        switch (state_) {
        case State::size: {
            const auto end = buffer.find("\r\n");
            if (end == std::string::npos) return buffer.size() > max_size_line ? fail(400) : Status::need_more;
            if (end >= max_size_line || buffer.find_first_of("\r\n") < end) return fail(400); // too long (also when it came at once), or a lone CR or LF
            const std::string_view line = std::string_view(buffer).substr(0, end);
            const auto semicolon = line.find(';');
            const auto digits = trim(line.substr(0, semicolon));
            const auto hex = [](char ch) { return (ch >= '0' && ch <= '9') || (lower(ch) >= 'a' && lower(ch) <= 'f'); };
            if (digits.empty() || !std::ranges::all_of(digits, hex) || (semicolon != std::string_view::npos && !is_value(line.substr(semicolon)))) return fail(400);
            std::size_t size = 0;
            if (std::from_chars(digits.data(), digits.data() + digits.size(), size, 16).ec != std::errc{}) return fail(413);
            buffer.erase(0, end + 2);
            if (size == 0) { state_ = State::trailer; break; }
            if (size > max_size_ - total_) return fail(413);
            total_ += size;
            remaining_ = size;
            state_ = State::data;
            break;
        }
        case State::data: {
            const auto n = std::min(remaining_, buffer.size());
            body.append(buffer, 0, n);
            buffer.erase(0, n);
            remaining_ -= n;
            if (remaining_ > 0) return Status::need_more;
            state_ = State::data_end;
            break;
        }
        case State::data_end:
            if (buffer.size() < 2) return Status::need_more;
            if (buffer[0] != '\r' || buffer[1] != '\n') return fail(400);
            buffer.erase(0, 2);
            state_ = State::size;
            break;
        case State::trailer: {
            const auto end = buffer.find("\r\n");
            if (end == std::string::npos) return trailer_bytes_ + buffer.size() > max_head_size + 1 ? fail(431) : Status::need_more;
            if (buffer.find_first_of("\r\n") < end) return fail(400);
            const std::string_view line = std::string_view(buffer).substr(0, end);
            if (line.empty()) { buffer.erase(0, 2); return Status::done; }
            const auto colon = line.find(':');
            if (colon == std::string_view::npos || !is_token(line.substr(0, colon)) || !is_value(line.substr(colon + 1))) return fail(400);
            trailer_bytes_ += end + 2;
            if (trailer_bytes_ > max_head_size) return fail(431);
            buffer.erase(0, end + 2); // trailer fields are validated and dropped
            break;
        }
        }
    }
}

} // namespace ieum::itda::http
