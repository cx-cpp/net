// What the HTTP client parses: a URL (the first line of the input) and a server's response.
#include "fake_stream.hpp"
#include "client_internal.hpp"
#include <stdexcept>

namespace itda = ieum::itda;
namespace detail = ieum::itda::http::detail;

namespace {
itda::Task<> session(itda::EventLoop &loop, FakeStream &fake, bool head) {
    try { co_await detail::read_response(fake, head, itda::no_deadline); }
    catch (const std::system_error &) {}
    catch (const std::runtime_error &) {} // what fetch() documents for a bad response
    loop.stop();
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    FakeStream fake(data, size);
    const auto line = fake.input.substr(0, fake.input.find('\n'));
    try { detail::parse_url(std::string(line)); } catch (const std::invalid_argument &) {}
    fake.input.remove_prefix(std::min(fake.input.size(), line.size() + 1));
    itda::EventLoop loop;
    loop.spawn(session(loop, fake, fake.piece % 2 == 0));
    loop.run();
    return 0;
}
