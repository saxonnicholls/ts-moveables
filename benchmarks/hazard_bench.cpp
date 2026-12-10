//
//  hazard_bench.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - throughput of the hazard pointers and of the structures built on them, against the
//  known libraries and against what one would otherwise write.
//
//    1. Protecting a read. Reader threads read one shared object that a writer replaces 10,000 times a second:
//       a hazard slot by index, a hazard_pointer handle, std::atomic_load on a shared_ptr, a shared_mutex, and
//       (with Folly) folly::hazptr_holder. Millions of reads per second, 1 to 8 readers.
//    2. The queue. michael_scott_queue (its own domain, the static one, and with a reclaimer thread) against this
//       library's bounded mpmc_queue, boost::lockfree::queue, moodycamel::ConcurrentQueue, Folly's
//       UnboundedQueue, and a mutex around std::deque. Millions of elements per second through the queue.
//    3. The stack. treiber_stack against boost::lockfree::stack and a mutex around std::vector.
//    4. The map. lock_free_hash_map against boost::concurrent_flat_map and std::unordered_map under a mutex and
//       under a shared_mutex: 100,000 keys, lookups mixed with inserts and erases, 1 to 8 threads. Then the
//       ordered maps: lock_free_skip_list against std::map under the same two locks.
//
//      make bench-hazard                   (Boost is used when its headers are found)
//      make bench-hazard HAZARD_FOLLY=1    (adds Folly; needs libfolly)
//      make bench-hazard-docker            (Linux, with Folly and libcds, in docker/hazard-bench's image)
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
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "concurrent/hazard_pointer.hpp"
#include "concurrent/lock_free_hash_map.hpp"
#include "concurrent/lock_free_skip_list.hpp"
#include "concurrent/michael_scott_queue.hpp"
#include "concurrent/mpmc_queue.hpp"
#include "concurrent/treiber_stack.hpp"
#include "moveable/atomic_smart_ptr.hpp"

#include "concurrentqueue.h"

#if defined(__has_include)
#if __has_include(<boost/lockfree/queue.hpp>)
#include <boost/lockfree/queue.hpp>
#include <boost/lockfree/stack.hpp>
#define TS_BENCH_BOOST 1
#endif
#if __has_include(<boost/unordered/concurrent_flat_map.hpp>)
#include <boost/unordered/concurrent_flat_map.hpp>
#define TS_BENCH_BOOST_MAP 1
#endif
#endif
#if defined(TS_BENCH_FOLLY)
#include <folly/ConcurrentSkipList.h>
#include <folly/concurrency/ConcurrentHashMap.h>
#include <folly/concurrency/UnboundedQueue.h>
#include <folly/synchronization/Hazptr.h>
#endif
#if defined(TS_BENCH_CDS)
#include <cds/container/michael_list_hp.h>
#include <cds/container/msqueue.h>
#include <cds/container/skip_list_map_hp.h>
#include <cds/container/split_list_map.h>
#include <cds/container/treiber_stack.h>
#include <cds/gc/hp.h>
#include <cds/init.h>
#endif

using namespace snicholls;
using clock_type = std::chrono::steady_clock;

namespace {

#if defined(TS_BENCH_CDS)
// libcds wants each thread attached to its hazard pointer scheme before it touches a container, and detached
// when it ends. The benchmark's threads are made by code that knows nothing of libcds, so each adapter call
// touches this: one thread_local test once the thread is attached.
struct cds_thread {
    cds_thread() { cds::threading::Manager::attachThread(); }
    ~cds_thread() { cds::threading::Manager::detachThread(); }
    static void attach()
    {
        thread_local cds_thread attached;
        (void)attached;
    }
};
#endif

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

// The atomic smart pointers (moveable/atomic_smart_ptr.hpp)
struct by_atomic_unique {
    moveable_atomic_unique_ptr<config> current = moveable_atomic_unique_ptr<config>::make();
    struct handle {
        by_atomic_unique& s;
        std::uint64_t read() { return s.current.load()->version; }
    };
    handle reader() { return handle{*this}; }
    void publish(std::uint64_t v)
    {
        auto c = std::make_unique<config>();
        c->version = v;
        current.store(std::move(c));
    }
};
struct by_atomic_shared {
    moveable_atomic_shared_ptr<config> current{std::make_shared<config>()};
    void publish(std::uint64_t v)
    {
        auto c = std::make_shared<config>();
        c->version = v;
        current.store(std::move(c));
    }
};
struct by_atomic_shared_load : by_atomic_shared {
    struct handle {
        by_atomic_shared& s;
        std::uint64_t read() { return s.current.load()->version; }
    };
    handle reader() { return handle{*this}; }
};
struct by_atomic_shared_protect : by_atomic_shared {
    struct handle {
        by_atomic_shared& s;
        std::uint64_t read() { return s.current.protect()->version; }
    };
    handle reader() { return handle{*this}; }
};
#if defined(__cpp_lib_atomic_shared_ptr)
struct by_std_atomic_shared {
    std::atomic<std::shared_ptr<config>> current{std::make_shared<config>()};
    struct handle {
        by_std_atomic_shared& s;
        std::uint64_t read() { return s.current.load()->version; }
    };
    handle reader() { return handle{*this}; }
    void publish(std::uint64_t v)
    {
        auto c = std::make_shared<config>();
        c->version = v;
        current.store(std::move(c));
    }
};
#endif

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

#if defined(TS_BENCH_CDS)
struct cds_queue {
    cds::container::MSQueue<cds::gc::HP, int> q;
    void push(int v)
    {
        cds_thread::attach();
        q.enqueue(v);
    }
    bool pop(int& out)
    {
        cds_thread::attach();
        return q.dequeue(out);
    }
};
struct cds_stack {
    cds::container::TreiberStack<cds::gc::HP, int> s;
    void push(int v)
    {
        cds_thread::attach();
        s.push(v);
    }
    bool pop(int& out)
    {
        cds_thread::attach();
        return s.pop(out);
    }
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

// ---- 4. the map -------------------------------------------------------------------------------------------------

constexpr std::uint64_t map_keys = 100000;      // always present, and looked up
constexpr std::uint64_t map_spare = 100000;     // above them: inserted and erased

// Millions of operations per second across `threads` threads; read_percent of them look up a key that is there,
// the rest insert or erase one of the spare keys
template <typename Adapter>
double map_throughput(int threads, unsigned read_percent)
{
    Adapter m;
    for (std::uint64_t k = 0; k < map_keys; ++k)
        m.insert(k, k);
    std::atomic<bool> go{false}, stop{false};
    std::atomic<std::uint64_t> total{0}, missed{0};
    std::vector<std::thread> ts;
    for (int t = 0; t < threads; ++t)
        ts.emplace_back([&, t] {
            std::uint64_t x = std::uint64_t(t) * 0x9e3779b97f4a7c15ull + 1, n = 0, miss = 0;
            while (!go.load(std::memory_order_acquire))
                std::this_thread::yield();
            while (!stop.load(std::memory_order_relaxed)) {
                for (int i = 0; i < 64; ++i) {
                    x = x * 6364136223846793005ull + 1442695040888963407ull;
                    const std::uint64_t r = x >> 24;
                    if (r % 100 < read_percent) {
                        std::uint64_t v = 0;
                        if (!m.find(r / 100 % map_keys, v))
                            ++miss;
                    } else if ((r / 100) & 1u) {
                        m.insert(map_keys + r / 200 % map_spare, r);
                    } else {
                        m.erase(map_keys + r / 200 % map_spare);
                    }
                }
                n += 64;
            }
            total.fetch_add(n);
            missed.fetch_add(miss);
        });
    const auto t0 = clock_type::now();
    go.store(true, std::memory_order_release);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    stop.store(true);
    const double elapsed = seconds_since(t0);
    for (auto& t : ts)
        t.join();
    if (missed.load() != 0)
        std::printf("(a lookup missed a key that is always present)\n");
    return double(total.load()) / elapsed / 1e6;
}

struct our_map {
    lock_free_hash_map<std::uint64_t, std::uint64_t> m;
    bool find(std::uint64_t k, std::uint64_t& v) { return m.visit(k, [&](const std::uint64_t& found) { v = found; }); }
    void insert(std::uint64_t k, std::uint64_t v) { m.emplace(k, v); }
    void erase(std::uint64_t k) { m.erase(k); }
};
struct our_map_sized {
    lock_free_hash_map<std::uint64_t, std::uint64_t> m{map_keys};
    bool find(std::uint64_t k, std::uint64_t& v) { return m.visit(k, [&](const std::uint64_t& found) { v = found; }); }
    void insert(std::uint64_t k, std::uint64_t v) { m.emplace(k, v); }
    void erase(std::uint64_t k) { m.erase(k); }
};
struct our_skip_list {
    lock_free_skip_list<std::uint64_t, std::uint64_t> m;
    bool find(std::uint64_t k, std::uint64_t& v) { return m.visit(k, [&](const std::uint64_t& found) { v = found; }); }
    void insert(std::uint64_t k, std::uint64_t v) { m.emplace(k, v); }
    void erase(std::uint64_t k) { m.erase(k); }
};
template <typename Mutex, typename ReadLock, typename Map = std::unordered_map<std::uint64_t, std::uint64_t>>
struct locked_map {
    Mutex mutex;
    Map m;
    bool find(std::uint64_t k, std::uint64_t& v)
    {
        ReadLock lock(mutex);
        const auto it = m.find(k);
        if (it == m.end())
            return false;
        v = it->second;
        return true;
    }
    void insert(std::uint64_t k, std::uint64_t v)
    {
        std::lock_guard<Mutex> lock(mutex);
        m.emplace(k, v);
    }
    void erase(std::uint64_t k)
    {
        std::lock_guard<Mutex> lock(mutex);
        m.erase(k);
    }
};
using mutex_map = locked_map<std::mutex, std::lock_guard<std::mutex>>;
using shared_mutex_map = locked_map<std::shared_mutex, std::shared_lock<std::shared_mutex>>;
using ordered = std::map<std::uint64_t, std::uint64_t>;
using mutex_ordered_map = locked_map<std::mutex, std::lock_guard<std::mutex>, ordered>;
using shared_mutex_ordered_map = locked_map<std::shared_mutex, std::shared_lock<std::shared_mutex>, ordered>;
#if defined(TS_BENCH_BOOST_MAP)
struct boost_map {
    boost::concurrent_flat_map<std::uint64_t, std::uint64_t> m;
    bool find(std::uint64_t k, std::uint64_t& v)
    {
        return m.cvisit(k, [&](const auto& kv) { v = kv.second; }) != 0;
    }
    void insert(std::uint64_t k, std::uint64_t v) { m.emplace(k, v); }
    void erase(std::uint64_t k) { m.erase(k); }
};
#endif

#if defined(TS_BENCH_FOLLY)
struct folly_hash_map {
    folly::ConcurrentHashMap<std::uint64_t, std::uint64_t> m;
    bool find(std::uint64_t k, std::uint64_t& v)
    {
        const auto it = m.find(k);
        if (it == m.cend())
            return false;
        v = it->second;
        return true;
    }
    void insert(std::uint64_t k, std::uint64_t v) { m.insert(k, v); }
    void erase(std::uint64_t k) { m.erase(k); }
};
// A set, not a map: Folly's skip list holds keys only. An Accessor is taken for each operation, which is how a
// call site that does not own a thread would use it.
struct folly_skip_list {
    using list = folly::ConcurrentSkipList<std::uint64_t>;
    std::shared_ptr<list> m = list::createInstance(16);
    bool find(std::uint64_t k, std::uint64_t& v)
    {
        list::Accessor a(m);
        if (!a.contains(k))
            return false;
        v = k;
        return true;
    }
    void insert(std::uint64_t k, std::uint64_t) { list::Accessor(m).insert(k); }
    void erase(std::uint64_t k) { list::Accessor(m).erase(k); }
};
#endif
#if defined(TS_BENCH_CDS)
struct cds_split_list_traits : cds::container::split_list::traits {
    typedef cds::container::michael_list_tag ordered_list;
    typedef std::hash<std::uint64_t> hash;
    struct ordered_list_traits : cds::container::michael_list::traits {
        typedef std::less<std::uint64_t> less;
    };
};
struct cds_skip_list_traits : cds::container::skip_list::traits {
    typedef std::less<std::uint64_t> less;
};
template <typename Map>
struct cds_map {
    Map m;
    bool find(std::uint64_t k, std::uint64_t& v)
    {
        cds_thread::attach();
        return m.find(k, [&](typename Map::value_type& item) { v = item.second; });
    }
    void insert(std::uint64_t k, std::uint64_t v)
    {
        cds_thread::attach();
        m.insert(k, v);
    }
    void erase(std::uint64_t k)
    {
        cds_thread::attach();
        m.erase(k);
    }
};
using cds_split_list =
    cds_map<cds::container::SplitListMap<cds::gc::HP, std::uint64_t, std::uint64_t, cds_split_list_traits>>;
using cds_skip_list =
    cds_map<cds::container::SkipListMap<cds::gc::HP, std::uint64_t, std::uint64_t, cds_skip_list_traits>>;
#endif

template <typename Adapter>
void map_row(const char* name, unsigned read_percent)
{
    std::printf("| %s |", name);
    for (const int threads : {1, 2, 4, 8})
        std::printf(" %.1f |", median_of(3, [&] { return map_throughput<Adapter>(threads, read_percent); }));
    std::printf("\n");
    std::fflush(stdout);
}

void map_table(unsigned read_percent)
{
    std::printf("\nMap, millions of operations per second, %u%% lookups and %u%% inserts and erases (%llu keys):\n\n",
                read_percent, 100 - read_percent, (unsigned long long)map_keys);
    std::printf("| threads | 1 | 2 | 4 | 8 |\n|---|---:|---:|---:|---:|\n");
    map_row<our_map>("`lock_free_hash_map`", read_percent);
    map_row<our_map_sized>("`lock_free_hash_map` (sized ahead)", read_percent);
#if defined(TS_BENCH_BOOST_MAP)
    map_row<boost_map>("`boost::concurrent_flat_map`", read_percent);
#endif
#if defined(TS_BENCH_FOLLY)
    map_row<folly_hash_map>("`folly::ConcurrentHashMap`", read_percent);
#endif
#if defined(TS_BENCH_CDS)
    map_row<cds_split_list>("`cds::container::SplitListMap` (hazard pointers)", read_percent);
#endif
    map_row<shared_mutex_map>("`std::shared_mutex` + `std::unordered_map`", read_percent);
    map_row<mutex_map>("`std::mutex` + `std::unordered_map`", read_percent);
    map_row<our_skip_list>("`lock_free_skip_list` (ordered)", read_percent);
#if defined(TS_BENCH_FOLLY)
    map_row<folly_skip_list>("`folly::ConcurrentSkipList` (ordered, a set)", read_percent);
#endif
#if defined(TS_BENCH_CDS)
    map_row<cds_skip_list>("`cds::container::SkipListMap` (ordered, hazard pointers)", read_percent);
#endif
    map_row<shared_mutex_ordered_map>("`std::shared_mutex` + `std::map` (ordered)", read_percent);
    map_row<mutex_ordered_map>("`std::mutex` + `std::map` (ordered)", read_percent);
}

} // namespace

int main()
{
#if defined(TS_BENCH_CDS)
    // libcds: the library, its hazard pointer scheme (slots per thread enough for its skip list, and threads
    // enough for a benchmark that makes and ends many), and this thread
    cds::Initialize();
    cds::gc::HP cds_hazard_pointers(128, 256);
    cds_thread::attach();
#endif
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
    read_row<by_atomic_unique>("`moveable_atomic_unique_ptr::load`");
    read_row<by_atomic_shared_protect>("`moveable_atomic_shared_ptr::protect` (no reference taken)");
    read_row<by_atomic_shared_load>("`moveable_atomic_shared_ptr::load` (a `shared_ptr`)");
#if defined(__cpp_lib_atomic_shared_ptr)
    read_row<by_std_atomic_shared>("`std::atomic<std::shared_ptr>::load`");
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
#if defined(TS_BENCH_CDS)
    transfer_row<cds_queue>("`cds::container::MSQueue` (hazard pointers)");
#endif
    transfer_row<mutex_deque>("`std::mutex` + `std::deque`");

    std::printf("\nStack, millions of elements per second (%d elements):\n\n", total_items);
    std::printf("| producers + consumers | 1 + 1 | 2 + 2 | 4 + 4 |\n|---|---:|---:|---:|\n");
    transfer_row<ours<treiber_stack<int>>>("`treiber_stack` (its own domain)");
    transfer_row<ours<treiber_stack<int, hazard_static<>>>>("`treiber_stack` (static domain)");
#if defined(TS_BENCH_BOOST)
    transfer_row<boost_stack>("`boost::lockfree::stack`");
#endif
#if defined(TS_BENCH_CDS)
    transfer_row<cds_stack>("`cds::container::TreiberStack` (hazard pointers)");
#endif
    transfer_row<mutex_vector>("`std::mutex` + `std::vector`");

    map_table(100);
    map_table(90);
    map_table(50);
    return 0;
}
