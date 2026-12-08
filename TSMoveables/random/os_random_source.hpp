//
//  os_random_source.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the operating system's cryptographically secure
//  random bytes, as snicholls-core's random source:
//
//      snicholls::os_random_source rng;
//      std::array<std::byte, 32> key;
//      if (const std::errc e = rng.fill(key.data(), key.size()); snicholls::random_failed(e))
//          return e;                                   // nothing in `key` may be used
//
//  It implements core's contract (concepts/random_source.hpp: `std::errc
//  fill(std::byte*, std::size_t) noexcept`), so anything written against
//  that contract takes it: core's UUID generator, crypto's key generation, a
//  random_source_adapter for code that holds a random_source_interface. Core
//  holds the contract and a deterministic test source; this is the real one,
//  here because asking the kernel is an operating-system call.
//
//    Linux, Android    getrandom(2), flags 0: blocks only until the kernel's
//                      pool is first seeded, then never; interrupted calls and
//                      short reads are retried
//    macOS, iOS, BSD   getentropy(2), in the 256-byte pieces it allows
//    Windows           BCryptGenRandom with the system-preferred RNG
//
//  What it promises:
//
//    - Every byte comes from the kernel, on every call. Nothing is buffered
//      in this process, so a forked child never repeats its parent's bytes,
//      and there is no state to reseed, lock or corrupt: one object or many,
//      on any number of threads, are all the same source.
//    - It fails closed. When the kernel cannot answer, fill returns an error
//      (getrandom missing: function_not_supported; an I/O failure: io_error;
//      anything else: the errno as std::errc) and the caller must not use the
//      buffer. There is no fallback to a non-cryptographic generator, to
//      /dev/urandom before the pool is seeded, or to the clock.
//    - fill(nullptr, 0) succeeds and touches nothing; fill(nullptr, n > 0) is
//      invalid_argument.
//
//  It is not constexpr (core's contract allows it; a syscall cannot be), and
//  it is not a CSPRNG of its own: the kernel is the generator. C++17, no
//  third-party code; on Windows it links bcrypt (a pragma does that for
//  MSVC; MinGW needs -lbcrypt).
//

#ifndef ts_moveables_random_os_random_source_hpp
#define ts_moveables_random_os_random_source_hpp

#include <cerrno>
#include <cstddef>
#include <system_error>

#include <snicholls/core/concepts/random_source.hpp>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#if defined(_MSC_VER)
#pragma comment(lib, "bcrypt")
#endif
#elif defined(__linux__) || defined(__ANDROID__)
#include <sys/random.h>
#elif defined(__APPLE__)
#include <sys/random.h>
#include <unistd.h>
#else
#include <unistd.h>                     // getentropy on the BSDs
#endif

namespace snicholls {

class os_random_source {
public:
    std::errc fill(std::byte* data, std::size_t size) noexcept
    {
        if (size == 0)
            return std::errc{};
        if (data == nullptr)
            return std::errc::invalid_argument;
#if defined(_WIN32)
        while (size > 0) {
            const ULONG n = size > ULONG(0x40000000) ? ULONG(0x40000000) : ULONG(size);
            if (!BCRYPT_SUCCESS(::BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(data), n,
                                                  BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
                return std::errc::io_error;
            data += n;
            size -= n;
        }
        return std::errc{};
#elif defined(__linux__) || defined(__ANDROID__)
        while (size > 0) {
            const ssize_t n = ::getrandom(data, size, 0);
            if (n < 0) {
                if (errno == EINTR)
                    continue;
                return errno == ENOSYS ? std::errc::function_not_supported : std::errc(errno);
            }
            if (n == 0)
                return std::errc::io_error;     // never documented; never a busy loop either
            data += n;
            size -= std::size_t(n);
        }
        return std::errc{};
#else
        while (size > 0) {
            const std::size_t n = size > 256 ? 256 : size;   // getentropy's limit per call
            if (::getentropy(data, n) != 0) {
                if (errno == EINTR)
                    continue;
                return errno == ENOSYS ? std::errc::function_not_supported : std::errc(errno);
            }
            data += n;
            size -= n;
        }
        return std::errc{};
#endif
    }
};

static_assert(is_random_source_like_v<os_random_source>,
              "os_random_source no longer matches core's random_source contract");

} // namespace snicholls

#endif // ts_moveables_random_os_random_source_hpp
