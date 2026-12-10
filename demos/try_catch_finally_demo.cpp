//
//  try_catch_finally_demo.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - try, catch and finally for calls that have not happened yet (concurrent/eventual.hpp).
//
//  The language's try, catch and destructors work on the code that is running now. A call made through
//  nonblocking() has not happened yet: the try block around it is left before it runs, and a destructor runs
//  when the scope is left, not when the chain has settled. Three things take their place:
//
//      eventual.on_error(executor, handlers...)    catch: handlers tried in order, by the type each takes
//      eventual.finally(executor, f)               finally: once, whatever happened
//      attempt(executor, body).on_error(...).finally(...)      the three as one wrapped function
//
//  The functions below are ordinary blocking code that throws ordinary exceptions. None of them is changed.
//
//   1. What the language's own try and RAII do with a call that has not happened
//   2. catch: seven things thrown, five handlers, and which handler each reaches
//   3. throw and rethrow: translating a failure, and passing the original on
//   4. finally: once after every way a call can end, and what it sees
//   5. Several calls that may each fail, and cleaning up from an uncertain state: a transfer
//   6. Nesting: an inner attempt inside an outer one
//   7. A deadline, caught: fall back to a cached answer
//   8. Errors as values: a result's error, handled by the same handlers        (C++20, with snicholls-core)
//   9. attempt, many at once: 3,000 calls failing five ways, every one cleaned up once
//
//  Exits non-zero if any answer is wrong, a handler ran that should not have, or clean-up ran other than once.
//
//  Build and run:   make demo-try-catch-finally
//

#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "concurrent/eventual.hpp"
#include "concurrent/thread_pool.hpp"

#if __cplusplus >= 202002L && defined(__has_include)
#if __has_include(<snicholls/core/result.hpp>) && __has_include(<snicholls/core/overloaded.hpp>)
#include <snicholls/core/overloaded.hpp>
#include <snicholls/core/result.hpp>
#define TCF_DEMO_CORE 1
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

// ---- the errors: two families, and two things that are not std::exceptions at all ------------------------------

struct payment_error : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct insufficient_funds : payment_error {
    insufficient_funds() : payment_error("insufficient funds") {}
};
struct account_frozen : payment_error {
    account_frozen() : payment_error("account frozen") {}
};

struct network_error : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct connection_refused : network_error {
    connection_refused() : network_error("connection refused") {}
};
struct request_timed_out : network_error {
    request_timed_out() : network_error("request timed out") {}
};

enum class legacy_code { disk_full = 28 };          // old code throws an enum; older code throws an int

// What was thrown, by name: get() rethrows it here, on the thread that asks
template <typename T>
std::string outcome(const eventual<T>& e)
{
    try {
        e.get();
        return "a value";
    } catch (const insufficient_funds&) {
        return "insufficient_funds";
    } catch (const account_frozen&) {
        return "account_frozen";
    } catch (const payment_error& x) {
        return std::string("payment_error(") + x.what() + ")";
    } catch (const connection_refused&) {
        return "connection_refused";
    } catch (const request_timed_out&) {
        return "request_timed_out";
    } catch (const eventual_timed_out&) {
        return "eventual_timed_out";
    } catch (const eventual_cancelled&) {
        return "eventual_cancelled";
    } catch (const std::bad_alloc&) {
        return "bad_alloc";
    } catch (const std::exception& x) {
        return std::string("exception(") + x.what() + ")";
    } catch (legacy_code) {
        return "legacy_code";
    } catch (int) {
        return "int";
    }
}

// Legacy blocking code: it does some work, then fails in the way it is asked to
enum class fail { no, funds, frozen, refused, timeout, alloc, code, number };
const char* name_of(fail f)
{
    switch (f) {
    case fail::no: return "nothing";
    case fail::funds: return "insufficient_funds";
    case fail::frozen: return "account_frozen";
    case fail::refused: return "connection_refused";
    case fail::timeout: return "request_timed_out";
    case fail::alloc: return "std::bad_alloc";
    case fail::code: return "legacy_code (an enum)";
    case fail::number: return "42 (an int)";
    }
    return "?";
}
int charge(fail how)
{
    std::this_thread::sleep_for(2ms);
    switch (how) {
    case fail::no: return 100;
    case fail::funds: throw insufficient_funds();
    case fail::frozen: throw account_frozen();
    case fail::refused: throw connection_refused();
    case fail::timeout: throw request_timed_out();
    case fail::alloc: throw std::bad_alloc();
    case fail::code: throw legacy_code::disk_full;
    case fail::number: throw 42;
    }
    return 0;
}

// ---- 1. what the language does ---------------------------------------------------------------------------------

void the_language_alone()
{
    std::printf("1. The language's own try and RAII, around a call that has not happened yet\n");
    work_stealing_task_pool pool(4);

    std::atomic<bool> closed_before_the_call_ended{false};
    std::atomic<bool> call_ended{false};
    struct closer {
        std::atomic<bool>& ended;
        std::atomic<bool>& early;
        ~closer() { early = !ended.load(); }        // the "connection" is closed here
    };
    bool caught = false;
    eventual<int> later;
    try {
        closer guard{call_ended, closed_before_the_call_ended};
        later = nonblocking(pool, [&](fail how) {
            std::this_thread::sleep_for(20ms);
            call_ended = true;
            return charge(how);
        })(fail::funds);
    } catch (const insufficient_funds&) {
        caught = true;                              // never: nothing has been thrown yet
    }
    later.wait();
    std::printf("   try { ... } catch (insufficient_funds):   caught: %s. The failure is in the eventual: %s\n",
                caught ? "yes" : "no", outcome(later).c_str());
    std::printf("   a guard's destructor in that block:       ran before the call had finished: %s\n",
                closed_before_the_call_ended ? "yes" : "no");
    expect(!caught && later.failed() && closed_before_the_call_ended, "the language caught a call that had not happened");
}

// ---- 2. catch --------------------------------------------------------------------------------------------------

void catching_by_type()
{
    std::printf("\n2. catch: handlers are tried in order, as catch clauses are\n");
    std::printf("   handlers: (a) insufficient_funds  (b) payment_error  (c) network_error  (d) legacy_code  (e) anything\n");
    work_stealing_task_pool pool(4);
    auto charge_ = nonblocking(pool, charge);

    std::atomic<int> a{0}, b{0}, c{0}, d{0}, e{0};
    auto guarded = [&](fail how) {
        return charge_(how).on_error(
            pool,
            [&](const insufficient_funds&) { ++a; return -1; },    // the most derived first, as with catch
            [&](const payment_error&) { ++b; return -2; },         // its base: account_frozen lands here
            [&](const network_error&) { ++c; return -3; },         // another family
            [&](legacy_code) { ++d; return -4; },                  // not a std::exception
            [&](std::exception_ptr) { ++e; return -5; });          // anything else
    };
    struct row {
        fail thrown;
        int expect;
        const char* handler;
    };
    const row rows[] = {{fail::no, 100, "none: the value passes through"},
                        {fail::funds, -1, "(a) its own type"},
                        {fail::frozen, -2, "(b) a base of what was thrown"},
                        {fail::refused, -3, "(c)"},
                        {fail::timeout, -3, "(c)"},
                        {fail::code, -4, "(d)"},
                        {fail::alloc, -5, "(e)"},
                        {fail::number, -5, "(e)"}};
    for (const row& r : rows) {
        const int got = guarded(r.thrown).get();
        std::printf("   thrown: %-24s -> %4d   %s\n", name_of(r.thrown), got, r.handler);
        expect(got == r.expect, "a handler other than the right one took it");
    }
    expect(a == 1 && b == 1 && c == 2 && d == 1 && e == 2, "a handler ran more or less often than it should");

    // No handler fits: the failure passes on, untouched, to whoever asks
    auto unhandled = charge_(fail::refused).on_error(pool, [](const payment_error&) { return 0; });
    std::printf("   only a payment_error handler, connection_refused thrown: passes on as %s\n", outcome(unhandled).c_str());
    expect(outcome(unhandled) == "connection_refused", "an unhandled failure did not pass on");

    // A failure further up a chain reaches a handler at the end of it, and nothing between is called
    std::atomic<int> between{0};
    auto tax_ = nonblocking(pool, [&](int amount) { ++between; return amount + 10; });
    auto chain = tax_(tax_(tax_(charge_(fail::frozen)))).on_error(pool, [](const account_frozen&) { return 0; });
    std::printf("   charge -> tax -> tax -> tax, charge throws:               handled at the end: %d; tax called %d times\n",
                chain.get(), between.load());
    expect(chain.get() == 0 && between == 0, "a call was made on a failed argument");

    // After a recovery the chain carries on
    auto recovered = tax_(charge_(fail::funds).on_error(pool, [](const insufficient_funds&) { return 0; }));
    std::printf("   recover with 0, then tax:                                 %d\n", recovered.get());
    expect(recovered.get() == 10, "the chain did not carry on after a recovery");
}

// ---- 3. throw and rethrow --------------------------------------------------------------------------------------

void throw_and_rethrow()
{
    std::printf("\n3. throw and rethrow\n");
    work_stealing_task_pool pool(4);
    auto charge_ = nonblocking(pool, charge);

    // throw: translate a low-level failure into the caller's vocabulary
    auto translated = charge_(fail::refused).on_error(pool, [](const network_error& x) -> int {
        throw payment_error(std::string("could not reach the bank: ") + x.what());
    });
    std::printf("   throw another:        connection_refused became %s\n", outcome(translated).c_str());
    expect(outcome(translated) == "payment_error(could not reach the bank: connection refused)", "throw did not replace");

    // rethrow: look at it, then pass the original on with a bare `throw;`. It keeps the type it was thrown as,
    // though the handler only knew it as a std::exception.
    std::atomic<int> logged{0};
    auto observed = charge_(fail::frozen).on_error(pool, [&](const std::exception&) -> int {
        ++logged;
        throw;
    });
    const std::string observed_as = outcome(observed);
    std::printf("   a bare `throw;`:      logged %d, caught as std::exception, passed on as %s\n", logged.load(),
                observed_as.c_str());
    expect(logged == 1 && outcome(observed) == "account_frozen", "rethrow lost the original");

    // What a handler throws is not offered to the handlers after it, exactly as with catch clauses
    std::atomic<int> second{0};
    auto once = charge_(fail::funds).on_error(pool, [](const insufficient_funds&) -> int { throw account_frozen(); },
                                              [&](const account_frozen&) { ++second; return 0; });
    std::printf("   thrown by a handler:  the next handler was called %d times; passed on as %s\n",
                (once.wait(), second.load()), outcome(once).c_str());
    expect(second == 0 && outcome(once) == "account_frozen", "a handler caught what an earlier handler threw");

    // To catch that too, add another on_error: an outer try around an inner one
    auto outer = once.on_error(pool, [](const account_frozen&) { return -9; });
    std::printf("   a second on_error:    catches what the first one's handler threw: %d\n", outer.get());
    expect(outer.get() == -9, "an outer on_error did not catch the inner handler's exception");

    // Retry: a handler is ordinary code, and may call the blocking function again
    std::atomic<int> tries{0};
    auto flaky = [&](fail how) {
        return ++tries < 3 ? charge(how) : charge(fail::no);
    };
    auto retried = nonblocking(pool, flaky)(fail::timeout).on_error(pool, [&](const request_timed_out&) {
        for (;;)
            try {
                return flaky(fail::timeout);
            } catch (const request_timed_out&) {
            }
    });
    std::printf("   retry in a handler:   %d after %d tries\n", retried.get(), tries.load());
    expect(retried.get() == 100 && tries == 3, "the retry did not get there");
}

// ---- 4. finally ------------------------------------------------------------------------------------------------

void finally_always_once()
{
    std::printf("\n4. finally: once, after every way a call can end\n");
    work_stealing_task_pool pool(4);
    auto charge_ = nonblocking(pool, charge);

    struct seen {
        std::atomic<int> ran{0};
        std::string what;
        std::mutex mutex;
    };
    auto watch = [](seen& s) {
        return [&s](const eventual<int>& settled) {  // finally is given the settled eventual
            ++s.ran;
            std::lock_guard<std::mutex> lock(s.mutex);
            s.what = settled.failed() ? "a failure" : "the value " + std::to_string(*settled.try_get());
        };
    };
    auto line = [](const char* ending, seen& s, const eventual<int>& after, const char* expected) {
        const std::string out = outcome(after);
        std::printf("   %-34s finally ran %d time, saw %-14s carries on: %s\n", ending, s.ran.load(), s.what.c_str(),
                    out.c_str());
        expect(s.ran == 1, "finally did not run exactly once");
        expect(out == expected, "what carried on after finally was wrong");
    };

    seen s1, s2, s3, s4, s5, s6;
    auto e1 = charge_(fail::no).finally(pool, watch(s1));
    line("a value:", s1, e1, "a value");
    auto e2 = charge_(fail::frozen).finally(pool, watch(s2));
    line("a failure nobody handles:", s2, e2, "account_frozen");
    auto e3 = charge_(fail::frozen).on_error(pool, [](const payment_error&) { return 0; }).finally(pool, watch(s3));
    line("a failure, handled:", s3, e3, "a value");
    auto e4 = charge_(fail::frozen).on_error(pool, [](const payment_error&) -> int { throw connection_refused(); }).finally(pool, watch(s4));
    line("a handler that throws:", s4, e4, "connection_refused");
    {
        // A scope cancelled while the call waits for an argument that never comes: the call is never made
        eventual_scope<work_stealing_task_pool> scope(pool);
        eventual_source<fail> never;
        auto e5 = scope.nonblocking(charge)(never.eventual()).finally(pool, watch(s5));
        scope.cancel();
        line("cancelled before it started:", s5, e5, "eventual_cancelled");
    }
    {
        // A deadline that passes while the call before it is still running
        eventual_scope<work_stealing_task_pool> scope(pool, 30ms);
        auto slow_ = scope.nonblocking([](eventual_stop_token stop) {
            for (int i = 0; i < 400 && !stop.stop_requested(); ++i)
                std::this_thread::sleep_for(5ms);
            return fail::no;
        });
        auto e6 = scope.nonblocking(charge)(slow_()).finally(pool, watch(s6));
        line("its deadline passed:", s6, e6, "eventual_timed_out");
    }

    // If finally itself throws, that is what carries on: over a value, and over a failure
    auto spoiled = charge_(fail::no).finally(pool, [] { throw connection_refused(); });
    auto respoiled = charge_(fail::funds).finally(pool, [] { throw connection_refused(); });
    std::printf("   finally throws:                    over a value: %s; over insufficient_funds: %s\n",
                outcome(spoiled).c_str(), outcome(respoiled).c_str());
    expect(outcome(spoiled) == "connection_refused" && outcome(respoiled) == "connection_refused", "finally's exception did not replace");

    // catch, then finally, in that order
    std::mutex m;
    std::string order;
    auto note = [&](char ch) {
        std::lock_guard<std::mutex> lock(m);
        order += ch;
    };
    charge_(fail::funds)
        .on_error(pool, [&](const insufficient_funds&) { note('c'); return 0; })
        .finally(pool, [&] { note('f'); })
        .get();
    std::printf("   the order:                         \"%s\" (c: the handler, f: finally)\n", order.c_str());
    expect(order == "cf", "finally did not run after the handler");
}

// ---- 5. several calls that may fail, and an uncertain state: a transfer ----------------------------------------

struct bank {
    std::mutex mutex;
    std::map<int, long> balance{{1, 1000}, {2, 1000}};
    long held = 0;                                  // reserved and not yet settled or released
    bool frozen = false;                            // account 2
    bool network_down = false;
    int notified = 0;

    // Three blocking steps, each of which can throw
    long reserve(int from, long amount)
    {
        std::this_thread::sleep_for(3ms);
        std::lock_guard<std::mutex> lock(mutex);
        if (balance[from] < amount)
            throw insufficient_funds();
        balance[from] -= amount;
        held += amount;
        return amount;
    }
    long deposit(int to, long amount)
    {
        std::this_thread::sleep_for(3ms);
        std::lock_guard<std::mutex> lock(mutex);
        if (frozen)
            throw account_frozen();
        balance[to] += amount;
        return amount;
    }
    bool notify(long)
    {
        std::this_thread::sleep_for(3ms);
        std::lock_guard<std::mutex> lock(mutex);
        if (network_down)
            throw connection_refused();
        ++notified;
        return true;
    }
    // The two ways a reservation ends
    void settle(long amount)
    {
        std::lock_guard<std::mutex> lock(mutex);
        held -= amount;
    }
    void release(int from, long amount)
    {
        std::lock_guard<std::mutex> lock(mutex);
        held -= amount;
        balance[from] += amount;
    }
    long total()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return balance[1] + balance[2] + held;
    }
};

void a_transfer()
{
    std::printf("\n5. Several calls that may each fail, and cleaning up from an uncertain state: a transfer of 300\n");
    std::printf("   reserve(from) -> deposit(to) -> notify, then finally: settle the reservation, or give it back\n");
    work_stealing_task_pool pool(4);

    struct scenario {
        const char* name;
        long amount;
        bool frozen, network_down;
        const char* expect_outcome;
        long from_after, to_after;
        const char* cleanup;
    };
    const scenario scenarios[] = {
        {"all three succeed", 300, false, false, "a value", 700, 1300, "settled"},
        {"reserve throws (5,000 asked)", 5000, false, false, "insufficient_funds", 1000, 1000, "nothing to undo"},
        {"deposit throws (frozen)", 300, true, false, "account_frozen", 1000, 1000, "released"},
        {"notify throws (network down)", 300, false, true, "a value", 700, 1300, "settled"},
        {"deposit and notify would both throw", 300, true, true, "account_frozen", 1000, 1000, "released"},
    };
    for (const scenario& sc : scenarios) {
        bank b;
        b.frozen = sc.frozen;
        b.network_down = sc.network_down;
        auto reserve_ = nonblocking(pool, [&b](int from, long amount) { return b.reserve(from, amount); });
        auto deposit_ = nonblocking(pool, [&b](int to, long amount) { return b.deposit(to, amount); });
        auto notify_ = nonblocking(pool, [&b](long amount) { return b.notify(amount); });

        std::string cleanup;
        const long amount = sc.amount;
        // Composed at once; nothing has run. Each step is given the eventual of the one before.
        eventual<long> reserved = reserve_(1, amount);
        eventual<long> credited = deposit_(2, reserved);
        eventual<bool> told = notify_(credited)
                                  // a notification that fails is not a failed transfer: catch it here
                                  .on_error(pool, [](const network_error&) { return false; });
        eventual<bool> done = told.finally(pool, [&b, &cleanup, reserved, credited, amount] {
            // The uncertain state is in the eventuals: by now each has a value or a failure
            if (reserved.failed())
                cleanup = "nothing to undo";        // the money never left
            else if (credited.failed()) {
                b.release(1, amount);               // it left and did not arrive: give it back
                cleanup = "released";
            } else {
                b.settle(amount);                   // it arrived
                cleanup = "settled";
            }
        });

        const std::string out = outcome(done);
        std::printf("   %-36s -> %-18s balances %4ld / %4ld, held %ld, notified %d; clean-up: %s\n", sc.name, out.c_str(),
                    b.balance[1], b.balance[2], b.held, b.notified, cleanup.c_str());
        expect(out == sc.expect_outcome, "the transfer ended the wrong way");
        expect(b.balance[1] == sc.from_after && b.balance[2] == sc.to_after, "the balances are wrong");
        expect(b.held == 0 && b.total() == 2000, "money was created, lost or left on hold");
        expect(cleanup == sc.cleanup, "the wrong clean-up ran");
    }
}

// ---- 6. nesting ------------------------------------------------------------------------------------------------

void nesting()
{
    std::printf("\n6. Nesting: an inner attempt inside an outer one\n");
    work_stealing_task_pool pool(4);
    std::mutex m;
    std::string trace;
    auto note = [&](const char* what) {
        std::lock_guard<std::mutex> lock(m);
        trace += what;
        trace += ' ';
    };

    // The inner one handles payment errors and always closes its connection
    auto inner = attempt(pool, charge)
                     .on_error([&](const insufficient_funds&) { note("inner-catch"); return 0; })
                     .finally([&] { note("inner-finally"); });
    // The outer one runs the inner as its body, handles what the inner does not, and logs at the end
    auto outer = attempt(pool, [&](fail how) { return inner(how).get() + 1; })     // waits inside the pool: safe
                     .on_error([&](const network_error&) { note("outer-catch"); return -1; })
                     .finally([&] { note("outer-finally"); });

    struct row {
        fail thrown;
        int expect;
        const char* trace;
    };
    const row rows[] = {{fail::no, 101, "inner-finally outer-finally "},
                        {fail::funds, 1, "inner-catch inner-finally outer-finally "},
                        {fail::refused, -1, "inner-finally outer-catch outer-finally "}};
    for (const row& r : rows) {
        trace.clear();
        const int got = outer(r.thrown).get();
        std::printf("   thrown: %-22s -> %-12d %s\n", name_of(r.thrown), got, trace.c_str());
        expect(got == r.expect && trace == r.trace, "the nested attempts ran in the wrong order");
    }
    trace.clear();
    auto neither = outer(fail::code);
    const std::string neither_as = outcome(neither);
    std::printf("   thrown: %-22s -> %-12s %s\n", name_of(fail::code), neither_as.c_str(), trace.c_str());
    expect(neither_as == "legacy_code" && trace == "inner-finally outer-finally ", "an unhandled failure skipped a finally");
}

// ---- 7. a deadline, caught -------------------------------------------------------------------------------------

void a_deadline_caught()
{
    std::printf("\n7. A deadline, caught: a quote that takes 2 seconds, 60 ms to answer, and a cached price\n");
    work_stealing_task_pool pool(4);
    eventual_scope<work_stealing_task_pool> scope(pool, 60ms);
    std::atomic<bool> quote_stopped_early{false};
    auto quote_ = scope.nonblocking([&](eventual_stop_token stop) {        // legacy code that looks at a token
        for (int i = 0; i < 400; ++i) {
            if (stop.stop_requested()) {
                quote_stopped_early = true;
                return 0;
            }
            std::this_thread::sleep_for(5ms);
        }
        return 250;
    });
    auto price_ = scope.nonblocking([](int quote) { return quote * 2; });

    std::atomic<int> released{0};
    const auto t0 = clock_type::now();
    auto price = price_(quote_())
                     .on_error(pool, [](const eventual_timed_out&) { return 480; },     // the cached price
                               [](const eventual_cancelled&) { return -1; })
                     .finally(pool, [&] { ++released; });
    const int got = price.get();
    const double took = ms_since(t0);
    std::printf("   answered %d after %.0f ms (the cached price); finally ran %d time\n", got, took, released.load());
    expect(got == 480 && released == 1, "the deadline was not caught");
    expect(took < 1500.0, "the waiter was not released at the deadline");
    for (int i = 0; i < 400 && !quote_stopped_early; ++i)
        std::this_thread::sleep_for(5ms);
    std::printf("   the quote saw its stop token and returned early: %s\n", quote_stopped_early ? "yes" : "no");
    expect(quote_stopped_early, "the running call did not see the stop");
}

// ---- 8. errors as values ---------------------------------------------------------------------------------------

#if defined(TCF_DEMO_CORE)
enum class http_error { not_found = 404, too_many = 429, unavailable = 503 };
struct parse_error {
    int line;
};

void errors_as_values()
{
    std::printf("\n8. Errors as values: snicholls-core's result<V, E>, handled by the same on_error\n");
    work_stealing_task_pool pool(4);
    using page = result<std::string, http_error>;
    auto fetch_ = nonblocking(pool, [](int status) -> page {
        if (status == 0)
            throw connection_refused();             // the same function may also throw
        if (status == 200)
            return ok(std::string("<html>"));
        return err(static_cast<http_error>(status));
    });

    // One set of handlers for both ways of failing. A handler for a result's error takes the error.
    auto guarded = [&](int status) {
        return fetch_(status).on_error(
            pool,
            [](http_error e) -> page {
                if (e == http_error::not_found)
                    return ok(std::string("<empty>"));              // recover
                return err(e);                                      // leave it as it is
            },
            [](const network_error&) -> page { return ok(std::string("<offline copy>")); });
    };
    struct row {
        int status;
        const char* what;
        const char* expect;
    };
    const row rows[] = {{200, "200", "<html>"},
                        {404, "404, an error in the result", "<empty>"},
                        {503, "503, an error in the result", "error 503"},
                        {0, "an exception thrown", "<offline copy>"}};
    for (const row& r : rows) {
        const page& p = guarded(r.status).get();
        const std::string got =
            p.is_ok() ? p.unwrap_unchecked() : "error " + std::to_string(static_cast<int>(p.unwrap_err_unchecked()));
        std::printf("   fetch: %-30s -> %s\n", r.what, got.c_str());
        expect(got == r.expect, "a result's error was handled wrongly");
    }

    // An overloaded as the handler; and nonblocking_overloaded as the function that carries on
    auto describe_ = nonblocking_overloaded(pool, [](const std::string& body) { return "a page of " + std::to_string(body.size()) + " bytes"; },
                                            [](int n) { return "a number, " + std::to_string(n); });
    auto mended = fetch_(429).on_error(pool, overloaded{[](http_error) -> page { return ok(std::string("<retry later>")); }});
    // The result is opened for a function that takes a string, and what it returns comes back in a result
    const auto described = describe_(mended);
    const std::string said = described.get().is_ok() ? described.get().unwrap_unchecked() : "an error";
    std::printf("   overloaded as the handler, nonblocking_overloaded after it: \"%s\"\n", said.c_str());
    expect(said == "a page of 13 bytes", "overloaded did not handle the result's error");
}
#else
void errors_as_values()
{
    std::printf("\n8. Errors as values: not shown, it needs C++20 and snicholls-core (make demo-try-catch-finally builds it so)\n");
}
#endif

// ---- 9. many at once -------------------------------------------------------------------------------------------

void many_at_once()
{
    std::printf("\n9. attempt, many at once: 3,000 calls, failing five ways\n");
    work_stealing_task_pool pool(8);
    std::atomic<int> open{0}, most_open{0}, opened{0}, closed{0};
    auto charge_safely = attempt(pool, [&](fail how) {
                             const int now = ++open;         // a connection is opened ...
                             ++opened;
                             int seen = most_open.load();
                             while (seen < now && !most_open.compare_exchange_weak(seen, now)) {
                             }
                             return charge(how);             // ... and the call may throw with it open
                         })
                             .on_error([](const payment_error&) { return -1; },
                                       [](const network_error&) { return -2; })
                             .finally([&] {
                                 --open;
                                 ++closed;
                             });

    const fail ways[] = {fail::no, fail::funds, fail::frozen, fail::refused, fail::alloc, fail::number};
    const auto t0 = clock_type::now();
    std::vector<eventual<int>> all;
    for (int i = 0; i < 3000; ++i)
        all.push_back(charge_safely(ways[i % 6]));
    const double composed = ms_since(t0);

    int values = 0, payment = 0, network = 0, passed_on = 0;
    for (auto& e : all) {
        e.wait();
        if (e.failed())
            ++passed_on;                            // bad_alloc and the int: no handler, so they pass on
        else if (e.get() == 100)
            ++values;
        else if (e.get() == -1)
            ++payment;
        else
            ++network;
    }
    std::printf("   composed in %.1f ms, answered in %.0f ms on 8 threads (one after another: about %.0f ms)\n", composed,
                ms_since(t0), 3000 * 2.6);
    std::printf("   values %d, payment errors handled %d, network errors handled %d, passed on unhandled %d\n", values,
                payment, network, passed_on);
    std::printf("   connections opened %d, closed %d, left open %d, most open at once %d\n", opened.load(), closed.load(),
                open.load(), most_open.load());
    expect(values == 500 && payment == 1000 && network == 500 && passed_on == 1000, "the outcomes do not add up");
    expect(opened == 3000 && closed == 3000 && open == 0, "clean-up did not run exactly once per call");
}

} // namespace

int main()
{
    the_language_alone();
    catching_by_type();
    throw_and_rethrow();
    finally_always_once();
    a_transfer();
    nesting();
    a_deadline_caught();
    errors_as_values();
    many_at_once();
    if (failures != 0) {
        std::printf("\n%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("\nok: every failure reached the right handler, and every clean-up ran exactly once\n");
    return 0;
}
