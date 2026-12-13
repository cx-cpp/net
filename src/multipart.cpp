#include "multipart_internal.hpp"
#include "text_internal.hpp"
#include <utility>

namespace ieum::itda::http {

namespace {
constexpr std::size_t max_part_header = 8 * 1024;
constexpr std::size_t max_padding = 128; // white space after a boundary

// One "; name=value" from the front of rest; the value may be quoted. False at the end or when it is not one.
bool parameter(std::string_view &rest, std::string_view &name, std::string &value) {
    rest = detail::trim(rest);
    if (!rest.starts_with(';')) return false;
    rest = detail::trim(rest.substr(1));
    const auto equals = rest.find('=');
    if (equals == std::string_view::npos) return false;
    name = detail::trim(rest.substr(0, equals));
    rest = rest.substr(equals + 1);
    if (rest.starts_with('"')) {
        const auto close = rest.find('"', 1);
        if (close == std::string_view::npos) return false;
        value = rest.substr(1, close - 1);
        rest.remove_prefix(close + 1);
    } else {
        const auto end = rest.find(';');
        value = detail::trim(rest.substr(0, end));
        rest.remove_prefix(end == std::string_view::npos ? rest.size() : end);
    }
    return true;
}

// Browsers write a quote and line breaks inside a name as %22, %0D and %0A.
std::string unescape(std::string_view text) {
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto code = text.substr(i, 3);
        if (code == "%22") out += '"', i += 2;
        else if (code == "%0D") out += '\r', i += 2;
        else if (code == "%0A") out += '\n', i += 2;
        else out += text[i];
    }
    return out;
}

// The header lines of one part; false unless they name a form field.
bool part_header(std::string_view lines, Part &part) {
    bool named = false;
    part = {};
    while (!lines.empty()) {
        const auto end = lines.find("\r\n");
        const auto line = lines.substr(0, end);
        lines.remove_prefix(end == std::string_view::npos ? lines.size() : end + 2);
        const auto colon = line.find(':');
        if (colon == std::string_view::npos) return false;
        const auto field = line.substr(0, colon), value = detail::trim(line.substr(colon + 1));
        if (detail::iequals(field, "content-type")) part.content_type = value;
        if (!detail::iequals(field, "content-disposition")) continue;
        const auto semicolon = value.find(';');
        if (!detail::iequals(detail::trim(value.substr(0, semicolon)), "form-data")) return false;
        std::string_view rest = semicolon == std::string_view::npos ? std::string_view{} : value.substr(semicolon), name;
        std::string text;
        while (parameter(rest, name, text)) {
            if (detail::iequals(name, "name")) part.name = unescape(text), named = true;
            else if (detail::iequals(name, "filename")) part.filename = unescape(text);
        }
    }
    return named;
}
} // namespace

namespace detail {

std::string multipart_boundary(std::string_view content_type) {
    const auto semicolon = content_type.find(';');
    if (semicolon == std::string_view::npos || !iequals(trim(content_type.substr(0, semicolon)), "multipart/form-data")) return {};
    std::string_view rest = content_type.substr(semicolon), name;
    std::string value;
    while (parameter(rest, name, value))
        if (iequals(name, "boundary")) return value.size() <= 70 && value.find_first_of("\r\n") == std::string::npos ? value : std::string();
    return {};
}

MultipartDecoder::Event MultipartDecoder::next(Part &part, std::string &piece) {
    while (true) {
        switch (state_) {
        case State::preamble: {
            const auto at = buffer_.find(delimiter_);
            if (at == std::string::npos) { // keep only what may be the start of the delimiter
                if (buffer_.size() >= delimiter_.size()) buffer_.erase(0, buffer_.size() - delimiter_.size() + 1);
                return Event::need_more;
            }
            buffer_.erase(0, at + delimiter_.size());
            state_ = State::delimiter;
            break;
        }
        case State::delimiter: { // "--" ends the body, else white space and a line break start a part
            if (buffer_.size() < 2) return Event::need_more;
            if (buffer_.starts_with("--")) { state_ = State::done; buffer_.clear(); return Event::done; }
            const auto end = buffer_.find("\r\n");
            const auto padding = std::string_view(buffer_).substr(0, end);
            if (end == std::string::npos) return padding.size() > max_padding + 1 ? Event::error : Event::need_more; // +1: the "\r" of a cut line break
            if (padding.size() > max_padding || padding.find_first_not_of(" \t") != std::string_view::npos) return Event::error;
            buffer_.erase(0, end); // the line break stays, so that a part without headers ends in "\r\n\r\n" too
            state_ = State::header;
            break;
        }
        case State::header: {
            const auto end = buffer_.find("\r\n\r\n");
            if (end == std::string::npos) return buffer_.size() > max_part_header + 3 ? Event::error : Event::need_more; // +3: a cut "\r\n\r\n"
            if (end > max_part_header || end < 2 || !part_header(std::string_view(buffer_).substr(2, end - 2), part)) return Event::error;
            buffer_.erase(0, end + 4);
            state_ = State::data;
            return Event::header;
        }
        case State::data: {
            const auto at = buffer_.find(delimiter_);
            if (at == 0) {
                buffer_.erase(0, delimiter_.size());
                state_ = State::delimiter;
                return Event::part_end;
            }
            // Without the delimiter in sight, its length less one is held back: it may be cut in two.
            const auto n = at != std::string::npos ? at : buffer_.size() >= delimiter_.size() ? buffer_.size() - delimiter_.size() + 1 : 0;
            if (!n) return Event::need_more;
            piece.append(buffer_, 0, n);
            buffer_.erase(0, n);
            return Event::data;
        }
        case State::done: return Event::done;
        }
    }
}

} // namespace detail

std::vector<Part> Request::multipart() const {
    const std::string boundary = detail::multipart_boundary(header("content-type"));
    if (boundary.empty()) throw BadRequest("itda: not a multipart/form-data body");
    detail::MultipartDecoder decoder(boundary);
    decoder.feed(body);
    std::vector<Part> parts;
    Part part;
    std::string piece;
    while (true) {
        switch (decoder.next(part, piece)) {
        case detail::MultipartDecoder::Event::header: parts.push_back(part); piece.clear(); break;
        case detail::MultipartDecoder::Event::data: break;
        case detail::MultipartDecoder::Event::part_end: parts.back().data = std::exchange(piece, {}); break;
        case detail::MultipartDecoder::Event::done: return parts;
        case detail::MultipartDecoder::Event::need_more: case detail::MultipartDecoder::Event::error: throw BadRequest("itda: bad multipart body");
        }
    }
}

struct Multipart::State {
    detail::MultipartDecoder decoder;
    Body body;
    bool inside = false, done = false; // inside a part's data

    // The next thing the decoder has to say, reading more of the body as needed.
    Task<detail::MultipartDecoder::Event> step(Part &part, std::string &piece) {
        while (true) {
            const auto event = decoder.next(part, piece);
            if (event == detail::MultipartDecoder::Event::error) throw Error(400, "bad multipart body");
            if (event != detail::MultipartDecoder::Event::need_more) co_return event;
            const auto more = co_await body.next();
            if (!more) throw Error(400, "the multipart body ended early");
            decoder.feed(*more);
        }
    }
};

Multipart::Multipart(const Request &request, Body body) {
    const std::string boundary = detail::multipart_boundary(request.header("content-type"));
    if (boundary.empty()) throw Error(400, "not a multipart/form-data body");
    state_ = std::unique_ptr<State>(new State{detail::MultipartDecoder(boundary), std::move(body)});
}
Multipart::Multipart(Multipart &&) noexcept = default;
Multipart::~Multipart() = default;

Task<std::optional<std::string>> Multipart::read() {
    if (!state_->inside) co_return std::nullopt;
    Part part;
    std::string piece;
    if (co_await state_->step(part, piece) == detail::MultipartDecoder::Event::data) co_return std::move(piece);
    state_->inside = false; // part_end
    co_return std::nullopt;
}

Task<std::optional<Part>> Multipart::next() {
    while (state_->inside) co_await read();
    if (state_->done) co_return std::nullopt;
    Part part;
    std::string piece;
    if (co_await state_->step(part, piece) == detail::MultipartDecoder::Event::header) {
        state_->inside = true;
        co_return std::move(part);
    }
    state_->done = true;
    while (co_await state_->body.next()) {} // what follows the last part; read, so that the connection can be used again
    co_return std::nullopt;
}

} // namespace ieum::itda::http
