//
//  queue_bench.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the bounded queues against Erik Rigtorp's.
//
//    circular_buffer<T>       concurrent/circular_buffer.hpp    against rigtorp::SPSCQueue (third_party/SPSCQueue)
//    mpmc_queue<T>            concurrent/mpmc_queue.hpp         against rigtorp::MPMCQueue (third_party/MPMCQueue)
//    michael_scott_queue<T>   concurrent/michael_scott_queue.hpp  unbounded, for reference in the MPMC table
//
//  Both of Rigtorp's queues are MIT, pinned as benchmark-only submodules at their release tags; nothing here is a
//  library dependency.
//
//  Measured:
//    SPSC throughput      one producer, one consumer; int64 and a 64-byte struct; capacity 1024 and 65536
//    SPSC round trip      ping-pong over two queues of 1024; ns per round trip, median and p99
//    MPMC throughput      1x1, 2x2, 4x4 and 4 producers x 1 consumer; int64; capacity 1024 and 65536
//
//  Every side spins on its try_ operation; the waiting forms (mpmc_queue's push_wait/pop_wait, Rigtorp's push/pop)
//  are measured as their own rows. The variants of one case run interleaved, repetition by repetition, so a machine
//  that gets busier halfway through slows every variant alike. Each case reports the median and the best of its
//  repetitions. Every run checks what arrived: the count and the sum of the payloads.
//
//  Read the SPSC int64 rows with care: a two-thread ring at full speed settles either with the queue mostly full
//  (each side on its own lines, fast) or mostly empty (both sides on one line, slow), and which it settles in
//  depends on the two loops' relative speed - enough that aligning functions differently moves a variant by 2x.
//  The 64-byte rows and the round trip are steadier.
//
//  Threads are pinned with this_thread::pin: a hard pin on Linux and Windows, an affinity tag (a hint) on macOS.
//
//  Build and run:   make bench-queue          (--quick: fewer repetitions)
//

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>
#include <string>
#include <thread>
#include <vector>

#include <sys/mman.h>
#if defined(__APPLE__)
#include <mach/vm_statistics.h>
#endif

#if defined(__x86_64__) || defined(_M_X64)
#include <x86intrin.h>
#define QUEUE_BENCH_RDTSC 1
#endif

#include "concurrent/circular_buffer.hpp"
#include "concurrent/michael_scott_queue.hpp"
#include "concurrent/mpmc_queue.hpp"
#include "concurrent/thread_placement.hpp"

#include <rigtorp/MPMCQueue.h>
#include <rigtorp/SPSCQueue.h>

using namespace snicholls;
using clock_type = std::chrono::steady_clock;

namespace {

int repeats = 7;
std::int64_t spsc_items = 20'000'000;
std::int64_t mpmc_items = 4'000'000;
int latency_trips = 200'000;

struct msg64 {
    std::int64_t v[8];
    msg64() noexcept = default;
    explicit msg64(std::int64_t x) noexcept : v{x, 0, 0, 0, 0, 0, 0, 0} {}
};
static_assert(sizeof(msg64) == 64);

struct msg256 {
    std::int64_t v[32];
    msg256() noexcept = default;
    explicit msg256(std::int64_t x) noexcept : v{x} {}
};
static_assert(sizeof(msg256) == 256);

// A string past the small-string buffer: every element owns a heap block, allocated by the producer and freed by
// the consumer, as text messages do
struct text {
    std::string s;
    text() = default;
    explicit text(std::int64_t x) : s(40, 'x') { std::memcpy(s.data(), &x, sizeof x); }
};

inline std::int64_t key(std::int64_t x) noexcept { return x; }
// The consumer reads the whole message, as a real one would: in place or after a move out, the same bytes
template <std::size_t W>
inline std::int64_t sum_words(const std::int64_t (&v)[W]) noexcept
{
    std::int64_t s = 0;
    for (std::size_t i = 0; i < W; ++i)
        s += v[i];
    return s;
}
inline std::int64_t key(const msg64& m) noexcept { return sum_words(m.v); }
inline std::int64_t key(const msg256& m) noexcept { return sum_words(m.v); }
inline std::int64_t key(const text& t) noexcept
{
    std::int64_t x;
    std::memcpy(&x, t.s.data(), sizeof x);
    return x;
}

void pin_self(int core) { (void)this_thread::pin(core); }

// ------------------------------------------------------------------------------------------- huge pages
//
// A benchmark-only allocator for the slot array: 2 MB pages where the system gives them (MAP_HUGETLB on Linux,
// else transparent huge pages by madvise; VM_FLAGS_SUPERPAGE_SIZE_2MB on Intel macOS), 4 KB pages from mmap
// otherwise; last_kind says what the last allocation got. Huge = false is the control: 4 KB pages from mmap,
// touched before the run like the huge ones, so page size is the only difference.

enum class page_kind { none, huge, transparent, small };
inline std::atomic<page_kind> last_kind{page_kind::none};
inline const char* page_kind_name(page_kind k)
{
    switch (k) {
    case page_kind::huge: return "2 MB pages";
    case page_kind::transparent: return "THP requested (madvise)";
    case page_kind::small: return "4 KB pages (huge refused)";
    default: return "-";
    }
}

template <typename T, bool Huge = true>
struct page_allocator {
    using value_type = T;
    static constexpr std::size_t huge = std::size_t(2) << 20;

    template <typename U>
    struct rebind {
        using other = page_allocator<U, Huge>;
    };
    page_allocator() = default;
    template <typename U>
    page_allocator(const page_allocator<U, Huge>&) noexcept {}

    static std::size_t rounded(std::size_t n) { return (n * sizeof(T) + huge - 1) / huge * huge; }

    T* allocate(std::size_t n)
    {
        const std::size_t bytes = rounded(n);
        void* p = MAP_FAILED;
        if (!Huge) {
            p = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        } else {
#if defined(__linux__)
        p = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB, -1, 0);
        if (p != MAP_FAILED) {
            last_kind = page_kind::huge;
        } else {
            p = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (p != MAP_FAILED)
                last_kind = ::madvise(p, bytes, MADV_HUGEPAGE) == 0 ? page_kind::transparent : page_kind::small;
        }
#elif defined(__APPLE__) && defined(__x86_64__)
        p = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, VM_FLAGS_SUPERPAGE_SIZE_2MB, 0);
        if (p != MAP_FAILED) {
            last_kind = page_kind::huge;
        } else {
            p = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
            last_kind = page_kind::small;
        }
#else
        p = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        last_kind = page_kind::small;
#endif
        }
        if (p == MAP_FAILED)
            throw std::bad_alloc();
        std::memset(p, 0, bytes);   // touch every page now, not inside the timed run
        return static_cast<T*>(p);
    }
    void deallocate(T* p, std::size_t n) noexcept { ::munmap(p, rounded(n)); }

    template <typename U>
    bool operator==(const page_allocator<U, Huge>&) const noexcept { return true; }
    template <typename U>
    bool operator!=(const page_allocator<U, Huge>&) const noexcept { return false; }
};

// --------------------------------------------------------------------------------- one face for every queue
//
// push: try once, true if it went in. consume(f): try once; if there was an element, f saw it. The move-out
// adapters pop into a scratch element the consumer keeps (as a caller reusing one object would) and show f that.

constexpr const char* layout_name(spsc_layout l)
{
    return l == spsc_layout::compact ? "compact" : "low_latency";
}

template <typename T, spsc_layout L = spsc_layout::compact, typename A = std::allocator<T>>
struct ours_spsc {
    static std::string name()
    {
        return std::string("ts ") + layout_name(L) +
               (std::is_same_v<A, std::allocator<T>>          ? ""
                : std::is_same_v<A, page_allocator<T, true>> ? ", huge pages"
                                                              : ", 4 KB pages touched");
    }
    circular_buffer<T, 0, L, A> q;
    T scratch{};
    explicit ours_spsc(std::size_t cap) : q(cap) {}
    bool push(T&& v) noexcept(noexcept(q.try_push(std::move(v)))) { return q.try_push(std::move(v)); }
    template <typename F>
    bool consume(F&& f)
    {
        if (!q.try_pop(scratch))
            return false;
        f(scratch);
        return true;
    }
};

template <typename T, spsc_layout L = spsc_layout::compact>
struct ours_spsc_in_place {
    static std::string name() { return std::string("ts ") + layout_name(L) + ", try_consume"; }
    circular_buffer<T, 0, L> q;
    explicit ours_spsc_in_place(std::size_t cap) : q(cap) {}
    bool push(T&& v) { return q.try_push(std::move(v)); }
    template <typename F>
    bool consume(F&& f) { return q.try_consume(std::forward<F>(f)); }
};

template <typename T>
struct rigtorp_spsc {
    static std::string name() { return "rigtorp SPSCQueue"; }
    rigtorp::SPSCQueue<T> q;
    T scratch{};
    explicit rigtorp_spsc(std::size_t cap) : q(cap) {}
    bool push(T&& v) { return q.try_push(std::move(v)); }
    template <typename F>
    bool consume(F&& f)
    {
        if (!q.try_pop(scratch))
            return false;
        f(scratch);
        return true;
    }
};

template <typename T>
struct rigtorp_spsc_in_place {
    static std::string name() { return "rigtorp SPSCQueue, try_consume"; }
    rigtorp::SPSCQueue<T> q;
    explicit rigtorp_spsc_in_place(std::size_t cap) : q(cap) {}
    bool push(T&& v) { return q.try_push(std::move(v)); }
    template <typename F>
    bool consume(F&& f) { return q.try_consume(std::forward<F>(f)); }
};

template <typename T> struct ours_mpmc {
    static std::string name() { return "ts mpmc_queue (try)"; }
    static constexpr bool blocking = false;
    mpmc_queue<T> q;
    explicit ours_mpmc(std::size_t cap) : q(cap) {}
    bool push(T&& v) noexcept { return q.push(std::move(v)); }
    bool pop(T& out) noexcept { return q.try_pop(out); }
};

template <typename T> struct ours_mpmc_wait {
    static std::string name() { return "ts mpmc_queue (wait)"; }
    static constexpr bool blocking = true;
    mpmc_queue<T> q;
    explicit ours_mpmc_wait(std::size_t cap) : q(cap) {}
    bool push(T&& v) noexcept { q.push_wait(std::move(v)); return true; }
    bool pop(T& out) noexcept { q.pop_wait(out); return true; }
};

template <typename T> struct rigtorp_mpmc {
    static std::string name() { return "rigtorp MPMCQueue (try)"; }
    static constexpr bool blocking = false;
    rigtorp::MPMCQueue<T> q;
    explicit rigtorp_mpmc(std::size_t cap) : q(cap) {}
    bool push(T&& v) noexcept { return q.try_push(std::move(v)); }
    bool pop(T& out) noexcept { return q.try_pop(out); }
};

template <typename T> struct rigtorp_mpmc_blocking {
    static std::string name() { return "rigtorp MPMCQueue (blocking)"; }
    static constexpr bool blocking = true;
    rigtorp::MPMCQueue<T> q;
    explicit rigtorp_mpmc_blocking(std::size_t cap) : q(cap) {}
    bool push(T&& v) noexcept { q.push(std::move(v)); return true; }
    bool pop(T& out) noexcept { q.pop(out); return true; }
};

template <typename T> struct ours_ms {
    static std::string name() { return "ts michael_scott_queue"; }
    static constexpr bool blocking = false;
    michael_scott_queue<T> q;
    explicit ours_ms(std::size_t) {}
    bool push(T&& v) { q.push(std::move(v)); return true; }
    bool pop(T& out)
    {
        auto v = q.try_pop();
        if (!v)
            return false;
        out = std::move(*v);
        return true;
    }
};

// ------------------------------------------------------------------------------------------------ statistics

struct summary {
    double median = 0, best = 0;
};

summary summarise(std::vector<double> v, bool higher_is_better)
{
    std::sort(v.begin(), v.end());
    summary s;
    s.median = v[v.size() / 2];
    s.best = higher_is_better ? v.back() : v.front();
    return s;
}

void fail(const char* what)
{
    std::fprintf(stderr, "queue_bench: %s\n", what);
    std::exit(1);
}

// --------------------------------------------------------------------------------------------- SPSC throughput

template <typename T>
std::int64_t items_for()
{
    if constexpr (std::is_same_v<T, text>)
        return std::max<std::int64_t>(spsc_items / 10, 100'000);
    else
        return std::max<std::int64_t>(spsc_items * 8 / std::int64_t(sizeof(T)), spsc_items / 10);
}

template <typename Q, typename T>
double spsc_run(std::size_t capacity, std::int64_t n, int shift)
{
    // Each repetition moves the queue and its slots to a different place on the heap. A two-thread ring is
    // sensitive to where its lines fall (next to which allocation, on which 4K offset); one fixed placement per
    // variant would measure the placement.
    const auto shim = std::make_unique<char[]>(std::size_t(64 * (1 + (shift * 37) % 61)));
    shim[0] = 1;
    // On the heap, and every counter in a register until the end: a counter on this stack frame, written on
    // every pop, would share a line with whatever the queue put next to it, and measure that instead
    const auto owner = std::make_unique<Q>(capacity);
    Q& q = *owner;
    std::atomic<bool> go{false};
    std::int64_t sum = 0, got = 0;
    std::thread consumer([&] {
        pin_self(1);
        while (!go.load(std::memory_order_acquire)) {
        }
        std::int64_t s = 0, g = 0;
        const auto take = [&s](T& v) { s += key(v); };
        while (g < n) {
            if (q.consume(take))
                ++g;
        }
        sum = s;
        got = g;
    });
    std::thread producer([&] {
        pin_self(0);
        while (!go.load(std::memory_order_acquire)) {
        }
        for (std::int64_t i = 0; i < n; ++i) {
            T v(i);
            while (!q.push(std::move(v))) {
            }
        }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const auto t0 = clock_type::now();
    go.store(true, std::memory_order_release);
    producer.join();
    consumer.join();
    const double s = std::chrono::duration<double>(clock_type::now() - t0).count();
    if (got != n || sum != n * (n - 1) / 2)
        fail("SPSC: wrong count or sum");
    return double(n) / s / 1e6;
}

template <typename T, typename... Qs>
void spsc_case(const char* type_name, std::size_t capacity, const char* note = "")
{
    constexpr std::size_t k = sizeof...(Qs);
    std::vector<double> mops[k];
    for (int r = 0; r < repeats; ++r) {
        std::size_t i = 0;
        ((mops[i++].push_back(spsc_run<Qs, T>(capacity, items_for<T>(), r))), ...);
    }
    const std::string names[] = {Qs::name()...};
    for (std::size_t i = 0; i < k; ++i) {
        const summary s = summarise(mops[i], true);
        std::printf("| SPSC | %-6s | %7zu | %-36s | %8.1f | %8.1f |%s\n", type_name, capacity, names[i].c_str(),
                    s.median, s.best, note);
    }
    std::fflush(stdout);
}

// ------------------------------------------------------------------------------------------ SPSC round trip

double ticks_per_ns()
{
#if QUEUE_BENCH_RDTSC
    const auto t0 = clock_type::now();
    const std::uint64_t c0 = __rdtsc();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const std::uint64_t c1 = __rdtsc();
    const double ns = std::chrono::duration<double, std::nano>(clock_type::now() - t0).count();
    return double(c1 - c0) / ns;
#else
    return 1.0;
#endif
}

inline std::uint64_t stamp() noexcept
{
#if QUEUE_BENCH_RDTSC
    return __rdtsc();
#else
    return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                             clock_type::now().time_since_epoch()).count());
#endif
}

template <typename Q>
std::vector<double> rtt_run(double tpns)
{
    const auto there_owner = std::make_unique<Q>(1024), back_owner = std::make_unique<Q>(1024);
    Q& there = *there_owner;
    Q& back = *back_owner;
    const int warm = latency_trips / 10;
    const int trips = latency_trips + warm;
    std::thread echo([&] {
        pin_self(1);
        std::int64_t v = 0;
        for (int i = 0; i < trips; ++i) {
            while (!there.consume([&v](std::int64_t& x) { v = x; })) {
            }
            while (!back.push(std::move(v))) {
            }
        }
    });
    pin_self(0);
    std::vector<double> ns;
    ns.reserve(std::size_t(latency_trips));
    std::int64_t v = 0;
    for (int i = 0; i < trips; ++i) {
        const std::uint64_t t0 = stamp();
        std::int64_t x = i;
        while (!there.push(std::move(x))) {
        }
        while (!back.consume([&v](std::int64_t& x) { v = x; })) {
        }
        const std::uint64_t t1 = stamp();
        if (v != i)
            fail("round trip: wrong value");
        if (i >= warm)
            ns.push_back(double(t1 - t0) / tpns);
    }
    echo.join();
    return ns;
}

template <typename... Qs>
void rtt_case(double tpns)
{
    constexpr std::size_t k = sizeof...(Qs);
    std::vector<double> medians[k], p99s[k];
    for (int r = 0; r < repeats; ++r) {
        std::size_t i = 0;
        (
            [&] {
                std::vector<double> ns = rtt_run<Qs>(tpns);
                std::sort(ns.begin(), ns.end());
                medians[i].push_back(ns[ns.size() / 2]);
                p99s[i].push_back(ns[ns.size() * 99 / 100]);
                ++i;
            }(),
            ...);
    }
    const std::string names[] = {Qs::name()...};
    for (std::size_t i = 0; i < k; ++i) {
        const summary m = summarise(medians[i], false);
        const summary p = summarise(p99s[i], false);
        std::printf("| RTT | int64 | 1024 | %-28s | median %6.0f ns (best run %4.0f) | p99 %6.0f ns (best run %4.0f) |\n",
                    names[i].c_str(), m.median, m.best, p.median, p.best);
    }
    std::fflush(stdout);
}

// --------------------------------------------------------------------------------------------- MPMC throughput

template <typename Q>
double mpmc_run(std::size_t capacity, int producers, int consumers, std::int64_t n)
{
    const auto owner = std::make_unique<Q>(capacity);
    Q& q = *owner;
    std::atomic<bool> go{false};
    std::atomic<std::int64_t> total_sum{0}, total_got{0};
    const std::int64_t per_p = n / producers, per_c = n / consumers;
    std::vector<std::thread> threads;
    int core = 0;
    for (int p = 0; p < producers; ++p)
        threads.emplace_back([&, p, c = core++] {
            pin_self(c);
            while (!go.load(std::memory_order_acquire)) {
            }
            const std::int64_t base = std::int64_t(p) * per_p;
            for (std::int64_t i = 0; i < per_p; ++i) {
                std::int64_t v = base + i;
                while (!q.push(std::move(v))) {
                }
            }
        });
    for (int c = 0; c < consumers; ++c)
        threads.emplace_back([&, c = core++] {
            pin_self(c);
            while (!go.load(std::memory_order_acquire)) {
            }
            std::int64_t sum = 0, got = 0, v = 0;
            while (got < per_c) {
                if (q.pop(v)) {
                    sum += v;
                    ++got;
                }
            }
            total_sum.fetch_add(sum);
            total_got.fetch_add(got);
        });
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const auto t0 = clock_type::now();
    go.store(true, std::memory_order_release);
    for (auto& t : threads)
        t.join();
    const double s = std::chrono::duration<double>(clock_type::now() - t0).count();
    if (total_got.load() != n || total_sum.load() != n * (n - 1) / 2)
        fail("MPMC: wrong count or sum");
    return double(n) / s / 1e6;
}

template <typename... Qs>
void mpmc_case(std::size_t capacity, int producers, int consumers)
{
    constexpr std::size_t k = sizeof...(Qs);
    std::vector<double> mops[k];
    const std::int64_t n = mpmc_items / 12 * 12;      // divisible by every split we run
    for (int r = 0; r < repeats; ++r) {
        std::size_t i = 0;
        ((mops[i++].push_back(mpmc_run<Qs>(capacity, producers, consumers, n))), ...);
    }
    const std::string names[] = {Qs::name()...};
    for (std::size_t i = 0; i < k; ++i) {
        const summary s = summarise(mops[i], true);
        std::printf("| MPMC %dPx%dC | int64 | %6zu | %-28s | %8.1f | %8.1f |\n", producers, consumers, capacity,
                    names[i].c_str(), s.median, s.best);
    }
    std::fflush(stdout);
}

template <typename T>
void spsc_layouts(const char* type_name, std::size_t cap)
{
    spsc_case<T, ours_spsc<T, spsc_layout::compact>, ours_spsc<T, spsc_layout::low_latency>, rigtorp_spsc<T>>(
        type_name, cap);
}

template <typename T>
void spsc_in_place(const char* type_name, std::size_t cap)
{
    spsc_case<T, ours_spsc<T, spsc_layout::compact>, ours_spsc_in_place<T, spsc_layout::compact>,
              ours_spsc<T, spsc_layout::low_latency>, ours_spsc_in_place<T, spsc_layout::low_latency>,
              rigtorp_spsc<T>, rigtorp_spsc_in_place<T>>(type_name, cap);
}

template <typename T, spsc_layout L>
void spsc_pages(const char* type_name, std::size_t cap)
{
    (void)ours_spsc<T, L, page_allocator<T, true>>(cap);      // learn what the system gives
    const std::string note = std::string(" ") + page_kind_name(last_kind.load());
    spsc_case<T, ours_spsc<T, L>, ours_spsc<T, L, page_allocator<T, false>>, ours_spsc<T, L, page_allocator<T, true>>>(
        type_name, cap, note.c_str());
}

} // namespace

int main(int argc, char** argv)
{
    bool spsc = true, rtt = true, consume = true, pages = true, mpmc = true;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--quick") {
            repeats = 3;
            spsc_items /= 4;
            mpmc_items /= 4;
            latency_trips /= 4;
        } else if (a == "--spsc")
            rtt = consume = pages = mpmc = false;
        else if (a == "--rtt")
            spsc = consume = pages = mpmc = false;
        else if (a == "--consume")
            spsc = rtt = pages = mpmc = false;
        else if (a == "--pages")
            spsc = rtt = consume = mpmc = false;
        else if (a == "--mpmc")
            spsc = rtt = consume = pages = false;
        else if (a.rfind("--repeats=", 0) == 0)
            repeats = std::max(1, std::atoi(a.c_str() + 10));
        else {
            std::fprintf(stderr, "usage: %s [--quick] [--spsc|--rtt|--consume|--pages|--mpmc] [--repeats=N]\n",
                         argv[0]);
            return 2;
        }
    }

    const auto pinned = this_thread::pin(0);
    std::printf("%u hardware threads; pin: %s; %d repetitions, interleaved\n\n", core_count(),
                pinned == placement_outcome::applied ? "hard"
                : pinned == placement_outcome::hint  ? "hint only (macOS affinity tag)"
                                                     : "unavailable",
                repeats);

    const char* head = "| case | type | capacity | queue | Mops/s median | Mops/s best |\n|---|---|---|---|---|---|\n";
    if (spsc) {
        std::printf("%s", head);
        for (std::size_t cap : {std::size_t(1024), std::size_t(65536)}) {
            spsc_layouts<std::int64_t>("int64", cap);
            spsc_layouts<msg64>("msg64", cap);
            spsc_layouts<msg256>("msg256", cap);
        }
        std::printf("\n");
    }
    if (rtt) {
        const double tpns = ticks_per_ns();
        rtt_case<ours_spsc<std::int64_t, spsc_layout::compact>, ours_spsc<std::int64_t, spsc_layout::low_latency>,
                 rigtorp_spsc<std::int64_t>>(tpns);
        std::printf("\n");
    }
    if (consume) {
        std::printf("%s", head);
        spsc_in_place<msg64>("msg64", 1024);
        spsc_in_place<msg256>("msg256", 1024);
        spsc_in_place<text>("text", 1024);
        std::printf("\n");
    }
    if (pages) {
        std::printf("%s", head);
        for (std::size_t cap : {std::size_t(65536), std::size_t(1) << 18}) {
            spsc_pages<std::int64_t, spsc_layout::compact>("int64", cap);
            spsc_pages<msg256, spsc_layout::compact>("msg256", cap);
            spsc_pages<msg256, spsc_layout::low_latency>("msg256", cap);
        }
        std::printf("\n");
    }
    if (mpmc) {
        std::printf("%s", head);
        const int splits[][2] = {{1, 1}, {2, 2}, {4, 4}, {4, 1}};
        for (std::size_t cap : {std::size_t(1024), std::size_t(65536)})
            for (const auto& pc : splits)
                mpmc_case<ours_mpmc<std::int64_t>, ours_mpmc_wait<std::int64_t>, rigtorp_mpmc<std::int64_t>,
                          rigtorp_mpmc_blocking<std::int64_t>, ours_ms<std::int64_t>>(cap, pc[0], pc[1]);
    }
    return 0;
}
