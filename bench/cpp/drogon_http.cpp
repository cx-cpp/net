#include <cstdlib>
#include <drogon/drogon.h>

int main(int argc, char **argv) {
    using namespace drogon;
    const std::size_t threads = argc > 2 ? static_cast<std::size_t>(std::atoi(argv[2])) : 1; // optional second argument: thread count
    app().registerHandler("/", [](const HttpRequestPtr &, std::function<void(const HttpResponsePtr &)> &&done) {
        auto response = HttpResponse::newHttpResponse();
        response->setContentTypeCode(CT_TEXT_PLAIN);
        response->setBody("hello, world\n");
        done(response);
    });
    app().setLogLevel(trantor::Logger::kWarn).enableServerHeader(false).enableDateHeader(false).setThreadNum(threads).addListener("127.0.0.1", static_cast<std::uint16_t>(std::atoi(argv[1]))).run();
}
