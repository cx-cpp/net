# 9. JSON

`#include <ieum/itda/json.hpp>`(또는 `ieum/itda.hpp`)로 `itda::Json`을 씁니다. 외부 라이브러리 없이 이 저장소만으로 동작하는 작은 JSON 값 타입입니다.

## 만들기

```cpp
itda::Json user{{"name", "amy"}, {"age", 7}, {"admin", false}};   // 객체
user["tags"].push_back("a");                                       // 배열은 push_back으로 (없으면 만들어짐)
user["address"]["city"] = "Seoul";                                 // 없는 키는 null로 생기고 객체가 됨
auto list = itda::Json::array({1, 2, 3});
auto empty = itda::Json::object();
```

값은 `null`, `bool`, 정수(`int64`), 실수(`double`), 문자열, 배열, 객체이고 복사하면 깊은 복사입니다(값 의미). 부호 없는 정수가 `int64` 범위를 넘으면 실수로 저장됩니다.

## 읽기: 예외 없이

읽기는 던지지 않습니다. 키가 없거나 타입이 다르면 `null` 또는 내가 준 기본값을 돌려줍니다.

```cpp
auto name = user["name"].as_string();          // "amy"
auto age = user["age"].as_int();               // 7
auto height = user["height"].as_double(170);   // 없으니 기본값 170
auto city = user["address"]["city"].as_string("?");
bool has = user.contains("name");
for (const auto &tag : user["tags"].items()) { /* 배열 순회 */ }
for (const auto &[key, value] : user.members()) { /* 객체 순회, 키 순서는 정렬됨 */ }
```

| 함수 | 설명 |
|---|---|
| `as_bool(기본)`, `as_int(기본)`, `as_double(기본)`, `as_string(기본)` | 타입이 다르면 기본값. `as_int`는 `3.0`처럼 정수인 실수도 받고, `as_double`은 정수도 받습니다 |
| `is_null()`, `is_bool()`, `is_number()`, `is_string()`, `is_array()`, `is_object()`, `type()` | 타입 확인 |
| `size()` | 배열 원소 수 또는 객체 멤버 수, 그 밖에는 0 |
| `contains(key)` | 객체에 키가 있는지 |
| `j["key"]`, `j[3]` (const) | 없으면 `null`을 돌려줍니다 |
| `items()`, `members()` | 배열 원소, 객체 멤버 (다른 타입이면 빈 것) |

쓰기용 `operator[]`(const가 아닌 쪽)는 `null`을 객체나 배열로 바꿔 가며 값을 만듭니다. 이미 다른 타입인 값에 쓰면 `std::logic_error`입니다. `j[5] = 1`처럼 배열 끝을 넘으면 `null`로 채워 늘립니다.

## 문자열로, 문자열에서

```cpp
std::string text = user.dump();        // {"address":{...},"admin":false,...}  한 줄, 키는 정렬
std::string pretty = user.dump(2);     // 들여쓰기 2칸
itda::Json parsed = itda::Json::parse(R"({"a":[1,2.5,"x"]})");   // 잘못되면 std::invalid_argument
```

| 항목 | 동작 |
|---|---|
| 오류 | `std::invalid_argument`, 메시지에 위치가 들어 있습니다: `itda: bad JSON at offset 4: ...` |
| 숫자 | 소수점과 지수가 없고 `int64`에 들어가면 정수, 아니면 실수. 범위를 넘는 실수(`1e999`)는 오류 |
| 실수 출력 | 다시 읽으면 같은 값이 되는 가장 짧은 표기. `3.0`은 `3.0`으로 써서 실수로 남깁니다. `NaN`과 무한대는 JSON에 없어서 `null`로 씁니다 |
| 문자열 | `\uXXXX`와 서로게이트 쌍을 UTF-8로 바꿉니다. 짝 없는 서로게이트와 따옴표 안의 제어 문자는 오류입니다. **UTF-8이 올바른지는 검사하지 않습니다** |
| 깊이 | 중첩은 200단계까지 (넘으면 오류). 재귀 폭탄을 막기 위한 값입니다 |
| 중복 키 | 마지막 값이 남습니다 |
| 뒤에 남은 글자 | `{} x`처럼 값 뒤에 다른 글자가 있으면 오류 |
| 크기 | 입력 크기 제한은 없습니다. 서버에서는 본문이 `max_body_size`(1 MiB)로 제한됩니다 |

## HTTP와 함께

```cpp
http::Router router;
router.post("/users", [](http::Request request) {
        auto body = request.json();                       // 잘못된 JSON이면 std::invalid_argument -> 500
        if (!body.contains("name")) return http::Response::json(Json{{"error", "name is required"}}, 400);
        return http::Response::json(Json{{"hello", body["name"].as_string()}}, 201);
    });
```

| 호출 | 설명 |
|---|---|
| `request.json()` | 본문을 `Json`으로 해석 |
| `Response::json(const Json &, status = 200)` | `dump()`한 본문과 `Content-Type: application/json` |
| `Response::json(문자열, status = 200)` | 이미 만든 문자열을 그대로 |
| `http::get(url)` 뒤 `Json::parse(response.body)` | 클라이언트 응답 해석 |

`Content-Type`을 확인하지 않습니다. 본문이 JSON이 아니면 `request.json()`이 던집니다. 400으로 돌려주고 싶으면 `try`/`catch`로 `std::invalid_argument`를 잡으세요.

## 한계

- 주석, 끝의 쉼표 같은 JSON 확장은 받지 않습니다(표준 JSON만).
- 객체 키 순서는 입력 순서가 아니라 정렬 순서입니다. 같은 키를 두 번 넣으면 하나로 합쳐집니다.
- 큰 정수(2^63 이상)는 실수로 읽혀 정밀도를 잃습니다.
- 구조체와의 자동 변환(직렬화)은 없습니다.
