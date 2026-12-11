#pragma once
#include <algorithm>
#include <string_view>

// Character rules of HTTP text, shared by the server, the client and HTTP/2.
namespace ieum::itda::http::detail {

inline char lower(char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
inline bool iequals(std::string_view a, std::string_view b) noexcept { return std::ranges::equal(a, b, {}, lower, lower); }
inline bool is_alnum(char c) noexcept { return (c >= '0' && c <= '9') || (lower(c) >= 'a' && lower(c) <= 'z'); }
inline bool is_token(std::string_view s) noexcept { return !s.empty() && std::ranges::all_of(s, [](char c) { return is_alnum(c) || std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos; }); }
inline bool is_value(std::string_view s) noexcept { return std::ranges::all_of(s, [](unsigned char c) { return c == '\t' || (c >= 0x20 && c != 0x7f); }); }
inline bool visible(std::string_view s) noexcept { return std::ranges::all_of(s, [](unsigned char c) { return c > 0x20 && c < 0x7f; }); } // no space, control or non-ASCII byte
inline bool is_target(std::string_view s) noexcept { return !s.empty() && visible(s); }

inline std::string_view trim(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

} // namespace ieum::itda::http::detail
