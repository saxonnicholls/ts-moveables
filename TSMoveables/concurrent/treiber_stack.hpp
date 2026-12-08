//
//  treiber_stack.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - an unbounded lock-free stack.
//
//  After: R. Kent Treiber, "Systems Programming: Coping with Parallelism" (IBM
//  RJ 5118, 1986), with Michael's hazard pointers for reclamation. One atomic
//  head; push and pop each compare-and-swap it. A popped node is retired to the
//  stack's hazard domain, so a thread that was reading it when it was popped
//  still reads valid memory, and the same address cannot come back as the head
//  while anyone holds it: the ABA problem does not arise.
//

#ifndef ts_moveables_treiber_stack_hpp
#define ts_moveables_treiber_stack_hpp

#include <atomic>
#include <cstddef>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

#include "hazard_pointer.hpp"

namespace snicholls
{
    // Moveable unbounded MPMC stack (LIFO).
    //
    // Lock-free from any number of threads. Every push allocates one node, from the calling thread's node_cache
    // first, and a popped element is destroyed by the pop itself; only its node waits for reclamation.
    //
    // Hazard chooses the domain: hazard_owned<> (the default; this stack's own, reclaimed with it) or
    // hazard_static<> (one for every stack of T: no per-object state, nodes may outlive the stack). Either takes
    // a Reclamation, e.g. hazard_owned<hand_over_batches<>> with a hazard_reclaimer on domain().
    //
    // Rule of zero: the class declares no special members. A move transfers the contents and leaves the source
    // empty and usable; like mpmc_queue's, it is unchecked: move only a quiescent stack. Not copyable.
    //
    // One head means one contended cache line: throughput does not grow with threads. It is the simplest correct
    // structure, a free list, and a LIFO where order matters more than scaling.
    template <typename T, typename Hazard = hazard_owned<>>
    class treiber_stack {
        static_assert(std::is_nothrow_move_constructible_v<T> && std::is_nothrow_destructible_v<T>,
                      "snicholls::treiber_stack: T must be nothrow move-constructible and destructible");

        struct node : hazard_link<node> {
            node* next = nullptr;                   // written before the node is published, never after
            alignas(T) unsigned char storage[sizeof(T)];

            T* value() noexcept { return std::launder(reinterpret_cast<T*>(storage)); }
        };

        // The linked nodes, and what moving and destroying them means, once
        struct chain {
            alignas(hazard_detail::cache_line_size) std::atomic<node*> head{nullptr};

            chain() = default;
            chain(chain&& other) noexcept : head(other.head.exchange(nullptr)) {}
            chain& operator=(chain&& other) noexcept
            {
                if (this != &other) {
                    clear();
                    head.store(other.head.exchange(nullptr));
                }
                return *this;
            }
            ~chain() { clear(); }

            void clear() noexcept
            {
                for (node* n = head.exchange(nullptr); n != nullptr;) {
                    node* next = n->next;
                    n->value()->~T();
                    node_cache<node>::destroy(n);
                    n = next;
                }
            }
        };

    public:
        using value_type = T;
        using domain_type = typename Hazard::template domain<node, 1, hazard_recycle>;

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
            n->next = chain_.head.load(std::memory_order_relaxed);
            while (!chain_.head.compare_exchange_weak(n->next, n)) {
            }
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

        // A snapshot: true if the stack was empty at some instant during the call
        bool empty() const noexcept { return chain_.head.load(std::memory_order_acquire) == nullptr; }

        // The stack's hazard domain: for a hazard_reclaimer, or collect() before measuring memory
        const domain_type& domain() const noexcept { return domain_; }

    private:
        chain chain_;
        domain_type domain_;

        using thread_type = typename domain_type::thread_type;

        // Unlinks the top node. It stays protected in slot 0 until finish()
        node* take(thread_type& me) noexcept
        {
            for (;;) {
                node* top = me.protect(0, chain_.head);
                if (top == nullptr)
                    return nullptr;                 // protect left the slot empty
                if (chain_.head.compare_exchange_weak(top, top->next))
                    return top;
            }
        }

        void finish(thread_type& me, node* n) noexcept
        {
            n->value()->~T();                       // only the thread that unlinked a node touches its value
            me.clear(0);
            me.retire(n);
        }
    };

} // namespace snicholls

#endif // ts_moveables_treiber_stack_hpp
