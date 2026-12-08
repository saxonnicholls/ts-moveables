//
//  random_bench.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - what a fill from os_random_source costs, against the known libraries' secure generators:
//  OpenSSL's RAND_bytes (a user-space DRBG, seeded from the same kernel source) and, on macOS and the BSDs,
//  arc4random_buf (libc's). os_random_source makes one system call per fill (getentropy: one per 256 bytes) and
//  buffers nothing, which is what keeps it fork-safe; this says what that choice costs at the sizes real callers
//  draw: a 16-byte UUID, a 32-byte key, a 1 KiB nonce batch, 64 KiB.
//
//      make bench-random          (links OpenSSL; prints a Markdown table)
//

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include <openssl/rand.h>

#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
#include <stdlib.h>
#define TSM_HAVE_ARC4RANDOM 1
#endif

#include "random/os_random_source.hpp"

namespace {

// Median nanoseconds per call over several runs of `iters` calls
template <class F>
double ns_per_call(F&& f, std::size_t iters)
{
    std::vector<double> runs;
    for (int r = 0; r < 7; ++r) {
        const auto t0 = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < iters; ++i) f();
        const auto t1 = std::chrono::steady_clock::now();
        runs.push_back(std::chrono::duration<double, std::nano>(t1 - t0).count() / double(iters));
    }
    std::sort(runs.begin(), runs.end());
    return runs[runs.size() / 2];
}

} // namespace

int main()
{
    snicholls::os_random_source os;
    std::vector<unsigned char> buf(64 * 1024);
    volatile unsigned char sink = 0;   // keeps the fills observable

    std::printf("| bytes | os_random_source ns | OpenSSL RAND_bytes ns |%s\n",
#if TSM_HAVE_ARC4RANDOM
                " arc4random_buf ns |"
#else
                ""
#endif
    );
    std::printf("|---:|---:|---:|%s\n",
#if TSM_HAVE_ARC4RANDOM
                "---:|"
#else
                ""
#endif
    );
    for (const std::size_t n : {std::size_t(16), std::size_t(32), std::size_t(1024), std::size_t(64 * 1024)}) {
        const std::size_t iters = n >= 65536 ? 200 : 20000;
        const double t_os = ns_per_call([&] {
            if (snicholls::random_failed(os.fill(reinterpret_cast<std::byte*>(buf.data()), n))) std::abort();
            sink = sink ^ buf[0];
        }, iters);
        const double t_ssl = ns_per_call([&] {
            if (RAND_bytes(buf.data(), int(n)) != 1) std::abort();
            sink = sink ^ buf[0];
        }, iters);
#if TSM_HAVE_ARC4RANDOM
        const double t_arc = ns_per_call([&] {
            arc4random_buf(buf.data(), n);
            sink = sink ^ buf[0];
        }, iters);
        std::printf("| %zu | %.0f | %.0f | %.0f |\n", n, t_os, t_ssl, t_arc);
#else
        std::printf("| %zu | %.0f | %.0f |\n", n, t_os, t_ssl);
#endif
    }
    return 0;
}
