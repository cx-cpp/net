#include "http_internal.hpp"
#include <algorithm>
#include <charconv>
#include <cstdio>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <sys/stat.h>
#include <unistd.h>

namespace ieum::itda::http {

namespace {

struct File {
    int fd;
    std::uint64_t left = 0;
    explicit File(int fd) noexcept : fd(fd) {}
    File(const File &) = delete;
    File &operator=(const File &) = delete;
    ~File() { if (fd >= 0) ::close(fd); }
};

std::string content_type(const std::string &path) {
    static constexpr std::pair<std::string_view, std::string_view> types[] = {
        {".html", "text/html; charset=utf-8"}, {".htm", "text/html; charset=utf-8"}, {".css", "text/css; charset=utf-8"},
        {".js", "text/javascript; charset=utf-8"}, {".json", "application/json"}, {".txt", "text/plain; charset=utf-8"},
        {".csv", "text/csv; charset=utf-8"}, {".xml", "application/xml"}, {".svg", "image/svg+xml"}, {".png", "image/png"},
        {".jpg", "image/jpeg"}, {".jpeg", "image/jpeg"}, {".gif", "image/gif"}, {".webp", "image/webp"}, {".ico", "image/x-icon"},
        {".pdf", "application/pdf"}, {".wasm", "application/wasm"}, {".woff2", "font/woff2"}, {".mp4", "video/mp4"}};
    std::string extension = std::filesystem::path(path).extension().string();
    for (auto &c : extension) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    for (const auto &[suffix, type] : types) if (extension == suffix) return std::string(type);
    return "application/octet-stream";
}

Response not_found() { return Response{.status = 404, .body = "not found\n"}; }

// The regular file at path, or nothing; left is its size.
std::shared_ptr<File> open_file(const std::string &path, struct stat &info) {
    // O_NONBLOCK keeps open() from waiting on a FIFO; it has no effect on regular files.
    auto file = std::make_shared<File>(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    if (file->fd < 0 || ::fstat(file->fd, &info) != 0 || !S_ISREG(info.st_mode)) return nullptr;
    file->left = static_cast<std::uint64_t>(info.st_size);
    return file;
}

// Streams file->left bytes from where the file stands.
Response body_of(std::shared_ptr<File> file, const std::string &path) {
    const auto length = file->left;
    auto response = Response::stream(content_type(path), [file]() -> std::optional<std::string> {
        if (file->left == 0) return std::nullopt;
        std::string piece(std::min<std::uint64_t>(file->left, detail::file_piece), '\0');
        const auto n = ::read(file->fd, piece.data(), piece.size());
        if (n <= 0) return std::nullopt; // shrunk or unreadable: the short body closes the connection
        piece.resize(static_cast<std::size_t>(n));
        file->left -= piece.size();
        return piece;
    });
    response.body_stream->length = length;
    response.body_stream->file = file->fd; // stays open as long as next() holds file
    return response;
}

constexpr const char *days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
constexpr const char *months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

// "Sun, 06 Nov 1994 08:49:37 GMT", whatever the locale of the program.
std::string http_date(std::time_t time) {
    std::tm t{};
    ::gmtime_r(&time, &t);
    char out[64];
    std::snprintf(out, sizeof out, "%s, %02d %s %04d %02d:%02d:%02d GMT", days[t.tm_wday], t.tm_mday, months[t.tm_mon], t.tm_year + 1900, t.tm_hour, t.tm_min, t.tm_sec);
    return out;
}

std::optional<std::time_t> parse_date(const std::string &text) {
    std::tm t{};
    char month[4]{};
    if (std::sscanf(text.c_str(), "%*3s, %2d %3s %4d %2d:%2d:%2d GMT", &t.tm_mday, month, &t.tm_year, &t.tm_hour, &t.tm_min, &t.tm_sec) != 6) return std::nullopt;
    t.tm_year -= 1900;
    for (t.tm_mon = 0; t.tm_mon < 12; ++t.tm_mon)
        if (std::string_view(month) == months[t.tm_mon]) return ::timegm(&t);
    return std::nullopt;
}

// Whether If-None-Match names this file; weak and strong tags compare the same here.
bool listed(std::string_view list, std::string_view tag) {
    while (!list.empty()) {
        const auto comma = list.find(',');
        auto item = list.substr(0, comma);
        list.remove_prefix(comma == std::string_view::npos ? list.size() : comma + 1);
        while (!item.empty() && (item.front() == ' ' || item.front() == '\t')) item.remove_prefix(1);
        while (!item.empty() && (item.back() == ' ' || item.back() == '\t')) item.remove_suffix(1);
        if (item.starts_with("W/")) item.remove_prefix(2);
        if (item == tag || item == "*") return true;
    }
    return false;
}

struct Slice { std::uint64_t first, count; }; // count 0: nothing of the file is in the range

// One "bytes=first-last", "bytes=first-" or "bytes=-suffix"; anything else is ignored and the whole file is sent.
std::optional<Slice> requested_range(std::string_view value, std::uint64_t size) {
    if (!value.starts_with("bytes=")) return std::nullopt;
    value.remove_prefix(6);
    const auto dash = value.find('-');
    if (dash == std::string_view::npos) return std::nullopt;
    const auto number = [](std::string_view text) -> std::optional<std::uint64_t> {
        std::uint64_t out = 0;
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
        if (text.empty() || error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
        return out;
    };
    const auto first = number(value.substr(0, dash)), last = number(value.substr(dash + 1));
    if (dash == 0) {
        if (!last) return std::nullopt;
        const auto count = std::min(*last, size);
        return Slice{size - count, count};
    }
    if (!first || (!last && dash + 1 != value.size()) || (last && *last < *first)) return std::nullopt;
    if (*first >= size) return Slice{0, 0};
    return Slice{*first, std::min(last.value_or(size - 1), size - 1) - *first + 1};
}

} // namespace

Response Response::file(const std::string &path) {
    struct stat info{};
    auto file = open_file(path, info);
    return file ? body_of(std::move(file), path) : not_found();
}

namespace detail {

Response file_under(const std::string &root, std::string_view encoded, const Request &request) {
    std::string relative = url_decode(encoded);
    if (relative.find('\0') != std::string::npos) return not_found();
    relative.erase(0, relative.find_first_not_of('/')); // an absolute path would replace the root
    std::error_code error;
    auto path = std::filesystem::canonical(std::filesystem::path(root) / relative, error);
    if (!error && std::filesystem::is_directory(path, error)) path = std::filesystem::canonical(path / "index.html", error);
    if (error) return not_found();
    const auto inside = path.lexically_relative(root); // canonical resolved "..", %2e and symlinks, so this is the real place
    if (inside.empty() || *inside.begin() == "..") return not_found();

    struct stat info{};
    auto file = open_file(path.string(), info);
    if (!file) return not_found();
    char tag[64];
    std::snprintf(tag, sizeof tag, "\"%llx-%llx.%lx\"", static_cast<unsigned long long>(info.st_size), static_cast<unsigned long long>(info.st_mtim.tv_sec), static_cast<unsigned long>(info.st_mtim.tv_nsec));
    const std::string modified = http_date(info.st_mtim.tv_sec);
    const std::vector<Header> validators{{"ETag", tag}, {"Last-Modified", modified}, {"Accept-Ranges", "bytes"}};

    bool unchanged = false;
    if (request.has_header("if-none-match")) unchanged = listed(request.header("if-none-match"), tag);
    else if (const auto since = parse_date(request.header("if-modified-since"))) unchanged = info.st_mtim.tv_sec <= *since;
    if (unchanged) return Response{.status = 304, .headers = validators};

    const auto size = file->left;
    const std::string condition = request.header("if-range");
    std::optional<Slice> slice;
    if (request.method == "GET" && (condition.empty() || condition == tag || condition == modified)) slice = requested_range(request.header("range"), size);
    if (slice && !slice->count) return Response{.status = 416, .headers = {{"Content-Range", "bytes */" + std::to_string(size)}}};
    if (slice) {
        if (::lseek(file->fd, static_cast<off_t>(slice->first), SEEK_SET) < 0) return not_found();
        file->left = slice->count;
    }
    auto response = body_of(std::move(file), path.string());
    response.headers.insert(response.headers.end(), validators.begin(), validators.end());
    if (slice) {
        response.status = 206;
        response.headers.push_back({"Content-Range", "bytes " + std::to_string(slice->first) + "-" + std::to_string(slice->first + slice->count - 1) + "/" + std::to_string(size)});
    }
    return response;
}

} // namespace detail
} // namespace ieum::itda::http
