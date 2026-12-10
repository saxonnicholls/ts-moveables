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
//  a plain store and the reclaimer makes every running thread execute a barrier before it reads the slots
//  ("asymmetric").
//
//  Which side pays is fixed when the library is compiled wherever it can be, because a reader that asks at run
//  time pays for the question: two more taken branches and two more loads on a path that is otherwise five
//  instructions, which measured 2.8 ns against 1.1 ns.
//
//    Windows                    asymmetric, always: FlushProcessWriteBuffers.
//    Linux, x86 and x86-64      asymmetric, always: membarrier(2) PRIVATE_EXPEDITED (4.14+), and where the kernel
//                               or a sandbox refuses it, an mprotect that takes a page's write permission away,
//                               which the kernel carries out by interrupting every core running the process (how
//                               Folly and the .NET runtime do it). Slower for the reclaimer; the reader never knows.
//    Linux, other architectures decided once, at first use: asymmetric if membarrier registers, else symmetric.
//                               ARM64 invalidates translations by broadcast, without interrupts, so the mprotect
//                               method proves nothing there.
//    macOS, the BSDs, others    symmetric, always: there is no such call.
//    ThreadSanitizer            symmetric, always: the tool reasons by happens-before, and a plain store orders
//                               nothing in its model, so the asymmetric reader is correct on the machine and a
//                               reported race under the tool.
//
//  TS_MOVEABLES_HAZARD_SYMMETRIC forces the symmetric side. hazard_asymmetric() says which this process has.
//  TS_MOVEABLES_HAZARD_NO_MEMBARRIER behaves as a kernel that refuses membarrier does, so that the path a sandbox
//  would take can be tested anywhere.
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
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#include <cstddef>
#include <mutex>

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

// 1: readers always publish with a plain store. 0: always with a seq_cst store. Undefined: decided at first use.
#if defined(TS_MOVEABLES_HAZARD_SYMMETRIC) || defined(TS_MOVEABLES_HAZARD_TSAN)
#define TS_MOVEABLES_HAZARD_ASYMMETRIC 0
#elif defined(_WIN32)
#define TS_MOVEABLES_HAZARD_ASYMMETRIC 1
#elif defined(__linux__) && (defined(__x86_64__) || defined(__i386__))
#define TS_MOVEABLES_HAZARD_ASYMMETRIC 1
#elif defined(__linux__) && defined(__NR_membarrier)
// decided at first use
#else
#define TS_MOVEABLES_HAZARD_ASYMMETRIC 0
#endif

namespace snicholls
{
    namespace hazard_detail
    {
        // Registers this process for the kernel's expedited barrier, once. False if the kernel or a sandbox
        // refuses.
        inline bool membarrier_registered() noexcept
        {
#if defined(__linux__) && defined(__NR_membarrier) && !defined(TS_MOVEABLES_HAZARD_NO_MEMBARRIER)
            static const bool yes = [] {
                const long supported = ::syscall(__NR_membarrier, 0 /* QUERY */, 0, 0);
                const long expedited = 1L << 3, reg = 1L << 4;   // PRIVATE_EXPEDITED, REGISTER_PRIVATE_EXPEDITED
                if (supported < 0 || (supported & expedited) == 0 || (supported & reg) == 0)
                    return false;
                return ::syscall(__NR_membarrier, reg, 0, 0) == 0;
            }();
            return yes;
#else
            return false;
#endif
        }

#if defined(__linux__) && (defined(__x86_64__) || defined(__i386__))
        // The barrier where membarrier is refused. Taking a page's write permission away makes the kernel
        // flush that page's translation on every core running this process, which on x86 it does by
        // interrupting each one, and taking an interrupt is a full barrier. The page is written first so
        // that there is a translation to flush. One page for the process, under a mutex: this is the cold path.
        inline bool mprotect_barrier() noexcept
        {
            static std::mutex mutex;
            static const long size = ::sysconf(_SC_PAGESIZE);
            static void* const page = size > 0 ? ::mmap(nullptr, static_cast<std::size_t>(size), PROT_READ | PROT_WRITE,
                                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)
                                               : MAP_FAILED;
            if (page == MAP_FAILED)
                return false;
            std::lock_guard<std::mutex> lock(mutex);
            if (::mprotect(page, static_cast<std::size_t>(size), PROT_READ | PROT_WRITE) != 0)
                return false;
            *static_cast<volatile char*>(page) = 1;
            return ::mprotect(page, static_cast<std::size_t>(size), PROT_READ) == 0;
        }
#endif

        // Every running thread of the process has executed a full memory barrier when this returns true
        inline bool heavy_barrier() noexcept
        {
#if defined(_WIN32)
            ::FlushProcessWriteBuffers();
            return true;
#elif defined(__linux__) && defined(__NR_membarrier)
            if (membarrier_registered() && ::syscall(__NR_membarrier, 1L << 3 /* PRIVATE_EXPEDITED */, 0, 0) == 0)
                return true;
#if defined(__x86_64__) || defined(__i386__)
            return mprotect_barrier();
#else
            return false;
#endif
#elif defined(__linux__) && (defined(__x86_64__) || defined(__i386__))
            return mprotect_barrier();
#else
            return false;
#endif
        }
    } // namespace hazard_detail

    // Whether readers in this process publish with a plain store (the reclaimer imposes the barrier), or with a
    // seq_cst store of their own. A constant wherever the platform fixes it (see the top of the file), so the
    // reader's path has no test in it; the same for every domain.
#if defined(TS_MOVEABLES_HAZARD_ASYMMETRIC)
    constexpr bool hazard_asymmetric() noexcept { return TS_MOVEABLES_HAZARD_ASYMMETRIC != 0; }
#else
    inline bool hazard_asymmetric() noexcept
    {
        static const bool yes = hazard_detail::membarrier_registered();
        return yes;
    }
#endif

} // namespace snicholls

#endif // ts_moveables_hazard_barrier_hpp
