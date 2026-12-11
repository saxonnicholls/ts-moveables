//
//  interfaces/table_row_test.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  The row contract as an interface (TSMoveables/interfaces/table_row.hpp): the same rows behind a vtable, through
//  table_row_adapter, pass the same kit; any_table_row brings a table_row back to the concept, as a value that
//  copies. C++20 with snicholls-core; as C++17 this file is empty.
//

#include "../test_helpers.hpp"

#include "../../TSMoveables/concepts/detect.hpp"

// Not with MSVC: snicholls-core's struct reflection, which gives a plain struct its columns, does not compile there
// (C1009, macros nested too deeply)
#if TS_MOVEABLES_HAS_CONCEPTS && defined(__has_include) && (!defined(_MSC_VER) || defined(__clang__))
#if __has_include(<snicholls/core/sql_value.hpp>)
#define TS_MOVEABLES_TEST_TABLE_ROW 1
#endif
#endif

#if defined(TS_MOVEABLES_TEST_TABLE_ROW)

#include "../support/table_row_models.hpp"

namespace {

using namespace table_row_tests;

static_assert(std::is_abstract_v<table_row> && std::has_virtual_destructor_v<table_row>);
static_assert(std::is_copy_constructible_v<any_table_row> && std::is_nothrow_move_constructible_v<any_table_row>);

void test_rows_behind_the_interface()
{
    table_row_adapter<position> owned(position{7, "JPM", 100, 251.5, 0.25f, side::sell, true, 240.0, 3});
    table_row& as_interface = owned;
    auto f = check_table_row(as_interface);
    print(f);
    assert(f.empty() && as_interface.columns() == 9 && as_interface.column_name(1) == "name");

    // Bound to somebody else's row: writes land there
    std::vector<double> prices{1, 2, 3};
    table_row_adapter<std::vector<double>&> bound(prices);
    assert(bound.set(1, table_cell(9.0)) && prices[1] == 9.0);
    f = check_table_row(static_cast<table_row&>(bound));
    print(f);
    assert(f.empty());
    // Its copy owns a row of its own
    std::unique_ptr<table_row> copy = bound.clone();
    assert(copy->set(1, table_cell(5.0)) && prices[1] == 9.0 && copy->get(1) == table_cell(5.0));

    table_row_adapter<objects::listing> object;
    f = check_table_row(static_cast<table_row&>(object));
    print(f);
    assert(f.empty() && object.columns() == 4);

    for (row_fault fault : {row_fault::truncates, row_fault::changes_when_refusing, row_fault::writes_a_neighbour,
                            row_fault::names_twice, row_fault::past_the_end}) {
        table_row_adapter<faulty_row> faulty(fault);
        assert(!check_table_row(static_cast<table_row&>(faulty)).empty());
    }
    pass("table row interface: a struct, a bound vector and an object of fields pass the kit behind the vtable; faults are caught there too");
}

void test_any_table_row_is_a_value_and_a_row()
{
    any_table_row a = any_table_row::of(position{7, "JPM", 100, 251.5, 0.25f, side::buy, true, std::nullopt, 3});
    any_table_row b = a;                            // a copy: its own row
    assert(b.set(3, table_cell(300.0)) && a.get(3) == table_cell(251.5) && b.get(3) == table_cell(300.0));
    b = a;
    assert(b.get(3) == table_cell(251.5));

    // It is a row: the kit, and the concept's functions, take it as they take a struct
    auto f = check_table_row(a);
    print(f);
    assert(f.empty());
    assert(row_columns(a) == 9 && row_column_index(a, "last") == 3u && row_get(a, 1) == table_cell(std::string("JPM")));
    assert(row_set(a, 2, table_cell(5.0)) && a.get(2) == table_cell(5.0));

    // A row of rows chosen at run time: two different shapes in one container
    std::vector<any_table_row> mixed;
    mixed.push_back(any_table_row::of(std::vector<double>{1, 2}));
    mixed.push_back(any_table_row::of(std::tuple<std::int64_t, std::string>{4, "four"}));
    assert(mixed[0].columns() == 2 && mixed[1].get(1) == table_cell(std::string("four")));
    pass("table row interface: any_table_row copies its row, passes the kit, and is itself a row");
}

} // namespace

void run_table_row_interface_tests()
{
    test_rows_behind_the_interface();
    test_any_table_row_is_a_value_and_a_row();
}

#else

void run_table_row_interface_tests() {}

#endif
