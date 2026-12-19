#pragma once
#include "cx/net/http.hpp"

// Compression with zlib: link cx::net_zlib (configure with -DCX_NET_ZLIB=ON) and include this header in one of your files.
// http::get and Client then accept gzip and deflate bodies, and WebSockets use permessage-deflate when the peer does.
// Servers send text, JSON and similar responses gzipped to clients that accept it: see Limits::min_compress_size.
namespace cx::net::http {

namespace detail {
void enable_compression();
inline const bool compression_enabled = (enable_compression(), true); // including this header is what turns it on
} // namespace detail

} // namespace cx::net::http
