//
//  michael_scott_queue.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - an unbounded lock-free FIFO queue.
//
//  After: Maged Michael and Michael Scott, "Simple, Fast, and Practical
//  Non-Blocking and Blocking Concurrent Queue Algorithms" (PODC 1996), in the
//  hazard-pointer form of Michael's 2004 paper. A linked list with a dummy
//  node at the head: a producer links its node after the last one and then
//  swings the tail; a consumer swings the head to the next node and takes that
//  node's value. A thread that finds the tail lagging helps it forward, so no
//  thread ever waits for another.
//

#ifndef ts_moveables_michael_scott_queue_hpp
#define ts_moveables_michael_scott_queue_hpp

#include <atomic>
#include <cstddef>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

#include "hazard_pointer.hpp"

namespace snicholls
{
    // Moveable unbounded MPMC queue (FIFO).
    //
    // Lock-free from any number of producers and consumers; per producer, elements come out in the order they
    // went in. Every push allocates one node, from the calling thread's node_cache first. A popped element is
    // destroyed by the pop itself; only nodes wait for reclamation.
    //
    // When to use it and when not: mpmc_queue (bounded, a ring, no allocation) is faster and is the right default.
    // This is for when no bound can be chosen, or when being full must not be a state the producer handles.
    //
    // Hazard chooses the domain, as for treiber_stack: hazard_owned<> (the default) or hazard_static<>, each with
    // a Reclamation.
    //
    // Rule of zero: the class declares no special members. A move transfers the contents and leaves the source
    // empty and usable (it allocates the source's new dummy node, so it can throw bad_alloc); like mpmc_queue's it
    // is unchecked: move only a quiescent queue. Not copyable.
    template <typename T, typename Hazard = hazard_owned<>>
    class michael_scott_queue {
        static_assert(std::is_nothrow_move_constructible_v<T> && std::is_nothrow_destructible_v<T>,
                      "snicholls::michael_scott_queue: T must be nothrow move-constructible and destructible");

        struct node : hazard_link<node> {
            std::atomic<node*> next{nullptr};
            alignas(T) unsigned char storage[sizeof(T)];     // empty in the dummy: its value was taken, or never was

            T* value() noexcept { return std::launder(reinterpret_cast<T*>(storage)); }
        };

        // The list, and what moving and destroying it means, once. head is always a dummy.
        struct ends {
            alignas(hazard_detail::cache_line_size) std::atomic<node*> head;
            alignas(hazard_detail::cache_line_size) std::atomic<node*> tail;

            ends() : head(node_cache<node>::make()), tail(head.load(std::memory_order_relaxed)) {}
            ends(ends&& other) : ends() { swap(other); }
            ends& operator=(ends&& other)
            {
                if (this != &other) {
                    ends taken(std::move(other));               // other is left empty
                    swap(taken);                                // and what this held goes with `taken`
                }
                return *this;
            }
            ~ends()
            {
                node* n = head.load(std::memory_order_relaxed);
                node* next = n->next.load(std::memory_order_relaxed);
                node_cache<node>::destroy(n);                   // the dummy holds no value
                while (next != nullptr) {
                    n = next;
                    next = n->next.load(std::memory_order_relaxed);
                    n->value()->~T();
                    node_cache<node>::destroy(n);
                }
            }

            void swap(ends& other) noexcept
            {
                node* h = head.load(std::memory_order_relaxed);
                node* t = tail.load(std::memory_order_relaxed);
                head.store(other.head.load(std::memory_order_relaxed));
                tail.store(other.tail.load(std::memory_order_relaxed));
                other.head.store(h);
                other.tail.store(t);
            }
        };

    public:
        using value_type = T;
        using domain_type = typename Hazard::template domain<node, 2, hazard_recycle>;

        template <typename... Args>
        void emplace(Args&&... args)
        {
            node* n = node_cache<node>::make();
            try {
                ::new (static_cast<void*>(n->storage)) T(std::forward<Args>(args)...);
            } catch (...) {
                node_cache<node>::destroy(n);
                throw;
            }
            auto& me = domain_.local();
            for (;;) {
                node* last = me.protect(0, ends_.tail);
                node* next = last->next.load(std::memory_order_acquire);
                if (next != nullptr) {
                    ends_.tail.compare_exchange_weak(last, next);      // the tail lags: help it, and look again
                    continue;
                }
                if (last->next.compare_exchange_weak(next, n)) {
                    ends_.tail.compare_exchange_strong(last, n);       // if this fails, someone helped
                    break;
                }
            }
            me.clear(0);
        }
        void push(const T& v) { emplace(v); }
        void push(T&& v) { emplace(std::move(v)); }

        bool try_pop(T& out)
        {
            auto& me = domain_.local();
            if (node* n = take(me)) {
                out = std::move(*n->value());
                finish(me, n);
                return true;
            }
            return false;
        }

        std::optional<T> try_pop()
        {
            std::optional<T> out;
            auto& me = domain_.local();
            if (node* n = take(me)) {
                out.emplace(std::move(*n->value()));
                finish(me, n);
            }
            return out;
        }

        // A snapshot: true if the queue was empty at some instant during the call
        bool empty() const
        {
            auto& me = domain_.local();
            node* first = me.protect(0, ends_.head);
            const bool none = first->next.load(std::memory_order_acquire) == nullptr;
            me.clear(0);
            return none;
        }

        // The queue's hazard domain: for a hazard_reclaimer, or collect() before measuring memory
        const domain_type& domain() const noexcept { return domain_; }

    private:
        ends ends_;
        domain_type domain_;

        using thread_type = typename domain_type::thread_type;

        // Swings the head past the old dummy and returns the node that is now the dummy, whose value the caller
        // takes. That node stays protected in slot 1 until finish(); the old dummy is retired here.
        node* take(thread_type& me) noexcept
        {
            for (;;) {
                node* first = me.protect(0, ends_.head);
                node* last = ends_.tail.load();
                node* next = first->next.load(std::memory_order_acquire);
                me.set(1, next);
                // next can only be retired after the head has moved past first, so if the head is still first,
                // slot 1 was published in time
                if (ends_.head.load() != first)
                    continue;
                if (next == nullptr) {
                    me.clear(1);
                    me.clear(0);
                    return nullptr;
                }
                if (first == last) {
                    ends_.tail.compare_exchange_weak(last, next);      // the tail lags behind a linked node: help
                    continue;
                }
                if (ends_.head.compare_exchange_weak(first, next)) {
                    me.clear(0);
                    me.retire(first);
                    return next;
                }
            }
        }

        void finish(thread_type& me, node* n) noexcept
        {
            n->value()->~T();                       // only the thread that swung the head touches this value
            me.clear(1);
        }
    };

} // namespace snicholls

#endif // ts_moveables_michael_scott_queue_hpp
