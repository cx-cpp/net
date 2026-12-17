#include "ieum/itda/json.hpp"
#include <charconv>
#include <cmath>
#include <stdexcept>

namespace ieum::itda {

namespace {

const Json null_json;
const Json::Array no_items;
const Json::Object no_members;

class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    Json run() {
        Json value = parse_value(0);
        skip_space();
        if (at_ != text_.size()) fail("extra data after the value");
        return value;
    }

private:
    static constexpr int max_depth = 200;

    [[noreturn]] void fail(const char *why) const { throw std::invalid_argument("itda: bad JSON at offset " + std::to_string(at_) + ": " + why); }
    void skip_space() { while (at_ < text_.size() && (text_[at_] == ' ' || text_[at_] == '\t' || text_[at_] == '\n' || text_[at_] == '\r')) ++at_; }
    bool eat(char c) { if (at_ < text_.size() && text_[at_] == c) { ++at_; return true; } return false; }
    void expect(char c, const char *why) { if (!eat(c)) fail(why); }

    Json parse_value(int depth) {
        if (depth > max_depth) fail("nesting is too deep");
        skip_space();
        if (at_ >= text_.size()) fail("unexpected end");
        switch (text_[at_]) {
        case '{': return parse_object(depth);
        case '[': return parse_array(depth);
        case '"': return Json(parse_string());
        case 't': return literal("true", Json(true));
        case 'f': return literal("false", Json(false));
        case 'n': return literal("null", Json());
        default: return parse_number();
        }
    }

    Json literal(std::string_view word, Json value) {
        if (text_.substr(at_, word.size()) != word) fail("unknown literal");
        at_ += word.size();
        return value;
    }

    Json parse_object(int depth) {
        ++at_;
        Json object = Json::object();
        skip_space();
        if (eat('}')) return object;
        while (true) {
            skip_space();
            if (at_ >= text_.size() || text_[at_] != '"') fail("expected a string key");
            std::string key = parse_string();
            skip_space();
            expect(':', "expected ':'");
            object[key] = parse_value(depth + 1);
            skip_space();
            if (eat('}')) return object;
            expect(',', "expected ',' or '}'");
        }
    }

    Json parse_array(int depth) {
        ++at_;
        Json array = Json::array();
        skip_space();
        if (eat(']')) return array;
        while (true) {
            array.push_back(parse_value(depth + 1));
            skip_space();
            if (eat(']')) return array;
            expect(',', "expected ',' or ']'");
        }
    }

    unsigned hex4() {
        if (at_ + 4 > text_.size()) fail("short \\u escape");
        unsigned value = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[at_++];
            value <<= 4;
            if (c >= '0' && c <= '9') value |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') value |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') value |= static_cast<unsigned>(c - 'A' + 10);
            else fail("bad hex digit in \\u escape");
        }
        return value;
    }

    static void utf8(std::string &out, unsigned cp) {
        if (cp < 0x80) out += static_cast<char>(cp);
        else if (cp < 0x800) { out += static_cast<char>(0xC0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { out += static_cast<char>(0xE0 | (cp >> 12)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
        else { out += static_cast<char>(0xF0 | (cp >> 18)); out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
    }

    std::string parse_string() {
        ++at_; // the opening quote
        std::string out;
        while (true) {
            if (at_ >= text_.size()) fail("unterminated string");
            const unsigned char c = static_cast<unsigned char>(text_[at_++]);
            if (c == '"') return out;
            if (c < 0x20) { --at_; fail("control character in string"); }
            if (c != '\\') { out += static_cast<char>(c); continue; }
            if (at_ >= text_.size()) fail("unterminated escape");
            switch (const char e = text_[at_++]) {
            case '"': case '\\': case '/': out += e; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                unsigned cp = hex4();
                if (cp >= 0xD800 && cp < 0xDC00) { // a high surrogate needs a low one right after
                    if (!(eat('\\') && eat('u'))) fail("lone surrogate");
                    const unsigned low = hex4();
                    if (low < 0xDC00 || low > 0xDFFF) fail("bad surrogate pair");
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) fail("lone surrogate");
                utf8(out, cp);
                break;
            }
            default: --at_; fail("bad escape");
            }
        }
    }

    Json parse_number() {
        const std::size_t start = at_;
        eat('-');
        if (eat('0')) {}
        else if (at_ < text_.size() && text_[at_] >= '1' && text_[at_] <= '9') while (at_ < text_.size() && text_[at_] >= '0' && text_[at_] <= '9') ++at_;
        else { at_ = start; fail("unexpected character"); }
        bool whole = true;
        if (eat('.')) {
            whole = false;
            const std::size_t digits = at_;
            while (at_ < text_.size() && text_[at_] >= '0' && text_[at_] <= '9') ++at_;
            if (at_ == digits) fail("digits expected after '.'");
        }
        if (at_ < text_.size() && (text_[at_] == 'e' || text_[at_] == 'E')) {
            whole = false;
            ++at_;
            if (at_ < text_.size() && (text_[at_] == '+' || text_[at_] == '-')) ++at_;
            const std::size_t digits = at_;
            while (at_ < text_.size() && text_[at_] >= '0' && text_[at_] <= '9') ++at_;
            if (at_ == digits) fail("digits expected in the exponent");
        }
        const char *first = text_.data() + start, *last = text_.data() + at_;
        if (whole) {
            std::int64_t integer = 0;
            const auto [end, error] = std::from_chars(first, last, integer);
            if (error == std::errc{} && end == last) return Json(integer);
        }
        double real = 0;
        const auto [end, error] = std::from_chars(first, last, real);
        if (error == std::errc::result_out_of_range || (error == std::errc{} && !std::isfinite(real))) fail("number out of range");
        if (error != std::errc{} || end != last) fail("bad number");
        return Json(real);
    }

    std::string_view text_;
    std::size_t at_ = 0;
};

void escape(std::string &out, const std::string &text) {
    out += '"';
    for (const unsigned char c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) { static constexpr char hex[] = "0123456789abcdef"; out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
            else out += static_cast<char>(c);
        }
    }
    out += '"';
}

void write(std::string &out, const Json &json, int indent, int level) {
    const auto newline = [&](int at) { if (indent >= 0) { out += '\n'; out.append(static_cast<std::size_t>(at * indent), ' '); } };
    switch (json.type()) {
    case Json::Type::null: out += "null"; break;
    case Json::Type::boolean: out += json.as_bool() ? "true" : "false"; break;
    case Json::Type::integer: out += std::to_string(json.as_int()); break;
    case Json::Type::real: {
        const double value = json.as_double();
        if (!std::isfinite(value)) { out += "null"; break; } // JSON has no NaN or infinity
        char buffer[40];
        const auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
        const std::string_view number(buffer, static_cast<std::size_t>(result.ptr - buffer));
        out += number;
        if (number.find_first_of(".eE") == std::string_view::npos) out += ".0"; // stay a real when read back
        break;
    }
    case Json::Type::string: escape(out, json.as_string()); break;
    case Json::Type::array: {
        if (json.size() == 0) { out += "[]"; break; }
        out += '[';
        bool first = true;
        for (const Json &item : json.items()) {
            if (!first) out += ',';
            first = false;
            newline(level + 1);
            write(out, item, indent, level + 1);
        }
        newline(level);
        out += ']';
        break;
    }
    case Json::Type::object: {
        if (json.size() == 0) { out += "{}"; break; }
        out += '{';
        bool first = true;
        for (const auto &[key, value] : json.members()) {
            if (!first) out += ',';
            first = false;
            newline(level + 1);
            escape(out, key);
            out += indent >= 0 ? ": " : ":";
            write(out, value, indent, level + 1);
        }
        newline(level);
        out += '}';
        break;
    }
    }
}

} // namespace

Json Json::parse(std::string_view text) { return Parser(text).run(); }

bool Json::as_bool(bool fallback) const noexcept { return is_bool() ? std::get<bool>(value_) : fallback; }

std::int64_t Json::as_int(std::int64_t fallback) const noexcept {
    if (type() == Type::integer) return std::get<std::int64_t>(value_);
    if (type() == Type::real) {
        const double value = std::get<double>(value_);
        if (value >= -9.2e18 && value <= 9.2e18 && value == std::floor(value)) return static_cast<std::int64_t>(value);
    }
    return fallback;
}

double Json::as_double(double fallback) const noexcept {
    if (type() == Type::real) return std::get<double>(value_);
    if (type() == Type::integer) return static_cast<double>(std::get<std::int64_t>(value_));
    return fallback;
}

std::string Json::as_string(std::string fallback) const { return is_string() ? std::get<std::string>(value_) : std::move(fallback); }

std::size_t Json::size() const noexcept { return is_array() ? std::get<Array>(value_).size() : is_object() ? std::get<Object>(value_).size() : 0; }

bool Json::contains(std::string_view key) const noexcept { return is_object() && std::get<Object>(value_).contains(key); }

Json &Json::operator[](std::string_view key) {
    if (is_null()) value_ = Object{};
    if (!is_object()) throw std::logic_error("itda: Json is not an object");
    auto &object = std::get<Object>(value_);
    const auto found = object.find(key);
    return found != object.end() ? found->second : object.emplace(std::string(key), Json()).first->second;
}

const Json &Json::operator[](std::string_view key) const {
    if (!is_object()) return null_json;
    const auto &object = std::get<Object>(value_);
    const auto found = object.find(key);
    return found != object.end() ? found->second : null_json;
}

Json &Json::operator[](std::size_t index) {
    if (is_null()) value_ = Array{};
    if (!is_array()) throw std::logic_error("itda: Json is not an array");
    auto &array = std::get<Array>(value_);
    if (index >= array.size()) array.resize(index + 1);
    return array[index];
}

const Json &Json::operator[](std::size_t index) const {
    if (!is_array()) return null_json;
    const auto &array = std::get<Array>(value_);
    return index < array.size() ? array[index] : null_json;
}

void Json::push_back(Json item) {
    if (is_null()) value_ = Array{};
    if (!is_array()) throw std::logic_error("itda: Json is not an array");
    std::get<Array>(value_).push_back(std::move(item));
}

const Json::Array &Json::items() const noexcept { return is_array() ? std::get<Array>(value_) : no_items; }
const Json::Object &Json::members() const noexcept { return is_object() ? std::get<Object>(value_) : no_members; }

std::string Json::dump(int indent) const {
    std::string out;
    if ((type() == Type::array || type() == Type::object) && size() > 0) out.reserve(128); // a small document in one allocation
    write(out, *this, indent, 0);
    return out;
}

} // namespace ieum::itda
