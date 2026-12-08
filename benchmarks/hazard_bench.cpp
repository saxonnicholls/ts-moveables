//
//  hazard_bench.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - throughput of the hazard pointers and of the two structures built on them, against the
//  known libraries and against what one would otherwise write.
//
//    1. Protecting a read. Reader threads read one shared object that a writer replaces 10,000 times a second:
//       a hazard slot by index, a hazard_pointer handle, std::atomic_load on a shared_ptr, a shared_mutex, and
//       (with Folly) folly::hazptr_holder. Millions of reads per second, 1 to 8 readers.
//    2. The queue. michael_scott_queue (its own domain, the static one, and with a reclaimer thread) against this
//       library's bounded mpmc_queue, boost::lockfree::queue, moodycamel::ConcurrentQueue, Folly's
//       UnboundedQueue, and a mutex around std::deque. Millions of elements per second through the queue.
//    3. The stack. treiber_stack against boost::lockfree::stack and a mutex around std::vector.
//
//      make bench-hazard                   (Boost.Lockfree is used when its headers are found)
//      make bench-hazard HAZARD_FOLLY=1    (adds Folly; needs libfolly)
//
//  Prints Markdown tables. The first line says which reader barrier this process got (concurrent/hazard_pointer.hpp).
//

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <vector>

#include "concurrent/hazard_pointer.hpp"
#include "concurrent/michael_scott_queue.hpp"
#include "concurrent/mpmc_queue.hpp"
#include "concurrent/treiber_stack.hpp"

#include "concurrentqueue.h"

#if defined(__has_include)
#if __has_include(<boost/lockfree/queue.hpp>)
#include <boost/lockfree/queue.hpp>
#include <boost/lockfree/stack.hpp>
#define TS_BENCH_BOOST 1
#endif
#endif
#if defined(TS_BENCH_FOLLY)
#include <folly/concurrency/UnboundedQueue.h>
#include <folly/synchronization/Hazptr.h>
#endif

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

// ---- 1. protecting a read ---------------------------------------------------------------------------------------

struct config : hazard_link<config> {
    std::uint64_t version = 0;
    std::uint64_t check = ~std::uint64_t(0);
};

// Each reader: a setup per thread, then a loop of read() until told to stop. Returns millions of reads per second.
template <typename Scheme>
double read_throughput(int readers)
{
    Scheme scheme;
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> total{0};
    std::atomic<int> ready{0};
    std::vector<std::thread> threads;
    for (int r = 0; r < readers; ++r)
        threads.emplace_back([&] {
            auto reader = scheme.reader();
            ++ready;
            std::uint64_t n = 0, sum = 0;
            while (!stop.load(std::memory_order_relaxed)) {
                for (int i = 0; i < 256; ++i)
                    sum += reader.read();
                n += 256;
            }
            total += n + (sum & 0);                         // sum keeps the reads observable
        });
    std::thread writer([&] {
        std::uint64_t v = 1;
        while (!stop.load(std::memory_order_relaxed)) {
            scheme.publish(v++);
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    });
    while (ready.load() < readers)
        std::this_thread::yield();
    const std::uint64_t before = total.load();
    const auto t0 = clock_type::now();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    stop.store(true);
    const double took = seconds_since(t0);
    for (auto& t : threads)
        t.join();
    writer.join();
    return double(total.load() - before) / took / 1e6;
}

struct by_index {
    static_hazard_domain<config, 1> domain;
    std::atomic<config*> shared{new config};
    ~by_index() { domain.retire(shared.load()); }
    struct handle {
        by_index& s;
        static_hazard_domain<config, 1>::thread_type& me;
        std::uint64_t read() noexcept
        {
            config* c = me.protect(0, s.shared);
            const std::uint64_t v = c->version;
            me.clear(0);
            return v;
        }
    };
    handle reader() { return handle{*this, domain.local()}; }
    void publish(std::uint64_t v)
    {
        auto* c = new config;
        c->version = v;
        c->check = ~v;
        domain.retire(shared.exchange(c));
    }
};

struct by_handle {
    struct object : hazard_pointer_obj_base<object> {
        std::uint64_t version = 0;
    };
    std::atomic<object*> shared{new object};
    ~by_handle() { shared.load()->retire(); }
    struct handle {
        by_handle& s;
        hazard_pointer h;
        std::uint64_t read() noexcept
        {
            object* c = h.protect(s.shared);
            const std::uint64_t v = c->version;
            h.reset_protection();
            return v;
        }
    };
    handle reader() { return handle{*this, make_hazard_pointer()}; }
    void publish(std::uint64_t v)
    {
        auto* c = new object;
        c->version = v;
        shared.exchange(c)->retire();
    }
};

struct by_shared_ptr {
    std::shared_ptr<config> shared = std::make_shared<config>();
    struct handle {
        by_shared_ptr& s;
        std::uint64_t read() noexcept { return std::atomic_load(&s.shared)->version; }
    };
    handle reader() { return handle{*this}; }
    void publish(std::uint64_t v)
    {
        auto c = std::make_shared<config>();
        c->version = v;
        std::atomic_store(&shared, std::move(c));
    }
};

struct by_shared_mutex {
    std::shared_mutex mutex;
    std::unique_ptr<config> shared = std::make_unique<config>();
    struct handle {
        by_shared_mutex& s;
        std::uint64_t read()
        {
            std::shared_lock<std::shared_mutex> lock(s.mutex);
            return s.shared->version;
        }
    };
    handle reader() { return handle{*this}; }
    void publish(std::uint64_t v)
    {
        auto c = std::make_unique<config>();
        c->version = v;
        std::unique_lock<std::shared_mutex> lock(mutex);
        shared.swap(c);
    }
};

#if defined(TS_BENCH_FOLLY)
struct by_folly {
    struct object : folly::hazptr_obj_base<object> {
        std::uint64_t version = 0;
    };
    std::atomic<object*> shared{new object};
    ~by_folly() { shared.load()->retire(); }
    struct handle {
        by_folly& s;
        folly::hazptr_holder<> h;
        std::uint64_t read() noexcept
        {
            object* c = h.protect(s.shared);
            const std::uint64_t v = c->version;
            h.reset_protection();
            return v;
        }
    };
    handle reader() { return handle{*this, folly::make_hazard_pointer()}; }
    void publish(std::uint64_t v)
    {
        auto* c = new object;
        c->version = v;
        shared.exchange(c)->retire();
    }
};
#endif

template <typename Scheme>
void read_row(const char* name)
{
    std::printf("| %s |", name);
    for (const int readers : {1, 2, 4, 8})
        std::printf(" %.1f |", median_of(3, [&] { return read_throughput<Scheme>(readers); }));
    std::printf("\n");
    std::fflush(stdout);
}

// ---- 2 and 3. the structures ----------------------------------------------------------------------------------

constexpr int total_items = 2'000'000;

// Millions of elements per second through a structure: `pairs` producers and `pairs` consumers
template <typename Adapter>
double transfer_throughput(int pairs)
{
    Adapter a;
    const int each = total_items / pairs;
    std::atomic<int> producing{pairs};
    std::atomic<long long> sum{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (int p = 0; p < pairs; ++p)
        threads.emplace_back([&] {
            while (!go.load())
                std::this_thread::yield();
            for (int i = 1; i <= each; ++i)
                a.push(i);
            --producing;
        });
    for (int c = 0; c < pairs; ++c)
        threads.emplace_back([&] {
            while (!go.load())
                std::this_thread::yield();
            long long mine = 0;
            int out = 0;
            for (;;) {
                const bool finished = producing.load(std::memory_order_relaxed) == 0;
                if (a.pop(out))
                    mine += out;
                else if (finished)
                    break;
            }
            sum += mine;
        });
    const auto t0 = clock_type::now();
    go.store(true);
    for (auto& t : threads)
        t.join();
    const double took = seconds_since(t0);
    if (sum.load() != (long long)pairs * ((long long)each * (each + 1) / 2)) {
        std::printf("\nFAIL: elements lost or repeated\n");
        std::exit(1);
    }
    return double(each) * pairs / took / 1e6;
}

template <typename Q>
struct ours {
    Q q;
    void push(int v) { q.push(v); }
    bool pop(int& out) { return q.try_pop(out); }
};

struct queue_with_reclaimer {
    using queue = michael_scott_queue<int, hazard_owned<hand_over_batches<>>>;
    queue q;
    hazard_reclaimer<queue::domain_type> reclaimer{q.domain()};
    void push(int v) { q.push(v); }
    bool pop(int& out) { return q.try_pop(out); }
};

struct bounded_ring {
    mpmc_queue<int> q{65536};
    void push(int v)
    {
        while (!q.push(v))
            std::this_thread::yield();
    }
    bool pop(int& out) { return q.try_pop(out); }
};

struct moodycamel_queue {
    moodycamel::ConcurrentQueue<int> q;
    void push(int v) { q.enqueue(v); }
    bool pop(int& out) { return q.try_dequeue(out); }
};

struct mutex_deque {
    std::mutex m;
    std::deque<int> q;
    void push(int v)
    {
        std::lock_guard<std::mutex> lock(m);
        q.push_back(v);
    }
    bool pop(int& out)
    {
        std::lock_guard<std::mutex> lock(m);
        if (q.empty())
            return false;
        out = q.front();
        q.pop_front();
        return true;
    }
};

struct mutex_vector {
    std::mutex m;
    std::vector<int> s;
    void push(int v)
    {
        std::lock_guard<std::mutex> lock(m);
        s.push_back(v);
    }
    bool pop(int& out)
    {
        std::lock_guard<std::mutex> lock(m);
        if (s.empty())
            return false;
        out = s.back();
        s.pop_back();
        return true;
    }
};

#if defined(TS_BENCH_BOOST)
struct boost_queue {
    boost::lockfree::queue<int> q{65536};               // node-based; grows past the initial nodes
    void push(int v) { q.push(v); }
    bool pop(int& out) { return q.pop(out); }
};
struct boost_stack {
    boost::lockfree::stack<int> s{65536};
    void push(int v) { s.push(v); }
    bool pop(int& out) { return s.pop(out); }
};
#endif

#if defined(TS_BENCH_FOLLY)
struct folly_queue {
    folly::UMPMCQueue<int, false> q;
    void push(int v) { q.enqueue(v); }
    bool pop(int& out) { return q.try_dequeue(out); }
};
#endif

template <typename Adapter>
void transfer_row(const char* name)
{
    std::printf("| %s |", name);
    for (const int pairs : {1, 2, 4})
        std::printf(" %.2f |", median_of(3, [&] { return transfer_throughput<Adapter>(pairs); }));
    std::printf("\n");
    std::fflush(stdout);
}

} // namespace

int main()
{
    std::printf("Reader barrier: %s. %u hardware threads.\n\n",
                hazard_asymmetric() ? "asymmetric (a plain store; the reclaimer imposes the barrier)"
                                    : "symmetric (a seq_cst store per protect)",
                std::thread::hardware_concurrency());

    std::printf("Protected reads of one shared object, millions per second (a writer replaces it 10,000 times a "
                "second):\n\n");
    std::printf("| readers | 1 | 2 | 4 | 8 |\n|---|---:|---:|---:|---:|\n");
    read_row<by_index>("hazard slot by index (`local().protect`)");
    read_row<by_handle>("`hazard_pointer` handle (the C++26 interface)");
#if defined(TS_BENCH_FOLLY)
    read_row<by_folly>("`folly::hazptr_holder`");
#endif
    read_row<by_shared_ptr>("`std::atomic_load` of a `shared_ptr`");
    read_row<by_shared_mutex>("`std::shared_mutex`, shared lock");

    std::printf("\nQueue, millions of elements per second (%d elements):\n\n", total_items);
    std::printf("| producers + consumers | 1 + 1 | 2 + 2 | 4 + 4 |\n|---|---:|---:|---:|\n");
    transfer_row<ours<michael_scott_queue<int>>>("`michael_scott_queue` (its own domain)");
    transfer_row<ours<michael_scott_queue<int, hazard_static<>>>>("`michael_scott_queue` (static domain)");
    transfer_row<queue_with_reclaimer>("`michael_scott_queue` (reclaimer thread)");
    transfer_row<bounded_ring>("`mpmc_queue` (this library's bounded ring)");
#if defined(TS_BENCH_BOOST)
    transfer_row<boost_queue>("`boost::lockfree::queue`");
#endif
    transfer_row<moodycamel_queue>("`moodycamel::ConcurrentQueue`");
#if defined(TS_BENCH_FOLLY)
    transfer_row<folly_queue>("`folly::UMPMCQueue`");
#endif
    transfer_row<mutex_deque>("`std::mutex` + `std::deque`");

    std::printf("\nStack, millions of elements per second (%d elements):\n\n", total_items);
    std::printf("| producers + consumers | 1 + 1 | 2 + 2 | 4 + 4 |\n|---|---:|---:|---:|\n");
    transfer_row<ours<treiber_stack<int>>>("`treiber_stack` (its own domain)");
    transfer_row<ours<treiber_stack<int, hazard_static<>>>>("`treiber_stack` (static domain)");
#if defined(TS_BENCH_BOOST)
    transfer_row<boost_stack>("`boost::lockfree::stack`");
#endif
    transfer_row<mutex_vector>("`std::mutex` + `std::vector`");
    return 0;
}
