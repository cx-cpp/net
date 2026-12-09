#pragma once
#include <concepts>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ieum::itda {

// A JSON value with value semantics. Reading never throws: a missing key or a value of another type gives null or your fallback.
// Object keys are kept sorted. Strings are not checked for valid UTF-8.
class Json {
public:
    enum class Type { null, boolean, integer, real, string, array, object };
    using Array = std::vector<Json>;
    using Object = std::map<std::string, Json, std::less<>>;

    Json() = default;
    Json(std::nullptr_t) {}
    Json(bool value) : value_(value) {}
    template <std::integral T> requires(!std::same_as<T, bool>) Json(T number) {
        if constexpr (std::is_unsigned_v<T>) { if (number > static_cast<std::uint64_t>(INT64_MAX)) { value_ = static_cast<double>(number); return; } }
        value_ = static_cast<std::int64_t>(number);
    }
    template <std::floating_point T> Json(T number) : value_(static_cast<double>(number)) {}
    Json(const char *text) : value_(std::string(text)) {}
    Json(std::string text) : value_(std::move(text)) {}
    Json(std::string_view text) : value_(std::string(text)) {}
    Json(std::initializer_list<std::pair<std::string, Json>> members); // an object: Json{{"name", "amy"}, {"age", 7}}

    static Json array(Array items = {}) { Json json; json.value_ = std::move(items); return json; }
    static Json object() { Json json; json.value_ = Object{}; return json; }
    static Json parse(std::string_view text); // throws std::invalid_argument("itda: bad JSON at offset N: ...")

    Type type() const noexcept { return static_cast<Type>(value_.index()); }
    bool is_null() const noexcept { return type() == Type::null; }
    bool is_bool() const noexcept { return type() == Type::boolean; }
    bool is_number() const noexcept { return type() == Type::integer || type() == Type::real; }
    bool is_string() const noexcept { return type() == Type::string; }
    bool is_array() const noexcept { return type() == Type::array; }
    bool is_object() const noexcept { return type() == Type::object; }

    // Each returns the fallback when the value has another type (as_int also converts a whole-number real).
    bool as_bool(bool fallback = false) const noexcept;
    std::int64_t as_int(std::int64_t fallback = 0) const noexcept;
    double as_double(double fallback = 0) const noexcept;
    std::string as_string(std::string fallback = {}) const;

    std::size_t size() const noexcept; // elements of an array or members of an object, otherwise 0
    bool contains(std::string_view key) const noexcept;
    Json &operator[](std::string_view key);             // turns null into an object and inserts null when the key is missing
    const Json &operator[](std::string_view key) const; // null when missing
    Json &operator[](std::size_t index);                // grows an array (null becomes an array) so the index exists
    const Json &operator[](std::size_t index) const;    // null when out of range
    void push_back(Json item);                          // turns null into an array
    const Array &items() const noexcept;                // empty unless this is an array
    const Object &members() const noexcept;             // empty unless this is an object

    std::string dump(int indent = -1) const; // compact by default; indent >= 0 pretty-prints with that many spaces

    friend bool operator==(const Json &a, const Json &b) { return a.value_ == b.value_; }

private:
    std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, Array, Object> value_;
};

inline Json::Json(std::initializer_list<std::pair<std::string, Json>> members) : value_(Object{}) {
    for (const auto &member : members) std::get<Object>(value_).insert_or_assign(member.first, member.second);
}

} // namespace ieum::itda
