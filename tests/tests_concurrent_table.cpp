//
//  tests_concurrent_table.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  concurrent/concurrent_table.hpp: a table any thread may update, where nobody waits. C++20 with snicholls-core;
//  as C++17 this file is empty.
//

#include "test_helpers.hpp"

#include "../TSMoveables/concepts/detect.hpp"

// Not with MSVC: snicholls-core's struct reflection, which gives a plain struct its columns, does not compile there
// (C1009, macros nested too deeply)
#if TS_MOVEABLES_HAS_CONCEPTS && defined(__has_include) && (!defined(_MSC_VER) || defined(__clang__))
#if __has_include(<snicholls/core/sql_value.hpp>) && __has_include(<snicholls/core/overloaded.hpp>)
#define TS_MOVEABLES_TEST_CONCURRENT_TABLE 1
#endif
#endif

#if defined(TS_MOVEABLES_TEST_CONCURRENT_TABLE)

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <snicholls/core/overloaded.hpp>

#include "../TSMoveables/concurrent/concurrent_table.hpp"
#include "support/table_row_models.hpp"

namespace {

using namespace snicholls;

struct position {
    std::int64_t security = 0;
    double quantity = 0, entry = 0, last = 0;
    double pnl = 0, pnl_home = 0;                   // derived
};
struct book {
    double fx = 1;                                  // security currency to the portfolio's
};
void value_position(position& p, const book& b)
{
    p.pnl = p.quantity * (p.last - p.entry);
    p.pnl_home = p.pnl * b.fx;
}
using positions = concurrent_table<position, std::int64_t, book>;

static_assert(positions::rows_in_place);
static_assert(!std::is_copy_constructible_v<positions>);

void test_rows_are_updated_and_derived()
{
    positions t({.derive = value_position});
    assert(t.size() == 0 && !t.find(1001) && !t.read(1001) && !t.update(1001, [](position&) {}));

    const table_handle jpm = *t.upsert(1001, position{1001, 500, 240.0, 240.0});
    const table_handle bhp = *t.upsert(2002, position{2002, 1000, 45.0, 46.0});
    assert(t.size() == 2 && t.find(1001) == jpm && t.find(2002) == bhp && !(jpm == bhp));
    assert(t.read(bhp).pnl == 1000.0);              // derived on the way in

    // A row update: by handle, by key
    assert(t.update(jpm, [](position& p) { p.last = 251.5; }));
    assert(t.read(jpm).pnl == 5750.0 && t.read(1001)->last == 251.5);
    assert(t.update(std::int64_t{2002}, [](position& p) { p.last = 44.0; }) && t.read(bhp).pnl == -1000.0);

    // One cell: at compile time; at run time as a value; at run time as the cell itself, with an overloaded set
    assert(t.set<3>(jpm, 252.0) && t.read(jpm).pnl == 6000.0);
    assert(t.set(jpm, 1, table_cell(std::int64_t{100})) && t.read(jpm).pnl == 1200.0);
    assert(!t.set(jpm, 0, table_cell(1.5)) && !t.set(jpm, 99, table_cell(1.0)) && t.read(jpm).security == 1001);
    assert(t.visit(jpm, 3, overloaded{[](double& last) { last += 1; }, [](std::int64_t&) {}}));
    assert(t.read(jpm).last == 253.0 && t.read(jpm).pnl == 1300.0);

    // Each publication is one version
    std::uint64_t version = 0;
    t.read(jpm, &version);
    assert(version == t.version(jpm));
    t.set<3>(jpm, 254.0);
    assert(t.version(jpm) == version + 1);

    // Replacing a row keeps its place
    assert(t.upsert(1001, position{1001, 1, 1.0, 2.0}) == jpm && t.size() == 2 && t.read(jpm).pnl == 1.0);
    pass("concurrent_table: rows put in, found, updated by handle, key and cell; the rest of the row derived each time");
}

void test_a_column_update_derives_every_row()
{
    positions t({.derive = value_position});
    for (std::int64_t i = 1; i <= 200; ++i)
        t.upsert(i, position{i, 10, 100.0, 100.0 + static_cast<double>(i)});
    assert(t.read(7)->pnl_home == 70.0);

    std::uint64_t before = 0;
    t.params(&before);
    t.update_params([](book& b) { b.fx = 1.5; });   // the portfolio's currency moved
    std::uint64_t after = 0;
    assert(t.params(&after).fx == 1.5 && after == before + 1);
    t.for_each([](table_handle, std::int64_t key, const position& p) {
        assert(p.pnl == 10.0 * static_cast<double>(key) && p.pnl_home == p.pnl * 1.5);
    });
    t.set_params(book{2.0});
    assert(t.read(200)->pnl_home == 4000.0);

    // A column whose values differ by row
    t.update_each([](const std::int64_t& key, position& p) { p.quantity = static_cast<double>(key); });
    assert(t.read(9)->pnl == 81.0 && t.read(9)->pnl_home == 162.0);

    // A row that arrives after the parameters changed is derived with what is current
    t.upsert(999, position{999, 1, 0.0, 5.0});
    assert(t.read(999)->pnl_home == 10.0);
    pass("concurrent_table: a change to the parameters derives every row again; update_each changes a column row by row");
}

void test_listeners_see_every_change_in_order()
{
    positions t({.derive = value_position});
    struct seen {
        std::size_t column;
        double was, is;
    };
    std::vector<seen> cells;
    std::vector<std::uint64_t> versions;
    int inserted = 0;
    table_connection c = t.on_change([&](const positions::change& ch) {
        inserted += ch.inserted;
        versions.push_back(ch.version);
        if (!ch.inserted)
            ch.for_each_changed([&](std::size_t column, const table_cell& was, const table_cell& is) {
                cells.push_back(seen{column, std::get<double>(was), std::get<double>(is)});
            });
    });
    const table_handle h = *t.upsert(1, position{1, 100, 0.665, 0.665});
    assert(inserted == 1 && cells.empty());

    t.set<3>(h, 0.775);                             // last: 0.665 to 0.775, and what follows from it
    assert(cells.size() == 3 && cells[0].column == 3 && cells[0].was == 0.665 && cells[0].is == 0.775);
    assert(cells[1].column == 4 && cells[2].column == 5 && std::abs(cells[1].is - 11.0) < 1e-9);
    assert(versions.size() == 2 && versions[1] == versions[0] + 1);

    // A change that changes nothing is still a publication, with no cell that differs
    cells.clear();
    t.update(h, [](position&) {});
    assert(cells.empty() && versions.size() == 3);

    // The parameters: told once, then each row
    int params_told = 0;
    table_connection pc = t.on_params([&](const book& b) { params_told += b.fx == 2.0; });
    t.set_params(book{2.0});
    assert(params_told == 1 && cells.size() == 1 && cells[0].column == 5);

    // A listener that changes the row it is told about: its change is applied next, by the same thread
    int depth = 0;
    table_connection again = t.on_change([&](const positions::change& ch) {
        if (ch.after.quantity == 100 && depth++ == 0)
            t.update(ch.row, [](position& p) { p.quantity = 200; });
    });
    t.set<3>(h, 1.0);
    assert(t.read(h).quantity == 200 && std::abs(t.read(h).pnl - 200 * (1.0 - 0.665)) < 1e-9);

    // Disconnected: not told again
    c.disconnect();
    again.disconnect();
    const std::size_t told = versions.size();
    t.set<3>(h, 2.0);
    assert(versions.size() == told && !c.connected() && pc.connected());
    pass("concurrent_table: a listener is given each change before and after, cell by cell, in order; it may change the row again");
}

struct named {
    std::string name;
    std::vector<double> history;
    double last = 0, mean = 0;
};

void test_every_kind_of_row()
{
    // A tuple
    concurrent_table<std::tuple<std::int64_t, double, double>, int> tuples(
        {.derive = [](auto& row, const no_table_params&) { std::get<2>(row) = std::get<1>(row) * 2; }});
    const auto th = *tuples.upsert(1, {7, 1.5, 0.0});
    tuples.set<1>(th, 4.0);
    assert(std::get<2>(tuples.read(th)) == 8.0);  // (in place only where the standard library's tuple is trivially copyable)

    // An array: a row of an FX matrix
    concurrent_table<std::array<double, 4>, int> arrays;
    const auto ah = *arrays.upsert(0, {1, 2, 3, 4});
    arrays.set(ah, 2, table_cell(9.0));
    assert(arrays.read(ah)[2] == 9.0 && decltype(arrays)::rows_in_place);

    // A vector: its width is its own; published as immutable copies
    concurrent_table<std::vector<double>, std::string> vectors;
    const auto vh = *vectors.upsert("curve", std::vector<double>{1, 2, 3});
    vectors.update(vh, [](std::vector<double>& v) { v.push_back(4); });
    assert(vectors.set(vh, 3, table_cell(8.0)) && !vectors.set(vh, 4, table_cell(8.0)));
    assert(vectors.read(vh) == (std::vector<double>{1, 2, 3, 8}) && !decltype(vectors)::rows_in_place);

    // A struct with a string and a vector in it
    concurrent_table<named, std::string> names({.derive = [](named& n, const no_table_params&) {
        n.history.push_back(n.last);
        double sum = 0;
        for (double x : n.history)
            sum += x;
        n.mean = sum / static_cast<double>(n.history.size());
    }});
    names.upsert("JPM", named{"JPMorgan Chase and Company, a name long enough to allocate", {}, 10});
    names.update(std::string("JPM"), [](named& n) { n.last = 20; });
    assert(names.read(std::string("JPM"))->mean == 15.0 && names.read(std::string("JPM"))->history.size() == 2);

    // A row whose shape is chosen at run time
    concurrent_table<any_table_row, int> anything;
    const auto xh = *anything.upsert(1, any_table_row::of(std::tuple<std::int64_t, std::string>{4, "four"}));
    assert(anything.set(xh, 1, table_cell(std::string("five"))) && anything.read(xh).get(1) == table_cell(std::string("five")));

    // An object of fields, as a library above this one has them
    concurrent_table<table_row_tests::objects::listing, int> objects;
    const auto oh = *objects.upsert(1, {});
    objects.set<2>(oh, 9.75);                       // book.ask: the leaves, depth-first
    assert(objects.set(oh, 3, table_cell(std::int64_t{500})));
    const auto listed = objects.read(oh);
    assert(row_cell<2>(listed) == 9.75 && row_cell<3>(listed) == 500);
    pass("concurrent_table: a tuple, an array, a vector, a struct with strings, a run-time row and an object of fields as rows");
}

void test_many_threads_lose_nothing()
{
    constexpr int rows = 64, writers = 6, each = 60000;
    positions t({.derive = value_position});
    for (std::int64_t i = 0; i < rows; ++i)
        t.upsert(i, position{i, 1, 0.0, 0.0});
    std::atomic<std::uint64_t> publications{0};
    table_connection c = t.on_change([&](const positions::change& ch) {
        // In order for each row, and never torn: what is derived always matches what it was derived from
        assert(ch.inserted || ch.after.last >= ch.before.last);
        assert(ch.after.pnl == ch.after.quantity * (ch.after.last - ch.after.entry));
        publications.fetch_add(1, std::memory_order_relaxed);
    });

    std::atomic<bool> stop{false};
    std::thread reader([&] {
        while (!stop.load(std::memory_order_acquire))
            for (std::int64_t i = 0; i < rows; ++i) {
                const position p = *t.read(i);      // never torn
                assert(p.security == i && p.pnl == p.last && (p.pnl_home == p.pnl * 1.0 || p.pnl_home == p.pnl * 2.0 ||
                                                              p.pnl_home == p.pnl * 3.0));
            }
    });
    std::thread currency([&] {
        for (int i = 0; i < 300; ++i)
            t.set_params(book{1.0 + static_cast<double>(i % 3)});
        t.set_params(book{2.0});
    });
    std::vector<std::thread> threads;
    for (int w = 0; w < writers; ++w)
        threads.emplace_back([&, w] {
            for (int i = 0; i < each; ++i)
                t.update(std::int64_t{(i * 7 + w) % rows}, [](position& p) { p.last += 1; });   // every writer on every row
        });
    for (auto& th : threads)
        th.join();
    currency.join();
    stop = true;
    reader.join();

    double total = 0;
    t.for_each([&](table_handle, std::int64_t, const position& p) {
        total += p.last;
        assert(p.pnl == p.last && p.pnl_home == p.pnl * 2.0);      // every row derived with the last parameters
    });
    assert(total == static_cast<double>(writers) * each);          // no update lost, none applied twice
    assert(publications.load() > 0);
    pass("concurrent_table: 6 writers on every row, a currency changing 300 times and a reader: 360,000 updates, none lost, no row torn or stale");
}

void test_one_row_under_contention()
{
    positions t({.derive = value_position});
    const table_handle h = *t.upsert(1, position{1, 1, 0.0, 0.0});
    std::atomic<std::uint64_t> publications{0};
    assert(t.version(h) == 2);
    table_connection c = t.on_change([&](const positions::change&) { publications.fetch_add(1, std::memory_order_relaxed); });
    constexpr int writers = 8, each = 50000;
    std::vector<std::thread> threads;
    for (int w = 0; w < writers; ++w)
        threads.emplace_back([&] {
            for (int i = 0; i < each; ++i)
                t.update(h, [](position& p) { p.last += 1; });
        });
    for (auto& th : threads)
        th.join();
    assert(t.read(h).last == static_cast<double>(writers) * each);
    // Changes left for the holder are applied together: never more publications than updates
    const std::uint64_t at_start = 2;               // an empty row, then the row that was put in
    assert(publications.load() <= static_cast<std::uint64_t>(writers) * each);
    assert(t.version(h) == at_start + publications.load());         // each publication told once, none missed
    pass("concurrent_table: 8 writers on one row: every change applied once, changes that met published together");
}

void test_a_fetch_does_not_undo_what_arrived()
{
    positions t({.derive = value_position});
    for (std::int64_t i = 1; i <= 4; ++i)
        t.upsert(i, position{i, 10, 100.0, 100.0});
    const positions::fetch_mark mark = t.mark();    // the query starts ...
    t.set<3>(*t.find(2), 150.0);                    // ... and a price arrives while it runs
    const std::map<std::int64_t, position> fetched = {
        {1, position{1, 20, 100.0, 101.0}}, {2, position{2, 20, 100.0, 101.0}}, {5, position{5, 5, 1.0, 2.0}}};
    const positions::merge_report r = t.merge(mark, fetched);
    assert(r.written == 1 && r.yielded == 1 && r.inserted == 1 && r.refused == 0);
    assert(t.read(1)->quantity == 20 && t.read(1)->pnl == 20.0);
    assert(t.read(2)->quantity == 10 && t.read(2)->last == 150.0);     // kept what arrived
    assert(t.read(5)->pnl == 5.0 && t.size() == 5);
    pass("concurrent_table: a fetched table is merged; a row that changed since the fetch began keeps what it has, and is reported");
}

struct exposure {
    double pnl_home = 0;
    std::int64_t count = 0;
};

void test_a_table_listens_to_a_table()
{
    positions book_a({.derive = value_position});
    // One row for each sector: the sum of its positions' profit, kept up to date by the changes themselves
    concurrent_table<exposure, std::int64_t> by_sector;
    for (std::int64_t sector = 0; sector < 3; ++sector)
        by_sector.upsert(sector, exposure{});
    table_connection l = link(book_a, by_sector, [](const positions::change& ch, auto& target) {
        const double delta = ch.after.pnl_home - (ch.inserted ? 0.0 : ch.before.pnl_home);
        const std::int64_t added = ch.inserted ? 1 : 0;
        target.update(ch.key % 3, [delta, added](exposure& e) {
            e.pnl_home += delta;
            e.count += added;
        });
    });
    for (std::int64_t i = 0; i < 30; ++i)
        book_a.upsert(i, position{i, 1, 0.0, 1.0});
    std::vector<std::thread> threads;
    for (int w = 0; w < 4; ++w)
        threads.emplace_back([&] {
            for (int i = 0; i < 20000; ++i)
                book_a.update(std::int64_t{i % 30}, [](position& p) { p.last += 1; });
        });
    for (auto& th : threads)
        th.join();
    book_a.set_params(book{2.0});

    double direct[3] = {0, 0, 0};
    book_a.for_each([&](table_handle, std::int64_t key, const position& p) { direct[key % 3] += p.pnl_home; });
    for (std::int64_t sector = 0; sector < 3; ++sector) {
        const exposure e = *by_sector.read(sector);
        assert(e.count == 10 && std::abs(e.pnl_home - direct[sector]) < 1e-6);
    }
    pass("concurrent_table: a table of sums listens to a table of positions through link(), and agrees with it after 80,000 updates and a currency change");
}

void test_a_full_table_refuses()
{
    concurrent_table<position, int> t({.capacity = 64});
    for (int i = 0; i < 64; ++i)
        assert(t.upsert(i, position{}));
    assert(!t.upsert(64, position{}) && t.size() == 64 && t.upsert(3, position{3}) && t.read(3)->security == 3);
    pass("concurrent_table: a table at its capacity refuses a new row and still takes updates");
}

} // namespace

void run_concurrent_table_tests()
{
    test_rows_are_updated_and_derived();
    test_a_column_update_derives_every_row();
    test_listeners_see_every_change_in_order();
    test_every_kind_of_row();
    test_many_threads_lose_nothing();
    test_one_row_under_contention();
    test_a_fetch_does_not_undo_what_arrived();
    test_a_table_listens_to_a_table();
    test_a_full_table_refuses();
}

#else

void run_concurrent_table_tests() {}

#endif
