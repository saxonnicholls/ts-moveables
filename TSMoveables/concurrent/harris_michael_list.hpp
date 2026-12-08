//
//  harris_michael_list.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - a lock-free ordered list.
//
//  After: Timothy L. Harris, "A Pragmatic Implementation of Non-Blocking Linked
//  Lists" (DISC 2001), in the form Maged M. Michael gave it for hazard pointers,
//  "High Performance Dynamic Lock-Free Hash Tables and List-Based Sets" (SPAA
//  2002). A node is removed in two steps: its own link is marked (the node is
//  now logically gone, and nothing can be inserted after it), then its
//  predecessor's link is swung past it. Any thread that meets a marked node
//  finishes the second step, so no thread waits for another.
//
//  The traversal here is shared with lock_free_hash_map, whose buckets are
//  stretches of one such list.
//

#ifndef ts_moveables_harris_michael_list_hpp
#define ts_moveables_harris_michael_list_hpp

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <type_traits>
#include <utility>

#include "hazard_pointer.hpp"

namespace snicholls
{
    namespace hazard_detail
    {
        // A link is a node's address with the low bit as the mark of the node that holds the link: set, that node
        // is logically removed.
        using marked_word = std::uintptr_t;

        inline bool is_marked(marked_word w) noexcept { return (w & 1u) != 0; }
        inline marked_word with_mark(marked_word w) noexcept { return w | 1u; }
        inline marked_word without_mark(marked_word w) noexcept { return w & ~marked_word(1); }
        template <typename Node>
        Node* to_node(marked_word w) noexcept
        {
            return reinterpret_cast<Node*>(without_mark(w));
        }
        template <typename Node>
        marked_word to_word(Node* n) noexcept
        {
            return reinterpret_cast<marked_word>(n);
        }

        // Where a search stopped: `prev` is the link that held `cur` (unmarked) when it was read, and `next` is
        // what cur's own link held (unmarked). cur is null at the end of the list.
        template <typename Node>
        struct marked_position {
            std::atomic<marked_word>* prev = nullptr;
            Node* cur = nullptr;
            marked_word next = 0;
        };

        // Clears the two slots a search uses, however the operation leaves
        template <typename Thread>
        struct search_slots {
            Thread& me;
            explicit search_slots(Thread& t) noexcept : me(t) {}
            search_slots(const search_slots&) = delete;
            search_slots& operator=(const search_slots&) = delete;
            ~search_slots()
            {
                me.clear(0);
                me.clear(1);
            }
        };

        // Walks the list from `head`, unlinking and retiring the marked nodes it meets, until `where` says stop.
        // where(node) is negative while the node is before the place sought, zero at a match, positive past it.
        // Returns true at a match.
        //
        // On return cur and the node that holds `prev` are protected, one in each of slots 0 and 1 (the owner of
        // `head` needs no protection: it is the list itself, or a node that is never removed). The two slots
        // take turns: stepping forward publishes the next node over the old predecessor, so each node costs one
        // published slot. Node needs a member `std::atomic<marked_word> next`.
        //
        // The loads are seq_cst because each one confirms a slot published just before it; an acquire load
        // would do where the reader's barrier is asymmetric, and costs the same on x86-64 and ARM64.
        template <typename Thread, typename Node, typename Where>
        bool marked_find(Thread& me, std::atomic<marked_word>& head, Where&& where, marked_position<Node>& at)
        {
            for (;;) {
                std::atomic<marked_word>* prev = &head;
                marked_word cur_word = prev->load();
                std::size_t slot = 0;               // where cur goes; the other slot holds prev's node
                bool again = false;
                for (;;) {
                    Node* cur = to_node<Node>(cur_word);
                    if (cur == nullptr) {
                        at.prev = prev;
                        at.cur = nullptr;
                        at.next = 0;
                        return false;
                    }
                    me.set(slot, cur);
                    // Still linked from prev, and prev's own node not marked (a marked link never equals an
                    // unmarked address): so cur had not been retired when its slot was published
                    if (prev->load() != to_word(cur)) {
                        again = true;
                        break;
                    }
                    const marked_word next = cur->next.load();
                    if (is_marked(next)) {
                        marked_word expected = to_word(cur);
                        if (!prev->compare_exchange_strong(expected, without_mark(next))) {
                            again = true;
                            break;
                        }
                        me.retire(cur);             // its slot still holds it
                        cur_word = without_mark(next);
                        continue;
                    }
                    const int order = where(*cur);
                    if (order >= 0) {
                        at.prev = prev;
                        at.cur = cur;
                        at.next = next;
                        return order == 0;
                    }
                    prev = &cur->next;              // cur keeps its slot, as the predecessor now
                    slot ^= 1u;
                    cur_word = next;
                }
                if (!again)
                    break;
            }
            return false;
        }

        // Links n where the search stopped. False if the list changed there: search again.
        template <typename Node>
        bool marked_link_in(const marked_position<Node>& at, Node* n) noexcept
        {
            n->next.store(to_word(at.cur), std::memory_order_relaxed);
            marked_word expected = to_word(at.cur);
            return at.prev->compare_exchange_strong(expected, to_word(n));
        }

        // Marks the node the search found. False if its link changed first: search again. Once true the node is
        // logically gone, and the caller unlinks it with marked_unlink.
        template <typename Node>
        bool marked_remove(const marked_position<Node>& at) noexcept
        {
            marked_word next = at.next;
            return at.cur->next.compare_exchange_strong(next, with_mark(next));
        }

        // Swings the predecessor past a node this thread marked. True if it did, and the caller retires the
        // node; false if the list moved, and a fresh search will unlink and retire it.
        template <typename Node>
        bool marked_unlink(const marked_position<Node>& at, marked_word successor) noexcept
        {
            marked_word expected = to_word(at.cur);
            return at.prev->compare_exchange_strong(expected, successor);
        }
    } // namespace hazard_detail

    // Moveable lock-free ordered set: a sorted singly linked list.
    //
    // insert, erase, contains, find and visit are lock-free from any number of threads and linearizable. Every
    // operation walks from the head, so it costs O(n): this is the structure for a short ordered collection (a
    // few dozen elements: timers, price levels near the touch, subscribers by priority) and the building block
    // of lock_free_hash_map, which keeps each walk a few nodes long.
    //
    // An element is never changed in place: erase it and insert its replacement, or make the mutable part of T
    // atomic and reach it with visit. A removed element is destroyed when no reader holds it, on the thread
    // the domain's Reclamation chooses.
    //
    // Compare orders the elements (two are the same when neither is less). It may be transparent: erase,
    // contains, find and visit take any key it can compare with T.
    //
    // Hazard chooses the domain, as for treiber_stack: hazard_owned<> (the default) or hazard_static<>, each
    // with a Reclamation.
    //
    // Rule of zero: the class declares no special members. A move transfers the contents and leaves the source
    // empty and usable; it is unchecked: move only a quiescent list. Not copyable.
    template <typename T, typename Compare = std::less<T>, typename Hazard = hazard_owned<>>
    class harris_michael_list {
        static_assert(std::is_nothrow_destructible_v<T>, "snicholls::harris_michael_list: T must be nothrow destructible");

        struct node : hazard_link<node> {
            std::atomic<hazard_detail::marked_word> next{0};
            T value;

            template <typename... Args>
            explicit node(Args&&... args) : value(std::forward<Args>(args)...)
            {
            }
        };

        // The linked nodes, and what moving and destroying them means, once
        struct chain {
            alignas(hazard_detail::cache_line_size) std::atomic<hazard_detail::marked_word> head{0};

            chain() = default;
            chain(chain&& other) noexcept : head(other.head.exchange(0)) {}
            chain& operator=(chain&& other) noexcept
            {
                if (this != &other) {
                    clear();
                    head.store(other.head.exchange(0));
                }
                return *this;
            }
            ~chain() { clear(); }

            // Marked nodes still linked are here too: a node is retired only once it is unlinked
            void clear() noexcept
            {
                for (node* n = hazard_detail::to_node<node>(head.exchange(0)); n != nullptr;) {
                    node* next = hazard_detail::to_node<node>(n->next.load(std::memory_order_relaxed));
                    node_cache<node>::destroy(n);
                    n = next;
                }
            }
        };

    public:
        using value_type = T;
        using key_compare = Compare;
        using domain_type = typename Hazard::template domain<node, 2, hazard_recycle>;

        // Inserts a T built from args. False, and nothing changes, if an equal element is already there.
        template <typename... Args>
        bool emplace(Args&&... args)
        {
            node* n = node_cache<node>::make(std::forward<Args>(args)...);
            auto& me = domain_.local();
            hazard_detail::search_slots<thread_type> slots(me);
            position at;
            for (;;) {
                if (hazard_detail::marked_find(me, chain_.head, place(n->value), at)) {
                    node_cache<node>::destroy(n);
                    return false;
                }
                if (hazard_detail::marked_link_in(at, n))
                    return true;
            }
        }
        bool insert(const T& v) { return emplace(v); }
        bool insert(T&& v) { return emplace(std::move(v)); }

        // Removes the element equal to key. False if there is none.
        template <typename K>
        bool erase(const K& key)
        {
            auto& me = domain_.local();
            hazard_detail::search_slots<thread_type> slots(me);
            position at;
            for (;;) {
                if (!hazard_detail::marked_find(me, chain_.head, place(key), at))
                    return false;
                if (!hazard_detail::marked_remove(at))
                    continue;                       // its link changed: a neighbour arrived, or someone else won
                if (hazard_detail::marked_unlink(at, at.next))
                    me.retire(at.cur);
                else
                    hazard_detail::marked_find(me, chain_.head, place(key), at);   // unlinks it on the way
                return true;
            }
        }

        template <typename K>
        bool contains(const K& key) const
        {
            auto& me = domain_.local();
            hazard_detail::search_slots<thread_type> slots(me);
            position at;
            return hazard_detail::marked_find(me, chain_.head, place(key), at);
        }

        // A copy of the element equal to key
        template <typename K>
        std::optional<T> find(const K& key) const
        {
            std::optional<T> out;
            visit(key, [&](const T& v) { out.emplace(v); });
            return out;
        }

        // Calls f(const T&) on the element equal to key, which cannot be destroyed while f runs. False if there
        // is none. The element may be erased while f runs: f sees the value it had.
        template <typename K, typename F>
        bool visit(const K& key, F&& f) const
        {
            auto& me = domain_.local();
            hazard_detail::search_slots<thread_type> slots(me);
            position at;
            if (!hazard_detail::marked_find(me, chain_.head, place(key), at))
                return false;
            f(static_cast<const T&>(at.cur->value));
            return true;
        }

        // Calls f(const T&) on the elements in order. An element present for the whole call is visited exactly
        // once; one inserted or erased meanwhile may or may not be. T must be copyable (the walk remembers the
        // last element it visited, to resume after it when a concurrent erase makes it start again).
        template <typename F>
        void for_each(F&& f) const
        {
            auto& me = domain_.local();
            hazard_detail::search_slots<thread_type> slots(me);
            position at;
            std::optional<T> last;
            hazard_detail::marked_find(
                me, chain_.head,
                [&](const node& n) {
                    if (!last || compare_(*last, n.value)) {
                        f(static_cast<const T&>(n.value));
                        last.emplace(n.value);
                    }
                    return -1;
                },
                at);
        }

        // A snapshot: true if the list held no element at some instant during the call
        bool empty() const
        {
            auto& me = domain_.local();
            hazard_detail::search_slots<thread_type> slots(me);
            position at;
            hazard_detail::marked_find(me, chain_.head, [](const node&) { return 1; }, at);
            return at.cur == nullptr;
        }

        // The list's hazard domain: for a hazard_reclaimer, or collect() before measuring memory
        const domain_type& domain() const noexcept { return domain_; }

    private:
        // mutable: a search unlinks the marked nodes it meets, which changes the links and not the contents
        mutable chain chain_;
        domain_type domain_;
        Compare compare_{};

        using thread_type = typename domain_type::thread_type;
        using position = hazard_detail::marked_position<node>;

        template <typename K>
        auto place(const K& key) const
        {
            return [this, &key](const node& n) { return compare_(n.value, key) ? -1 : (compare_(key, n.value) ? 1 : 0); };
        }
    };

} // namespace snicholls

#endif // ts_moveables_harris_michael_list_hpp
