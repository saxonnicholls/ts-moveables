//
//  eventual_demo.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - blocking functions, called without blocking (concurrent/eventual.hpp), four ways:
//
//    1. Three plain functions, one of them slow, composed as if they were instant. The composition returns in
//       microseconds; the answer takes as long as the slow path and no longer. The same code on a thread pool,
//       on a std::thread per call, and through std::async.
//    2. A report built from three lookups that each block for a while. Written one call after another; the
//       wrapper works out that the three lookups share nothing and runs them side by side, and that the report
//       needs all three.
//    3. The same report when a lookup fails. The lookups return results; the functions after them take plain
//       values and know nothing about results. The error passes straight down, and nothing after it is called.
//    4. Waiting inside the pool. A function that calls another wrapped function and waits for it, on a pool of
//       one thread: the wait runs the call it is waiting for, so nothing deadlocks.
//
//  Prints what it does, and exits non-zero if an answer is wrong, something ran that should not have, or a
//  composition took the time of the work it composed.
//
//      make demo-eventual
//

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "concurrent/eventual.hpp"
#include "concurrent/thread_pool.hpp"

using namespace snicholls;
using namespace std::chrono_literals;
using clock_type = std::chrono::steady_clock;

namespace {

double ms_since(clock_type::time_point t0)
{
    return std::chrono::duration<double, std::milli>(clock_type::now() - t0).count();
}

int failures = 0;
void expect(bool ok, const char* what)
{
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

// ---- 1. the idea: blocking functions, composed without blocking ------------------------------------------------

int function1() { return 42; }                                  // fast
std::string function2()                                         // slow
{
    std::this_thread::sleep_for(200ms);
    return "Hello, World!";
}
std::string function3(int a, std::string b)
{
    std::this_thread::sleep_for(100ms);
    return b + " " + std::to_string(a);
}

template <typename Executor>
void compose(const char* name, Executor& executor)
{
    auto f1 = nonblocking(executor, function1);
    auto f2 = nonblocking(executor, function2);
    auto f3 = nonblocking(executor, function3);

    const auto t0 = clock_type::now();
    auto result1 = f1();
    auto result2 = f2();
    auto result3 = f3(result1, result2);            // result2 does not exist yet: nobody waits for it
    const double composed = ms_since(t0);

    const std::string& answer = result3;            // the one line that blocks
    const double answered = ms_since(t0);
    std::printf("   %-24s composed in %6.3f ms, answered \"%s\" after %5.0f ms\n", name, composed, answer.c_str(),
                answered);
    expect(answer == "Hello, World! 42", "the composed answer is wrong");
    expect(composed < 100.0, "composing took as long as the work");
    expect(answered >= 295.0 && answered < 2000.0, "the answer did not take the slow path's time");
}

void the_idea()
{
    std::printf("1. three blocking functions (0, 200 and 100 ms; the third needs the other two), written one after another:\n");
    {
        work_stealing_task_pool pool(4);
        compose("work_stealing_task_pool", pool);
    }
    {
        thread_executor threads;
        compose("a std::thread per call", threads);
    }
    {
        async_executor async;
        compose("std::async", async);
    }
}

// ---- 2 and 3. a report from three lookups ----------------------------------------------------------------------

// A result with snicholls-core's members, so this demo builds as C++17 with no other include. Core's own
// result<V, E> is used the same way (the tests do).
template <typename V, typename E>
struct outcome {
    using value_type = V;
    using error_type = E;
    bool good;
    V v{};
    E e{};
    static outcome ok(V x) { return outcome{true, std::move(x), E{}}; }
    static outcome err(E x) { return outcome{false, V{}, std::move(x)}; }
    bool is_ok() const { return good; }
    const V& unwrap_unchecked() const { return v; }
    const E& unwrap_err_unchecked() const { return e; }
    template <typename F>
    auto map(F&& f) const -> outcome<std::invoke_result_t<F, const V&>, E>
    {
        using out = outcome<std::invoke_result_t<F, const V&>, E>;
        return good ? out::ok(f(v)) : out::err(e);
    }
    template <typename F>
    auto and_then(F&& f) const -> std::invoke_result_t<F, const V&>
    {
        using out = std::invoke_result_t<F, const V&>;
        return good ? f(v) : out::err(e);
    }
};

std::atomic<int> formats{0};

// Each blocks, as a database or a remote service would
outcome<std::string, std::string> find_customer(int id)
{
    std::this_thread::sleep_for(120ms);
    if (id <= 0)
        return outcome<std::string, std::string>::err("no customer " + std::to_string(id));
    return outcome<std::string, std::string>::ok("customer-" + std::to_string(id));
}
outcome<int, std::string> count_orders(int id)
{
    std::this_thread::sleep_for(150ms);
    return outcome<int, std::string>::ok(id * 3);
}
outcome<double, std::string> balance(int id)
{
    std::this_thread::sleep_for(90ms);
    return outcome<double, std::string>::ok(id * 10.5);
}
// Plain values in, plain value out: no results, no futures, no threads
std::string format_report(const std::string& customer, int orders, double owed)
{
    ++formats;
    char line[128];
    std::snprintf(line, sizeof line, "%s: %d orders, %.2f owed", customer.c_str(), orders, owed);
    return line;
}
std::size_t send(const std::string& report)
{
    std::this_thread::sleep_for(40ms);
    return report.size();
}

void reports()
{
    work_stealing_task_pool pool(4);
    auto find_customer_ = nonblocking(pool, find_customer);
    auto count_orders_ = nonblocking(pool, count_orders);
    auto balance_ = nonblocking(pool, balance);
    auto format_report_ = nonblocking(pool, format_report);
    auto send_ = nonblocking(pool, send);

    // Written as straight-line code
    auto report_for = [&](int id) {
        auto customer = find_customer_(id);
        auto orders = count_orders_(id);
        auto owed = balance_(id);
        auto report = format_report_(customer, orders, owed);
        return std::make_pair(report, send_(report));
    };

    {
        formats = 0;
        const auto t0 = clock_type::now();
        auto [report, sent] = report_for(7);
        const double composed = ms_since(t0);
        const auto& bytes = sent.get();             // an outcome<std::size_t, std::string>
        const double took = ms_since(t0);
        std::printf("2. a report from three lookups (120, 150 and 90 ms) and a 40 ms send: composed in %.3f ms, done in %.0f ms\n"
                    "   (one after another it is 400 ms; the lookups share nothing, so they ran side by side)\n"
                    "   \"%s\", %zu bytes sent\n",
                    composed, took, report.get().unwrap_unchecked().c_str(), bytes.unwrap_unchecked());
        expect(bytes.is_ok() && report.get().unwrap_unchecked() == "customer-7: 21 orders, 73.50 owed", "the report is wrong");
        expect(composed < 100.0, "composing the report took as long as the lookups");
        expect(took >= 185.0 && took < 380.0, "the lookups did not run side by side");
        expect(formats.load() == 1, "the report was not formatted exactly once");
    }
    {
        formats = 0;
        const auto t0 = clock_type::now();
        auto [report, sent] = report_for(-1);
        const auto& bytes = sent.get();
        std::printf("3. the same for a customer that does not exist: \"%s\" after %.0f ms;\n"
                    "   format_report and send take plain values and were never called (%d calls)\n",
                    bytes.is_ok() ? "?" : bytes.unwrap_err_unchecked().c_str(), ms_since(t0), formats.load());
        expect(!bytes.is_ok() && bytes.unwrap_err_unchecked() == "no customer -1", "the error did not come through");
        expect(!report.get().is_ok(), "the report exists for a customer that does not");
        expect(formats.load() == 0, "a function ran after the lookup it depends on failed");
    }
}

// ---- 4. waiting inside the pool --------------------------------------------------------------------------------

void waiting_inside_the_pool()
{
    mutex_task_pool pool(1);                        // one thread
    std::atomic<int> leaves{0};
    auto leaf = nonblocking(pool, [&leaves](int v) {
        ++leaves;
        return v * 2;
    });
    // A wrapped function that itself calls wrapped functions and waits for them, on the pool's only thread
    auto branch = nonblocking(pool, [&](int v) { return leaf(v).get() + leaf(v + 1).get(); });
    auto root = nonblocking(pool, [&](int v) {
        int total = 0;
        for (int i = 0; i < 50; ++i)
            total += branch(v + i).get();
        return total;
    });
    const auto t0 = clock_type::now();
    const int total = root(1).get();
    int expected = 0;
    for (int i = 0; i < 50; ++i)
        expected += (1 + i) * 2 + (2 + i) * 2;
    std::printf("4. on a pool of one thread, a call waited on 50 calls that each waited on 2 more (%d leaves) in %.1f ms:\n"
                "   a wait runs the call it is waiting for, so the pool cannot deadlock on itself\n",
                leaves.load(), ms_since(t0));
    expect(total == expected && leaves.load() == 100, "the nested calls gave the wrong answer");
}

} // namespace

int main()
{
    the_idea();
    reports();
    waiting_inside_the_pool();
    if (failures != 0) {
        std::printf("\n%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("\nok: every answer right, nothing called that should not have been, nothing waited that did not have to\n");
    return 0;
}
