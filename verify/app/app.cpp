// A small service that uses the features together, written as a user of itda would: chat, file sharing and a notes API over HTTPS.
// usage: itda_verify_app <port> <certificate dir> <file dir>
#include <ieum/itda/compress.hpp>
#include <ieum/itda/http.hpp>
#include <ieum/itda/tls.hpp>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>

using namespace ieum::itda;
using http::Request, http::Response, http::Error;
namespace fs = std::filesystem;

struct Note { int id = 0; std::string text; };
ITDA_JSON(Note, id, text)
struct NewNote { std::string text; };
ITDA_JSON(NewNote, text)

struct App {
    fs::path files;
    std::string self; // https://localhost:port
    http::Group room{};
    std::map<int, std::string> notes{};
    int next_note = 1;
    std::optional<http::Client> mirror{}; // server to server, over HTTP/2
};

constexpr const char *page = R"(<!doctype html><meta charset="utf-8"><title>itda app</title>
<h1>itda app</h1><ul id="log"></ul><input id="say" placeholder="message"><input id="file" type="file">
<script>
const ws = new WebSocket(`wss://${location.host}/chat/browser`, "chat.v1");
const add = text => log.appendChild(document.createElement("li")).textContent = text;
ws.onmessage = e => add(e.data);
say.onchange = () => { ws.send(say.value); say.value = ""; };
file.onchange = async () => add(await (await fetch(`/files/${encodeURIComponent(file.files[0].name)}`, {method: "POST", body: file.files[0]})).text());
</script>)";

Response index() { return Response::html(page); }

Async<> chat(Request request, http::WebSocket socket, State<App> app) {
    const std::string name = request.param("name");
    app->room.add(socket);
    app->room.post(name + " joined");
    while (auto message = co_await socket.receive()) app->room.post(name + ": " + *message);
    app->room.remove(socket);
    app->room.post(name + " left");
}

Response list_notes(State<App> app) {
    std::vector<Note> notes;
    for (const auto &[id, text] : app->notes) notes.push_back({id, text});
    return Response::json(notes);
}
Response add_note(Request request, State<App> app) {
    const std::string text = request.json<NewNote>().text;
    if (text.empty()) throw Error(400, "text is required");
    app->notes[app->next_note] = text;
    return Response::json(Json{{"id", app->next_note++}}, 201);
}
Response delete_note(Request request, State<App> app) {
    if (!app->notes.erase(static_cast<int>(request.param_int("id")))) throw Error(404, "no such note");
    return Response{.status = 204};
}

// A file name that stays inside the directory.
std::string checked(const std::string &name) {
    if (name.empty() || name.front() == '.' || name.find('/') != std::string::npos) throw Error(400, "bad file name");
    return name;
}

Async<Response> upload(Request request, http::Body body, State<App> app) {
    const fs::path target = app->files / checked(request.param("name")), part = target.string() + ".part";
    struct Cleanup { fs::path path; ~Cleanup() { std::error_code ignored; fs::remove(path, ignored); } } cleanup{part}; // also on a broken upload
    std::uint64_t size = 0;
    {
        std::ofstream out(part, std::ios::binary);
        while (auto piece = co_await body.next()) {
            out.write(piece->data(), static_cast<std::streamsize>(piece->size()));
            size += piece->size();
        }
        if (!out) throw Error(507, "could not store the file");
    }
    fs::rename(part, target);
    app->room.post("uploaded " + target.filename().string());
    co_return Response::json(Json{{"name", target.filename().string()}, {"size", static_cast<std::int64_t>(size)}}, 201);
}

// Downloads a file of this same service with the HTTP client, to report what arrived.
Async<Response> mirror(Request request, State<App> app) {
    const auto reply = co_await app->mirror->get(app->self + "/download/" + checked(request.param("name")));
    std::uint64_t sum = 0;
    for (const unsigned char c : reply.body) sum += c;
    co_return Response::json(Json{{"status", reply.status}, {"size", static_cast<std::int64_t>(reply.body.size())}, {"sum", static_cast<std::int64_t>(sum)}});
}

Response admin(Request request, State<App> app) {
    if (request.client_name.empty()) throw Error(403, "a client certificate is required");
    return Response::text(request.client_name + " notes=" + std::to_string(app->notes.size()) + " chatting=" + std::to_string(app->room.size()) + "\n");
}

int main(int argc, char **argv) {
    if (argc != 4) return std::fputs("usage: itda_verify_app <port> <certificate dir> <file dir>\n", stderr), 2;
    const auto port = static_cast<std::uint16_t>(std::stoi(argv[1]));
    const std::string certs = std::string(argv[2]) + "/";

    const State<App> app;
    app->files = argv[3];
    app->self = "https://localhost:" + std::to_string(port);
    app->mirror.emplace(http::ClientOptions{.ca_file = certs + "ca.pem", .max_response_body = 64 * 1024 * 1024, .http2 = true});

    http::Router router;
    router.get("/", index).get("/api/notes", list_notes, app).post("/api/notes", add_note, app).del("/api/notes/:id", delete_note, app);
    router.post("/files/:name", upload, app).get("/api/mirror/:name", mirror, app).get("/admin", admin, app);
    router.subprotocol("chat.v1").websocket("/chat/:name", chat, app);
    router.files("/download", argv[3], "no-cache");

    TlsContext context(certs + "server.pem", certs + "server.key");
    context.request_client_certificate(certs + "ca.pem");
    context.add_revocation_list(certs + "ca.crl");
    context.enable_ktls();

    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", port);
    http::Limits limits;
    limits.max_streamed_body = 64 * 1024 * 1024;
    loop.spawn(http::serve_tls(loop, listener, context, router, {}, limits));
    std::printf("listening on %s\n", app->self.c_str());
    std::fflush(stdout);
    loop.run();
}
