//
//  page_allocator.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - benchmark support: an allocator of 2 MB pages, and its 4 KB control
//
//  A benchmark-only allocator: 2 MB pages where the system gives them (MAP_HUGETLB on Linux,
//  else transparent huge pages by madvise; VM_FLAGS_SUPERPAGE_SIZE_2MB on Intel macOS), 4 KB pages from mmap
//  otherwise; last_kind says what the last allocation got. Huge = false is the control: 4 KB pages from mmap
//  (MADV_NOHUGEPAGE on Linux, where transparent huge pages may be "always"), touched before the run like the huge
//  ones, so page size is the only difference.
//
//  Shared by queue_bench (the slot array) and suffix_array_bench (the text and the suffix array). POSIX only.
//

#ifndef ts_moveables_benchmarks_support_page_allocator_hpp
#define ts_moveables_benchmarks_support_page_allocator_hpp

#include <atomic>
#include <cstddef>
#include <cstring>
#include <new>

#include <sys/mman.h>
#if defined(__APPLE__)
#include <mach/vm_statistics.h>
#endif

namespace snicholls::bench {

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
#if defined(__linux__) && defined(MADV_NOHUGEPAGE)
            // With transparent huge pages "always", plain mmap gets 2 MB pages too: opt out, or the control is not one
            if (p != MAP_FAILED)
                (void)::madvise(p, bytes, MADV_NOHUGEPAGE);
#endif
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

} // namespace snicholls::bench

#endif /* ts_moveables_benchmarks_support_page_allocator_hpp */
