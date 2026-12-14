//
//  tests_tree_view.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  concurrent/tree_view.hpp: what is open, what is hidden, the lines that leaves, a window on them, the row of a
//  line to an overloaded set; and a table's rows filtered, ordered and windowed. A view while writers run.
//

#include "test_helpers.hpp"

#if __cplusplus >= 202002L

#include "../TSMoveables/concurrent/tree_view.hpp"
#include "../TSMoveables/finance/instrument_tree.hpp"

#include <snicholls/core/overloaded.hpp>

#include <atomic>
#include <string>
#include <thread>
#include <vector>

using namespace snicholls;
using namespace snicholls::instruments;

namespace {

using view_type = tree_view<portfolio_tree>;

// The lines as text: depth, +/- for shut/open with children, the kind's place, the slot
std::string drawn(const std::vector<tree_line>& lines)
{
    std::string out;
    for (const tree_line& l : lines) {
        out += std::string(l.depth, ' ');
        out += !l.has_children ? '.' : l.open ? '-' : '+';
        out += std::to_string(l.kind) + ":" + std::to_string(l.slot) + "\n";
    }
    return out;
}

void test_tree_view_opens_hides_and_windows()
{
    portfolio_tree tree(portfolio_tree::options{.capacity = 256});
    const auto fund = *tree.add<portfolio>(1, {});
    const auto usd = *tree.add<currency>(fund, 840, {.fx = 1});
    const auto aud = *tree.add<currency>(fund, 36, {.fx = 0.5});
    const auto bhp = *tree.add<equity>(aud, 1001, {.quantity = 100, .price = 45});
    const auto csl = *tree.add<equity>(aud, 1002, {.quantity = 10, .price = 300});
    const auto call = *tree.add<option<equity>>(bhp, 5001, {.quantity = 1, .price = 2, .multiplier = 100});
    const auto dollars = *tree.add<cash>(usd, 2001, {.quantity = 1000, .price = 1});
    (void)csl, (void)call, (void)dollars;

    const auto P = view_type::index<portfolio>, C = view_type::index<currency>, E = view_type::index<equity>;
    view_type view(tree);

    // nothing open: the roots, and that there is something under them
    assert(view.refresh() == (std::vector<tree_line>{{P, 0, fund.slot, false, true}}));

    // opened one at a time; children in the order they were added
    view.open(fund);
    assert(drawn(view.refresh()) == "-" + std::to_string(P) + ":0\n +" + std::to_string(C) + ":0\n +" + std::to_string(C) + ":1\n");
    view.open(aud);
    view.refresh();
    assert(view.lines().size() == 5 && view.lines()[3].kind == E && view.lines()[3].slot == bhp.slot && view.lines()[4].slot == csl.slot);
    assert(view.lines()[3].has_children && !view.lines()[3].open && !view.lines()[4].has_children);

    // by the line that was clicked
    view.toggle(view.lines()[3]);
    assert(view.refresh().size() == 6 && view.is_open(bhp) && view.lines()[4].depth == 3);
    view.toggle(view.lines()[3]);
    assert(view.refresh().size() == 5 && !view.is_open(bhp));

    // all of it, to a depth, none of it
    view.open_all();
    assert(view.refresh().size() == tree.size());
    view.open_to(1);
    assert(view.refresh().size() == 3 + 2 && view.is_open(aud));          // aud is still open from before
    view.close_all();
    assert(view.refresh().size() == 1);

    // open all, then shut one: what is said of one node wins over what is said of them all
    view.open_all();
    const std::size_t all = view.refresh().size();
    view.toggle(aud);
    view.refresh();
    assert(!view.is_open(aud) && view.lines().size() < all);
    for (std::size_t i = 0; i != view.lines().size(); ++i)
        if (view.lines()[i].kind == C && view.lines()[i].slot == aud.slot) {
            assert(!view.lines()[i].open && view.lines()[i].has_children);
            assert(i + 1 == view.lines().size() || view.lines()[i + 1].depth <= view.lines()[i].depth);
            view.toggle(view.lines()[i]);                              // and by its line, open again
            break;
        }
    assert(view.refresh().size() == all && view.is_open(aud));
    view.close(aud);
    assert(view.refresh().size() < all);
    view.open_all();                                                   // forgets what was shut
    assert(view.refresh().size() == all);
    view.open_to(2);
    view.close(fund);
    assert(view.refresh().size() == 1 && !view.is_open(fund));
    view.open_to(2);
    assert(view.refresh().size() > 1 && view.is_open(fund));
    view.close_all();
    assert(view.refresh().size() == 1);

    // hidden: a kind, and one node, each with what is under it; what is hidden is not something to open
    view.open_all();
    view.hide<option<equity>>();
    view.refresh();
    assert(view.lines().size() == tree.size() - 1);
    for (const tree_line& l : view.lines())
        assert(l.kind != view_type::index<option<equity>> && (l.slot != bhp.slot || l.kind != E || !l.has_children));
    view.show<option<equity>>();
    view.hide(aud);
    assert(view.refresh().size() == tree.size() - 4);
    view.show(aud);
    view.hide<currency>();
    assert(view.refresh().size() == 1 && !view.lines()[0].has_children);
    view.show<currency>();

    // a window on the lines
    view.refresh();
    assert(view.lines(2, 3).size() == 3 && view.lines(2, 3)[0] == view.lines()[2]);
    assert(view.lines(5, 100).size() == tree.size() - 5 && view.lines(99, 5).empty());

    // the row of a line, to an overloaded set: each kind its own way, with its version if asked for
    double fx_seen = 0;
    std::uint64_t version_seen = 0;
    std::size_t equities = 0, others = 0;
    for (const tree_line& l : view.lines())
        view.visit(l, overloaded{
                          [&](const currency& c) { fx_seen += c.fx; },
                          [&](node_id<equity> id, const equity& e, std::uint64_t version) {
                              equities += tree.read(id) == e ? 1 : 0;
                              version_seen = version;
                          },
                          [&](node_id<cash>, const cash&) { ++others; },
                      });
    assert(fx_seen == 1.5 && equities == 2 && others == 1 && version_seen != 0);

    // a node that arrives is on screen at the next refresh, under its parent, after its elder siblings
    const auto late = *tree.add<equity>(aud, 1003, {.quantity = 1, .price = 1});
    view.refresh();
    std::size_t at = 0;
    for (std::size_t i = 0; i != view.lines().size(); ++i)
        if (view.lines()[i].kind == E && view.lines()[i].slot == late.slot)
            at = i;
    assert(at != 0 && view.lines()[at - 1].kind == E && view.lines()[at - 1].slot == csl.slot);
    pass("tree_view: open, shut, hide, a window, the row of a line; children as they were added");
}

void test_tree_view_alongside_writers_and_a_table_view()
{
    portfolio_tree tree(portfolio_tree::options{.capacity = 1024});
    const auto fund = *tree.add<portfolio>(1, {});
    const auto usd = *tree.add<currency>(fund, 840, {.fx = 1});
    std::vector<node_id<equity>> shares;
    for (int s = 0; s != 20; ++s)
        shares.push_back(*tree.add<equity>(usd, std::uint64_t(100 + s), {.quantity = 10.0 + s, .price = 50}));

    // a view refreshed and drawn while prices move and nodes arrive: every line is a node, every row whole
    std::atomic<bool> stop{false};
    std::thread writer([&] {
        for (int r = 0; !stop.load(); ++r) {
            tree.update(shares[std::size_t(r % 20)], [r](equity& e) { e.price = 40 + r % 30; });
            if (r % 500 == 0 && r < 100000)
                tree.add<equity>(usd, std::uint64_t(1000 + r), {.quantity = 1, .price = 1});
        }
    });
    view_type view(tree);
    view.open_all();
    std::size_t frames = 0, last = 0;
    for (; frames != 300; ++frames) {
        const auto& lines = view.refresh();
        assert(lines.size() >= 22 && lines.size() >= last && lines[0].depth == 0);
        last = lines.size();
        for (const tree_line& l : view.lines(0, 40))
            view.visit(l, [](const equity& e) { assert(e.local_value == e.quantity * e.price + e.below_value); });
    }
    stop.store(true);
    writer.join();
    assert(view.refresh().size() == tree.size());

    // a level is a table: its rows filtered, ordered, windowed
    const auto& table = tree.table<equity>();
    table_view rows(table);
    assert(rows.refresh().size() == table.size());
    rows.filter([](const equity& e) { return e.quantity >= 20; });
    assert(rows.refresh().size() == 10);
    rows.order([](const equity& a, const equity& b) { return a.quantity > b.quantity; });
    rows.refresh();
    assert(rows.rows().size() == 10 && table.read(rows.rows()[0]).quantity == 29 && table.read(rows.rows()[9]).quantity == 20);
    assert(rows.rows(8, 5).size() == 2 && table.read(rows.rows(8, 5)[1]).quantity == 20 && rows.rows(50, 5).empty());
    rows.filter(nullptr);
    rows.order(nullptr);
    assert(rows.refresh().size() == table.size() && table.read(rows.rows()[0]).quantity == 10);
    pass("tree_view: refreshed and drawn alongside a writer and arriving nodes; table_view: filter, order, window");
}

} // namespace

void run_tree_view_tests()
{
    test_tree_view_opens_hides_and_windows();
    test_tree_view_alongside_writers_and_a_table_view();
}

#else

void run_tree_view_tests() {}

#endif
