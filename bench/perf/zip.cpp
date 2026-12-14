// Compression beside small requests: zip <port> <bytes>. "/" is small, "/big" is <bytes> of text, gzipped for those who accept it.
#include "ieum/itda/compress.hpp"
#include <cstdlib>
#include <random>
#include <string>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    std::mt19937 random(1);
    std::string text;
    const auto bytes = std::stoul(argv[2]);
    while (text.size() < bytes) text += "{\"id\": " + std::to_string(random() % 100000) + ", \"name\": \"item\", \"price\": " + std::to_string(random() % 1000) + "},\n";
    text.resize(bytes);
    http::Options options{.port = static_cast<std::uint16_t>(std::atoi(argv[1]))};
    options.shutdown_timeout = std::chrono::milliseconds(0);
    http::run(options, [text](const http::Request &request) -> itda::Task<http::Response> {
        if (request.path_view() == "/big") co_return http::Response::json(text);
        co_return http::Response::text("hello\n");
    });
}
