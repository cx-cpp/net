#pragma once
#include "ieum/itda/http.hpp"
#include <deque>
#include <string>
#include <string_view>
#include <vector>

// HTTP/2 header compression (RFC 7541).
namespace ieum::itda::http::detail {

std::optional<std::string> huffman_decode(std::string_view data); // std::nullopt for a bad code or padding

class HpackDecoder {
public:
    // Appends the fields of a complete header block; false when the block is malformed, which ends the connection.
    // Fields beyond max_list bytes (name + value + 32 each) are still processed but dropped, and too_large is set.
    bool decode(std::string_view block, std::vector<Header> &fields, std::size_t max_list, bool &too_large);

private:
    void insert(Header field);
    void shrink(std::size_t size);
    const Header *at(std::size_t index) const;
    std::deque<Header> table_; // newest first
    std::size_t size_ = 0, limit_ = 4096; // limit_ is changed by the peer, never above 4096
};

// Appends one field. Nothing is indexed or Huffman coded, so the encoder has no state.
void hpack_encode(std::string &out, std::string_view name, std::string_view value);

} // namespace ieum::itda::http::detail
