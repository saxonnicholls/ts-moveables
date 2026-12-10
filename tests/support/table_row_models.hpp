//
//  support/table_row_models.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Rows for the table_row twin tests: one of each kind a table takes, a row shaped as another library's objects are
//  (fields as base classes, nested objects, reached through table_row_traits), and rows that break the contract one
//  way each, which the conformance kit must catch.
//

#ifndef tests_support_table_row_models_hpp
#define tests_support_table_row_models_hpp

#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "../../TSMoveables/interfaces/table_row_conformance.hpp"

namespace table_row_tests {

using namespace snicholls;

inline void print(const std::vector<std::string>& failures)
{
    for (const auto& f : failures)
        std::printf("      %s\n", f.c_str());
}

// ---- a plain struct, with names --------------------------------------------------------------------------------

enum class side : std::uint8_t { buy = 1, sell = 2 };

struct position {
    std::int64_t security = 0;
    std::string name;
    double quantity = 0;
    double last = 0;
    float weight = 0;
    side way = side::buy;
    bool live = false;
    std::optional<double> stop;
    std::uint8_t lots = 0;
};

// ---- a row shaped as an object library's rows are ---------------------------------------------------------------
//
// Each field is a base class holding one value; an object lists its fields; a field's value may itself be an
// object, and the columns are the leaves, depth-first. Nothing here is a plain aggregate, so core's reflection
// does not see it: it joins through table_row_traits, as a library above this one does for its own objects.

namespace objects {

template <typename V>
struct bid {
    V value{};
};
template <typename V>
struct ask {
    V value{};
};
template <typename V>
struct code {
    V value{};
};
template <typename V>
struct book {
    V value{};
};
template <typename V>
struct volume {
    V value{};
};

template <typename... Fields>
struct object : Fields... {
    using fields = std::tuple<Fields...>;
};

template <typename T, typename = void>
struct is_object : std::false_type {};
template <typename T>
struct is_object<T, std::void_t<typename T::fields>> : std::true_type {};

struct quote : object<bid<double>, ask<double>> {};
struct listing : object<code<std::int64_t>, book<quote>, volume<std::int64_t>> {};

// The leaves of an object, depth-first, as a tuple of references
template <typename Object>
auto leaves(Object& o);

template <typename Field, typename Object>
auto leaves_of_field(Object& o)
{
    using ref = std::conditional_t<std::is_const_v<Object>, const Field&, Field&>;
    auto& value = static_cast<ref>(o).value;
    if constexpr (is_object<std::remove_cv_t<std::remove_reference_t<decltype(value)>>>::value)
        return leaves(value);
    else
        return std::tie(value);
}
template <typename Object, typename... Fields>
auto leaves_of(Object& o, std::tuple<Fields...>*)
{
    return std::tuple_cat(leaves_of_field<Fields>(o)...);
}
template <typename Object>
auto leaves(Object& o)
{
    return leaves_of(o, static_cast<typename std::remove_cv_t<Object>::fields*>(nullptr));
}

template <typename T>
concept an_object = is_object<T>::value;

} // namespace objects

// ---- rows that break the contract -------------------------------------------------------------------------------

enum class row_fault { none, truncates, changes_when_refusing, writes_a_neighbour, names_twice, past_the_end };

// Three integer cells of one byte each, with the interface's members and one fault
class faulty_row {
public:
    explicit faulty_row(row_fault fault) : fault_(fault) {}

    std::size_t columns() const noexcept { return 3; }
    std::string_view column_name(std::size_t column) const noexcept
    {
        static constexpr std::string_view names[] = {"a", "b", "c"};
        if (column >= 3)
            return {};
        if (fault_ == row_fault::names_twice && column == 2)
            return "a";
        return names[column];
    }
    table_cell get(std::size_t column) const
    {
        if (column >= 3)
            return fault_ == row_fault::past_the_end ? table_cell(std::int64_t{0}) : table_cell(sql_null);
        return table_cell(std::in_place_type<std::int64_t>, cells_[column]);
    }
    bool set(std::size_t column, const table_cell& value)
    {
        if (column >= 3)
            return fault_ == row_fault::past_the_end;
        const std::int64_t* i = std::get_if<std::int64_t>(&value);
        if (i == nullptr || *i < -128 || *i > 127) {
            if (fault_ == row_fault::truncates && i != nullptr) {
                cells_[column] = static_cast<std::int8_t>(*i);
                return true;
            }
            if (fault_ == row_fault::changes_when_refusing)
                cells_[column] = 0;
            return false;
        }
        cells_[column] = static_cast<std::int8_t>(*i);
        if (fault_ == row_fault::writes_a_neighbour)
            cells_[(column + 1) % 3] = static_cast<std::int8_t>(*i);
        return true;
    }

private:
    row_fault fault_;
    std::array<std::int8_t, 3> cells_{1, 2, 3};
};

} // namespace table_row_tests

template <>
inline constexpr std::array<std::string_view, 9> snicholls::table_column_names<table_row_tests::position> = {
    "security", "name", "quantity", "last", "weight", "way", "live", "stop", "lots"};

// The object library's rows, as rows: what its own adapter header holds
// (an object with bases is an aggregate to the compiler, so it is taken out of the built-in struct rule)
template <table_row_tests::objects::an_object Row>
inline constexpr bool snicholls::table_row_custom<Row> = true;

template <table_row_tests::objects::an_object Row>
struct snicholls::table_row_traits<Row> {
    static constexpr std::size_t static_columns =
        std::tuple_size_v<decltype(table_row_tests::objects::leaves(std::declval<Row&>()))>;
    static constexpr std::size_t columns(const Row&) noexcept { return static_columns; }
    static constexpr std::string_view name(const Row&, std::size_t) noexcept { return {}; }
    template <std::size_t I, typename R>
    static decltype(auto) cell(R& row) noexcept
    {
        return std::get<I>(table_row_tests::objects::leaves(row));
    }
    template <typename R, typename F>
    static bool visit(R& row, std::size_t column, F&& f)
    {
        return snicholls::visit_cells(table_row_tests::objects::leaves(row), column, f);
    }
};

#endif /* tests_support_table_row_models_hpp */
