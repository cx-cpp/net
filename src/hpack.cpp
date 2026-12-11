#include "hpack.hpp"
#include <array>
#include <cstdint>

namespace ieum::itda::http::detail {

namespace {
// The static table, RFC 7541 appendix A; index 1 is the first entry.
const std::array<Header, 61> &static_table() {
    static const std::array<Header, 61> table{{{":authority", ""}, {":method", "GET"}, {":method", "POST"}, {":path", "/"}, {":path", "/index.html"}, {":scheme", "http"}, {":scheme", "https"},
        {":status", "200"}, {":status", "204"}, {":status", "206"}, {":status", "304"}, {":status", "400"}, {":status", "404"}, {":status", "500"}, {"accept-charset", ""},
        {"accept-encoding", "gzip, deflate"}, {"accept-language", ""}, {"accept-ranges", ""}, {"accept", ""}, {"access-control-allow-origin", ""}, {"age", ""}, {"allow", ""},
        {"authorization", ""}, {"cache-control", ""}, {"content-disposition", ""}, {"content-encoding", ""}, {"content-language", ""}, {"content-length", ""}, {"content-location", ""},
        {"content-range", ""}, {"content-type", ""}, {"cookie", ""}, {"date", ""}, {"etag", ""}, {"expect", ""}, {"expires", ""}, {"from", ""}, {"host", ""}, {"if-match", ""},
        {"if-modified-since", ""}, {"if-none-match", ""}, {"if-range", ""}, {"if-unmodified-since", ""}, {"last-modified", ""}, {"link", ""}, {"location", ""}, {"max-forwards", ""},
        {"proxy-authenticate", ""}, {"proxy-authorization", ""}, {"range", ""}, {"referer", ""}, {"refresh", ""}, {"retry-after", ""}, {"server", ""}, {"set-cookie", ""},
        {"strict-transport-security", ""}, {"transfer-encoding", ""}, {"user-agent", ""}, {"vary", ""}, {"via", ""}, {"www-authenticate", ""}}};
    return table;
}

// The Huffman code of appendix B is canonical, so the symbols in order of code length define it. 256 is EOS.
struct Huffman {
    static constexpr int longest = 30;
    std::array<std::uint32_t, longest + 1> first{};  // first code of each length
    std::array<int, longest + 1> count{}, offset{};  // how many codes, and where their symbols start
    std::vector<int> symbols;
    Huffman() {
        const std::pair<int, std::vector<int>> lengths[] = {
            {5, {48, 49, 50, 97, 99, 101, 105, 111, 115, 116}},
            {6, {32, 37, 45, 46, 47, 51, 52, 53, 54, 55, 56, 57, 61, 65, 95, 98, 100, 102, 103, 104, 108, 109, 110, 112, 114, 117}},
            {7, {58, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84, 85, 86, 87, 89, 106, 107, 113, 118, 119, 120, 121, 122}},
            {8, {38, 42, 44, 59, 88, 90}}, {10, {33, 34, 40, 41, 63}}, {11, {39, 43, 124}}, {12, {35, 62}}, {13, {0, 36, 64, 91, 93, 126}}, {14, {94, 125}},
            {15, {60, 96, 123}}, {19, {92, 195, 208}}, {20, {128, 130, 131, 162, 184, 194, 224, 226}},
            {21, {153, 161, 167, 172, 176, 177, 179, 209, 216, 217, 227, 229, 230}},
            {22, {129, 132, 133, 134, 136, 146, 154, 156, 160, 163, 164, 169, 170, 173, 178, 181, 185, 186, 187, 189, 190, 196, 198, 228, 232, 233}},
            {23, {1, 135, 137, 138, 139, 140, 141, 143, 147, 149, 150, 151, 152, 155, 157, 158, 165, 166, 168, 174, 175, 180, 182, 183, 188, 191, 197, 231, 239}},
            {24, {9, 142, 144, 145, 148, 159, 171, 206, 215, 225, 236, 237}}, {25, {199, 207, 234, 235}},
            {26, {192, 193, 200, 201, 202, 205, 210, 213, 218, 219, 238, 240, 242, 243, 255}},
            {27, {203, 204, 211, 212, 214, 221, 222, 223, 241, 244, 245, 246, 247, 248, 250, 251, 252, 253, 254}},
            {28, {2, 3, 4, 5, 6, 7, 8, 11, 12, 14, 15, 16, 17, 18, 19, 20, 21, 23, 24, 25, 26, 27, 28, 29, 30, 31, 127, 220, 249}},
            {30, {10, 13, 22, 256}}};
        std::uint32_t code = 0;
        int previous = 0;
        for (const auto &[length, list] : lengths) {
            code <<= length - previous;
            previous = length;
            first[length] = code;
            count[length] = static_cast<int>(list.size());
            offset[length] = static_cast<int>(symbols.size());
            symbols.insert(symbols.end(), list.begin(), list.end());
            code += static_cast<std::uint32_t>(list.size());
        }
    }
};

// An integer with an n-bit prefix; false when truncated or absurdly large.
bool read_int(std::string_view &in, int prefix, std::size_t &out) {
    if (in.empty()) return false;
    const std::size_t mask = (1u << prefix) - 1;
    out = static_cast<unsigned char>(in.front()) & mask;
    in.remove_prefix(1);
    if (out < mask) return true;
    for (int shift = 0; shift <= 21; shift += 7) {
        if (in.empty()) return false;
        const auto byte = static_cast<unsigned char>(in.front());
        in.remove_prefix(1);
        out += static_cast<std::size_t>(byte & 0x7f) << shift;
        if (!(byte & 0x80)) return true;
    }
    return false;
}

bool read_string(std::string_view &in, std::string &out) {
    if (in.empty()) return false;
    const bool coded = static_cast<unsigned char>(in.front()) & 0x80;
    std::size_t length = 0;
    if (!read_int(in, 7, length) || length > in.size()) return false;
    if (coded) {
        auto text = huffman_decode(in.substr(0, length));
        if (!text) return false;
        out = std::move(*text);
    } else out = in.substr(0, length);
    in.remove_prefix(length);
    return true;
}

void write_int(std::string &out, int prefix, int flags, std::size_t value) {
    const std::size_t mask = (1u << prefix) - 1;
    if (value < mask) { out += static_cast<char>(static_cast<std::size_t>(flags) | value); return; }
    out += static_cast<char>(static_cast<std::size_t>(flags) | mask);
    for (value -= mask; value >= 128; value >>= 7) out += static_cast<char>(0x80 | (value & 0x7f));
    out += static_cast<char>(value);
}
} // namespace

std::optional<std::string> huffman_decode(std::string_view data) {
    static const Huffman tree;
    std::string out;
    std::uint32_t code = 0;
    int length = 0;
    for (const char c : data) {
        for (int bit = 7; bit >= 0; --bit) {
            code = code << 1 | (static_cast<unsigned char>(c) >> bit & 1);
            ++length;
            if (tree.count[length] && code >= tree.first[length] && code - tree.first[length] < static_cast<std::uint32_t>(tree.count[length])) {
                const int symbol = tree.symbols[tree.offset[length] + static_cast<int>(code - tree.first[length])];
                if (symbol == 256) return std::nullopt;
                out += static_cast<char>(symbol);
                code = 0;
                length = 0;
            } else if (length == Huffman::longest) return std::nullopt;
        }
    }
    if (length > 7 || code != (1u << length) - 1) return std::nullopt; // padding is the start of EOS, under a byte
    return out;
}

void HpackDecoder::shrink(std::size_t size) {
    while (size_ > size) {
        size_ -= table_.back().name.size() + table_.back().value.size() + 32;
        table_.pop_back();
    }
}

void HpackDecoder::insert(Header field) {
    const std::size_t size = field.name.size() + field.value.size() + 32;
    shrink(size > limit_ ? 0 : limit_ - size);
    if (size > limit_) return; // an entry that does not fit empties the table
    size_ += size;
    table_.push_front(std::move(field));
}

const Header *HpackDecoder::at(std::size_t index) const {
    if (index == 0) return nullptr;
    if (index <= static_table().size()) return &static_table()[index - 1];
    index -= static_table().size() + 1;
    return index < table_.size() ? &table_[index] : nullptr;
}

bool HpackDecoder::decode(std::string_view block, std::vector<Header> &fields, std::size_t max_list, bool &too_large) {
    std::size_t total = 0;
    bool seen_field = false;
    const auto add = [&](const Header &field) {
        seen_field = true;
        total += field.name.size() + field.value.size() + 32;
        if (total > max_list) too_large = true;
        else fields.push_back(field);
    };
    while (!block.empty()) {
        const auto first = static_cast<unsigned char>(block.front());
        std::size_t index = 0;
        if (first & 0x80) { // an indexed field
            if (!read_int(block, 7, index)) return false;
            const Header *found = at(index);
            if (!found) return false;
            add(*found);
            continue;
        }
        if ((first & 0xe0) == 0x20) { // a new table size, only before the first field
            if (seen_field || !read_int(block, 5, index) || index > 4096) return false;
            limit_ = index;
            shrink(limit_);
            continue;
        }
        const bool indexed = first & 0x40;
        if (!read_int(block, indexed ? 6 : 4, index)) return false;
        Header field;
        if (index) {
            const Header *found = at(index);
            if (!found) return false;
            field.name = found->name;
        } else if (!read_string(block, field.name)) return false;
        if (!read_string(block, field.value)) return false;
        add(field);
        if (indexed) insert(std::move(field));
    }
    return true;
}

void hpack_encode(std::string &out, std::string_view name, std::string_view value) {
    std::size_t index = 0;
    const auto &table = static_table();
    for (std::size_t i = 0; i < table.size(); ++i) {
        if (table[i].name != name) continue;
        if (table[i].value == value && !value.empty()) { write_int(out, 7, 0x80, i + 1); return; }
        if (!index) index = i + 1;
    }
    write_int(out, 4, 0, index);
    if (!index) { write_int(out, 7, 0, name.size()); out += name; }
    write_int(out, 7, 0, value.size());
    out += value;
}

} // namespace ieum::itda::http::detail
