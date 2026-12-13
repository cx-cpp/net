# 10. 서비스에 올리기

로그인 쿠키, 요청 기록, 파일 업로드 폼을 가진 서버를 만듭니다. 각 기능의 자세한 설명은 [서비스에서 쓰는 기능](../usage/12-service.md)에 있습니다.

## 코드

```cpp
#include <ieum/itda/http.hpp>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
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

// /files 아래는 로그인한 사람만 씁니다. 실제 서비스에서는 쿠키의 값을 세션 저장소에서 확인하세요.
std::optional<Response> require_login(http::Request request) {
    if (request.path().starts_with("/files") && request.cookie("session") != "secret-token")
        return Response::text("login first\n", 401);
    return std::nullopt;
}

Response login(http::Request request) {
    if (request.body != "password=1234") return Response::text("wrong password\n", 401);
    Response response = Response::text("ok\n");
    response.set_cookie({.name = "session", .value = "secret-token", .max_age = std::chrono::hours(1)});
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
    http::Router router;
    router.use(log);
    router.use(require_login);
    router.get("/", page);
    router.post("/login", login);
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
$ curl -c jar -d password=1234 localhost:8080/login
ok
$ curl -b jar -F file=@note.txt localhost:8080/files
saved:
note.txt
$ curl -b jar localhost:8080/files/note.txt
hello
```

브라우저에서 업로드 폼을 쓰려면 먼저 로그인 쿠키가 있어야 합니다. 위 예제에는 로그인 페이지가 없으므로 `curl`로 확인하세요.

## 올리기 전에

| 항목 | 할 일 |
|---|---|
| HTTPS | 인증서를 지정하거나 [nginx 뒤에서](05-https.md#nginx-뒤에서-실행하기) 실행하세요. https라면 쿠키에 `.secure = true`를 넣으세요. |
| 비밀번호 | 코드에 적지 마세요. 해시로 저장하고 비교는 전용 라이브러리를 쓰세요. itda에는 없습니다. |
| 세션 | 무작위 값을 만들어 저장소에서 확인하세요. |
| 요청 수 제한 | itda에는 없습니다. 로그인처럼 반복 시도를 막아야 하는 곳은 nginx의 `limit_req` 등을 쓰세요. |
| 종료 | `Ctrl+C`나 SIGTERM을 받으면 처리 중인 요청을 마치고 종료합니다. |
| 시간 제한 | [`Timeouts::handler`](../usage/04-http-server.md#핸들러-실행-시간-제한)를 서비스에 맞게 정하세요. |

---

- 이전: [9. 다른 서버 호출하기](09-client.md)
- 목차: [서버 만들기 가이드](README.md)
