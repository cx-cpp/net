#include <ieum/itda/offload.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <thread>

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition); std::exit(1); } } while (0)

namespace itda = ieum::itda;
namespace dure = ieum::dure;
using namespace std::chrono_literals;

itda::Task<int> results(dure::Pool pool) {
    const auto loop_thread = std::this_thread::get_id();
    const auto worker = co_await itda::offload(pool, [] { return std::this_thread::get_id(); });
    CHECK(worker != loop_thread && std::this_thread::get_id() == loop_thread);
    co_await itda::offload(pool, [] {});
    bool threw = false;
    try { co_await itda::offload(pool, []() -> int { throw std::runtime_error("boom"); }); } catch (const std::runtime_error &) { threw = true; }
    CHECK(threw);
    co_return co_await itda::offload(pool, [] { return 42; });
}

itda::Task<> slow(dure::Pool pool, std::string &order) {
    co_await itda::offload(pool, [] { std::this_thread::sleep_for(100ms); });
    order += "slow";
}

itda::Task<> ticking(std::string &order) {
    co_await itda::sleep_for(10ms);
    order += "tick ";
}

int main() {
    const dure::Pool pool(2);
    CHECK(itda::block_on(results(pool)) == 42);
    {
        std::string order;
        itda::EventLoop loop;
        loop.spawn(slow(pool, order));
        loop.spawn(ticking(order));
        loop.run(); // returns only after the pool work came back
        CHECK(order == "tick slow");
    }
    {
        std::string order;
        { itda::EventLoop loop; loop.spawn(slow(pool, order)); } // destroyed while the job runs
        std::this_thread::sleep_for(200ms);                     // the late completion must be ignored
        CHECK(order.empty());
    }
    std::puts("all offload tests passed");
}
