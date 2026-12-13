# 9. JSON

JSON(JavaScript Object Notation)은 텍스트 기반 데이터 형식입니다. `Json`은 JSON 값 하나를 표현하는 타입이며 외부 라이브러리에 의존하지 않습니다. 헤더는 `<ieum/itda/json.hpp>`입니다.

## 최소 예제

```cpp
#include <ieum/itda/json.hpp>
#include <cstdio>

namespace itda = ieum::itda;

int main() {
    itda::Json user{{"name", "amy"}, {"age", 7}};
    user["tags"].push_back("a");
    const auto parsed = itda::Json::parse(user.dump());
    std::printf("%s\n", parsed["name"].as_string().c_str());
}
```

## 만들기

| 코드 | 값 |
|---|---|
| `Json{{"name", "amy"}, {"age", 7}}` | 객체 |
| `Json::array({1, 2, 3})` | 배열 |
| `Json::object()` | 빈 객체 |
| `json["a"]["b"] = 1` | 없는 객체를 만들며 저장 |
| `json.push_back(값)` | 배열에 추가 |

값의 종류는 null, bool, 정수(`int64`), 실수(`double`), 문자열, 배열, 객체입니다. 복사하면 전체를 복사합니다.

## 읽기

읽기 함수는 예외를 던지지 않습니다. 키가 없거나 타입이 다르면 null 또는 기본값을 반환합니다.

| 함수 | 설명 |
|---|---|
| `as_bool`, `as_int`, `as_double`, `as_string` | 값. 인자로 기본값을 지정합니다. |
| `is_null`, `is_bool`, `is_number`, `is_string`, `is_array`, `is_object`, `type` | 타입 확인 |
| `size()` | 배열 원소 또는 객체 멤버의 수 |
| `contains(key)` | 키 존재 여부 |
| `json["key"]`, `json[3]` (const) | 없으면 null |
| `items()`, `members()` | 배열, 객체 순회 |

## 변환

| 함수 | 설명 |
|---|---|
| `Json::parse(text)` | 문자열을 해석합니다. 실패하면 `std::invalid_argument` |
| `dump()` | 한 줄 문자열 |
| `dump(2)` | 들여쓰기 2칸 |

| 항목 | 동작 |
|---|---|
| 숫자 | 소수점과 지수가 없고 `int64` 범위이면 정수, 그 밖에는 실수 |
| `NaN`, 무한대 | `null`로 출력 |
| 중첩 | 최대 200단계 |
| 중복 키 | 마지막 값 사용 |

## 구조체 변환

구조체 뒤에 `ITDA_JSON(타입, 멤버...)`를 적으면 JSON과 서로 바꿀 수 있습니다. 구조체와 같은 네임스페이스에 적으세요.

```cpp
struct Line { std::string item; int count = 0; std::optional<std::string> note; };
ITDA_JSON(Line, item, count, note)
struct Order { std::string customer; std::vector<Line> lines; };
ITDA_JSON(Order, customer, lines)

Order order = itda::Json::parse(text).as<Order>();
std::string out = itda::Json(order).dump();

itda::http::Response handle(itda::http::Request request) {
    Order order = request.json<Order>();            // 맞지 않으면 400
    return itda::http::Response::json(order, 201);
}
```

- 멤버 타입: `bool`, 정수, 실수, `std::string`, `itda::Json`, `std::vector`, `std::optional`, `std::map<std::string, T>`, `ITDA_JSON`을 적은 다른 구조체.
- 적은 멤버는 모두 있어야 합니다. `std::optional`은 없거나 `null`이면 비우고, 비어 있으면 JSON에 넣지 않습니다. 적지 않은 키는 무시합니다.
- 타입이 다르거나 범위를 넘으면 위치를 알려 주는 `std::invalid_argument`를 던집니다. 예: `itda: JSON .lines[0].count: expected a whole number`
- `enum`과 `private` 멤버는 지원하지 않습니다.

## HTTP와 함께 사용

```cpp
itda::http::Response add_user(itda::http::Request request) {
    const auto body = request.json();   // 잘못된 JSON이면 400
    if (!body.contains("name")) throw itda::http::Error(400, "name is required");
    return itda::http::Response::json(itda::Json{{"hello", body["name"].as_string()}}, 201);
}
```

`request.json()`은 `Content-Type`을 확인하지 않습니다.

## 오류

| 상황 | 예외 |
|---|---|
| `parse` 실패 | `std::invalid_argument` (`itda: bad JSON at offset N: ...`) |
| 객체나 배열이 아닌 값에 `operator[]`로 쓰기 | `std::logic_error` |

## 제한 사항

- 표준 JSON만 지원합니다. 주석과 끝 쉼표를 받지 않습니다.
- 객체의 키는 정렬해 저장합니다.
- 2^63 이상의 정수는 실수로 읽습니다.
- 문자열의 UTF-8 유효성을 검사하지 않습니다.
- 구조체 변환은 `ITDA_JSON`에 멤버를 직접 적어야 합니다. C++20에는 리플렉션이 없습니다.
