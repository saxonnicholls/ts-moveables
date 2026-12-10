//
//  eventual_demo.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - blocking functions, called without blocking (concurrent/eventual.hpp), seven ways:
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
//    5. A deadline. The same kind of report with 300 ms to finish and a lookup that would take 5 seconds. The
//       waiter is released at the deadline; what had not started is never called; the slow lookup, which takes a
//       stop token, sees it and returns early. Then the same deadline kept by a clock the demo moves by hand.
//    6. Anything that can be called. One example of each: a lambda, a generic lambda, a function, a function
//       pointer, a struct, an overload set, a std::function, a member function, a member, and a function whose
//       argument and answer can only be moved. The callable is kept as its own type and called directly.
//    7. With snicholls-core's functional programming (when built as C++20). overloaded, first_match, compose,
//       pipe, partial, bind and juxt make the function that is wrapped. Then one sum composed every way there
//       is: as a function of its arguments, with then on the eventual, and through core's pipe, compose and
//       then, each of which is two calls on the pool; and composed first and wrapped once, which is one.
//
//  Prints what it does, and exits non-zero if an answer is wrong, something ran that should not have, or a
//  composition took the time of the work it composed.
//
//      make demo-eventual
//

#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "concurrent/eventual.hpp"
#include "concurrent/thread_pool.hpp"

#if __cplusplus >= 202002L && defined(__has_include)
#if __has_include(<snicholls/core/functional/combinators.hpp>)
#include <snicholls/core/first_match.hpp>
#include <snicholls/core/functional/bind.hpp>
#include <snicholls/core/functional/combinators.hpp>
#include <snicholls/core/functional/curry.hpp>
#include <snicholls/core/overloaded.hpp>
#define EVENTUAL_DEMO_CORE_FUNCTIONAL 1
#endif
#endif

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

// How many lookups are inside their functions at this moment, and the most there have been at once. This is what
// shows that they ran side by side: a busy machine can make any of them late, so the clock cannot.
std::atomic<int> looking{0};
std::atomic<int> most_looking{0};
struct lookup {
    lookup()
    {
        const int now = ++looking;
        int most = most_looking.load();
        while (most < now && !most_looking.compare_exchange_weak(most, now)) {
        }
    }
    ~lookup() { --looking; }
};

// Each blocks, as a database or a remote service would
outcome<std::string, std::string> find_customer(int id)
{
    lookup here;
    std::this_thread::sleep_for(120ms);
    if (id <= 0)
        return outcome<std::string, std::string>::err("no customer " + std::to_string(id));
    return outcome<std::string, std::string>::ok("customer-" + std::to_string(id));
}
outcome<int, std::string> count_orders(int id)
{
    lookup here;
    std::this_thread::sleep_for(150ms);
    return outcome<int, std::string>::ok(id * 3);
}
outcome<double, std::string> balance(int id)
{
    lookup here;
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
        most_looking = 0;
        const auto t0 = clock_type::now();
        auto [report, sent] = report_for(7);
        const double composed = ms_since(t0);
        const auto& bytes = sent.get();             // an outcome<std::size_t, std::string>
        const double took = ms_since(t0);
        std::printf("2. a report from three lookups (120, 150 and 90 ms) and a 40 ms send: composed in %.3f ms, done in %.0f ms\n"
                    "   (one after another it is 400 ms; the lookups share nothing, so they ran side by side: %d at once)\n"
                    "   \"%s\", %zu bytes sent\n",
                    composed, took, most_looking.load(), report.get().unwrap_unchecked().c_str(), bytes.unwrap_unchecked());
        expect(bytes.is_ok() && report.get().unwrap_unchecked() == "customer-7: 21 orders, 73.50 owed", "the report is wrong");
        expect(composed < 100.0, "composing the report took as long as the lookups");
        expect(most_looking.load() == 3, "the lookups did not run side by side");
        expect(took >= 185.0, "the report was ready before its slowest lookup and its send could have finished");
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

// ---- 5. a deadline ---------------------------------------------------------------------------------------------

void a_deadline()
{
    work_stealing_task_pool pool(4);
    std::atomic<int> formatted{0};
    std::atomic<int> gave_up_after_ms{-1};

    // Would take 5 seconds. It takes a stop token, so it can find out that nobody is waiting any more.
    auto slow_lookup = [&](eventual_stop_token stop, int id) {
        const auto t0 = clock_type::now();
        for (int step = 0; step < 500 && !stop.stop_requested(); ++step)
            std::this_thread::sleep_for(10ms);
        if (stop.stop_requested())
            gave_up_after_ms = int(ms_since(t0));
        return "customer-" + std::to_string(id);
    };
    auto format = [&](const std::string& customer, int orders) {
        ++formatted;
        return customer + ": " + std::to_string(orders) + " orders";
    };
    {
        eventual_scope scope(pool, 300ms);              // everything made through it has 300 ms
        auto slow_lookup_ = scope.nonblocking(slow_lookup);
        auto count_ = scope.nonblocking([](int id) { return id * 3; });
        auto format_ = scope.nonblocking(format);

        const auto t0 = clock_type::now();
        auto report = format_(slow_lookup_(7), count_(7));
        bool timed_out = false;
        try {
            (void)report.get();
        } catch (const eventual_timed_out&) {
            timed_out = true;
        }
        const double waited = ms_since(t0);
        // The lookup is still inside its function when the deadline passes: give it a moment to notice
        for (int i = 0; i < 200 && gave_up_after_ms.load() < 0; ++i)
            std::this_thread::sleep_for(5ms);
        std::printf("5. a report with 300 ms to finish and a lookup that takes 5 s: the waiter was released after %.0f ms with\n"
                    "   eventual_timed_out; format was never called (%d calls); the lookup saw its stop token and returned after %d ms\n",
                    waited, formatted.load(), gave_up_after_ms.load());
        expect(timed_out, "the deadline did not release the waiter");
        expect(waited >= 290.0 && waited < 3000.0, "the waiter was not released at the deadline");
        expect(formatted.load() == 0, "a function ran after its scope's deadline had passed");
        expect(gave_up_after_ms.load() >= 0 && gave_up_after_ms.load() < 3000, "the lookup did not see its stop token");
    }
    {
        // The same deadline on a clock that moves when told: an hour passes in no time at all
        auto clock = std::make_shared<manual_clock>();
        eventual_scope scope(pool, std::chrono::hours(1), clock);
        eventual_source<int> never;
        auto waiting = scope.nonblocking([](int v) { return v; })(never.eventual());
        const auto t0 = clock_type::now();
        clock->advance(std::chrono::minutes(59));
        const bool early = waiting.wait_for(20ms);
        clock->advance(std::chrono::minutes(1));
        const bool released = waiting.wait_for(10s);
        std::printf("   and a one-hour deadline on a clock moved by hand: not passed at 59 minutes, passed at 60, in %.0f ms of real time\n",
                    ms_since(t0));
        expect(!early && released && waiting.failed() && scope.timed_out(), "the manual clock's deadline did not behave");
    }
}

// ---- 6. anything that can be called ----------------------------------------------------------------------------

int twice(int v) { return 2 * v; }
int add(int a, int b) { return a + b; }

struct scale {                                          // a struct with a call operator
    int by;
    int operator()(int v) const { return v * by; }
};
struct describe {                                       // an overload set: one wrapper, called with either
    std::string operator()(int v) const { return "int " + std::to_string(v); }
    std::string operator()(const std::string& s) const { return "text " + s; }
};
struct account {
    int balance;
    int after(int deposit) const { return balance + deposit; }
};

void every_kind(int& line, const char* kind, bool right)
{
    std::printf("   %2d. %-52s %s\n", ++line, kind, right ? "ok" : "WRONG");
    expect(right, kind);
}

void any_callable()
{
    mutex_task_pool pool(4);
    int line = 0;
    std::printf("6. anything that can be called goes through nonblocking(pool, f), and is called as f is:\n");

    every_kind(line, "a lambda", nonblocking(pool, [](int v) { return v + 1; })(1).get() == 2);
    every_kind(line, "a generic lambda (auto parameters)",
               nonblocking(pool, [](auto a, auto b) { return a + b; })(std::string("a"), std::string("b")).get() == "ab");
    int total = 100;
    every_kind(line, "a lambda that captures", nonblocking(pool, [&total](int v) { return total + v; })(1).get() == 101);
    every_kind(line, "a function", nonblocking(pool, twice)(4).get() == 8);
    every_kind(line, "a function pointer", nonblocking(pool, &add)(4, 5).get() == 9);
    every_kind(line, "a struct with a call operator", nonblocking(pool, scale{3})(4).get() == 12);
    auto describe_ = nonblocking(pool, describe{});
    every_kind(line, "an overload set, called with an int and with a string",
               describe_(7).get() == "int 7" && describe_(std::string("x")).get() == "text x");
    every_kind(line, "a std::function", nonblocking(pool, std::function<int(int)>(twice))(5).get() == 10);

    account savings{10};
    auto after = nonblocking(pool, &account::after);
    every_kind(line, "a member function, on a pointer, a copy or a std::ref",
               after(&savings, 5).get() == 15 && after(savings, 5).get() == 15 && after(std::ref(savings), 5).get() == 15);
    every_kind(line, "a member", nonblocking(pool, &account::balance)(&savings).get() == 10);

    auto make = nonblocking(pool, [](int v) { return std::make_unique<int>(v); });
    auto open = nonblocking(pool, [](std::unique_ptr<int> p) { return *p + 1; });
    every_kind(line, "an argument and an answer that can only be moved", open(make(41)).get() == 42);

    // A wrapper takes eventuals where the function takes values, so the kinds mix freely
    auto mixed = nonblocking(pool, &add)(nonblocking(pool, scale{3})(4), nonblocking(pool, &account::after)(&savings, 5));
    every_kind(line, "and all of them composed: add(scale{3}(4), savings.after(5))", mixed.get() == 27);
}

// ---- 7. with snicholls-core's functional programming -----------------------------------------------------------

#if defined(EVENTUAL_DEMO_CORE_FUNCTIONAL)
double half(double v) { return v / 2; }

// An executor that counts what it is given, to show how many calls each way of composing makes
struct counting_pool {
    mutex_task_pool& pool;
    std::atomic<int>& calls;
    template <typename F>
    void submit(F&& f)
    {
        ++calls;
        pool.submit(std::forward<F>(f));
    }
};

void with_core_functional()
{
    namespace fn = snicholls::fn;
    using namespace snicholls::fn::placeholders;
    mutex_task_pool pool(4);
    int line = 0;
    std::printf("7. with snicholls-core's functional programming. The function that is wrapped:\n");

    auto visit = nonblocking(pool, overloaded{[](int v) { return "int " + std::to_string(v); },
                                              [](const std::string& s) { return "text " + s; },
                                              &half});
    every_kind(line, "overloaded{lambda, lambda, &function}",
               visit(7).get() == "int 7" && visit(std::string("x")).get() == "text x" && visit(3.0).get() == 1.5);
    auto first = nonblocking(pool, first_match{[](int v) { return v; }, [](const auto&) { return -1; }});
    every_kind(line, "first_match{...}: the first that accepts the argument", first(7).get() == 7 && first("no").get() == -1);
    auto plus_one = [](int v) { return v + 1; };
    every_kind(line, "fn::compose(twice, plus_one): twice(plus_one(3))", nonblocking(pool, fn::compose(twice, plus_one))(3).get() == 8);
    every_kind(line, "fn::pipe(twice, plus_one): plus_one(twice(3))", nonblocking(pool, fn::pipe(twice, plus_one))(3).get() == 7);
    every_kind(line, "fn::partial(add, 10)", nonblocking(pool, fn::partial(add, 10))(5).get() == 15);
    every_kind(line, "fn::bind(add, _1, 100)", nonblocking(pool, fn::bind(add, _1, 100))(5).get() == 105);
    every_kind(line, "fn::juxt(twice, fn::identity): both answers, as a tuple",
               nonblocking(pool, fn::juxt(twice, fn::identity))(4).get() == std::make_tuple(8, 4));

    // Every way to compose, on one sum: plus_one(twice(5)). The first five make two calls on the pool, the second
    // handed the eventual of the first, and building them waits for nothing. The last composes the plain
    // functions first, at compile time, and wraps the result: one call on the pool.
    std::printf("   and every way to compose plus_one(twice(5)), with the calls each makes on the pool:\n");
    std::atomic<int> calls{0};
    counting_pool counted{pool, calls};
    auto twice_ = nonblocking(counted, twice);
    auto plus_one_ = nonblocking(counted, plus_one);
    auto composed_as = [&](const char* how, eventual<int> answer, int expected_calls) {
        const bool right = answer.get() == 11 && calls.load() == expected_calls;
        std::printf("   %2d. %-58s = %d, %d call%s  %s\n", ++line, how, answer.get(), calls.load(), calls.load() == 1 ? " " : "s",
                    right ? "ok" : "WRONG");
        expect(right, how);
        calls = 0;
    };
    composed_as("as a function of its arguments: plus_one_(twice_(5))", plus_one_(twice_(5)), 2);
    composed_as("then, on the eventual: twice_(5).then(pool, plus_one)", twice_(5).then(counted, plus_one), 2);
    composed_as("fn::pipe(twice_, plus_one_)(5), left to right", fn::pipe(twice_, plus_one_)(5), 2);
    composed_as("fn::compose(plus_one_, twice_)(5), right to left", fn::compose(plus_one_, twice_)(5), 2);
    composed_as("5 | fn::then(twice_) | fn::then(plus_one_)", 5 | fn::then(twice_) | fn::then(plus_one_), 2);
    composed_as("composed first, wrapped once: nonblocking(pool, fn::pipe(twice, plus_one))(5)",
                nonblocking(counted, fn::pipe(twice, plus_one))(5), 1);

    // And arguments: an eventual can be bound like any other value
    auto add_ = nonblocking(counted, add);
    eventual<int> bound = fn::partial(add_, twice_(1))(plus_one_(1));
    every_kind(line, "fn::partial(add_, twice_(1))(plus_one_(1)): an eventual, bound", bound.get() == 4);
}
#else
void with_core_functional()
{
    std::printf("7. with snicholls-core's functional programming: not shown, it needs C++20 (make demo-eventual builds it so)\n");
}
#endif

} // namespace

// ---- 8. try, catch and finally, for calls that have not happened yet -------------------------------------------

struct no_such_account : std::runtime_error {
    no_such_account() : std::runtime_error("no such account") {}
};
struct ledger_down : std::runtime_error {
    ledger_down() : std::runtime_error("the ledger is down") {}
};

std::atomic<int> connections{0};                    // open now
std::atomic<int> connections_opened{0};

// Legacy blocking code: it opens a connection and may throw half way, leaving it open
int balance_of(int account)
{
    ++connections;
    ++connections_opened;
    std::this_thread::sleep_for(20ms);
    if (account == 0)
        throw no_such_account();
    if (account < 0)
        throw ledger_down();
    return account * 100;
}
void close_connection() { --connections; }

const char* how_it_ended(const eventual<int>& e)
{
    try {
        e.get();
        return "a value";
    } catch (const no_such_account&) {
        return "no_such_account";
    } catch (const ledger_down&) {
        return "ledger_down";
    } catch (const std::exception&) {
        return "another exception";
    }
}

void catch_and_finally()
{
    std::printf("\n8. try, catch and finally, for calls that have not happened yet\n");
    work_stealing_task_pool pool(8);
    auto balance_ = nonblocking(pool, balance_of);

    // The language's own try cannot help: the block is left before the call has run
    bool caught_here = false;
    eventual<int> later;
    try {
        later = balance_(0);
    } catch (const no_such_account&) {
        caught_here = true;
    }
    later.wait();
    close_connection();
    std::printf("   a try block around the call:        caught there: %s; the failure is in the eventual: %s\n",
                caught_here ? "yes" : "no", later.failed() ? "yes" : "no");
    expect(!caught_here && later.failed(), "a try block caught what had not happened yet");

    // on_error is the catch, finally is the finally: both are attached now and run later
    auto guarded = [&](int account) {
        return balance_(account)
            .on_error(pool, [](const no_such_account&) { return 0; })      // catch one type: recover with 0
            .finally(pool, close_connection);                              // always, once
    };
    auto found = guarded(7), missing = guarded(0), down = guarded(-1);
    std::printf("   on_error and finally:               account 7: %s (%d); account 0: %s (%d); ledger down: %s\n",
                how_it_ended(found), found.get(), how_it_ended(missing), missing.get(), how_it_ended(down));
    expect(found.get() == 700 && missing.get() == 0, "on_error did not recover");
    expect(std::string(how_it_ended(down)) == "ledger_down", "a failure no handler takes did not pass on");
    expect(connections.load() == 0, "a connection was left open");

    // throw and rethrow: a handler may replace the failure, or pass the original on with a bare `throw;`
    auto replaced = balance_(0)
                        .on_error(pool, [](const no_such_account&) -> int { throw ledger_down(); })
                        .finally(pool, close_connection);
    auto rethrown = balance_(0)
                        .on_error(pool, [](const std::exception&) -> int { throw; })
                        .finally(pool, close_connection);
    std::printf("   throw in a handler:                 no_such_account became %s\n", how_it_ended(replaced));
    std::printf("   a bare `throw;` in a handler:       caught as std::exception, passed on as %s\n", how_it_ended(rethrown));
    expect(std::string(how_it_ended(replaced)) == "ledger_down", "throw did not replace the failure");
    expect(std::string(how_it_ended(rethrown)) == "no_such_account", "rethrow did not keep the original");

    // finally sees how it ended, and runs after a cancellation too
    {
        eventual_scope<work_stealing_task_pool> scope(pool);
        eventual_source<int> account;               // an account number that never comes
        std::atomic<int> cleaned{0};
        auto never_made = scope.nonblocking(balance_of)(account.eventual())
                              .finally(pool, [&](const eventual<int>& settled) { cleaned += settled.failed() ? 1 : 100; });
        scope.cancel();
        never_made.wait();
        std::printf("   a cancelled scope:                  the call was never made; finally ran %d time, seeing the failure\n",
                    cleaned.load());
        expect(cleaned.load() == 1, "finally did not run once after a cancellation");
    }

    // attempt: the three as one wrapped function. Forty at once, a third failing each way.
    const int opened_before = connections_opened.load();
    auto balance_safely = attempt(pool, balance_of)
                              .on_error([](const no_such_account&) { return 0; },
                                        [](const ledger_down&) { return -1; })
                              .finally(close_connection);
    auto add_ = nonblocking(pool, [](int a, int b) { return a + b; });
    const auto t0 = clock_type::now();
    std::vector<eventual<int>> all;
    for (int i = 0; i < 39; ++i)
        all.push_back(balance_safely(i % 3 - 1));   // -1: ledger down; 0: no such account; 1: 100
    const double composed = ms_since(t0);
    eventual<int> total = eventual<int>::made(0);
    for (auto& e : all)
        total = add_(total, e);                     // still nothing has been waited for
    const int sum = total.get();
    std::printf("   attempt(...).on_error(...).finally(...): 39 calls composed in %.2f ms, answered in %.0f ms;\n"
                "                                       total %d (13 x 100, 13 x 0, 13 x -1); connections opened %d, left open %d\n",
                composed, ms_since(t0), sum, connections_opened.load() - opened_before, connections.load());
    expect(sum == 13 * 100 - 13, "attempt gave the wrong total");
    expect(connections.load() == 0, "attempt left a connection open");

#if defined(EVENTUAL_DEMO_CORE_FUNCTIONAL)
    // nonblocking_overloaded: an overload set, wrapped in one line
    auto describe_ = nonblocking_overloaded(
        pool, [](int cents) { return "a balance of " + std::to_string(cents); },
        [](const std::string& name) { return "an account called " + name; });
    auto name_ = nonblocking(pool, [] { return std::string("savings"); });
    const std::string by_int = describe_(balance_safely(3)), by_string = describe_(name_());
    std::printf("   nonblocking_overloaded:             given an eventual<int>: \"%s\"; an eventual<string>: \"%s\"\n",
                by_int.c_str(), by_string.c_str());
    expect(by_int == "a balance of 300" && by_string == "an account called savings", "nonblocking_overloaded chose wrongly");
#endif
}

int main()
{
    the_idea();
    reports();
    waiting_inside_the_pool();
    a_deadline();
    any_callable();
    with_core_functional();
    catch_and_finally();
    if (failures != 0) {
        std::printf("\n%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("\nok: every answer right, nothing called that should not have been, nothing waited that did not have to\n");
    return 0;
}
