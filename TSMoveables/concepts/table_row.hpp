//
//  concepts/table_row.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  What a table can use as a row, and the concept twin of interfaces/table_row.hpp.
//
//  A row is whatever the program already has. Each of these is a row with nothing added to it:
//
//      struct position { std::int64_t id; double quantity, last, pnl; };      a plain struct
//      std::tuple<std::int64_t, double, double>                              a tuple, or a pair
//      std::array<double, 8>                                                 an array
//      std::vector<double>                                                   a vector: its width is known at run time
//      any type with the interface's members (table_row_like)                a row whose shape is chosen at run time
//      any type for which table_row_traits is specialised                    everything else: see the end of this note
//
//  Two ways to reach a cell, and both work on every row:
//
//    at compile time, where the row's type has its columns (a struct, a tuple, an array):
//        row_cell<2>(row) = 101.5;                       // a reference to the member itself: no cost
//
//    at run time, by the column's index:
//        row_visit(row, column, overloaded{              // the typed cell itself, chosen by its type
//            [](double& price) { price *= 1.01; },
//            [](std::int64_t&) {},
//        });
//        table_cell v = row_get(row, column);            // or as a value: null, bool, integer, double, text, bytes
//        bool ok = row_set(row, column, table_cell(101.5));   // false if the column's type cannot hold it exactly
//
//  row_visit is the fast one: the function is called with a reference to the cell, so nothing is converted and
//  nothing is allocated. The function must accept every column type the row has (an overloaded set, or a generic
//  lambda). row_get and row_set are built on it, for code that does not know the types: a SQL fetch, a listener.
//
//    table_row_type<Row>         Row can be a table's row: table_row_traits<Row> is defined
//    row_columns(row), row_column_name(row, c), row_column_index(row, name)
//    row_cell<I>(row), row_visit(row, c, f), row_get(row, c), row_set(row, c, value)
//    static_columns_v<Row>       the number of columns if the type fixes it, else dynamic_columns
//    table_column_names<Row>     specialise to name a struct's or a tuple's columns
//    table_cell_traits<T>        specialise to give a cell type of your own a run-time value
//
//  The twin:
//
//    table_row_like<T>           the interface's four members, with their exact types
//    is_table_row_like_v<T>      the same as a trait
//    table_row_adapter<Row>      concept to interface: a table_row that forwards to any row, held by value, or bound
//                                to one when Row is a reference
//    any_table_row               interface to concept: a copyable value holding a table_row. It is itself a row.
//
//  A row type of another library (a crtp object, whose columns are the leaves of its fields) joins by specialising
//  table_row_traits, where that library is; table_row_custom<Row> = true takes it out of the built-in rules if it
//  would also match one of them. A specialisation has:
//
//      static constexpr std::size_t static_columns;                      // or dynamic_columns
//      static std::size_t columns(const Row&) noexcept;
//      static std::string_view name(const Row&, std::size_t) noexcept;
//      template <std::size_t I, typename R> static decltype(auto) cell(R& row);       // if static_columns is fixed
//      template <typename R, typename F> static bool visit(R& row, std::size_t c, F&& f);     // visit_cells helps
//
//  C++20, with snicholls-core on the include path.
//

#ifndef concepts_table_row_hpp
#define concepts_table_row_hpp

#include <array>
#include <charconv>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <snicholls/core/first_match.hpp>
#include <snicholls/core/reflect/struct_tuple.hpp>
#include <snicholls/core/sql_value.hpp>

#include "../interfaces/table_row.hpp"

namespace snicholls {

// static_columns for a row whose width is known only at run time
inline constexpr std::size_t dynamic_columns = static_cast<std::size_t>(-1);

// ---- one cell, to and from its run-time value -------------------------------------------------------------------

// Specialise for a cell type of your own:
//     static table_cell to_cell(const T&);
//     static bool from_cell(const table_cell&, T& out);      // false, and out untouched, if it does not fit
template <typename T>
struct table_cell_traits;

namespace table_row_detail {

template <typename T>
concept custom_cell = requires(const T& v, T& out, const table_cell& c) {
    { table_cell_traits<T>::to_cell(v) } -> std::convertible_to<table_cell>;
    { table_cell_traits<T>::from_cell(c, out) } -> std::same_as<bool>;
};

template <typename T>
concept text_cell = !std::same_as<T, std::string_view> && std::convertible_to<const T&, std::string_view> &&
                    (std::constructible_from<T, std::string_view> || std::constructible_from<T, const std::string&>);

template <typename T>
struct optional_of : std::false_type {};
template <typename T>
struct optional_of<std::optional<T>> : std::true_type {
    using type = T;
};

template <typename T>
struct has_cell;
template <typename T>
struct has_cell
    : std::bool_constant<custom_cell<T> || std::same_as<T, table_cell> || std::is_arithmetic_v<T> ||
                         std::is_enum_v<T> || text_cell<T> || std::same_as<T, std::vector<std::byte>>> {};
template <typename T>
struct has_cell<std::optional<T>> : has_cell<T> {};

} // namespace table_row_detail

// Whether a cell of type T has a run-time value. A cell that has none can still be in a row, and is still reached
// by row_cell and row_visit: row_get gives null for it and row_set refuses it.
template <typename T>
inline constexpr bool has_table_cell_v = table_row_detail::has_cell<std::remove_cv_t<T>>::value;

// The run-time value of a cell
template <typename T>
table_cell to_cell(const T& v);

// Writes a run-time value into a cell. False, and the cell untouched, if its type cannot hold the value exactly:
// nothing is truncated, rounded or reinterpreted.
template <typename T>
bool from_cell(const table_cell& c, T& out);

namespace table_row_detail {

template <typename T>
concept enumeration = std::is_enum_v<T>;
template <typename T>
concept exactly_bool = std::same_as<T, bool>;
// An integer cell: every integer type but bool, the character types included
template <typename T>
concept integer = std::integral<T> && !std::same_as<T, bool>;

// Whether an integer of one type is a value of another (std::in_range, which does not take character types)
template <std::integral To, std::integral From>
constexpr bool fits(From v) noexcept
{
    if (std::is_signed_v<From>) {
        if (std::is_signed_v<To>)
            return static_cast<std::intmax_t>(v) >= static_cast<std::intmax_t>(std::numeric_limits<To>::min()) &&
                   static_cast<std::intmax_t>(v) <= static_cast<std::intmax_t>(std::numeric_limits<To>::max());
        return v >= 0 && static_cast<std::uintmax_t>(v) <= static_cast<std::uintmax_t>(std::numeric_limits<To>::max());
    }
    return static_cast<std::uintmax_t>(v) <= static_cast<std::uintmax_t>(std::numeric_limits<To>::max());
}

template <typename T>
concept wide_unsigned = std::unsigned_integral<T> && sizeof(T) == sizeof(std::uint64_t);

// The alternative of the cell that holds an A, if it holds one
template <typename A>
const A* held(const table_cell& c) noexcept
{
    return std::get_if<A>(&c);
}

// A cell's value, by the cell's type: the first rule that takes the type is the one used
inline constexpr first_match cell_from{
    [](const custom_cell auto& v) -> table_cell { return table_cell_traits<std::remove_cvref_t<decltype(v)>>::to_cell(v); },
    [](const table_cell& v) -> table_cell { return v; },
    [](exactly_bool auto v) -> table_cell { return table_cell(std::in_place_type<bool>, v); },
    [](integer auto v) -> table_cell {
        return fits<std::int64_t>(v) ? table_cell(std::in_place_type<std::int64_t>, static_cast<std::int64_t>(v))
                                              : table_cell(std::in_place_type<std::string>, std::to_string(v));   // past 2^63: its digits
    },
    [](enumeration auto v) -> table_cell { return to_cell(static_cast<std::underlying_type_t<decltype(v)>>(v)); },
    [](std::floating_point auto v) -> table_cell { return table_cell(std::in_place_type<double>, static_cast<double>(v)); },
    []<typename U>(const std::optional<U>& v) -> table_cell { return v ? to_cell(*v) : table_cell(sql_null); },
    [](const std::vector<std::byte>& v) -> table_cell { return table_cell(std::in_place_type<std::vector<std::byte>>, v); },
    [](const text_cell auto& v) -> table_cell { return table_cell(std::in_place_type<std::string>, std::string(std::string_view(v))); },
    [](const auto&) -> table_cell { return table_cell(sql_null); },      // a type with no run-time value
};

// A cell written from a value, by the cell's type, in the same order
inline constexpr first_match cell_into{
    []<custom_cell T>(const table_cell& c, T& out) -> bool { return table_cell_traits<T>::from_cell(c, out); },
    [](const table_cell& c, table_cell& out) -> bool {
        out = c;
        return true;
    },
    [](const table_cell& c, exactly_bool auto& out) -> bool {
        const bool* b = held<bool>(c);
        return b != nullptr && (out = *b, true);
    },
    []<integer T>(const table_cell& c, T& out) -> bool {
        if (const std::int64_t* i = held<std::int64_t>(c))
            return fits<T>(*i) && (out = static_cast<T>(*i), true);
        if constexpr (wide_unsigned<T>) {
            if (const std::string* s = held<std::string>(c)) {                    // past 2^63: its digits
                T parsed{};
                const auto [end, ec] = std::from_chars(s->data(), s->data() + s->size(), parsed);
                return !s->empty() && ec == std::errc() && end == s->data() + s->size() && (out = parsed, true);
            }
        }
        return false;
    },
    []<enumeration T>(const table_cell& c, T& out) -> bool {
        std::underlying_type_t<T> under{};
        return from_cell(c, under) && (out = static_cast<T>(under), true);
    },
    []<std::floating_point T>(const table_cell& c, T& out) -> bool {
        if (const double* x = held<double>(c)) {
            const T narrowed = static_cast<T>(*x);
            if (*x == *x && static_cast<double>(narrowed) != *x)
                return false;                       // a double a float cannot hold
            out = narrowed;
            return true;
        }
        if (const std::int64_t* i = held<std::int64_t>(c)) {
            const int digits = std::numeric_limits<T>::digits < 62 ? std::numeric_limits<T>::digits : 62;
            const std::int64_t limit = std::int64_t{1} << digits;
            return *i >= -limit && *i <= limit && (out = static_cast<T>(*i), true);    // only an integer it holds exactly
        }
        return false;
    },
    []<typename U>(const table_cell& c, std::optional<U>& out) -> bool {
        if (held<sql_null_t>(c) != nullptr) {
            out.reset();
            return true;
        }
        U inner{};
        return from_cell(c, inner) && (out = std::move(inner), true);
    },
    [](const table_cell& c, std::vector<std::byte>& out) -> bool {
        const auto* b = held<std::vector<std::byte>>(c);
        return b != nullptr && (out = *b, true);
    },
    []<text_cell T>(const table_cell& c, T& out) -> bool {
        const std::string* s = held<std::string>(c);
        if (s == nullptr)
            return false;
        T made = [&] {
            if constexpr (std::constructible_from<T, const std::string&>)
                return T(*s);
            else
                return T(std::string_view(*s));
        }();
        return std::string_view(made) == *s && (out = std::move(made), true);     // a fixed-size string that cut it short is refused
    },
    [](const table_cell&, auto&) -> bool { return false; },        // a type with no run-time value
};

} // namespace table_row_detail

template <typename T>
table_cell to_cell(const T& v)
{
    return table_row_detail::cell_from(v);
}

template <typename T>
bool from_cell(const table_cell& c, T& out)
{
    return table_row_detail::cell_into(c, out);
}

// ---- what a row is ----------------------------------------------------------------------------------------------

// Specialise with a std::array<std::string_view, N> to name the columns of a struct or a tuple:
//     template <> inline constexpr std::array<std::string_view, 3> snicholls::table_column_names<position> =
//         {"security", "quantity", "last"};
template <typename Row>
inline constexpr std::array<std::string_view, 0> table_column_names{};

// Set to true for a row type that has its own table_row_traits and would also match a built-in rule
template <typename Row>
inline constexpr bool table_row_custom = false;

// The members of the interface, as a trait: the twin of interfaces/table_row.hpp
namespace table_row_detail {
template <typename T, typename = void>
struct is_row_like : std::false_type {};
template <typename T>
struct is_row_like<T, std::void_t<decltype(std::declval<const T&>().columns()),
                                  decltype(std::declval<const T&>().column_name(std::size_t{})),
                                  decltype(std::declval<const T&>().get(std::size_t{})),
                                  decltype(std::declval<T&>().set(std::size_t{}, std::declval<const table_cell&>()))>>
    : std::bool_constant<
          std::is_same_v<decltype(std::declval<const T&>().columns()), std::size_t> &&
          noexcept(std::declval<const T&>().columns()) &&
          std::is_same_v<decltype(std::declval<const T&>().column_name(std::size_t{})), std::string_view> &&
          noexcept(std::declval<const T&>().column_name(std::size_t{})) &&
          std::is_same_v<decltype(std::declval<const T&>().get(std::size_t{})), table_cell> &&
          std::is_same_v<decltype(std::declval<T&>().set(std::size_t{}, std::declval<const table_cell&>())), bool>> {};
} // namespace table_row_detail

template <typename T>
inline constexpr bool is_table_row_like_v = table_row_detail::is_row_like<std::remove_cv_t<T>>::value;

template <typename T>
concept table_row_like = requires(const T& row, T& writable, std::size_t column, const table_cell& value) {
    { row.columns() } noexcept -> std::same_as<std::size_t>;
    { row.column_name(column) } noexcept -> std::same_as<std::string_view>;
    { row.get(column) } -> std::same_as<table_cell>;
    { writable.set(column, value) } -> std::same_as<bool>;
};

template <typename Row>
struct table_row_traits;

namespace table_row_detail {

template <typename Row>
constexpr std::string_view name_of(std::size_t column) noexcept
{
    const auto& names = table_column_names<Row>;
    return column < names.size() ? names[column] : std::string_view();
}

// f(cell) for element `column` of a tuple (of values, or of references to a struct's members)
template <typename Tuple, typename F, std::size_t... I>
constexpr bool visit_tuple(Tuple&& cells, std::size_t column, F& f, std::index_sequence<I...>)
{
    return ((column == I ? (static_cast<void>(std::invoke(f, std::get<I>(cells))), true) : false) || ...);
}

template <typename Row>
concept tuple_row = tuple_like<Row> && !table_row_custom<Row> && !table_row_like<Row>;
template <typename Row>
concept struct_row = plain_aggregate<Row> && !tuple_like<Row> && !table_row_custom<Row> && !table_row_like<Row>;
template <typename Row>
concept interface_row = table_row_like<Row> && !table_row_custom<Row>;

} // namespace table_row_detail

// For a table_row_traits of your own: f(cell) for element `column` of a tuple of references to a row's cells.
// False, and f is not called, if the tuple has no such element.
template <typename Cells, typename F>
constexpr bool visit_cells(Cells&& cells, std::size_t column, F&& f)
{
    return table_row_detail::visit_tuple(
        cells, column, f, std::make_index_sequence<std::tuple_size_v<std::remove_cvref_t<Cells>>>());
}

// A std::tuple, a std::pair, a std::array
template <table_row_detail::tuple_row Row>
struct table_row_traits<Row> {
    static constexpr std::size_t static_columns = std::tuple_size_v<Row>;
    static constexpr std::size_t columns(const Row&) noexcept { return static_columns; }
    static constexpr std::string_view name(const Row&, std::size_t column) noexcept
    {
        return table_row_detail::name_of<Row>(column);
    }
    template <std::size_t I, typename R>
    static constexpr decltype(auto) cell(R& row) noexcept
    {
        return std::get<I>(row);
    }
    template <typename R, typename F>
    static constexpr bool visit(R& row, std::size_t column, F&& f)
    {
        return table_row_detail::visit_tuple(row, column, f, std::make_index_sequence<static_columns>());
    }
};

// A plain struct: its members, in order (snicholls-core's reflection; no base classes, no C arrays)
template <table_row_detail::struct_row Row>
struct table_row_traits<Row> {
    static constexpr std::size_t static_columns = std::tuple_size_v<decltype(tie(std::declval<Row&>()))>;
    static constexpr std::size_t columns(const Row&) noexcept { return static_columns; }
    static constexpr std::string_view name(const Row&, std::size_t column) noexcept
    {
        return table_row_detail::name_of<Row>(column);
    }
    template <std::size_t I, typename R>
    static constexpr decltype(auto) cell(R& row) noexcept
    {
        return std::get<I>(tie(row));
    }
    template <typename R, typename F>
    static constexpr bool visit(R& row, std::size_t column, F&& f)
    {
        return table_row_detail::visit_tuple(tie(row), column, f, std::make_index_sequence<static_columns>());
    }
};

// A std::vector: as many columns as it has elements, all of one type
template <typename T, typename A>
struct table_row_traits<std::vector<T, A>> {
    static constexpr std::size_t static_columns = dynamic_columns;
    static std::size_t columns(const std::vector<T, A>& row) noexcept { return row.size(); }
    static std::string_view name(const std::vector<T, A>&, std::size_t) noexcept { return {}; }
    template <typename R, typename F>
    static bool visit(R& row, std::size_t column, F&& f)
    {
        if (column >= row.size())
            return false;
        std::invoke(f, row[column]);
        return true;
    }
};

// A row with the interface's members: its shape is its own business, so its cells are reached as values
template <table_row_detail::interface_row Row>
struct table_row_traits<Row> {
    static constexpr std::size_t static_columns = dynamic_columns;
    static std::size_t columns(const Row& row) noexcept { return row.columns(); }
    static std::string_view name(const Row& row, std::size_t column) noexcept { return row.column_name(column); }
    // The function is given the cell's value; if the row is writable and the function changed it, it is written back
    template <typename R, typename F>
    static bool visit(R& row, std::size_t column, F&& f)
    {
        if (column >= row.columns())
            return false;
        if constexpr (std::is_const_v<R>) {
            const table_cell value = row.get(column);
            std::invoke(f, value);
        } else {
            table_cell value = row.get(column);
            const table_cell before = value;
            std::invoke(f, value);
            if (!(value == before))
                row.set(column, value);
        }
        return true;
    }
    static table_cell get(const Row& row, std::size_t column) { return row.get(column); }
    static bool set(Row& row, std::size_t column, const table_cell& value) { return row.set(column, value); }
};

// Row can be a table's row
template <typename Row>
concept table_row_type = requires(const std::remove_cv_t<Row>& row) {
    { table_row_traits<std::remove_cv_t<Row>>::static_columns } -> std::convertible_to<std::size_t>;
    { table_row_traits<std::remove_cv_t<Row>>::columns(row) } -> std::convertible_to<std::size_t>;
};

// The number of columns, where the row's type fixes it; dynamic_columns where it does not
template <table_row_type Row>
inline constexpr std::size_t static_columns_v = table_row_traits<std::remove_cv_t<Row>>::static_columns;

template <table_row_type Row>
constexpr std::size_t row_columns(const Row& row) noexcept
{
    return table_row_traits<Row>::columns(row);
}

template <table_row_type Row>
constexpr std::string_view row_column_name(const Row& row, std::size_t column) noexcept
{
    return table_row_traits<Row>::name(row, column);
}

// The column with that name, if the row has one
template <table_row_type Row>
constexpr std::optional<std::size_t> row_column_index(const Row& row, std::string_view name) noexcept
{
    if (name.empty())
        return std::nullopt;
    const std::size_t n = row_columns(row);
    for (std::size_t c = 0; c < n; ++c)
        if (row_column_name(row, c) == name)
            return c;
    return std::nullopt;
}

// Cell I, at compile time: a reference to it. For rows whose type has its columns.
template <std::size_t I, typename Row>
    requires table_row_type<Row> && (static_columns_v<Row> != dynamic_columns)
constexpr decltype(auto) row_cell(Row& row) noexcept
{
    static_assert(I < static_columns_v<Row>, "snicholls::row_cell: the row has no such column");
    return table_row_traits<std::remove_cv_t<Row>>::template cell<I>(row);
}

// Calls f with the cell in that column: a reference to the cell itself, const if the row is. False, and f is not
// called, if there is no such column. f must accept every column type the row has.
template <typename Row, typename F>
    requires table_row_type<Row>
constexpr bool row_visit(Row& row, std::size_t column, F&& f)
{
    return table_row_traits<std::remove_cv_t<Row>>::visit(row, column, f);
}

// The cell as a run-time value: null for a column past the end, or a cell whose type has no run-time value
template <table_row_type Row>
table_cell row_get(const Row& row, std::size_t column)
{
    if constexpr (requires { table_row_traits<Row>::get(row, column); }) {
        return table_row_traits<Row>::get(row, column);
    } else {
        table_cell out(sql_null);
        table_row_traits<Row>::visit(row, column, [&](const auto& cell) { out = to_cell(cell); });
        return out;
    }
}

// Writes the cell from a run-time value. False, and the row unchanged, if there is no such column or the cell's
// type cannot hold the value exactly.
template <typename Row>
    requires table_row_type<Row> && (!std::is_const_v<Row>)
bool row_set(Row& row, std::size_t column, const table_cell& value)
{
    if constexpr (requires { table_row_traits<Row>::set(row, column, value); }) {
        return table_row_traits<Row>::set(row, column, value);
    } else {
        bool written = false;
        table_row_traits<Row>::visit(row, column, [&](auto& cell) { written = from_cell(value, cell); });
        return written;
    }
}

// ---- the twin's adapters ----------------------------------------------------------------------------------------

// Concept to interface: a table_row that forwards to any row
template <typename Impl>
class table_row_adapter final : public table_row {
    static_assert(table_row_type<std::remove_reference_t<Impl>>,
                  "snicholls::table_row_adapter: Impl is not a row (no table_row_traits for it)");

public:
    using implementation_type = std::remove_reference_t<Impl>;

    template <typename... Args>
        requires std::constructible_from<Impl, Args...>
    explicit table_row_adapter(Args&&... args) : impl_(std::forward<Args>(args)...)
    {
    }

    implementation_type& implementation() noexcept { return impl_; }
    const implementation_type& implementation() const noexcept { return impl_; }

    std::size_t columns() const noexcept override { return row_columns(impl_); }
    std::string_view column_name(std::size_t column) const noexcept override { return row_column_name(impl_, column); }
    table_cell get(std::size_t column) const override { return row_get(impl_, column); }
    bool set(std::size_t column, const table_cell& value) override { return row_set(impl_, column, value); }
    // The copy owns its row, whether or not this one was bound to somebody else's
    std::unique_ptr<table_row> clone() const override
    {
        return std::make_unique<table_row_adapter<std::remove_const_t<implementation_type>>>(impl_);
    }

private:
    Impl impl_;
};

// Interface to concept: a value that holds a table_row and copies it when copied. It always holds one: made from
// nothing it holds a row with no columns, and a null pointer is the caller's error. It is a row itself (it models
// table_row_like).
class any_table_row {
    struct no_columns final : table_row {
        std::size_t columns() const noexcept override { return 0; }
        std::string_view column_name(std::size_t) const noexcept override { return {}; }
        table_cell get(std::size_t) const override { return table_cell(sql_null); }
        bool set(std::size_t, const table_cell&) override { return false; }
        std::unique_ptr<table_row> clone() const override { return std::make_unique<no_columns>(); }
    };

public:
    any_table_row() : row_(std::make_unique<no_columns>()) {}
    explicit any_table_row(std::unique_ptr<table_row> row) noexcept : row_(std::move(row)) {}
    any_table_row(const any_table_row& other) : row_(other.row_->clone()) {}
    any_table_row(any_table_row&&) noexcept = default;
    any_table_row& operator=(const any_table_row& other)
    {
        if (this != &other)
            row_ = other.row_->clone();
        return *this;
    }
    any_table_row& operator=(any_table_row&&) noexcept = default;

    // Adapts and owns any row
    template <typename Row>
        requires table_row_type<Row>
    static any_table_row of(Row row)
    {
        return any_table_row(std::make_unique<table_row_adapter<Row>>(std::move(row)));
    }

    table_row& row() noexcept { return *row_; }
    const table_row& row() const noexcept { return *row_; }

    std::size_t columns() const noexcept { return row_->columns(); }
    std::string_view column_name(std::size_t column) const noexcept { return row_->column_name(column); }
    table_cell get(std::size_t column) const { return row_->get(column); }
    bool set(std::size_t column, const table_cell& value) { return row_->set(column, value); }

private:
    std::unique_ptr<table_row> row_;
};

// Each side of the twin matches the other: a member changed on one side only fails here
static_assert(is_table_row_like_v<table_row> && table_row_like<table_row>,
              "table_row no longer matches table_row_like in concepts/table_row.hpp");
static_assert(is_table_row_like_v<any_table_row> && table_row_like<any_table_row> && table_row_type<any_table_row>,
              "any_table_row must model table_row_like, and be a row");
static_assert(table_row_type<std::tuple<int, double>> && table_row_type<std::array<double, 4>> &&
              table_row_type<std::vector<double>> && table_row_type<std::pair<int, int>>);
static_assert(static_columns_v<std::array<double, 4>> == 4 && static_columns_v<std::vector<double>> == dynamic_columns);

} // namespace snicholls

#endif /* concepts_table_row_hpp */
