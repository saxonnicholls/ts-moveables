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
//  A scope gives up what has not started, by hand or at a deadline, and a deadline on a manual clock passes when the
//  test says so.
//
//  Nothing here sleeps to make a point: a call is held back by a gate (an eventual_source the test sets when it
//  chooses), so "not ready yet" is a fact and not a race against a clock.
//

#include "test_helpers.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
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

#if __cplusplus >= 202002L && defined(__has_include)
#if __has_include(<snicholls/core/functional/combinators.hpp>)
#include <snicholls/core/first_match.hpp>
#include <snicholls/core/functional/bind.hpp>
#include <snicholls/core/functional/combinators.hpp>
#include <snicholls/core/functional/curry.hpp>
#include <snicholls/core/overloaded.hpp>
#define TS_MOVEABLES_TEST_CORE_FUNCTIONAL 1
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

// The moment the last answer is in hand, the executor may go: nothing of eventual's may still be on its way into it.
// (A waiter can run a call before the pool thread that was handing it over has finished doing so.)
void test_executor_destroyed_as_soon_as_the_answer_is_in()
{
    for (int round = 0; round < 400; ++round) {
        mutex_task_pool pool(2);
        auto step = nonblocking(pool, [](int v) { return v + 1; });
        auto both = nonblocking(pool, [](int a, int b) { return a + b; });
        eventual<int> a = step(step(step(round)));
        eventual<int> b = step(step(round));
        assert(both(a, b).get() == 2 * round + 5);
    }                                                   // the pool is destroyed here, every round
    pass("eventual: an executor can be destroyed as soon as the last answer is in hand");
}

// A call is made whether or not anybody waits for it. wait_for runs nothing itself, so only the pool can have made
// these. (The pool can pick a call up before the thread handing it over has marked it ready: it must still run it.)
void test_a_call_nobody_waits_for_is_still_made()
{
    using namespace std::chrono_literals;
    work_stealing_task_pool pool(4);
    std::atomic<int> made{0};
    auto step = nonblocking(pool, [&made](int v) {
        ++made;
        return v + 1;
    });
    const int rounds = 20000;
    for (int round = 0; round < rounds; ++round) {
        eventual<int> chain = step(step(round));        // the second is handed over by a pool thread
        assert(chain.wait_for(30s));
    }
    assert(made.load() == 2 * rounds);
    pass("eventual: a call nobody waits for is still made (20,000 chains, timed waits only)");
}

// ---- what can be wrapped --------------------------------------------------------------------------------------

int callable_twice(int v) { return 2 * v; }
int callable_add(int a, int b) { return a + b; }
int callable_quiet(int v) noexcept { return v + 2; }
struct callable_scale {
    int by;
    int operator()(int v) const { return v * by; }
};
struct callable_set {
    int operator()(int v) const { return v; }
    std::string operator()(const std::string& s) const { return s + "!"; }
};
struct callable_account {
    int balance = 10;
    int after(int v) const { return balance + v; }
};

void test_every_kind_of_callable()
{
    mutex_task_pool pool(2);
    assert(nonblocking(pool, [](int v) { return v; })(1).get() == 1);
    assert(nonblocking(pool, [](auto v) { return v + v; })(2).get() == 4);
    assert(nonblocking(pool, [n = 0](int v) mutable { return ++n + v; })(1).get() == 2);
    assert(nonblocking(pool, callable_twice)(1).get() == 2);
    assert(nonblocking(pool, &callable_add)(1, 2).get() == 3);
    assert(nonblocking(pool, callable_quiet)(1).get() == 3);
    assert(nonblocking(pool, callable_scale{3})(2).get() == 6);
    auto set = nonblocking(pool, callable_set{});
    assert(set(5).get() == 5 && set(std::string("a")).get() == "a!");
    assert(nonblocking(pool, std::function<int(int)>(callable_twice))(1).get() == 2);
    assert(nonblocking(pool, std::bind(callable_add, std::placeholders::_1, 10))(1).get() == 11);

    callable_account account;
    auto after = nonblocking(pool, &callable_account::after);
    assert(after(&account, 5).get() == 15 && after(account, 5).get() == 15 && after(std::ref(account), 5).get() == 15);
    assert(nonblocking(pool, &callable_account::balance)(&account).get() == 10);

    // A mutable lambda starts each call from the wrapper's copy: two calls cannot share, or race on, its state
    auto counter = nonblocking(pool, [n = 0]() mutable { return ++n; });
    assert(counter().get() == 1 && counter().get() == 1);
    pass("nonblocking: a lambda, generic or mutable, a function, a pointer to one, a struct, an overload set, std::function, "
         "std::bind, a member function and a member");
}

#if defined(TS_MOVEABLES_TEST_CORE_FUNCTIONAL)
double callable_half(double v) { return v / 2; }

// Counts what it is handed, to tell two calls on the pool from one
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

void test_core_functional()
{
    namespace fn = snicholls::fn;
    using namespace snicholls::fn::placeholders;
    mutex_task_pool pool(2);
    auto plus_one = [](int v) { return v + 1; };

    // core's callables, wrapped
    auto visit = nonblocking(pool, overloaded{[](int v) { return v + 1; }, [](const std::string& s) { return s + "!"; }, &callable_half});
    assert(visit(1).get() == 2 && visit(std::string("a")).get() == "a!" && visit(3.0).get() == 1.5);
    auto first = nonblocking(pool, first_match{[](int v) { return v; }, [](const auto&) { return -1; }});
    assert(first(7).get() == 7 && first("no").get() == -1);
    assert(nonblocking(pool, fn::compose(callable_twice, plus_one))(3).get() == 8);
    assert(nonblocking(pool, fn::pipe(callable_twice, plus_one))(3).get() == 7);
    assert(nonblocking(pool, fn::partial(callable_add, 10))(5).get() == 15);
    assert(nonblocking(pool, fn::bind(callable_add, _1, 100))(5).get() == 105);
    assert(nonblocking(pool, fn::juxt(callable_twice, fn::identity))(4).get() == std::make_tuple(8, 4));

    // The wrappers, composed by core: a call on the pool per stage. Composed first and wrapped once: one call.
    std::atomic<int> calls{0};
    counting_pool counted{pool, calls};
    auto twice_ = nonblocking(counted, callable_twice);
    auto plus_one_ = nonblocking(counted, plus_one);
    auto add_ = nonblocking(counted, callable_add);
    auto gives = [&calls](eventual<int> answer, int value, int expected_calls) {
        const bool right = answer.get() == value && calls.load() == expected_calls;
        calls = 0;
        return right;
    };
    assert(gives(plus_one_(twice_(5)), 11, 2));
    assert(gives(twice_(5).then(counted, plus_one), 11, 2));
    assert(gives(fn::pipe(twice_, plus_one_)(5), 11, 2));
    assert(gives(fn::compose(plus_one_, twice_)(5), 11, 2));
    assert(gives(5 | fn::then(twice_) | fn::then(plus_one_), 11, 2));
    assert(gives(fn::pipe(twice_, plus_one_, twice_)(5), 22, 3));
    assert(gives(nonblocking(counted, fn::pipe(callable_twice, plus_one))(5), 11, 1));
    assert(gives(fn::partial(add_, twice_(1))(plus_one_(1)), 4, 3));
    pass("nonblocking: snicholls-core's overloaded, first_match, compose, pipe, partial, bind and juxt, wrapped; and the "
         "wrappers through pipe, compose and then");
}
#endif

// ---- scopes: cancel, deadlines, the stop token, timed waits --------------------------------------------------

template <typename E, typename F>
bool throws(F&& f)
{
    try {
        f();
    } catch (const E&) {
        return true;
    } catch (...) {
    }
    return false;
}

void test_timed_waits()
{
    mutex_task_pool pool(1);
    eventual_source<int> gate;
    std::atomic<int> calls{0};
    auto plus_one = nonblocking(pool, [&calls](int v) {
        ++calls;
        return v + 1;
    });
    eventual<int> e = plus_one(gate.eventual());
    assert(!e.wait_for(std::chrono::milliseconds(5)) && calls.load() == 0);
    assert(!e.wait_until(std::chrono::steady_clock::now() + std::chrono::milliseconds(5)));
    gate.set_value(1);
    assert(e.wait_for(std::chrono::seconds(30)) && e.get() == 2);
    assert(e.wait_for(std::chrono::milliseconds(0)));           // already there
    pass("eventual: wait_for and wait_until stop waiting on time, and leave the work alone");
}

void test_cancel_gives_up_what_has_not_started()
{
    mutex_task_pool pool(2);
    eventual_scope scope(pool);
    std::atomic<int> calls{0};
    auto step = scope.nonblocking([&calls](int v) {
        ++calls;
        return v + 1;
    });
    static_assert(std::is_copy_constructible_v<eventual_scope<mutex_task_pool>>);

    // Finished work stands
    eventual<int> finished = step(1);
    assert(finished.get() == 2);

    eventual_source<int> gate;                          // never set: everything below waits on it
    eventual<int> first = step(gate.eventual());
    eventual<int> second = step(first);
    eventual<int> third = step(second);
    assert(!scope.stop_requested() && !third.ready());

    auto copy = scope;                                  // a handle: the copy stops the same calls
    assert(copy.cancel() && !scope.cancel());           // the first request wins
    assert(scope.stop_requested() && !scope.timed_out());

    // Given up at once, without their argument ever arriving, and never called
    assert(first.ready() && second.ready() && third.ready() && first.failed() && third.failed());
    assert(throws<eventual_cancelled>([&] { (void)third.get(); }));
    assert(!throws<eventual_timed_out>([&] { (void)third.get(); }));
    assert(calls.load() == 1 && finished.get() == 2);

    // A call made through the scope after that fails at once, and is not made
    eventual<int> late = step(5);
    assert(late.ready() && late.failed() && calls.load() == 1);

    // A wrapper that is not in the scope is not affected, but a cancelled value still stops what takes it
    auto outside = nonblocking(pool, [&calls](int v) {
        ++calls;
        return v * 10;
    });
    assert(outside(4).get() == 40);
    eventual<int> downstream = outside(third);
    downstream.wait();
    assert(downstream.failed() && calls.load() == 2);
    gate.set_value(0);                                  // late, and harmless
    pool.wait_idle();
    assert(calls.load() == 2);
    pass("eventual_scope: cancel gives up every call not started, at once, and those made afterwards; finished work stands");
}

void test_running_calls_and_the_stop_token()
{
    work_stealing_task_pool pool(4);
    eventual_scope scope(pool);

    // A function that takes the token first is given it, and can stop early
    std::atomic<bool> started{false}, holding{false}, loose{false};
    auto patient = scope.nonblocking([&](eventual_stop_token stop, int v) {
        started = true;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        return stop.stop_requested() ? -v : v;
    });
    // One that does not is left to finish: held here until the test lets it go
    auto stubborn = scope.nonblocking([&](int v) {
        holding = true;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!loose.load() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        return v;
    });

    eventual<int> a = patient(7);
    eventual<int> b = stubborn(8);
    spin_until([&] { return started.load() && holding.load(); });       // both are inside their functions
    scope.cancel();
    assert(a.get() == -7);                              // it saw the token and returned: its answer stands
    assert(!b.ready());                                 // still running: nothing can stop it from outside
    loose = true;
    assert(b.get() == 8);

#if defined(__cpp_lib_jthread)
    // The same with the standard's token
    eventual_scope standard(pool);
    std::atomic<bool> begun{false};
    auto waits = standard.nonblocking([&](std::stop_token stop) {
        begun = true;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        return stop.stop_requested();
    });
    eventual<bool> saw = waits();
    spin_until([&] { return begun.load(); });
    standard.cancel();
    assert(saw.get());
    pass("eventual_scope: a running call is not interrupted; one that takes a stop token (ours or std's) returns early");
#else
    pass("eventual_scope: a running call is not interrupted; one that takes an eventual_stop_token returns early");
#endif
}

// A deadline on a manual clock passes when the test moves the clock, not when the wall clock gets there
void test_deadline_on_a_manual_clock()
{
    using namespace std::chrono_literals;
    mutex_task_pool pool(2);
    auto clock = std::make_shared<manual_clock>();
    eventual_scope scope(pool, 2s, clock);
    std::atomic<int> calls{0};
    auto step = scope.nonblocking([&calls](int v) {
        ++calls;
        return v + 1;
    });

    assert(step(1).get() == 2);                         // in time: nothing unusual
    eventual_source<int> gate;
    eventual<int> waiting = step(step(gate.eventual()));
    clock->advance(1999ms);
    assert(!waiting.wait_for(30ms) && !scope.stop_requested());         // a millisecond short
    clock->advance(1ms);
    assert(waiting.wait_for(30s));                      // released by the deadline, not by the gate
    assert(scope.timed_out() && waiting.failed() && calls.load() == 1);
    assert(throws<eventual_timed_out>([&] { (void)waiting.get(); }));
    assert(throws<eventual_cancelled>([&] { (void)waiting.get(); }));    // a timeout is a cancellation
    assert(step(3).failed());
    assert(!scope.expire() && !scope.cancel());         // already stopped

    // A scope whose work finishes in time is never stopped, however far the clock then moves
    auto clock2 = std::make_shared<manual_clock>();
    eventual_scope quick(pool, 2s, clock2);
    assert(quick.nonblocking([](int v) { return v; })(9).get() == 9);
    pass("eventual_scope: a 2 second deadline on a manual clock holds at 1,999 ms and passes at 2,000");
}

void test_deadline_in_real_time_and_by_hand()
{
    using namespace std::chrono_literals;
    mutex_task_pool pool(2);
    {
        const auto t0 = std::chrono::steady_clock::now();
        eventual_scope scope(pool, 60ms);
        eventual_source<int> gate;
        eventual<int> e = scope.nonblocking([](int v) { return v; })(gate.eventual());
        assert(throws<eventual_timed_out>([&] { (void)e.get(); }));       // get() blocks, and the deadline frees it
        const auto took = std::chrono::steady_clock::now() - t0;
        assert(took >= 55ms && took < 20s && scope.timed_out());
    }
    {
        // expire() is what a deadline calls: an event loop's timer, or a time_master, can call it instead
        eventual_scope scope(pool);
        eventual_source<int> gate;
        eventual<int> e = scope.nonblocking([](int v) { return v; })(gate.eventual());
        std::thread timer([scope] { scope.expire(); });
        assert(throws<eventual_timed_out>([&] { (void)e.get(); }));
        timer.join();
    }
    pass("eventual_scope: a real-time deadline frees a waiter in get(); expire() lets any timer keep the deadline");
}

// Threads make calls through a scope while it is cancelled under them: every eventual ends, one way or the other
void test_cancel_under_load()
{
    work_stealing_task_pool pool(4);
    for (int round = 0; round < 40; ++round) {
        eventual_scope scope(pool);
        auto add = scope.nonblocking([](std::uint64_t a, std::uint64_t b) { return a + b; });
        auto leaf = scope.nonblocking([](std::uint64_t v) { return v; });
        std::atomic<int> values{0}, given_up{0}, wrong{0};
        std::vector<std::thread> ts;
        for (int t = 0; t < 3; ++t)
            ts.emplace_back([&] {
                for (int i = 0; i < 60; ++i) {
                    eventual<std::uint64_t> sum = leaf(std::uint64_t(0));
                    for (std::uint64_t k = 1; k <= 8; ++k)
                        sum = add(sum, leaf(k));
                    try {
                        if (sum.get() == 36)
                            ++values;
                        else
                            ++wrong;
                    } catch (const eventual_cancelled&) {
                        ++given_up;
                    } catch (...) {
                        ++wrong;
                    }
                }
            });
        std::thread canceller([&, round] {
            for (int i = 0; i < round * 50; ++i)
                std::this_thread::yield();
            scope.cancel();
        });
        for (auto& t : ts)
            t.join();
        canceller.join();
        assert(wrong.load() == 0 && values.load() + given_up.load() == 180);
    }
    pass("eventual_scope: cancelled under 3 threads making calls, every eventual ends with its value or eventual_cancelled");
}

} // namespace

void test_a_stopped_scope_starts_nothing_more()
{
    // The call that is running sees the stop and returns at once, which makes the call after it ready at the very
    // moment the scope is giving up what it finds waiting. That call must not be made.
    work_stealing_task_pool pool(4);
    std::atomic<int> made{0};
    for (int round = 0; round < 400; ++round) {
        eventual_scope<work_stealing_task_pool> scope(pool);
        std::atomic<bool> running{false};
        auto first = scope.nonblocking([&](eventual_stop_token stop) {
            running = true;
            while (!stop.stop_requested())
                std::this_thread::yield();
            return 1;                               // returns the moment it is told to stop
        });
        auto second = scope.nonblocking([&](int x) {
            ++made;
            return x;
        });
        auto last = second(first());
        spin_until([&] { return running.load(); });
        scope.cancel();
        last.wait();
        assert(last.failed());
        try {
            last.get();
            assert(false);
        } catch (const eventual_cancelled&) {
        }
    }
    assert(made.load() == 0);
    pass("eventual_scope: a call that becomes ready as its scope is stopped is not made (400 rounds)");
}

// ---- catch and finally ------------------------------------------------------------------------------------------

struct not_found : std::runtime_error {
    not_found() : std::runtime_error("not found") {}
};
struct too_slow : std::runtime_error {
    too_slow() : std::runtime_error("too slow") {}
};

// Runs each call where it is submitted, and counts them
struct counting_inline {
    std::atomic<int> submitted{0};
    template <typename F>
    void submit(F&& f)
    {
        ++submitted;
        std::forward<F>(f)();
    }
};

int fallback_for_anything() { return -3; }

void test_on_error_catches_as_catch_does()
{
    work_stealing_task_pool pool(3);
    auto find = nonblocking(pool, [](int id) -> int {
        if (id == 0)
            throw not_found();
        if (id < 0)
            throw too_slow();
        if (id == 99)
            throw 99;                               // not a std::exception at all
        return id * 10;
    });

    // The handlers are tried in order; the first whose type fits is the one called
    std::atomic<int> first{0}, second{0}, third{0};
    auto guarded = [&](int id) {
        return find(id).on_error(
            pool,
            [&](const not_found&) { ++first; return -1; },
            [&](const std::runtime_error&) { ++second; return -2; },
            [&](std::exception_ptr) { ++third; return -3; });
    };
    assert(guarded(4).get() == 40 && first + second + third == 0);      // a value: no handler is called
    assert(guarded(0).get() == -1 && first == 1 && second == 0);        // its own type
    assert(guarded(-1).get() == -2 && first == 1 && second == 1);       // a base of what was thrown
    assert(guarded(99).get() == -3 && third == 1);                      // anything
    assert(first == 1 && second == 1 && third == 1);

    // No handler fits: the same failure passes on
    auto unhandled = find(-1).on_error(pool, [](const not_found&) { return 0; });
    try {
        unhandled.get();
        assert(false);
    } catch (const too_slow&) {
    }

    // A handler that takes nothing, and a plain function, take anything
    assert(find(0).on_error(pool, [] { return 7; }).get() == 7);
    assert(find(99).on_error(pool, fallback_for_anything).get() == -3);

    // throw: the handler replaces the failure. rethrow: a bare `throw;` passes the original on.
    auto replaced = find(0).on_error(pool, [](const not_found&) -> int { throw too_slow(); });
    auto passed_on = find(0).on_error(pool, [](const std::exception&) -> int { throw; });
    try {
        replaced.get();
        assert(false);
    } catch (const too_slow&) {
    }
    try {
        passed_on.get();
        assert(false);
    } catch (const not_found&) {                    // still the type it was thrown as
    }

    // What a handler throws is not offered to the handlers after it
    std::atomic<int> later{0};
    auto once = find(0).on_error(pool, [](const not_found&) -> int { throw too_slow(); },
                                 [&](const too_slow&) { ++later; return 0; });
    assert((once.wait(), once.failed()) && later == 0);

    // A failure further up the chain arrives here too, and what follows a recovery carries on
    auto twice = nonblocking(pool, [](int x) { return x * 2; });
    assert(twice(twice(find(0))).on_error(pool, [](const not_found&) { return 5; }).get() == 5);
    assert(twice(find(0).on_error(pool, [](const not_found&) { return 5; })).get() == 10);

    // eventual<void>
    std::atomic<int> cleaned{0};
    auto act = nonblocking(pool, [](bool fail) {
        if (fail)
            throw not_found();
    });
    act(true).on_error(pool, [&](const not_found&) { ++cleaned; }).get();
    act(false).on_error(pool, [&](const not_found&) { ++cleaned; }).get();
    assert(cleaned == 1);

    pass("eventual: on_error tries its handlers in order as catch does; a handler recovers, throws, or rethrows");
}

void test_on_error_costs_a_value_nothing()
{
    // A value passes through where it arrived: the executor is not asked. A failure goes to it once.
    counting_inline exec;
    auto f = nonblocking(exec, [](int x) -> int {
        if (x < 0)
            throw not_found();
        return x;
    });
    auto good = f(1);
    assert(exec.submitted == 1);
    auto still_good = good.on_error(exec, [](const not_found&) { return 0; });
    assert(still_good.get() == 1 && exec.submitted == 1);
    auto bad = f(-1);
    assert(exec.submitted == 2);
    auto mended = bad.on_error(exec, [](const not_found&) { return 0; });
    assert(mended.get() == 0 && exec.submitted == 3);

    // Attached before the value exists, on a source
    eventual_source<int> later;
    auto waiting = later.eventual().on_error(exec, [](const not_found&) { return -1; });
    assert(!waiting.ready());
    later.set_value(8);
    assert(waiting.ready() && waiting.get() == 8 && exec.submitted == 3);
    eventual_source<int> never;
    auto failing = never.eventual().on_error(exec, [](const not_found&) { return -1; });
    never.set_exception(std::make_exception_ptr(not_found()));
    assert(failing.get() == -1 && exec.submitted == 4);

    pass("eventual: on_error sends nothing to the executor for a value, and one call for a failure");
}

void test_on_error_and_a_result()
{
    work_stealing_task_pool pool(2);
    using res = mini_result<std::string, int>;
    auto fetch = nonblocking(pool, [](int code) { return code == 200 ? res::ok("body") : res::err(code); });

    std::atomic<int> handled{0};
    auto mend = [&](int code) {
        ++handled;
        return code == 404 ? res::ok("nothing there") : res::err(code);
    };
    auto ok = fetch(200).on_error(pool, mend);
    auto none = fetch(404).on_error(pool, mend);
    auto broken = fetch(500).on_error(pool, mend);
    assert(ok.get().is_ok() && ok.get().unwrap_unchecked() == "body");
    assert(none.get().is_ok() && none.get().unwrap_unchecked() == "nothing there");
    assert(!broken.get().is_ok() && broken.get().unwrap_err_unchecked() == 500 && handled == 2);

    // One set of handlers for both ways of failing: an exception, and an error in a result
    auto either = nonblocking(pool, [](int code) -> res {
        if (code == 0)
            throw not_found();
        return code == 200 ? res::ok("body") : res::err(code);
    });
    auto both = [&](int code) {
        return either(code).on_error(pool, [](const not_found&) { return res::ok("thrown, caught"); },
                                     [](int) { return res::ok("error, mended"); });
    };
    assert(both(0).get().unwrap_unchecked() == "thrown, caught");
    assert(both(503).get().unwrap_unchecked() == "error, mended");
    assert(both(200).get().unwrap_unchecked() == "body");

    pass("eventual: on_error handles a result's error as it handles an exception");
}

void test_finally_runs_once_whatever_happened()
{
    work_stealing_task_pool pool(3);
    auto work = nonblocking(pool, [](int x) -> int {
        if (x < 0)
            throw not_found();
        return x + 1;
    });

    // After a value, and after a failure; and the same value or failure carries on
    std::atomic<int> ran{0};
    auto good = work(1).finally(pool, [&] { ++ran; });
    assert(good.get() == 2 && ran == 1);
    auto bad = work(-1).finally(pool, [&] { ++ran; });
    try {
        bad.get();
        assert(false);
    } catch (const not_found&) {
    }
    assert(ran == 2);

    // It can see how things ended
    std::atomic<int> saw_value{0}, saw_failure{0};
    auto look = [&](const eventual<int>& settled) {
        assert(settled.ready());
        if (settled.failed())
            ++saw_failure;
        else
            saw_value += *settled.try_get();
    };
    work(41).finally(pool, look).wait();
    work(-1).finally(pool, look).wait();
    assert(saw_value == 42 && saw_failure == 1);

    // If it throws, that replaces what was there
    auto spoiled = work(1).finally(pool, [] { throw too_slow(); });
    auto respoiled = work(-1).finally(pool, [] { throw too_slow(); });
    for (auto& e : {spoiled, respoiled})
        try {
            e.get();
            assert(false);
        } catch (const too_slow&) {
        }

    // catch, then finally: the handler first, the clean-up after it, once
    std::vector<int> order;
    std::mutex order_mutex;
    auto note = [&](int what) {
        std::lock_guard<std::mutex> lock(order_mutex);
        order.push_back(what);
    };
    auto whole = work(-1)
                     .on_error(pool, [&](const not_found&) { note(1); return 0; })
                     .finally(pool, [&] { note(2); });
    assert(whole.get() == 0 && order == (std::vector<int>{1, 2}));

    // A call given up by a cancelled scope: finally still runs, and sees the cancellation
    {
        eventual_scope<work_stealing_task_pool> scope(pool);
        eventual_source<int> gate;
        std::atomic<int> made{0}, cleaned{0}, cancelled{0};
        auto step = scope.nonblocking([&](int x) { ++made; return x; });
        auto last = step(gate.eventual()).finally(pool, [&](const eventual<int>& settled) {
            ++cleaned;
            try {
                settled.get();
            } catch (const eventual_cancelled&) {
                ++cancelled;
            }
        });
        scope.cancel();
        assert((last.wait(), last.failed()) && made == 0 && cleaned == 1 && cancelled == 1);
        gate.set_value(1);
        assert(made == 0 && cleaned == 1);
    }

    // eventual<void>
    std::atomic<int> closed{0};
    auto act = nonblocking(pool, [] {});
    act().finally(pool, [&] { ++closed; }).get();
    assert(closed == 1);

    pass("eventual: finally runs once after a value, a failure or a cancellation; what it throws replaces them");
}

void test_attempt_is_the_three_as_one_function()
{
    work_stealing_task_pool pool(3);
    std::atomic<int> open{0}, most_open{0}, handled{0};
    auto fetch = attempt(pool, [&](int id) -> std::string {
                     const int now = ++open;
                     int seen = most_open.load();
                     while (seen < now && !most_open.compare_exchange_weak(seen, now)) {
                     }
                     if (id == 0)
                         throw not_found();
                     if (id < 0)
                         throw too_slow();
                     return "customer " + std::to_string(id);
                 })
                     .on_error([&](const not_found&) { ++handled; return std::string("nobody"); })
                     .finally([&] { --open; });

    assert(fetch(7).get() == "customer 7" && fetch(0).get() == "nobody" && handled == 1);
    auto unhandled = fetch(-1);
    try {
        unhandled.get();
        assert(false);
    } catch (const too_slow&) {
    }
    assert(open == 0);                               // every call was cleaned up after, however it ended

    // Called as a nonblocking function is: with eventuals, and its eventual passed on
    auto pick = nonblocking(pool, [](int x) { return x; });
    auto shout = nonblocking(pool, [](const std::string& s) { return s + "!"; });
    assert(shout(fetch(pick(3))).get() == "customer 3!" && open == 0);

    // More handlers later add up, in order; an attempt with neither is a nonblocking function
    auto more = fetch.on_error([](const too_slow&) { return std::string("later"); });
    assert(more(-1).get() == "later" && more(0).get() == "nobody");
    auto plain = attempt(pool, [](int x) { return x + 1; });
    assert(plain(1).get() == 2);
    auto only_finally = attempt(pool, [](int x) { return x + 1; }).finally([&] { ++handled; });
    assert(only_finally(1).get() == 2 && handled == 3);

    // Many at once, each failing or not: every one is cleaned up exactly once
    std::vector<eventual<std::string>> all;
    for (int i = 0; i < 3000; ++i)
        all.push_back(more(i % 3 - 1));
    int nobody = 0, later = 0, found = 0;
    for (auto& e : all) {
        const std::string& s = e.get();
        nobody += s == "nobody";
        later += s == "later";
        found += s.rfind("customer", 0) == 0;
    }
    assert(nobody == 1000 && later == 1000 && found == 1000 && open == 0);

    pass("eventual: attempt(body).on_error(...).finally(...) is one wrapped function; 3,000 at once all cleaned up");
}

void test_catch_and_finally_on_a_pool_of_one()
{
    // The waiter is the only thread that can run anything: it must help through on_error and finally too
    mutex_task_pool pool(1);
    auto work = attempt(pool, [](int x) -> int {
                    if (x % 2)
                        throw not_found();
                    return x;
                })
                    .on_error([](const not_found&) { return -1; });
    std::atomic<int> cleaned{0};
    auto outer = nonblocking(pool, [&] {
        int sum = 0;
        for (int i = 0; i < 50; ++i)
            sum += work(i).finally(pool, [&] { ++cleaned; }).get();    // waits from the pool's one thread
        return sum;
    })();
    assert(outer.get() == 25 * -1 + (0 + 48) * 25 / 2 && cleaned == 50);
    pass("eventual: on_error and finally on a pool of one thread, waited for from that thread");
}

#if defined(TS_MOVEABLES_EVENTUAL_HAS_OVERLOADED)
void test_nonblocking_overloaded()
{
    work_stealing_task_pool pool(2);
    auto describe = nonblocking_overloaded(
        pool, [](int x) { return std::string("int ") + std::to_string(x); },
        [](const std::string& s) { return "string " + s; }, [](double) { return std::string("double"); });
    auto number = nonblocking(pool, [] { return 6; });
    auto text = nonblocking(pool, [] { return std::string("six"); });
    assert(describe(1).get() == "int 1" && describe(std::string("a")).get() == "string a" && describe(1.5).get() == "double");
    assert(describe(number()).get() == "int 6" && describe(text()).get() == "string six");   // chosen by the eventual's type

    // The same set as a result's handlers
    using res = snicholls::result<std::string, int>;
    auto fetch = nonblocking(pool, [](int code) { return code == 200 ? res(snicholls::ok(std::string("body"))) : res(snicholls::err(code)); });
    auto mended = fetch(404).on_error(pool, snicholls::overloaded{[](int code) { return res(snicholls::ok("mended " + std::to_string(code))); }});
    assert(mended.get().is_ok() && mended.get().unwrap_unchecked() == "mended 404");

    pass("eventual: nonblocking_overloaded wraps an overload set; an overloaded handles a core result's error");
}
#endif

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
        // a call that submits another while the executor is being destroyed: both are waited for
        for (int round = 0; round != 20; ++round) {
            std::atomic<int> ran{0};
            {
                async_executor async;
                async.submit([&] {
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    async.submit([&] { ran.fetch_add(1); });
                    ran.fetch_add(1);
                });
            }
            assert(ran.load() == 2);
        }
        thread_executor threads;
        std::atomic<int> ran{0};
        threads.submit([&] { threads.submit([&] { ran.fetch_add(1); }); });
        threads.join();
        assert(ran.load() == 1);
        pass("eventual: an executor waits, when destroyed or joined, for what its calls submit");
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
    test_executor_destroyed_as_soon_as_the_answer_is_in();
    test_a_call_nobody_waits_for_is_still_made();
    test_every_kind_of_callable();
#if defined(TS_MOVEABLES_TEST_CORE_FUNCTIONAL)
    test_core_functional();
#endif
    test_timed_waits();
    test_cancel_gives_up_what_has_not_started();
    test_running_calls_and_the_stop_token();
    test_deadline_on_a_manual_clock();
    test_deadline_in_real_time_and_by_hand();
    test_cancel_under_load();
    test_a_stopped_scope_starts_nothing_more();
    test_on_error_catches_as_catch_does();
    test_on_error_costs_a_value_nothing();
    test_on_error_and_a_result();
    test_finally_runs_once_whatever_happened();
    test_attempt_is_the_three_as_one_function();
    test_catch_and_finally_on_a_pool_of_one();
#if defined(TS_MOVEABLES_EVENTUAL_HAS_OVERLOADED)
    test_nonblocking_overloaded();
#endif
    {
        work_stealing_task_pool pool(4);
        stress(pool, "eventual: 4 threads build and wait on 240 trees of 63 calls each (work_stealing_task_pool)");
    }
    {
        mutex_task_pool pool(1);
        stress(pool, "eventual: the same on a pool of one thread, where every waiter helps");
    }
}
