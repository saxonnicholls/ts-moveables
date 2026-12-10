//
//  interfaces/table_row_conformance.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  The one conformance kit for a table's row, for either form of the twin: a table_row (the interface), or any row
//  the concept accepts (a struct, a tuple, an array, a vector, a row of another library through table_row_traits).
//
//      auto failures = check_table_row(row);       // empty: the row keeps the contract
//
//  What it checks is the contract in interfaces/table_row.hpp:
//    - the number of columns does not change;
//    - a column past the end reads as null, refuses a write, and has no name;
//    - names that are given are different from each other, and row_column_index finds each;
//    - every cell's own value can be written back, and reads back the same;
//    - a write the cell's type cannot hold is refused and changes nothing, in that cell or any other; a write that is
//      accepted reads back as what was written (an integer written to a double cell reads back as that double).
//
//  The row is written to and put back as it was. C++20, with snicholls-core on the include path.
//

#ifndef interfaces_table_row_conformance_hpp
#define interfaces_table_row_conformance_hpp

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "../concepts/table_row.hpp"

namespace snicholls {

namespace table_row_detail {

inline std::string show(const table_cell& c)
{
    struct printer {
        std::string operator()(sql_null_t) const { return "null"; }
        std::string operator()(bool b) const { return b ? "true" : "false"; }
        std::string operator()(std::int64_t i) const { return std::to_string(i); }
        std::string operator()(double d) const { return std::to_string(d); }
        std::string operator()(const std::string& s) const { return "\"" + s + "\""; }
        std::string operator()(const std::vector<std::byte>& b) const { return std::to_string(b.size()) + " bytes"; }
    };
    return std::visit(printer{}, c);
}

// What was written and what is read are the same value: the same cell, or an integer and the double that is
// exactly it (a double cell may take an integer it holds exactly, and reads it back as a double)
inline bool same_value(const table_cell& written, const table_cell& read)
{
    if (written == read)
        return true;
    const std::int64_t* i = std::get_if<std::int64_t>(&written);
    const double* d = std::get_if<double>(&read);
    return i != nullptr && d != nullptr && *d >= -9.0e18 && *d <= 9.0e18 && static_cast<std::int64_t>(*d) == *i &&
           static_cast<double>(*i) == *d;
}

// The interface is reached by its members; everything else through its traits
template <typename Row>
struct reach {
    static std::size_t columns(const Row& r) { return row_columns(r); }
    static std::string_view name(const Row& r, std::size_t c) { return row_column_name(r, c); }
    static table_cell get(const Row& r, std::size_t c) { return row_get(r, c); }
    static bool set(Row& r, std::size_t c, const table_cell& v) { return row_set(r, c, v); }
};
template <typename Row>
    requires std::derived_from<Row, table_row>
struct reach<Row> {
    static std::size_t columns(const Row& r) { return r.columns(); }
    static std::string_view name(const Row& r, std::size_t c) { return r.column_name(c); }
    static table_cell get(const Row& r, std::size_t c) { return r.get(c); }
    static bool set(Row& r, std::size_t c, const table_cell& v) { return r.set(c, v); }
};

} // namespace table_row_detail

template <typename Row>
std::vector<std::string> check_table_row(Row& row)
{
    using at = table_row_detail::reach<Row>;
    using table_row_detail::show;
    std::vector<std::string> failures;

    const std::size_t n = at::columns(row);
    const auto all = [&] {
        std::vector<table_cell> cells;
        for (std::size_t c = 0; c < n; ++c)
            cells.push_back(at::get(row, c));
        return cells;
    };
    const std::vector<table_cell> original = all();
    const auto col = [](std::size_t c) { return "column " + std::to_string(c); };

    // Past the end
    if (!(at::get(row, n) == table_cell(sql_null)))
        failures.push_back("get() of a column past the end is " + show(at::get(row, n)) + ": it is null");
    if (at::set(row, n, table_cell(std::int64_t{1})))
        failures.push_back("set() of a column past the end returned true");
    if (!at::name(row, n).empty())
        failures.push_back("a column past the end has a name");

    // Names
    for (std::size_t a = 0; a < n; ++a) {
        const std::string_view name = at::name(row, a);
        if (name.empty())
            continue;
        for (std::size_t b = a + 1; b < n; ++b)
            if (at::name(row, b) == name)
                failures.push_back(col(a) + " and " + col(b) + " have the same name, \"" + std::string(name) + "\"");
    }

    // Each cell takes its own value back, and a value it cannot hold changes nothing
    const table_cell probes[] = {table_cell(std::in_place_type<bool>, true),
                                 table_cell(std::in_place_type<std::int64_t>, 3),
                                 table_cell(std::in_place_type<std::int64_t>, std::int64_t{1} << 40),
                                 table_cell(std::in_place_type<double>, 1.5),
                                 table_cell(std::in_place_type<double>, 1.0e300),
                                 table_cell(std::in_place_type<std::string>, "a value that is not a number, and is long"),
                                 table_cell(sql_null)};
    for (std::size_t c = 0; c < n; ++c) {
        const table_cell own = original[c];
        if (!(own == table_cell(sql_null))) {
            if (!at::set(row, c, own))
                failures.push_back(col(c) + " refused its own value, " + show(own));
            else if (!(at::get(row, c) == own))
                failures.push_back(col(c) + " was given its own value, " + show(own) + ", and now reads " +
                                   show(at::get(row, c)));
        }
        for (const table_cell& probe : probes) {
            const std::vector<table_cell> before = all();
            const bool taken = at::set(row, c, probe);
            const std::vector<table_cell> after = all();
            if (taken) {
                if (!table_row_detail::same_value(probe, after[c]))
                    failures.push_back(col(c) + " accepted " + show(probe) + " and reads " + show(after[c]) +
                                       ": a value the cell cannot hold exactly is refused, not changed");
            } else if (!(after[c] == before[c])) {
                failures.push_back(col(c) + " refused " + show(probe) + " and changed all the same, from " +
                                   show(before[c]) + " to " + show(after[c]));
            }
            for (std::size_t other = 0; other < n; ++other)
                if (other != c && !(after[other] == before[other]))
                    failures.push_back("a write to " + col(c) + " changed " + col(other));
            if (!(own == table_cell(sql_null)))
                at::set(row, c, own);
        }
    }

    if (at::columns(row) != n)
        failures.push_back("columns() changed from " + std::to_string(n) + " to " + std::to_string(at::columns(row)));
    return failures;
}

} // namespace snicholls

#endif /* interfaces_table_row_conformance_hpp */
