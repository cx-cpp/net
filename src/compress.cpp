#include "ieum/itda/compress.hpp"
#include "http_internal.hpp"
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

constexpr detail::Codec zlib_codec{&deflate_message, &inflate_message, &inflate_body};

} // namespace

void detail::enable_compression() { set_codec(&zlib_codec); }

} // namespace ieum::itda::http
