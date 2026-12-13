//
//  tests_concurrent_tree.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  concurrent_tree: the shape checked at compile time, rows that follow their parents, sums that follow their
//  children, the tree read as a table, and all of it exact under writers on every level at once.
//

#include "test_helpers.hpp"

#if __cplusplus >= 202002L

#include "../TSMoveables/concurrent/concurrent_tree.hpp"

#include <snicholls/core/overloaded.hpp>

#include <atomic>
#include <cstdint>
#include <thread>
#include <tuple>
#include <vector>

using namespace snicholls;

namespace {

// Whole numbers throughout, so every sum can be checked exactly
struct tree_book {
    std::int64_t value = 0;                              // in the portfolio's currency
    std::int64_t changes = 0;
    bool operator==(const tree_book&) const = default;
};
struct tree_currency {
    std::int64_t fx = 1;                                 // portfolio currency for one of this
    std::int64_t local = 0;                              // in this currency: goes no further than here
    std::int64_t value = 0;                              // in the portfolio's currency: goes to the book
    bool operator==(const tree_currency&) const = default;
};
struct tree_stock {
    std::int64_t quantity = 0, last = 0;
    std::int64_t fx = 1;                                 // from its currency
    std::int64_t options = 0;                            // the sum of its options, in its currency
    std::int64_t local = 0, value = 0;
    bool operator==(const tree_stock&) const = default;
};
struct tree_option {
    std::int64_t quantity = 0, strike = 0;
    std::int64_t underlying = 0;                         // from its stock
    std::int64_t local = 0;
    bool operator==(const tree_option&) const = default;
};

struct tree_tick { std::int64_t last; };
struct tree_roll { std::int64_t by; };
struct tree_halve {};
struct tree_unknown {};

struct tree_rules {
    void down(const tree_currency& c, tree_stock& s) const { s.fx = c.fx; }
    void down(const tree_stock& s, tree_option& o) const { o.underlying = s.last; }
    void derive(tree_option& o) const
    {
        o.local = o.quantity * (o.underlying > o.strike ? o.underlying - o.strike : 0);
    }
    void derive(tree_stock& s) const
    {
        s.local = s.quantity * s.last + s.options;
        s.value = s.local * s.fx;
    }
    // Events: what each does to each kind
    void on(tree_stock& s, const tree_tick& t) const { s.last = t.last; }
    void on(tree_option& o, const tree_roll& r) const { o.strike += r.by; }
    void on(tree_stock& s, const tree_halve&) const { s.quantity /= 2; }
    void on(tree_option& o, const tree_halve&) const { o.quantity /= 2; }

    // The columns `up` adds to: a parent that is held is added to, not queued behind
    auto sums(const tree_stock&) const { return std::tuple{&tree_stock::options}; }
    auto sums(const tree_currency&) const { return std::tuple{&tree_currency::local, &tree_currency::value}; }
    auto sums(const tree_book&) const { return std::tuple{&tree_book::value, &tree_book::changes}; }
    void clear(tree_book& b) const { b.value = 0; }      // a clone starts its count of changes where this one is
    void up(tree_stock& s, const tree_option& was, const tree_option& is) const { s.options += is.local - was.local; }
    void up(tree_currency& c, const tree_stock& was, const tree_stock& is) const
    {
        c.local += is.local - was.local;
        c.value += is.value - was.value;
    }
    void up(tree_book& b, const tree_currency& was, const tree_currency& is) const
    {
        if (is.value != was.value) {                     // the local sum is not the book's business
            b.value += is.value - was.value;
            ++b.changes;
        }
    }
};

using tree_shape = tree_schema<child_of<tree_book, tree_book>, child_of<tree_currency, tree_book>,
                               child_of<tree_stock, tree_currency>, child_of<tree_option, tree_stock>>;
using tree = concurrent_tree<tree_shape, tree_rules>;

// ---- the shape, at compile time ---------------------------------------------------------------------------------
static_assert(std::is_same_v<tree::parent_t<tree_option>, tree_stock>);
static_assert(std::is_same_v<tree::parent_t<tree_book>, tree_book> && tree::is_root<tree_book> && !tree::is_root<tree_stock>);
static_assert(std::is_same_v<tree_chain<tree_book, tree_currency, tree_stock, tree_option>, tree_shape>);
static_assert(std::is_same_v<tree_of<tree_book, node<tree_currency, node<tree_stock, tree_option>>>, tree_shape>);
struct tree_index { bool operator==(const tree_index&) const = default; };
static_assert(std::is_same_v<tree_of<tree_book, tree_index, node<tree_currency, tree_stock>>,
                             tree_schema<child_of<tree_book, tree_book>, child_of<tree_index, tree_book>,
                                         child_of<tree_currency, tree_book>, child_of<tree_stock, tree_currency>>>);
template <typename T, typename Kind, typename Parent>
concept can_add_under = requires(T& t, node_id<Parent> p) { t.template add<Kind>(p, 1, Kind{}); };
static_assert(can_add_under<tree, tree_stock, tree_currency>);
static_assert(!can_add_under<tree, tree_stock, tree_book>);          // a stock hangs from a currency, nothing else
static_assert(!can_add_under<tree, tree_option, tree_currency>);
static_assert(std::is_nothrow_move_constructible_v<tree> && !std::is_copy_constructible_v<tree>);

void test_tree_follows_down_and_sums_up()
{
    tree first;
    tree t = std::move(first);                           // moved before use: the nodes go with it

    const auto fund = *t.add<tree_book>(1, {});
    const auto usd = *t.add<tree_currency>(fund, 840, {.fx = 1});
    const auto aud = *t.add<tree_currency>(fund, 36, {.fx = 2});
    const auto bhp = *t.add<tree_stock>(aud, 1001, {.quantity = 100, .last = 45});
    const auto jpm = *t.add<tree_stock>(usd, 2001, {.quantity = 10, .last = 240});
    assert(t.size<tree_stock>() == 2 && t.find<tree_stock>(1001) == bhp && !t.find<tree_stock>(9));
    assert(t.parent(bhp) == aud && t.parent(aud) == fund && t.parent(fund) == fund);      // a root is its own parent

    // added: it took its currency's rate, and everything above it has it
    assert(t.read(bhp).fx == 2 && t.read(bhp).local == 4500 && t.read(bhp).value == 9000);
    assert(t.read(aud).local == 4500 && t.read(aud).value == 9000);
    assert(t.read(fund).value == 9000 + 2400);

    // a row update goes up
    t.update(bhp, [](tree_stock& s) { s.last = 50; });
    assert(t.read(aud).local == 5000 && t.read(fund).value == 10000 + 2400);
    t.set<1>(jpm, std::int64_t{250});                    // one cell, by its column
    assert(t.read(usd).local == 2500 && t.read(fund).value == 10000 + 2500);

    // a column update goes down, and back up: every stock under the currency, and no other
    const std::uint64_t jpm_before = [&] { std::uint64_t v = 0; t.read(jpm, &v); return v; }();
    t.update(aud, [](tree_currency& c) { c.fx = 3; });
    assert(t.read(bhp).fx == 3 && t.read(bhp).value == 15000);
    assert(t.read(aud).local == 5000 && t.read(aud).value == 15000 && t.read(fund).value == 15000 + 2500);
    std::uint64_t jpm_after = 0;
    t.read(jpm, &jpm_after);
    assert(jpm_after == jpm_before);                     // the other currency's stock was not touched

    // an option follows its stock's price, moves the stock, the currency and the book
    const auto call = *t.add<tree_option>(bhp, 5001, {.quantity = 10, .strike = 48});
    assert(t.read(call).underlying == 50 && t.read(call).local == 20);
    assert(t.read(bhp).options == 20 && t.read(bhp).local == 5020 && t.read(fund).value == 15060 + 2500);
    t.update(bhp, [](tree_stock& s) { s.last = 58; });
    assert(t.read(call).local == 100 && t.read(bhp).local == 5900 && t.read(fund).value == 17700 + 2500);

    // what a relation's up leaves alone goes no further: the book did not move for a change it has no part in
    const std::int64_t book_changes = t.read(fund).changes;
    t.update(call, [](tree_option& o) { o.strike = 48; });            // the same row: nothing to carry
    assert(t.read(fund).changes == book_changes);

    // the same key again: the node that is there, where it is and as it is
    assert(*t.add<tree_stock>(usd, 1001, {.quantity = 200, .last = 1}) == bhp && t.parent(bhp) == aud);
    assert(t.read(bhp).quantity == 100 && t.read(bhp).local == 5900);

    // children
    std::vector<std::uint32_t> under_fund;
    t.for_each_child<tree_currency>(fund, [&](node_id<tree_currency> c) { under_fund.push_back(c.slot); });
    assert((under_fund == std::vector<std::uint32_t>{aud.slot, usd.slot}));               // the newest first
    assert(!t.add<tree_stock>(node_id<tree_currency>{77}, 3001, {}));                     // no such parent
    pass("concurrent_tree: rows follow their parents, sums follow their children");
}

void test_tree_reads_as_a_table()
{
    tree t;
    const auto fund = *t.add<tree_book>(1, {});
    const auto aud = *t.add<tree_currency>(fund, 36, {.fx = 2});
    const auto bhp = *t.add<tree_stock>(aud, 1001, {.quantity = 100, .last = 45});
    const auto call = *t.add<tree_option>(bhp, 5001, {.quantity = 10, .strike = 40});

    const std::tuple<tree_book, tree_currency, tree_stock, tree_option> path = t.path(call);
    assert(std::get<0>(path) == t.read(fund) && std::get<2>(path) == t.read(bhp) && std::get<3>(path).local == 50);
    assert(std::tuple_size_v<decltype(t.path(aud))> == 2);

    // flat: every cell of every row on the path, the root's first
    const auto flat = t.flat(call);
    static_assert(std::tuple_size_v<decltype(flat)> == 2 + 3 + 6 + 4);
    assert(std::get<0>(flat) == t.read(fund).value && std::get<2>(flat) == 2 && std::get<5>(flat) == 100);
    assert(std::get<14>(flat) == 50);
    static_assert(table_row_type<decltype(flat)>);                    // a row: a table of the flattened tree holds it

    std::size_t leaves = 0;
    t.for_each_path<tree_option>([&](node_id<tree_option> id, const auto& p) {
        assert(id == call && std::get<1>(p).fx == 2);
        ++leaves;
    });
    assert(leaves == 1);

    // a level is a table
    std::atomic<int> told{0};
    auto c = t.on_change<tree_stock>([&](const auto& change) { told += change.after.last == 46 ? 1 : 0; });
    t.update(bhp, [](tree_stock& s) { s.last = 46; });
    assert(told.load() == 2 && t.table<tree_stock>().size() == 1);        // its own change, then its option's
    c.disconnect();
    pass("concurrent_tree: a path, a flat row, a level as a table");
}

// ---- the shape as types and constants ---------------------------------------------------------------------------
using branching = concurrent_tree<tree_of<tree_book, tree_index, node<tree_currency, node<tree_stock, tree_option>>>>;
static_assert(branching::kind_count == 5 && branching::root_kind_count == 1 && branching::leaf_kind_count == 2);
static_assert(branching::height == 3 && branching::depth<tree_book> == 0 && branching::depth<tree_option> == 3);
static_assert(branching::child_kind_count<tree_book> == 2 && branching::is_leaf_kind<tree_index>);
static_assert(!branching::is_leaf_kind<tree_stock> && branching::is_child_kind<tree_stock, tree_currency>);
static_assert(branching::descends_from<tree_option, tree_currency> && !branching::descends_from<tree_index, tree_currency>);
static_assert(std::is_same_v<branching::children_t<tree_book>, meta::type_list<tree_index, tree_currency>>);
static_assert(std::is_same_v<branching::leaf_kinds, meta::type_list<tree_index, tree_option>>);
static_assert(std::is_same_v<branching::root_kinds, meta::type_list<tree_book>>);
static_assert(std::is_same_v<branching::path_t<tree_option>,
                             meta::type_list<tree_book, tree_currency, tree_stock, tree_option>>);
static_assert([] {
    std::size_t n = 0;
    branching::for_each_kind([&](auto) { ++n; });
    return n;
}() == 5);

template <typename T, typename Kind, typename Event>
concept takes_event = requires(T& t, node_id<Kind> id, const Event& e) { t.process_event(id, e); };
static_assert(takes_event<tree, tree_stock, tree_tick> && takes_event<tree, tree_option, tree_roll>);
static_assert(!takes_event<tree, tree_option, tree_tick>);            // no rule: it does not compile
static_assert(!takes_event<tree, tree_stock, tree_unknown>);
static_assert(std::is_same_v<tree::trace_t<tree_option>, meta::type_list<tree_option, tree_stock, tree_currency, tree_book>>);
static_assert(std::is_same_v<tree::trace_tuple_t<tree_stock>, std::tuple<tree_stock, tree_currency, tree_book>>);
static_assert(std::is_same_v<tree::path_tuple_t<tree_stock>, std::tuple<tree_book, tree_currency, tree_stock>>);

void test_tree_walks()
{
    tree t;
    const auto fund = *t.add<tree_book>(1, {});
    const auto usd = *t.add<tree_currency>(fund, 840, {.fx = 1});
    const auto aud = *t.add<tree_currency>(fund, 36, {.fx = 2});
    const auto bhp = *t.add<tree_stock>(aud, 1001, {.quantity = 100, .last = 45});
    const auto csl = *t.add<tree_stock>(aud, 1002, {.quantity = 10, .last = 300});
    const auto call = *t.add<tree_option>(bhp, 5001, {.quantity = 10, .strike = 40});
    const auto put = *t.add<tree_option>(bhp, 5002, {.quantity = 10, .strike = 50});
    (void)put;

    // counting
    assert(t.size() == 7 && t.count_children(fund) == 2 && t.count_children<tree_stock>(aud) == 2);
    assert(t.count_descendants(fund) == 6 && t.count_descendants(aud) == 4 && t.count_descendants(call) == 0);
    assert(t.is_leaf(call) && t.is_leaf(csl) && t.is_leaf(usd) && !t.is_leaf(bhp) && t.count_leaves() == 4);

    // an overloaded visitor: each kind its own way, and the kinds it does not take are skipped
    std::int64_t stock_value = 0, strikes = 0;
    std::size_t with_id = 0;
    t.for_each_node(overloaded{
        [&](const tree_stock& s) { stock_value += s.value; },
        [&](node_id<tree_option> id, const tree_option& o) { strikes += o.strike; with_id += id ? 1 : 0; },
    });
    assert(stock_value == t.read(bhp).value + t.read(csl).value && strikes == 90 && with_id == 2);

    // a parent before its children, and after them
    std::vector<int> order;
    const auto record = overloaded{
        [&](const tree_book&) { order.push_back(0); },
        [&](const tree_currency&) { order.push_back(1); },
        [&](const tree_stock&) { order.push_back(2); },
        [&](const tree_option&) { order.push_back(3); },
    };
    t.walk(record);
    assert((order == std::vector<int>{0, 1, 2, 2, 3, 3, 1}));            // the newest child first
    order.clear();
    t.walk_children_first(record);
    assert((order == std::vector<int>{2, 3, 3, 2, 1, 1, 0}));
    order.clear();
    t.walk(aud, record);                                                 // a subtree
    assert((order == std::vector<int>{1, 2, 2, 3, 3}));

    // children first: a sum from the leaves up, which is what the tree keeps
    std::int64_t from_leaves = 0;
    t.walk_children_first(aud, [&](const tree_stock& s) { from_leaves += s.local; });
    assert(from_leaves == t.read(aud).local);

    // leaves of whatever kind; ancestors, the nearest first
    std::size_t leaf_options = 0, leaf_stocks = 0, leaf_currencies = 0;
    t.for_each_leaf(overloaded{[&](const tree_option&) { ++leaf_options; }, [&](const tree_stock&) { ++leaf_stocks; },
                               [&](const tree_currency&) { ++leaf_currencies; }});
    assert(leaf_options == 2 && leaf_stocks == 1 && leaf_currencies == 1);
    order.clear();
    t.for_each_ancestor(call, record);
    assert((order == std::vector<int>{2, 1, 0}));

    // changing many: one kind, a subtree, everything a change takes
    t.update_each<tree_stock>([](tree_stock& s) { s.quantity *= 2; });
    assert(t.read(bhp).quantity == 200 && t.read(csl).quantity == 20);
    const std::int64_t aud_before = t.read(aud).local;
    t.update_subtree(bhp, overloaded{[](tree_stock& s) { s.last += 1; }, [](tree_option& o) { o.quantity += 1; }});
    assert(t.read(bhp).last == 46 && t.read(call).quantity == 11 && t.read(csl).last == 300);
    assert(t.read(aud).local == aud_before + 200 * 1 + (11 * 6 - 10 * 5) + 0);          // the call 46-40; the put is out
    t.update_all(overloaded{[](tree_currency& c) { c.fx += 1; }, [](tree_option& o) { o.strike -= 1; }});
    assert(t.read(aud).fx == 3 && t.read(usd).fx == 2 && t.read(call).strike == 39 && t.read(bhp).fx == 3);
    assert(t.read(fund).value == t.read(aud).value + t.read(usd).value && t.read(aud).value == t.read(aud).local * 3);
    pass("concurrent_tree: walks with an overloaded visitor, leaves, ancestors, counts, changes to many");
}

// Every level of a tree is what the level below it adds up to
bool tree_adds_up(const tree& t)
{
    bool ok = true;
    t.for_each<tree_book>([&](node_id<tree_book> fund, std::uint64_t, const tree_book& book) {
        std::int64_t book_value = 0;
        t.for_each_child<tree_currency>(fund, [&](node_id<tree_currency> c) {
            const tree_currency currency = t.read(c);
            std::int64_t local = 0, value = 0;
            t.for_each_child<tree_stock>(c, [&](node_id<tree_stock> s) {
                const tree_stock stock = t.read(s);
                std::int64_t in_options = 0;
                t.for_each_child<tree_option>(s, [&](node_id<tree_option> o) {
                    const tree_option option = t.read(o);
                    ok = ok && option.underlying == stock.last;
                    in_options += option.local;
                });
                ok = ok && stock.fx == currency.fx && stock.options == in_options &&
                     stock.local == stock.quantity * stock.last + in_options && stock.value == stock.local * stock.fx;
                local += stock.local;
                value += stock.value;
            });
            ok = ok && currency.local == local && currency.value == value;
            book_value += value;
        });
        ok = ok && book.value == book_value;
    });
    return ok;
}

struct table_position {
    std::int64_t quantity = 0, last = 0;
};
struct table_tick { std::int64_t last; };
struct table_split { std::int64_t by; };
void on_event(table_position& p, const table_tick& t) { p.last = t.last; }
void on_event(table_position& p, const table_split& s) { p.quantity *= s.by; }

void test_tree_events_and_traces()
{
    tree t;
    const auto fund = *t.add<tree_book>(1, {});
    const auto aud = *t.add<tree_currency>(fund, 36, {.fx = 2});
    const auto bhp = *t.add<tree_stock>(aud, 1001, {.quantity = 100, .last = 45});
    const auto csl = *t.add<tree_stock>(aud, 1002, {.quantity = 10, .last = 300});
    const auto call = *t.add<tree_option>(bhp, 5001, {.quantity = 10, .strike = 40});

    // an event to one node: update() with the change found by the event's type; it goes down and up
    assert(t.process_event(bhp, tree_tick{50}));
    assert(t.read(bhp).last == 50 && t.read(call).underlying == 50 && t.read(call).local == 100);
    assert(t.read(aud).local == 5000 + 100 + 3000 && t.read(fund).value == t.read(aud).value);
    assert(!t.process_event(node_id<tree_stock>{99}, tree_tick{1}));

    // an event to the tree: every node of every kind that has a rule for it
    assert(t.process_event(tree_halve{}) == 3);           // two stocks and an option
    assert(t.read(bhp).quantity == 50 && t.read(csl).quantity == 5 && t.read(call).quantity == 5);
    assert(t.process_event(tree_roll{5}) == 1 && t.read(call).strike == 45);
    assert(tree_adds_up(t));

    // from a node to the root: the rows, and the nodes themselves
    const auto [option_row, stock_row, currency_row, book_row] = t.trace(call);
    assert(option_row == t.read(call) && stock_row == t.read(bhp) && currency_row.fx == 2 && book_row == t.read(fund));
    const std::tuple<node_id<tree_option>, node_id<tree_stock>, node_id<tree_currency>, node_id<tree_book>> ids = t.trace_ids(call);
    assert(std::get<0>(ids) == call && std::get<1>(ids) == bhp && std::get<2>(ids) == aud && std::get<3>(ids) == fund);
    assert(std::get<0>(t.trace_ids(fund)) == fund && std::tuple_size_v<decltype(t.trace_ids(aud))> == 2);
    // the nodes are the references: change the currency reached from the option
    t.update(std::get<2>(ids), [](tree_currency& c) { c.fx = 3; });
    assert(t.read(call).underlying == 50 && t.read(bhp).fx == 3 && tree_adds_up(t));

    // the same on a table: the change is a function beside the row's type
    concurrent_table<table_position, std::int64_t> table;
    const auto jpm = *table.upsert(1001, {.quantity = 500, .last = 240});
    table.upsert(1002, {.quantity = 20, .last = 10});
    assert(table.process_event(jpm, table_tick{251}) && table.read(jpm).last == 251);
    assert(table.process_event(std::int64_t{1002}, table_tick{11}) && table.read(std::int64_t{1002})->last == 11);
    assert(!table.process_event(std::int64_t{7}, table_tick{1}));
    table.process_event(table_split{2});
    assert(table.read(jpm).quantity == 1000 && table.read(std::int64_t{1002})->quantity == 40);
    pass("concurrent_tree: events by type to a node and to the tree; traces to the root; events on a table");
}

void test_tree_clones_for_a_scenario()
{
    tree t;
    const auto fund = *t.add<tree_book>(1, {});
    const auto aud = *t.add<tree_currency>(fund, 36, {.fx = 2});
    std::vector<node_id<tree_stock>> stocks;
    for (int s = 0; s != 12; ++s) {
        stocks.push_back(*t.add<tree_stock>(aud, std::uint64_t(100 + s), {.quantity = 10 + s, .last = 100}));
        t.add<tree_option>(stocks.back(), std::uint64_t(500 + s), {.quantity = 2, .strike = 95});
    }

    // at rest: the same nodes under the same ids and keys, every row the same
    tree copy = t.clone();
    assert(copy.size() == t.size() && copy.find<tree_stock>(105) == t.find<tree_stock>(105));
    assert(copy.parent(stocks[5]) == aud && copy.count_descendants(fund) == t.count_descendants(fund));
    t.for_each_node(overloaded{
        [&](node_id<tree_stock> id, const tree_stock& row) { assert(copy.read(id) == row); },
        [&](node_id<tree_option> id, const tree_option& row) { assert(copy.read(id) == row); },
        [&](node_id<tree_currency> id, const tree_currency& row) { assert(copy.read(id) == row); },
    });
    assert(copy.read(fund).value == t.read(fund).value && tree_adds_up(copy));

    // a scenario in the copy: the original does not move, and the other way round
    const std::int64_t before = t.read(fund).value;
    copy.update(aud, [](tree_currency& c) { c.fx = 5; });
    copy.update(stocks[0], [](tree_stock& s) { s.last = 50; });
    assert(t.read(fund).value == before && t.read(stocks[0]).last == 100 && t.read(aud).fx == 2);
    assert(copy.read(fund).value != before && tree_adds_up(copy));
    t.update(stocks[1], [](tree_stock& s) { s.last = 120; });
    assert(copy.read(stocks[1]).last == 100);

    // taken while writers run and nodes arrive: every clone is whole in itself, and nobody waited for it
    std::atomic<bool> stop{false};
    std::vector<std::thread> writers;
    for (int w = 0; w != 2; ++w)
        writers.emplace_back([&, w] {
            for (int r = 0; !stop.load(); ++r) {
                t.update(stocks[std::size_t((r * 2 + w) % 12)], [r](tree_stock& s) { s.last = 80 + r % 50; });
                if (r % 64 == 0)
                    t.update(aud, [r](tree_currency& c) { c.fx = 1 + (r / 64) % 5; });
            }
        });
    writers.emplace_back([&] {
        for (int s = 12; s != 40 && !stop.load(); ++s) {
            const auto stock = *t.add<tree_stock>(aud, std::uint64_t(100 + s), {.quantity = 5, .last = 100});
            t.add<tree_option>(stock, std::uint64_t(500 + s), {.quantity = 1, .strike = 90});
            std::this_thread::yield();
        }
    });
    for (int n = 0; n != 40; ++n) {
        const tree scenario = t.clone();
        assert(tree_adds_up(scenario) && scenario.size() >= 26);
        assert(scenario.size<tree_option>() <= scenario.size<tree_stock>());
    }
    stop.store(true);
    for (auto& w : writers)
        w.join();
    assert(tree_adds_up(t));
    const tree last = t.clone();
    assert(last.size() == t.size() && last.read(fund).value == t.read(fund).value);
    pass("concurrent_tree: a clone has the same ids, is whole in itself under writers, and is its own tree");
}

void test_tree_deferred_settles_exactly()
{
    tree t(tree::options{.capacity = 4096, .deferred = true});
    const auto fund = *t.add<tree_book>(1, {});
    const auto aud = *t.add<tree_currency>(fund, 36, {.fx = 2});
    std::vector<node_id<tree_stock>> stocks;
    std::vector<node_id<tree_option>> options;
    for (int s = 0; s != 16; ++s) {
        stocks.push_back(*t.add<tree_stock>(aud, std::uint64_t(100 + s), {.quantity = 10 + s, .last = 100}));
        options.push_back(*t.add<tree_option>(stocks.back(), std::uint64_t(500 + s), {.quantity = 2, .strike = 95}));
    }

    // not carried up until it is settled; a node's own columns are current at once
    assert(t.read(fund).value == 0 && t.read(stocks[0]).quantity == 10 && t.read(options[0]).local == 10);
    assert(t.settle() != 0 && tree_adds_up(t) && t.read(fund).value != 0);
    assert(t.settle() == 0);                              // nothing waiting

    const std::int64_t before = t.read(fund).value;
    t.update(options[3], [](tree_option& o) { o.quantity = 5; });
    assert(t.read(options[3]).local == 25 && t.read(stocks[3]).options == 10 && t.read(fund).value == before);
    t.settle();
    assert(t.read(stocks[3]).options == 25 && t.read(fund).value == before + 15 * 2 && tree_adds_up(t));

    // a rate still goes down at once; what it changes above waits
    t.update(aud, [](tree_currency& c) { c.fx = 3; });
    assert(t.read(stocks[5]).fx == 3 && t.read(stocks[5]).value == t.read(stocks[5]).local * 3);
    t.settle();
    assert(tree_adds_up(t));

    // writers on every level and a thread that settles: every settle leaves nothing torn, and the last is exact
    std::atomic<bool> stop{false};
    std::vector<std::thread> writers;
    for (int w = 0; w != 3; ++w)
        writers.emplace_back([&, w] {
            for (int r = 0; r != 20000; ++r) {
                t.update(options[std::size_t((r * 3 + w) % 16)], [r](tree_option& o) { o.quantity = 1 + r % 9; });
                t.update(stocks[std::size_t((r * 3 + w) % 16)], [r](tree_stock& s) { s.last = 90 + r % 30; });
                if (w == 0 && r % 128 == 0)
                    t.update(aud, [r](tree_currency& c) { c.fx = 1 + (r / 128) % 4; });
            }
        });
    std::thread settler([&] {
        while (!stop.load())
            t.settle();
    });
    for (auto& w : writers)
        w.join();
    stop.store(true);
    settler.join();
    t.settle();
    assert(tree_adds_up(t) && t.settle() == 0);

    const tree copy = t.clone();                          // a clone of a deferred tree is handed over settled
    assert(tree_adds_up(copy) && copy.read(fund).value == t.read(fund).value);
    pass("concurrent_tree: deferred, a change waits at its parent; settle() brings every level up, exactly");
}

void test_tree_is_exact_under_writers_on_every_level()
{
    static constexpr int currencies = 4, stocks = 16, options = 2, rounds = 4000;
    tree t;
    const auto fund = *t.add<tree_book>(1, {});
    std::vector<node_id<tree_currency>> ccy;
    std::vector<node_id<tree_stock>> stk;
    std::vector<node_id<tree_option>> opt;
    for (int c = 0; c != currencies; ++c)
        ccy.push_back(*t.add<tree_currency>(fund, std::uint64_t(c), {.fx = 1}));

    // stocks and options arrive while prices and rates are already moving
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    threads.emplace_back([&] {
        while (!go.load()) {}
        for (int s = 0; s != stocks; ++s) {
            stk.push_back(*t.add<tree_stock>(ccy[std::size_t(s % currencies)], std::uint64_t(100 + s),
                                             {.quantity = 10 + s, .last = 100}));
            for (int o = 0; o != options; ++o)
                opt.push_back(*t.add<tree_option>(stk.back(), std::uint64_t(1000 + s * options + o),
                                                  {.quantity = 1 + o, .strike = 90 + 20 * o}));
        }
    });
    for (int w = 0; w != 3; ++w)                          // prices, by key: a stock that is not there yet is skipped
        threads.emplace_back([&, w] {
            while (!go.load()) {}
            for (int r = 0; r != rounds; ++r)
                for (int s = w; s < stocks; s += 3)
                    if (const auto id = t.find<tree_stock>(std::uint64_t(100 + s)))
                        t.update(*id, [r, s](tree_stock& k) { k.last = 80 + (r * 7 + s) % 50; });
        });
    threads.emplace_back([&] {                            // rates
        while (!go.load()) {}
        for (int r = 0; r != rounds; ++r)
            t.update(ccy[std::size_t(r % currencies)], [r](tree_currency& c) { c.fx = 1 + r % 5; });
    });
    std::atomic<bool> stop{false};
    std::thread reader([&] {                              // a reader never sees a row that disagrees with itself
        while (!stop.load())
            t.for_each<tree_stock>([](node_id<tree_stock>, std::uint64_t, const tree_stock& s) {
                assert(s.local == s.quantity * s.last + s.options && s.value == s.local * s.fx);
            });
    });
    go.store(true);
    for (auto& th : threads)
        th.join();
    stop.store(true);
    reader.join();

    // every level is what the level below it adds up to, to the last unit
    assert(t.size<tree_stock>() == stocks && t.size<tree_option>() == stocks * options);
    std::int64_t book_value = 0;
    for (const auto c : ccy) {
        const tree_currency currency = t.read(c);
        std::int64_t local = 0, value = 0;
        t.for_each_child<tree_stock>(c, [&](node_id<tree_stock> s) {
            const tree_stock stock = t.read(s);
            std::int64_t in_options = 0;
            t.for_each_child<tree_option>(s, [&](node_id<tree_option> o) {
                const tree_option option = t.read(o);
                assert(option.underlying == stock.last);
                assert(option.local == option.quantity * (stock.last > option.strike ? stock.last - option.strike : 0));
                in_options += option.local;
            });
            assert(stock.fx == currency.fx && stock.options == in_options);
            assert(stock.local == stock.quantity * stock.last + in_options && stock.value == stock.local * stock.fx);
            local += stock.local;
            value += stock.value;
        });
        assert(currency.local == local && currency.value == value);
        book_value += value;
    }
    assert(t.read(fund).value == book_value && book_value != 0);
    pass("concurrent_tree: exact under writers on every level, with nodes arriving (4 writers, a reader)");
}

} // namespace

void run_concurrent_tree_tests()
{
    test_tree_follows_down_and_sums_up();
    test_tree_reads_as_a_table();
    test_tree_walks();
    test_tree_events_and_traces();
    test_tree_clones_for_a_scenario();
    test_tree_deferred_settles_exactly();
    test_tree_is_exact_under_writers_on_every_level();
}

#else

void run_concurrent_tree_tests() {}

#endif
