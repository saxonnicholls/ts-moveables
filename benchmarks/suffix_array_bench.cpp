//
//  suffix_array_bench.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - suffix array builds against the known libraries.
//
//    prefix doubling   demos/text_index/suffix_array.hpp: parallel_sort and a scan per round, log2(n) rounds,
//                      on a work-stealing pool, with all its workers and with one
//    libsais           Ilya Grebnov's SA-IS (third_party/libsais, Apache-2.0), single-threaded; and, built with
//                      `make bench-suffix-array SA_OPENMP=1`, also on its OpenMP threads (libsais_omp)
//    divsufsort        Yuta Mori's (third_party/libdivsufsort, MIT), single-threaded
//    core sa_is        snicholls-core's SA-IS (sequence/suffix_array.hpp), single-threaded, 32-bit unsigned index
//
//  Both libraries are pinned as benchmark-only submodules at their release tags; nothing here is a library
//  dependency. This is the baseline ts-moveables' parallel driver (on core's sequence/ pieces) is to beat, and the
//  numbers it replaces.
//
//  Texts, each generated, so nothing is downloaded:
//    dna          the demos' synthetic DNA (ACGT, with a repeated motif spliced in)
//    text         words drawn by a Zipf law from a 4096-word vocabulary, spaces between: prose-like repeats
//    random       uniform bytes: short common prefixes, every build's easy case
//    repetitive   a 4 KiB block repeated with one change in a thousand: long common prefixes, the hard case for
//                 sorting by comparison and for prefix doubling's round count
//
//  Every build of a text is checked against libsais: a suffix array is unique, so they must be equal.
//  Each case reports the median and the best of its repetitions, the variants interleaved repetition by
//  repetition. MB/s is input bytes a second.
//
//  Build and run:   make bench-suffix-array      (--quick: smaller texts, fewer repetitions; --size=MB;
//                                                --libraries-only: skip prefix doubling, for large sizes;
//                                                --pages: libsais again over 4 KB pages and 2 MB pages)
//
//  Every variant's text and suffix array are made before its timed runs (heap, or mapped pages touched in advance),
//  so a row times the build alone.
//

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "../demos/text_index/suffix_array.hpp"
#include "concurrent/thread_pool.hpp"

#include "support/page_allocator.hpp"

#include <snicholls/core/sequence/suffix_array.hpp>

#include <divsufsort.h>
#include <libsais.h>

using namespace snicholls;
using clock_type = std::chrono::steady_clock;

namespace {

int repeats = 5;

// ------------------------------------------------------------------ texts

std::string make_text(std::size_t n, unsigned seed)
{
    std::mt19937 rng(seed);
    std::vector<std::string> vocab(4096);
    for (auto& w : vocab) {
        const std::size_t len = 2 + rng() % 9;
        for (std::size_t i = 0; i < len; ++i)
            w.push_back(static_cast<char>('a' + rng() % 26));
    }
    // Zipf(1) over the vocabulary by its cumulative weights
    std::vector<double> cumulative(vocab.size());
    double total = 0;
    for (std::size_t r = 0; r < vocab.size(); ++r)
        cumulative[r] = (total += 1.0 / static_cast<double>(r + 1));
    std::uniform_real_distribution<double> u(0, total);
    std::string s;
    s.reserve(n + 16);
    while (s.size() < n) {
        const auto at = std::lower_bound(cumulative.begin(), cumulative.end(), u(rng)) - cumulative.begin();
        s += vocab[static_cast<std::size_t>(at)];
        s += ' ';
    }
    s.resize(n);
    return s;
}

std::string make_random(std::size_t n, unsigned seed)
{
    std::mt19937 rng(seed);
    std::string s(n, '\0');
    for (auto& c : s)
        c = static_cast<char>(rng());
    return s;
}

std::string make_repetitive(std::size_t n, unsigned seed)
{
    std::mt19937 rng(seed);
    std::string block = make_random(4096, seed + 1);
    std::string s(n, '\0');
    for (std::size_t i = 0; i < n; ++i)
        s[i] = block[i % block.size()];
    for (std::size_t i = 0; i < n / 1000; ++i)
        s[rng() % n] = static_cast<char>(rng());
    return s;
}

// ------------------------------------------------------------------ builds

// Where a variant's text and suffix array live. heap: std::vector, as a caller would. small and huge: mapped before
// the timed run and touched, 4 KB pages and 2 MB pages (support/page_allocator.hpp), so page size is the only
// difference between those two. huge falls back to 4 KB where the system refuses, and the row says so.
enum class memory { heap, small, huge };

using build_fn = std::function<void(const std::uint8_t* text, std::int32_t* sa, std::size_t n)>;

struct variant {
    variant(std::string n, build_fn b, memory w = memory::heap) : name(std::move(n)), build(std::move(b)), where(w) {}
    std::string name;
    build_fn build;
    memory where;
    std::vector<double> seconds;
    bench::page_kind got = bench::page_kind::none;
};

void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "%s failed\n", what);
        std::exit(1);
    }
}

void by_libsais(const std::uint8_t* t, std::int32_t* sa, std::size_t n)
{
    check(libsais(t, sa, static_cast<std::int32_t>(n), 0, nullptr) == 0, "libsais");
}

#if defined(LIBSAIS_OPENMP)
int omp_threads = 0;   // 0: OpenMP's default, every hardware thread

void by_libsais_omp(const std::uint8_t* t, std::int32_t* sa, std::size_t n)
{
    check(libsais_omp(t, sa, static_cast<std::int32_t>(n), 0, nullptr, omp_threads) == 0, "libsais_omp");
}
#endif

void by_divsufsort(const std::uint8_t* t, std::int32_t* sa, std::size_t n)
{
    check(divsufsort(t, sa, static_cast<saidx_t>(n)) == 0, "divsufsort");
}

// The bucket counters are allocated in the call, as libsais allocates its own: a few per cent of the suffix array.
// std::int32_t and std::uint32_t may alias, and every index fits in 31 bits.
void by_core_sa_is(const std::uint8_t* t, std::int32_t* sa, std::size_t n)
{
    namespace seq = snicholls::sequence;
    std::vector<std::uint32_t> work(seq::sa_is_work_size(n, 256));
    const auto r = seq::sa_is(std::span<const std::uint8_t>(t, n), 256,
                              std::span<std::uint32_t>(reinterpret_cast<std::uint32_t*>(sa), n),
                              std::span<std::uint32_t>(work));
    check(r.is_ok(), "core sa_is");
}

double median(std::vector<double> v)
{
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

// A text and a suffix array in one kind of memory, for one variant, made before its timed runs
struct buffers {
    memory where;
    std::size_t n;
    std::vector<std::uint8_t> heap_text;
    std::vector<std::int32_t> heap_sa;
    std::uint8_t* text = nullptr;
    std::int32_t* sa = nullptr;
    bench::page_kind got = bench::page_kind::none;

    buffers(memory w, std::string_view s) : where(w), n(s.size())
    {
        if (w == memory::heap) {
            heap_text.assign(s.begin(), s.end());
            heap_sa.assign(n, 0);
            text = heap_text.data();
            sa = heap_sa.data();
        } else if (w == memory::small) {
            text = bench::page_allocator<std::uint8_t, false>{}.allocate(n);
            sa = bench::page_allocator<std::int32_t, false>{}.allocate(n);
            got = bench::page_kind::small;
        } else {
            text = bench::page_allocator<std::uint8_t, true>{}.allocate(n);
            sa = bench::page_allocator<std::int32_t, true>{}.allocate(n);
            got = bench::last_kind.load();
        }
        if (w != memory::heap)
            std::memcpy(text, s.data(), n);
    }
    ~buffers()
    {
        if (where == memory::small) {
            bench::page_allocator<std::uint8_t, false>{}.deallocate(text, n);
            bench::page_allocator<std::int32_t, false>{}.deallocate(sa, n);
        } else if (where == memory::huge) {
            bench::page_allocator<std::uint8_t, true>{}.deallocate(text, n);
            bench::page_allocator<std::int32_t, true>{}.deallocate(sa, n);
        }
    }
    buffers(const buffers&) = delete;
    buffers& operator=(const buffers&) = delete;
};

void run_case(const char* label, const std::string& s, std::vector<variant>& variants)
{
    const auto* t = reinterpret_cast<const std::uint8_t*>(s.data());
    std::vector<std::int32_t> reference(s.size());
    by_libsais(t, reference.data(), s.size());

    std::vector<std::unique_ptr<buffers>> store;
    for (auto& v : variants) {
        v.seconds.clear();
        store.push_back(std::make_unique<buffers>(v.where, s));
        v.got = store.back()->got;
    }
    for (int r = 0; r < repeats; ++r)
        for (std::size_t k = 0; k < variants.size(); ++k) {
            auto& v = variants[k];
            buffers& b = *store[k];
            std::fill(b.sa, b.sa + b.n, 0);
            const auto t0 = clock_type::now();
            v.build(b.text, b.sa, b.n);
            v.seconds.push_back(std::chrono::duration<double>(clock_type::now() - t0).count());
            if (!std::equal(reference.begin(), reference.end(), b.sa)) {
                std::fprintf(stderr, "%s on %s: the suffix array differs from libsais's\n", v.name.c_str(), label);
                std::exit(1);
            }
        }
    const double mb = static_cast<double>(s.size()) / 1e6;
    const double base = median(variants.front().seconds);
    std::printf("%-11s %8.1f MB\n", label, mb);
    for (const auto& v : variants) {
        const double med = median(v.seconds);
        const double best = *std::min_element(v.seconds.begin(), v.seconds.end());
        std::printf("  %-34s %9.3f s median %9.3f s best %9.1f MB/s %7.2fx libsais%s%s\n", v.name.c_str(), med, best,
                    mb / med, base / med, v.where == memory::heap ? "" : "   ",
                    v.where == memory::heap    ? ""
                    : v.where == memory::small ? "4 KB pages, the control"
                                               : bench::page_kind_name(v.got));
    }
    std::fflush(stdout);
}

} // namespace

int main(int argc, char** argv)
{
    std::size_t megabytes = 32;
    bool doubling = true;
    bool pages = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--quick") {
            repeats = 3;
            megabytes = 4;
        } else if (a == "--pages") {
            pages = true;   // libsais again over 4 KB pages touched and over 2 MB pages
        } else if (a == "--libraries-only") {
            doubling = false;   // prefix doubling takes minutes at hundreds of megabytes
        } else if (a.rfind("--size=", 0) == 0) {
            megabytes = static_cast<std::size_t>(std::strtoull(argv[i] + 7, nullptr, 10));
#if defined(LIBSAIS_OPENMP)
        } else if (a.rfind("--omp-threads=", 0) == 0) {
            omp_threads = std::atoi(argv[i] + 14);
#endif
        } else if (a.rfind("--repeats=", 0) == 0) {
            repeats = std::atoi(argv[i] + 10);
        } else {
            std::fprintf(stderr, "usage: %s [--quick] [--size=MB] [--repeats=N] [--omp-threads=N] [--libraries-only] [--pages]\n", argv[0]);
            return 2;
        }
    }
    const std::size_t n = megabytes * 1'000'000;

    // The pools exist only for prefix doubling: an idle work-stealing pool spins, and would share the cores with the
    // single-threaded builds
    std::unique_ptr<work_stealing_task_pool> pool;
    std::unique_ptr<mutex_task_pool> one;
    if (doubling) {
        pool = std::make_unique<work_stealing_task_pool>();
        one = std::make_unique<mutex_task_pool>(1);
        std::printf("suffix arrays, 32-bit: %zu-worker pool; the libraries single-threaded; %d repetitions\n\n",
                    pool->worker_count(), repeats);
    } else {
        std::printf("suffix arrays, 32-bit: the libraries single-threaded; %d repetitions\n\n", repeats);
    }

    std::vector<variant> variants;
    variants.emplace_back("libsais", by_libsais);
    if (pages) {
        variants.emplace_back("libsais, 4 KB pages touched", by_libsais, memory::small);
        variants.emplace_back("libsais, 2 MB pages", by_libsais, memory::huge);
    }
#if defined(LIBSAIS_OPENMP)
    variants.emplace_back("libsais, OpenMP threads", by_libsais_omp);
    if (pages)
        variants.emplace_back("libsais, OpenMP threads, 2 MB pages", by_libsais_omp, memory::huge);
#endif
    variants.emplace_back("divsufsort", by_divsufsort);
    variants.emplace_back("core sa_is", by_core_sa_is);
    // The demo's build returns a vector of its own; the copy out is a few milliseconds against seconds
    const auto doubling_on = [](auto& p) {
        return [&p](const std::uint8_t* t, std::int32_t* sa, std::size_t n) {
            const auto out = text_index::suffix_array(p, std::string_view(reinterpret_cast<const char*>(t), n));
            std::copy(out.begin(), out.end(), sa);
        };
    };
    if (doubling) {
        variants.emplace_back("prefix doubling, all workers", doubling_on(*pool));
        variants.emplace_back("prefix doubling, one worker", doubling_on(*one));
    }

    run_case("dna", text_index::make_dna(n, 1), variants);
    run_case("text", make_text(n, 2), variants);
    run_case("random", make_random(n, 3), variants);
    // Prefix doubling takes log2(4096) + rounds here; one worker would take minutes at the full size
    if (doubling)
        variants.pop_back();
    run_case("repetitive", make_repetitive(n, 4), variants);
    return 0;
}
