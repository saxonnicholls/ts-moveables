//
//  tests_mpmc_queue.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - unit tests for the bounded MPMC queue
//

#include "test_helpers.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <thread>
#include <utility>
#include <vector>

#include "../TSMoveables/concurrent/mpmc_queue.hpp"

using namespace snicholls;

namespace {

struct Counted {
    static inline std::atomic<int> alive{0};
    int v{0};
    explicit Counted(int x = 0) : v(x) { ++alive; }
    Counted(const Counted& o) : v(o.v) { ++alive; }
    Counted(Counted&& o) noexcept : v(o.v) { ++alive; }
    Counted& operator=(const Counted&) = default;
    Counted& operator=(Counted&&) = default;
    ~Counted() { --alive; }
};

void test_mpmc_basics()
{
    mpmc_queue<int> q{6};
    assert(q.capacity() == 8);              // rounded up to a power of two
    assert(q.empty());

    for (int i = 0; i < 8; ++i)
        assert(q.push(i));
    assert(!q.push(99));                    // full
    assert(q.size() == 8);

    int out = 0;
    for (int i = 0; i < 8; ++i) {
        assert(q.try_pop(out));
        assert(out == i);                   // FIFO
    }
    assert(!q.try_pop(out));                // empty
    assert(!q.try_pop().has_value());

    // optional pop and emplace
    mpmc_queue<std::pair<int, int>> pq{4};
    assert(pq.emplace(1, 2));
    auto v = pq.try_pop();
    assert(v && v->first == 1 && v->second == 2);

    pass("mpmc queue basics");
}

void test_mpmc_wraparound()
{
    mpmc_queue<int> q{4};
    int out = 0;
    for (int cycle = 0; cycle < 100000; ++cycle) {
        assert(q.push(cycle));
        assert(q.try_pop(out));
        assert(out == cycle);
    }
    assert(q.empty());
    pass("mpmc queue wrap-around");
}

void test_mpmc_lifetimes()
{
    {
        mpmc_queue<Counted> q{8};
        for (int i = 0; i < 6; ++i)
            assert(q.emplace(i));
        Counted out;
        assert(q.try_pop(out) && out.v == 0);
        assert(q.try_pop(out) && out.v == 1);
    }                                       // 4 remain - destructor drains them
    assert(Counted::alive.load() == 0);

    // Move-only element type
    mpmc_queue<std::unique_ptr<int>> uq{4};
    assert(uq.push(std::make_unique<int>(7)));
    auto p = uq.try_pop();
    assert(p && **p == 7);

    pass("mpmc queue element lifetimes");
}

void test_mpmc_move()
{
    mpmc_queue<int> a{8};
    for (int i = 0; i < 5; ++i)
        a.push(i);
    mpmc_queue<int> b(std::move(a));        // quiescent move
    assert(b.size() == 5);
    int out = 0;
    for (int i = 0; i < 5; ++i) {
        assert(b.try_pop(out));
        assert(out == i);
    }
    mpmc_queue<int> c{2};
    c = std::move(b);
    assert(c.empty());
    assert(c.push(1));

    pass("mpmc queue move");
}

// The real test: many producers and many consumers, every value delivered
// exactly once with none lost or duplicated
void test_mpmc_concurrent()
{
    constexpr int n_producers = 4;
    constexpr int n_consumers = 4;
    constexpr int per_producer = 100000;
    constexpr long long total = static_cast<long long>(n_producers) * per_producer;

    mpmc_queue<std::int64_t> q{1024};
    std::atomic<long long> produced{0};
    std::atomic<long long> consumed{0};
    std::atomic<long long> sum{0};
    std::atomic<bool> producers_done{false};

    std::vector<std::thread> threads;
    for (int p = 0; p < n_producers; ++p)
        threads.emplace_back([&, p] {
            for (int i = 0; i < per_producer; ++i) {
                // Encode producer and index so the consumer can verify uniqueness
                const std::int64_t value = static_cast<std::int64_t>(p) * per_producer + i;
                while (!q.push(value))
                    std::this_thread::yield();      // backpressure when full
                produced.fetch_add(1, std::memory_order_relaxed);
            }
        });

    for (int cns = 0; cns < n_consumers; ++cns)
        threads.emplace_back([&] {
            std::int64_t v;
            for (;;) {
                if (q.try_pop(v)) {
                    sum.fetch_add(v, std::memory_order_relaxed);
                    if (consumed.fetch_add(1, std::memory_order_acq_rel) + 1 == total)
                        return;
                } else if (producers_done.load(std::memory_order_acquire) &&
                           consumed.load(std::memory_order_acquire) >= total) {
                    return;
                } else {
                    std::this_thread::yield();
                }
            }
        });

    // Wait for producers, then let consumers finish
    for (int p = 0; p < n_producers; ++p)
        threads[static_cast<std::size_t>(p)].join();
    producers_done.store(true, std::memory_order_release);
    for (std::size_t i = n_producers; i < threads.size(); ++i)
        threads[i].join();

    assert(produced.load() == total);
    assert(consumed.load() == total);
    // sum of 0..total-1 - proves every value delivered exactly once
    assert(sum.load() == total * (total - 1) / 2);

    pass("mpmc queue concurrent (4 producers, 4 consumers, exactly-once)");
}

// The waiting forms: tickets by fetch_add, mixed with the try forms on one small queue, so producers wait on a
// full queue and consumers on an empty one. Every value exactly once, every element destroyed.
void test_mpmc_wait()
{
    {
        mpmc_queue<Counted> q{4};
        q.emplace_wait(1);
        q.push_wait(Counted{2});
        const Counted c3{3};
        q.push_wait(c3);
        Counted out;
        q.pop_wait(out);
        assert(out.v == 1);
        assert(q.pop_wait().v == 2);
        assert(q.try_pop(out) && out.v == 3);
        assert(q.empty());
        q.push_wait(Counted{4});                // left for the destructor
    }
    assert(Counted::alive.load() == 0);

    constexpr int n_producers = 4;              // three wait, one tries
    constexpr int n_consumers = 3;              // two wait for a quota, one waits for its values one at a time
    constexpr std::int64_t per_producer = 60000;
    constexpr std::int64_t total = n_producers * per_producer;
    constexpr std::int64_t per_consumer = total / n_consumers;
    static_assert(total % n_consumers == 0);

    mpmc_queue<std::int64_t> q{8};
    std::atomic<std::int64_t> sum{0}, count{0};
    std::vector<std::thread> threads;
    for (int p = 0; p < n_producers; ++p)
        threads.emplace_back([&, p] {
            for (std::int64_t i = 0; i < per_producer; ++i) {
                const std::int64_t v = p * per_producer + i;
                if (p == 0) {
                    while (!q.push(v))
                        std::this_thread::yield();
                } else {
                    q.push_wait(v);
                }
            }
        });
    for (int c = 0; c < n_consumers; ++c)
        threads.emplace_back([&, c] {
            std::int64_t s = 0;
            for (std::int64_t i = 0; i < per_consumer; ++i) {
                if (c == 0) {
                    s += q.pop_wait();
                } else {
                    std::int64_t v = 0;
                    q.pop_wait(v);
                    s += v;
                }
            }
            sum.fetch_add(s);
            count.fetch_add(per_consumer);
        });
    for (auto& t : threads)
        t.join();
    assert(count.load() == total);
    assert(sum.load() == total * (total - 1) / 2);
    assert(q.empty());

    pass("mpmc queue waiting forms (fetch_add tickets, mixed with try, exactly-once)");
}

} // namespace

// A copy that throws on demand, a move that never does: the shape of std::function and std::string
struct Fragile {
    static inline bool fail_copy = false;
    static inline bool fail_assign = false;
    std::string s;
    explicit Fragile(std::string v = {}) : s(std::move(v)) {}
    Fragile(const Fragile& o) : s(o.s) { if (fail_copy) throw std::runtime_error("copy"); }
    Fragile(Fragile&&) noexcept = default;
    Fragile& operator=(const Fragile&) = default;
    Fragile& operator=(Fragile&& o) {
        if (fail_assign) throw std::runtime_error("assign");
        s = std::move(o.s);
        return *this;
    }
    ~Fragile() = default;
};

// A constructor that throws never runs after a ticket is taken, so a throw leaves the queue as it was: before
// this, a ticket taken and never published stalled every thread behind it for ever
void test_mpmc_throwing_construction()
{
    static_assert(noexcept(std::declval<mpmc_queue<int>&>().push(1)));
    static_assert(noexcept(std::declval<mpmc_queue<std::string>&>().push(std::string{})));
    static_assert(!noexcept(std::declval<mpmc_queue<std::string>&>().push(std::declval<const std::string&>())));
    static_assert(noexcept(std::declval<mpmc_queue<int>&>().pop_wait()));

    mpmc_queue<Fragile> q{4};
    const Fragile keep{"a"};
    Fragile::fail_copy = true;
    bool threw = false;
    try { q.push(keep); } catch (const std::runtime_error&) { threw = true; }
    assert(threw);
    threw = false;
    try { q.push_wait(keep); } catch (const std::runtime_error&) { threw = true; }
    assert(threw);
    Fragile::fail_copy = false;
    assert(q.empty());                      // no ticket was taken

    // the queue still works, through both forms, and FIFO holds
    assert(q.push(keep));
    q.push_wait(Fragile{"b"});
    Fragile out;
    assert(q.try_pop(out) && out.s == "a");
    assert(q.pop_wait().s == "b");

    // a move assignment that throws runs after the cell is freed: the element is lost, the queue is not
    assert(q.push(Fragile{"c"}));
    assert(q.push(Fragile{"d"}));
    Fragile::fail_assign = true;
    threw = false;
    try { (void)q.try_pop(out); } catch (const std::runtime_error&) { threw = true; }
    assert(threw);
    Fragile::fail_assign = false;
    assert(q.size() == 1);
    assert(q.try_pop(out) && out.s == "d");
    assert(q.empty());

    pass("mpmc queue: a throwing construction or assignment never stalls the queue");
}

void run_mpmc_queue_tests()
{
    test_mpmc_basics();
    test_mpmc_wraparound();
    test_mpmc_lifetimes();
    test_mpmc_move();
    test_mpmc_concurrent();
    test_mpmc_wait();
    test_mpmc_throwing_construction();
}
