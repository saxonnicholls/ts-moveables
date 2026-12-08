//
//  tests_random.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - os_random_source (random/os_random_source.hpp), graded by snicholls-core's random_source
//  conformance kit in every form core offers (itself, random_source_adapter, any_random_source), then on what the
//  contract leaves to the implementation: a null buffer, a large fill whose bytes look uniform, many threads at once,
//  and a forked child that must not repeat its parent's bytes (nothing is buffered in the process).
//

#include "test_helpers.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <snicholls/core/interfaces/random_source.hpp>
#include <snicholls/core/interfaces/random_source_conformance.hpp>

#include "../TSMoveables/random/os_random_source.hpp"

namespace {

using snicholls::os_random_source;
using snicholls::random_failed;

void report(const std::vector<std::string>& failures)
{
    for (const auto& f : failures) std::cerr << "  random_source conformance: " << f << "\n";
}

void test_core_kit_in_every_form()
{
    os_random_source os;
    auto f = snicholls::check_random_source(os);
    report(f);
    assert(f.empty());

    snicholls::random_source_adapter<os_random_source> adapted{os_random_source{}};
    snicholls::random_source_interface& as_interface = adapted;
    f = snicholls::check_random_source(as_interface);
    report(f);
    assert(f.empty());

    auto owned = snicholls::any_random_source::of(os_random_source{});
    f = snicholls::check_random_source(owned);
    report(f);
    assert(f.empty());
    pass("os_random_source: core's random_source kit passes, as itself, through the interface and any_random_source");
}

void test_edges()
{
    os_random_source os;
    assert(!random_failed(os.fill(nullptr, 0)));
    assert(os.fill(nullptr, 1) == std::errc::invalid_argument);
    std::array<std::byte, 4> guard{std::byte{0xa5}, std::byte{0xa5}, std::byte{0xa5}, std::byte{0xa5}};
    assert(!random_failed(os.fill(guard.data() + 1, 2)));
    assert(guard[0] == std::byte{0xa5} && guard[3] == std::byte{0xa5});   // nothing written outside [1, 3)
    pass("os_random_source: a null zero-length fill succeeds, a null non-empty one is invalid_argument, no overrun");
}

void test_bytes_look_uniform()
{
    // 4 MiB through several chunk boundaries (getentropy's 256 bytes, getrandom's short reads). Each of the 256
    // values is expected 16384 times; a bound of +-1600 (over 12 standard deviations) cannot fail by chance, and
    // still catches a stuck byte, a zeroed chunk or a generator that only fills part of the buffer.
    std::vector<std::byte> big((4u << 20) + 7);
    os_random_source os;
    assert(!random_failed(os.fill(big.data(), big.size())));
    std::array<std::size_t, 256> count{};
    for (std::size_t i = 0; i < (4u << 20); ++i) ++count[std::to_integer<unsigned>(big[i])];
    for (std::size_t c : count) assert(c > 16384 - 1600 && c < 16384 + 1600);
    pass("os_random_source: 4 MiB in one fill, every byte value within 10% of its expected count");
}

void test_threads()
{
    // One object shared by many threads, and one each: both are the same kernel source with no state to race on
    os_random_source shared;
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    std::vector<std::array<std::byte, 32>> got(16);
    for (std::size_t t = 0; t < got.size(); ++t)
        threads.emplace_back([&, t] {
            for (int i = 0; i < 200; ++i)
                if (random_failed(shared.fill(got[t].data(), got[t].size()))) ++failures;
        });
    for (auto& th : threads) th.join();
    assert(failures.load() == 0);
    for (std::size_t a = 0; a < got.size(); ++a)
        for (std::size_t b = a + 1; b < got.size(); ++b) assert(got[a] != got[b]);
    pass("os_random_source: 16 threads x 200 fills on one source, no failure, no two threads' bytes equal");
}

void test_fork_does_not_repeat()
{
#if defined(_WIN32)
    pass("os_random_source: fork - not applicable on Windows");
#else
    // A user-space buffer would be copied into the child, which would then hand out the parent's next bytes too
    os_random_source os;
    std::array<std::byte, 32> warm{};
    assert(!random_failed(os.fill(warm.data(), warm.size())));
    int fds[2];
    assert(::pipe(fds) == 0);
    const pid_t pid = ::fork();
    assert(pid >= 0);
    if (pid == 0) {
        std::array<std::byte, 32> child{};
        const bool ok = !random_failed(os.fill(child.data(), child.size()));
        const ssize_t w = ok ? ::write(fds[1], child.data(), child.size()) : 0;
        ::_exit(w == ssize_t(child.size()) ? 0 : 1);
    }
    std::array<std::byte, 32> parent{};
    assert(!random_failed(os.fill(parent.data(), parent.size())));
    std::array<std::byte, 32> child{};
    std::size_t have = 0;
    while (have < child.size()) {
        const ssize_t r = ::read(fds[0], reinterpret_cast<char*>(child.data()) + have, child.size() - have);
        assert(r > 0);
        have += std::size_t(r);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    ::close(fds[0]);
    ::close(fds[1]);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(child != parent);
    pass("os_random_source: after fork the child and the parent draw different bytes");
#endif
}

} // namespace

void run_random_tests()
{
    test_core_kit_in_every_form();
    test_edges();
    test_bytes_look_uniform();
    test_threads();
    test_fork_does_not_repeat();
}
