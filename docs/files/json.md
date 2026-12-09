# json.hpp / json.cpp

`itda::Json`: 의존성 없는 JSON 값 타입, 해석기, 출력기. 사용법은 [usage/09](../usage/09-json.md).

## 구성

| 이름 | 역할 |
|---|---|
| `Json` | `std::variant<nullptr_t, bool, int64_t, double, string, Array, Object>` 하나를 가진 값 타입. `Array`는 `std::vector<Json>`, `Object`는 `std::map<std::string, Json, std::less<>>` (`less<>`라서 `string_view`로 찾음) |
| `Json::Type` | 변형(variant)의 순서와 같은 열거형이라 `type()`이 `index()`를 그대로 변환 |
| `Parser` (`json.cpp`의 익명 이름공간) | 재귀 하강 해석기. 깊이 200 제한 |
| `write` (`json.cpp`) | 출력기. `indent < 0`이면 한 줄 |

## 설계 이유

- **읽기가 던지지 않음.** `const` 접근은 없는 키, 범위 밖 인덱스, 다른 타입에서 정적 `null_json`/빈 컨테이너를 돌려줍니다. 요청 본문처럼 믿을 수 없는 입력을 `if`로 일일이 검사하지 않고 `as_string("")` 식으로 읽게 하려는 것입니다. 대신 쓰기(`operator[]` 비-const, `push_back`)가 맞지 않는 타입에는 `std::logic_error`를 던집니다 (프로그래머 실수).
- **정수와 실수를 구분.** 소수점과 지수가 없고 `int64`에 들어가면 정수입니다. 그렇지 않은 큰 정수는 `from_chars(double)`로 읽혀 정밀도를 잃습니다. 출력할 때 정수 값의 실수(`3.0`)는 `.0`을 붙여 다시 읽어도 실수로 남게 합니다.
- **키 순서**: `std::map`이라 정렬됩니다. 출력이 결정적이라 테스트와 비교가 쉽습니다. 입력 순서를 보존하지 않습니다.
- **재귀 형식과 `std::variant`**: `Json`이 완성되기 전에 `std::vector<Json>`과 `std::map<..., Json>`을 변형 항목으로 씁니다. 이 두 컨테이너는 불완전한 형식으로 선언하는 것이 libstdc++에서 되고 표준도 `vector`는 허용합니다. `map`은 표준이 보장하지 않아 **다른 표준 라이브러리에서는 확인하지 못했습니다**.
- **객체 초기화 목록 생성자**는 클래스 밖에서 정의합니다. `std::pair<std::string, Json>`을 쓰려면 `Json`이 완성돼 있어야 하기 때문입니다.
- **서로게이트**: `\uD800..\uDBFF` 뒤에 `\uDC00..\uDFFF`가 바로 와야 하고, 짝 없는 것은 오류입니다. 올바른 UTF-8인지는 검사하지 않습니다 (바이트를 그대로 통과).
- **제어 문자**: 문자열 안의 U+0000–U+001F는 해석할 때 오류, 출력할 때 `\uXXXX`(또는 `\n` 등)로 바꿉니다. 0x7f와 UTF-8 바이트는 그대로 둡니다.

## 알려진 한계

주석과 쉼표 확장 없음, 큰 정수 정밀도 손실, 키 순서 정렬, 입력 크기 제한 없음(해석 비용은 입력 크기에 비례, 재귀는 200단계), 구조체 직렬화 없음.

## 테스트

`tests/test_json.cpp`: [test_json.md](test_json.md).
