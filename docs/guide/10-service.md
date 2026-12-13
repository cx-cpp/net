# 10. 서비스에 올리기

가입과 로그인, 시도 횟수 제한, 요청 기록, 파일 업로드 폼을 가진 서버를 만듭니다. 비밀번호 해시에 OpenSSL 3이 필요합니다. 각 기능의 자세한 설명은 [서비스에서 쓰는 기능](../usage/12-service.md)에 있습니다.

## 빌드 설정

[5. HTTPS와 공개](05-https.md#빌드-설정)처럼 TLS 모듈을 켜고 `ieum::itda_tls`를 링크합니다.

```cmake
set(ITDA_TLS ON)
# ... FetchContent_MakeAvailable 뒤에
target_link_libraries(app PRIVATE ieum::itda_tls)
```

## 코드

```cpp
#include <ieum/itda/http.hpp>
#include <ieum/itda/password.hpp>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <string>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;
using http::Response;

// 모든 요청의 결과를 한 줄씩 남깁니다.
itda::Async<Response> log(http::Request request, http::Next next) {
    const std::string line = request.remote_address + " " + request.method + " " + request.path();
    auto response = co_await next(std::move(request));
    std::printf("%s %d\n", line.c_str(), response.status);
    std::fflush(stdout);
    co_return response;
}

// 가입한 사용자. 실제 서비스에서는 데이터베이스에 저장하세요.
struct Users {
    std::mutex mutex;
    std::map<std::string, std::string> hashes; // 이름 -> hash_password의 결과
};

// 본문 "name=kim&password=..." 에서 값을 꺼냅니다. 예제를 짧게 하려고 퍼센트 디코딩은 하지 않았습니다.
std::string field(const std::string &body, const std::string &name) {
    const std::string all = "&" + body;
    const auto at = all.find("&" + name + "=");
    if (at == std::string::npos) return "";
    const auto start = at + name.size() + 2;
    return all.substr(start, all.find('&', start) - start);
}

itda::Async<Response> signup(http::Request request, itda::State<Users> users) {
    const std::string name = field(request.body, "name"), password = field(request.body, "password");
    if (name.empty() || password.size() < 8) co_return Response::text("name and a password of 8 or more\n", 400);
    const std::string hash = co_await itda::hash_password(password);
    const std::lock_guard lock(users->mutex); // co_await 뒤에서 잠급니다
    if (!users->hashes.emplace(name, hash).second) co_return Response::text("name taken\n", 409);
    co_return Response::text("created\n", 201);
}

itda::Async<Response> login(http::Request request, itda::State<Users> users, http::Sessions sessions) {
    const std::string name = field(request.body, "name");
    std::string hash; // 없는 사용자면 빈 문자열: 걸리는 시간이 같습니다
    {
        const std::lock_guard lock(users->mutex);
        if (const auto found = users->hashes.find(name); found != users->hashes.end()) hash = found->second;
    }
    if (!co_await itda::verify_password(field(request.body, "password"), hash)) co_return Response::text("wrong name or password\n", 401);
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
    router.use(log);
    // 가입과 로그인은 주소마다 1분에 10번까지
    router.use(http::rate_limit({.requests = 10, .per = std::chrono::minutes(1), .key = [](const http::Request &r) {
        return r.path() == "/login" || r.path() == "/signup" ? r.remote_address : std::string();
    }}));
    // /files 아래는 로그인한 사람만
    router.use([sessions](const http::Request &request) -> std::optional<Response> {
        if (request.path().starts_with("/files") && !sessions.get(request)) return Response::text("login first\n", 401);
        return std::nullopt;
    });
    router.get("/", page);
    router.post("/signup", signup, users);
    router.post("/login", login, users, sessions);
    router.post("/logout", logout, sessions);
    router.post("/files", upload);
    router.get("/files/*name", download);
    http::run({.port = 8080, .threads = 4}, router);
}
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
- 목차: [서버 만들기 가이드](README.md)
