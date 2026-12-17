#include "ieum/itda/json.hpp"
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <random>
#include <stdexcept>

namespace itda = ieum::itda;

#define CHECK(...) do { if (!(__VA_ARGS__)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #__VA_ARGS__); std::exit(1); } } while (0)

using itda::Json;

bool rejects(std::string_view text) {
    try { Json::parse(text); } catch (const std::invalid_argument &) { return true; }
    return false;
}

void test_parse() {
    const Json j = Json::parse(R"({"name":"amy","age":7,"tall":false,"score":1.5e2,"tags":["a","b"],"none":null,"nested":{"x":[1,[2]]}})");
    CHECK(j.is_object() && j.size() == 7);
    CHECK(j["name"].as_string() == "amy" && j["age"].as_int() == 7 && !j["tall"].as_bool(true) && j["score"].as_double() == 150.0);
    CHECK(j["tags"].size() == 2 && j["tags"][1].as_string() == "b" && j["none"].is_null() && j["nested"]["x"][1][0].as_int() == 2);
    CHECK(j["missing"].is_null() && j["missing"]["deeper"][3].is_null() && j["name"].as_int(9) == 9 && j["age"].as_string("d") == "d");
    CHECK(j.contains("age") && !j.contains("nope") && !Json(3).contains("age"));

    CHECK(Json::parse("  [ ]  ").is_array() && Json::parse("{}").is_object());
    CHECK(Json::parse("0").as_int(5) == 0 && Json::parse("-12").as_int() == -12 && Json::parse("-0").as_int(5) == 0);
    CHECK(Json::parse("9223372036854775807").type() == Json::Type::integer);
    CHECK(Json::parse("9223372036854775808").type() == Json::Type::real);
    CHECK(Json::parse("1e3").type() == Json::Type::real && Json::parse("1e3").as_int() == 1000 && Json::parse("2.5").as_int(7) == 7);
    CHECK(Json::parse("true").as_bool() && Json::parse("null").is_null());

    CHECK(Json::parse(R"("a\"b\\c\/d\n\t\u0041\u00e9\u20ac")").as_string() == "a\"b\\c/d\n\tA\xC3\xA9\xE2\x82\xAC");
    CHECK(Json::parse(R"("\ud83d\ude00")").as_string() == "\xF0\x9F\x98\x80"); // a surrogate pair
    CHECK(Json::parse(R"({"a":1,"a":2})")["a"].as_int() == 2); // the last duplicate wins
}

void test_rejects() {
    for (const char *bad : {"", " ", "{", "[", "[1,]", "[1 2]", "{\"a\"}", "{\"a\":}", "{a:1}", "{\"a\":1,}", "tru", "nul", "01", "1.", ".5", "+1", "1e", "1e+", "--1",
                            "\"abc", "\"\\x\"", "\"\\u12\"", "\"\\ud800\"", "\"\\udc00\"", "\"\\ud800\\u0041\"", "\"a\nb\"", "[1] x", "{} {}", "NaN", "Infinity", "1e999", "'a'"})
        CHECK(rejects(bad));
    CHECK(rejects(std::string(300, '[')) && rejects(std::string(300, '[') + std::string(300, ']'))); // too deep
    CHECK(!rejects(std::string(150, '[') + std::string(150, ']')));
    try { Json::parse("[1, x]"); CHECK(false); } catch (const std::invalid_argument &e) { CHECK(std::string(e.what()).find("offset 4") != std::string::npos); }
}

void test_build_and_dump() {
    Json::Array items{"a", "b"};
    const Json *data = items.data();
    const Json moved(std::move(items));
    CHECK(moved.dump() == R"(["a","b"])" && &moved.items()[0] == data); // taken as it is, not rebuilt
    CHECK(Json(Json::Object{{"k", 1}}).dump() == R"({"k":1})" && Json(std::vector<bool>{true, false}).dump() == "[true,false]");
    Json j{{"name", "amy"}, {"age", 7}, {"ok", true}, {"pi", 3.5}, {"none", nullptr}};
    j["tags"].push_back("a");
    j["tags"].push_back(2);
    j["deep"]["er"] = Json::array({1, 2, 3});
    CHECK(j.dump() == R"({"age":7,"deep":{"er":[1,2,3]},"name":"amy","none":null,"ok":true,"pi":3.5,"tags":["a",2]})");
    CHECK(Json::parse(j.dump()) == j && Json::parse(j.dump(2)) == j);
    CHECK(Json{{"a", Json::array()}, {"b", Json::object()}}.dump(2) == "{\n  \"a\": [],\n  \"b\": {}\n}");
    CHECK(Json::array({1, Json::array({2})}).dump(1) == "[\n 1,\n [\n  2\n ]\n]");
    CHECK(Json("a\"\\\n\t\x01\x1f").dump() == R"("a\"\\\n\t\u0001\u001f")" && Json("\xC3\xA9").dump() == "\"\xC3\xA9\"");
    CHECK(Json(3.0).dump() == "3.0" && Json::parse(Json(3.0).dump()).type() == Json::Type::real && Json(0.1).dump() == "0.1" && Json(1e300).dump().find('e') != std::string::npos);
    CHECK(Json(std::nan("")).dump() == "null" && Json(HUGE_VAL).dump() == "null");
    CHECK(Json(std::uint64_t(18446744073709551615ull)).type() == Json::Type::real && Json(std::uint8_t(200)).as_int() == 200 && Json('a').as_int() == 97);
    CHECK(Json(std::string_view("sv")).as_string() == "sv" && Json(std::string("s")).is_string());

    Json a = Json::array();
    a[3] = 1; // grows with nulls
    CHECK(a.size() == 4 && a[0].is_null() && a[3].as_int() == 1 && a[10].is_null());
    bool threw = false;
    try { Json(5)["key"] = 1; } catch (const std::logic_error &) { threw = true; }
    CHECK(threw);
    CHECK(Json(5).items().empty() && Json(5).members().empty() && j.members().size() == 7);
}

Json random_json(std::mt19937 &rng, int depth) {
    switch (std::uniform_int_distribution<int>(0, depth > 3 ? 4 : 6)(rng)) {
    case 0: return Json();
    case 1: return Json(std::uniform_int_distribution<int>(0, 1)(rng) == 1);
    case 2: return Json(static_cast<std::int64_t>(rng()) * (rng() % 2 ? 1 : -1000));
    case 3: return Json(std::uniform_real_distribution<double>(-1e6, 1e6)(rng));
    case 4: { std::string s; for (int i = rng() % 12; i > 0; --i) s += static_cast<char>(rng() % 3 == 0 ? rng() % 32 : 32 + rng() % 95); return Json(s); }
    case 5: { Json a = Json::array(); for (int i = rng() % 4; i > 0; --i) a.push_back(random_json(rng, depth + 1)); return a; }
    default: { Json o = Json::object(); for (int i = rng() % 4; i > 0; --i) o[std::to_string(rng() % 20)] = random_json(rng, depth + 1); return o; }
    }
}

void test_random() {
    std::mt19937 rng(7);
    for (int i = 0; i < 3000; ++i) {
        const Json j = random_json(rng, 0);
        CHECK(Json::parse(j.dump()) == j);
        CHECK(Json::parse(j.dump(3)) == j);
    }
    for (int i = 0; i < 20000; ++i) { // damaged documents must parse or be rejected, never crash
        std::string text = random_json(rng, 0).dump();
        for (int k = 1 + rng() % 3; k > 0 && !text.empty(); --k) {
            const std::size_t at = rng() % text.size();
            switch (rng() % 3) { case 0: text.erase(at, 1 + rng() % 3); break; case 1: text[at] = static_cast<char>(rng()); break; default: text.insert(at, 1, "{}[],:\"\\0e-."[rng() % 13]); }
        }
        try { Json::parse(text); } catch (const std::invalid_argument &) {}
    }
}

namespace shop {
struct Item { std::string name; int count = 0; std::optional<std::string> note; };
ITDA_JSON(Item, name, count, note)
struct Order { std::uint8_t table = 0; bool paid = false; double total = 0; std::vector<Item> items; std::map<std::string, std::vector<int>> extra; Json raw; };
ITDA_JSON(Order, table, paid, total, items, extra, raw)
} // namespace shop

// The message as<T>() fails with, or "" when it does not.
template <class T> std::string refusal(const char *text) {
    try { Json::parse(text).as<T>(); } catch (const std::invalid_argument &e) { return e.what(); }
    return {};
}

void test_structs() {
    const shop::Order order{.table = 7, .total = 12.5, .items = {{"tea", 2, {}}, {"cake", 1, "no nuts"}}, .extra = {{"a", {1, 2}}}, .raw = Json{{"x", nullptr}}};
    const Json json(order);
    CHECK(json.dump() == R"({"extra":{"a":[1,2]},"items":[{"count":2,"name":"tea"},{"count":1,"name":"cake","note":"no nuts"}],"paid":false,"raw":{"x":null},"table":7,"total":12.5})");
    const auto back = json.as<shop::Order>();
    CHECK(back.table == 7 && !back.paid && back.total == 12.5 && back.items.size() == 2 && !back.items[0].note && back.items[1].note == "no nuts");
    CHECK(back.extra.at("a") == std::vector<int>{1, 2} && back.raw == order.raw);
    CHECK(Json::parse(R"({"name":"a","count":3.0,"note":null,"more":1})").as<shop::Item>().count == 3);
    CHECK(Json::parse("[[1],[]]").as<std::vector<std::vector<int>>>().size() == 2);
    CHECK(Json(std::vector<bool>{true}).dump() == "[true]" && Json(std::optional<int>()).is_null());

    CHECK(refusal<shop::Item>(R"({"name":"a"})") == "itda: JSON .count: is missing");
    CHECK(refusal<shop::Item>(R"({"name":1,"count":1})") == "itda: JSON .name: expected a string");
    CHECK(refusal<shop::Item>(R"({"name":"a","count":1.5})") == "itda: JSON .count: expected a whole number");
    CHECK(refusal<shop::Item>(R"({"name":"a","count":3000000000})") == "itda: JSON .count: number out of range");
    CHECK(refusal<std::vector<shop::Item>>(R"([{"name":"a","count":1},{"name":"b","count":"2"}])") == "itda: JSON [1].count: expected a whole number");
    CHECK(refusal<std::uint8_t>("-1") == "itda: JSON value: number out of range" && refusal<std::uint64_t>("1e300") != "");
    CHECK(refusal<shop::Item>("[]") == "itda: JSON value: expected an object");
}

int main() {
    test_parse();
    test_rejects();
    test_build_and_dump();
    test_random();
    test_structs();
    std::puts("all json tests passed");
}
