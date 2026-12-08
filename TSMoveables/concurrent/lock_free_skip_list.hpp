//
//  lock_free_skip_list.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - a lock-free ordered map: a skip list on hazard pointers.
//
//  After: William Pugh, "Skip Lists: A Probabilistic Alternative to Balanced
//  Trees" (CACM 1990); Keir Fraser, "Practical Lock-Freedom" (2004); Herlihy
//  and Shavit, "The Art of Multiprocessor Programming", chapter 14. A node is a
//  tower of links: level 0 holds every element in order and is the truth, and
//  each level above holds about a quarter of the level below, as an index. A
//  search walks right along a level and steps down, so it costs O(log n).
//
//  Those designs assume a garbage collector. With hazard pointers there are two
//  problems, and this is how each is settled here.
//
//  1. Slots. The textbook search remembers a predecessor and a successor at
//     every level, which would take two hazard slots per level per thread. Here
//     a search holds two nodes at any moment (hand over hand along a level, and
//     the predecessor carries over when it steps down), and an insert links its
//     tower one level at a time, each with a fresh search that stops at that
//     level. Towers average four thirds of a level, so the extra searches are
//     few, and a thread needs three slots whatever the height.
//
//  2. When a removed node may be freed. It must be out of every level first,
//     and its inserter may still be linking upper levels while its remover is
//     unlinking them. So a node records who finishes last. The inserter, done
//     linking, and the remover, done marking, each try to hand the node on with
//     one compare-and-swap; whoever comes second sweeps the node out of every
//     level (after which nothing can link it again) and retires it. Other
//     threads unlink marked nodes they meet, but never retire one.
//

#ifndef ts_moveables_lock_free_skip_list_hpp
#define ts_moveables_lock_free_skip_list_hpp

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <new>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>

#include "harris_michael_list.hpp"

namespace snicholls
{
    namespace hazard_detail
    {
        // 1 with probability 3/4, 2 with 3/16, and so on: each level holds a quarter of the one below
        inline unsigned random_tower_height(unsigned most) noexcept
        {
            thread_local std::uint64_t state = 0;
            if (state == 0) {
                // Distinct per thread, and not zero: the address of a thread_local is this thread's own
                state = (static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&state)) * 0x9e3779b97f4a7c15ull) | 1u;
            }
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            unsigned height = 1;
            for (std::uint64_t bits = state; height < most && (bits & 3u) == 0; bits >>= 2)
                ++height;
            return height;
        }
    } // namespace hazard_detail

    // Moveable lock-free ordered map.
    //
    // insert, emplace, insert_or_assign, erase, contains, find and visit are lock-free from any number of
    // threads, linearizable, and O(log n). The ordered queries are what it has over lock_free_hash_map:
    // visit_first, visit_at_least (the first key not less than a given one), and for_each and for_each_from in
    // key order.
    //
    // A value is never changed in place. insert_or_assign replaces the element with a new one in a single
    // step, so a reader sees the old value or the new one, whole. For a value that changes often, make it an
    // atomic and change it through visit.
    //
    // An erased or replaced element is destroyed when no reader holds it, on the thread the domain's
    // Reclamation chooses.
    //
    // Compare orders the keys (two are the same when neither is less).
    //
    // Hazard chooses the domain, as for treiber_stack: hazard_owned<> (the default) or hazard_static<>, each
    // with a Reclamation.
    //
    // Rule of zero: the class declares no copy, move or destructor. A move transfers the contents and leaves the
    // source empty and usable (it allocates the source's new head, so it can throw bad_alloc); it is unchecked:
    // move only a quiescent map. Not copyable.
    //
    // size() is one counter that every insert and erase writes.
    template <typename Key, typename T, typename Compare = std::less<Key>, typename Hazard = hazard_owned<>>
    class lock_free_skip_list {
        static_assert(std::is_nothrow_destructible_v<Key> && std::is_nothrow_destructible_v<T>,
                      "snicholls::lock_free_skip_list: Key and T must be nothrow destructible");

        using word = hazard_detail::marked_word;

    public:
        using key_type = Key;
        using mapped_type = T;
        using value_type = std::pair<const Key, T>;
        using key_compare = Compare;

        // Enough for four to the sixteenth elements, about four thousand million, to stay O(log n)
        static constexpr unsigned max_height = 16;

    private:
        static_assert(alignof(value_type) <= alignof(std::max_align_t),
                      "snicholls::lock_free_skip_list: over-aligned keys and values are not supported");

        // Who retires a node: see the top of the file
        enum : unsigned char { linking, linked, remover_left };

        // A node and, after it in the same allocation, its tower of `height` links
        struct node : hazard_link<node> {
            std::atomic<unsigned char> state{linking};
            const unsigned char height;
            const bool holds;                       // false for the head, which has no element
            alignas(value_type) unsigned char storage[sizeof(value_type)];

            node(unsigned h, bool has) noexcept : height(static_cast<unsigned char>(h)), holds(has) {}

            std::atomic<word>& link(unsigned level) noexcept
            {
                return reinterpret_cast<std::atomic<word>*>(this + 1)[level];
            }
            value_type& item() noexcept { return *std::launder(reinterpret_cast<value_type*>(storage)); }
            const Key& key() const noexcept
            {
                return std::launder(reinterpret_cast<const value_type*>(storage))->first;
            }
        };
        static_assert(alignof(node) >= alignof(std::atomic<word>), "the tower follows the node");

        static node* allocate(unsigned height, bool holds)
        {
            void* raw = ::operator new(sizeof(node) + height * sizeof(std::atomic<word>));
            node* n = ::new (raw) node(height, holds);
            for (unsigned i = 0; i < height; ++i)
                ::new (static_cast<void*>(&n->link(i))) std::atomic<word>(0);
            return n;
        }
        template <typename K, typename... Args>
        static node* make(K&& key, Args&&... args)
        {
            node* n = allocate(hazard_detail::random_tower_height(max_height), true);
            try {
                ::new (static_cast<void*>(n->storage))
                    value_type(std::piecewise_construct, std::forward_as_tuple(std::forward<K>(key)),
                               std::forward_as_tuple(std::forward<Args>(args)...));
            } catch (...) {
                n->~node();
                ::operator delete(n);
                throw;
            }
            return n;
        }
        static void destroy(node* n) noexcept
        {
            if (n->holds)
                n->item().~value_type();
            n->~node();
            ::operator delete(n);
        }
        struct reclaim {
            void operator()(node* n) const noexcept { destroy(n); }
        };

        // The head, the height in use and the count; and what moving and destroying them means, once
        struct towers {
            node* head;
            alignas(hazard_detail::cache_line_size) std::atomic<unsigned> top{1};      // levels in use; only grows
            alignas(hazard_detail::cache_line_size) std::atomic<std::size_t> count{0};

            towers() : head(allocate(max_height, false)) {}
            towers(towers&& other) : towers() { swap(other); }
            towers& operator=(towers&& other)
            {
                if (this != &other) {
                    towers taken(std::move(other));             // other is left empty
                    swap(taken);                                // and what this held goes with `taken`
                }
                return *this;
            }
            ~towers()
            {
                // Level 0 holds every node that has not been retired
                for (node* n = head; n != nullptr;) {
                    node* next = hazard_detail::to_node<node>(n->link(0).load(std::memory_order_relaxed));
                    destroy(n);
                    n = next;
                }
            }

            void swap(towers& other) noexcept
            {
                std::swap(head, other.head);
                const unsigned t = top.load(std::memory_order_relaxed);
                top.store(other.top.load(std::memory_order_relaxed));
                other.top.store(t);
                const std::size_t c = count.load(std::memory_order_relaxed);
                count.store(other.count.load(std::memory_order_relaxed));
                other.count.store(c);
            }
        };

    public:
        using domain_type = typename Hazard::template domain<node, 3, reclaim>;

        // Inserts key with a T built from args. False, and nothing is built, if the key is already there.
        template <typename... Args>
        bool emplace(const Key& key, Args&&... args)
        {
            auto& me = domain_.local();
            slots held(me);
            position at;
            node* n = nullptr;
            for (;;) {
                if (descend(me, by_key(key), 0, at)) {
                    if (n != nullptr)
                        destroy(n);
                    return false;
                }
                if (n == nullptr)
                    n = make(key, std::forward<Args>(args)...);
                n->link(0).store(hazard_detail::to_word(at.cur), std::memory_order_relaxed);
                word expected = hazard_detail::to_word(at.cur);
                if (at.prev->compare_exchange_strong(expected, hazard_detail::to_word(n)))
                    break;
            }
            towers_.count.fetch_add(1, std::memory_order_relaxed);
            raise(me, n);
            return true;
        }
        bool insert(const Key& key, const T& value) { return emplace(key, value); }
        bool insert(const Key& key, T&& value) { return emplace(key, std::move(value)); }

        // Inserts key with value, or replaces its value. True if the key was new. A replacement is one step:
        // the old element is removed and the new one linked in its place by a single compare-and-swap.
        template <typename V>
        bool insert_or_assign(const Key& key, V&& value)
        {
            node* n = make(key, std::forward<V>(value));
            auto& me = domain_.local();
            slots held(me);
            position at;
            for (;;) {
                if (!descend(me, by_key(key), 0, at)) {
                    n->link(0).store(hazard_detail::to_word(at.cur), std::memory_order_relaxed);
                    word expected = hazard_detail::to_word(at.cur);
                    if (!at.prev->compare_exchange_strong(expected, hazard_detail::to_word(n)))
                        continue;
                    towers_.count.fetch_add(1, std::memory_order_relaxed);
                    raise(me, n);
                    return true;
                }
                node* old = at.cur;
                me.set(2, old);                     // already protected by the search: kept while we work on it
                mark_index(old);
                // The old element's bottom link takes the mark and the new element's address together: from
                // that instant the old one is gone and the new one follows it, in its place
                bool replaced = false;
                for (;;) {
                    word next = old->link(0).load();
                    if (hazard_detail::is_marked(next))
                        break;                      // erased or replaced by another thread: look again
                    n->link(0).store(next, std::memory_order_relaxed);
                    if (old->link(0).compare_exchange_strong(next, hazard_detail::with_mark(hazard_detail::to_word(n)))) {
                        replaced = true;
                        break;
                    }
                }
                if (!replaced)
                    continue;
                removed(me, old);
                raise(me, n);
                return false;
            }
        }

        // Removes key. False if it is not there.
        bool erase(const Key& key)
        {
            auto& me = domain_.local();
            slots held(me);
            position at;
            for (;;) {
                if (!descend(me, by_key(key), 0, at))
                    return false;
                node* old = at.cur;
                me.set(2, old);
                mark_index(old);
                bool mine = false;
                for (;;) {
                    word next = old->link(0).load();
                    if (hazard_detail::is_marked(next))
                        break;                      // another thread erased or replaced it: look again
                    if (old->link(0).compare_exchange_strong(next, hazard_detail::with_mark(next))) {
                        mine = true;
                        break;
                    }
                }
                if (!mine)
                    continue;
                towers_.count.fetch_sub(1, std::memory_order_relaxed);
                removed(me, old);
                return true;
            }
        }

        bool contains(const Key& key) const
        {
            return visit(key, [](const T&) {});
        }

        // A copy of key's value
        std::optional<T> find(const Key& key) const
        {
            std::optional<T> out;
            visit(key, [&](const T& v) { out.emplace(v); });
            return out;
        }

        // Calls f on key's value, which cannot be destroyed while f runs. False if the key is not there. The
        // element may be erased or replaced while f runs: f sees the value it had. Through a non-const map f
        // gets T&, for a T that is safe to change from several threads (an atomic).
        template <typename F>
        bool visit(const Key& key, F&& f)
        {
            return visit_as<T&>(key, f);
        }
        template <typename F>
        bool visit(const Key& key, F&& f) const
        {
            return visit_as<const T&>(key, f);
        }

        // Calls f(const Key&, const T&) on the element with the smallest key. False if the map is empty.
        template <typename F>
        bool visit_first(F&& f) const
        {
            return visit_where([](const node&, unsigned) { return 1; }, f);
        }

        // Calls f(const Key&, const T&) on the first element whose key is not less than `key` (key itself, if
        // it is there). False if there is none.
        template <typename F>
        bool visit_at_least(const Key& key, F&& f) const
        {
            return visit_where([&](const node& n, unsigned) { return compare_(n.key(), key) ? -1 : 1; }, f);
        }

        // Calls f(const Key&, const T&) on every element in key order. If f returns bool, false stops the walk.
        // An element present for the whole call is visited exactly once; one inserted, erased or replaced
        // meanwhile may or may not be. Key must be copyable (the walk remembers the last key it visited, to
        // resume after it when a concurrent erase makes it start again).
        template <typename F>
        void for_each(F&& f) const
        {
            walk(nullptr, f);
        }
        // The same, from the first element whose key is not less than `from`
        template <typename F>
        void for_each_from(const Key& from, F&& f) const
        {
            walk(&from, f);
        }

        // Snapshots: exact when no thread is inserting or erasing
        std::size_t size() const noexcept
        {
            const auto n = static_cast<std::ptrdiff_t>(towers_.count.load(std::memory_order_relaxed));
            return n > 0 ? static_cast<std::size_t>(n) : 0;     // an erase may be counted before its insert
        }
        bool empty() const noexcept { return size() == 0; }

        // The map's hazard domain: for a hazard_reclaimer, or collect() before measuring memory
        const domain_type& domain() const noexcept { return domain_; }

    private:
        // mutable: a search unlinks the marked nodes it meets, which changes the links and not the contents
        mutable towers towers_;
        domain_type domain_;
        Compare compare_{};

        using thread_type = typename domain_type::thread_type;

        // Where a search stopped, at the level it was asked for: `prev` is the link that held `cur` (unmarked)
        // when it was read; cur is the first node there that is not before the place sought, or null
        struct position {
            std::atomic<word>* prev = nullptr;
            node* cur = nullptr;
        };

        // Clears the three slots an operation uses, however it leaves
        struct slots {
            thread_type& me;
            explicit slots(thread_type& t) noexcept : me(t) {}
            slots(const slots&) = delete;
            slots& operator=(const slots&) = delete;
            ~slots()
            {
                me.clear(0);
                me.clear(1);
                me.clear(2);
            }
        };

        auto by_key(const Key& key) const
        {
            return [this, &key](const node& n, unsigned) {
                return compare_(n.key(), key) ? -1 : (compare_(key, n.key()) ? 1 : 0);
            };
        }

        // Walks from the top level in use down to level `stop`, unlinking (never retiring) the marked nodes it
        // meets. where(node, level) is negative while the node is before the place sought, zero at a match,
        // positive past it. Returns true if the node it stopped at was a match.
        //
        // Two nodes are protected at any moment, in slots 0 and 1, which take turns: the node being examined
        // and its predecessor. Stepping down a level keeps the predecessor and re-reads from its lower link.
        // On return cur and the node holding `prev` are protected (the head needs none: it is never removed).
        template <typename Where>
        bool descend(thread_type& me, Where&& where, unsigned stop, position& at) const
        {
            for (;;) {
                node* pred = towers_.head;
                unsigned level = towers_.top.load(std::memory_order_acquire) - 1;
                if (level < stop)
                    level = stop;
                std::size_t slot = 0;               // where cur goes; the other slot holds pred
                bool again = false;
                for (;;) {
                    std::atomic<word>* prev = &pred->link(level);
                    word cur_word = prev->load();
                    // A predecessor marked at this level is being removed: its link is no longer the list's
                    if (hazard_detail::is_marked(cur_word)) {
                        again = true;
                        break;
                    }
                    node* cur = nullptr;
                    int order = 1;
                    for (;;) {
                        cur = hazard_detail::to_node<node>(cur_word);
                        if (cur == nullptr)
                            break;
                        me.set(slot, cur);
                        // Still linked from prev, whose own node is not marked at this level: so cur was in
                        // this level, and so not retired, when its slot was published
                        if (prev->load() != hazard_detail::to_word(cur)) {
                            again = true;
                            break;
                        }
                        const word next = cur->link(level).load();
                        if (hazard_detail::is_marked(next)) {
                            word expected = hazard_detail::to_word(cur);
                            if (!prev->compare_exchange_strong(expected, hazard_detail::without_mark(next))) {
                                again = true;
                                break;
                            }
                            cur_word = hazard_detail::without_mark(next);
                            continue;
                        }
                        order = where(static_cast<const node&>(*cur), level);
                        if (order >= 0)
                            break;
                        pred = cur;                 // cur keeps its slot, as the predecessor now
                        prev = &cur->link(level);
                        slot ^= 1u;
                        cur_word = next;
                    }
                    if (again)
                        break;
                    if (level == stop) {
                        at.prev = prev;
                        at.cur = cur;
                        return cur != nullptr && order == 0;
                    }
                    --level;
                }
            }
        }

        // Marks every link of n above the bottom, top down. From then on nothing is linked after n up there,
        // and searches unlink it from those levels. The bottom link is the one that decides who removed it.
        static void mark_index(node* n) noexcept
        {
            for (unsigned level = n->height; level-- > 1;) {
                word next = n->link(level).load();
                while (!hazard_detail::is_marked(next) &&
                       !n->link(level).compare_exchange_weak(next, hazard_detail::with_mark(next))) {
                }
            }
        }

        // Called by the thread that marked old's bottom link. If the inserter is still linking the tower, the
        // node is left to it; otherwise nothing can link it again, so sweep it out and retire it.
        void removed(thread_type& me, node* old) const
        {
            unsigned char expected = linking;
            if (old->state.compare_exchange_strong(expected, remover_left))
                return;
            sweep_and_retire(me, old);
        }

        // A search for the node's key unlinks it from every level it is still in: at each level a marked node
        // is the first with its key, so the search meets it. The node stays protected in slot 2 meanwhile.
        void sweep_and_retire(thread_type& me, node* old) const
        {
            me.set(2, old);
            position at;
            descend(me, by_key(old->key()), 0, at);
            me.clear(2);
            me.retire(old);
        }

        // Links n, already in level 0, into the levels above, one at a time; then hands it on. Until this
        // returns n cannot be retired by anyone else, so it needs no slot.
        void raise(thread_type& me, node* n) const
        {
            const unsigned height = n->height;
            // Searches must start high enough to find it
            for (unsigned top = towers_.top.load(std::memory_order_relaxed);
                 top < height && !towers_.top.compare_exchange_weak(top, height);) {
            }
            position at;
            bool marked = false;
            for (unsigned level = 1; level < height && !marked; ++level) {
                for (;;) {
                    descend(me, by_key(n->key()), level, at);
                    // Its own link first, unless a remover has marked it: then it is going, and stops here
                    word mine = n->link(level).load();
                    if (hazard_detail::is_marked(mine) ||
                        !n->link(level).compare_exchange_strong(mine, hazard_detail::to_word(at.cur))) {
                        marked = true;
                        break;
                    }
                    word expected = hazard_detail::to_word(at.cur);
                    if (at.prev->compare_exchange_strong(expected, hazard_detail::to_word(n)))
                        break;
                }
            }
            me.clear(0);
            me.clear(1);
            unsigned char expected = linking;
            if (!n->state.compare_exchange_strong(expected, linked))
                sweep_and_retire(me, n);            // its remover left it to us
        }

        template <typename Ref, typename F>
        bool visit_as(const Key& key, F& f) const
        {
            auto& me = domain_.local();
            slots held(me);
            position at;
            if (!descend(me, by_key(key), 0, at))
                return false;
            f(static_cast<Ref>(at.cur->item().second));
            return true;
        }

        template <typename Where, typename F>
        bool visit_where(Where&& where, F& f) const
        {
            auto& me = domain_.local();
            slots held(me);
            position at;
            descend(me, where, 0, at);
            if (at.cur == nullptr)
                return false;
            const value_type& item = at.cur->item();
            f(item.first, static_cast<const T&>(item.second));
            return true;
        }

        template <typename F>
        static bool keep_going(F& f, const value_type& item, std::true_type)
        {
            return f(item.first, static_cast<const T&>(item.second));
        }
        template <typename F>
        static bool keep_going(F& f, const value_type& item, std::false_type)
        {
            f(item.first, static_cast<const T&>(item.second));
            return true;
        }

        // The index takes the walk to its starting key; level 0 is then followed to the end. `last` is the key
        // most recently visited, so a walk that has to start again resumes after it.
        template <typename F>
        void walk(const Key* from, F& f) const
        {
            using returns_bool = std::is_convertible<std::invoke_result_t<F&, const Key&, const T&>, bool>;
            auto& me = domain_.local();
            slots held(me);
            position at;
            std::optional<Key> last;
            bool stopped = false;
            descend(
                me,
                [&](const node& n, unsigned level) {
                    if (last) {
                        if (!compare_(*last, n.key()))
                            return -1;              // at or before the last one visited
                    } else if (from != nullptr && compare_(n.key(), *from)) {
                        return -1;                  // before the start
                    }
                    if (level != 0)
                        return 1;                   // the index has done its work: step down
                    if (stopped)
                        return 1;
                    last.emplace(n.key());
                    if (!keep_going(f, const_cast<node&>(n).item(), returns_bool())) {
                        stopped = true;
                        return 1;
                    }
                    return -1;
                },
                0, at);
        }
    };

} // namespace snicholls

#endif // ts_moveables_lock_free_skip_list_hpp
