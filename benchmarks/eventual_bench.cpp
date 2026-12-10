//
//  eventual_bench.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - what eventual and nonblocking cost (concurrent/eventual.hpp), against the futures one
//  would otherwise write.
//
//    1. One call. A trivial function called through nonblocking and waited for, against the same through this
//       library's async(pool, f) (a std::future on the same pool) and through std::async. Calls per second: the
//       overhead of the mechanism, since the function does nothing.
//    2. A chain. Each call takes the result of the one before. With eventuals nobody waits; with futures each
//       stage is a task that blocks in get() on the stage before it, which is how futures compose without a
//       continuation. Stages per second, and the threads the futures needed.
//    3. A tree. 1,024 leaves summed in pairs: every call takes two results. Calls per second.
//
//      make bench-eventual
//
//  Prints Markdown tables.
//

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <future>
#include <thread>
#include <vector>

#include "concurrent/eventual.hpp"
#include "concurrent/thread_pool.hpp"

using namespace snicholls;
using clock_type = std::chrono::steady_clock;

namespace {

double seconds_since(clock_type::time_point t0)
{
    return std::chrono::duration<double>(clock_type::now() - t0).count();
}

template <typename F>
double median_of(int runs, F&& f)
{
    std::vector<double> r;
    for (int i = 0; i < runs; ++i)
        r.push_back(f());
    std::sort(r.begin(), r.end());
    return r[r.size() / 2];
}

std::uint64_t step(std::uint64_t v) { return v * 6364136223846793005ull + 1442695040888963407ull; }
std::uint64_t add(std::uint64_t a, std::uint64_t b) { return a + b; }

// ---- 1. one call ------------------------------------------------------------------------------------------------

double calls_eventual(std::size_t workers, int n)
{
    work_stealing_task_pool pool(workers);
    auto f = nonblocking(pool, step);
    const auto t0 = clock_type::now();
    std::uint64_t sum = 0;
    // In batches, as a caller with many requests in flight would: start them all, then collect
    for (int done = 0; done < n; done += 256) {
        eventual<std::uint64_t> batch[256];
        for (int i = 0; i < 256; ++i)
            batch[i] = f(std::uint64_t(done + i));
        for (int i = 0; i < 256; ++i)
            sum += batch[i].get();
    }
    const double rate = n / seconds_since(t0);
    return sum != 0 ? rate : 0;
}
double calls_pool_future(std::size_t workers, int n)
{
    work_stealing_task_pool pool(workers);
    const auto t0 = clock_type::now();
    std::uint64_t sum = 0;
    for (int done = 0; done < n; done += 256) {
        std::future<std::uint64_t> batch[256];
        for (int i = 0; i < 256; ++i) {
            const std::uint64_t v = std::uint64_t(done + i);
            batch[i] = async(pool, [v] { return step(v); });
        }
        for (int i = 0; i < 256; ++i)
            sum += batch[i].get();
    }
    const double rate = n / seconds_since(t0);
    return sum != 0 ? rate : 0;
}
double calls_std_async(int n)
{
    const auto t0 = clock_type::now();
    std::uint64_t sum = 0;
    for (int done = 0; done < n; done += 256) {
        std::future<std::uint64_t> batch[256];
        for (int i = 0; i < 256; ++i)
            batch[i] = std::async(std::launch::async, step, std::uint64_t(done + i));
        for (int i = 0; i < 256; ++i)
            sum += batch[i].get();
    }
    const double rate = n / seconds_since(t0);
    return sum != 0 ? rate : 0;
}

// ---- 2. a chain -------------------------------------------------------------------------------------------------

double chain_eventual(std::size_t workers, int length, int chains)
{
    work_stealing_task_pool pool(workers);
    auto f = nonblocking(pool, step);
    const auto t0 = clock_type::now();
    std::uint64_t sum = 0;
    for (int c = 0; c < chains; ++c) {
        eventual<std::uint64_t> v = f(std::uint64_t(c));
        for (int i = 1; i < length; ++i)
            v = f(v);
        sum += v.get();
    }
    const double rate = double(length) * chains / seconds_since(t0);
    return sum != 0 ? rate : 0;
}
// Futures have no continuation: a stage that needs the one before it blocks a thread in get(). std::async gives
// each stage a thread, so a chain of n holds n threads at once.
double chain_std_async(int length, int chains)
{
    const auto t0 = clock_type::now();
    std::uint64_t sum = 0;
    for (int c = 0; c < chains; ++c) {
        std::shared_future<std::uint64_t> v = std::async(std::launch::async, step, std::uint64_t(c)).share();
        for (int i = 1; i < length; ++i)
            v = std::async(std::launch::async, [v] { return step(v.get()); }).share();
        sum += v.get();
    }
    const double rate = double(length) * chains / seconds_since(t0);
    return sum != 0 ? rate : 0;
}

// ---- 3. a tree --------------------------------------------------------------------------------------------------

double tree_eventual(std::size_t workers, int leaves, int trees)
{
    work_stealing_task_pool pool(workers);
    auto leaf = nonblocking(pool, step);
    auto sum2 = nonblocking(pool, add);
    const auto t0 = clock_type::now();
    std::uint64_t total = 0;
    for (int t = 0; t < trees; ++t) {
        std::vector<eventual<std::uint64_t>> level;
        level.reserve(std::size_t(leaves));
        for (int i = 0; i < leaves; ++i)
            level.push_back(leaf(std::uint64_t(t * leaves + i)));
        while (level.size() > 1) {
            std::vector<eventual<std::uint64_t>> above;
            above.reserve(level.size() / 2);
            for (std::size_t i = 0; i + 1 < level.size(); i += 2)
                above.push_back(sum2(level[i], level[i + 1]));
            level.swap(above);
        }
        total += level.front().get();
    }
    const double rate = double(2 * leaves - 1) * trees / seconds_since(t0);
    return total != 0 ? rate : 0;
}

} // namespace

int main()
{
    std::printf("%u hardware threads.\n\n", std::thread::hardware_concurrency());

    std::printf("One trivial call, started and waited for in batches of 256, thousands of calls per second:\n\n");
    std::printf("| | 1 worker | 4 workers | 8 workers |\n|---|---:|---:|---:|\n");
    std::printf("| `nonblocking(pool, f)` -> `eventual` |");
    for (std::size_t w : {1u, 4u, 8u})
        std::printf(" %.0f |", median_of(3, [&] { return calls_eventual(w, 200000); }) / 1e3);
    std::printf("\n| `async(pool, f)` -> `std::future` (same pool) |");
    for (std::size_t w : {1u, 4u, 8u})
        std::printf(" %.0f |", median_of(3, [&] { return calls_pool_future(w, 200000); }) / 1e3);
    std::printf("\n| `std::async(std::launch::async, f)` | %.0f | | |\n",
                median_of(3, [] { return calls_std_async(20000); }) / 1e3);
    std::fflush(stdout);

    std::printf("\nA chain where each call takes the result of the one before, thousands of stages per second:\n\n");
    std::printf("| chain length | 10 | 100 | 1000 |\n|---|---:|---:|---:|\n");
    std::printf("| `eventual`, 4 workers |");
    for (int length : {10, 100, 1000})
        std::printf(" %.0f |", median_of(3, [&] { return chain_eventual(4, length, 200000 / length); }) / 1e3);
    std::printf("\n| `std::async`, each stage blocking on the last |");
    for (int length : {10, 100, 1000})
        std::printf(" %.0f |", median_of(3, [&] { return chain_std_async(length, 4000 / length); }) / 1e3);
    std::printf("\n\nThe `std::async` chain holds one thread per stage, all blocked but the first: a chain of 1,000 is 1,000 threads.\n");
    std::fflush(stdout);

    std::printf("\nA tree summing 1,024 leaves in pairs (2,047 calls, each inner one taking two results), thousands of calls per second:\n\n");
    std::printf("| | 1 worker | 4 workers | 8 workers |\n|---|---:|---:|---:|\n| `eventual` |");
    for (std::size_t w : {1u, 4u, 8u})
        std::printf(" %.0f |", median_of(3, [&] { return tree_eventual(w, 1024, 50); }) / 1e3);
    std::printf("\n");
    return 0;
}
