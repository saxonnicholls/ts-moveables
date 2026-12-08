//
//  hazard_barrier.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the memory barrier behind hazard pointers (concurrent/hazard_pointer.hpp), and which
//  side pays for it.
//
//  A reader publishes a hazard slot and then re-reads its source; a reclaimer unlinks a node and then reads the
//  slots. One of the two must see the other's write, which takes a store-load barrier between each side's write
//  and its read. Either every reader pays for one on every protect (a seq_cst store: "symmetric"), or readers do
//  a plain store and the reclaimer asks the operating system to make every running thread execute a barrier
//  before it reads the slots ("asymmetric"): membarrier(2) PRIVATE_EXPEDITED on Linux 4.14+,
//  FlushProcessWriteBuffers on Windows. macOS and the BSDs have no such call.
//
//  hazard_asymmetric() says which this process got, decided once: Linux asks the kernel and registers, and an old
//  kernel or a sandbox may refuse. TS_MOVEABLES_HAZARD_SYMMETRIC forces the symmetric side. Under ThreadSanitizer
//  it is always symmetric: the tool reasons by happens-before, and a plain store orders nothing in its model, so
//  the asymmetric reader is correct on the machine and a reported race under the tool.
//
//  C++17.
//

#ifndef ts_moveables_hazard_barrier_hpp
#define ts_moveables_hazard_barrier_hpp

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#endif

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define TS_MOVEABLES_HAZARD_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define TS_MOVEABLES_HAZARD_SANITIZED 1
#endif
#endif
#if defined(__SANITIZE_THREAD__)
#define TS_MOVEABLES_HAZARD_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define TS_MOVEABLES_HAZARD_TSAN 1
#endif
#endif

namespace snicholls
{
    namespace hazard_detail
    {
        // Registers this process for the expedited barrier, once. False means readers pay for their own.
        inline bool register_asymmetric() noexcept
        {
#if defined(TS_MOVEABLES_HAZARD_SYMMETRIC) || defined(TS_MOVEABLES_HAZARD_TSAN)
            // ThreadSanitizer reasons by happens-before, and a plain store orders nothing in its model: the
            // asymmetric reader is correct on the machine and a reported race under the tool
            return false;
#elif defined(_WIN32)
            return true;
#elif defined(__linux__) && defined(__NR_membarrier)
            const long supported = ::syscall(__NR_membarrier, 0 /* QUERY */, 0, 0);
            const long expedited = 1L << 3, reg = 1L << 4;   // PRIVATE_EXPEDITED, REGISTER_PRIVATE_EXPEDITED
            if (supported < 0 || (supported & expedited) == 0 || (supported & reg) == 0)
                return false;
            return ::syscall(__NR_membarrier, reg, 0, 0) == 0;
#else
            return false;
#endif
        }

        // Every running thread of the process has executed a full memory barrier when this returns true
        inline bool heavy_barrier() noexcept
        {
#if defined(_WIN32)
            ::FlushProcessWriteBuffers();
            return true;
#elif defined(__linux__) && defined(__NR_membarrier)
            return ::syscall(__NR_membarrier, 1L << 3 /* PRIVATE_EXPEDITED */, 0, 0) == 0;
#else
            return false;
#endif
        }
    } // namespace hazard_detail

    // Whether readers in this process publish with a plain store (the reclaimer imposes the barrier), or with a
    // seq_cst store of their own. Decided on first use, and the same for every domain.
    inline bool hazard_asymmetric() noexcept
    {
        static const bool yes = hazard_detail::register_asymmetric();
        return yes;
    }

} // namespace snicholls

#endif // ts_moveables_hazard_barrier_hpp
