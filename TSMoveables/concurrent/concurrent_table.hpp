//
//  concurrent_table.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - a table of rows that any thread may update, and that never makes a thread wait.
//
//      struct position { std::int64_t security; double quantity, entry, last, pnl; };
//      struct book { double fx = 1; };                               // what every row depends on
//
//      concurrent_table<position, std::int64_t, book> table({.derive = [](position& p, const book& b) {
//          p.pnl = p.quantity * (p.last - p.entry) * b.fx;           // the rest of the row, from its inputs
//      }});
//
//      auto jpm = table.upsert(1001, position{1001, 500, 240.0, 240.0, 0});
//      table.update(jpm, [](position& p) { p.last = 251.5; });       // a row update: any thread, never waits
//      table.set<3>(jpm, 252.0);                                     // the same, one cell, by its column
//      table.update_params([](book& b) { b.fx = 1.52; });            // a column update: every row is derived again
//      position now = table.read(jpm);                               // a consistent copy: never waits, writes nothing
//
//      auto c = table.on_change([](const auto& change) {             // every change, in order for each row
//          change.for_each_changed([&](std::size_t column, const table_cell& was, const table_cell& is) { ... });
//      });
//
//  A row is anything concepts/table_row.hpp accepts: a struct, a tuple, an array, a vector, a row of another
//  library, a row whose shape is chosen at run time.
//
//  ------------------------------------------------------------------------------------------ how nobody waits
//
//  Each row has a gate, one word. A writer takes the row by changing the gate from free to held, with one
//  compare-exchange; it applies its change to a copy, derives the rest of the row, publishes the copy, and lets go.
//  A writer that finds the row held does not wait for it: it leaves its change on the gate, as the newest of a
//  list, and returns. The holder applies whatever has been left before it lets go, in the order it was left, with
//  one derivation and one notification for the lot. So three prices arriving at once for one security cost one
//  recalculation, and a writer is never held up by another writer: either it does the work, or the thread that is
//  already there does it for it.
//
//  Readers take no part in that. A row that can be copied byte for byte is published as a sequence number and
//  atomic words (as concurrent/seqlock.hpp does it): a reader copies the words and checks the number, and tries
//  again in the rare case a writer published in between. Any other row (one with a std::string or a std::vector
//  in it) is published as a new immutable copy behind an atomic pointer, reclaimed by hazard pointers: a reader
//  takes the copy that is current. Which of the two a table uses follows from the row type, at compile time.
//
//  A column update is not a lock on a column. What every row depends on (a portfolio's currency, an exchange
//  rate, a hedge ratio) is the table's parameters: one value, changed through a gate of its own, with a version.
//  Each row remembers the version it was derived with. When the parameters change, the thread that changed them
//  walks the rows and has each one derived again, through the row's own gate; a row update that arrives during
//  the walk derives with the parameters current at that moment, so the two can meet in either order and the row
//  comes out the same. A column whose values differ by row is the same walk with a change for each row:
//  update_each.
//
//  What "never waits" does not promise. A change left on a held row is applied when its holder gets to it, which
//  is at once unless the operating system has taken that thread off its core; the thread that left it is free in
//  any case. A reader of one row tries again if that row is published while it copies. A function you give the
//  table (a change, derive, a listener) runs on whichever thread applies it, so it must not block, and must not
//  throw: the table cannot give an exception back to a thread that has already returned.
//
//  ------------------------------------------------------------------------------------------------- listeners
//
//  on_change(f) is told of every publication of a row, on the thread that published it, before that row is let
//  go: so one row's changes arrive in order, and a listener that changes the same row again simply leaves its
//  change for the holder (itself) to apply next. It is given the row before and after, and can ask for the cells
//  that differ. A table that listens to a table is a listener that updates another table: link().
//
//  on_params(f) is told when the parameters have changed, before the rows are walked.
//
//  The whole state, for a listener that has just arrived or has fallen behind, is for_each() or snapshot(): each
//  row is exact, and a row's version says which changes it already includes.
//
//  ------------------------------------------------------------------------------------------------ the limits
//
//    - Rows are never removed in this version, and a table holds at most options::capacity rows (the rows
//      themselves are allocated 64 at a time, as they are needed).
//    - A snapshot is exact row by row, not one instant across rows.
//    - A change that finds its row held allocates one small node. The uncontended path allocates nothing for a
//      row that can be copied byte for byte.
//
//  C++20, with snicholls-core on the include path (for the row contract).
//

#ifndef ts_moveables_concurrent_table_hpp
#define ts_moveables_concurrent_table_hpp

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

#include "../concepts/table_row.hpp"
#include "../moveable/atomic_smart_ptr.hpp"
#include "lock_free_hash_map.hpp"

namespace snicholls {

// For a table whose rows depend on nothing but themselves
struct no_table_params {};

namespace table_detail {

// ---- how a value is published to readers ------------------------------------------------------------------------

// A value that can be copied byte for byte: a sequence number and atomic words. One writer at a time (the holder
// of the gate); readers copy and check, and write nothing.
template <typename T>
class in_place_store {
    static constexpr std::size_t words = (sizeof(T) + 7) / 8;

public:
    in_place_store() noexcept { publish(T{}); }

    void publish(const T& value) noexcept
    {
        std::uint64_t image[words] = {};
        std::memcpy(image, std::addressof(value), sizeof(T));
        const std::uint64_t s = seq_.load(std::memory_order_relaxed);
        seq_.store(s + 1, std::memory_order_relaxed);
        for (std::size_t i = 0; i < words; ++i)
            words_[i].store(image[i], std::memory_order_release);
        seq_.store(s + 2, std::memory_order_release);
    }

    // One attempt: false if a writer published meanwhile
    bool try_load(T& out, std::uint64_t& version) const noexcept
    {
        const std::uint64_t s0 = seq_.load(std::memory_order_acquire);
        if (s0 & 1u)
            return false;
        std::uint64_t image[words];
        for (std::size_t i = 0; i < words; ++i)
            image[i] = words_[i].load(std::memory_order_acquire);
        if (seq_.load(std::memory_order_relaxed) != s0)
            return false;
        std::memcpy(std::addressof(out), image, sizeof(T));
        version = s0 >> 1;
        return true;
    }

    T load(std::uint64_t* version = nullptr) const noexcept
    {
        T out;
        std::uint64_t v = 0;
        while (!try_load(out, v)) {
        }
        if (version != nullptr)
            *version = v;
        return out;
    }

    // How many times it has been published
    std::uint64_t version() const noexcept { return seq_.load(std::memory_order_acquire) >> 1; }

private:
    std::atomic<std::uint64_t> seq_{0};
    std::atomic<std::uint64_t> words_[words] = {};
};

// Any other value: each publication is a new immutable copy behind an atomic pointer
template <typename T>
class versioned_store {
    struct boxed {
        T value;
        std::uint64_t version;
    };

public:
    versioned_store() : current_(std::make_shared<boxed>(boxed{T{}, 1})) {}

    void publish(const T& value)
    {
        const std::uint64_t next = version_.load(std::memory_order_relaxed) + 1;
        current_.store(std::make_shared<boxed>(boxed{value, next}));
        version_.store(next, std::memory_order_release);
    }

    bool try_load(T& out, std::uint64_t& version) const
    {
        const std::shared_ptr<boxed> now = current_.load();
        out = now->value;
        version = now->version;
        return true;
    }

    T load(std::uint64_t* version = nullptr) const
    {
        const std::shared_ptr<boxed> now = current_.load();
        if (version != nullptr)
            *version = now->version;
        return now->value;
    }

    std::uint64_t version() const noexcept { return version_.load(std::memory_order_acquire); }

private:
    std::atomic<std::uint64_t> version_{1};
    moveable_atomic_shared_ptr<boxed> current_;
};

template <typename T>
inline constexpr bool stored_in_place_v = std::is_trivially_copyable_v<T> && std::is_default_constructible_v<T>;

template <typename T>
using store_for = std::conditional_t<stored_in_place_v<T>, in_place_store<T>, versioned_store<T>>;

// ---- a value changed by any thread, where nobody waits ----------------------------------------------------------

template <typename T>
class patched {
    struct node {
        node* next;
        std::function<void(T&)> change;
    };
    static constexpr std::uintptr_t free_ = 0, held_ = 1;       // any other value: held, and the newest change left

public:
    patched() = default;
    patched(const patched&) = delete;
    patched& operator=(const patched&) = delete;
    ~patched()
    {
        const std::uintptr_t g = gate_.load(std::memory_order_acquire);
        for (node* n = g > held_ ? reinterpret_cast<node*>(g) : nullptr; n != nullptr;) {
            node* next = n->next;
            delete n;
            n = next;
        }
    }

    const store_for<T>& store() const noexcept { return store_; }

    // Applies change(value). True if this thread applied it; false if the value was held, and the change was left
    // for its holder. Whoever applies it then calls finish(value) before publishing, and published(before, after,
    // version) after, for each publication. Neither may throw.
    template <typename Change, typename Finish, typename Published>
    bool update(Change&& change, Finish&& finish, Published&& published)
    {
        node* mine = nullptr;
        std::uintptr_t g = gate_.load(std::memory_order_acquire);
        for (;;) {
            if (g == free_) {
                if (gate_.compare_exchange_weak(g, held_, std::memory_order_acq_rel, std::memory_order_acquire))
                    break;
                continue;
            }
            if (mine == nullptr)
                mine = new node{nullptr, std::function<void(T&)>(std::forward<Change>(change))};
            mine->next = g == held_ ? nullptr : reinterpret_cast<node*>(g);
            if (gate_.compare_exchange_weak(g, reinterpret_cast<std::uintptr_t>(mine), std::memory_order_acq_rel,
                                            std::memory_order_acquire))
                return false;
        }
        // Held by this thread. (If the change was put in a node and the gate came free before it could be left,
        // it is in the node.)
        if (mine != nullptr) {
            run([&](T& value) { mine->change(value); }, finish, published);
            delete mine;
        } else {
            run(change, finish, published);
        }
        return true;
    }

    // The same, but only if the value is free at this moment: nothing is left, and nothing is done, if it is held.
    // For a writer that has somewhere cheaper to leave its change. True if it was applied.
    template <typename Change, typename Finish, typename Published>
    bool try_update(Change&& change, Finish&& finish, Published&& published)
    {
        std::uintptr_t g = free_;
        if (!gate_.compare_exchange_strong(g, held_, std::memory_order_acq_rel, std::memory_order_acquire))
            return false;
        run(change, finish, published);
        return true;
    }

    // The same, but only if the value is free and still at that version: for a writer that must not overwrite a
    // change newer than what it read. False, and nothing is done, otherwise.
    template <typename Change, typename Finish, typename Published>
    bool update_if_unchanged(std::uint64_t version, Change&& change, Finish&& finish, Published&& published)
    {
        std::uintptr_t g = free_;
        if (!gate_.compare_exchange_strong(g, held_, std::memory_order_acq_rel, std::memory_order_acquire))
            return false;
        if (store_.version() != version) {
            run([](T&) {}, finish, published, false);
            return false;
        }
        run(change, finish, published);
        return true;
    }

private:
    // The gate is held by this thread. Applies the change, and whatever has been left, until nothing is left.
    template <typename Change, typename Finish, typename Published>
    void run(Change&& change, Finish&& finish, Published&& published, bool apply = true) noexcept
    {
        T value = store_.load();                    // nobody else publishes while the gate is held
        bool first = true;
        for (;;) {
            bool any = false;
            const T before = value;
            if (first && apply) {
                change(value);
                any = true;
            }
            first = false;

            // What has been left, oldest first
            // (Usually nothing: then the gate is only read. A change left after this is seen when the gate is let go.)
            const std::uintptr_t taken = gate_.load(std::memory_order_acquire) == held_
                                             ? held_
                                             : gate_.exchange(held_, std::memory_order_acq_rel);
            node* newest = taken > held_ ? reinterpret_cast<node*>(taken) : nullptr;
            node* oldest = nullptr;
            while (newest != nullptr) {
                node* next = newest->next;
                newest->next = oldest;
                oldest = newest;
                newest = next;
            }
            while (oldest != nullptr) {
                node* next = oldest->next;
                oldest->change(value);
                delete oldest;
                oldest = next;
                any = true;
            }

            if (any) {
                finish(value);
                store_.publish(value);
                published(before, std::as_const(value), store_.version());
            }

            std::uintptr_t expected = held_;
            if (gate_.compare_exchange_strong(expected, free_, std::memory_order_acq_rel, std::memory_order_acquire))
                return;
            // more was left meanwhile: go round again
        }
    }

    std::atomic<std::uintptr_t> gate_{free_};
    store_for<T> store_;
};

// Whether two rows differ in one column: by the cells themselves where they can be compared, else by their values
template <typename Row>
bool cell_differs(const Row& a, const Row& b, std::size_t column)
{
    bool differs = false;
    row_visit(a, column, [&](const auto& x) {
        row_visit(b, column, [&](const auto& y) {
            if constexpr (std::is_same_v<decltype(x), decltype(y)> && std::equality_comparable<std::remove_cvref_t<decltype(x)>>)
                differs = !(x == y) && (x == x || y == y);      // NaN to NaN is no change
            else
                differs = !(to_cell(x) == to_cell(y));
        });
    });
    return differs;
}

} // namespace table_detail

// A listener's connection. Copyable; disconnect() stops the calls (one already running may finish).
class table_connection {
public:
    table_connection() noexcept = default;
    explicit table_connection(std::shared_ptr<std::atomic<bool>> alive) noexcept : alive_(std::move(alive)) {}
    void disconnect() noexcept
    {
        if (alive_ != nullptr)
            alive_->store(false, std::memory_order_release);
    }
    bool connected() const noexcept { return alive_ != nullptr && alive_->load(std::memory_order_acquire); }

private:
    std::shared_ptr<std::atomic<bool>> alive_;
};

// A row's place in its table: stable for the life of the table. Find it once, then update through it.
struct table_handle {
    std::size_t slot = static_cast<std::size_t>(-1);
    friend constexpr bool operator==(table_handle, table_handle) noexcept = default;
};

// One publication of one row, as a listener sees it
template <typename Row, typename Key>
struct table_change {
    table_handle row;                               // which row
    const Key& key;
    const Row& before;
    const Row& after;
    std::uint64_t version;                          // of this row: it grows by one with each publication
    bool inserted;                                  // the row is new: `before` is an empty row

    bool changed(std::size_t column) const { return table_detail::cell_differs(before, after, column); }

    // f(column, was, is) for each cell that differs, as run-time values
    template <typename F>
    void for_each_changed(F&& f) const
    {
        const std::size_t n = row_columns(after);
        for (std::size_t c = 0; c < n; ++c)
            if (inserted || changed(c))
                f(c, row_get(before, c), row_get(after, c));
    }
};

template <typename Row, typename Key = std::size_t, typename Params = no_table_params, typename Hash = std::hash<Key>,
          typename KeyEqual = std::equal_to<Key>>
    requires table_row_type<Row> && std::default_initializable<Row> && std::copyable<Row> && std::copyable<Key> &&
             std::default_initializable<Params> && std::copyable<Params>
class concurrent_table {
public:
    using row_type = Row;
    using key_type = Key;
    using params_type = Params;
    using handle = table_handle;
    using change = table_change<Row, Key>;

    static constexpr std::size_t chunk_rows = 64;
    // Whether rows are published in place (copied byte for byte) or as immutable copies
    static constexpr bool rows_in_place = table_detail::stored_in_place_v<Row>;

    struct options {
        // The rest of a row, from its inputs and the table's parameters. It must give the same answer for the
        // same inputs (it is run again whenever either changes), and must not throw.
        std::function<void(Row&, const Params&)> derive = nullptr;
        // The same, for a row whose derivation needs its key (a row of a matrix needs to know which row it is).
        // Give one or the other.
        std::function<void(const Key&, Row&, const Params&)> derive_with_key = nullptr;
        // The most rows the table can hold
        std::size_t capacity = std::size_t{1} << 20;
    };

    concurrent_table() : concurrent_table(options{}) {}
    explicit concurrent_table(options o)
        : options_(std::move(o)), chunk_count_((options_.capacity + chunk_rows - 1) / chunk_rows),
          chunks_(std::make_unique<std::atomic<chunk*>[]>(chunk_count_))
    {
        for (std::size_t i = 0; i < chunk_count_; ++i)
            chunks_[i].store(nullptr, std::memory_order_relaxed);
    }
    concurrent_table(const concurrent_table&) = delete;
    concurrent_table& operator=(const concurrent_table&) = delete;
    ~concurrent_table()
    {
        for (std::size_t i = 0; i < chunk_count_; ++i)
            delete chunks_[i].load(std::memory_order_relaxed);
        for (listener<change>* l = row_listeners_.load(std::memory_order_relaxed); l != nullptr;) {
            auto* next = l->next;
            delete l;
            l = next;
        }
        for (listener<Params>* l = params_listeners_.load(std::memory_order_relaxed); l != nullptr;) {
            auto* next = l->next;
            delete l;
            l = next;
        }
    }

    // ---- rows -------------------------------------------------------------------------------------------------

    // How many rows
    std::size_t size() const noexcept { return live_.load(std::memory_order_acquire); }

    std::optional<handle> find(const Key& key) const
    {
        const std::optional<std::size_t> slot = index_.find(key);
        return slot ? std::optional<handle>(handle{*slot}) : std::nullopt;
    }

    // Puts the row in, or replaces the one with that key. Returns its handle; nullopt if the table is full.
    std::optional<handle> upsert(const Key& key, const Row& row)
    {
        if (const auto h = find(key)) {
            update(*h, [row](Row& r) { r = row; });
            return h;
        }
        const std::size_t slot = next_.fetch_add(1, std::memory_order_acq_rel);
        if (slot >= chunk_count_ * chunk_rows) {
            next_.fetch_sub(1, std::memory_order_acq_rel);
            return std::nullopt;
        }
        entry& e = at(slot, true);
        e.key = key;
        // Not yet in the index: nobody else can reach it, so this is applied here, now
        e.cell.update([&](Row& r) { r = row; }, finish_for(e), [](const Row&, const Row&, std::uint64_t) {});
        if (!index_.emplace(key, slot)) {
            // Another thread put the same key in first: this place stays empty, and the row goes to theirs
            const auto h = find(key);
            update(*h, [row](Row& r) { r = row; });
            return h;
        }
        e.live.store(true, std::memory_order_release);
        live_.fetch_add(1, std::memory_order_acq_rel);
        // The parameters may have changed, and the rows been walked, while this one was on its way in
        if (e.derived_with.load(std::memory_order_acquire) < params_.store().version())
            e.cell.update([](Row&) {}, finish_for(e), [](const Row&, const Row&, std::uint64_t) {});
        if (row_listeners_.load(std::memory_order_acquire) != nullptr) {
            const Row empty{};
            std::uint64_t version = 0;
            const Row now = e.cell.store().load(&version);
            tell(row_listeners_, change{handle{slot}, e.key, empty, now, version, true});
        }
        return handle{slot};
    }

    // Takes the next place and leaves it empty: no row, no key, never found and never visited. For a table that
    // must give its rows the same handles as another (a copy of a table that has an empty place of its own, left
    // when two threads put the same new key in at once). nullopt if the table is full.
    std::optional<handle> reserve()
    {
        const std::size_t slot = next_.fetch_add(1, std::memory_order_acq_rel);
        if (slot >= chunk_count_ * chunk_rows) {
            next_.fetch_sub(1, std::memory_order_acq_rel);
            return std::nullopt;
        }
        at(slot, true);
        return handle{slot};
    }

    // A row update. change(row) is applied to the row, the rest of the row is derived, and listeners are told:
    // by this thread, or, if another thread holds the row at this moment, by that thread, and this one does not
    // wait. False if there is no such row.
    template <typename Change>
        requires std::invocable<Change&, Row&>
    bool update(handle h, Change&& change_row)
    {
        entry* e = find_entry(h);
        if (e == nullptr)
            return false;
        e->cell.update(std::forward<Change>(change_row), finish_for(*e), published_for(*e, h));
        return true;
    }
    template <typename Change>
        requires std::invocable<Change&, Row&>
    bool update(const Key& key, Change&& change_row)
    {
        const auto h = find(key);
        return h && update(*h, std::forward<Change>(change_row));
    }

    // A change with a name. An event is any type, and what it does to a row is a function beside the row's type,
    // found by the types of its arguments:
    //
    //      struct price_tick { double price; };
    //      void on_event(position& p, const price_tick& t) { p.last = t.price; }
    //
    //      table.process_event(jpm, price_tick{251.5});        // one row; or by its key
    //      table.process_event(end_of_day{});                  // every row
    //
    // It is update() with the change found by the event's type: a new kind of input is a new type and a function,
    // and nothing here changes. An event with no on_event for the row does not compile.
    template <typename Event>
        requires requires(Row& row, const Event& e) { on_event(row, e); }
    bool process_event(handle h, const Event& event)
    {
        return update(h, [event](Row& row) { on_event(row, event); });
    }
    template <typename Event>
        requires requires(Row& row, const Event& e) { on_event(row, e); } && (!std::same_as<Key, handle>)
    bool process_event(const Key& key, const Event& event)
    {
        const auto h = find(key);
        return h && process_event(*h, event);
    }
    template <typename Event>
        requires requires(Row& row, const Event& e) { on_event(row, e); }
    void process_event(const Event& event)
    {
        update_each([event](const Key&, Row& row) { on_event(row, event); });
    }

    // A row update only if no thread holds the row at this moment: applied by this thread and true, or nothing
    // is done and nothing is left, and false (also if there is no such row). For a writer that has somewhere
    // cheaper to leave its change than the row's gate.
    template <typename Change>
        requires std::invocable<Change&, Row&>
    bool try_update(handle h, Change&& change_row)
    {
        entry* e = find_entry(h);
        return e != nullptr && e->cell.try_update(std::forward<Change>(change_row), finish_for(*e), published_for(*e, h));
    }

    // One cell, by its column at compile time
    template <std::size_t I, typename V>
    bool set(handle h, V&& value)
    {
        return update(h, [v = std::forward<V>(value)](Row& r) { row_cell<I>(r) = v; });
    }

    // One cell, by its column at run time. False if there is no such row or column, or the column's type cannot
    // hold the value exactly.
    bool set(handle h, std::size_t column, const table_cell& value)
    {
        const entry* e = find_entry(h);
        if (e == nullptr)
            return false;
        Row probe = e->cell.store().load();
        if (!row_set(probe, column, value))
            return false;
        return update(h, [column, value](Row& r) { row_set(r, column, value); });
    }

    // One cell, by its column at run time, with the cell itself: change is called with a reference to it (an
    // overloaded set, or a generic lambda)
    template <typename Change>
    bool visit(handle h, std::size_t column, Change&& change_cell)
    {
        return update(h, [column, f = std::forward<Change>(change_cell)](Row& r) mutable { row_visit(r, column, f); });
    }

    // The key a row was put in under; nullopt for an unknown handle
    std::optional<Key> key(handle h) const
    {
        const entry* e = find_entry(h);
        return e != nullptr && e->live.load(std::memory_order_acquire) ? std::optional<Key>(e->key) : std::nullopt;
    }

    // A consistent copy of the row. It never waits. (An unknown handle gives an empty row.)
    Row read(handle h, std::uint64_t* version = nullptr) const
    {
        const entry* e = find_entry(h);
        if (e == nullptr)
            return Row{};
        return e->cell.store().load(version);
    }
    std::optional<Row> read(const Key& key) const
    {
        const auto h = find(key);
        return h ? std::optional<Row>(read(*h)) : std::nullopt;
    }

    // How many times the row has been published: what a listener compares to know what it has seen
    std::uint64_t version(handle h) const
    {
        const entry* e = find_entry(h);
        return e == nullptr ? 0 : e->cell.store().version();
    }

    // ---- columns ----------------------------------------------------------------------------------------------

    Params params(std::uint64_t* version = nullptr) const { return params_.store().load(version); }

    // A column update through what every row depends on: change(params) is applied, and every row is derived
    // again, by this thread or, if another thread is changing the parameters at this moment, by that one.
    template <typename Change>
        requires std::invocable<Change&, Params&>
    void update_params(Change&& change_params)
    {
        params_.update(
            std::forward<Change>(change_params), [](Params&) {},
            [this](const Params&, const Params& now, std::uint64_t version) {
                tell(params_listeners_, now);
                refresh(version);
            });
    }
    void set_params(const Params& p)
    {
        update_params([p](Params& current) { current = p; });
    }

    // A column update with a change for each row: change(key, row) is applied to every row, through the row's
    // own gate. Rows put in while it runs may or may not be included.
    template <typename Change>
        requires std::invocable<Change&, const Key&, Row&>
    void update_each(Change change_row)
    {
        const std::size_t end = next_.load(std::memory_order_acquire);
        for (std::size_t slot = 0; slot < end; ++slot) {
            entry* e = live_entry(slot);
            if (e != nullptr)
                e->cell.update([&key = e->key, change_row](Row& r) mutable { change_row(key, r); }, finish_for(*e),
                               published_for(*e, handle{slot}));
        }
    }

    // ---- the whole table ----------------------------------------------------------------------------------------

    // f(handle, key, row) for every row: each row exact, the rows not one instant
    template <typename F>
    void for_each(F&& f) const
    {
        const std::size_t end = next_.load(std::memory_order_acquire);
        for (std::size_t slot = 0; slot < end; ++slot) {
            const entry* e = live_entry(slot);
            if (e != nullptr)
                f(handle{slot}, e->key, e->cell.store().load());
        }
    }

    struct snapshot_row {
        table_handle row;
        Key key;
        Row value;
        std::uint64_t version;
    };
    std::vector<snapshot_row> snapshot() const
    {
        std::vector<snapshot_row> out;
        out.reserve(size());
        const std::size_t end = next_.load(std::memory_order_acquire);
        for (std::size_t slot = 0; slot < end; ++slot) {
            const entry* e = live_entry(slot);
            if (e == nullptr)
                continue;
            std::uint64_t version = 0;
            Row value = e->cell.store().load(&version);
            out.push_back(snapshot_row{handle{slot}, e->key, std::move(value), version});
        }
        return out;
    }

    // A fetch of the whole table from somewhere slow (a database) must not undo what arrived meanwhile. Take a
    // mark before the fetch begins; merge the fetched rows with it afterwards. A row that has been published since
    // the mark keeps what it has, and is counted in `yielded`.
    struct fetch_mark {
        std::vector<std::uint64_t> versions;        // by slot
    };
    struct merge_report {
        std::size_t written = 0, inserted = 0, yielded = 0, refused = 0;
    };
    fetch_mark mark() const
    {
        fetch_mark m;
        const std::size_t end = next_.load(std::memory_order_acquire);
        m.versions.resize(end);
        for (std::size_t slot = 0; slot < end; ++slot) {
            const entry* e = live_entry(slot);
            m.versions[slot] = e == nullptr ? 0 : e->cell.store().version();
        }
        return m;
    }
    template <typename Rows>
    merge_report merge(const fetch_mark& since, const Rows& rows)
    {
        merge_report report;
        for (const auto& [key, row] : rows) {
            const auto h = find(key);
            if (!h) {
                if (upsert(key, row))
                    ++report.inserted;
                else
                    ++report.refused;               // the table is full
                continue;
            }
            entry* e = find_entry(*h);
            const bool known = h->slot < since.versions.size();
            if (known && e->cell.update_if_unchanged(
                             since.versions[h->slot], [&row = row](Row& r) { r = row; }, finish_for(*e),
                             published_for(*e, *h)))
                ++report.written;
            else
                ++report.yielded;                   // newer than the fetch: it keeps what it has
        }
        return report;
    }

    // ---- listeners ----------------------------------------------------------------------------------------------

    // f(change) for every publication of a row, on the thread that published it, in order for each row
    table_connection on_change(std::function<void(const change&)> f) { return listen(row_listeners_, std::move(f)); }
    // f(params) when the parameters have changed, before the rows are derived again
    table_connection on_params(std::function<void(const Params&)> f)
    {
        return listen(params_listeners_, std::move(f));
    }

private:
    struct entry {
        table_detail::patched<Row> cell;
        std::atomic<std::uint64_t> derived_with{0}; // the parameters' version the row was last derived with
        std::atomic<bool> live{false};
        Key key{};
    };
    struct chunk {
        std::array<entry, chunk_rows> rows;
    };
    template <typename Event>
    struct listener {
        std::function<void(const Event&)> call;
        std::shared_ptr<std::atomic<bool>> alive;
        listener* next;
    };

    entry& at(std::size_t slot, bool create)
    {
        std::atomic<chunk*>& place = chunks_[slot / chunk_rows];
        chunk* c = place.load(std::memory_order_acquire);
        if (c == nullptr && create) {
            auto made = std::make_unique<chunk>();
            if (place.compare_exchange_strong(c, made.get(), std::memory_order_acq_rel, std::memory_order_acquire))
                c = made.release();
        }
        return c->rows[slot % chunk_rows];
    }
    entry* find_entry(handle h) const
    {
        if (h.slot >= next_.load(std::memory_order_acquire) || h.slot >= chunk_count_ * chunk_rows)
            return nullptr;
        chunk* c = chunks_[h.slot / chunk_rows].load(std::memory_order_acquire);
        if (c == nullptr)
            return nullptr;
        return &c->rows[h.slot % chunk_rows];
    }
    // For walking the table: only a place whose row is in the index
    entry* live_entry(std::size_t slot) const
    {
        entry* e = find_entry(handle{slot});
        return e != nullptr && e->live.load(std::memory_order_acquire) ? e : nullptr;
    }

    // Before a row is published: the rest of it, from the parameters current now
    auto finish_for(entry& e)
    {
        return [this, &e](Row& row) {
            std::uint64_t version = 0;
            const Params p = params_.store().load(&version);
            if (options_.derive)
                options_.derive(row, p);
            else if (options_.derive_with_key)
                options_.derive_with_key(e.key, row, p);
            e.derived_with.store(version, std::memory_order_release);
        };
    }
    auto published_for(entry& e, handle h)
    {
        return [this, &e, h](const Row& before, const Row& after, std::uint64_t version) {
            if (row_listeners_.load(std::memory_order_acquire) != nullptr)
                tell(row_listeners_, change{h, e.key, before, after, version, false});
        };
    }

    // Every row that was derived with older parameters is derived again
    void refresh(std::uint64_t params_version)
    {
        const std::size_t end = next_.load(std::memory_order_acquire);
        for (std::size_t slot = 0; slot < end; ++slot) {
            entry* e = live_entry(slot);
            if (e != nullptr && e->derived_with.load(std::memory_order_acquire) < params_version)
                e->cell.update([](Row&) {}, finish_for(*e), published_for(*e, handle{slot}));
        }
    }

    template <typename Event>
    table_connection listen(std::atomic<listener<Event>*>& head, std::function<void(const Event&)> f)
    {
        auto alive = std::make_shared<std::atomic<bool>>(true);
        auto* l = new listener<Event>{std::move(f), alive, head.load(std::memory_order_acquire)};
        while (!head.compare_exchange_weak(l->next, l, std::memory_order_acq_rel, std::memory_order_acquire)) {
        }
        return table_connection(std::move(alive));
    }
    template <typename Event>
    static void tell(const std::atomic<listener<Event>*>& head, const Event& event)
    {
        for (const listener<Event>* l = head.load(std::memory_order_acquire); l != nullptr; l = l->next)
            if (l->alive->load(std::memory_order_acquire))
                l->call(event);
    }

    options options_;
    std::size_t chunk_count_;
    std::unique_ptr<std::atomic<chunk*>[]> chunks_;
    std::atomic<std::size_t> next_{0};              // the next place to give out
    std::atomic<std::size_t> live_{0};
    lock_free_hash_map<Key, std::size_t, Hash, KeyEqual> index_;
    table_detail::patched<Params> params_;
    std::atomic<listener<change>*> row_listeners_{nullptr};
    std::atomic<listener<Params>*> params_listeners_{nullptr};
};

// A table that listens to a table: map(change, target) is called for every publication of a row of `source`, and
// updates `target`. Both tables must outlive the connection.
template <typename Source, typename Target, typename Map>
table_connection link(Source& source, Target& target, Map map)
{
    return source.on_change([&target, map = std::move(map)](const typename Source::change& c) mutable { map(c, target); });
}

} // namespace snicholls

#endif /* ts_moveables_concurrent_table_hpp */
