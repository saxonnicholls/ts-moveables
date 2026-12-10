//
//  tests_atomic_smart_ptr.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the atomic owning pointers (moveable/atomic_smart_ptr.hpp).
//
//  moveable_atomic_unique_ptr: an object is destroyed exactly once, and never while a protected_ptr holds it; a
//  move takes the pointer and leaves the source null; compare_exchange and update lose nothing under contention.
//  moveable_atomic_shared_ptr: what std::atomic<std::shared_ptr<T>> promises (the same test body runs against the
//  standard's where the standard library has it), the reference counts it leaves behind, and protect().
//

#include "test_helpers.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(__has_include)
#if __has_include(<version>)
#include <version>
#endif
#endif

#include "../TSMoveables/moveable/atomic_smart_ptr.hpp"

using namespace snicholls;

namespace {

// An object that counts itself, and carries its complement so a reader can tell torn or freed memory
struct payload {
    static inline std::atomic<int> alive{0};
    std::uint64_t value;
    std::uint64_t check;
    explicit payload(std::uint64_t v = 0) : value(v), check(~v) { ++alive; }
    payload(const payload& o) : value(o.value), check(o.check) { ++alive; }
    ~payload()
    {
        value = 0xdeaddeaddeaddeadull;
        check = 0xdeaddeaddeaddeadull;
        --alive;
    }
    bool sound() const { return check == ~value; }
};

struct counting_delete {
    static inline std::atomic<int> calls{0};
    void operator()(payload* p) const noexcept
    {
        ++calls;
        delete p;
    }
};

using unique_atomic = moveable_atomic_unique_ptr<payload>;
using shared_atomic = moveable_atomic_shared_ptr<payload>;

// The promises about moves and copies, as the compiler sees them
static_assert(std::is_nothrow_move_constructible_v<unique_atomic> && std::is_nothrow_move_assignable_v<unique_atomic> &&
              !std::is_copy_constructible_v<unique_atomic> && !std::is_copy_assignable_v<unique_atomic>);
static_assert(std::is_nothrow_move_constructible_v<shared_atomic> && std::is_copy_constructible_v<shared_atomic> &&
              std::is_copy_assignable_v<shared_atomic>);
static_assert(std::is_nothrow_move_constructible_v<protected_ptr<payload>> && !std::is_copy_constructible_v<protected_ptr<payload>>);
static_assert(std::is_nothrow_default_constructible_v<unique_atomic> && std::is_nothrow_default_constructible_v<shared_atomic>);
// One pointer wide: the domain is shared, not carried
static_assert(sizeof(unique_atomic) == sizeof(void*) && sizeof(shared_atomic) == sizeof(void*));
static_assert(unique_atomic::is_always_lock_free && shared_atomic::is_always_lock_free);

void settle()
{
    unique_atomic::collect();
}

// ---- moveable_atomic_unique_ptr -------------------------------------------------------------------------------

void test_unique_basics()
{
    {
        unique_atomic empty;
        assert(!empty && empty.load() == nullptr && !empty.load());

        unique_atomic p(std::make_unique<payload>(1));
        assert(p && p.load()->value == 1 && (*p.load()).sound());

        p.store(std::make_unique<payload>(2));
        assert(p.load()->value == 2);
        p = std::make_unique<payload>(3);
        assert(p.load()->value == 3);
        p.emplace(4);                               // built beside the record
        assert(p.load()->value == 4 && p.load()->sound());
        p.store(nullptr);
        assert(!p && p.load() == nullptr);
        p.emplace(5);
        p.reset();
        assert(!p);

        auto made = unique_atomic::make(6);
        assert(made.load()->value == 6);
    }
    settle();
    assert(payload::alive.load() == 0);
    pass("moveable_atomic_unique_ptr: load, store, emplace, make, reset; every object destroyed once");
}

void test_unique_protection()
{
    {
        unique_atomic p(std::make_unique<payload>(1));
        auto held = p.load();
        p.store(std::make_unique<payload>(2));
        settle();
        // Replaced and scanned for, but held: still whole
        assert(payload::alive.load() == 2 && held->value == 1 && held->sound());

        // The protection travels with the protected_ptr, to another thread too, and outlives the atomic itself
        auto moved = std::move(held);
        assert(!held && held.get() == nullptr && moved->value == 1);
        auto p2 = std::make_unique<unique_atomic>(std::make_unique<payload>(10));
        auto last = p2->load();
        p2.reset();                                 // the atomic pointer is gone
        settle();
        assert(last->value == 10 && last->sound());
        bool ok = false;
        std::thread other([&ok, v = std::move(moved), w = std::move(last)]() mutable {
            ok = v->value == 1 && v->sound() && w->value == 10 && w->sound();
            v.reset();
            assert(!v);
        });                                         // w is released by the thread's end
        other.join();
        assert(ok);
        settle();
        assert(payload::alive.load() == 1);         // only the 2 that p still holds
    }
    settle();
    assert(payload::alive.load() == 0);
    pass("moveable_atomic_unique_ptr: a protected_ptr keeps its object across a store, a move, a thread, the pointer's end");
}

void test_unique_moves()
{
    {
        unique_atomic a(std::make_unique<payload>(1));
        unique_atomic b(std::move(a));              // takes the pointer: the source is null, as a unique_ptr's is
        assert(!a && b.load()->value == 1);
        a.emplace(2);
        b = std::move(a);                           // what b held is retired
        assert(!a && b.load()->value == 2);
        a = std::move(b);
        assert(a.load()->value == 2 && !b);

        // The rule of zero: a class that holds one moves, with nothing written
        struct holder {
            unique_atomic current;
            int tag = 0;
        };
        static_assert(std::is_nothrow_move_constructible_v<holder> && !std::is_copy_constructible_v<holder>);
        holder h{unique_atomic::make(7), 1};
        holder g(std::move(h));
        assert(g.current.load()->value == 7 && !h.current && g.tag == 1);
        std::vector<holder> many;
        for (int i = 0; i < 50; ++i)
            many.push_back(holder{unique_atomic::make(std::uint64_t(i)), i});       // reallocation moves them
        for (int i = 0; i < 50; ++i)
            assert(many[std::size_t(i)].current.load()->value == std::uint64_t(i));
    }
    settle();
    assert(payload::alive.load() == 0);
    pass("moveable_atomic_unique_ptr: a move takes the pointer and leaves the source null; holders keep the rule of zero");
}

void test_unique_compare_exchange_and_deleter()
{
    {
        unique_atomic p(std::make_unique<payload>(1));
        auto seen = p.load();
        auto next = std::make_unique<payload>(2);
        assert(p.compare_exchange(seen, next) && next == nullptr && p.load()->value == 2);

        // `seen` is no longer what is held: the exchange fails and the new object comes back untouched
        auto other = std::make_unique<payload>(3);
        payload* raw = other.get();
        assert(!p.compare_exchange(seen, other) && other.get() == raw && other->value == 3 && p.load()->value == 2);

        // From empty, and to empty
        unique_atomic q;
        auto none = q.load();
        auto first = std::make_unique<payload>(9);
        assert(q.compare_exchange(none, first) && q.load()->value == 9);
        auto nine = q.load();
        std::unique_ptr<payload> nothing;
        assert(q.compare_exchange(nine, nothing) && !q);

        p.update([](const payload* old) { return std::make_unique<payload>(old->value + 40); });
        assert(p.load()->value == 42);
    }
    settle();
    assert(payload::alive.load() == 0);

    counting_delete::calls.store(0);
    {
        moveable_atomic_unique_ptr<payload, counting_delete> p(std::unique_ptr<payload, counting_delete>(new payload(1)));
        p.store(std::unique_ptr<payload, counting_delete>(new payload(2)));
        p.emplace(3);                               // built in place: destroyed in place, not by the deleter
        assert(p.load()->value == 3);
    }
    (moveable_atomic_unique_ptr<payload, counting_delete>::collect)();
    assert(counting_delete::calls.load() == 2 && payload::alive.load() == 0);
    pass("moveable_atomic_unique_ptr: compare_exchange hands a refused object back; update; a custom deleter");
}

// Readers load while writers store: no reader ever sees a freed or torn object, and none is destroyed twice
void test_unique_readers_and_writers()
{
    {
        unique_atomic p(std::make_unique<payload>(0));
        std::atomic<bool> stop{false};
        std::atomic<long> reads{0};
        std::vector<std::thread> ts;
        for (int r = 0; r < 4; ++r)
            ts.emplace_back([&] {
                long n = 0;
                while (!stop.load()) {
                    auto v = p.load();
                    assert(v && v->sound());
                    ++n;
                }
                reads.fetch_add(n);
            });
        std::vector<std::thread> writers;
        for (int w = 0; w < 2; ++w)
            writers.emplace_back([&, w] {
                for (std::uint64_t i = 1; i <= 30000; ++i) {
                    if (i % 2 == 0)
                        p.store(std::make_unique<payload>(i * 2 + std::uint64_t(w)));
                    else
                        p.emplace(i * 2 + std::uint64_t(w));
                }
            });
        for (auto& t : writers)
            t.join();
        stop.store(true);
        for (auto& t : ts)
            t.join();
        assert(reads.load() > 0 && p.load()->sound());
    }
    settle();
    assert(payload::alive.load() == 0);
    pass("moveable_atomic_unique_ptr: 4 readers against 2 writers, nothing read after it was freed, nothing leaked");
}

// update() is read-copy-update: four threads each add 1, 5,000 times, and nothing is lost
void test_unique_update_loses_nothing()
{
    {
        unique_atomic counter = unique_atomic::make(0);
        std::vector<std::thread> ts;
        for (int t = 0; t < 4; ++t)
            ts.emplace_back([&] {
                for (int i = 0; i < 5000; ++i)
                    counter.update([](const payload* old) { return std::make_unique<payload>(old->value + 1); });
            });
        for (auto& t : ts)
            t.join();
        assert(counter.load()->value == 20000);
    }
    settle();
    assert(payload::alive.load() == 0);
    pass("moveable_atomic_unique_ptr: update from 4 threads loses no increment");
}

// ---- moveable_atomic_shared_ptr -------------------------------------------------------------------------------

// What std::atomic<std::shared_ptr<T>> promises, written to that interface alone
template <typename Atomic>
void atomic_shared_ptr_contract()
{
    Atomic empty;
    assert(empty.load() == nullptr);

    auto one = std::make_shared<payload>(1);
    Atomic a(one);
    assert(a.load() == one && a.load()->value == 1);
    std::shared_ptr<payload> converted = a;
    assert(converted == one);

    auto two = std::make_shared<payload>(2);
    a.store(two);
    assert(a.load() == two);
    a = one;
    assert(a.load() == one);

    assert(a.exchange(two) == one && a.load() == two);

    std::shared_ptr<payload> expected = one;        // not what is held
    assert(!a.compare_exchange_strong(expected, one) && expected == two && a.load() == two);
    assert(a.compare_exchange_strong(expected, one) && a.load() == one);
    expected = one;
    while (!a.compare_exchange_weak(expected, two)) {
    }
    assert(a.load() == two);

    // Null on either side
    std::shared_ptr<payload> none;
    assert(empty.compare_exchange_strong(none, one) && empty.load() == one);
    expected = one;
    assert(empty.compare_exchange_strong(expected, nullptr) && empty.load() == nullptr);
    a.store(nullptr);
    assert(a.load() == nullptr);

    // The same object under different ownership is a different shared_ptr
    auto owner = std::make_shared<payload>(5);
    std::shared_ptr<payload> alias(std::make_shared<int>(0), owner.get());
    Atomic b(owner);
    std::shared_ptr<payload> wrong = alias;
    assert(!b.compare_exchange_strong(wrong, two) && wrong == owner && !wrong.owner_before(owner) && !owner.owner_before(wrong));
}

// wait and notify, to the standard's interface alone
template <typename Atomic>
void atomic_shared_ptr_waits()
{
    auto one = std::make_shared<payload>(1);
    auto two = std::make_shared<payload>(2);
    Atomic a(one);

    a.wait(two);                                    // already different: returns at once
    a.wait(nullptr);
    a.notify_one();                                 // nobody waits: nothing happens
    a.notify_all();

    // Three threads wait for it to stop being `one`
    std::atomic<int> waiting{0}, woke{0};
    std::vector<std::thread> ts;
    for (int t = 0; t < 3; ++t)
        ts.emplace_back([&] {
            ++waiting;
            a.wait(one);
            assert(a.load() != one);
            ++woke;
        });
    spin_until([&] { return waiting.load() == 3; });
    // A notify without a change wakes nobody for good: they look, see `one`, and wait again
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    a.notify_all();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    assert(woke.load() == 0);
    a.store(two);
    a.notify_all();
    for (auto& t : ts)
        t.join();
    assert(woke.load() == 3);

    // The same object under other ownership counts as a change
    std::shared_ptr<payload> alias(std::make_shared<int>(0), two.get());
    std::atomic<bool> seen{false};
    std::thread waiter([&] {
        a.wait(two);
        seen = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    assert(!seen.load());
    a.store(alias);
    a.notify_one();
    waiter.join();
    assert(seen.load());
}

// A handover: each side waits for the other's store, 2,000 times, and no wake-up is lost
template <typename Atomic>
void atomic_shared_ptr_handover()
{
    auto one = std::make_shared<payload>(1);
    auto two = std::make_shared<payload>(2);
    Atomic turn(one);
    std::thread ping([&] {
        for (int i = 0; i < 2000; ++i) {
            turn.wait(two);                         // until it is `two`'s turn no longer: that is, `one`
            turn.store(two);
            turn.notify_one();
        }
    });
    for (int i = 0; i < 2000; ++i) {
        turn.wait(one);
        turn.store(one);
        turn.notify_one();
    }
    ping.join();
}

void test_shared_waits()
{
    atomic_shared_ptr_waits<shared_atomic>();
    atomic_shared_ptr_handover<shared_atomic>();
    shared_atomic::collect();
    assert(payload::alive.load() == 0);
#if defined(__cpp_lib_atomic_shared_ptr) && defined(__cpp_lib_atomic_wait) && defined(__GLIBCXX__)
    // Not compared with libstdc++'s std::atomic<std::shared_ptr>, which fails this test on a machine with two
    // cores (libstdc++ 13, with GCC and with clang): its wait() returns while the pointer is unchanged, and the
    // handover stops. Ours passes on two cores and on sixteen.
    pass("moveable_atomic_shared_ptr: wait and notify, no wake-up lost (not compared with libstdc++'s, which fails this test on two cores)");
#elif defined(__cpp_lib_atomic_shared_ptr) && defined(__cpp_lib_atomic_wait)
    atomic_shared_ptr_waits<std::atomic<std::shared_ptr<payload>>>();
    atomic_shared_ptr_handover<std::atomic<std::shared_ptr<payload>>>();
    assert(payload::alive.load() == 0);
    pass("moveable_atomic_shared_ptr: wait and notify, no wake-up lost (the same test passes on the standard's)");
#else
    pass("moveable_atomic_shared_ptr: wait and notify, no wake-up lost (this standard library has none to compare)");
#endif
}

void test_shared_contract()
{
    atomic_shared_ptr_contract<shared_atomic>();
    shared_atomic::collect();
    assert(payload::alive.load() == 0);
#if defined(__cpp_lib_atomic_shared_ptr)
    atomic_shared_ptr_contract<std::atomic<std::shared_ptr<payload>>>();
    assert(payload::alive.load() == 0);
    pass("moveable_atomic_shared_ptr: std::atomic<std::shared_ptr>'s contract (the same test passes on the standard's)");
#else
    pass("moveable_atomic_shared_ptr: std::atomic<std::shared_ptr>'s contract (this standard library has none to compare)");
#endif
}

void test_shared_counts_moves_and_protect()
{
    {
        auto one = std::make_shared<payload>(1);
        shared_atomic a(one);
        assert(one.use_count() == 2);

        // protect() reads without taking a reference
        {
            auto view = a.protect();
            assert(view && view->value == 1 && view.get() == one.get() && one.use_count() == 2);
            a.store(std::make_shared<payload>(2));
            shared_atomic::collect();
            assert(one.use_count() == 2 && view->sound());      // replaced, but the view still holds the record
        }
        shared_atomic::collect();
        assert(one.use_count() == 1);                           // released once nothing held it

        // exchange drops the atomic's reference without waiting
        a.store(one);
        auto back = a.exchange(nullptr);
        shared_atomic::collect();
        assert(back == one && one.use_count() == 2 && a.load() == nullptr && !a.protect());

        // A move takes the pointer; a copy shares it
        a.store(one);
        shared_atomic moved(std::move(a));
        assert(a.load() == nullptr && moved.load() == one);
        shared_atomic copy(moved);
        assert(copy.load() == one && moved.load() == one);
        back.reset();
        shared_atomic::collect();
        assert(one.use_count() == 3);                           // one, moved, copy
        copy = shared_atomic(std::make_shared<payload>(3));
        a = moved;
        assert(a.load() == one && copy.load()->value == 3);

        struct holder {
            shared_atomic current;
        };
        static_assert(std::is_nothrow_move_constructible_v<holder> && std::is_copy_constructible_v<holder>);
        holder h{shared_atomic(one)};
        holder g(std::move(h));
        assert(g.current.load() == one && h.current.load() == nullptr);
    }
    shared_atomic::collect();
    assert(payload::alive.load() == 0);
    pass("moveable_atomic_shared_ptr: reference counts, protect() takes none, moves take, copies share");
}

void test_shared_readers_and_writers()
{
    {
        shared_atomic p(std::make_shared<payload>(0));
        std::atomic<bool> stop{false};
        std::vector<std::thread> ts;
        for (int r = 0; r < 4; ++r)
            ts.emplace_back([&, r] {
                while (!stop.load()) {
                    if (r % 2 == 0) {
                        std::shared_ptr<payload> v = p.load();
                        assert(v && v->sound());
                    } else {
                        auto v = p.protect();
                        assert(v && v->sound());
                    }
                }
            });
        std::vector<std::thread> writers;
        for (int w = 0; w < 2; ++w)
            writers.emplace_back([&, w] {
                for (std::uint64_t i = 1; i <= 30000; ++i) {
                    auto next = std::make_shared<payload>(i * 2 + std::uint64_t(w));
                    if (i % 3 == 0) {
                        auto old = p.exchange(next);
                        assert(old && old->sound());
                    } else {
                        p.store(std::move(next));
                    }
                }
            });
        for (auto& t : writers)
            t.join();
        stop.store(true);
        for (auto& t : ts)
            t.join();
    }
    shared_atomic::collect();
    assert(payload::alive.load() == 0);
    pass("moveable_atomic_shared_ptr: load and protect against store and exchange, nothing freed early or leaked");
}

void test_shared_compare_exchange_loses_nothing()
{
    {
        shared_atomic counter(std::make_shared<payload>(0));
        std::vector<std::thread> ts;
        for (int t = 0; t < 4; ++t)
            ts.emplace_back([&] {
                for (int i = 0; i < 5000; ++i) {
                    std::shared_ptr<payload> seen = counter.load();
                    while (!counter.compare_exchange_weak(seen, std::make_shared<payload>(seen->value + 1))) {
                    }
                }
            });
        for (auto& t : ts)
            t.join();
        assert(counter.load()->value == 20000);
    }
    shared_atomic::collect();
    assert(payload::alive.load() == 0);
    pass("moveable_atomic_shared_ptr: compare_exchange from 4 threads loses no increment");
}

// A replaced object waits for a scan: Reclamation bounds how many
void test_bound_on_waiting_objects()
{
    {
        unique_atomic p = unique_atomic::make(0);
        settle();
        int most = 0;
        for (std::uint64_t i = 1; i <= 1000; ++i) {
            p.emplace(i);
            most = std::max(most, payload::alive.load());
        }
        // The one held and at most 16 replaced
        assert(most <= 17);

        moveable_atomic_unique_ptr<payload, std::default_delete<payload>, scan_every<1>> eager;
        eager.emplace(1);
        eager.emplace(2);
        assert(payload::alive.load() <= 2 + 16);
        eager.reset();
    }
    settle();
    assert(payload::alive.load() == 0);
    pass("atomic smart pointers: at most 16 replaced objects wait per thread, and the bound is a template argument");
}

} // namespace

void run_atomic_smart_ptr_tests()
{
    test_unique_basics();
    test_unique_protection();
    test_unique_moves();
    test_unique_compare_exchange_and_deleter();
    test_unique_readers_and_writers();
    test_unique_update_loses_nothing();
    test_shared_contract();
    test_shared_waits();
    test_shared_counts_moves_and_protect();
    test_shared_readers_and_writers();
    test_shared_compare_exchange_loses_nothing();
    test_bound_on_waiting_objects();
}
