//
//  concurrent_tree.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - a tree whose shape is a list of types, that any thread may update, and that never makes
//  a thread wait.
//
//      struct book     { double value = 0;                    bool operator==(const book&) const = default; };
//      struct currency { double fx = 1, local = 0, value = 0; bool operator==(const currency&) const = default; };
//      struct stock    { double quantity = 0, last = 0, fx = 1, local = 0, value = 0;
//                        bool operator==(const stock&) const = default; };
//
//      struct rules {
//          void down(const currency& c, stock& s) const { s.fx = c.fx; }              // what a child takes from its parent
//          void derive(stock& s) const { s.local = s.quantity * s.last; s.value = s.local * s.fx; }
//          void up(currency& c, const stock& was, const stock& is) const              // what a parent sums
//          { c.local += is.local - was.local; c.value += is.value - was.value; }
//          void up(book& b, const currency& was, const currency& is) const { b.value += is.value - was.value; }
//      };
//
//      using shape = tree_schema<child_of<book, book>,                 // a root is its own parent
//                                child_of<currency, book>,
//                                child_of<stock, currency>>;
//      concurrent_tree<shape, rules> tree;
//
//      auto fund = *tree.add<book>(1, {});
//      auto aud  = *tree.add<currency>(fund, 36, {.fx = 0.65});
//      auto bhp  = *tree.add<stock>(aud, 1001, {.quantity = 500});
//      tree.update(bhp, [](stock& s) { s.last = 45.10; });     // a row update: any thread, never waits
//      tree.update(aud, [](currency& c) { c.fx = 0.66; });     // a column update: every stock under AUD follows
//      book now = tree.read(fund);                             // already has both
//      auto [b, c, s] = tree.path(bhp);                        // the row and its ancestors: the tree as a table
//
//  ------------------------------------------------------------------------------------------------- the shape
//
//  tree_schema<child_of<Child, Parent>...> names every kind of node once, with the kind it hangs from. A kind
//  that is its own parent is a root. Everything else follows from the list, at compile time: a stock can be added
//  only under a currency, parent(stock) is a currency, path(stock) is (book, currency, stock). A kind named twice,
//  or a parent that is not in the list, does not compile.
//
//  ---------------------------------------------------------------------------------------------- no pointers
//
//  Each kind is one concurrent_table: a level of the tree is a table, and can be read as one. A node is a
//  node_id<Kind>, the 32-bit number of its row. A node's parent is a number beside its row, and a parent's
//  children of one kind are a chain of numbers. Nothing in the tree points at anything; the rows themselves are
//  where concurrent_table keeps them, 64 to a block.
//
//  ------------------------------------------------------------------------------------------------- the rules
//
//  Rules is a type with any of these members, for any of the kinds. Each is found at compile time, and a kind or
//  a relation without one costs nothing.
//
//      void down(const Parent&, Child&) const    copies into a child what it takes from its parent (an exchange
//                                                rate, the price of the underlying). It is run when the parent
//                                                changes and when the child is added. It must only copy: what it
//                                                writes may depend on the parent alone.
//      void derive(Kind&) const                  computes the rest of a row from its inputs, after every change
//      void up(Parent&, const Child& was, const Child& is) const
//                                                moves a parent by the difference a child's change made: a sum
//                                                stays right whichever order the changes arrive in
//
//      auto sums(const Parent&) const            names the columns `up` adds to, as members:
//                                                    return std::tuple{&currency::local, &currency::value};
//                                                With it, a thread that finds the parent held does not leave a
//                                                change there: it adds its differences to the parent's waiting
//                                                sums, a few atomic additions, and goes; whoever holds the parent
//                                                puts everything that is waiting into the row at once. So the
//                                                nodes every tick ends on (a currency, the root) take many ticks
//                                                in one publication, and no thread is slowed by them. `up` for
//                                                that parent may then change only those columns.
//      void clear(Kind&) const                   forgets what `up` has summed into a row. clone() uses it: see
//                                                there. Not needed where sums() is given: those columns are it.
//
//  A change moves through the tree by itself. A stock's price changes: its options take the price (down), each is
//  derived, each moves the stock by its difference (up), the stock moves its currency, the currency the book. What
//  a relation's `up` leaves alone goes no further: a profit in the security's currency is summed into the
//  currency node and stops there, the profit in the portfolio's currency goes on to the root.
//
//  Nothing is walked that need not be. Before a parent's change is taken down, `down` is tried on two empty
//  children, with the parent as it was and as it is: if they come out equal, the parent changed nothing a child
//  takes, and no child is touched. Before a child's change is taken up, `up` is tried on an empty parent: if it
//  is left empty, the difference is nothing. So a tick on one stock costs its own chain to the root, not its
//  siblings. This is why every row has operator==.
//
//  --------------------------------------------------------------------------------------- how nobody waits
//
//  As in concurrent_table: a row has a gate; a writer that finds it held leaves its change and returns. A child
//  that follows its parent reads the parent inside its own gate, so two changes of a parent meeting at one child
//  end, in either order, on the newer. A parent is moved by differences, which add up in any order.
//
//  ------------------------------------------------------------------------------------------------ the limits
//
//    - Nodes are never removed and never change parent, and each kind holds at most `capacity` nodes.
//    - A read is exact for its row. A path, or a parent and its children, are not one instant: between a child's
//      change and the moment its parent has it there is a moment, on the thread that is carrying it up.
//    - derive of an empty row must leave it empty: a node is in its table an instant before it has its row.
//    - Sums in floating point are moved by differences, so they carry the rounding of every difference. Sums
//      that must be exact are integers (or core's decimal).
//    - Rules must not block and must not throw: they run on whichever thread applies the change.
//
//  C++20, with snicholls-core on the include path.
//

#ifndef ts_moveables_concurrent_tree_hpp
#define ts_moveables_concurrent_tree_hpp

#include <algorithm>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

#include <snicholls/core/meta/type_list.hpp>
#include <snicholls/core/meta/type_name.hpp>
#include <snicholls/core/meta/type_tree.hpp>

#include "concurrent_table.hpp"

namespace snicholls {

// The shape of a tree is snicholls-core's (meta/type_tree.hpp), under the same names here: child_of<Child, Parent>
// (child_of<T, T> makes T a root), tree_schema<Relations...>, node<Kind, Children...> with tree_of<Root, ...> for a
// tree written as it is drawn, tree_chain<A, B, C> for one line of descent, and node_id<Kind>, the number of a
// node's row with its kind in its type.
using meta::child_of;
using meta::node;
using meta::node_id;
using meta::tree_chain;
using meta::tree_of;
using meta::tree_schema;

// The name of a kind, for anything that shows or sends one (the JSON records of tree_stream.hpp): the type's name
// as the compiler spells it, unless it is specialised:
//     template <> inline constexpr std::string_view snicholls::tree_kind_name<stock> = "stock";
template <typename Kind>
inline constexpr std::string_view tree_kind_name = snicholls::type_name<Kind>();

// For a tree that only holds its rows
struct no_tree_rules {};

namespace tree_detail {

template <typename Kind>
concept has_key_type = requires { typename Kind::key_type; };
template <typename Kind>
struct key_of : std::type_identity<std::uint64_t> {};
template <has_key_type Kind>
struct key_of<Kind> : std::type_identity<typename Kind::key_type> {};

template <typename Rules, typename Parent, typename Child>
concept has_down = requires(const Rules& r, const Parent& p, Child& c) { r.down(p, c); };
template <typename Rules, typename Parent, typename Child>
concept has_up = requires(const Rules& r, Parent& p, const Child& c) { r.up(p, c, c); };
template <typename Rules, typename Kind>
concept has_derive = requires(const Rules& r, Kind& k) { r.derive(k); };
template <typename Rules, typename Kind>
concept has_clear = requires(const Rules& r, Kind& k) { r.clear(k); };
template <typename Rules, typename Kind>
concept has_sums = requires(const Rules& r, const Kind& k) { r.sums(k); };

// The columns a kind's rules name as sums: what each holds, and somewhere any thread can add to one
template <typename Member>
struct member_value;
template <typename Value, typename Kind>
struct member_value<Value Kind::*> : std::type_identity<Value> {};

template <typename Members>
struct sums_of;
template <typename... Members>
struct sums_of<std::tuple<Members...>> {
    static_assert((std::is_arithmetic_v<typename member_value<Members>::type> && ...),
                  "snicholls::concurrent_tree: a column named in sums() must be a number");
    using values = std::tuple<typename member_value<Members>::type...>;
    using waiting = std::tuple<std::atomic<typename member_value<Members>::type>...>;
};

template <typename Value>
void add_to(std::atomic<Value>& total, Value by) noexcept
{
    if constexpr (std::is_integral_v<Value>) {
        total.fetch_add(by);
    } else {
        Value now = total.load();
        while (!total.compare_exchange_weak(now, now + by)) {
        }
    }
}

// What has been added to a node's sums and not yet put in its row. On a cache line of its own: the nodes every
// thread adds to are few, and next to each other.
template <typename Waiting>
struct alignas(64) waiting_sums {
    std::atomic<bool> asked{false};                      // a thread has undertaken to put them in the row
    Waiting sums{};
};

// Slots of T made 64 at a time, the first time one of them is wanted
template <typename T>
class made_when_wanted {
    static constexpr std::size_t block = 64;
    struct chunk {
        T at[block];
    };

public:
    explicit made_when_wanted(std::size_t capacity)
        : count_((capacity + block - 1) / block), chunks_(std::make_unique<std::atomic<chunk*>[]>(count_))
    {
        for (std::size_t i = 0; i != count_; ++i)
            chunks_[i].store(nullptr, std::memory_order_relaxed);
    }
    made_when_wanted(const made_when_wanted&) = delete;
    made_when_wanted& operator=(const made_when_wanted&) = delete;
    ~made_when_wanted()
    {
        for (std::size_t i = 0; i != count_; ++i)
            delete chunks_[i].load(std::memory_order_relaxed);
    }

    // The slot if it has been made, else null
    T* find(std::size_t slot) noexcept
    {
        chunk* c = chunks_[slot / block].load(std::memory_order_acquire);
        return c != nullptr ? &c->at[slot % block] : nullptr;
    }

    T& operator[](std::size_t slot)
    {
        std::atomic<chunk*>& place = chunks_[slot / block];
        chunk* c = place.load(std::memory_order_acquire);
        if (c == nullptr) {
            auto made = std::make_unique<chunk>();
            if (place.compare_exchange_strong(c, made.get(), std::memory_order_acq_rel, std::memory_order_acquire))
                c = made.release();
        }
        return c->at[slot % block];
    }

private:
    std::size_t count_;
    std::unique_ptr<std::atomic<chunk*>[]> chunks_;
};

// The cells of a row, as a tuple of their values
template <typename Row, std::size_t... I>
auto cells_of(const Row& row, std::index_sequence<I...>)
{
    return std::tuple<std::remove_cvref_t<decltype(row_cell<I>(row))>...>(row_cell<I>(row)...);
}

} // namespace tree_detail

template <typename Schema, typename Kind>
using tree_parent_t = typename meta::tree_shape<Schema>::template parent_t<Kind>;

template <typename Schema, typename Rules = no_tree_rules>
class concurrent_tree;

template <typename... Kinds, typename... Parents, typename Rules>
class concurrent_tree<tree_schema<child_of<Kinds, Parents>...>, Rules> {
    static_assert((std::equality_comparable<Kinds> && ...),
                  "snicholls::concurrent_tree: every row needs operator== (bool operator==(const T&) const = default;)");
    static_assert(std::copy_constructible<Rules>, "snicholls::concurrent_tree: Rules must be copyable");

public:
    using schema = tree_schema<child_of<Kinds, Parents>...>;
    // Everything the schema says, as types and constants (snicholls-core's meta/type_tree.hpp); the names below
    // are the same facts, here for convenience
    using shape = meta::tree_shape<schema>;

    template <typename Kind>
    using parent_t = typename shape::template parent_t<Kind>;
    template <typename Kind>
    using key_t = typename tree_detail::key_of<Kind>::type;
    template <typename Kind>
    using table_t = concurrent_table<Kind, key_t<Kind>>;
    template <typename Kind>
    static constexpr bool is_root = shape::template is_root<Kind>;
    template <typename Kind>
    static constexpr bool has_kind = shape::template has_kind<Kind>;

    // Every kind, in the order the schema names them: a core type_list, for its algorithms
    using kinds = typename shape::kinds;
    static constexpr std::size_t kind_count = shape::kind_count;
    // Whether nodes of kind Child hang from nodes of kind Parent
    template <typename Child, typename Parent>
    static constexpr bool is_child_kind = shape::template is_child_kind<Child, Parent>;
    // How far a kind is from its root (0 for a root), and the longest line of descent
    template <typename Kind>
    static constexpr std::size_t depth = shape::template depth<Kind>;
    static constexpr std::size_t height = shape::height;
    // How many kinds hang from a kind, and whether none does
    template <typename Kind>
    static constexpr std::size_t child_kind_count = shape::template child_kind_count<Kind>;
    template <typename Kind>
    static constexpr bool is_leaf_kind = shape::template is_leaf_kind<Kind>;
    static constexpr std::size_t root_kind_count = shape::root_kind_count;
    static constexpr std::size_t leaf_kind_count = shape::leaf_kind_count;
    // Whether Kind is Ancestor, or hangs from it at any depth
    template <typename Kind, typename Ancestor>
    static constexpr bool descends_from = shape::template descends_from<Kind, Ancestor>;
    // The kinds that hang from Kind, the kinds nothing hangs from, the roots
    template <typename Kind>
    using children_t = typename shape::template children_t<Kind>;
    using leaf_kinds = typename shape::leaf_kinds;
    using root_kinds = typename shape::root_kinds;
    // A kind with its ancestors, the root first (the types of path()); the same from the kind to its root (the
    // types of trace()); and both as tuples of the rows
    template <typename Kind>
    using path_t = typename shape::template path_t<Kind>;
    template <typename Kind>
    using trace_t = typename shape::template trace_t<Kind>;
    template <typename Kind>
    using path_tuple_t = typename shape::template path_tuple_t<Kind>;
    template <typename Kind>
    using trace_tuple_t = typename shape::template trace_tuple_t<Kind>;

    // f(std::type_identity<Kind>) for every kind: for code that works on the types (a column list, a schema)
    template <typename F>
    static constexpr void for_each_kind(F&& f)
    {
        shape::for_each_kind(std::forward<F>(f));
    }

    struct options {
        std::size_t capacity = std::size_t{1} << 16;        // the most nodes of each kind
        // When a parent's sums are brought up to date (for the kinds whose rules name sums()):
        //   false   with every change, all the way to the root. A read of any node is current.
        //   true    when settle() is called. A change is put in its own row and added to what is waiting for
        //           its parent, and goes no further: a third of the work, and no two threads meet above the
        //           rows they change. Between settles a node's own columns are current and its sums are as of
        //           the last settle. For a feed that is read less often than it is written: a display, a risk
        //           check, a snapshot each second.
        bool deferred = false;
    };

    concurrent_tree() : concurrent_tree(options{}) {}
    explicit concurrent_tree(options o, Rules rules = Rules{}) : s_(std::make_unique<state>(o, std::move(rules)))
    {
        (s_->template listen<Kinds>(), ...);
    }
    explicit concurrent_tree(Rules rules) : concurrent_tree(options{}, std::move(rules)) {}

    // Moved, the tree goes with its nodes; what is left can only be assigned to or destroyed
    concurrent_tree(concurrent_tree&&) noexcept = default;
    concurrent_tree& operator=(concurrent_tree&&) noexcept = default;

    // ---- nodes ------------------------------------------------------------------------------------------------

    // A root. If there is one with that key already, that one is returned, as it is. nullopt if the kind is full.
    template <typename Kind>
        requires is_root<Kind>
    std::optional<node_id<Kind>> add(const key_t<Kind>& key, const Kind& row)
    {
        return s_->template add<Kind>(node_id<Kind>{}, key, row);
    }

    // A child of `parent`. If there is a node of that kind with that key already, that one is returned, where it
    // is and as it is (its row holds what its children add up to: change it with update). nullopt if the kind is
    // full or there is no such parent.
    template <typename Kind>
        requires(!is_root<Kind>)
    std::optional<node_id<Kind>> add(node_id<parent_t<Kind>> parent, const key_t<Kind>& key, const Kind& row)
    {
        if (parent.slot >= s_->capacity ||
            s_->template of<parent_t<Kind>>().parent[parent.slot].load(std::memory_order_acquire) == 0)
            return std::nullopt;
        return s_->template add<Kind>(parent, key, row);
    }

    template <typename Kind>
    std::optional<node_id<Kind>> find(const key_t<Kind>& key) const
    {
        const auto h = s_->template of<Kind>().table.find(key);
        // In its table an instant before it is in the tree: not found until it has its parent
        if (!h || s_->template of<Kind>().parent[h->slot].load(std::memory_order_acquire) == 0)
            return std::nullopt;
        return node_id<Kind>{static_cast<std::uint32_t>(h->slot)};
    }

    // The key a node was added under; nullopt if there is no such node
    template <typename Kind>
    std::optional<key_t<Kind>> key(node_id<Kind> id) const
    {
        return s_->template of<Kind>().table.key(table_handle{id.slot});
    }

    template <typename Kind>
    std::size_t size() const noexcept
    {
        return s_->template of<Kind>().table.size();
    }

    // ---- one node ---------------------------------------------------------------------------------------------

    // A consistent copy of the row. It never waits.
    template <typename Kind>
    Kind read(node_id<Kind> id, std::uint64_t* version = nullptr) const
    {
        return s_->template of<Kind>().table.read(table_handle{id.slot}, version);
    }

    // change(row) is applied, the row is derived, and the change goes down to its children and up to its parent:
    // by this thread, or, if another thread holds the row at this moment, by that thread, and this one does not
    // wait. False if there is no such node.
    template <typename Kind, typename Change>
        requires std::invocable<Change&, Kind&>
    bool update(node_id<Kind> id, Change&& change)
    {
        return s_->template of<Kind>().table.update(table_handle{id.slot}, std::forward<Change>(change));
    }

    // ---- events -----------------------------------------------------------------------------------------------
    //
    // A change with a name. An event is any type; what it does to a kind is a rule:
    //
    //      struct price_tick { double price; };
    //      void on(equity& e, const price_tick& t) const { e.price = t.price; }       // in the rules
    //
    //      tree.process_event(bhp, price_tick{45.6});          // one node
    //      tree.process_event(end_of_day{});                   // every node of every kind that has a rule for it
    //
    // It is update() with the change found by the event's type, so it costs what update() costs, and goes down
    // and up as any change. A new kind of input is a new type and a rule, and this interface does not change. An
    // event with no rule for that node does not compile. Events are values: one can be sent through a codec and
    // applied where it arrives.

    template <typename Kind, typename Event>
    static constexpr bool handles = requires(const Rules& r, Kind& row, const Event& e) { r.on(row, e); };

    // To one node. False if there is no such node.
    template <typename Kind, typename Event>
        requires handles<Kind, Event>
    bool process_event(node_id<Kind> id, const Event& event)
    {
        return update(id, [st = s_.get(), event](Kind& row) { st->rules.on(row, event); });
    }

    // To the tree. If the rules have on(tree&, event), that is called and decides (an event that adds a node, or
    // finds its own); otherwise to every node of every kind that has a rule for it. Returns how many nodes.
    template <typename Event>
        requires(requires(const Rules& r, concurrent_tree& t, const Event& e) { r.on(t, e); } ||
                 (handles<Kinds, Event> || ...))
    std::size_t process_event(const Event& event)
    {
        if constexpr (requires(const Rules& r, concurrent_tree& t, const Event& e) { r.on(t, e); }) {
            s_->rules.on(*this, event);
            return 0;
        } else {
            std::size_t nodes = 0;
            ((nodes += event_to_kind<Kinds>(event)), ...);
            return nodes;
        }
    }

    // One cell, by its column
    template <std::size_t I, typename Kind, typename V>
    bool set(node_id<Kind> id, V&& value)
    {
        return s_->template of<Kind>().table.template set<I>(table_handle{id.slot}, std::forward<V>(value));
    }

    // A root's parent is itself
    template <typename Kind>
    node_id<parent_t<Kind>> parent(node_id<Kind> id) const noexcept
    {
        if (id.slot >= s_->capacity)
            return {};
        const std::uint32_t p = s_->template of<Kind>().parent[id.slot].load(std::memory_order_acquire);
        return p == 0 ? node_id<parent_t<Kind>>{} : node_id<parent_t<Kind>>{p - 1};
    }

    // A node's place among its parent's children of its kind, from 0, in the order they were added (a root's place
    // among the roots of its kind). It never changes: a screen that lists children in this order lists them the
    // same way on every machine.
    template <typename Kind>
    std::uint32_t ordinal(node_id<Kind> id) const noexcept
    {
        return id.slot < s_->capacity ? s_->template of<Kind>().ordinal[id.slot].load(std::memory_order_acquire) : 0;
    }

    // f(node_id<Child>) for each child of that kind, the newest first
    template <typename Child, typename F>
        requires(!is_root<Child>)
    void for_each_child(node_id<parent_t<Child>> parent, F&& f) const
    {
        s_->template children<Child>(parent.slot, [&](std::uint32_t slot) { f(node_id<Child>{slot}); });
    }

    // ---- the tree as a table ------------------------------------------------------------------------------------

    // The row and its ancestors, the root first: std::tuple<Root, ..., Kind>. Each row exact; not one instant.
    template <typename Kind>
    auto path(node_id<Kind> id) const
    {
        if constexpr (is_root<Kind>)
            return std::tuple<Kind>(read(id));
        else
            return std::tuple_cat(path(parent(id)), std::tuple<Kind>(read(id)));
    }

    // The same from the node to the root: std::tuple<Kind, Parent, ..., Root>
    template <typename Kind>
    auto trace(node_id<Kind> id) const
    {
        if constexpr (is_root<Kind>)
            return std::tuple<Kind>(read(id));
        else
            return std::tuple_cat(std::tuple<Kind>(read(id)), trace(parent(id)));
    }

    // The node and what it hangs from, as the nodes themselves: std::tuple<node_id<Kind>, node_id<Parent>, ...,
    // node_id<Root>>. These are the tree's references: each can be read and updated. (A reference to a row
    // itself cannot be given out: a row is published to readers while writers change it, and is never held.)
    template <typename Kind>
    auto trace_ids(node_id<Kind> id) const
    {
        if constexpr (is_root<Kind>)
            return std::tuple<node_id<Kind>>(id);
        else
            return std::tuple_cat(std::tuple<node_id<Kind>>(id), trace_ids(parent(id)));
    }

    // The same as one flat row: a tuple of every cell of every row on the path, the root's first. A tuple is a
    // row (concepts/table_row.hpp), so this is what a concurrent_table of the flattened tree holds.
    template <typename Kind>
    auto flat(node_id<Kind> id) const
    {
        return std::apply(
            [](const auto&... rows) {
                return std::tuple_cat(tree_detail::cells_of(
                    rows, std::make_index_sequence<static_columns_v<std::remove_cvref_t<decltype(rows)>>>{})...);
            },
            path(id));
    }

    // f(node_id<Kind>, key, row) for every node of a kind
    template <typename Kind, typename F>
    void for_each(F&& f) const
    {
        const level<Kind>& l = s_->template of<Kind>();
        l.table.for_each([&](table_handle h, const key_t<Kind>& key, const Kind& row) {
            if (l.parent[h.slot].load(std::memory_order_acquire) != 0)
                f(node_id<Kind>{static_cast<std::uint32_t>(h.slot)}, key, row);
        });
    }

    // f(node_id<Kind>, path) for every node of a kind, with its ancestors: the tree, a row for each leaf
    template <typename Kind, typename F>
    void for_each_path(F&& f) const
    {
        for_each<Kind>([&](node_id<Kind> id, const key_t<Kind>&, const Kind&) { f(id, path(id)); });
    }

    // ---- settling -----------------------------------------------------------------------------------------------

    // Puts everything that is waiting into the rows, from the deepest level up, so that every parent has what
    // its children have added since the last settle. Any thread, at any time, alongside writers: it waits for
    // none, and what is added during a settle is in this one or the next. Returns how many rows it brought up to
    // date. With options::deferred false there is nothing waiting unless writers are at work this moment.
    std::size_t settle()
    {
        std::size_t rows = 0;
        for (std::size_t d = height + 1; d-- != 0;)
            ((rows += settle_kind<Kinds>(d)), ...);
        return rows;
    }

    // ---- a copy -----------------------------------------------------------------------------------------------

    // A tree of its own with the same nodes, under the same node_ids and keys, and the same rules: for a
    // scenario (move a rate, a price, a position in the copy, and read what the portfolio would be), while the
    // original goes on being updated. The original is only read, so no thread waits for a clone and a clone
    // waits for none.
    //
    // The copy is whole in itself. Each row is copied as it stands at some moment during the clone; then, if the
    // rules have sums() or clear(), what was summed into it is cleared and summed again from the copy's own
    // children, so every parent in the copy is exactly what its children add up to, even where a change was on
    // its way up the original at that moment. With neither, the sums are copied as they stood.
    //
    // A node added to the original during the clone is in the copy or not; its children are only if it is.
    concurrent_tree clone() const
    {
        concurrent_tree copy(options{s_->capacity, s_->deferred}, s_->rules);
        for (std::size_t d = 0; d <= height; ++d)                // parents before their children
            (copy_kind<Kinds>(copy, d), ...);
        copy.settle();                                           // deferred: the copy is handed over up to date
        return copy;
    }

    // ---- walking the tree -------------------------------------------------------------------------------------
    //
    // A visitor is called with each node it can take, and skips the rest: f(node_id<Kind>, const Kind&), or
    // f(const Kind&). An overloaded set takes each kind its own way; a generic lambda takes them all.
    //
    //      tree.walk(overloaded{[&](const stock& s) { ... }, [&](const currency& c) { ... }});
    //
    // Each row is exact; a walk is not one instant.

    // Every node, kind by kind in the schema's order: the fastest, each level being a table
    template <typename F>
    void for_each_node(F&& f) const
    {
        (for_each<Kinds>([&](node_id<Kinds> id, const key_t<Kinds>&, const Kinds& row) { call(f, id, row); }), ...);
    }

    // A node and everything below it, each parent before its children
    template <typename Kind, typename F>
    void walk(node_id<Kind> from, F&& f) const
    {
        call(f, from, read(from));
        (below<Kind, Kinds>(from, [&](auto child) { walk(child, f); }), ...);
    }
    // The same, each parent after its children: for what is computed from the leaves up
    template <typename Kind, typename F>
    void walk_children_first(node_id<Kind> from, F&& f) const
    {
        (below<Kind, Kinds>(from, [&](auto child) { walk_children_first(child, f); }), ...);
        call(f, from, read(from));
    }
    // The whole tree, from each root
    template <typename F>
    void walk(F&& f) const
    {
        (from_roots<Kinds>([&](auto root) { walk(root, f); }), ...);
    }
    template <typename F>
    void walk_children_first(F&& f) const
    {
        (from_roots<Kinds>([&](auto root) { walk_children_first(root, f); }), ...);
    }

    // The nodes nothing hangs from, of whatever kind: a share with no options is a leaf, one with options is not
    template <typename F>
    void for_each_leaf(F&& f) const
    {
        (for_each<Kinds>([&](node_id<Kinds> id, const key_t<Kinds>&, const Kinds& row) {
            if (is_leaf(id))
                call(f, id, row);
        }), ...);
    }

    // What a node hangs from, the nearest first, to the root
    template <typename Kind, typename F>
    void for_each_ancestor(node_id<Kind> id, F&& f) const
    {
        if constexpr (!is_root<Kind>) {
            const node_id<parent_t<Kind>> above = parent(id);
            if (above) {
                call(f, above, read(above));
                for_each_ancestor(above, f);
            }
        } else {
            (void)id;
            (void)f;
        }
    }

    // ---- counting ---------------------------------------------------------------------------------------------

    // Every node of every kind
    std::size_t size() const noexcept { return (std::size_t{0} + ... + size<Kinds>()); }

    template <typename Kind>
    bool is_leaf(node_id<Kind> id) const noexcept
    {
        return id.slot < s_->capacity && !(has_below<Kind, Kinds>(id.slot) || ...);
    }
    // The children of a node: of one kind, or of every kind
    template <typename Child>
        requires(!is_root<Child>)
    std::size_t count_children(node_id<parent_t<Child>> id) const
    {
        std::size_t n = 0;
        for_each_child<Child>(id, [&](node_id<Child>) { ++n; });
        return n;
    }
    template <typename Kind>
    std::size_t count_children(node_id<Kind> id) const
    {
        std::size_t n = 0;
        (below<Kind, Kinds>(id, [&](auto) { ++n; }), ...);
        return n;
    }
    // Everything below a node, at any depth
    template <typename Kind>
    std::size_t count_descendants(node_id<Kind> id) const
    {
        std::size_t n = 0;
        walk(id, [&](const auto&) { ++n; });
        return n - 1;
    }
    std::size_t count_leaves() const
    {
        std::size_t n = 0;
        for_each_leaf([&](const auto&) { ++n; });
        return n;
    }

    // ---- changing many nodes ------------------------------------------------------------------------------------
    //
    // change is called with a reference to each row it can take (Kind&), through that row's gate, and each change
    // goes down and up as any other: an overloaded set changes each kind its own way.

    // Every node of every kind the change takes
    template <typename Change>
    void update_all(Change change)
    {
        (update_kind<Kinds>(change), ...);
    }
    // Every node of one kind
    template <typename Kind, typename Change>
        requires std::invocable<Change&, Kind&>
    void update_each(Change change)
    {
        update_kind<Kind>(change);
    }
    // A node and everything below it
    template <typename Kind, typename Change>
    void update_subtree(node_id<Kind> from, Change change)
    {
        if constexpr (std::invocable<Change&, Kind&>)
            update(from, change);
        (below<Kind, Kinds>(from, [&](auto child) { update_subtree(child, change); }), ...);
    }

    // A level is a table: its listeners, its snapshot, its marks. Rows are changed through the tree.
    template <typename Kind>
    const table_t<Kind>& table() const noexcept
    {
        return s_->template of<Kind>().table;
    }

    // f(change) for every publication of a row of that kind, on the thread that published it
    template <typename Kind>
    table_connection on_change(std::function<void(const table_change<Kind, key_t<Kind>>&)> f)
    {
        return s_->template of<Kind>().table.on_change(std::move(f));
    }

private:
    template <typename F, typename Kind>
    static void call(F& f, node_id<Kind> id, const Kind& row)
    {
        if constexpr (std::invocable<F&, node_id<Kind>, const Kind&>)
            f(id, row);
        else if constexpr (std::invocable<F&, const Kind&>)
            f(row);
        else {
            (void)f;
            (void)id;
            (void)row;
        }
    }
    // g(node_id<Child>) for each child of that kind, if Child hangs from Kind
    template <typename Kind, typename Child, typename G>
    void below(node_id<Kind> id, G&& g) const
    {
        if constexpr (is_child_kind<Child, Kind>)
            for_each_child<Child>(id, g);
        else {
            (void)id;
            (void)g;
        }
    }
    template <typename Kind, typename Child>
    bool has_below(std::uint32_t slot) const noexcept
    {
        if constexpr (is_child_kind<Child, Kind>)
            return s_->template of<Child>().head[slot].load(std::memory_order_acquire) != 0;
        else
            return (void)slot, false;
    }
    template <typename Kind, typename G>
    void from_roots(G&& g) const
    {
        if constexpr (is_root<Kind>)
            for_each<Kind>([&](node_id<Kind> id, const key_t<Kind>&, const Kind&) { g(id); });
        else
            (void)g;
    }
    template <typename Kind, typename Event>
    std::size_t event_to_kind(const Event& event)
    {
        std::size_t nodes = 0;
        if constexpr (handles<Kind, Event>)
            for_each<Kind>([&](node_id<Kind> id, const key_t<Kind>&, const Kind&) { nodes += process_event(id, event) ? 1 : 0; });
        else
            (void)event;
        return nodes;
    }

    template <typename Kind>
    std::size_t settle_kind(std::size_t at_depth)
    {
        std::size_t rows = 0;
        if constexpr (tree_detail::has_sums<Rules, Kind>) {
            level<Kind>& l = s_->template of<Kind>();
            if (depth<Kind> != at_depth || !l.any_waiting.exchange(false))
                return 0;
            l.table.for_each([&](table_handle h, const key_t<Kind>&, const Kind&) {
                auto* w = l.waiting.find(h.slot);
                if (w != nullptr && w->asked.load()) {
                    const auto slot = static_cast<std::uint32_t>(h.slot);
                    l.table.update(h, [st = s_.get(), slot](Kind& row) { st->template take_waiting<Kind>(slot, row); });
                    ++rows;
                }
            });
        } else {
            (void)at_depth;
        }
        return rows;
    }

    template <typename Kind>
    void copy_kind(concurrent_tree& copy, std::size_t at_depth) const
    {
        if (depth<Kind> != at_depth)
            return;
        const level<Kind>& mine = s_->template of<Kind>();
        level<Kind>& theirs = copy.s_->template of<Kind>();
        std::size_t made = 0;                                    // places taken in the copy: the next slot there
        mine.table.for_each([&](table_handle h, const key_t<Kind>& key, const Kind& row) {
            const std::uint32_t above = mine.parent[h.slot].load(std::memory_order_acquire);
            if (above == 0)
                return;                                          // in its table, not yet in the tree
            if constexpr (!is_root<Kind>)
                if (copy.s_->template of<parent_t<Kind>>().parent[above - 1].load(std::memory_order_acquire) == 0)
                    return;                                      // its parent arrived after its kind was copied
            for (; made < h.slot; ++made)                        // an empty place here is an empty place there
                theirs.table.reserve();
            Kind fresh = row;
            copy.s_->forget_sums(fresh);
            copy.s_->template add<Kind>(node_id<parent_t<Kind>>{above - 1}, key, fresh);
            ++made;
        });
    }

    template <typename Kind, typename Change>
    void update_kind(Change& change)
    {
        if constexpr (std::invocable<Change&, Kind&>)
            for_each<Kind>([&](node_id<Kind> id, const key_t<Kind>&, const Kind&) { update(id, change); });
        else
            (void)change;
    }

    template <typename Kind>
    struct level {
        using link = std::atomic<std::uint32_t>;             // a slot + 1; 0 for none

        level(std::size_t capacity, const Rules& rules)
            : table(table_options(capacity, rules)), waiting(capacity), parent(std::make_unique<link[]>(capacity)),
              next(std::make_unique<link[]>(capacity)), head(std::make_unique<link[]>(capacity)),
              ordinal(std::make_unique<link[]>(capacity))
        {
        }

        static typename table_t<Kind>::options table_options(std::size_t capacity, const Rules& rules)
        {
            typename table_t<Kind>::options o;
            o.capacity = capacity;
            if constexpr (tree_detail::has_derive<Rules, Kind>)
                o.derive = [rules](Kind& row, const no_table_params&) { rules.derive(row); };
            else
                (void)rules;
            return o;
        }

        // What is waiting to be put in each row's sums, if the rules name any
        struct no_sums {
            explicit no_sums(std::size_t) {}
        };
        template <typename K, bool = tree_detail::has_sums<Rules, K>>
        struct waiting_for : std::type_identity<no_sums> {};
        template <typename K>
        struct waiting_for<K, true> {
            using type = tree_detail::made_when_wanted<tree_detail::waiting_sums<
                typename tree_detail::sums_of<decltype(std::declval<const Rules&>().sums(std::declval<const K&>()))>::waiting>>;
        };

        table_t<Kind> table;
        typename waiting_for<Kind>::type waiting;
        std::atomic<bool> any_waiting{false};                // deferred: some row of this kind has sums waiting
        std::unique_ptr<link[]> parent;                      // by this kind's slot: its parent
        std::unique_ptr<link[]> next;                        // by this kind's slot: the next child of the same parent
        std::unique_ptr<link[]> head;                        // by the parent's slot: its newest child of this kind
        std::unique_ptr<link[]> ordinal;                     // by this kind's slot: its place among its siblings
    };

    struct state {
        state(options o, Rules r)
            : capacity(o.capacity < node_id<int>::none ? o.capacity : node_id<int>::none - 1), deferred(o.deferred),
              rules(std::move(r)),
              levels(capacity, rules)
        {
        }

        template <typename Kind>
        level<Kind>& of() noexcept
        {
            return static_cast<held<Kind>&>(levels).it;
        }

        template <typename Child, typename F>
        void children(std::uint32_t parent_slot, F&& f)
        {
            level<Child>& l = of<Child>();
            if (parent_slot >= capacity)
                return;
            for (std::uint32_t c = l.head[parent_slot].load(std::memory_order_acquire); c != 0;
                 c = l.next[c - 1].load(std::memory_order_acquire))
                f(c - 1);
        }

        template <typename Kind>
        std::optional<node_id<Kind>> add(node_id<parent_t<Kind>> parent, const key_t<Kind>& key, const Kind& row)
        {
            level<Kind>& l = of<Kind>();
            auto h = l.table.find(key);
            if (!h)
                h = l.table.upsert(key, Kind{});             // empty: it has no parent to move yet
            if (!h)
                return std::nullopt;
            const std::uint32_t slot = static_cast<std::uint32_t>(h->slot);

            // Into the tree, once, whoever else is adding the same key
            std::uint32_t none = 0;
            const std::uint32_t above = is_root<Kind> ? slot + 1 : parent.slot + 1;
            if (!l.parent[slot].compare_exchange_strong(none, above, std::memory_order_acq_rel,
                                                        std::memory_order_acquire))
                return node_id<Kind>{slot};                  // there already: its row holds sums, and is left alone
            {
                if constexpr (!is_root<Kind>) {
                    std::uint32_t first = l.head[parent.slot].load(std::memory_order_acquire);
                    do {
                        l.next[slot].store(first, std::memory_order_release);
                        // its place among its parent's children of this kind, in the order they were added
                        l.ordinal[slot].store(first == 0 ? 0 : l.ordinal[first - 1].load(std::memory_order_acquire) + 1,
                                              std::memory_order_release);
                    } while (!l.head[parent.slot].compare_exchange_weak(first, slot + 1, std::memory_order_acq_rel,
                                                                        std::memory_order_acquire));
                } else {
                    l.ordinal[slot].store(slot, std::memory_order_release);
                }
            }

            // Its row, with what it takes from the parent it has
            l.table.update(*h, [this, row, slot](Kind& r) {
                r = row;
                inherit<Kind>(slot, r);
            });
            return node_id<Kind>{slot};
        }

        // Inside the child's gate: the parent as it is now
        template <typename Kind>
        void inherit(std::uint32_t slot, Kind& row)
        {
            if constexpr (!is_root<Kind> && tree_detail::has_down<Rules, parent_t<Kind>, Kind>) {
                const std::uint32_t p = of<Kind>().parent[slot].load(std::memory_order_acquire);
                if (p != 0)
                    rules.down(of<parent_t<Kind>>().table.read(table_handle{p - 1}), row);
            } else {
                (void)slot;
                (void)row;
            }
        }

        template <typename Kind>
        static constexpr bool carries_up = !is_root<Kind> && tree_detail::has_up<Rules, parent_t<Kind>, Kind>;
        template <typename Kind, typename Child>
        static constexpr bool carries_down = !std::is_same_v<Kind, Child> && std::is_same_v<parent_t<Child>, Kind> &&
                                             tree_detail::has_down<Rules, Kind, Child>;

        template <typename Kind>
        void listen()
        {
            if constexpr (carries_up<Kind> || (carries_down<Kind, Kinds> || ...))
                of<Kind>().table.on_change(
                    [this](const table_change<Kind, key_t<Kind>>& change) { changed<Kind>(change); });
        }

        // A row of this kind was published: by the thread that published it, which still holds the row
        template <typename Kind>
        void changed(const table_change<Kind, key_t<Kind>>& change)
        {
            if (change.before == change.after)
                return;
            const std::uint32_t slot = static_cast<std::uint32_t>(change.row.slot);

            if constexpr (carries_up<Kind>) {
                using Parent = parent_t<Kind>;
                const std::uint32_t p = of<Kind>().parent[slot].load(std::memory_order_acquire);
                if (p != 0) {
                    Parent moved{};
                    rules.up(moved, change.before, change.after);
                    if constexpr (tree_detail::has_sums<Rules, Parent>)
                        add_up<Parent>(p - 1, moved);
                    else if (!(moved == Parent{}))
                        of<Parent>().table.update(table_handle{p - 1},
                                                  [this, was = change.before, is = change.after](Parent& parent) {
                                                      rules.up(parent, was, is);
                                                  });
                }
            }
            (down<Kind, Kinds>(slot, change), ...);
        }

        // `moved` is an empty parent with a child's differences in its sums. Into the parent's row now if no
        // thread holds it; otherwise onto what is waiting for it, which its holder (or the one thread that
        // undertakes to) puts in the row.
        template <typename Parent>
        void add_up(std::uint32_t slot, const Parent& moved)
        {
            const auto members = rules.sums(moved);
            const auto by = std::apply([&](auto... m) { return std::tuple{moved.*m...}; }, members);
            if (by == decltype(by){})
                return;                                      // the child's change moves nothing here
            level<Parent>& l = of<Parent>();
            const auto into_row = [&](Parent& row) {
                std::apply([&](auto... m) { std::apply([&](auto... d) { ((row.*m += d), ...); }, by); }, members);
            };
            if (!deferred && l.table.try_update(table_handle{slot}, into_row))
                return;
            auto& w = l.waiting[slot];
            std::apply([&](auto&... total) { std::apply([&](auto... d) { (tree_detail::add_to(total, d), ...); }, by); },
                       w.sums);
            if (deferred) {
                // Added before marked: settle() clears the marks first and takes the sums after
                if (!w.asked.load())
                    w.asked.store(true);
                if (!l.any_waiting.load())
                    l.any_waiting.store(true);
                return;
            }
            // Added before asking: whoever answers clears `asked` first and takes the sums after, so it has these
            if (!w.asked.exchange(true))
                l.table.update(table_handle{slot}, [this, slot](Parent& row) { take_waiting<Parent>(slot, row); });
        }

        // Inside the parent's gate
        template <typename Parent>
        void take_waiting(std::uint32_t slot, Parent& row)
        {
            auto& w = of<Parent>().waiting[slot];
            w.asked.store(false);
            const auto members = rules.sums(row);
            std::apply(
                [&](auto... m) {
                    std::apply([&](auto&... total) { ((row.*m += total.exchange(0)), ...); }, w.sums);
                },
                members);
        }

        // What `up` has summed into a row, forgotten
        template <typename Kind>
        void forget_sums(Kind& row) const
        {
            if constexpr (tree_detail::has_clear<Rules, Kind>)
                rules.clear(row);
            else if constexpr (tree_detail::has_sums<Rules, Kind>)
                std::apply([&](auto... m) { ((row.*m = {}), ...); }, rules.sums(row));
            else
                (void)row;
        }

        template <typename Kind, typename Child>
        void down(std::uint32_t slot, const table_change<Kind, key_t<Kind>>& change)
        {
            if constexpr (carries_down<Kind, Child>) {
                if (of<Child>().head[slot].load(std::memory_order_acquire) == 0)
                    return;                                  // no child of that kind to take anything
                Child with_before{}, with_after{};
                rules.down(change.before, with_before);
                rules.down(change.after, with_after);
                if (with_before == with_after)
                    return;                                  // nothing a child takes has changed
                children<Child>(slot, [this](std::uint32_t child) {
                    of<Child>().table.update(table_handle{child}, [this, child](Child& row) { inherit<Child>(child, row); });
                });
            } else {
                (void)slot;
                (void)change;
            }
        }

        // A level cannot be moved (its table cannot), so the levels are built where they stand
        template <typename Kind>
        struct held {
            held(std::size_t capacity, const Rules& rules) : it(capacity, rules) {}
            level<Kind> it;
        };
        struct every_level : held<Kinds>... {
            every_level(std::size_t capacity, const Rules& rules) : held<Kinds>(capacity, rules)... {}
        };

        std::size_t capacity;
        bool deferred;
        Rules rules;
        every_level levels;
    };

    std::unique_ptr<state> s_;
};

} // namespace snicholls

#endif /* ts_moveables_concurrent_tree_hpp */
