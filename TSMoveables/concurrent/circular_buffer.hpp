//
//  circular_buffer.hpp
//  TSMoveables
//
//  Created by Saxon Nicholls on 21/7/2026.
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables
//
//  spsc_layout::low_latency (128-byte spacing, and a consumer that keeps a private copy of its own index), in-place
//  consumption (try_consume, front/pop) and the allocator parameter are after Erik Rigtorp's SPSCQueue (MIT,
//  github.com/rigtorp/SPSCQueue). They were measured against it and against compact (benchmarks/queue_bench.cpp);
//  of the layouts tried, these two are the ones that won something.
//

#ifndef circular_buffer_hpp
#define circular_buffer_hpp

#include <array>
#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "../interfaces/bounded_queue.hpp"

namespace snicholls
{
    // Where a circular_buffer keeps its indices, chosen at compile time by what the ring is for. Both layouts are
    // the same algorithm and the same interface; only the cache lines differ.
    //
    //   compact        the default, and the layout of ts-moveables up to 1.19: each published index shares its line
    //                  with that side's cached view of the other; 64-byte spacing on x86-64, 128 on AArch64. Smallest,
    //                  and the fastest for bulk streaming of small elements on server-class x86 (int64 at capacity
    //                  65536 on a 16-core Xeon: about 3x the 128-byte layouts).
    //   low_latency    128-byte spacing everywhere (Intel's spatial prefetcher fetches 64-byte lines in aligned pairs,
    //                  so two hot lines 64 bytes apart still contend), and the consumer - which polls - keeps a private
    //                  copy of its own index on a line the producer never reads, so it never reloads it from the line
    //                  the producer polls. Round trip 20-30% faster than compact, p99 20-25%, on a 4-core i7 and a
    //                  16-core Xeon; on the i7 also the best for 64- and 256-byte messages.
    //
    // Measured and dropped: compact at 128 bytes (low_latency matches it on round trip and beats it on throughput);
    // Rigtorp's full layout, with private lines on both sides and slack slots (never best at anything stable); a
    // private line for the producer only (never best).
    enum class spsc_layout { compact, low_latency };

    namespace detail
    {
        template <spsc_layout L>
        struct spsc_layout_traits {
            static constexpr std::size_t line =
#if defined(__aarch64__) || defined(_M_ARM64) || defined(__x86_64__) || defined(_M_X64)
                128;
#else
                64;
#endif
            static constexpr bool private_consumer = true;
            static constexpr bool side_views = true;        // each side reads the slot array's address from its line
        };

        template <>
        struct spsc_layout_traits<spsc_layout::compact> {
            // Apple Silicon and other modern AArch64 cores pair-prefetch 128 bytes; everything else common is 64.
            // (std::hardware_destructive_interference_size exists but triggers -Winterference-size churn on GCC,
            // so we spell it out.)
            static constexpr std::size_t line =
#if defined(__aarch64__) || defined(_M_ARM64)
                128;
#else
                64;
#endif
            static constexpr bool private_consumer = false;
            static constexpr bool side_views = false;       // the slot array's address on the cold line, as up to 1.19
        };
    } // namespace detail

    // Moveable SPSC circular buffer
    //
    // A fixed-capacity single-producer / single-consumer ring whose entire
    // concurrent state is two indices you can point at: tail (producer) and
    // head (consumer), each a std::atomic<std::size_t> on its own cache line.
    // Indices increase monotonically and wrap by mask - capacity is a power of
    // two, full/empty are distinguished by the difference, no slot is wasted.
    // push and pop are wait-free: at most one acquire load (usually amortised
    // away by the cached index) and one release store.
    //
    //   circular_buffer<T>       - capacity chosen at construction (rounded up
    //                              to a power of two), one allocation, ever
    //   circular_buffer<T, N>    - compile-time capacity, zero allocation
    //   circular_buffer<T, N, spsc_layout::low_latency>  - the same, laid out for
    //                              a use (see spsc_layout)
    //
    // Allocator allocates the slot array of a runtime-capacity ring (a huge-page
    // allocator, say); elements are constructed in place, not through it.
    //
    // Thread contract: at most one thread pushes and one thread pops at any
    // moment (they may be the same thread). size()/empty()/full()/capacity()
    // are safe from any thread and are snapshots.
    //
    // Move and copy follow the library's quiescent contract, checked in a way
    // that costs the hot path nothing: a ring being actively pushed or popped
    // has a *moving* index, so the move-check samples head_/tail_ over a short
    // window and throws std::runtime_error if either advances. The whole price
    // is paid at the (rare) moment of a move or copy - there is no per-op flag,
    // so push/pop carry zero move-check overhead. It makes concurrent misuse
    // loud; it does not make move-during-push a sensible program. Moves transfer
    // the queued elements in order and leave the source empty and fully usable.
    template <typename T, std::size_t N = 0, spsc_layout Layout = spsc_layout::compact,
              typename Allocator = std::allocator<T>>
    struct circular_buffer {

        static_assert(N == 0 || (N & (N - 1)) == 0,
                      "circular_buffer: compile-time capacity must be a power of two");

        using value_type = T;
        using allocator_type = Allocator;

        static constexpr bool has_static_capacity = (N != 0);
        static constexpr spsc_layout layout = Layout;

    private:
        using traits = detail::spsc_layout_traits<Layout>;

    public:
        static constexpr std::size_t cache_line_size = traits::line;

    private:
        struct slot {
            alignas(alignof(T)) unsigned char bytes[sizeof(T)];
        };

        using slot_allocator = typename std::allocator_traits<Allocator>::template rebind_alloc<slot>;
        using slot_traits = std::allocator_traits<slot_allocator>;

        // A side whose own index is the atomic the other side polls: the index, the side's cached view of the
        // other side's index and its view of the slots share one line.
        struct shared_side {
            std::atomic<std::size_t> published{0};
            std::size_t cache = 0;
            slot* slots = nullptr;
            std::size_t mask = 0;

            std::size_t own() const noexcept { return published.load(std::memory_order_relaxed); }
            void advance(std::size_t v) noexcept { published.store(v, std::memory_order_release); }
            void reset(std::size_t own_v, std::size_t other_v) noexcept {
                published.store(own_v, std::memory_order_relaxed);
                cache = other_v;
            }
        };

        // The consumer of low_latency: a private line (after Rigtorp): the published index alone on its line, and on the next a
        // copy of it with the cache and the slot view, which the other side never reads or writes - so this
        // side's hot path never loads a line the other side is polling.
        struct private_side {
            alignas(cache_line_size) std::atomic<std::size_t> published{0};
            alignas(cache_line_size) std::size_t index = 0;
            std::size_t cache = 0;
            slot* slots = nullptr;
            std::size_t mask = 0;

            std::size_t own() const noexcept { return index; }
            void advance(std::size_t v) noexcept {
                index = v;
                published.store(v, std::memory_order_release);
            }
            void reset(std::size_t own_v, std::size_t other_v) noexcept {
                published.store(own_v, std::memory_order_relaxed);
                index = own_v;
                cache = other_v;
            }
        };

        using producer_side = shared_side;
        using consumer_side = std::conditional_t<traits::private_consumer, private_side, shared_side>;

        // The slot array of a runtime-capacity ring, from the allocator
        struct heap_storage {
            slot_allocator alloc;
            slot* base = nullptr;
            std::size_t count = 0;      // slots allocated
        };
        // A compile-time ring's slots, on lines of their own
        struct static_storage {
            std::array<slot, (has_static_capacity ? N : 1)> slots;
        };
        using storage_type = std::conditional_t<has_static_capacity, static_storage, heap_storage>;

        // Hot: each side on its own line(s)
        alignas(cache_line_size) consumer_side consumer_;       // head
        alignas(cache_line_size) producer_side producer_;       // tail

        // Cold: read-only after construction (except assignment). A runtime ring's mask and array address share
        // one line, as up to 1.19; a compile-time ring's slots start on a line of their own, off mask_'s.
        alignas(cache_line_size) std::size_t mask_ = has_static_capacity ? N - 1 : 0;
        alignas(has_static_capacity ? cache_line_size : alignof(storage_type)) storage_type storage_{};

        // Best-effort quiescence check for move/copy. A live producer or consumer
        // advances an index; we sample both over a short window and throw if
        // either moves. Nothing on the hot path pays for this - the cost lands
        // only here, at a move or copy. The window is generous enough that a
        // thread doing real traffic (millions of ops/s) is caught reliably,
        // while a genuinely quiescent ring passes immediately-ish.
        static void ensure_quiescent(const circular_buffer& other) {
            const std::size_t h = other.consumer_.published.load(std::memory_order_acquire);
            const std::size_t t = other.producer_.published.load(std::memory_order_acquire);
            for (int i = 0; i < 512; ++i)
                if (other.consumer_.published.load(std::memory_order_acquire) != h ||
                    other.producer_.published.load(std::memory_order_acquire) != t)
                    throw std::runtime_error("circular_buffer: moving while operations are in flight");
        }

        static constexpr std::size_t round_up_pow2(std::size_t n) noexcept {
            std::size_t p = 1;
            while (p < n)
                p <<= 1;
            return p;
        }

        slot* data() noexcept {
            if constexpr (has_static_capacity)
                return storage_.slots.data();
            else
                return storage_.base;
        }
        const slot* data() const noexcept {
            if constexpr (has_static_capacity)
                return storage_.slots.data();
            else
                return storage_.base;
        }
        std::size_t cold_mask() const noexcept {
            if constexpr (has_static_capacity)
                return N - 1;
            else
                return mask_;
        }

        // Cold-path access: idx is a monotonic index; masking happens here
        void* slot_bytes(std::size_t idx) noexcept { return data()[idx & cold_mask()].bytes; }
        T* slot_ptr(std::size_t idx) noexcept {
            return std::launder(reinterpret_cast<T*>(data()[idx & cold_mask()].bytes));
        }
        const T* slot_ptr(std::size_t idx) const noexcept {
            return std::launder(reinterpret_cast<const T*>(data()[idx & cold_mask()].bytes));
        }

        // Hot-path access, from the calling side's own line. A compile-time ring needs neither load.
        template <typename Side>
        T* side_slot(const Side& s, std::size_t idx) noexcept {
            if constexpr (has_static_capacity)
                return std::launder(reinterpret_cast<T*>(storage_.slots[idx & (N - 1)].bytes));
            else if constexpr (traits::side_views)
                return std::launder(reinterpret_cast<T*>(s.slots[idx & s.mask].bytes));
            else
                return slot_ptr(idx);
        }
        template <typename Side>
        std::size_t side_mask(const Side& s) const noexcept {
            if constexpr (has_static_capacity)
                return N - 1;
            else if constexpr (traits::side_views)
                return s.mask;
            else
                return mask_;
        }

        void release_storage() noexcept {
            if constexpr (!has_static_capacity) {
                if (storage_.base)
                    slot_traits::deallocate(storage_.alloc, storage_.base, storage_.count);
                storage_.base = nullptr;
                storage_.count = 0;
            }
        }

        // Storage for mask_ + 1 slots; the sides' views point at it. Reuses what is there if it fits.
        void allocate_storage() {
            if constexpr (!has_static_capacity) {
                const std::size_t want = mask_ + 1;
                if (storage_.count != want) {
                    release_storage();
                    storage_.base = slot_traits::allocate(storage_.alloc, want);
                    storage_.count = want;
                }
            }
            producer_.slots = consumer_.slots = data();
            producer_.mask = consumer_.mask = cold_mask();
        }

        // Both sides agree on the indices (single-threaded moments only)
        void set_indices(std::size_t h, std::size_t t) noexcept {
            consumer_.reset(h, t);
            producer_.reset(t, h);
        }

        // Requires: *this empty, capacity == other's. Leaves other empty.
        void steal_elements(circular_buffer& other) noexcept(std::is_nothrow_move_constructible_v<T>) {
            const std::size_t h = other.consumer_.published.load(std::memory_order_relaxed);
            const std::size_t t = other.producer_.published.load(std::memory_order_relaxed);
            for (std::size_t i = h; i != t; ++i) {
                T* src = other.slot_ptr(i);
                ::new (slot_bytes(i - h)) T(std::move(*src));
                src->~T();
            }
            set_indices(0, t - h);
            other.set_indices(0, 0);
        }

        // Requires: *this empty, capacity == other's. Leaves other untouched.
        void copy_elements(const circular_buffer& other) {
            const std::size_t h = other.consumer_.published.load(std::memory_order_relaxed);
            const std::size_t t = other.producer_.published.load(std::memory_order_relaxed);
            std::size_t constructed = 0;
            try {
                for (std::size_t i = h; i != t; ++i, ++constructed)
                    ::new (slot_bytes(i - h)) T(*other.slot_ptr(i));
            } catch (...) {
                for (std::size_t i = 0; i < constructed; ++i)
                    slot_ptr(i)->~T();
                throw;
            }
            set_indices(0, t - h);
        }

        void destroy_elements() noexcept {
            const std::size_t h = consumer_.published.load(std::memory_order_relaxed);
            const std::size_t t = producer_.published.load(std::memory_order_relaxed);
            for (std::size_t i = h; i != t; ++i)
                slot_ptr(i)->~T();
        }

        // Assignment adopts other's allocator where the allocator says to; storage from the old one goes back to it
        template <bool Propagate>
        void adopt_allocator(const circular_buffer& other) noexcept {
            if constexpr (!has_static_capacity && Propagate) {
                if (!(storage_.alloc == other.storage_.alloc)) {
                    release_storage();
                    storage_.alloc = other.storage_.alloc;
                }
            }
        }

    public:
        // Compile-time capacity
        template <bool B = has_static_capacity, std::enable_if_t<B, int> = 0>
        circular_buffer() noexcept {
            allocate_storage();
        }

        // Runtime capacity - rounded up to the next power of two
        template <bool B = has_static_capacity, std::enable_if_t<!B, int> = 0>
        explicit circular_buffer(std::size_t capacity, const Allocator& alloc = Allocator()) {
            if (capacity == 0)
                throw std::invalid_argument("circular_buffer: capacity must be positive");
            storage_.alloc = slot_allocator(alloc);
            mask_ = round_up_pow2(capacity) - 1;
            allocate_storage();
        }

        circular_buffer(circular_buffer&& other) : mask_(other.mask_) {
            ensure_quiescent(other);
            if constexpr (!has_static_capacity)
                storage_.alloc = other.storage_.alloc;
            allocate_storage();
            steal_elements(other);
        }

        circular_buffer(const circular_buffer& other) : mask_(other.mask_) {
            ensure_quiescent(other);
            if constexpr (!has_static_capacity)
                storage_.alloc = slot_traits::select_on_container_copy_construction(other.storage_.alloc);
            allocate_storage();
            copy_elements(other);
        }

        circular_buffer& operator=(circular_buffer&& other) {
            if (this != &other) {
                ensure_quiescent(*this);
                ensure_quiescent(other);
                destroy_elements();
                set_indices(0, 0);
                adopt_allocator<slot_traits::propagate_on_container_move_assignment::value>(other);
                mask_ = other.mask_;
                allocate_storage();
                steal_elements(other);
            }
            return *this;
        }

        circular_buffer& operator=(const circular_buffer& other) {
            if (this != &other) {
                ensure_quiescent(*this);
                ensure_quiescent(other);
                destroy_elements();
                set_indices(0, 0);                      // empty while we copy
                adopt_allocator<slot_traits::propagate_on_container_copy_assignment::value>(other);
                mask_ = other.mask_;
                allocate_storage();
                copy_elements(other);
            }
            return *this;
        }

        ~circular_buffer() {
            destroy_elements();
            release_storage();
        }

        allocator_type get_allocator() const noexcept {
            if constexpr (has_static_capacity)
                return allocator_type();
            else
                return allocator_type(storage_.alloc);
        }

        // ------------------------------------------------------ producer side

        // Conditionally noexcept throughout: the ring's own machinery (atomics,
        // index arithmetic, placement new) never throws - only T's operations can
        template <typename... Args>
        bool try_emplace(Args&&... args) noexcept(std::is_nothrow_constructible_v<T, Args&&...>) {
            producer_side& p = producer_;
            const std::size_t t = p.own();
            if (t - p.cache > side_mask(p)) {           // appears full - refresh the cache
                // Acquire: pairs with the consumer's release store of head, so the
                // consumer's destruction of the old occupant of our slot
                // happens-before we construct into it
                p.cache = consumer_.published.load(std::memory_order_acquire);
                if (t - p.cache > side_mask(p))
                    return false;                       // truly full
            }
            ::new (static_cast<void*>(side_slot(p, t))) T(std::forward<Args>(args)...);
            // Release: pairs with the consumer's acquire load of tail, publishing
            // the element we just constructed
            p.advance(t + 1);
            return true;
        }

        bool try_push(const T& v) noexcept(std::is_nothrow_copy_constructible_v<T>) {
            return try_emplace(v);
        }
        bool try_push(T&& v) noexcept(std::is_nothrow_move_constructible_v<T>) {
            return try_emplace(std::move(v));
        }

        // Copy up to n elements from first; returns how many were pushed.
        // Amortises the atomic traffic: one acquire at most, one release total.
        // Pass std::make_move_iterator(first) to move instead of copy.
        template <typename InputIt>
        std::size_t push_n(InputIt first, std::size_t n) {
            producer_side& p = producer_;
            const std::size_t t = p.own();
            std::size_t free_slots = side_mask(p) + 1 - (t - p.cache);
            if (free_slots < n) {
                p.cache = consumer_.published.load(std::memory_order_acquire);
                free_slots = side_mask(p) + 1 - (t - p.cache);
            }
            const std::size_t count = n < free_slots ? n : free_slots;
            for (std::size_t i = 0; i < count; ++i, ++first)
                ::new (static_cast<void*>(side_slot(p, t + i))) T(*first);
            if (count != 0)
                p.advance(t + count);
            return count;
        }

        // ------------------------------------------------------ consumer side

        // The front element, in place, or nullptr if the ring is empty. It stays
        // valid until pop() (after Rigtorp's front/pop).
        T* front() noexcept {
            consumer_side& c = consumer_;
            const std::size_t h = c.own();
            if (h == c.cache) {                         // appears empty - refresh the cache
                // Acquire: pairs with the producer's release store of tail, making
                // the constructed element visible before we read it
                c.cache = producer_.published.load(std::memory_order_acquire);
                if (h == c.cache)
                    return nullptr;                     // truly empty
            }
            return side_slot(c, h);
        }

        // Destroy the front element. Requires: front() returned non-null since the last pop().
        void pop() noexcept {
            consumer_side& c = consumer_;
            const std::size_t h = c.own();
            side_slot(c, h)->~T();
            // Release: pairs with the producer's acquire load of head, so our
            // destruction of this slot happens-before the producer reuses it
            c.advance(h + 1);
        }

        // Call f with the front element in place, then destroy it: no move out,
        // so it suits large elements and ones that cannot move. Returns false,
        // without calling f, if the ring is empty. If f throws, the element stays
        // at the front (after Rigtorp's try_consume).
        template <typename F>
        bool try_consume(F&& f) noexcept(std::is_nothrow_invocable_v<F&&, T&>) {
            consumer_side& c = consumer_;
            const std::size_t h = c.own();
            if (h == c.cache) {
                c.cache = producer_.published.load(std::memory_order_acquire);
                if (h == c.cache)
                    return false;
            }
            T* p = side_slot(c, h);
            std::invoke(std::forward<F>(f), *p);
            p->~T();
            c.advance(h + 1);
            return true;
        }

        bool try_pop(T& out) noexcept(std::is_nothrow_move_assignable_v<T>) {
            consumer_side& c = consumer_;
            const std::size_t h = c.own();
            if (h == c.cache) {
                c.cache = producer_.published.load(std::memory_order_acquire);
                if (h == c.cache)
                    return false;
            }
            T* p = side_slot(c, h);
            out = std::move(*p);
            p->~T();
            c.advance(h + 1);
            return true;
        }

        std::optional<T> try_pop() noexcept(std::is_nothrow_move_constructible_v<T>) {
            consumer_side& c = consumer_;
            const std::size_t h = c.own();
            if (h == c.cache) {
                c.cache = producer_.published.load(std::memory_order_acquire);
                if (h == c.cache)
                    return std::nullopt;
            }
            T* p = side_slot(c, h);
            std::optional<T> out(std::move(*p));
            p->~T();
            c.advance(h + 1);
            return out;
        }

        // Move up to max_n elements into out; returns how many were popped
        template <typename OutputIt>
        std::size_t pop_n(OutputIt out, std::size_t max_n) {
            consumer_side& c = consumer_;
            const std::size_t h = c.own();
            std::size_t available = c.cache - h;
            if (available < max_n) {
                c.cache = producer_.published.load(std::memory_order_acquire);
                available = c.cache - h;
            }
            const std::size_t count = max_n < available ? max_n : available;
            for (std::size_t i = 0; i < count; ++i, ++out) {
                T* p = side_slot(c, h + i);
                *out = std::move(*p);
                p->~T();
            }
            if (count != 0)
                c.advance(h + count);
            return count;
        }

        // Discard everything queued (a consumer-side operation)
        void clear() noexcept {
            consumer_side& c = consumer_;
            const std::size_t h = c.own();
            const std::size_t t = producer_.published.load(std::memory_order_acquire);
            for (std::size_t i = h; i != t; ++i)
                side_slot(c, i)->~T();
            c.cache = t;
            c.advance(t);
        }

        // ------------------------------------------------- any-thread queries
        // Snapshots: true at the moment they were computed

        std::size_t size() const noexcept {
            // head first: elements popped between the two loads make us
            // overcount, never underflow
            const std::size_t h = consumer_.published.load(std::memory_order_acquire);
            const std::size_t t = producer_.published.load(std::memory_order_acquire);
            return t - h;
        }

        bool empty() const noexcept { return size() == 0; }
        bool full() const noexcept { return size() >= capacity(); }
        std::size_t capacity() const noexcept { return cold_mask() + 1; }

        // One producer and one consumer at a time (concepts/bounded_queue.hpp)
        static constexpr queue_roles roles() noexcept { return spsc_roles; }
    };

} // namespace snicholls

#endif /* circular_buffer_hpp */
