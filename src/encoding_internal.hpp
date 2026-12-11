#pragma once
#include <array>
#include <span>
#include <string>
#include <string_view>

// Encodings that the WebSocket code needs.
namespace ieum::itda::http::detail {

bool valid_utf8(std::string_view s) noexcept;
std::array<unsigned char, 20> sha1(std::string data);
std::string base64(std::span<const unsigned char> data);

} // namespace ieum::itda::http::detail
