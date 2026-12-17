#pragma once
#include <concepts>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

// ITDA_JSON(User, name, age) after a struct, in its namespace, lets it go to and from JSON: Json(user), json.as<User>(),
// Request::json<User>() and Response::json(user). Every listed member must be there, except a std::optional one; others are ignored.
// Members may be bool, numbers, std::string, Json, std::vector, std::optional, std::map<std::string, T> and other such structs.
#define ITDA_JSON(ItdaType, ...)                                                                                                   \
    inline void itda_to_json(::ieum::itda::Json &json, const ItdaType &value) {                                                        \
        json = ::ieum::itda::Json::object();                                                                                       \
        ITDA_JSON_EACH(ITDA_JSON_WRITE, __VA_ARGS__)                                                                               \
    }                                                                                                                              \
    inline void itda_from_json(const ::ieum::itda::Json &json, ItdaType &value, const std::string &path) {                              \
        json.expect(::ieum::itda::Json::Type::object, path);                                                                       \
        ITDA_JSON_EACH(ITDA_JSON_READ, __VA_ARGS__)                                                                                \
    }
#define ITDA_JSON_WRITE(member) json.write_member(#member, value.member);
#define ITDA_JSON_READ(member) json.read_member(#member, value.member, path);
#define ITDA_JSON_EACH(macro, ...) __VA_OPT__(ITDA_JSON_EXPAND(ITDA_JSON_STEP(macro, __VA_ARGS__)))
#define ITDA_JSON_STEP(macro, first, ...) macro(first) __VA_OPT__(ITDA_JSON_AGAIN ITDA_JSON_PARENS(macro, __VA_ARGS__))
#define ITDA_JSON_AGAIN() ITDA_JSON_STEP
#define ITDA_JSON_PARENS ()
#define ITDA_JSON_EXPAND(...) ITDA_JSON_EXPAND2(ITDA_JSON_EXPAND2(ITDA_JSON_EXPAND2(ITDA_JSON_EXPAND2(__VA_ARGS__))))
#define ITDA_JSON_EXPAND2(...) ITDA_JSON_EXPAND1(ITDA_JSON_EXPAND1(ITDA_JSON_EXPAND1(ITDA_JSON_EXPAND1(__VA_ARGS__))))
#define ITDA_JSON_EXPAND1(...) __VA_ARGS__

namespace ieum::itda {

class Json;

namespace detail {
template <class T> concept JsonStruct = requires(Json &json, const Json &from, T &value, const std::string &path) {
    itda_to_json(json, std::as_const(value));
    itda_from_json(from, value, path);
};
template <class T> inline constexpr bool is_vector = false;
template <class T, class A> inline constexpr bool is_vector<std::vector<T, A>> = true;
template <class T> inline constexpr bool is_optional = false;
template <class T> inline constexpr bool is_optional<std::optional<T>> = true;
template <class T> inline constexpr bool is_string_map = false;
template <class T, class C, class A> inline constexpr bool is_string_map<std::map<std::string, T, C, A>> = true;
template <class T> concept JsonConvertible = JsonStruct<T> || is_vector<T> || is_optional<T> || is_string_map<T>;
} // namespace detail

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
    // An array or object as it is, moved in rather than rebuilt member by member as the template below would.
    Json(Array items) : value_(std::move(items)) {}
    Json(Object members) : value_(std::move(members)) {}
    // A struct named in ITDA_JSON, or a std::vector, std::optional or std::map<std::string, T> of anything a Json is built from.
    template <detail::JsonConvertible T> Json(const T &value) {
        if constexpr (detail::JsonStruct<T>) itda_to_json(*this, value);
        else if constexpr (detail::is_optional<T>) { if (value) *this = Json(*value); }
        else if constexpr (detail::is_vector<T>) {
            Array items;
            items.reserve(value.size());
            for (const auto &item : value) items.push_back(Json(item));
            value_ = std::move(items);
        }
        else { *this = object(); for (const auto &[key, item] : value) (*this)[key] = Json(item); }
    }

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

    // The value as a T: anything listed at ITDA_JSON. Throws std::invalid_argument naming the place, e.g. "itda: JSON .items[2].name:
    // expected a string", for a missing member, another type or a number that does not fit.
    template <class T> T as() const {
        T value{};
        read_into(value, {});
        return value;
    }

    std::string dump(int indent = -1) const; // compact by default; indent >= 0 pretty-prints with that many spaces

    friend bool operator==(const Json &a, const Json &b) { return a.value_ == b.value_; }

    // Used by ITDA_JSON.
    void expect(Type wanted, const std::string &path) const { if (type() != wanted) mismatch(path, wanted); }
    template <class T> void write_member(const char *name, const T &value) {
        if constexpr (detail::is_optional<T>) { if (!value) return; }
        (*this)[std::string_view(name)] = Json(value);
    }
    template <class T> void read_member(const char *name, T &value, const std::string &path) const {
        const std::string at = path + "." + name;
        if (!contains(name)) {
            if constexpr (detail::is_optional<T>) { value.reset(); return; }
            else fail(at, "is missing");
        }
        (*this)[std::string_view(name)].read_into(value, at);
    }

private:
    [[noreturn]] static void fail(const std::string &path, const std::string &what) {
        throw std::invalid_argument("itda: JSON " + (path.empty() ? std::string("value") : path) + ": " + what);
    }
    [[noreturn]] static void mismatch(const std::string &path, Type wanted) {
        static constexpr const char *names[] = {"null", "a boolean", "a whole number", "a number", "a string", "an array", "an object"};
        fail(path, std::string("expected ") + names[static_cast<int>(wanted)]);
    }
    template <class T> void read_into(T &value, const std::string &path) const {
        if constexpr (std::same_as<T, Json>) value = *this;
        else if constexpr (std::same_as<T, bool>) { expect(Type::boolean, path); value = as_bool(); }
        else if constexpr (std::integral<T>) {
            if (!is_number()) mismatch(path, Type::integer);
            const std::int64_t whole = as_int(INT64_MIN);
            if (static_cast<double>(whole) != as_double()) mismatch(path, Type::integer);
            if (!std::in_range<T>(whole)) fail(path, "number out of range");
            value = static_cast<T>(whole);
        } else if constexpr (std::floating_point<T>) {
            if (!is_number()) mismatch(path, Type::real);
            value = static_cast<T>(as_double());
        } else if constexpr (std::same_as<T, std::string>) { expect(Type::string, path); value = as_string(); }
        else if constexpr (detail::is_optional<T>) {
            if (is_null()) value.reset();
            else read_into(value.emplace(), path);
        } else if constexpr (detail::is_vector<T>) {
            expect(Type::array, path);
            value.clear();
            for (std::size_t i = 0; i < size(); ++i) {
                typename T::value_type item{};
                (*this)[i].read_into(item, path + "[" + std::to_string(i) + "]");
                value.push_back(std::move(item));
            }
        } else if constexpr (detail::is_string_map<T>) {
            expect(Type::object, path);
            value.clear();
            for (const auto &[key, item] : members()) item.read_into(value[key], path + "." + key);
        } else {
            static_assert(detail::JsonStruct<T>, "itda: describe the type with ITDA_JSON(Type, members...)");
            itda_from_json(*this, value, path);
        }
    }

    std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, Array, Object> value_;
};

inline Json::Json(std::initializer_list<std::pair<std::string, Json>> members) : value_(Object{}) {
    for (const auto &member : members) std::get<Object>(value_).insert_or_assign(member.first, member.second);
}

} // namespace ieum::itda
