#pragma once
#include <cstdint>
#include <string>
#include <string_view>

// The wire format of HTTP/2 (RFC 9113), shared by the server and the client.
namespace ieum::itda::http::detail::h2 {

enum Type { data_frame = 0, headers_frame = 1, priority_frame = 2, rst_frame = 3, settings_frame = 4, push_frame = 5, ping_frame = 6, goaway_frame = 7, window_frame = 8, continuation_frame = 9 };
enum Flag { end_stream = 1, ack = 1, end_headers = 4, padded = 8, with_priority = 0x20 };
enum Code { no_error = 0, protocol_error = 1, internal_error = 2, flow_control_error = 3, stream_closed = 5, frame_size_error = 6, refused_stream = 7, cancel = 8, compression_error = 9, enhance_your_calm = 11 };
inline constexpr std::size_t max_frame = 16384;
inline constexpr std::int64_t max_window = 0x7fffffff, default_window = 65535;
inline constexpr std::string_view preface = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";

inline std::uint32_t read_u32(std::string_view s, std::size_t at = 0) {
    std::uint32_t v = 0;
    for (std::size_t i = at; i < at + 4; ++i) v = v << 8 | static_cast<unsigned char>(s[i]);
    return v;
}
inline std::string u32(std::uint32_t v) { return {static_cast<char>(v >> 24), static_cast<char>(v >> 16), static_cast<char>(v >> 8), static_cast<char>(v)}; }

inline void append_frame(std::string &out, int type, int flags, std::uint32_t stream, std::string_view payload) {
    out += u32(static_cast<std::uint32_t>(payload.size())).substr(1);
    out += static_cast<char>(type);
    out += static_cast<char>(flags);
    out += u32(stream);
    out += payload;
}

// Removes the padding of a DATA or HEADERS payload; false when it does not fit.
inline bool unpad(int flags, std::string_view &payload) {
    if (!(flags & padded)) return true;
    if (payload.empty()) return false;
    const std::size_t padding = static_cast<unsigned char>(payload.front());
    payload.remove_prefix(1);
    if (padding > payload.size()) return false;
    payload.remove_suffix(padding);
    return true;
}

} // namespace ieum::itda::http::detail::h2
