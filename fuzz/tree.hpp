#pragma once
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

// A directory to serve, with a file outside it that must never be sent, also not through the links that point out.
struct Tree {
    static constexpr const char *secret = "TOP-SECRET-OUTSIDE-THE-ROOT";
    std::filesystem::path base = std::filesystem::temp_directory_path() / ("itda-fuzz-" + std::to_string(::getpid()));
    std::string root = (base / "public").string();

    Tree() {
        std::filesystem::create_directories(base / "public" / "sub");
        std::ofstream(base / "secret.txt") << secret;
        std::ofstream(base / "public" / "a.txt") << "a";
        std::ofstream(base / "public" / "empty") << "";
        std::ofstream(base / "public" / "big.bin") << std::string(200'000, 'b'); // large enough for sendfile
        std::ofstream(base / "public" / "sub" / "index.html") << "<p>";
        std::filesystem::create_symlink(base / "secret.txt", base / "public" / "link.txt");
        std::filesystem::create_symlink(base, base / "public" / "up");
    }
    ~Tree() { std::filesystem::remove_all(base); }
};
