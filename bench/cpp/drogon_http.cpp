#include <cstdlib>
#include <drogon/drogon.h>

int main(int, char **argv) {
    using namespace drogon;
    app().registerHandler("/", [](const HttpRequestPtr &, std::function<void(const HttpResponsePtr &)> &&done) {
        auto response = HttpResponse::newHttpResponse();
        response->setContentTypeCode(CT_TEXT_PLAIN);
        response->setBody("hello, world\n");
        done(response);
    });
    app().setLogLevel(trantor::Logger::kWarn).enableServerHeader(false).enableDateHeader(false).setThreadNum(1).addListener("127.0.0.1", static_cast<std::uint16_t>(std::atoi(argv[1]))).run();
}
