#include "ieum/itda/compress.hpp"
#include "http_internal.hpp"
#include <memory>
#include <algorithm>
#include <new>
#include <stdexcept>
#include <zlib.h>

namespace ieum::itda::http {

namespace {

// One stream per thread and direction, reset for each message: nothing is carried over, and nothing is allocated again.
struct Deflater {
    z_stream stream{};
    explicit Deflater(int window_bits) {
        if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -window_bits, 8, Z_DEFAULT_STRATEGY) != Z_OK) throw std::bad_alloc();
    }
    ~Deflater() { deflateEnd(&stream); }
};
struct Inflater {
    z_stream stream{};
    Inflater() { if (inflateInit2(&stream, -15) != Z_OK) throw std::bad_alloc(); }
    ~Inflater() { inflateEnd(&stream); }
};

z_const Bytef *bytes(std::string_view data) { return reinterpret_cast<z_const Bytef *>(const_cast<char *>(data.data())); }

// Appends what stream makes of its input to out, up to max bytes. Returns the last result of inflate().
int drain(z_stream &stream, std::string &out, std::size_t max, bool &too_large) {
    char chunk[16 * 1024];
    while (true) {
        stream.next_out = reinterpret_cast<Bytef *>(chunk);
        stream.avail_out = sizeof chunk;
        const int result = inflate(&stream, Z_SYNC_FLUSH);
        const std::size_t made = sizeof chunk - stream.avail_out;
        if (made > max - out.size()) { too_large = true; return result; }
        out.append(chunk, made);
        if (result != Z_OK || (stream.avail_in == 0 && stream.avail_out != 0)) return result;
    }
}

std::string deflate_message(std::string_view data, int window_bits) {
    if (data.size() > 0x40000000) return {}; // sent as it is
    thread_local Deflater widest(15);
    std::unique_ptr<Deflater> narrow;
    if (window_bits != 15) narrow = std::make_unique<Deflater>(window_bits);
    z_stream &stream = narrow ? narrow->stream : widest.stream;
    deflateReset(&stream);
    std::string out(deflateBound(&stream, static_cast<uLong>(data.size())) + 16, '\0');
    stream.next_in = bytes(data);
    stream.avail_in = static_cast<uInt>(data.size());
    stream.next_out = reinterpret_cast<Bytef *>(out.data());
    stream.avail_out = static_cast<uInt>(out.size());
    if (deflate(&stream, Z_SYNC_FLUSH) != Z_OK || stream.avail_in != 0 || stream.avail_out == 0) return {};
    out.resize(out.size() - stream.avail_out - 4); // RFC 7692: the 00 00 ff ff of the flush is left off
    return out;
}

detail::Inflated inflate_message(std::string_view data, std::string &out, std::size_t max) {
    thread_local Inflater inflater;
    z_stream &stream = inflater.stream;
    inflateReset(&stream);
    constexpr std::string_view tail("\0\0\xff\xff", 4);
    for (const std::string_view part : {data, tail}) {
        stream.next_in = bytes(part);
        stream.avail_in = static_cast<uInt>(part.size());
        bool too_large = false;
        const int result = drain(stream, out, max, too_large);
        if (too_large) return detail::Inflated::too_large;
        if (result == Z_STREAM_END) return detail::Inflated::ok; // the peer ended its stream with a final block
        if (result != Z_OK && result != Z_BUF_ERROR) return detail::Inflated::bad;
    }
    return detail::Inflated::ok;
}

// gzip, possibly several members; "deflate" means the zlib format, though some servers send it without the header.
detail::Inflated inflate_body(std::string_view encoding, std::string_view data, std::string &out, std::size_t max) {
    const bool gzip = encoding.size() != 7; // not "deflate"
    const bool wrapped = data.size() >= 2 && (data[0] & 0x0f) == 8 && (static_cast<unsigned char>(data[0]) * 256 + static_cast<unsigned char>(data[1])) % 31 == 0;
    z_stream stream{};
    if (inflateInit2(&stream, gzip ? 16 + 15 : wrapped ? 15 : -15) != Z_OK) throw std::bad_alloc();
    const std::unique_ptr<z_stream, decltype(&inflateEnd)> closing(&stream, &inflateEnd);
    stream.next_in = bytes(data);
    stream.avail_in = static_cast<uInt>(data.size());
    while (true) {
        bool too_large = false;
        const int result = drain(stream, out, max, too_large);
        if (too_large) return detail::Inflated::too_large;
        if (result != Z_STREAM_END) return detail::Inflated::bad; // corrupt or cut short
        if (!stream.avail_in) return detail::Inflated::ok;
        if (!gzip || inflateReset(&stream) != Z_OK) return detail::Inflated::bad;
    }
}

// Responses. Level 1: most of the size is gained there, at a fraction of the time of the higher levels.
constexpr int gzip_level = 1;

struct Gzip {
    z_stream stream{};
    Gzip() { if (deflateInit2(&stream, gzip_level, Z_DEFLATED, 16 + 15, 8, Z_DEFAULT_STRATEGY) != Z_OK) throw std::bad_alloc(); }
    Gzip(const Gzip &) = delete;
    ~Gzip() { deflateEnd(&stream); }

    // Appends what comes out for data; flush is Z_NO_FLUSH, Z_SYNC_FLUSH or Z_FINISH.
    void add(std::string_view data, int flush, std::string &out) {
        stream.next_in = bytes(data);
        stream.avail_in = static_cast<uInt>(data.size());
        char chunk[16 * 1024];
        do {
            stream.next_out = reinterpret_cast<Bytef *>(chunk);
            stream.avail_out = sizeof chunk;
            deflate(&stream, flush);
            out.append(chunk, sizeof chunk - stream.avail_out);
        } while (stream.avail_out == 0);
    }
};

// The value of the q parameter of one item of Accept-Encoding, 1 when it has none; only zero or not matters.
bool refused(std::string_view item) {
    const auto at = item.find("q=");
    if (at == std::string_view::npos) return false;
    const auto q = detail::trim(item.substr(at + 2));
    return !q.empty() && q.find_first_not_of("0.") == std::string_view::npos;
}

bool accepts_gzip(std::string_view list) {
    bool any = false;
    while (!list.empty()) {
        const auto comma = list.find(',');
        const auto item = list.substr(0, comma);
        list.remove_prefix(comma == std::string_view::npos ? list.size() : comma + 1);
        const auto name = detail::trim(item.substr(0, item.find(';')));
        if (detail::iequals(name, "gzip") || detail::iequals(name, "x-gzip")) return !refused(item);
        if (name == "*") any = !refused(item);
    }
    return any;
}

bool compressible(std::string_view type) {
    type = detail::trim(type.substr(0, type.find(';')));
    const auto starts = [&](std::string_view prefix) { return type.size() >= prefix.size() && detail::iequals(type.substr(0, prefix.size()), prefix); };
    const auto ends = [&](std::string_view suffix) { return type.size() >= suffix.size() && detail::iequals(type.substr(type.size() - suffix.size()), suffix); };
    if (starts("text/") || ends("+json") || ends("+xml")) return true;
    for (const std::string_view known : {"application/json", "application/javascript", "application/xml", "application/wasm"})
        if (detail::iequals(type, known)) return true;
    return false;
}

// Gzips what source gives. A source of known length is a file at hand, so zlib may gather pieces; others pass on each piece at once.
std::shared_ptr<detail::BodyStream> gzipped(std::shared_ptr<detail::BodyStream> source) {
    struct State { std::shared_ptr<detail::BodyStream> source; Gzip zip; std::uint64_t read = 0; bool done = false; };
    auto state = std::make_shared<State>();
    state->source = std::move(source);
    auto out = std::make_shared<detail::BodyStream>();
    out->next = [state]() -> Task<std::optional<std::string>> {
        while (!state->done) {
            const auto piece = co_await state->source->next();
            const auto length = state->source->length;
            std::string packed;
            if (piece) {
                state->read += piece->size();
                state->zip.add(*piece, length ? Z_NO_FLUSH : Z_SYNC_FLUSH, packed);
            } else {
                if (length && state->read != *length) throw std::runtime_error("itda: the body ended early"); // closes, so it does not look whole
                state->zip.add({}, Z_FINISH, packed);
                state->done = true;
            }
            if (!packed.empty()) co_return std::move(packed);
        }
        co_return std::nullopt;
    };
    return out;
}

void compress_response(Response &response, std::string_view accept_encoding, std::size_t min_size) {
    if (response.status == 204 || response.status == 206 || response.status == 304) return;
    const auto source = response.body_stream;
    const std::optional<std::uint64_t> length = source ? source->length : std::optional<std::uint64_t>(response.body.size());
    if (length && *length < min_size) return;
    std::string_view type;
    Header *etag = nullptr;
    for (Header &h : response.headers) {
        if (detail::iequals(h.name, "content-type")) type = h.value;
        else if (detail::iequals(h.name, "etag")) etag = &h;
        else if (detail::iequals(h.name, "content-encoding") || detail::iequals(h.name, "content-range")) return;
        else if (detail::iequals(h.name, "cache-control") && h.value.find("no-transform") != std::string::npos) return;
    }
    if (!compressible(type)) return;
    const bool wanted = accepts_gzip(accept_encoding);
    if (wanted && !source) {
        thread_local Gzip whole;
        deflateReset(&whole.stream);
        std::string packed;
        packed.reserve(response.body.size() / 2);
        whole.add(response.body, Z_FINISH, packed);
        if (packed.size() >= response.body.size()) return; // the same bytes for everyone, so nothing varies
        response.body = std::move(packed);
    } else if (wanted) {
        response.body_stream = gzipped(source);
    }
    if (wanted && etag && !etag->value.starts_with("W/")) etag->value.insert(0, "W/"); // other bytes, the same content
    if (wanted) response.headers.push_back({"Content-Encoding", "gzip"});
    response.headers.push_back({"Vary", "Accept-Encoding"}); // also without it: a cache must not give this one to everybody
}

constexpr detail::Codec zlib_codec{&deflate_message, &inflate_message, &inflate_body, &compress_response};

} // namespace

void detail::enable_compression() { set_codec(&zlib_codec); }

} // namespace ieum::itda::http
