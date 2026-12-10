//
//  tests_eventual.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - eventual and nonblocking (concurrent/eventual.hpp).
//
//  A wrapped call returns before its arguments exist, and nobody waits for them; calls that share no argument run
//  side by side; waiting on a pool's own thread cannot deadlock it; exceptions and results carry errors down a
//  chain without calling what depends on them; an eventual<void> orders two calls; every executor behaves the same.
//
//  Nothing here sleeps to make a point: a call is held back by a gate (an eventual_source the test sets when it
//  chooses), so "not ready yet" is a fact and not a race against a clock.
//

#include "test_helpers.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "../TSMoveables/concurrent/eventual.hpp"
#include "../TSMoveables/concurrent/thread_pool.hpp"

#if __cplusplus >= 202002L && defined(__has_include)
#if __has_include(<snicholls/core/result.hpp>)
#include <snicholls/core/result.hpp>
#define TS_MOVEABLES_TEST_CORE_RESULT 1
#endif
#endif

using namespace snicholls;

namespace {

// The promises about copies and moves, as the compiler sees them
static_assert(std::is_copy_constructible_v<eventual<int>> && std::is_nothrow_move_constructible_v<eventual<int>> &&
              std::is_nothrow_default_constructible_v<eventual<int>>);
static_assert(std::is_copy_constructible_v<eventual<void>> && std::is_copy_constructible_v<eventual_source<int>>);
static_assert(!std::is_copy_constructible_v<thread_executor> && !std::is_copy_constructible_v<async_executor>);

// The functions of the idea this came from: plain blocking code that knows nothing of any of this
int function1() { return 42; }
std::string function2() { return "Hello, World!"; }
std::string function3(int a, std::string b) { return b + " " + std::to_string(a); }

// A result with snicholls-core's members and nothing else, so the C++17 build tests the same paths
template <typename V, typename E>
struct mini_result {
    using value_type = V;
    using error_type = E;
    bool good;
    V v{};
    E e{};
    static mini_result ok(V x) { return mini_result{true, std::move(x), E{}}; }
    static mini_result err(E x) { return mini_result{false, V{}, std::move(x)}; }
    bool is_ok() const { return good; }
    const V& unwrap_unchecked() const { return v; }
    const E& unwrap_err_unchecked() const { return e; }
    template <typename F>
    auto map(F&& f) const -> mini_result<std::invoke_result_t<F, const V&>, E>
    {
        using out = mini_result<std::invoke_result_t<F, const V&>, E>;
        return good ? out::ok(f(v)) : out::err(e);
    }
    template <typename F>
    auto and_then(F&& f) const -> std::invoke_result_t<F, const V&>
    {
        using out = std::invoke_result_t<F, const V&>;
        return good ? f(v) : out::err(e);
    }
};

template <typename Executor>
void basics(Executor& exec, const char* name)
{
    auto f1 = nonblocking(exec, function1);
    auto f2 = nonblocking(exec, function2);
    auto f3 = nonblocking(exec, function3);

    eventual<int> a = f1();
    eventual<std::string> b = f2();
    eventual<std::string> c = f3(a, b);                 // two eventuals
    eventual<std::string> d = f3(7, std::string("x"));  // two plain values
    eventual<std::string> e = f3(a, "mixed");           // one of each

    const std::string& answer = c;                      // the blocking point
    assert(answer == "Hello, World! 42" && c.get() == answer && c.ready() && !c.failed());
    assert(d.get() == "x 7" && e.get() == "mixed 42");
    assert(a.get() == 42 && *a.try_get() == 42 && a.valid());

    // then() is the same thing, spelt from the value's side
    auto length = c.then(exec, [](const std::string& s) { return s.size(); });
    assert(length.get() == 16);

    // A lambda, a void function, and a value that is already there
    std::atomic<int> seen{0};
    auto note = nonblocking(exec, [&seen](int v) { seen = v; });
    eventual<void> noted = note(eventual<int>::made(9));
    noted.get();
    assert(seen.load() == 9 && noted.ready());

    eventual<int> empty;
    assert(!empty.valid() && !empty.ready() && !empty.failed());
    pass(name);
}

// The call that takes a value which does not exist yet returns at once, is not ready, and no thread waits
void test_returns_before_its_arguments()
{
    mutex_task_pool pool(1);                            // one thread: anything that waited would stop everything
    eventual_source<std::string> gate;
    std::atomic<int> calls{0};
    auto f3 = nonblocking(pool, [&calls](int a, std::string b) {
        ++calls;
        return function3(a, std::move(b));
    });
    auto f1 = nonblocking(pool, function1);

    eventual<std::string> slow = gate.eventual();
    eventual<std::string> c = f3(f1(), slow);
    // A chain of forty more calls on top of it, each needing the one before
    auto append = nonblocking(pool, [](std::string s) { return s + "."; });
    eventual<std::string> tail = c;
    for (int i = 0; i < 40; ++i)
        tail = append(tail);

    // The pool's one thread is free: other work goes through while all of that waits
    assert(nonblocking(pool, [] { return 5; })().get() == 5);
    pool.wait_idle();
    assert(calls.load() == 0 && !c.ready() && !tail.ready() && c.try_get() == nullptr);

    gate.set_value("Hello, World!");
    assert(tail.get() == "Hello, World! 42" + std::string(40, '.') && calls.load() == 1);
    pass("eventual: a call returns before its arguments exist, and 41 dependent calls hold no thread while they wait");
}

// Two calls that share no argument run at the same time: each waits to see the other running
void test_independent_calls_run_together()
{
    work_stealing_task_pool pool(4);
    std::atomic<int> running{0};
    std::atomic<bool> together{false};
    auto meet = [&](int v) {
        ++running;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (running.load() < 2 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        if (running.load() >= 2)
            together = true;
        return v;
    };
    auto m = nonblocking(pool, meet);
    auto sum = nonblocking(pool, [](int x, int y) { return x + y; });
    assert(sum(m(1), m(2)).get() == 3 && together.load());
    pass("eventual: two calls that share no argument run side by side, and a third takes both");
}

// A wrapped function waits on another wrapped call, on a pool of one thread. With plain futures this is the
// classic deadlock; here the waiting thread runs the call it waits for.
void test_waiting_on_the_pools_own_thread()
{
    mutex_task_pool pool(1);
    auto leaf = nonblocking(pool, [](int v) { return v * 2; });
    auto middle = nonblocking(pool, [&](int v) {
        const int a = leaf(v).get();                    // blocks inside a pool thread, for work on the same pool
        const int b = leaf(a);                          // and again, by conversion
        return a + b;
    });
    auto top = nonblocking(pool, [&](int v) { return middle(v).get() + middle(v + 1).get(); });
    assert(top(1).get() == (2 + 4) + (4 + 8));

    // The same from outside the pool, for a call still waiting for an argument that is itself not started
    inline_executor nowhere;
    eventual_source<int> gate;
    auto plus_one = nonblocking(pool, [](int v) { return v + 1; });
    auto chained = plus_one(plus_one(plus_one(gate.eventual())));
    std::thread setter([&] { gate.set_value(10); });
    assert(chained.get() == 13);
    setter.join();
    (void)nowhere;
    pass("eventual: waiting on a pool's own thread runs the awaited call there, so a pool of one cannot deadlock");
}

void test_exceptions_travel()
{
    mutex_task_pool pool(2);
    std::atomic<int> calls{0};
    auto fails = nonblocking(pool, [](int v) -> int {
        if (v < 0)
            throw std::invalid_argument("negative");
        return v;
    });
    auto next = nonblocking(pool, [&calls](int v) {
        ++calls;
        return v + 1;
    });

    auto bad = next(next(fails(-1)));
    bad.wait();
    assert(bad.ready() && bad.failed() && bad.try_get() == nullptr && calls.load() == 0);
    bool caught = false;
    try {
        (void)bad.get();
    } catch (const std::invalid_argument& e) {
        caught = std::string(e.what()) == "negative";   // the original exception, not a wrapper
    }
    assert(caught);

    // One good argument and one failed: the call is not made
    auto both = nonblocking(pool, [&calls](int a, int b) {
        ++calls;
        return a + b;
    });
    auto mixed = both(fails(1), fails(-1));
    mixed.wait();
    assert(mixed.failed() && calls.load() == 0);

    // The good path is untouched
    assert(next(next(fails(3))).get() == 5 && calls.load() == 2);

    // A source can fail too
    eventual_source<int> gate;
    auto after_gate = next(gate.eventual());
    gate.set_exception(std::make_exception_ptr(std::runtime_error("upstream")));
    after_gate.wait();
    assert(after_gate.failed());
    pass("eventual: an exception stops the chain at once, calls nothing downstream, and get() rethrows the original");
}

template <template <typename, typename> class Result, typename Ok, typename Err>
void results(Ok ok_of, Err err_of, const char* name)
{
    using text = Result<std::string, int>;
    mutex_task_pool pool(2);
    std::atomic<int> calls{0};

    auto load = nonblocking(pool, [=](int id) -> text { return id > 0 ? ok_of("user" + std::to_string(id)) : err_of(404); });
    // Knows nothing about results: takes a string, returns a size
    auto measure = nonblocking(pool, [&calls](const std::string& s) {
        ++calls;
        return s.size();
    });
    // Takes a string, and can fail in its own right
    auto greet = nonblocking(pool, [=, &calls](const std::string& s) -> text {
        ++calls;
        return s.size() > 5 ? err_of(413) : ok_of("hello " + s);
    });
    // Takes the result itself: it is given it as it is
    auto describe = nonblocking(pool, [](const text& r) { return r.is_ok() ? std::string("ok") : std::string("error"); });

    // Opened: the function gets the value, and its answer comes back in a result
    eventual<Result<std::size_t, int>> size = measure(load(7));
    assert(size.get().is_ok() && size.get().unwrap_unchecked() == 5 && calls.load() == 1);

    // An error is passed on, and the function is not called
    auto none = measure(load(-1));
    assert(!none.get().is_ok() && none.get().unwrap_err_unchecked() == 404 && calls.load() == 1);

    // A function that returns a result is not wrapped twice, and its own error comes through
    eventual<text> hello = greet(load(7));
    assert(hello.get().is_ok() && hello.get().unwrap_unchecked() == "hello user7");
    auto too_long = greet(load(123456));
    assert(!too_long.get().is_ok() && too_long.get().unwrap_err_unchecked() == 413);
    const int before = calls.load();
    auto never_asked = greet(load(-1));
    assert(!never_asked.get().is_ok() && never_asked.get().unwrap_err_unchecked() == 404 && calls.load() == before);

    // A chain of three, failing at the first: nothing after it runs
    auto chained = measure(greet(load(-5)));
    assert(!chained.get().is_ok() && chained.get().unwrap_err_unchecked() == 404 && calls.load() == before);

    // Two results into one function: the first error wins; both good, it is called
    auto join = nonblocking(pool, [](const std::string& a, const std::string& b) { return a + "+" + b; });
    assert(join(load(1), load(2)).get().unwrap_unchecked() == "user1+user2");
    assert(join(load(-1), load(2)).get().unwrap_err_unchecked() == 404);
    assert(join(load(1), load(-2)).get().unwrap_err_unchecked() == 404);

    // And a function that asks for the result gets the result
    assert(describe(load(1)).get() == "ok" && describe(load(-1)).get() == "error");
    pass(name);
}

// An eventual<void> makes one call wait for another that it shares no value with, and is not passed to it
void test_order_by_eventual_void()
{
    work_stealing_task_pool pool(4);
    for (int round = 0; round < 200; ++round) {
        std::atomic<int> stage{0};
        eventual_source<void> gate;
        auto first = nonblocking(pool, [&stage] { stage = 1; });
        auto second = nonblocking(pool, [&stage](int v) { return stage.load() * 10 + v; });    // one parameter only
        eventual<void> done_first = first(gate.eventual());
        eventual<int> answer = second(done_first, 5);
        assert(!answer.ready());
        gate.set_value();
        assert(answer.get() == 15);
    }
    pass("eventual: an eventual<void> orders two calls that share no value, and is not passed as an argument");
}

void test_values_that_cannot_be_copied()
{
    mutex_task_pool pool(2);
    auto make = nonblocking(pool, [](int v) { return std::make_unique<int>(v); });
    auto take = nonblocking(pool, [](std::unique_ptr<int> p) { return *p + 1; });

    // Given up with std::move, an eventual's value is moved into the call
    eventual<std::unique_ptr<int>> made = make(41);
    assert(take(std::move(made)).get() == 42);
    assert(take(make(1)).get() == 2);                   // a temporary is given up already

    // A plain argument that cannot be copied is moved in too
    assert(take(std::make_unique<int>(9)).get() == 10);

    // And taken out at the end
    std::unique_ptr<int> out = make(5).get();
    assert(*out == 5);

    // Shared, it is read in place: both calls see it
    auto peek = nonblocking(pool, [](const std::unique_ptr<int>& p) { return *p; });
    eventual<std::unique_ptr<int>> shared = make(3);
    assert(peek(shared).get() == 3 && peek(shared).get() == 3);

    // A reference to something that outlives the call goes in std::ref
    int total = 0;
    auto add = nonblocking(pool, [](int& sum, int v) { sum += v; });
    add(std::ref(total), 4).get();
    assert(total == 4);
    pass("eventual: values that cannot be copied are moved through; shared ones are read in place; std::ref for references");
}

void test_sources_and_futures()
{
    mutex_task_pool pool(2);
    auto twice = nonblocking(pool, [](int v) { return v * 2; });

    // A value that arrives from elsewhere, set from another thread
    eventual_source<int> source;
    eventual<int> doubled = twice(source.eventual());
    std::thread setter([source] { source.set_value(21); });   // the source is a handle: copies set the same value
    assert(doubled.get() == 42);
    setter.join();

    // Another library's future, brought in at the edge
    std::promise<int> promise;
    eventual<int> from_future = eventual_from(pool, promise.get_future());
    eventual<int> quadrupled = twice(twice(from_future));
    assert(!quadrupled.ready());
    promise.set_value(5);
    assert(quadrupled.get() == 20);

    std::promise<int> broken;
    eventual<int> failing = twice(eventual_from(pool, broken.get_future()));
    broken.set_exception(std::make_exception_ptr(std::runtime_error("no")));
    failing.wait();
    assert(failing.failed());
    pass("eventual: eventual_source sets a value from anywhere; eventual_from brings a std::future in");
}

// Many threads build and wait on graphs of calls at once: each value is checked against the same sum done plainly
template <typename Executor>
void stress(Executor& exec, const char* name)
{
    auto add = nonblocking(exec, [](std::uint64_t a, std::uint64_t b) { return a + b; });
    auto leaf = nonblocking(exec, [](std::uint64_t v) { return v * v; });
    std::atomic<int> wrong{0};
    std::vector<std::thread> ts;
    for (int t = 0; t < 4; ++t)
        ts.emplace_back([&, t] {
            for (std::uint64_t round = 0; round < 60; ++round) {
                // A binary tree of additions over 32 leaves, built bottom up
                std::vector<eventual<std::uint64_t>> level;
                std::uint64_t expect = 0;
                for (std::uint64_t i = 0; i < 32; ++i) {
                    const std::uint64_t v = round * 100 + i + std::uint64_t(t);
                    level.push_back(leaf(v));
                    expect += v * v;
                }
                while (level.size() > 1) {
                    std::vector<eventual<std::uint64_t>> above;
                    for (std::size_t i = 0; i + 1 < level.size(); i += 2)
                        above.push_back(add(level[i], level[i + 1]));
                    level.swap(above);
                }
                if (level.front().get() != expect)
                    ++wrong;
            }
        });
    for (auto& t : ts)
        t.join();
    assert(wrong.load() == 0);
    pass(name);
}

} // namespace

void run_eventual_tests()
{
    {
        work_stealing_task_pool pool(4);
        basics(pool, "eventual: wrapped functions take values or eventuals and return at once (work_stealing_task_pool)");
    }
    {
        mutex_task_pool pool(2);
        task_pool& chosen_at_run_time = pool;
        basics(chosen_at_run_time, "eventual: the same through task_pool&, a pool chosen at run time");
    }
    {
        thread_executor threads;
        basics(threads, "eventual: the same on a std::thread per call (thread_executor)");
    }
    {
        async_executor async;
        basics(async, "eventual: the same through std::async (async_executor)");
    }
    {
        inline_executor here;
        basics(here, "eventual: the same on the calling thread (inline_executor)");
    }
    test_returns_before_its_arguments();
    test_independent_calls_run_together();
    test_waiting_on_the_pools_own_thread();
    test_exceptions_travel();
    results<mini_result>([](std::string s) { return mini_result<std::string, int>::ok(std::move(s)); },
                         [](int e) { return mini_result<std::string, int>::err(e); },
                         "eventual: a result is opened for a function that takes its value; an error skips the call and is passed on");
#if defined(TS_MOVEABLES_TEST_CORE_RESULT)
    results<snicholls::result>([](std::string s) { return snicholls::result<std::string, int>(snicholls::ok(std::move(s))); },
                               [](int e) { return snicholls::result<std::string, int>(snicholls::err(e)); },
                               "eventual: the same with snicholls-core's result<V, E>");
#endif
    test_order_by_eventual_void();
    test_values_that_cannot_be_copied();
    test_sources_and_futures();
    {
        work_stealing_task_pool pool(4);
        stress(pool, "eventual: 4 threads build and wait on 240 trees of 63 calls each (work_stealing_task_pool)");
    }
    {
        mutex_task_pool pool(1);
        stress(pool, "eventual: the same on a pool of one thread, where every waiter helps");
    }
}
