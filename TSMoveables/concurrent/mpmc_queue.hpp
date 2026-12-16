//
//  mpmc_queue.hpp
//  TSMoveables
//
//  Created by Saxon Nicholls on 22/7/2026.
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables
//
//  After: Dmitry Vyukov, "Bounded MPMC queue" (1024cores.net) - a bounded,
//  lock-free multi-producer / multi-consumer ring. Each cell carries a
//  sequence number; producers and consumers CAS a shared ticket and then read
//  the cell's sequence to know whether the cell is theirs. No cell is ever
//  contended by two producers or two consumers at once, so the element itself
//  needs no extra synchronisation.
//
//  The waiting forms (emplace_wait, push_wait, pop_wait) are after Erik Rigtorp's MPMCQueue
//  (github.com/rigtorp/MPMCQueue, MIT): a ticket taken with fetch_add, then a wait on the ticket's cell, which under
//  contention measured 1.6 to 3.5 times the throughput of the CAS loop (benchmarks/queue_bench.cpp). So is
//  the rule that a constructor that can throw never runs after a ticket is taken.
//

#ifndef mpmc_queue_hpp
#define mpmc_queue_hpp

#include "../interfaces/bounded_queue.hpp"
#include "../utils/cpu_relax.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

namespace snicholls
{
    // Moveable bounded MPMC queue.
    //
    // Lock-free from any number of producers and consumers. Capacity is a
    // power of two (rounded up). push/try_pop are wait-free per attempt (a
    // bounded CAS retry only when another thread races the same ticket).
    //
    // Move and copy follow the library's quiescent contract in spirit -
    // contents and positions transfer, the source is left empty - but unlike
    // the SPSC ring there is no cheap per-side flag to probe here (a shared
    // in-flight counter would contend the very hot path the per-cell design
    // exists to keep clean). So the move is unchecked and is the caller's
    // contract: move only a quiescent queue. This is stated, not hidden.
    //
    // Exceptions. A ticket, once taken, must be published, or every thread after it waits for ever. So T must be
    // nothrow-move-constructible and nothrow-destructible (checked below). A construction that can throw (a copy
    // of a std::function, a std::string) runs into a temporary before the ticket is taken, and only the nothrow
    // move runs after it. A move assignment into the caller's object that can throw runs after the cell is
    // released. A throw therefore leaves the queue as it was.
    template <typename T>
    class mpmc_queue {
        static_assert(std::is_nothrow_move_constructible_v<T>,
                      "mpmc_queue<T>: T's move constructor must not throw (a taken ticket must be published)");
        static_assert(std::is_nothrow_destructible_v<T>, "mpmc_queue<T>: T's destructor must not throw");

        template <typename... Args>
        static constexpr bool nothrow_in_place = std::is_nothrow_constructible_v<T, Args&&...>;

        static constexpr std::size_t cache_line_size =
#if defined(__aarch64__) || defined(_M_ARM64)
            128;
#else
            64;
#endif

        struct cell {
            std::atomic<std::size_t> seq;
            alignas(alignof(T)) unsigned char storage[sizeof(T)];

            T* ptr() noexcept { return std::launder(reinterpret_cast<T*>(storage)); }
        };

        // Cold (constant after construction)
        std::unique_ptr<cell[]> buffer_;
        std::size_t mask_ = 0;

        // Producer and consumer tickets on their own cache lines
        alignas(cache_line_size) std::atomic<std::size_t> enqueue_pos_{0};
        alignas(cache_line_size) std::atomic<std::size_t> dequeue_pos_{0};

        static std::size_t round_up_pow2(std::size_t n) noexcept {
            std::size_t p = 1;
            while (p < n)
                p <<= 1;
            return p;
        }

        void init(std::size_t capacity) {
            const std::size_t c = round_up_pow2(capacity < 2 ? 2 : capacity);
            mask_ = c - 1;
            buffer_ = std::make_unique<cell[]>(c);
            for (std::size_t i = 0; i < c; ++i)
                buffer_[i].seq.store(i, std::memory_order_relaxed);
        }

    public:
        using value_type = T;

        explicit mpmc_queue(std::size_t capacity) { init(capacity); }

        mpmc_queue(const mpmc_queue&) = delete;
        mpmc_queue& operator=(const mpmc_queue&) = delete;

        mpmc_queue(mpmc_queue&& other) noexcept
            : buffer_(std::move(other.buffer_)), mask_(other.mask_) {
            enqueue_pos_.store(other.enqueue_pos_.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
            dequeue_pos_.store(other.dequeue_pos_.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
            other.mask_ = 0;                    // moved-from is empty; buffer_ is null
        }

        mpmc_queue& operator=(mpmc_queue&& other) noexcept {
            if (this != &other) {
                drain();
                buffer_ = std::move(other.buffer_);
                mask_ = other.mask_;
                enqueue_pos_.store(other.enqueue_pos_.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
                dequeue_pos_.store(other.dequeue_pos_.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
                other.mask_ = 0;
            }
            return *this;
        }

        ~mpmc_queue() { drain(); }

        // Construct an element in place. Returns false if the queue is full.
        template <typename... Args>
        bool emplace(Args&&... args) noexcept(nothrow_in_place<Args...>) {
            if constexpr (!nothrow_in_place<Args...>) {
                // Construct first: a throw here has taken nothing. Then the nothrow move goes in
                T value(std::forward<Args>(args)...);
                return emplace(std::move(value));
            } else {
                return emplace_claimed(std::forward<Args>(args)...);
            }
        }

        bool push(const T& v) noexcept(std::is_nothrow_copy_constructible_v<T>) { return emplace(v); }
        bool push(T&& v) noexcept { return emplace(std::move(v)); }

        // The standard's names (P0260; concepts/bounded_queue.hpp): try_ never waits. push and emplace above are
        // the same calls. A failed try_push(T&&) has not moved from its argument.
        template <typename... Args>
        bool try_emplace(Args&&... args) noexcept(nothrow_in_place<Args...>) {
            return emplace(std::forward<Args>(args)...);
        }
        bool try_push(const T& v) noexcept(std::is_nothrow_copy_constructible_v<T>) { return emplace(v); }
        bool try_push(T&& v) noexcept { return emplace(std::move(v)); }

        // Any number of producers and consumers at once
        static constexpr queue_roles roles() noexcept { return mpmc_roles; }

    private:
        // Claim a free cell and construct in it; only for a construction that cannot throw
        template <typename... Args>
        bool emplace_claimed(Args&&... args) noexcept {
            cell* c;
            std::size_t pos = enqueue_pos_.load(std::memory_order_relaxed);
            for (;;) {
                c = &buffer_[pos & mask_];
                const std::size_t seq = c->seq.load(std::memory_order_acquire);
                const std::intptr_t dif =
                    static_cast<std::intptr_t>(seq) - static_cast<std::intptr_t>(pos);
                if (dif == 0) {
                    // Cell is free and ours to claim
                    if (enqueue_pos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
                        break;
                } else if (dif < 0) {
                    return false;               // producer has lapped the consumer: full
                } else {
                    pos = enqueue_pos_.load(std::memory_order_relaxed);
                }
            }
            ::new (c->storage) T(std::forward<Args>(args)...);
            // Release: publishes the constructed element to the consumer that
            // will read this cell's sequence with acquire
            c->seq.store(pos + 1, std::memory_order_release);
            return true;
        }

        // The element at a ticket whose cell is full, moved out, and the cell freed for the producer a lap ahead
        T take(cell* c, std::size_t pos) noexcept {
            T* p = c->ptr();
            T out(std::move(*p));
            p->~T();
            // Release: frees the cell for a producer one lap ahead
            c->seq.store(pos + mask_ + 1, std::memory_order_release);
            return out;
        }

        // Into the caller's object: a nothrow move assignment in place; one that can throw runs after the cell is
        // freed, so a throw loses only that element and never stalls the queue
        void take_into(cell* c, std::size_t pos, T& out) noexcept(std::is_nothrow_move_assignable_v<T>) {
            if constexpr (std::is_nothrow_move_assignable_v<T>) {
                T* p = c->ptr();
                out = std::move(*p);
                p->~T();
                c->seq.store(pos + mask_ + 1, std::memory_order_release);
            } else {
                out = take(c, pos);
            }
        }

    public:

        // ------------------------------------------------- waiting forms (after Rigtorp's MPMCQueue)
        //
        // Take a ticket with fetch_add, which never fails, then wait for the ticket's cell: its sequence says
        // when the consumer one lap behind has emptied it (emplace_wait), or when the producer has filled it
        // (pop_wait). Under contention this does one atomic RMW on the shared ticket instead of a CAS loop that
        // every rival's success makes retry.
        //
        // Not lock-free: a thread that takes a ticket and is then descheduled holds up whoever takes the
        // ticket one lap later. They wait without bound (a full queue for emplace_wait, an empty one for
        // pop_wait), spinning with a pause and yielding every 1024 spins (utils::spin_pause), so waiters that
        // outnumber the cores do not convoy; do not destroy or move the queue while any thread is inside one.
        // Mixed freely with the try forms: a try form never takes a ticket it cannot use at once. While
        // pop_wait callers outnumber what is queued, size() reads 0; while emplace_wait callers wait on a
        // full queue, it can read more than capacity().
        template <typename... Args>
        void emplace_wait(Args&&... args) noexcept(nothrow_in_place<Args...>) {
            if constexpr (!nothrow_in_place<Args...>) {
                T value(std::forward<Args>(args)...);   // before the ticket: a throw takes nothing
                emplace_wait(std::move(value));
            } else {
                const std::size_t pos = enqueue_pos_.fetch_add(1, std::memory_order_relaxed);
                cell* c = &buffer_[pos & mask_];
                // Acquire: pairs with the release that emptied this cell a lap ago
                utils::spin_pause pause;
                while (c->seq.load(std::memory_order_acquire) != pos)
                    pause();
                ::new (c->storage) T(std::forward<Args>(args)...);
                c->seq.store(pos + 1, std::memory_order_release);
            }
        }

        void push_wait(const T& v) noexcept(std::is_nothrow_copy_constructible_v<T>) { emplace_wait(v); }
        void push_wait(T&& v) noexcept { emplace_wait(std::move(v)); }

        // Move the element at the caller's ticket into out, waiting until it has been pushed
        void pop_wait(T& out) noexcept(std::is_nothrow_move_assignable_v<T>) {
            const std::size_t pos = dequeue_pos_.fetch_add(1, std::memory_order_relaxed);
            cell* c = &buffer_[pos & mask_];
            // Acquire: pairs with the producer's release that published the element
            utils::spin_pause pause;
            while (c->seq.load(std::memory_order_acquire) != pos + 1)
                pause();
            take_into(c, pos, out);
        }

        T pop_wait() noexcept {
            const std::size_t pos = dequeue_pos_.fetch_add(1, std::memory_order_relaxed);
            cell* c = &buffer_[pos & mask_];
            utils::spin_pause pause;
            while (c->seq.load(std::memory_order_acquire) != pos + 1)
                pause();
            return take(c, pos);
        }

        // Move the front element into out. Returns false if the queue is empty.
        bool try_pop(T& out) noexcept(std::is_nothrow_move_assignable_v<T>) {
            cell* c;
            std::size_t pos = dequeue_pos_.load(std::memory_order_relaxed);
            for (;;) {
                c = &buffer_[pos & mask_];
                const std::size_t seq = c->seq.load(std::memory_order_acquire);
                const std::intptr_t dif =
                    static_cast<std::intptr_t>(seq) - static_cast<std::intptr_t>(pos + 1);
                if (dif == 0) {
                    if (dequeue_pos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
                        break;
                } else if (dif < 0) {
                    return false;               // consumer has caught the producer: empty
                } else {
                    pos = dequeue_pos_.load(std::memory_order_relaxed);
                }
            }
            take_into(c, pos, out);
            return true;
        }

        std::optional<T> try_pop() noexcept {
            cell* c;
            std::size_t pos = dequeue_pos_.load(std::memory_order_relaxed);
            for (;;) {
                c = &buffer_[pos & mask_];
                const std::size_t seq = c->seq.load(std::memory_order_acquire);
                const std::intptr_t dif =
                    static_cast<std::intptr_t>(seq) - static_cast<std::intptr_t>(pos + 1);
                if (dif == 0) {
                    if (dequeue_pos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
                        break;
                } else if (dif < 0) {
                    return std::nullopt;
                } else {
                    pos = dequeue_pos_.load(std::memory_order_relaxed);
                }
            }
            T* p = c->ptr();
            std::optional<T> out(std::move(*p));   // one move, straight into the result
            p->~T();
            c->seq.store(pos + mask_ + 1, std::memory_order_release);
            return out;
        }

        // Approximate snapshots - the true value may shift under concurrency
        std::size_t capacity() const noexcept { return mask_ + 1; }

        std::size_t size() const noexcept {
            const std::size_t e = enqueue_pos_.load(std::memory_order_acquire);
            const std::size_t d = dequeue_pos_.load(std::memory_order_acquire);
            return e > d ? e - d : 0;
        }

        bool empty() const noexcept { return size() == 0; }

    private:
        void drain() noexcept {
            if (!buffer_)
                return;
            while (try_pop().has_value()) {      // destroys each remaining element
            }
        }
    };

} // namespace snicholls

#endif /* mpmc_queue_hpp */
