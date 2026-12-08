//
//  lock_free_hash_map.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - a lock-free hash map that grows without moving anything.
//
//  After: Ori Shalev and Nir Shavit, "Split-Ordered Lists: Lock-Free Extensible
//  Hash Tables" (JACM 2006), on Michael's list (harris_michael_list.hpp). Every
//  element lives in one lock-free list, sorted by its hash with the bits
//  reversed. In that order the elements of a bucket are contiguous, and when
//  the table doubles each bucket splits into two that are contiguous again. So
//  growing never moves an element: it only links one "dummy" node into the list
//  for each new bucket, where the bucket begins, and that is done lazily by the
//  first operation to use the bucket.
//
//  Here the dummies are the bucket array itself, not nodes it points to, so a
//  lookup goes from the array straight to the bucket's elements: one cache miss
//  fewer than the paper's layout. A bucket whose dummy another thread is still
//  linking is simply entered from the bucket it splits off, so no thread waits.
//

#ifndef ts_moveables_lock_free_hash_map_hpp
#define ts_moveables_lock_free_hash_map_hpp

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "harris_michael_list.hpp"

namespace snicholls
{
    namespace hazard_detail
    {
        inline std::size_t reverse_bits(std::size_t value) noexcept
        {
            std::uint64_t x = value;
            x = ((x >> 1) & 0x5555555555555555ull) | ((x & 0x5555555555555555ull) << 1);
            x = ((x >> 2) & 0x3333333333333333ull) | ((x & 0x3333333333333333ull) << 2);
            x = ((x >> 4) & 0x0f0f0f0f0f0f0f0full) | ((x & 0x0f0f0f0f0f0f0f0full) << 4);
            x = ((x >> 8) & 0x00ff00ff00ff00ffull) | ((x & 0x00ff00ff00ff00ffull) << 8);
            x = ((x >> 16) & 0x0000ffff0000ffffull) | ((x & 0x0000ffff0000ffffull) << 16);
            x = (x >> 32) | (x << 32);
            return static_cast<std::size_t>(x >> (64 - 8 * sizeof(std::size_t)));
        }

        // The position of the highest set bit; value is not zero
        inline unsigned floor_log2(std::size_t value) noexcept
        {
#if defined(__GNUC__) || defined(__clang__)
            return static_cast<unsigned>(8 * sizeof(unsigned long long) - 1 -
                                         static_cast<unsigned>(__builtin_clzll(static_cast<unsigned long long>(value))));
#else
            unsigned r = 0;
            for (unsigned step = 4 * sizeof(std::size_t); step != 0; step >>= 1)
                if ((value >> step) != 0) {
                    value >>= step;
                    r += step;
                }
            return r;
#endif
        }

        // What every node of a split-ordered list has: the link, and its place in the order. A dummy's order is
        // even and an element's odd, so they never compare equal.
        struct split_node : hazard_link<split_node> {
            std::atomic<marked_word> next{0};
            std::size_t order;

            explicit split_node(std::size_t o = 0) noexcept : order(o) {}
        };
    } // namespace hazard_detail

    // Moveable lock-free hash map.
    //
    // insert, insert_or_assign, erase, contains, find and visit are lock-free from any number of threads and
    // linearizable. The table doubles when it holds more than two elements per bucket; growing moves nothing
    // and stops nobody. It never shrinks.
    //
    // A value is never changed in place. insert_or_assign replaces the element with a new one in a single
    // step, so a reader sees the old value or the new one, whole. For a value that changes often (a counter, a
    // position), make it an atomic and change it through visit, which allocates nothing.
    //
    // An erased or replaced element is destroyed when no reader holds it, on the thread the domain's
    // Reclamation chooses.
    //
    // Hash must spread its low bits: the bucket is the hash modulo a power of two. Keys with the same hash share
    // a bucket for ever, however far the table grows.
    //
    // Hazard chooses the domain, as for treiber_stack: hazard_owned<> (the default) or hazard_static<>, each
    // with a Reclamation.
    //
    // Rule of zero: the class declares no special members. A move transfers the contents and leaves the source
    // empty and usable (it allocates the source's new table, so it can throw bad_alloc); it is unchecked: move
    // only a quiescent map. Not copyable.
    //
    // size() is one counter that every insert and erase writes, which is the one cache line writers share.
    template <typename Key, typename T, typename Hash = std::hash<Key>, typename KeyEqual = std::equal_to<Key>,
              typename Hazard = hazard_owned<>>
    class lock_free_hash_map {
        static_assert(std::is_nothrow_destructible_v<Key> && std::is_nothrow_destructible_v<T>,
                      "snicholls::lock_free_hash_map: Key and T must be nothrow destructible");

        using link = hazard_detail::split_node;
        using word = hazard_detail::marked_word;

        struct element : link {
            std::pair<const Key, T> item;

            template <typename K, typename... Args>
            element(std::size_t order, K&& key, Args&&... args)
                : link(order),
                  item(std::piecewise_construct, std::forward_as_tuple(std::forward<K>(key)),
                       std::forward_as_tuple(std::forward<Args>(args)...))
            {
            }
        };

        // Only elements are ever retired; a dummy lives as long as the table
        struct reclaim {
            void operator()(link* p) const noexcept { node_cache<element>::destroy(static_cast<element*>(p)); }
        };

        static bool is_element(const link& n) noexcept { return (n.order & 1u) != 0; }
        static std::size_t element_order(std::size_t hash) noexcept { return hazard_detail::reverse_bits(hash) | 1u; }
        static std::size_t dummy_order(std::size_t bucket) noexcept { return hazard_detail::reverse_bits(bucket); }

        // A bucket is its dummy node, in place, and whether that node is in the list yet
        struct bucket {
            enum : unsigned char { unused, starting, ready };
            link node;
            std::atomic<unsigned char> state{unused};
        };

        // The list, the buckets and the counts; and what moving and destroying them means, once. The bucket
        // array is in segments that double (the first holds first_segment buckets, each later one as many as
        // all before it), so it grows without ever moving a bucket, which other threads are reading and the
        // list links through.
        struct table {
            static constexpr unsigned first_bits = 4;
            static constexpr std::size_t first_segment = std::size_t(1) << first_bits;
            static constexpr unsigned segment_count = 8 * sizeof(std::size_t) - first_bits;
            static constexpr std::size_t most_buckets = std::size_t(1) << (8 * sizeof(std::size_t) - 2);
            static constexpr std::size_t load = 2;      // elements per bucket before the table doubles

            std::atomic<bucket*> segment[segment_count];
            alignas(hazard_detail::cache_line_size) std::atomic<std::size_t> buckets;
            alignas(hazard_detail::cache_line_size) std::atomic<std::size_t> count{0};

            explicit table(std::size_t initial = 16) : buckets(round_up(initial))
            {
                for (auto& s : segment)
                    s.store(nullptr, std::memory_order_relaxed);
                auto first = std::make_unique<bucket[]>(first_segment);
                first[0].state.store(bucket::ready, std::memory_order_relaxed);     // order 0: where the list begins
                segment[0].store(first.release(), std::memory_order_relaxed);
            }
            table(table&& other) : table() { swap(other); }
            table& operator=(table&& other)
            {
                if (this != &other) {
                    table taken(std::move(other));              // other is left empty
                    swap(taken);                                // and what this held goes with `taken`
                }
                return *this;
            }
            ~table()
            {
                // One list holds everything, from bucket 0's dummy; marked elements still linked are in it too.
                // The dummies are in the segments, freed below.
                bucket* first = segment[0].load(std::memory_order_relaxed);
                for (link* n = &first[0].node; n != nullptr;) {
                    link* next = hazard_detail::to_node<link>(n->next.load(std::memory_order_relaxed));
                    if (is_element(*n))
                        node_cache<element>::destroy(static_cast<element*>(n));
                    n = next;
                }
                for (auto& s : segment)
                    delete[] s.load(std::memory_order_relaxed);
            }

            void swap(table& other) noexcept
            {
                for (unsigned i = 0; i < segment_count; ++i) {
                    bucket* mine = segment[i].load(std::memory_order_relaxed);
                    segment[i].store(other.segment[i].load(std::memory_order_relaxed));
                    other.segment[i].store(mine);
                }
                const std::size_t b = buckets.load(std::memory_order_relaxed);
                buckets.store(other.buckets.load(std::memory_order_relaxed));
                other.buckets.store(b);
                const std::size_t c = count.load(std::memory_order_relaxed);
                count.store(other.count.load(std::memory_order_relaxed));
                other.count.store(c);
            }

            static std::size_t round_up(std::size_t n) noexcept
            {
                std::size_t p = 1;
                while (p < n && p < most_buckets)
                    p <<= 1;
                return p;
            }

            // The slot for bucket i, allocating its segment if this is the first use of it
            bucket& slot(std::size_t i)
            {
                unsigned s = 0;
                std::size_t offset = i;
                std::size_t size = first_segment;
                if (i >= first_segment) {
                    const unsigned top = hazard_detail::floor_log2(i);
                    s = top - first_bits + 1;
                    size = std::size_t(1) << top;
                    offset = i - size;
                }
                bucket* seg = segment[s].load(std::memory_order_acquire);
                if (seg == nullptr) {
                    auto fresh = std::make_unique<bucket[]>(size);
                    if (segment[s].compare_exchange_strong(seg, fresh.get()))
                        seg = fresh.release();      // otherwise another thread's segment is in seg
                }
                return seg[offset];
            }
        };

    public:
        using key_type = Key;
        using mapped_type = T;
        using value_type = std::pair<const Key, T>;
        using hasher = Hash;
        using key_equal = KeyEqual;
        using domain_type = typename Hazard::template domain<link, 2, reclaim>;

        lock_free_hash_map() = default;
        // Starts with this many buckets (rounded up to a power of two), for a map whose size is known
        explicit lock_free_hash_map(std::size_t buckets) : table_(buckets) {}

        // Inserts key with a T built from args. False, and nothing is built, if the key is already there.
        template <typename... Args>
        bool emplace(const Key& key, Args&&... args)
        {
            const std::size_t hash = hash_(key);
            const std::size_t order = element_order(hash);
            link& from = bucket_for(hash);
            auto& me = domain_.local();
            hazard_detail::search_slots<thread_type> slots(me);
            position at;
            element* n = nullptr;
            for (;;) {
                if (hazard_detail::marked_find(me, from.next, place(order, key), at)) {
                    if (n != nullptr)
                        node_cache<element>::destroy(n);
                    return false;
                }
                if (n == nullptr)
                    n = node_cache<element>::make(order, key, std::forward<Args>(args)...);
                if (hazard_detail::marked_link_in(at, static_cast<link*>(n))) {
                    added();
                    return true;
                }
            }
        }
        bool insert(const Key& key, const T& value) { return emplace(key, value); }
        bool insert(const Key& key, T&& value) { return emplace(key, std::move(value)); }

        // Inserts key with value, or replaces its value. True if the key was new. A replacement is one step:
        // the old element is removed and the new one linked in its place by a single compare-and-swap.
        template <typename V>
        bool insert_or_assign(const Key& key, V&& value)
        {
            const std::size_t hash = hash_(key);
            const std::size_t order = element_order(hash);
            link& from = bucket_for(hash);
            element* n = node_cache<element>::make(order, key, std::forward<V>(value));
            auto& me = domain_.local();
            hazard_detail::search_slots<thread_type> slots(me);
            position at;
            for (;;) {
                if (!hazard_detail::marked_find(me, from.next, place(order, key), at)) {
                    if (hazard_detail::marked_link_in(at, static_cast<link*>(n))) {
                        added();
                        return true;
                    }
                    continue;
                }
                // The old element's link takes the mark and the new element's address together: from that
                // instant the old one is gone and the new one follows it, in its place
                n->next.store(at.next, std::memory_order_relaxed);
                word next = at.next;
                const word successor = hazard_detail::to_word(static_cast<link*>(n));
                if (!at.cur->next.compare_exchange_strong(next, hazard_detail::with_mark(successor)))
                    continue;
                if (hazard_detail::marked_unlink(at, successor))
                    me.retire(at.cur);
                else
                    hazard_detail::marked_find(me, from.next, place(order, key), at);
                return false;
            }
        }

        // Removes key. False if it is not there.
        bool erase(const Key& key)
        {
            const std::size_t hash = hash_(key);
            const std::size_t order = element_order(hash);
            link& from = bucket_for(hash);
            auto& me = domain_.local();
            hazard_detail::search_slots<thread_type> slots(me);
            position at;
            for (;;) {
                if (!hazard_detail::marked_find(me, from.next, place(order, key), at))
                    return false;
                if (!hazard_detail::marked_remove(at))
                    continue;
                table_.count.fetch_sub(1, std::memory_order_relaxed);
                if (hazard_detail::marked_unlink(at, at.next))
                    me.retire(at.cur);
                else
                    hazard_detail::marked_find(me, from.next, place(order, key), at);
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

        // Calls f(const Key&, const T&) on every element, in no useful order. An element present for the whole
        // call is visited exactly once; one inserted, erased or replaced meanwhile may or may not be. Key must
        // be copyable.
        template <typename F>
        void for_each(F&& f) const
        {
            link& from = table_.slot(0).node;
            auto& me = domain_.local();
            hazard_detail::search_slots<thread_type> slots(me);
            position at;
            // To resume when a concurrent erase makes the walk start again: the order reached, and the keys
            // already visited at that order (more than one only when hashes collide)
            std::size_t reached = 0;
            std::vector<Key> seen;
            hazard_detail::marked_find(
                me, from.next,
                [&](const link& n) {
                    if (!is_element(n) || n.order < reached)
                        return -1;
                    const auto& item = static_cast<const element&>(n).item;
                    if (n.order == reached) {
                        for (const Key& k : seen)
                            if (equal_(k, item.first))
                                return -1;
                    } else {
                        reached = n.order;
                        seen.clear();
                    }
                    seen.push_back(item.first);
                    f(item.first, static_cast<const T&>(item.second));
                    return -1;
                },
                at);
        }

        // Snapshots: exact when no thread is inserting or erasing
        std::size_t size() const noexcept
        {
            const auto n = static_cast<std::ptrdiff_t>(table_.count.load(std::memory_order_relaxed));
            return n > 0 ? static_cast<std::size_t>(n) : 0;     // an erase may be counted before its insert
        }
        bool empty() const noexcept { return size() == 0; }
        std::size_t bucket_count() const noexcept { return table_.buckets.load(std::memory_order_relaxed); }

        // The map's hazard domain: for a hazard_reclaimer, or collect() before measuring memory
        const domain_type& domain() const noexcept { return domain_; }

    private:
        // mutable: a search unlinks the marked nodes it meets and fills in buckets, neither of which changes
        // the contents
        mutable table table_;
        domain_type domain_;
        Hash hash_{};
        KeyEqual equal_{};

        using thread_type = typename domain_type::thread_type;
        using position = hazard_detail::marked_position<link>;

        // Before, at or past the element (order, key). Elements with the same order (the same hash) and
        // another key count as before it, so a new key goes after all of them.
        auto place(std::size_t order, const Key& key) const
        {
            return [this, order, &key](const link& n) {
                if (n.order != order)
                    return n.order < order ? -1 : 1;
                return equal_(static_cast<const element&>(n).item.first, key) ? 0 : -1;
            };
        }

        template <typename Ref, typename F>
        bool visit_as(const Key& key, F& f) const
        {
            const std::size_t hash = hash_(key);
            const std::size_t order = element_order(hash);
            link& from = bucket_for(hash);
            auto& me = domain_.local();
            hazard_detail::search_slots<thread_type> slots(me);
            position at;
            if (!hazard_detail::marked_find(me, from.next, place(order, key), at))
                return false;
            f(static_cast<Ref>(const_cast<T&>(static_cast<element*>(at.cur)->item.second)));
            return true;
        }

        // The dummy that begins the bucket of a key with this hash
        link& bucket_for(std::size_t hash) const
        {
            return dummy(hash & (table_.buckets.load(std::memory_order_acquire) - 1));
        }

        link& dummy(std::size_t b) const
        {
            for (;;) {
                bucket& slot = table_.slot(b);
                unsigned char state = slot.state.load(std::memory_order_acquire);
                if (state == bucket::ready)
                    return slot.node;
                if (state == bucket::unused &&
                    slot.state.compare_exchange_strong(state, bucket::starting, std::memory_order_acquire)) {
                    start_bucket(b, slot);
                    return slot.node;
                }
                // Another thread is linking this bucket's dummy. Its elements are also reached from the bucket
                // it splits off (b without its top bit), by a longer walk: take that, and wait for nobody.
                // Bucket 0 is ready from the start, so this ends.
                b &= ~(std::size_t(1) << hazard_detail::floor_log2(b));
            }
        }

        // First use of bucket b, by the one thread that claimed it: link its dummy into the list, reached from
        // the bucket it splits off, which is started first if need be.
        void start_bucket(std::size_t b, bucket& slot) const
        {
            link& parent = dummy(b & ~(std::size_t(1) << hazard_detail::floor_log2(b)));
            const std::size_t order = dummy_order(b);
            slot.node.order = order;
            auto& me = domain_.local();
            hazard_detail::search_slots<thread_type> slots(me);
            position at;
            // Nothing else has this order, so the search only finds where it goes
            do {
                hazard_detail::marked_find(
                    me, parent.next, [order](const link& n) { return n.order < order ? -1 : 1; }, at);
            } while (!hazard_detail::marked_link_in(at, &slot.node));
            slot.state.store(bucket::ready, std::memory_order_release);
        }

        void added()
        {
            const std::size_t n = table_.count.fetch_add(1, std::memory_order_relaxed) + 1;
            std::size_t b = table_.buckets.load(std::memory_order_relaxed);
            if (n > b * table::load && b < table::most_buckets)
                table_.buckets.compare_exchange_strong(b, b * 2);
        }
    };

} // namespace snicholls

#endif // ts_moveables_lock_free_hash_map_hpp
