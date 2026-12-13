#pragma once
#include "ieum/itda/http.hpp"
#include <string>
#include <string_view>

// Incremental parser of a multipart/form-data body (RFC 7578).
namespace ieum::itda::http::detail {

// The boundary of a Content-Type, empty unless it is multipart/form-data with a usable one.
std::string multipart_boundary(std::string_view content_type);

class MultipartDecoder {
public:
    enum class Event { need_more, header, data, part_end, done, error };
    explicit MultipartDecoder(const std::string &boundary) : delimiter_("\r\n--" + boundary), buffer_("\r\n") {} // so the first one matches too
    void feed(std::string_view bytes) { if (state_ != State::done) buffer_ += bytes; }
    // header fills part, data appends to piece. Call until need_more, done or error.
    Event next(Part &part, std::string &piece);

private:
    enum class State { preamble, delimiter, header, data, done } state_ = State::preamble;
    std::string delimiter_, buffer_;
};

} // namespace ieum::itda::http::detail
