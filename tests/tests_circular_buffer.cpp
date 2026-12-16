//
//  tests_circular_buffer.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - unit tests for the SPSC circular buffer
//

#include "test_helpers.hpp"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <thread>
#include <string>
#include <utility>
#include <vector>

#include "../TSMoveables/concurrent/circular_buffer.hpp"

using namespace snicholls;

namespace {

// Every construction balanced by a destruction - catches slot lifetime bugs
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

const char* layout_name(spsc_layout l)
{
    switch (l) {
    case spsc_layout::compact: return "compact";
    case spsc_layout::low_latency: return "low_latency";
    }
    return "?";
}

// Every test runs once for each layout: the algorithm is the same, the lines differ
template <spsc_layout L>
struct ring_tests {
    template <typename T, std::size_t N = 0>
    using cb = circular_buffer<T, N, L>;

    static const char* label(const char* what)
    {
        static thread_local std::string text;
        text = std::string(what) + " [" + layout_name(L) + "]";
        return text.c_str();
    }

    static void test_ring_basics()
    {
        static_assert(alignof(cb<int>) >= 64);
        static_assert(cb<int>::cache_line_size >= 64);

        // The ring's machinery never throws - only T's operations can, and the
        // noexcept specification is conditional on exactly that
        static_assert(noexcept(std::declval<cb<int>&>().try_push(1)));
        static_assert(noexcept(std::declval<cb<int>&>().try_pop(std::declval<int&>())));
        static_assert(noexcept(std::declval<cb<int>&>().try_pop()));
        static_assert(!noexcept(std::declval<cb<std::string>&>()
                                    .try_push(std::declval<const std::string&>())));
        static_assert(noexcept(std::declval<cb<std::string>&>()
                                   .try_push(std::declval<std::string&&>())));

        cb<int> ring{100};
        assert(ring.capacity() == 128);         // rounded up to a power of two
        assert(ring.empty());
        assert(!ring.full());
        assert(ring.size() == 0);

        assert(ring.try_push(1));
        assert(ring.try_push(2));
        assert(ring.try_emplace(3));
        assert(ring.size() == 3);

        int out = 0;
        assert(ring.try_pop(out) && out == 1);  // FIFO
        auto opt = ring.try_pop();
        assert(opt && *opt == 2);
        assert(ring.try_pop(out) && out == 3);
        assert(!ring.try_pop(out));             // empty
        assert(!ring.try_pop().has_value());

        // Full behaviour - exact capacity, no wasted slot
        cb<int> tiny{4};
        assert(tiny.capacity() == 4);
        for (int i = 0; i < 4; ++i)
            assert(tiny.try_push(i));
        assert(tiny.full());
        assert(!tiny.try_push(99));
        assert(tiny.try_pop(out) && out == 0);
        assert(tiny.try_push(99));              // one slot freed, one accepted
        assert(!tiny.try_push(100));

        // Zero capacity refuses loudly
        bool threw = false;
        try {
            cb<int> bad{0};
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        assert(threw);

        pass(label("circular buffer basics"));
    }

    static void test_ring_wraparound()
    {
        // Indices march monotonically; the mask does the wrapping. Cycle a small
        // ring many times its capacity to cover the wrap path.
        cb<int> ring{8};
        int out = 0;
        for (int cycle = 0; cycle < 1000; ++cycle) {
            for (int i = 0; i < 5; ++i)
                assert(ring.try_push(cycle * 5 + i));
            for (int i = 0; i < 5; ++i) {
                assert(ring.try_pop(out));
                assert(out == cycle * 5 + i);
            }
        }
        assert(ring.empty());

        pass(label("circular buffer wrap-around"));
    }

    static void test_ring_batch()
    {
        cb<int> ring{8};
        std::vector<int> in(6);
        std::iota(in.begin(), in.end(), 0);

        assert(ring.push_n(in.begin(), in.size()) == 6);
        assert(ring.size() == 6);
        assert(ring.push_n(in.begin(), in.size()) == 2);    // partial: only 2 slots free
        assert(ring.full());

        std::vector<int> out;
        assert(ring.pop_n(std::back_inserter(out), 5) == 5);
        assert((out == std::vector<int>{0, 1, 2, 3, 4}));
        assert(ring.pop_n(std::back_inserter(out), 100) == 3);  // partial: only 3 left
        assert((out == std::vector<int>{0, 1, 2, 3, 4, 5, 0, 1}));
        assert(ring.pop_n(std::back_inserter(out), 100) == 0);

        // Moving batch via move_iterator
        cb<std::string> sring{4};
        std::vector<std::string> strs{"a", "b", "c"};
        assert(sring.push_n(std::make_move_iterator(strs.begin()), strs.size()) == 3);
        std::vector<std::string> sout;
        assert(sring.pop_n(std::back_inserter(sout), 3) == 3);
        assert((sout == std::vector<std::string>{"a", "b", "c"}));

        pass(label("circular buffer batch push/pop"));
    }

    static void test_ring_lifetimes()
    {
        // Constructions and destructions balance exactly, including the
        // destructor draining what is left
        {
            cb<Counted> ring{8};
            for (int i = 0; i < 6; ++i)
                assert(ring.try_emplace(i));
            Counted out;
            assert(ring.try_pop(out));
            assert(ring.try_pop(out));
            ring.clear();
            assert(ring.empty());
            for (int i = 0; i < 3; ++i)
                assert(ring.try_emplace(i));
        }                                       // 3 still queued - drained by the destructor
        assert(Counted::alive.load() == 0);

        // Move-only element type
        cb<std::unique_ptr<int>> uring{4};
        assert(uring.try_push(std::make_unique<int>(7)));
        auto p = uring.try_pop();
        assert(p && **p == 7);

        pass(label("circular buffer element lifetimes"));
    }

    static void test_ring_spsc_threaded()
    {
        // One producer, one consumer, capacity far smaller than the item count so
        // the ring wraps constantly and both sides contend
        constexpr int total = 100000;
        cb<int> ring{64};

        std::thread producer([&] {
            for (int i = 0; i < total;) {
                if (ring.try_push(i))
                    ++i;
                else
                    std::this_thread::yield();
            }
        });

        long long sum = 0;
        bool ordered = true;
        for (int received = 0; received < total;) {
            if (auto v = ring.try_pop()) {
                if (*v != received)
                    ordered = false;
                sum += *v;
                ++received;
            } else {
                std::this_thread::yield();
            }
        }
        producer.join();
        assert(ordered);                        // strict FIFO
        assert(sum == static_cast<long long>(total) * (total - 1) / 2);
        assert(ring.empty());

        pass(label("circular buffer SPSC threaded"));
    }

    static void test_ring_spsc_threaded_batch()
    {
        // Producer pushes in batches, consumer drains in batches - exercises the
        // amortised paths against each other
        constexpr int total = 100000;
        constexpr int batch = 16;
        cb<int> ring{64};

        std::thread producer([&] {
            std::vector<int> chunk(batch);
            int next = 0;
            while (next < total) {
                const int n = std::min(batch, total - next);
                std::iota(chunk.begin(), chunk.begin() + n, next);
                std::size_t pushed = 0;
                while (pushed < static_cast<std::size_t>(n)) {
                    pushed += ring.push_n(chunk.begin() + static_cast<std::ptrdiff_t>(pushed),
                                          static_cast<std::size_t>(n) - pushed);
                    if (pushed < static_cast<std::size_t>(n))
                        std::this_thread::yield();
                }
                next += n;
            }
        });

        std::vector<int> received;
        received.reserve(total);
        while (received.size() < static_cast<std::size_t>(total)) {
            if (ring.pop_n(std::back_inserter(received), 32) == 0)
                std::this_thread::yield();
        }
        producer.join();
        assert(received.size() == static_cast<std::size_t>(total));
        for (int i = 0; i < total; ++i)
            assert(received[static_cast<std::size_t>(i)] == i);

        pass(label("circular buffer SPSC threaded (batched)"));
    }

    static void test_ring_move_copy()
    {
        // Move transfers the queued elements in order; the source is left empty,
        // with its capacity and storage intact and fully usable
        cb<std::string> a{8};
        assert(a.try_push("one"));
        assert(a.try_push("two"));
        assert(a.try_push("three"));

        cb<std::string> b(std::move(a));
        assert(b.size() == 3 && a.empty());
        assert(a.capacity() == 8);
        assert(a.try_push("fresh"));            // moved-from stays usable
        assert(*a.try_pop() == "fresh");

        // Copy is a snapshot; the source keeps its contents
        cb<std::string> c(b);
        assert(c.size() == 3 && b.size() == 3);
        for (const char* expected : {"one", "two", "three"})
            assert(*c.try_pop() == expected);
        assert(b.size() == 3);

        // Move assignment adopts the source's capacity
        cb<std::string> d{32};
        d = std::move(b);
        assert(d.capacity() == 8 && d.size() == 3);
        for (const char* expected : {"one", "two", "three"})
            assert(*d.try_pop() == expected);
        assert(b.empty() && b.capacity() == 8);

        // Copy assignment
        cb<std::string> e{4};
        assert(e.try_push("stale"));
        e = d;                                  // d is empty now
        assert(e.empty() && e.capacity() == 8);

        pass(label("circular buffer move/copy"));
    }

    static void test_ring_static_capacity()
    {
        // Compile-time capacity: zero allocation, same algorithm
        cb<std::string, 4> ring;
        assert(ring.capacity() == 4);
        assert(ring.try_push("a"));
        assert(ring.try_push("b"));
        assert(ring.try_push("c"));
        assert(ring.try_push("d"));
        assert(ring.full());
        assert(!ring.try_push("e"));
        assert(*ring.try_pop() == "a");

        // Moves work the same way - so it lives happily in a vector
        std::vector<cb<int, 8>> rings;
        for (int i = 0; i < 10; ++i) {
            rings.emplace_back();
            assert(rings.back().try_push(i));
        }
        for (int i = 0; i < 10; ++i) {
            auto v = rings[static_cast<std::size_t>(i)].try_pop();
            assert(v && *v == i);
        }

        pass(label("circular buffer compile-time capacity"));
    }

    // In-place consumption: front/pop and try_consume see the element where it lies, and destroy it once
    static void test_ring_consume_in_place()
    {
        {
            cb<Counted> ring{4};
            assert(ring.front() == nullptr);
            assert(!ring.try_consume([](Counted&) { assert(false); }));
            assert(ring.try_emplace(1) && ring.try_emplace(2) && ring.try_emplace(3));
            const int before = Counted::alive.load();
            Counted* f = ring.front();
            assert(f && f->v == 1);
            assert(ring.front() == f);              // front does not consume
            ring.pop();
            assert(Counted::alive.load() == before - 1);
            int seen = 0;
            assert(ring.try_consume([&](Counted& c) { seen = c.v; }));
            assert(seen == 2 && ring.size() == 1);
            // A throwing f leaves the element at the front
            bool threw = false;
            try {
                (void)ring.try_consume([](Counted&) { throw std::runtime_error("no"); });
            } catch (const std::runtime_error&) {
                threw = true;
            }
            assert(threw && ring.size() == 1 && ring.front()->v == 3);
        }
        assert(Counted::alive.load() == 0);

        // Threaded: the consumer reads every element in place, in order
        constexpr int total = 100000;
        cb<std::string> ring{64};
        std::thread producer([&] {
            for (int i = 0; i < total;)
                if (ring.try_emplace(std::to_string(i)))
                    ++i;
        });
        bool ordered = true;
        for (int got = 0; got < total;) {
            if (ring.try_consume([&](std::string& s) { ordered = ordered && s == std::to_string(got); }))
                ++got;
        }
        producer.join();
        assert(ordered && ring.empty());

        pass(label("circular buffer in-place consumption (front/pop, try_consume)"));
    }

    static void run()
    {
        test_ring_basics();
        test_ring_wraparound();
        test_ring_batch();
        test_ring_lifetimes();
        test_ring_spsc_threaded();
        test_ring_spsc_threaded_batch();
        test_ring_move_copy();
        test_ring_static_capacity();
        test_ring_consume_in_place();
    }
};

// The allocator allocates the slot array (slack included) and gets it all back; copies select, moves propagate
template <typename T>
struct counting_allocator {
    using value_type = T;
    std::shared_ptr<std::atomic<long>> live = std::make_shared<std::atomic<long>>(0);
    int id = 0;

    counting_allocator() = default;
    explicit counting_allocator(int id_) : id(id_) {}
    template <typename U>
    counting_allocator(const counting_allocator<U>& o) noexcept : live(o.live), id(o.id) {}

    T* allocate(std::size_t n)
    {
        *live += static_cast<long>(n * sizeof(T));
        return std::allocator<T>().allocate(n);
    }
    void deallocate(T* p, std::size_t n) noexcept
    {
        *live -= static_cast<long>(n * sizeof(T));
        std::allocator<T>().deallocate(p, n);
    }
    template <typename U>
    bool operator==(const counting_allocator<U>& o) const noexcept { return live == o.live; }
    template <typename U>
    bool operator!=(const counting_allocator<U>& o) const noexcept { return live != o.live; }
};

void test_ring_allocator()
{
    counting_allocator<std::string> a(1), b(2);
    {
        using ring = circular_buffer<std::string, 0, spsc_layout::low_latency, counting_allocator<std::string>>;
        ring r{8, a};
        assert(*a.live >= static_cast<long>(8 * sizeof(std::string)));     // at least the slots
        assert(r.get_allocator().id == 1);
        assert(r.try_push("x") && r.try_push("y"));
        ring moved(std::move(r));                                            // the allocator travels with a move
        assert(moved.get_allocator().id == 1 && moved.size() == 2);
        ring other{4, b};
        other = std::move(moved);       // no propagation by default: other keeps b and moves the elements across
        assert(other.get_allocator().id == 2 && other.size() == 2 && other.capacity() == 8);
        assert(*b.live >= static_cast<long>(8 * sizeof(std::string)));     // b's 4-slot array was replaced by 8
        ring copy(other);
        assert(copy.size() == 2 && *copy.try_pop() == "x");
    }
    assert(*a.live == 0 && *b.live == 0);

    pass("circular buffer allocator (slot array, moves, copies)");
}

void test_ring_layouts()
{
    // Compile-time capacity keeps nothing else on its slots' lines
    static_assert(alignof(circular_buffer<int, 8, spsc_layout::low_latency>) >=
                  circular_buffer<int, 8, spsc_layout::low_latency>::cache_line_size);
    static_assert(sizeof(circular_buffer<int, 8>) % circular_buffer<int, 8>::cache_line_size == 0);
    static_assert(sizeof(circular_buffer<char, 64, spsc_layout::low_latency>) %
                      circular_buffer<char, 64, spsc_layout::low_latency>::cache_line_size == 0);
    static_assert(circular_buffer<int, 0, spsc_layout::low_latency>::cache_line_size == 128);
    static_assert(circular_buffer<int>::layout == spsc_layout::compact);    // the default is unchanged
    pass("circular buffer layouts: alignment and padding");
}

} // namespace

void run_circular_buffer_tests()
{
    ring_tests<spsc_layout::compact>::run();
    ring_tests<spsc_layout::low_latency>::run();
    test_ring_allocator();
    test_ring_layouts();
}
