# 10. 서비스에 올리기

가입과 로그인, 시도 횟수 제한, 요청 기록, 파일 업로드 폼을 가진 서버를 만듭니다. 비밀번호 해시에 OpenSSL 3이 필요합니다. 각 기능의 자세한 설명은 [서비스에서 쓰는 기능](../usage/12-service.md)에 있습니다.

## 준비

```sh
sudo apt-get install -y g++ cmake git libssl-dev   # Ubuntu 기준, 한 번만
mkdir service && cd service
```

이 폴더에 `CMakeLists.txt`를 만드세요.

```cmake
cmake_minimum_required(VERSION 3.22)
project(myserver LANGUAGES CXX)

include(FetchContent)
FetchContent_Declare(ieum GIT_REPOSITORY https://github.com/ieum-cpp/ieum.git GIT_TAG v0.4.0)
set(ITDA_TLS ON)
FetchContent_MakeAvailable(ieum)

add_executable(myserver main.cpp)
target_link_libraries(myserver PRIVATE ieum::itda ieum::itda_tls)
```

### 첫 빌드

서버 코드를 쓰기 전에 빈 `main.cpp`로 한 번 빌드합니다. 이때 itda를 내려받아 컴파일하므로 시간이 걸립니다.

```sh
echo 'int main() {}' > main.cpp
cmake -S . -B build -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build -j
```

오류 없이 끝나면 itda의 헤더를 쓸 수 있습니다. `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`은 편집기가 헤더를 찾게 해 줍니다.

## 코드

`main.cpp`의 내용을 아래 코드로 바꾸세요.
```cpp
#include <ieum/itda/http.hpp>
#include <ieum/itda/password.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <string>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;
using http::Response;

// 가입한 사용자. 실제 서비스에서는 데이터베이스에 저장하세요.
struct Users {
    std::mutex mutex;
    std::map<std::string, std::string> hashes; // 이름 -> hash_password의 결과
};

itda::Async<Response> signup(http::Request request, itda::State<Users> users) {
    const std::string name = request.form("name"), password = request.form("password");
    if (name.empty() || password.size() < 8) co_return Response::text("name and a password of 8 or more\n", 400);
    const std::string hash = co_await itda::hash_password(password);
    const std::lock_guard lock(users->mutex); // co_await 뒤에서 잠급니다
    if (!users->hashes.emplace(name, hash).second) co_return Response::text("name taken\n", 409);
    co_return Response::text("created\n", 201);
}

itda::Async<Response> login(http::Request request, itda::State<Users> users, http::Sessions sessions) {
    const std::string name = request.form("name");
    std::string hash; // 없는 사용자면 빈 문자열: 걸리는 시간이 같습니다
    {
        const std::lock_guard lock(users->mutex);
        if (const auto found = users->hashes.find(name); found != users->hashes.end()) hash = found->second;
    }
    if (!co_await itda::verify_password(request.form("password"), hash)) co_return Response::text("wrong name or password\n", 401);
    Response response = Response::text("ok\n");
    sessions.start(response, itda::Json{{"name", name}});
    co_return response;
}

Response logout(http::Request request, http::Sessions sessions) {
    Response response = Response::text("bye\n");
    sessions.end(request, response);
    return response;
}

Response page() {
    return Response::html(R"(<!doctype html><meta charset="utf-8"><title>업로드</title>
<form action="/files" method="post" enctype="multipart/form-data">
<input type="file" name="file" multiple> <button>올리기</button></form>)");
}

// 저장할 이름은 직접 검사합니다. 클라이언트가 보낸 값은 믿지 않습니다.
bool safe(const std::string &name) {
    return !name.empty() && name.front() != '.' && name.find_first_of("/\\") == std::string::npos;
}

itda::Async<Response> upload(http::Request request, http::Body body) {
    http::Multipart form(request, std::move(body));
    std::string saved;
    while (auto part = co_await form.next()) {
        if (!safe(part->filename)) continue;
        std::ofstream file("uploads/" + part->filename, std::ios::binary);
        while (auto piece = co_await form.read()) file << *piece;
        if (!file) throw http::Error(500, "could not save");
        saved += part->filename + "\n";
    }
    co_return Response::text("saved:\n" + saved);
}

Response download(http::Request request) {
    const std::string name = request.param("name");
    if (!safe(name)) throw http::Error(404, "no such file");
    return Response::file("uploads/" + name);
}

int main() {
    std::filesystem::create_directories("uploads");
    const itda::State<Users> users;
    const http::Sessions sessions({.secure = false}); // https로 서비스할 때는 이 줄의 옵션을 지우세요

    http::Router router;
    // 가입과 로그인은 주소마다 1분에 10번까지
    router.use(http::rate_limit({.requests = 10, .per = std::chrono::minutes(1), .key = [](const http::Request &r) {
        return r.path() == "/login" || r.path() == "/signup" ? r.remote_address : std::string();
    }}));
    // /files 아래는 로그인한 사람만
    router.use("/files", [sessions](const http::Request &request) -> std::optional<Response> {
        if (!sessions.get(request)) return Response::text("login first\n", 401);
        return std::nullopt;
    });
    router.get("/", page);
    router.post("/signup", signup, users);
    router.post("/login", login, users, sessions);
    router.post("/logout", logout, sessions);
    router.post("/files", upload);
    router.get("/files/*name", download);
    http::run({.port = 8080, .threads = 4, .monitor = {.log = http::access_log()}}, router); // 요청마다 한 줄
}
```

## 빌드와 실행

`main.cpp`를 저장한 뒤 다시 빌드합니다. 코드를 고칠 때마다 이 명령만 실행하면 됩니다.

```sh
cmake --build build -j
./build/myserver
```

## 확인

```console
$ echo hello > note.txt
$ curl -F file=@note.txt localhost:8080/files
login first
$ curl -d 'name=kim&password=open-sesame' localhost:8080/signup
created
$ curl -c jar -d 'name=kim&password=open-sesame' localhost:8080/login
ok
$ curl -b jar -F file=@note.txt localhost:8080/files
saved:
note.txt
$ curl -b jar localhost:8080/files/note.txt
hello
$ curl -b jar -c jar -X POST localhost:8080/logout
bye
```

서버를 실행한 터미널에는 요청마다 한 줄이 남습니다.

```
2026-12-14T03:20:00.123Z 127.0.0.1 POST /login 200 182.031ms HTTP/1.1
```

요청 수와 지연을 모니터링하려면 [메트릭](../usage/12-service.md#메트릭)을 함께 지정하세요.

틀린 비밀번호로 여러 번 시도하면 `{"error":"too many requests"}`(429)가 옵니다.

## 올리기 전에

| 항목 | 할 일 |
|---|---|
| HTTPS | 인증서를 지정하거나 [nginx 뒤에서](05-https.md#nginx-뒤에서-실행하기) 실행하세요. https라면 `Sessions`의 `.secure = false`를 지우세요. |
| 저장 | 예제의 사용자와 세션은 다시 시작하면 사라집니다. 사용자는 데이터베이스에 저장하세요. |
| 프록시 | nginx 뒤에서는 [요청 수 제한](../usage/12-service.md#요청-수-제한)의 `key`를 바꾸세요. |
| 종료 | `Ctrl+C`나 SIGTERM을 받으면 처리 중인 요청을 마치고 종료합니다. |
| 시간 제한 | [`Timeouts::handler`](../usage/04-http-server.md#핸들러-실행-시간-제한)를 서비스에 맞게 정하세요. |

---

- 이전: [9. 다른 서버 호출하기](09-client.md)
- 다음: [11. 개인 파일 서버](11-file-server.md)
- 목차: [서버 만들기 가이드](README.md)
