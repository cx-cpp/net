#include "http_internal.hpp"
#include <algorithm>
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

} // namespace

Response Response::file(const std::string &path) {
    // O_NONBLOCK keeps open() from waiting on a FIFO; it has no effect on regular files.
    auto file = std::make_shared<File>(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    struct stat info{};
    if (file->fd < 0 || ::fstat(file->fd, &info) != 0 || !S_ISREG(info.st_mode)) return not_found();
    file->left = static_cast<std::uint64_t>(info.st_size);
    const auto length = file->left;
    auto response = stream(content_type(path), [file]() -> std::optional<std::string> {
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

namespace detail {

Response file_under(const std::string &root, std::string_view encoded) {
    std::string relative = url_decode(encoded);
    if (relative.find('\0') != std::string::npos) return not_found();
    relative.erase(0, relative.find_first_not_of('/')); // an absolute path would replace the root
    std::error_code error;
    auto path = std::filesystem::canonical(std::filesystem::path(root) / relative, error);
    if (!error && std::filesystem::is_directory(path, error)) path = std::filesystem::canonical(path / "index.html", error);
    if (error) return not_found();
    const auto inside = path.lexically_relative(root); // canonical resolved "..", %2e and symlinks, so this is the real place
    if (inside.empty() || *inside.begin() == "..") return not_found();
    return Response::file(path.string());
}

} // namespace detail
} // namespace ieum::itda::http
