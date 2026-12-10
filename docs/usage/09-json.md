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
- 구조체 자동 변환을 지원하지 않습니다.
