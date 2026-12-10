//
//  interfaces/table_row.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  One row of a table, as an interface: the columns it has, their names, and each cell read and written by its
//  column's index. This is the run-time form, for a row whose shape is chosen while the program runs (a row built
//  from a SQL result, a row from a plug-in). Its concept twin, concepts/table_row.hpp, is the compile-time form,
//  and is what a struct, a std::tuple, a std::array or a std::vector satisfies with no base class and no vtable;
//  adapters there go both ways.
//
//    table_cell      the value of one cell at run time: snicholls-core's sql_value (null, bool, 64-bit integer,
//                    double, text, bytes), so a row filled from SQL and a row read by a listener use one type
//    table_row       the interface
//
//  The contract (checked, for either form, by interfaces/table_row_conformance.hpp):
//    - columns() does not change over the life of a row;
//    - get(c) of a column past the end is null; set(c, v) there returns false;
//    - set(c, v) returns true and the cell then holds v, or returns false and the row is unchanged: a value the
//      column's type cannot hold exactly (text into a number, 300 into a byte, 1.5 into an integer) is refused,
//      never truncated;
//    - after set(c, v) returned true, get(c) is the value v: equal to it, or, where a double cell took an integer it
//      holds exactly, that double;
//    - column_name(c) is empty for a column with no name, and for a column past the end.
//
//  C++20, with snicholls-core on the include path (table_cell is its sql_value).
//

#ifndef interfaces_table_row_hpp
#define interfaces_table_row_hpp

#include <cstddef>
#include <memory>
#include <string_view>

#include <snicholls/core/sql_value.hpp>

namespace snicholls {

// The value of one cell at run time
using table_cell = sql_value;

class table_row {
public:
    virtual ~table_row() = default;

    // How many columns the row has. It never changes for one row.
    virtual std::size_t columns() const noexcept = 0;
    // The column's name: empty if it has none, or there is no such column
    virtual std::string_view column_name(std::size_t column) const noexcept = 0;
    // The cell's value: null for a column past the end, and for a cell whose type has no run-time value
    virtual table_cell get(std::size_t column) const = 0;
    // Writes the cell. False, and the row is unchanged, if there is no such column or its type cannot hold the
    // value exactly.
    virtual bool set(std::size_t column, const table_cell& value) = 0;
    // A copy of the row
    virtual std::unique_ptr<table_row> clone() const = 0;
};

} // namespace snicholls

#endif /* interfaces_table_row_hpp */
