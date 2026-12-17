# 11. 개인 파일 서버

브라우저에서 로그인해 파일을 올리고, 목록을 보고, 내려받고, 지우는 서버를 빈 폴더에서 시작해 만듭니다. 파일은 사용자마다 따로 저장하고, 계정은 서버를 다시 시작해도 남습니다.

## 1. 프로젝트 만들기

```sh
sudo apt-get install -y g++ cmake git libssl-dev   # Ubuntu 기준, 한 번만
mkdir myfiles && cd myfiles
```

이 폴더에 `CMakeLists.txt`를 만드세요.

```cmake
cmake_minimum_required(VERSION 3.22)
project(myfiles LANGUAGES CXX)

include(FetchContent)
FetchContent_Declare(ieum GIT_REPOSITORY https://github.com/ieum-cpp/ieum.git GIT_TAG v0.4.0)
set(ITDA_TLS ON)
FetchContent_MakeAvailable(ieum)

add_executable(myfiles main.cpp)
target_link_libraries(myfiles PRIVATE ieum::itda ieum::itda_tls)
```

### 첫 빌드

서버 코드를 쓰기 전에 빈 `main.cpp`로 한 번 빌드합니다. 이때 itda를 내려받아 컴파일하므로 시간이 걸립니다.

```sh
echo 'int main() {}' > main.cpp
cmake -S . -B build -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build -j
```

오류 없이 끝나면 itda의 헤더를 쓸 수 있습니다. `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`은 편집기가 헤더를 찾게 해 줍니다.

## 2. 서버 코드

`main.cpp`의 내용을 아래 코드로 바꾸세요.

```cpp
#include <ieum/itda/http.hpp>
#include <ieum/itda/password.hpp>
#include <ieum/itda/tls.hpp>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;
namespace fs = std::filesystem;
using http::Response;
using itda::Json;

// 계정. users.json에 {"이름": "비밀번호 해시"} 모양으로 저장합니다.
struct Users {
    std::mutex mutex;
    Json table = Json::object();
};

std::string env(const char *name, const std::string &fallback = {}) {
    const char *value = std::getenv(name);
    return value ? value : fallback;
}

// 사용자 이름은 폴더 이름이 되므로 영문 소문자와 숫자만 받습니다.
bool good_user(const std::string &name) {
    return !name.empty() && name.size() <= 32 && name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") == std::string::npos;
}

// 파일 이름은 클라이언트가 보낸 값이므로 폴더를 벗어날 수 없는 것만 받습니다.
bool good_file(const std::string &name) {
    if (name.empty() || name.size() > 200 || name.front() == '.') return false;
    for (const unsigned char c : name)
        if (c < 0x20 || c == '/' || c == '\\') return false;
    return true;
}

// 로그인한 사용자의 폴더. 로그인하지 않았으면 비어 있습니다.
std::optional<fs::path> folder_of(const http::Request &request, const http::Sessions &sessions) {
    const auto session = sessions.get(request);
    if (!session) return std::nullopt;
    return fs::path("uploads") / (*session)["name"].as_string();
}

itda::Async<Response> signup(http::Request request, itda::State<Users> users) {
    const std::string name = request.form("name"), password = request.form("password");
    if (env("INVITE").empty() || request.form("invite") != env("INVITE")) co_return Response::text("wrong invite code\n", 403);
    if (!good_user(name) || password.size() < 8) co_return Response::text("name: a-z 0-9, password: 8 or more\n", 400);
    const std::string hash = co_await itda::hash_password(password);
    const std::lock_guard lock(users->mutex); // co_await 뒤에서 잠급니다
    if (users->table.contains(name)) co_return Response::text("name taken\n", 409);
    users->table[name] = hash;
    std::ofstream("users.json.tmp") << users->table.dump(2);
    fs::rename("users.json.tmp", "users.json"); // 쓰다가 꺼져도 이전 파일이 남습니다
    co_return Response::text("created\n", 201);
}

itda::Async<Response> login(http::Request request, itda::State<Users> users, http::Sessions sessions) {
    const std::string name = request.form("name");
    std::string hash; // 없는 사용자면 빈 문자열: 걸리는 시간이 같습니다
    {
        const std::lock_guard lock(users->mutex);
        // 없는 이름에 []를 쓰면 빈 항목이 생기므로 먼저 확인합니다
        if (users->table.contains(name)) hash = users->table[name].as_string();
    }
    if (!co_await itda::verify_password(request.form("password"), hash)) co_return Response::text("wrong name or password\n", 401);
    fs::create_directories(fs::path("uploads") / name);
    Response response = Response::text("ok\n");
    sessions.start(response, Json{{"name", name}});
    co_return response;
}

Response logout(http::Request request, http::Sessions sessions) {
    Response response = Response::text("bye\n");
    sessions.end(request, response);
    return response;
}

Response list(http::Request request, http::Sessions sessions) {
    Json files = Json::array();
    for (const auto &entry : fs::directory_iterator(folder_of(request, sessions).value())) {
        const std::string name = entry.path().filename().string();
        if (good_file(name)) files.push_back(Json{{"name", name}, {"size", entry.file_size()}});
    }
    return Response::json(files);
}

itda::Async<Response> upload(http::Request request, http::Body body, http::Sessions sessions) {
    static std::atomic<unsigned> counter;
    const fs::path folder = folder_of(request, sessions).value();
    http::Multipart form(request, std::move(body));
    std::string saved;
    while (auto part = co_await form.next()) {
        if (!good_file(part->filename)) continue;
        // 다 받을 때까지 '.'으로 시작하는 임시 이름에 씁니다. 목록에 나오지 않습니다.
        const fs::path partial = folder / (".part-" + std::to_string(counter++));
        try {
            std::ofstream file(partial, std::ios::binary);
            while (auto piece = co_await form.read()) file << *piece;
            file.close();
            if (!file) throw http::Error(500, "could not save");
            fs::rename(partial, folder / part->filename);
        } catch (...) {
            std::error_code ignored;
            fs::remove(partial, ignored); // 끊긴 업로드의 조각을 지웁니다
            throw;
        }
        saved += part->filename + "\n";
    }
    co_return Response::text("saved:\n" + saved);
}

// 주소의 파일 이름은 %XX로 옵니다. 푼 다음에 검사합니다.
fs::path target(const http::Request &request, const http::Sessions &sessions) {
    const std::string name = http::url_decode(request.param("name"));
    const fs::path path = folder_of(request, sessions).value() / name;
    if (!good_file(name) || !fs::is_regular_file(path)) throw http::Error(404, "no such file");
    return path;
}

Response download(http::Request request, http::Sessions sessions) {
    Response response = Response::file(target(request, sessions).string());
    response.headers.push_back({"Content-Disposition", "attachment"}); // 올린 HTML이 이 사이트에서 실행되지 않게
    return response;
}

Response erase(http::Request request, http::Sessions sessions) {
    fs::remove(target(request, sessions));
    return Response::text("deleted\n");
}

const char *const page = R"html(<!doctype html><meta charset="utf-8"><meta name="viewport" content="width=device-width">
<title>내 파일</title>
<form id="account">
  <input name="name" placeholder="이름" required> <input name="password" type="password" placeholder="비밀번호" required>
  <button name="go" value="login">로그인</button>
  <input name="invite" placeholder="초대 코드(가입할 때만)"> <button name="go" value="signup">가입</button>
</form>
<div id="files" hidden>
  <input type="file" id="pick" multiple> <button id="up">올리기</button> <button id="out">로그아웃</button>
  <ul id="list"></ul>
</div>
<p id="note"></p>
<script>
const $ = id => document.getElementById(id), note = text => $('note').textContent = text;
async function show() {
  const answer = await fetch('/api/files');
  $('account').hidden = answer.ok;
  $('files').hidden = !answer.ok;
  if (!answer.ok) return;
  $('list').replaceChildren(...(await answer.json()).map(file => {
    const item = document.createElement('li'), link = document.createElement('a'), remove = document.createElement('button');
    link.href = '/api/files/' + encodeURIComponent(file.name);
    link.textContent = file.name;
    remove.textContent = '삭제';
    remove.onclick = async () => { await fetch(link.href, {method: 'DELETE'}); show(); };
    item.append(link, ' (' + file.size + ' bytes) ', remove);
    return item;
  }));
}
$('account').onsubmit = async event => {
  event.preventDefault();
  const answer = await fetch('/api/' + event.submitter.value, {method: 'POST', body: new URLSearchParams(new FormData($('account')))});
  note(await answer.text());
  show();
};
$('up').onclick = async () => {
  const form = new FormData();
  for (const file of $('pick').files) form.append('file', file);
  note('올리는 중...');
  note(await (await fetch('/api/files', {method: 'POST', body: form})).text());
  show();
};
$('out').onclick = async () => { await fetch('/api/logout', {method: 'POST'}); note(''); show(); };
show();
</script>)html";

int main() {
    const itda::State<Users> users;
    if (std::ifstream file("users.json"); file)
        users->table = Json::parse(std::string(std::istreambuf_iterator<char>(file), {}));

    const std::string certificate = env("CERT"), key = env("KEY");
    const bool https = !certificate.empty();
    const http::Sessions sessions({.secure = https});

    http::Router router;
    router.use("/api/login", http::rate_limit({.requests = 10, .per = std::chrono::minutes(1)}));
    router.use("/api/signup", http::rate_limit({.requests = 10, .per = std::chrono::minutes(1)}));
    router.use("/api/files", [sessions](const http::Request &request) -> std::optional<Response> {
        if (!sessions.get(request)) return Response::text("login first\n", 401);
        return std::nullopt;
    });
    router.get("/", [] { return Response::html(page); });
    router.post("/api/signup", signup, users);
    router.post("/api/login", login, users, sessions);
    router.post("/api/logout", logout, sessions);
    router.get("/api/files", list, sessions);
    router.post("/api/files", upload, sessions);
    router.get("/api/files/*name", download, sessions);
    router.del("/api/files/*name", erase, sessions);

    http::Options options{.host = env("HOST", "127.0.0.1"), .port = 8080, .threads = 4};
    options.limits.max_streamed_body = 1024 * 1024 * 1024; // 한 번에 올리는 크기 1 GiB까지
    options.certificate = certificate;
    options.private_key = key;
    options.monitor.log = http::access_log();
    http::run(options, router);
}
```

## 3. 빌드와 실행

```sh
cmake --build build -j
INVITE=friend-code ./build/myfiles
```

브라우저에서 `http://localhost:8080/`을 열고 이름, 비밀번호, 초대 코드(`friend-code`)를 적어 가입한 뒤 로그인하세요. `INVITE`를 주지 않으면 아무도 가입할 수 없습니다. 같은 이름의 파일을 다시 올리면 덮어씁니다.

## 4. 확인

다른 터미널에서 명령으로도 확인할 수 있습니다.

```console
$ curl -d 'name=kim&password=open-sesame&invite=friend-code' localhost:8080/api/signup
created
$ curl -c jar -d 'name=kim&password=open-sesame' localhost:8080/api/login
ok
$ echo hello > note.txt
$ curl -b jar -F file=@note.txt localhost:8080/api/files
saved:
note.txt
$ curl -b jar localhost:8080/api/files
[{"name":"note.txt","size":6}]
$ curl -b jar localhost:8080/api/files/note.txt
hello
$ curl -b jar -X DELETE localhost:8080/api/files/note.txt
deleted
$ curl localhost:8080/api/files
login first
```

## 5. 코드가 하는 일

| 부분 | 하는 일 | 자세한 설명 |
|---|---|---|
| `router.use("/api/files", ...)` | 로그인하지 않은 요청을 파일 기능 앞에서 막습니다. | [미들웨어](../usage/12-service.md#미들웨어) |
| `http::rate_limit` | 비밀번호와 초대 코드를 계속 시도하지 못하게 합니다. | [요청 수 제한](../usage/12-service.md#요청-수-제한) |
| `hash_password` | 비밀번호를 그대로 저장하지 않습니다. | [비밀번호](../usage/12-service.md#비밀번호) |
| `http::Sessions` | 로그인 상태를 서버 메모리에 둡니다. 다시 시작하면 다시 로그인해야 합니다. | [세션](../usage/12-service.md#세션) |
| `http::Multipart` | 파일을 메모리에 모으지 않고 받는 대로 씁니다. | [4. 파일 업로드](04-file-upload.md) |
| `good_user`, `good_file` | 클라이언트가 보낸 이름으로 다른 폴더에 접근하지 못하게 합니다. | |

## 6. HTTPS

기본 설정은 이 컴퓨터(`127.0.0.1`)에서만 접속됩니다. 다른 컴퓨터에서 쓰려면 HTTPS를 켜세요. 암호 없이 `HOST`만 열면 비밀번호가 그대로 전송됩니다.

[시험용 인증서](05-https.md#시험용-인증서)를 만든 뒤 실행합니다.

```sh
CERT=cert.pem KEY=key.pem HOST=0.0.0.0 INVITE=friend-code ./build/myfiles
```

`https://서버주소:8080/`으로 접속합니다. 시험용 인증서는 브라우저가 경고합니다. 도메인이 있으면 Let's Encrypt 같은 곳에서 받은 인증서를 지정하거나 [nginx 뒤에서](05-https.md#nginx-뒤에서-실행하기) 실행하세요.

## 7. 계속 켜 두기

systemd를 쓰는 배포판에서는 `~/.config/systemd/user/myfiles.service`를 만듭니다. 경로와 초대 코드는 자신의 것으로 바꾸세요.

```ini
[Unit]
Description=myfiles

[Service]
WorkingDirectory=%h/myfiles
Environment=INVITE=friend-code
ExecStart=%h/myfiles/build/myfiles
Restart=on-failure

[Install]
WantedBy=default.target
```

```sh
systemctl --user enable --now myfiles
loginctl enable-linger $USER      # 로그아웃해도 계속 실행
journalctl --user -u myfiles -f   # 요청 기록 보기
```

계정은 `users.json`, 파일은 `uploads/`에 있습니다. 이 둘을 백업하세요.

## 더 만들 때

| 하고 싶은 것 | 생각할 것 |
|---|---|
| 가입을 닫기 | `INVITE`를 빼고 다시 시작합니다. |
| 사용자별 용량 제한 | `upload`에서 폴더 크기를 더해 보고 `http::Error(413, ...)`를 던집니다. |
| 사용자가 많아질 때 | `users.json` 대신 데이터베이스를 쓰고, [블로킹 작업](08-performance.md#블로킹-작업-넘기기)으로 넘깁니다. |

---

- 이전: [10. 서비스에 올리기](10-service.md)
- 목차: [서버 만들기 가이드](README.md)
