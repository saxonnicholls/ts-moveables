//
//  hazard_pointer.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - hazard pointers: safe memory reclamation for
//  lock-free structures.
//
//  After: Maged Michael, "Hazard Pointers: Safe Memory Reclamation for
//  Lock-Free Objects" (IEEE TPDS, 2004), C++26's <hazard_pointer> (P2530), and
//  the asymmetric barrier of Folly's hazptr. A reader publishes the node it is
//  about to use in a hazard slot; a node that has been unlinked is retired, and
//  is reclaimed only once no slot holds it.
//
//  1. The standard's interface, as it is in C++26, for code written to it (namespace snicholls for std):
//
//      struct node : snicholls::hazard_pointer_obj_base<node> { int value; };
//      std::atomic<node*> head;
//
//      snicholls::hazard_pointer h = snicholls::make_hazard_pointer();
//      node* n = h.protect(head);                  // safe to read until h is reset or destroyed
//      ...
//      old->retire();                              // deleted when no hazard pointer holds it
//
//     hazard_pointer_obj_base<T, D>, hazard_pointer (empty when default-constructed, move-only, protect,
//     try_protect, reset_protection, swap) and make_hazard_pointer are the standard's, member for member.
//
//  2. More than the standard has: domains that are values, typed, and say how they reclaim.
//
//      struct node : snicholls::hazard_link<node> { std::atomic<node*> next; int value; };
//      snicholls::hazard_domain<node> domain;              // a member of your structure
//
//      auto& me = domain.local();                          // this thread's slots, by index
//      node* n = me.protect(0, head);
//      ...
//      me.clear(0);
//      me.retire(unlinked);
//
//    hazard_domain<T, Slots, Reclaim, Reclamation>         a value, and moveable. The engine is heap-stable, so a
//                                                          class that holds one keeps the rule of zero. Destroying
//                                                          it reclaims every node retired to it. A move
//                                                          takes the engine, with its retired nodes and its
//                                                          handles still valid, and leaves the source a fresh,
//                                                          empty domain (one allocation). Not copyable.
//    static_hazard_domain<T, Slots, Reclaim, Reclamation>  the pinned form: one domain per node type for the life
//                                                          of the process (the standard's default domain is one
//                                                          of these). Nothing to hold or move; retired nodes may
//                                                          outlive the structure they came from, so Reclaim
//                                                          cannot refer to it.
//
//    T          the node, derived from hazard_link<T>: the retired list's link, so retiring allocates nothing.
//               The link is a field of its own on purpose: a reader that still holds a retired node reads its
//               other fields.
//    Slots      slots per thread for local(): what one operation of the structure protects at once (a stack 1, a
//               queue 2, an ordered list 3).
//    Reclaim    what reclaiming a node means, called directly: hazard_delete, or hazard_recycle for a per-thread
//               free list with a shared depot behind it (node_cache).
//    Reclamation  when and where: concepts/hazard_reclamation.hpp. scan_on_retire (the default), scan_every<N>,
//               hand_over_batches<N> with a hazard_reclaimer (a dedicated thread, so workers never scan), or
//               any_hazard_reclamation to choose at run time (interfaces/hazard_reclamation.hpp).
//
//  Two ways to hold a slot, on either kind of domain:
//
//    domain.local().protect(i, src)    the calling thread's own block of Slots slots, by index: no acquisition at
//                                      all. For a structure that owns its domain and knows it needs slots 0 and 1.
//                                      A thread's block is its own; the reference does not leave the thread.
//    basic_hazard_pointer<Domain>      a handle that owns one slot of the domain outright (hazard_pointer is this,
//                                      on the standard's domain). Moveable, rule-of-zero (a unique_ptr inside),
//                                      and free of any thread: it can be made on one thread, moved to, used on and
//                                      destroyed on another, and protect is the same single store wherever it
//                                      runs. Making and destroying one touch only the calling thread's cache of
//                                      free slots. hazard_guard<Domain> is the same, immovable, for a scope.
//
//  What it costs, and why it is built this way:
//
//    - The reader's barrier. Publishing a slot must be ordered before re-reading the source, a store-load barrier
//      on every protect. Where the operating system can impose that barrier on all threads from outside
//      (membarrier(2) PRIVATE_EXPEDITED on Linux 4.14+, FlushProcessWriteBuffers on Windows) the reader does a
//      plain store, and the reclaimer pays, once per scan. macOS and the BSDs have no such call: there the
//      reader's store and re-read are seq_cst. Which it is, is fixed when the library is compiled wherever the
//      platform allows, so the reader does not ask (hazard_barrier.hpp); hazard_asymmetric() says which. If the
//      barrier call fails, the scan is skipped: nothing is reclaimed and nothing is unsafe.
//    - No slot search. A thread's block is taken once per domain and found again through thread_local storage;
//      a thread that exits clears it, hands its unreclaimed nodes to the domain and leaves the block for the next
//      thread. Blocks are cache-line aligned, so two threads' slots never share a line.
//      A scan that makes that call interrupts every core, so scan_on_retire scans sixteen times less often
//      where the barrier is asymmetric (every 1,024 retires, not every 64).
//    - The scan copies the slots that hold something to a scratch buffer (on the stack up to 64, the thread's own
//      beyond). Up to 32 it tests each retired node against them in one pass; beyond, it sorts and
//      binary-searches.
//
//  Contract. A node is retired once, after it is unreachable from the structure, and the write that unlinks it is
//  seq_cst (the default of compare_exchange and store). A domain is destroyed, moved or assigned only when no
//  thread is inside an operation on it, and outlives its handles. A Reclaim may retire, to this domain too: what
//  it retires waits for the next scan. local() is not for the destructor of a thread_local object (a handle is).
//
//  C++17, standard library only (plus the one system call above).
//

#ifndef ts_moveables_hazard_pointer_hpp
#define ts_moveables_hazard_pointer_hpp

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "../concepts/hazard_reclamation.hpp"
#include "hazard_barrier.hpp"

namespace snicholls
{
    namespace hazard_detail
    {
        inline constexpr std::size_t cache_line_size =
#if defined(__aarch64__) || defined(_M_ARM64)
            128;
#else
            64;
#endif
    } // namespace hazard_detail

    // The base of anything a domain retires: the link of the retired list, so retiring allocates nothing
    template <typename T>
    struct hazard_link {
        T* hazard_next = nullptr;
    };

    // Reclaim with delete
    struct hazard_delete {
        template <typename T>
        void operator()(T* p) const noexcept { delete p; }
    };

    // Free blocks the size of one T, so a structure's nodes are reused and seldom reach operator new. Each thread
    // keeps up to two batches of 128 to itself, touched with no synchronisation. A thread that only frees (a
    // consumer) passes full batches to a depot shared by all threads, and one that only allocates (a producer)
    // takes them from it: one mutex acquisition per 128 nodes on either side. The depot holds up to 256 batches
    // per T and is never returned to the system; a thread's own blocks are freed when it exits. Under
    // AddressSanitizer and ThreadSanitizer nothing is cached, so a node that is used after it was reclaimed is
    // still caught.
    template <typename T>
    class node_cache {
        struct block {
            block* next;
        };
        struct state {
            block* head;
            std::size_t count;
            bool dead;
        };
        static state& local() noexcept
        {
            static thread_local state s{nullptr, 0, false};   // trivially destructible: usable during thread exit
            return s;
        }
        static void release(void* p) noexcept { ::operator delete(p, std::align_val_t(alignof(T))); }
        static void release_chain(block* b) noexcept
        {
            while (b != nullptr) {
                block* next = b->next;
                release(b);
                b = next;
            }
        }
        struct reaper {
            ~reaper()
            {
                state& s = local();
                s.dead = true;
                release_chain(s.head);
                s.head = nullptr;
                s.count = 0;
            }
        };
        struct shared_depot {
            std::mutex mutex;
            std::vector<block*> batches;                    // each a chain of exactly `batch` blocks
        };
        // Never destroyed: threads may still be freeing nodes after main returns
        static shared_depot& depot()
        {
            static shared_depot* d = new shared_depot();
            return *d;
        }

    public:
        static constexpr std::size_t batch = 128;
        static constexpr std::size_t depot_batches = 256;
        static constexpr std::size_t capacity =
#if defined(TS_MOVEABLES_HAZARD_SANITIZED)
            0;
#else
            2 * batch;
#endif

        static void* get()
        {
            static_assert(sizeof(T) >= sizeof(block), "node_cache: T is smaller than a pointer");
            state& s = local();
            if (s.head == nullptr && capacity != 0 && !s.dead) {
                shared_depot& d = depot();
                std::lock_guard<std::mutex> lock(d.mutex);
                if (!d.batches.empty()) {
                    s.head = d.batches.back();
                    d.batches.pop_back();
                    s.count = batch;
                    static thread_local reaper r;
                    (void)r;
                }
            }
            if (s.head != nullptr) {
                block* b = s.head;
                s.head = b->next;
                --s.count;
                return b;
            }
            return ::operator new(sizeof(T), std::align_val_t(alignof(T)));
        }

        static void put(void* p) noexcept
        {
            state& s = local();
            if (s.dead || capacity == 0) {
                release(p);
                return;
            }
            static thread_local reaper r;
            (void)r;
            block* b = ::new (p) block{s.head};
            s.head = b;
            if (++s.count < capacity)
                return;
            // Two batches here: the older one goes to the depot, or back to the system when the depot is full
            block* last = s.head;
            for (std::size_t i = 1; i < batch; ++i)
                last = last->next;
            block* older = last->next;
            last->next = nullptr;
            s.count = batch;
            try {
                shared_depot& d = depot();
                std::lock_guard<std::mutex> lock(d.mutex);
                if (d.batches.size() < depot_batches) {
                    d.batches.push_back(older);
                    older = nullptr;
                }
            } catch (...) {
            }
            release_chain(older);
        }

        template <typename... Args>
        static T* make(Args&&... args)
        {
            void* p = get();
            try {
                return ::new (p) T(std::forward<Args>(args)...);
            } catch (...) {
                put(p);
                throw;
            }
        }

        static void destroy(T* p) noexcept
        {
            p->~T();
            put(p);
        }
    };

    // Reclaim into the calling thread's node_cache; allocate with node_cache<T>::make
    struct hazard_recycle {
        template <typename T>
        void operator()(T* p) const noexcept { node_cache<T>::destroy(p); }
    };

    namespace hazard_detail
    {
        // The engine behind both domains: the slots, the nodes handed over by threads, and the scan. Never moved.
        template <typename T, std::size_t Slots, typename Reclaim, typename Reclamation>
        class engine : public std::enable_shared_from_this<engine<T, Slots, Reclaim, Reclamation>> {
            static_assert(Slots >= 1, "hazard domain: at least one slot per thread");
            static_assert(is_hazard_reclamation_like_v<Reclamation>,
                          "hazard domain: Reclamation needs "
                          "hazard_reclaim_action on_retire(std::size_t, std::size_t) const noexcept");

            using slot_type = std::atomic<T*>;

            // Slots for handles, eight to a cache line or two, never freed while the engine lives
            static constexpr std::size_t loose_per_block = 8;
            struct loose_block {
                alignas(cache_line_size) slot_type slot[loose_per_block];
                loose_block* next = nullptr;
            };

        public:
            static void publish(slot_type& slot, T* p, bool asymmetric) noexcept
            {
                if (asymmetric) {
                    slot.store(p, std::memory_order_relaxed);
                    std::atomic_signal_fence(std::memory_order_seq_cst);   // the compiler may not reorder
                } else {
                    slot.store(p, std::memory_order_seq_cst);
                }
            }
            static std::memory_order reread(bool asymmetric) noexcept
            {
                return asymmetric ? std::memory_order_acquire : std::memory_order_seq_cst;
            }

            // One thread's view of the domain: its block of slots, its retired nodes, its cache of free handle
            // slots. Only its thread calls it.
            class thread_slots {
                friend class engine;

                alignas(cache_line_size) slot_type slot_[Slots];
                // The owner's own state, off the lines other threads' scans read
                alignas(cache_line_size) engine* home_;
                thread_slots* next_ = nullptr;
                T* retired_ = nullptr;
                T* retired_tail_ = nullptr;
                std::size_t retired_count_ = 0;
                bool scanning_ = false;
                std::vector<slot_type*> spare_;
                std::unique_ptr<std::uintptr_t[]> scratch_;
                std::size_t scratch_capacity_ = 0;
                std::atomic<bool> active_{true};
                const bool asymmetric_;

                // A constant where the platform fixes the barrier (hazard_barrier.hpp): then the reader's path
                // has no test in it
                bool asymmetric() const noexcept
                {
#if defined(TS_MOVEABLES_HAZARD_ASYMMETRIC)
                    return TS_MOVEABLES_HAZARD_ASYMMETRIC != 0;
#else
                    return asymmetric_;
#endif
                }

                explicit thread_slots(engine* home) noexcept : home_(home), asymmetric_(hazard_asymmetric())
                {
                    for (auto& s : slot_)
                        s.store(nullptr, std::memory_order_relaxed);
                }

            public:
                thread_slots(const thread_slots&) = delete;
                thread_slots& operator=(const thread_slots&) = delete;

                // Publishes p in slot i. The caller then confirms p is still reachable before using it; protect
                // does both. For sources protect cannot read (a marked pointer, a field of a protected node).
                void set(std::size_t i, T* p) noexcept { publish(slot_[i], p, asymmetric()); }

                // The value of src, safe to dereference until slot i is cleared or set again
                T* protect(std::size_t i, const std::atomic<T*>& src) noexcept
                {
                    T* p = src.load(std::memory_order_acquire);
                    for (;;) {
                        set(i, p);
                        T* again = src.load(reread(asymmetric()));
                        if (again == p)
                            return p;
                        p = again;
                    }
                }

                // One attempt: true when p was still the value of src once published; otherwise p is the new
                // value and nothing is protected
                bool try_protect(std::size_t i, T*& p, const std::atomic<T*>& src) noexcept
                {
                    set(i, p);
                    T* again = src.load(reread(asymmetric()));
                    if (again == p)
                        return true;
                    clear(i);
                    p = again;
                    return false;
                }

                void clear(std::size_t i) noexcept { slot_[i].store(nullptr, std::memory_order_release); }

                // p is unlinked: reclaim it once no slot holds it. When, and on which thread, is the domain's
                // Reclamation's answer.
                void retire(T* p) noexcept
                {
                    push(p);
                    if (scanning_)
                        return;                     // retired by a Reclaim, mid-scan: it waits for the next one
                    switch (home_->reclamation_.on_retire(retired_count_, home_->slots())) {
                    case hazard_reclaim_action::scan:
                        home_->scan(*this);
                        break;
                    case hazard_reclaim_action::hand_over:
                        home_->hand_over(*this);
                        break;
                    case hazard_reclaim_action::wait:
                        break;
                    }
                }

                // Scans now: reclaims every node no slot holds, this thread's and those handed to the domain.
                // Returns how many are still waiting on this thread.
                std::size_t collect() noexcept
                {
                    home_->scan(*this);
                    return retired_count_;
                }

                std::size_t retired() const noexcept { return retired_count_; }

            private:
                void push(T* p) noexcept
                {
                    static_cast<hazard_link<T>*>(p)->hazard_next = retired_;
                    if (retired_ == nullptr)
                        retired_tail_ = p;
                    retired_ = p;
                    ++retired_count_;
                }
                T* detach() noexcept
                {
                    T* list = retired_;
                    retired_ = nullptr;
                    retired_tail_ = nullptr;
                    retired_count_ = 0;
                    return list;
                }

            public:

                // For the handles: a slot nobody holds, and its return (on whichever thread lets go of it)
                slot_type* take_slot()
                {
                    if (spare_.empty())
                        home_->refill(*this);
                    slot_type* s = spare_.back();
                    spare_.pop_back();
                    return s;
                }
                void give_slot(slot_type* s) noexcept
                {
                    s->store(nullptr, std::memory_order_release);
                    try {
                        spare_.push_back(s);
                        if (spare_.size() > 4 * loose_per_block)
                            home_->take_back(*this, 2 * loose_per_block);
                    } catch (...) {
                        // out of memory: the slot stays in the domain, empty and unused
                    }
                }
            };

            explicit engine(Reclaim reclaim = Reclaim(), Reclamation reclamation = Reclamation())
                : reclaim_(std::move(reclaim)), reclamation_(std::move(reclamation))
            {
            }
            engine(const engine&) = delete;
            engine& operator=(const engine&) = delete;

            ~engine()
            {
                close();
                for (thread_slots* r = blocks_.load(std::memory_order_acquire); r != nullptr;) {
                    thread_slots* next = r->next_;
                    delete r;
                    r = next;
                }
                for (loose_block* b = loose_.load(std::memory_order_acquire); b != nullptr;) {
                    loose_block* next = b->next;
                    delete b;
                    b = next;
                }
            }

            // The calling thread's view of this engine: found through thread_local storage, joined on first use.
            // The cache is four-way, so a thread working on several domains at once (popping from one structure
            // and pushing to another) finds each without a search.
            thread_slots& local()
            {
                last_used& way = cache().way[way_of(this)];
                if (way.key == this)
                    return *way.slots;
                return find_or_join();
            }

            // False once the calling thread's hold on its domains has been torn down (during thread exit)
            static bool thread_alive() noexcept { return !cache().gone; }

            // A handle's slot, from a thread that can no longer cache it
            void return_slot(slot_type* s) noexcept
            {
                try {
                    std::lock_guard<std::mutex> lock(spare_mutex_);
                    spare_.push_back(s);
                } catch (...) {
                    // out of memory: the slot stays in the domain, empty and unused
                }
            }

            // Whether any thread has handed nodes over that no scan has adopted yet
            bool pending() const noexcept { return handed_.load(std::memory_order_relaxed) != nullptr; }

            // The owner is gone and nobody is inside an operation: reclaim everything
            void close() noexcept
            {
                closed_.store(true, std::memory_order_release);
                for (thread_slots* r = blocks_.load(std::memory_order_acquire); r != nullptr; r = r->next_)
                    reclaim_chain(r->detach());
                reclaim_chain(handed_.exchange(nullptr, std::memory_order_acq_rel));
            }

            bool asymmetric() const noexcept
            {
#if defined(TS_MOVEABLES_HAZARD_ASYMMETRIC)
                return TS_MOVEABLES_HAZARD_ASYMMETRIC != 0;
#else
                return asymmetric_;
#endif
            }
            std::size_t threads() const noexcept { return block_count_.load(std::memory_order_relaxed); }
            std::size_t slots() const noexcept { return slot_count_.load(std::memory_order_relaxed); }
            const Reclaim& reclaim() const noexcept { return reclaim_; }
            const Reclamation& reclamation() const noexcept { return reclamation_; }

        private:
            std::atomic<thread_slots*> blocks_{nullptr};
            std::atomic<loose_block*> loose_{nullptr};
            std::atomic<std::size_t> block_count_{0};
            std::atomic<std::size_t> slot_count_{0};
            std::atomic<T*> handed_{nullptr};
            std::atomic<bool> closed_{false};
            const bool asymmetric_ = hazard_asymmetric();
            Reclaim reclaim_;
            Reclamation reclamation_;
            std::mutex spare_mutex_;                // handle slots no thread is caching: cold, so a mutex
            std::vector<slot_type*> spare_;

            // The calling thread's engines of this type. A shared engine is kept alive by each thread that joined
            // it, so a thread that exits after the domain was destroyed finds the engine still there.
            struct last_used {
                engine* key;
                thread_slots* slots;
            };
            struct thread_cache {
                last_used way[4];
                bool gone;
            };
            static thread_cache& cache() noexcept
            {
                static thread_local thread_cache c{};       // trivially destructible: readable during thread exit
                return c;
            }
            static std::size_t way_of(const engine* e) noexcept
            {
                const auto a = reinterpret_cast<std::uintptr_t>(e);
                return ((a >> 8) ^ (a >> 13)) & 3;
            }
            struct entry {
                engine* key;
                thread_slots* slots;
                std::shared_ptr<engine> keep;
            };
            struct table {
                std::vector<entry> all;
                ~table()
                {
                    for (auto& e : all)
                        e.key->release(e.slots);
                    cache() = thread_cache{};
                    cache().gone = true;
                }
            };

            thread_slots& find_or_join()
            {
                static thread_local table t;
                // Leave the domains that have been destroyed, so a thread that outlives many does not keep them
                for (std::size_t i = 0; i < t.all.size();) {
                    if (t.all[i].keep != nullptr && t.all[i].keep->closed_.load(std::memory_order_acquire)) {
                        t.all[i].key->release(t.all[i].slots);
                        t.all[i] = std::move(t.all.back());
                        t.all.pop_back();
                        cache() = thread_cache{};           // an address may be reused once its engine is let go
                    } else {
                        ++i;
                    }
                }
                last_used& way = cache().way[way_of(this)];
                for (auto& e : t.all)
                    if (e.key == this) {
                        way = last_used{e.key, e.slots};
                        return *e.slots;
                    }
                t.all.reserve(t.all.size() + 1);
                thread_slots* slots = acquire();
                t.all.push_back(entry{this, slots, this->weak_from_this().lock()});
                way = last_used{this, slots};
                return *slots;
            }

            // A block for the calling thread: one a thread left behind, or a new one
            thread_slots* acquire()
            {
                for (thread_slots* r = blocks_.load(std::memory_order_acquire); r != nullptr; r = r->next_) {
                    bool free = false;
                    if (!r->active_.load(std::memory_order_relaxed) && r->active_.compare_exchange_strong(free, true))
                        return r;
                }
                auto* r = new thread_slots(this);
                r->next_ = blocks_.load(std::memory_order_relaxed);
                while (!blocks_.compare_exchange_weak(r->next_, r)) {
                }
                block_count_.fetch_add(1, std::memory_order_relaxed);
                slot_count_.fetch_add(Slots, std::memory_order_relaxed);
                return r;
            }

            // The thread is leaving: nothing protected, its nodes and spare slots to the domain, its block to the
            // next thread
            void release(thread_slots* r) noexcept
            {
                for (std::size_t i = 0; i < Slots; ++i)
                    r->clear(i);
                hand_over(*r);
                take_back(*r, r->spare_.size());
                r->active_.store(false, std::memory_order_release);
            }

            void refill(thread_slots& me)
            {
                me.spare_.reserve(loose_per_block);
                std::lock_guard<std::mutex> lock(spare_mutex_);
                if (!spare_.empty()) {
                    for (std::size_t i = 0; i < loose_per_block && !spare_.empty(); ++i) {
                        me.spare_.push_back(spare_.back());
                        spare_.pop_back();
                    }
                    return;
                }
                auto* b = new loose_block;
                for (auto& s : b->slot)
                    s.store(nullptr, std::memory_order_relaxed);
                b->next = loose_.load(std::memory_order_relaxed);
                while (!loose_.compare_exchange_weak(b->next, b)) {
                }
                slot_count_.fetch_add(loose_per_block, std::memory_order_relaxed);
                for (auto& s : b->slot)
                    me.spare_.push_back(&s);
            }

            void take_back(thread_slots& from, std::size_t n) noexcept
            {
                try {
                    std::lock_guard<std::mutex> lock(spare_mutex_);
                    for (; n > 0 && !from.spare_.empty(); --n) {
                        spare_.push_back(from.spare_.back());
                        from.spare_.pop_back();
                    }
                } catch (...) {
                    from.spare_.clear();            // out of memory: those slots stay in the domain, unused
                }
            }

            static T*& link(T* p) noexcept { return static_cast<hazard_link<T>*>(p)->hazard_next; }

            void reclaim_chain(T* p) noexcept
            {
                while (p != nullptr) {
                    T* next = link(p);
                    reclaim_(p);
                    p = next;
                }
            }

            // r's retired nodes to the domain's list, in one compare-and-swap and without walking them
            void hand_over(thread_slots& r) noexcept
            {
                T* first = r.retired_;
                if (first == nullptr)
                    return;
                T* last_node = r.retired_tail_;
                r.detach();
                T* head = handed_.load(std::memory_order_relaxed);
                do {
                    link(last_node) = head;
                } while (!handed_.compare_exchange_weak(head, first, std::memory_order_release,
                                                        std::memory_order_relaxed));
            }

            void scan(thread_slots& me) noexcept
            {
                if (me.scanning_)
                    return;                                     // called from a Reclaim, mid-scan
                // Adopt what was handed over (a load first: an idle domain's line is not written). Everything on
                // me's list from here on was unlinked before the barrier.
                if (handed_.load(std::memory_order_relaxed) != nullptr)
                    for (T* p = handed_.exchange(nullptr, std::memory_order_acq_rel); p != nullptr;) {
                        T* next = link(p);
                        me.push(p);
                        p = next;
                    }
                if (me.retired_ == nullptr)
                    return;
                if (asymmetric() && !heavy_barrier())
                    return;                                     // no barrier, no proof: keep everything

                // The slots that hold something, as integers: a slot may still hold the address of a node
                // reclaimed long ago, and only its value is wanted
                std::uintptr_t on_stack[64];
                std::uintptr_t* held = on_stack;
                std::size_t room = 64;
                const std::size_t need = slot_count_.load(std::memory_order_acquire);
                if (need > room) {
                    if (me.scratch_capacity_ < need) {
                        auto* grown = new (std::nothrow) std::uintptr_t[need * 2];
                        if (grown == nullptr)
                            return;
                        me.scratch_.reset(grown);
                        me.scratch_capacity_ = need * 2;
                    }
                    held = me.scratch_.get();
                    room = me.scratch_capacity_;
                }
                std::size_t n = 0;
                const auto hold = [&](slot_type& s) {
                    if (T* p = s.load(std::memory_order_seq_cst)) {
                        if (n == room)
                            return false;                       // more slots appeared mid-scan: next time
                        held[n++] = reinterpret_cast<std::uintptr_t>(p);
                    }
                    return true;
                };
                for (thread_slots* r = blocks_.load(std::memory_order_seq_cst); r != nullptr; r = r->next_)
                    for (auto& s : r->slot_)
                        if (!hold(s))
                            return;
                for (loose_block* b = loose_.load(std::memory_order_seq_cst); b != nullptr; b = b->next)
                    for (auto& s : b->slot)
                        if (!hold(s))
                            return;
                // Few slots are held at any moment: up to 32, a pass over them beats sorting and searching
                const bool sorted = n > 32;
                if (sorted)
                    std::sort(held, held + n);
                const auto is_held = [&](std::uintptr_t a) noexcept {
                    if (sorted)
                        return std::binary_search(held, held + n, a);
                    bool found = false;
                    for (std::size_t i = 0; i < n; ++i)
                        found |= held[i] == a;
                    return found;
                };

                // The list is detached while it is walked, so a Reclaim may itself retire to this domain: those
                // nodes join me's list and wait for the next scan
                me.scanning_ = true;
                for (T* p = me.detach(); p != nullptr;) {
                    T* next = link(p);
                    if (is_held(reinterpret_cast<std::uintptr_t>(p)))
                        me.push(p);
                    else
                        reclaim_(p);
                    p = next;
                }
                me.scanning_ = false;
            }
        };

        // A moveable domain's hold on its engine. The special members of hazard_domain live here, once. A move
        // takes the engine with everything in it (slots, retired nodes; handles made from it stay valid) and
        // leaves the source a fresh, empty one with the same Reclaim and Reclamation, so the source is still a
        // working domain. Destruction reclaims what was retired. Not copyable: two owners of one engine would
        // each reclaim it.
        template <typename Engine, typename Reclaim, typename Reclamation>
        struct engine_owner {
            std::shared_ptr<Engine> engine;

            engine_owner() : engine(std::make_shared<Engine>()) {}
            engine_owner(Reclaim reclaim, Reclamation reclamation)
                : engine(std::make_shared<Engine>(std::move(reclaim), std::move(reclamation)))
            {
            }
            engine_owner(engine_owner&& other)
                : engine(std::make_shared<Engine>(other.engine->reclaim(), other.engine->reclamation()))
            {
                engine.swap(other.engine);
            }
            engine_owner& operator=(engine_owner&& other)
            {
                if (this != &other) {
                    engine_owner taken(std::move(other));       // other is left fresh
                    engine.swap(taken.engine);                  // and what this held is reclaimed with `taken`
                }
                return *this;
            }
            ~engine_owner() { engine->close(); }
        };
    } // namespace hazard_detail

    // The moveable domain: a value that owns its engine. See the top of the file.
    template <typename T, std::size_t Slots = 2, typename Reclaim = hazard_delete,
              typename Reclamation = scan_on_retire>
    class hazard_domain {
    public:
        using value_type = T;
        using engine_type = hazard_detail::engine<T, Slots, Reclaim, Reclamation>;
        using thread_type = typename engine_type::thread_slots;
        static constexpr std::size_t slots = Slots;

        hazard_domain() = default;
        explicit hazard_domain(Reclaim reclaim, Reclamation reclamation = Reclamation())
            : owner_(std::move(reclaim), std::move(reclamation))
        {
        }

        // The calling thread's slots in this domain. Keep the reference across a hot loop; it stays on its thread.
        thread_type& local() const { return owner_.engine->local(); }

        void retire(T* p) const { local().retire(p); }
        std::size_t collect() const { return local().collect(); }

        // How many threads were ever inside at once (blocks of slots that exist)
        std::size_t threads() const noexcept { return owner_.engine->threads(); }

        engine_type& engine() const noexcept { return *owner_.engine; }

    private:
        hazard_detail::engine_owner<engine_type, Reclaim, Reclamation> owner_;
    };

    // The pinned domain: one per node type (and Tag) for the life of the process. See the top of the file.
    template <typename T, std::size_t Slots = 2, typename Reclaim = hazard_delete,
              typename Reclamation = scan_on_retire, typename Tag = void>
    class static_hazard_domain {
    public:
        using value_type = T;
        using engine_type = hazard_detail::engine<T, Slots, Reclaim, Reclamation>;
        using thread_type = typename engine_type::thread_slots;
        static constexpr std::size_t slots = Slots;

        // Never destroyed: a thread may still be running, and retiring, after main returns
        static engine_type& engine()
        {
            static engine_type* e = new engine_type();
            return *e;
        }

        static thread_type& local() { return engine().local(); }
        static void retire(T* p) { local().retire(p); }
        static std::size_t collect() { return local().collect(); }
        static std::size_t threads() { return engine().threads(); }
    };

    // The handle: one slot of a domain, owned until destroyed, on whichever thread holds the handle at the time.
    // Empty when default-constructed or moved from. No special members: the slot is a unique_ptr whose deleter
    // gives it back. The members are C++26 std::hazard_pointer's.
    template <typename Domain>
    class basic_hazard_pointer {
        using T = typename Domain::value_type;
        using engine_type = typename Domain::engine_type;

        struct give_back {
            engine_type* home = nullptr;
            void operator()(std::atomic<T*>* slot) const noexcept
            {
                slot->store(nullptr, std::memory_order_release);        // the protection ends here, whatever follows
                // To this thread's cache of free slots; or, from a thread whose cache is already torn down (a
                // handle destroyed late in thread exit) or cannot be made, straight to the domain
                if (engine_type::thread_alive()) {
                    try {
                        home->local().give_slot(slot);
                        return;
                    } catch (...) {
                    }
                }
                home->return_slot(slot);
            }
        };
        std::unique_ptr<std::atomic<T*>, give_back> slot_;

        bool asymmetric() const noexcept { return slot_.get_deleter().home->asymmetric(); }

    public:
        using domain_type = Domain;

        basic_hazard_pointer() noexcept = default;
        explicit basic_hazard_pointer(const Domain& domain)
            : slot_(domain.engine().local().take_slot(), give_back{&domain.engine()})
        {
        }

        [[nodiscard]] bool empty() const noexcept { return slot_ == nullptr; }

        // The value of src, safe to dereference until the protection is reset or the handle destroyed
        template <typename U>
        U* protect(const std::atomic<U*>& src) noexcept
        {
            U* p = src.load(std::memory_order_acquire);
            for (;;) {
                reset_protection(p);
                U* again = src.load(engine_type::reread(asymmetric()));
                if (again == p)
                    return p;
                p = again;
            }
        }

        // One attempt: true when ptr was still the value of src once published; otherwise ptr is the new value
        // and nothing is protected
        template <typename U>
        bool try_protect(U*& ptr, const std::atomic<U*>& src) noexcept
        {
            U* p = ptr;
            reset_protection(p);
            ptr = src.load(engine_type::reread(asymmetric()));
            if (p != ptr) {
                reset_protection();
                return false;
            }
            return true;
        }

        // Publishes ptr; the caller confirms it is still reachable before using it
        template <typename U>
        void reset_protection(const U* ptr) noexcept
        {
            engine_type::publish(*slot_, static_cast<T*>(const_cast<U*>(ptr)), asymmetric());
        }
        void reset_protection(std::nullptr_t = nullptr) noexcept
        {
            slot_->store(nullptr, std::memory_order_release);
        }

        void swap(basic_hazard_pointer& other) noexcept { slot_.swap(other.slot_); }
    };

    template <typename Domain>
    void swap(basic_hazard_pointer<Domain>& a, basic_hazard_pointer<Domain>& b) noexcept
    {
        a.swap(b);
    }

    template <typename Domain>
    basic_hazard_pointer<Domain> make_hazard_pointer(const Domain& domain)
    {
        return basic_hazard_pointer<Domain>(domain);
    }

    // The immovable handle, for a scope. Said out loud rather than left to fall out of a member.
    template <typename Domain>
    class hazard_guard {
        basic_hazard_pointer<Domain> held_;

    public:
        explicit hazard_guard(const Domain& domain) : held_(domain) {}
        hazard_guard(const hazard_guard&) = delete;
        hazard_guard& operator=(const hazard_guard&) = delete;
        hazard_guard(hazard_guard&&) = delete;
        hazard_guard& operator=(hazard_guard&&) = delete;

        template <typename U>
        U* protect(const std::atomic<U*>& src) noexcept { return held_.protect(src); }
        template <typename U>
        bool try_protect(U*& ptr, const std::atomic<U*>& src) noexcept { return held_.try_protect(ptr, src); }
        template <typename U>
        void reset_protection(const U* ptr) noexcept { held_.reset_protection(ptr); }
        void reset_protection(std::nullptr_t = nullptr) noexcept { held_.reset_protection(); }
    };

    // A dedicated reclaiming thread for one domain. Every `interval` it looks (one load) for nodes handed over and
    // scans if there are any; while there are none it doubles its sleep, up to 16 intervals, and it scans once
    // more when it stops. With hand_over_batches as the domain's Reclamation the threads that retire never scan,
    // and never make a system call to wake this one: this is where their nodes are reclaimed. Moveable, and
    // rule-of-zero: its state is behind a unique_ptr.
    //
    // The domain outlives it, and is not moved while it is attached.
    template <typename Domain>
    class hazard_reclaimer {
        struct worker {
            const Domain& domain;
            std::mutex mutex;
            std::condition_variable wake;
            bool stop = false;
            std::thread thread;

            worker(const Domain& d, std::chrono::microseconds interval) : domain(d)
            {
                thread = std::thread([this, interval] {
                    std::size_t kept = 0;               // nodes this thread could not reclaim last time: still held
                    auto wait = interval;
                    std::unique_lock<std::mutex> lock(mutex);
                    while (!stop) {
                        lock.unlock();
                        if (kept != 0 || domain.engine().pending()) {
                            kept = domain.collect();
                            wait = interval;
                        } else if (wait < 16 * interval) {
                            wait *= 2;                  // idle: one load per wake-up, and fewer wake-ups
                        }
                        lock.lock();
                        wake.wait_for(lock, wait, [this] { return stop; });
                    }
                    lock.unlock();
                    domain.collect();
                });
            }
            ~worker()
            {
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    stop = true;
                }
                wake.notify_one();
                thread.join();
            }
        };
        std::unique_ptr<worker> worker_;

    public:
        explicit hazard_reclaimer(const Domain& domain,
                                  std::chrono::microseconds interval = std::chrono::microseconds(500))
            : worker_(std::make_unique<worker>(domain, interval))
        {
        }
    };

    // How a structure built on a domain chooses one: each object its own, or one for the node type
    template <typename Reclamation = scan_on_retire>
    struct hazard_owned {
        template <typename Node, std::size_t Slots, typename Reclaim>
        using domain = hazard_domain<Node, Slots, Reclaim, Reclamation>;
    };
    template <typename Reclamation = scan_on_retire>
    struct hazard_static {
        template <typename Node, std::size_t Slots, typename Reclaim>
        using domain = static_hazard_domain<Node, Slots, Reclaim, Reclamation>;
    };

    // ---- C++26 <hazard_pointer>, in namespace snicholls ----------------------------------------------------

    namespace hazard_detail
    {
        // What the standard's domain holds: any hazard_pointer_obj_base, reclaimed through the one function it
        // recorded when it was retired
        struct erased_object : hazard_link<erased_object> {
            void (*reclaim_)(erased_object*) noexcept = nullptr;
        };
        struct erased_reclaim {
            void operator()(erased_object* p) const noexcept { p->reclaim_(p); }
        };

        // The deleter of a hazard_pointer_obj_base: no storage when it is empty, as default_delete is
        template <typename D, bool = std::is_empty_v<D> && std::is_default_constructible_v<D>>
        struct deleter_box {
            void put(D&&) noexcept {}
            D take() noexcept { return D(); }
        };
        template <typename D>
        struct deleter_box<D, false> {
            alignas(D) unsigned char bytes[sizeof(D)];
            void put(D&& d) noexcept { ::new (static_cast<void*>(bytes)) D(std::move(d)); }
            D take() noexcept
            {
                D* stored = std::launder(reinterpret_cast<D*>(bytes));
                D d(std::move(*stored));
                stored->~D();
                return d;
            }
        };
    } // namespace hazard_detail

    // The standard's default domain: process-wide, any type
    using default_hazard_domain = static_hazard_domain<hazard_detail::erased_object, 1, hazard_detail::erased_reclaim>;

    // std::hazard_pointer_obj_base<T, D>: the base of a type whose objects are reclaimed through hazard pointers
    template <typename T, typename D = std::default_delete<T>>
    class hazard_pointer_obj_base : public hazard_detail::erased_object, private hazard_detail::deleter_box<D> {
    public:
        // The object is unreachable: call d on it once no hazard pointer holds it
        void retire(D d = D()) noexcept { retire(std::move(d), default_hazard_domain()); }

        // More than the standard: to a domain of your own, with its own reclamation
        // (hazard_domain<hazard_pointer_object, ...>), whose handles then protect these objects
        template <typename Domain>
        void retire(D d, const Domain& domain) noexcept
        {
            static_assert(std::is_same_v<typename Domain::value_type, hazard_detail::erased_object>,
                          "hazard_pointer_obj_base::retire: the domain holds hazard_pointer_object");
            this->put(std::move(d));
            this->reclaim_ = [](hazard_detail::erased_object* e) noexcept {
                auto* self = static_cast<hazard_pointer_obj_base*>(e);
                D deleter = self->take();
                deleter(static_cast<T*>(self));
            };
            domain.retire(this);
        }

    protected:
        hazard_pointer_obj_base() = default;
        hazard_pointer_obj_base(const hazard_pointer_obj_base&) noexcept : hazard_pointer_obj_base() {}
        hazard_pointer_obj_base& operator=(const hazard_pointer_obj_base&) noexcept { return *this; }
        ~hazard_pointer_obj_base() = default;
    };

    // What a domain for hazard_pointer_obj_base objects is a domain of
    using hazard_pointer_object = hazard_detail::erased_object;

    // std::hazard_pointer
    using hazard_pointer = basic_hazard_pointer<default_hazard_domain>;

    // std::make_hazard_pointer
    inline hazard_pointer make_hazard_pointer() { return hazard_pointer(default_hazard_domain()); }

} // namespace snicholls

#endif // ts_moveables_hazard_pointer_hpp
