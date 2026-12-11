//
//  concepts/table_row_test.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  The row contract as a concept (TSMoveables/concepts/table_row.hpp): every kind of row a table takes passes the
//  one conformance kit as itself, cells are reached at compile time and at run time, and a row that breaks the
//  contract is caught. C++20 with snicholls-core; as C++17 this file is empty.
//

#include "../test_helpers.hpp"

#include "../../TSMoveables/concepts/detect.hpp"

// Not with MSVC: snicholls-core's struct reflection, which gives a plain struct its columns, does not compile there
// (C1009, macros nested too deeply)
#if TS_MOVEABLES_HAS_CONCEPTS && defined(__has_include) && (!defined(_MSC_VER) || defined(__clang__))
#if __has_include(<snicholls/core/sql_value.hpp>) && __has_include(<snicholls/core/overloaded.hpp>)
#define TS_MOVEABLES_TEST_TABLE_ROW 1
#endif
#endif

#if defined(TS_MOVEABLES_TEST_TABLE_ROW)

#include <snicholls/core/overloaded.hpp>

#include "../support/table_row_models.hpp"

namespace {

using namespace table_row_tests;

static_assert(table_row_type<position> && static_columns_v<position> == 9);
static_assert(table_row_type<std::tuple<std::int64_t, double, std::string>> && table_row_type<std::array<double, 8>>);
static_assert(table_row_type<std::vector<double>> && static_columns_v<std::vector<double>> == dynamic_columns);
static_assert(table_row_type<objects::listing> && static_columns_v<objects::listing> == 4);   // code, bid, ask, volume
static_assert(table_row_type<faulty_row> && table_row_like<faulty_row> && is_table_row_like_v<faulty_row>);
static_assert(table_row_type<any_table_row> && table_row_type<const position>);
static_assert(!table_row_type<int> && !table_row_type<std::string> && !table_row_like<position>);
static_assert(has_table_cell_v<double> && has_table_cell_v<side> && has_table_cell_v<std::optional<double>> &&
              has_table_cell_v<std::string> && !has_table_cell_v<std::vector<int>>);
// row_cell is the member itself: a reference of the member's type, const through a const row
static_assert(std::is_same_v<decltype(row_cell<3>(std::declval<position&>())), double&> &&
              std::is_same_v<decltype(row_cell<3>(std::declval<const position&>())), const double&>);

template <table_row_type Row>
std::size_t constrained_width(const Row& row) { return row_columns(row); }

void test_every_kind_of_row_keeps_the_contract()
{
    position p{7, "JPM", 100, 251.5, 0.25f, side::sell, true, 240.0, 3};
    auto f = check_table_row(p);
    print(f);
    assert(f.empty());
    assert(p.security == 7 && p.name == "JPM" && p.last == 251.5 && p.way == side::sell && p.stop == 240.0);   // put back

    std::tuple<std::int64_t, double, std::string> t{1, 2.5, "x"};
    f = check_table_row(t);
    print(f);
    assert(f.empty());

    std::array<double, 8> a{};
    a[3] = 1.25;
    f = check_table_row(a);
    print(f);
    assert(f.empty() && constrained_width(a) == 8);

    std::vector<double> v{1, 2, 3, 4, 5};
    f = check_table_row(v);
    print(f);
    assert(f.empty() && constrained_width(v) == 5);

    std::pair<int, bool> pr{1, true};
    f = check_table_row(pr);
    print(f);
    assert(f.empty());

    objects::listing l;
    f = check_table_row(l);
    print(f);
    assert(f.empty());

    faulty_row sound(row_fault::none);
    f = check_table_row(sound);
    print(f);
    assert(f.empty());
    pass("table row concept: a struct, a tuple, a pair, an array, a vector, an object of fields and a run-time row pass the kit as themselves");
}

void test_cells_at_compile_time_and_at_run_time()
{
    position p{7, "JPM", 100, 251.5, 0.25f, side::buy, true, std::nullopt, 3};

    // Compile time: the member itself
    row_cell<3>(p) = 252.0;
    row_cell<2>(p) *= 2;
    assert(p.last == 252.0 && p.quantity == 200);

    // Run time, typed: an overloaded set is called with the cell itself
    int doubles = 0, others = 0;
    const auto bump = overloaded{[&](double& x) { x += 1; ++doubles; }, [&](auto&) { ++others; }};
    for (std::size_t c = 0; c < row_columns(p); ++c)
        assert(row_visit(p, c, bump));
    assert(!row_visit(p, 9, bump));
    assert(doubles == 2 && others == 7 && p.quantity == 201 && p.last == 253.0);

    // Run time, as values
    assert(row_get(p, 0) == table_cell(std::int64_t{7}) && row_get(p, 1) == table_cell(std::string("JPM")));
    assert(row_get(p, 5) == table_cell(std::int64_t{1}) && row_get(p, 7) == table_cell(sql_null));    // an enum; an empty optional
    assert(row_set(p, 5, table_cell(std::int64_t{2})) && p.way == side::sell);
    assert(row_set(p, 7, table_cell(240.0)) && p.stop == 240.0 && row_set(p, 7, table_cell(sql_null)) && !p.stop);
    assert(row_set(p, 3, table_cell(std::int64_t{250})) && p.last == 250.0);          // an integer a double holds exactly
    assert(!row_set(p, 0, table_cell(1.5)) && !row_set(p, 8, table_cell(std::int64_t{300})) && p.lots == 3);
    assert(!row_set(p, 4, table_cell(0.1)) && row_set(p, 4, table_cell(0.5)) && p.weight == 0.5f);   // 0.1 is not a float
    assert(!row_set(p, 2, table_cell(std::string("many"))) && p.quantity == 201);

    // Names
    assert(row_column_name(p, 3) == "last" && row_column_index(p, "quantity") == 2u && !row_column_index(p, "nothing"));

    // Through a const row: read, never written
    const position& fixed = p;
    double seen = 0;
    assert(row_visit(fixed, 3, overloaded{[&](const double& x) { seen = x; }, [](const auto&) {}}) && seen == 250.0);

    // An object of fields: the leaves, depth-first
    objects::listing l;
    row_cell<0>(l) = 1001;
    row_cell<1>(l) = 9.5;                           // book.bid
    row_cell<2>(l) = 9.75;                          // book.ask
    assert(static_cast<objects::book<objects::quote>&>(l).value.objects::ask<double>::value == 9.75);
    assert(row_get(l, 1) == table_cell(9.5) && row_set(l, 3, table_cell(std::int64_t{500})) && row_cell<3>(l) == 500);

    // A vector: its width is its size
    std::vector<std::int32_t> v(4, 0);
    assert(row_set(v, 3, table_cell(std::int64_t{9})) && v[3] == 9 && !row_set(v, 4, table_cell(std::int64_t{9})));
    pass("table row concept: cells by row_cell at compile time, by row_visit with an overloaded set, and as values; nothing truncated");
}

void test_the_kit_catches_each_fault()
{
    for (row_fault fault : {row_fault::truncates, row_fault::changes_when_refusing, row_fault::writes_a_neighbour,
                            row_fault::names_twice, row_fault::past_the_end}) {
        faulty_row row(fault);
        assert(!check_table_row(row).empty());
    }
    pass("table row concept: a row that truncates, changes when refusing, writes a neighbour, repeats a name or answers past the end is caught");
}

} // namespace

void run_table_row_concept_tests()
{
    test_every_kind_of_row_keeps_the_contract();
    test_cells_at_compile_time_and_at_run_time();
    test_the_kit_catches_each_fault();
}

#else

void run_table_row_concept_tests() {}

#endif
