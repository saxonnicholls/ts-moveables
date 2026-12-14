//
//  tree_stream.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - a concurrent_tree as records: to keep it in a file, to send it down a socket, to have a
//  copy of it in another process that follows it.
//
//      raw_value_codec codec;                                    // or a JSON codec, a binary one, base64 over either
//
//      // the whole tree, parents before their children: to a file, a socket, a string
//      write_tree(tree, codec, [&](std::string_view record) { out.broadcast(record); });
//
//      // and every change from now on, as it is published
//      auto feed = publish_tree(tree, codec, [&](std::string_view record) { out.broadcast(record); });
//
//      // the other end: a tree of the same shape, which follows
//      mirror_of<portfolio_tree> copy;
//      auto in = net::tcp_subscribe("10.0.0.5:31338", [&](std::string_view record, const peer_address&) {
//          read_record(copy, codec, record);
//      });
//
//      save_tree(tree, codec, file);                             // std::ostream
//      load_tree(copy, codec, file);                             // std::istream
//
//      // for a browser: pure JSON, a schema first, then a record a node (see "The same in pure JSON" below)
//      write_tree_json(tree, [&](std::string_view json) { socket.broadcast(json); });
//      auto live = publish_tree_json(tree, [&](std::string_view json) { socket.broadcast(json); });
//
//  ------------------------------------------------------------------------------------------------ a record
//
//  One record is one node as it stands: which kind, its key, its parent's key, its row. There is one sort of
//  record, for a node that is new and for one that has changed: whoever reads it puts the row where the key is, or
//  adds the node under its parent if the key is new. So a record can be read twice, a stream can be joined late
//  (the whole tree first, then the changes), and a record that was lost is made good by the next one for that node.
//
//  Nodes are known by their keys, not their node_ids: two trees that hold the same nodes need not have numbered
//  them alike.
//
//      1 byte      the format: 1
//      2 bytes     the kind: its place in the schema, most significant first
//      4 bytes     the length of the key        then the key, as the codec writes it
//      4 bytes     the length of the parent key then the parent's key (a root's parent is itself)
//      the rest    the row, as the codec writes it
//
//  --------------------------------------------------------------------------------------------- the codec
//
//  Any value codec of snicholls-core's contract (concepts/value_codec.hpp): encode(value, std::string&) and
//  decode<T>(bytes). It is asked for each kind's row and each kind's key, so a JSON codec gives rows that can be
//  read by eye and a base64 codec rows that go through text, and core's raw_value_codec gives the row's bytes as
//  they are in memory (the fastest; the same machine, or two of the same kind, and rows with no pointers in them).
//  The frame around them is the same whichever is used.
//
//  ------------------------------------------------------------------------------------- the tree that reads
//
//  A record holds the whole row, sums and all. The tree that reads it should therefore have no rules: it holds
//  what it is told (mirror_of<Tree> is that tree: the same shape, no rules). Read into a tree with rules, a row's
//  sums would be counted again as its children arrive.
//
//  The two ends must be compiled with the same schema: a kind is sent as its place in it.
//
//  C++20, with snicholls-core on the include path.
//

#ifndef ts_moveables_tree_stream_hpp
#define ts_moveables_tree_stream_hpp

#include <cstddef>
#include <array>
#include <cstdint>
#include <exception>
#include <istream>
#include <limits>
#include <ostream>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <snicholls/core/json/json_value.hpp>
#include <snicholls/core/json/json_value_codec.hpp>
#include <snicholls/core/json/json_writer.hpp>

#include "concurrent_tree.hpp"

namespace snicholls {

// A tree of the same shape that only holds what it is given: what a stream is read into
template <typename Tree>
using mirror_of = concurrent_tree<typename Tree::schema>;

namespace tree_detail {

inline constexpr std::uint8_t record_format = 1;

inline void put_be(std::string& out, std::uint32_t v, int bytes)
{
    for (int i = bytes - 1; i >= 0; --i)
        out.push_back(static_cast<char>((v >> (8 * i)) & 0xffu));
}
inline std::uint32_t get_be(std::string_view in, std::size_t at, int bytes) noexcept
{
    std::uint32_t v = 0;
    for (int i = 0; i != bytes; ++i)
        v = (v << 8) | static_cast<std::uint8_t>(in[at + static_cast<std::size_t>(i)]);
    return v;
}

template <typename Tree, typename Kind>
inline constexpr std::size_t kind_index = meta::index_of_v<typename Tree::kinds, Kind>;

// One node as a record. False if the node is not in the tree (yet).
template <typename Tree, typename Codec, typename Kind>
bool record_of(const Tree& tree, const Codec& codec, node_id<Kind> id, const typename Tree::template key_t<Kind>& key,
               const Kind& row, std::string& out, std::string& scratch)
{
    const auto above = tree.parent(id);
    if (!above)
        return false;
    const auto parent_key = tree.key(above);
    if (!parent_key)
        return false;
    out.clear();
    out.push_back(static_cast<char>(record_format));
    put_be(out, static_cast<std::uint32_t>(kind_index<Tree, Kind>), 2);
    codec.encode(key, scratch);
    put_be(out, static_cast<std::uint32_t>(scratch.size()), 4);
    out += scratch;
    codec.encode(*parent_key, scratch);
    put_be(out, static_cast<std::uint32_t>(scratch.size()), 4);
    out += scratch;
    codec.encode(row, scratch);
    out += scratch;
    return true;
}

template <typename Tree, typename Codec, typename Kind>
bool read_kind(Tree& into, const Codec& codec, std::string_view key_bytes, std::string_view parent_bytes,
               std::string_view row_bytes)
{
    using key_type = typename Tree::template key_t<Kind>;
    using parent_type = typename Tree::template parent_t<Kind>;
    const auto key = codec.template decode<key_type>(key_bytes);
    const Kind row = codec.template decode<Kind>(row_bytes);
    if (const auto there = into.template find<Kind>(key))
        return into.update(*there, [&row](Kind& r) { r = row; });
    if constexpr (Tree::template is_root<Kind>) {
        return static_cast<bool>(into.template add<Kind>(key, row));
    } else {
        const auto parent_key = codec.template decode<typename Tree::template key_t<parent_type>>(parent_bytes);
        const auto above = into.template find<parent_type>(parent_key);
        return above && into.template add<Kind>(*above, key, row);
    }
}

} // namespace tree_detail

// ---- writing ------------------------------------------------------------------------------------------------------

// The whole tree as records, parents before their children: sink(std::string_view) for each. Each row exact; the
// tree not one instant, which a stream of its changes makes good. Returns how many records.
template <typename Tree, typename Codec, typename Sink>
std::size_t write_tree(const Tree& tree, const Codec& codec, Sink&& sink)
{
    std::size_t records = 0;
    std::string record, scratch;
    for (std::size_t d = 0; d <= Tree::height; ++d)
        Tree::for_each_kind([&]<typename Kind>(std::type_identity<Kind>) {
            if (Tree::template depth<Kind> != d)
                return;
            tree.template for_each<Kind>([&](node_id<Kind> id, const auto& key, const Kind& row) {
                if (tree_detail::record_of(tree, codec, id, key, row, record, scratch)) {
                    sink(std::string_view(record));
                    ++records;
                }
            });
        });
    return records;
}

// Every change from now on, as a record, as it is published: sink(std::string_view) on the thread that published
// it, so it must not block (a transport's broadcast does not). The codec and the sink are kept by copy. The
// stream stops when the connections are disconnected or the tree is destroyed.
template <typename Tree, typename Codec, typename Sink>
std::vector<table_connection> publish_tree(Tree& tree, Codec codec, Sink sink)
{
    std::vector<table_connection> connections;
    Tree::for_each_kind([&]<typename Kind>(std::type_identity<Kind>) {
        connections.push_back(tree.template on_change<Kind>([&tree, codec, sink](const auto& change) mutable {
            // one buffer for each thread that publishes: nothing is allocated for a record once it has grown
            thread_local std::string record, scratch;
            const node_id<Kind> id{static_cast<std::uint32_t>(change.row.slot)};
            if (tree_detail::record_of(tree, codec, id, change.key, change.after, record, scratch))
                sink(std::string_view(record));
        }));
    });
    return connections;
}

// ---- reading ------------------------------------------------------------------------------------------------------

// Puts one record into a tree: the row where its key is, or a new node under its parent. False if the record is
// not one (too short, another format, a kind the tree has not), its parent is not in the tree, or the tree is
// full. A row or a key the codec cannot decode throws what the codec throws.
template <typename Tree, typename Codec>
bool read_record(Tree& into, const Codec& codec, std::string_view record)
{
    if (record.size() < 11 || static_cast<std::uint8_t>(record[0]) != tree_detail::record_format)
        return false;
    const std::size_t kind = tree_detail::get_be(record, 1, 2);
    const std::size_t key_size = tree_detail::get_be(record, 3, 4);
    if (record.size() < 11 + key_size)
        return false;
    const std::size_t parent_size = tree_detail::get_be(record, 7 + key_size, 4);
    if (record.size() < 11 + key_size + parent_size)
        return false;
    const std::string_view key = record.substr(7, key_size);
    const std::string_view parent = record.substr(11 + key_size, parent_size);
    const std::string_view row = record.substr(11 + key_size + parent_size);
    bool done = false;
    Tree::for_each_kind([&]<typename Kind>(std::type_identity<Kind>) {
        if (tree_detail::kind_index<Tree, Kind> == kind)
            done = tree_detail::read_kind<Tree, Codec, Kind>(into, codec, key, parent, row);
    });
    return done;
}

// ---- a file ---------------------------------------------------------------------------------------------------------

// The whole tree to a stream: each record behind its length, four bytes, most significant first. Returns how many.
template <typename Tree, typename Codec>
std::size_t save_tree(const Tree& tree, const Codec& codec, std::ostream& out)
{
    std::string length;
    return write_tree(tree, codec, [&](std::string_view record) {
        length.clear();
        tree_detail::put_be(length, static_cast<std::uint32_t>(record.size()), 4);
        out.write(length.data(), 4);
        out.write(record.data(), static_cast<std::streamsize>(record.size()));
    });
}

// Reads what save_tree wrote, to the end of the stream. Returns how many records went into the tree; a stream
// that ends inside a record stops there.
template <typename Tree, typename Codec>
std::size_t load_tree(Tree& into, const Codec& codec, std::istream& in)
{
    std::size_t records = 0;
    std::string record;
    char length[4];
    while (in.read(length, 4)) {
        const std::size_t size = tree_detail::get_be(std::string_view(length, 4), 0, 4);
        record.resize(size);
        if (!in.read(record.data(), static_cast<std::streamsize>(size)))
            break;
        records += read_record(into, codec, record) ? 1 : 0;
    }
    return records;
}

// ====================================================================================================================
//  The same in pure JSON: for a browser, or anything that reads text
// ====================================================================================================================
//
//  One JSON text for each record, with no binary frame:
//
//      {"v":1,"op":"snapshot_begin","big_integers":"string","non_finite":"string","bytes":"hex","schema":[
//          {"kind":0,"name":"portfolio","parent":null,"columns":[{"name":"value","type":"number"}, ...]}, ...]}
//      {"v":1,"op":"upsert","kind":3,"kind_name":"equity","key":1001,"parent":36,"ordinal":0,"version":7,
//          "row":{"quantity":500.0,"price":45.1, ...}}
//      {"v":1,"op":"snapshot_end","count":751}
//
//  A snapshot is snapshot_begin, an upsert for every node (parents before their children), snapshot_end. After it,
//  every change is one more upsert. There is one operation: an upsert carries the whole row, so a record can be
//  applied twice, a stream can be joined late, and a lost record is made good by the next for that node.
//
//    - "parent" is the parent's key, and null for a root. "ordinal" is the node's place among its parent's children
//      of its kind, in the order they were added: sort by it and every reader lists the children the same way.
//    - "version" is the row's version: a reader that has a newer one for that node ignores the record.
//    - "kind" is the kind's place in the schema; "kind_name" is tree_kind_name<Kind> (concurrent_tree.hpp: the
//      type's name unless it is specialised).
//    - A column is named by row_column_name (table_column_names<Row> for a struct), or "c<n>" where it has no name.
//      A column may carry a "semantic" in the schema, a hint to a front end of what the number or the bytes are
//      ("timestamp_ns", "uuid"): table_column_semantics<Row>, or a column_semantic(i) in the row's table_row_traits.
//    - What JSON cannot hold is written as a string, and the schema's header says so once: an integer beyond 2^53
//      as its decimal digits ("big_integers":"string"); a NaN or an infinity as "NaN", "Infinity", "-Infinity"
//      ("non_finite":"string"); bytes as lower-case hexadecimal ("bytes":"hex").
//    - A column's "type" is its C++ type's: a std::optional<T> column has T's type and "nullable":true, and its
//      cell is null or a value of that type.
//    - A cell whose C++ type has no run-time value (a plain struct inside a row) is null, with type "null".
//
//  The text is written by snicholls-core's json_writer, so it is the text nlohmann writes for the same document.

// A hint for each column of a row, for a front end ("timestamp_ns", "uuid"); empty for none. Specialise with an
// array as long as the row has columns.
template <typename Row>
inline constexpr std::array<std::string_view, 0> table_column_semantics{};

struct tree_json_options {
    bool big_integers_as_strings = true;                 // beyond 2^53, for readers that hold numbers as doubles
};

namespace tree_detail {

inline constexpr std::string_view cell_types[] = {"null", "bool", "integer", "number", "text", "bytes"};

template <typename Row>
std::string column_name(const Row& row, std::size_t c)
{
    const std::string_view name = row_column_name(row, c);
    return name.empty() ? "c" + std::to_string(c) : std::string(name);
}

template <typename Row>
std::string_view column_semantic(const Row& row, std::size_t c)
{
    if constexpr (requires { { table_row_traits<Row>::column_semantic(c) } -> std::convertible_to<std::string_view>; })
        return table_row_traits<Row>::column_semantic(c);
    else
        return table_column_semantics<Row>.size() == row_columns(row) && c < table_column_semantics<Row>.size()
                   ? table_column_semantics<Row>[c]
                   : std::string_view{};
}

// The type of a column's cells, an index into cell_types, and whether a cell may also be null. It comes from the
// column's C++ type where the row's cells are typed: a std::optional<T> is T's type and may be null, though a
// default-constructed row holds no value there. A row that gives its cells only as run-time values (get and set in
// its table_row_traits) is typed by the value a default-constructed row holds.
struct column_type {
    std::size_t type = 0;
    bool nullable = false;
};

template <typename T>
column_type cell_type_of(const T& sample)
{
    if constexpr (table_row_detail::optional_of<T>::value) {
        using inner = typename table_row_detail::optional_of<T>::type;
        column_type of{};
        if (sample)
            of = cell_type_of(*sample);
        else if constexpr (std::default_initializable<inner>)
            of = cell_type_of(inner{});
        of.nullable = true;
        return of;
    } else {
        return {to_cell(sample).index(), false};
    }
}

template <typename Row>
column_type column_type_of(const Row& row, std::size_t c)
{
    if constexpr (requires { table_row_traits<Row>::get(row, c); }) {
        return {row_get(row, c).index(), false};
    } else {
        column_type out{};
        table_row_traits<Row>::visit(row, c, [&out](const auto& cell) { out = cell_type_of(cell); });
        return out;
    }
}

inline void write_cell(json_writer& w, const table_cell& cell, const tree_json_options& options)
{
    switch (cell.index()) {
    case 1: w.boolean(std::get<1>(cell)); break;
    case 2: {
        const std::int64_t v = std::get<2>(cell);
        constexpr std::int64_t exact = std::int64_t{1} << 53;
        if (options.big_integers_as_strings && (v > exact || v < -exact)) {
            std::string digits;
            json_writer(digits).integer(v);
            w.string(digits);
        } else {
            w.integer(v);
        }
        break;
    }
    case 3: {
        const double v = std::get<3>(cell);
        if (v != v)
            w.string("NaN");
        else if (v - v != 0)
            w.string(v > 0 ? "Infinity" : "-Infinity");
        else
            w.number(v);
        break;
    }
    case 4: w.string(std::get<4>(cell)); break;
    case 5: {
        std::string hex;
        for (const std::byte b : std::get<5>(cell)) {
            hex.push_back("0123456789abcdef"[std::to_integer<unsigned>(b) >> 4]);
            hex.push_back("0123456789abcdef"[std::to_integer<unsigned>(b) & 15u]);
        }
        w.string(hex);
        break;
    }
    default: w.null();
    }
}

// The cell a JSON value is, for a column whose cells are of `type` (an index into cell_types)
inline bool cell_from_json(const basic_json_value& j, std::size_t type, table_cell& out)
{
    if (j.is_null()) {
        out = table_cell{};
    } else if (j.is_boolean()) {
        out = table_cell(std::in_place_index<1>, j.get<bool>());
    } else if (j.is_number_integer()) {
        if (type == 3)
            out = table_cell(std::in_place_index<3>, j.get<double>());
        else
            out = table_cell(std::in_place_index<2>, j.is_number_unsigned() ? static_cast<std::int64_t>(j.get<std::uint64_t>())
                                                                              : j.get<std::int64_t>());
    } else if (j.is_number_float()) {
        out = table_cell(std::in_place_index<3>, j.get<double>());
    } else if (j.is_string()) {
        const std::string text = j.get<std::string>();
        if (type == 2) {                                 // a big integer, as its digits
            const auto n = basic_json_value::try_parse(text);
            if (n.is_err() || !n.unwrap_unchecked().is_number_integer())
                return false;
            const basic_json_value& v = n.unwrap_unchecked();
            out = table_cell(std::in_place_index<2>, v.is_number_unsigned() ? static_cast<std::int64_t>(v.get<std::uint64_t>())
                                                                              : v.get<std::int64_t>());
        } else if (type == 3) {
            const double inf = std::numeric_limits<double>::infinity();
            if (text == "NaN")
                out = table_cell(std::in_place_index<3>, std::numeric_limits<double>::quiet_NaN());
            else if (text == "Infinity")
                out = table_cell(std::in_place_index<3>, inf);
            else if (text == "-Infinity")
                out = table_cell(std::in_place_index<3>, -inf);
            else
                return false;
        } else if (type == 5) {
            if (text.size() % 2 != 0)
                return false;
            std::vector<std::byte> bytes;
            const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
            for (std::size_t i = 0; i != text.size(); i += 2) {
                if (digit(text[i]) < 0 || digit(text[i + 1]) < 0)
                    return false;
                bytes.push_back(static_cast<std::byte>(digit(text[i]) * 16 + digit(text[i + 1])));
            }
            out = table_cell(std::in_place_index<5>, std::move(bytes));
        } else {
            out = table_cell(std::in_place_index<4>, text);
        }
    } else {
        return false;
    }
    return true;
}

template <typename Tree, typename Kind>
void write_json_upsert(const Tree& tree, node_id<Kind> id, const typename Tree::template key_t<Kind>& key, const Kind& row,
                       std::uint64_t version, const tree_json_options& options, std::string& out)
{
    const json_value_codec keys(json_codec_options{.big_integers_as_strings = options.big_integers_as_strings});
    out.clear();
    json_writer w(out);
    w.begin_object().member("v", 1).member("op", "upsert").member("kind", kind_index<Tree, Kind>).member("kind_name", tree_kind_name<Kind>);
    w.key("key");
    keys.write(w, key);
    w.key("parent");
    const auto above = tree.parent(id);
    const auto parent_key = tree.key(above);
    if (Tree::template is_root<Kind> || !parent_key)
        w.null();
    else
        keys.write(w, *parent_key);
    w.member("ordinal", tree.ordinal(id)).member("version", version);
    w.key("row").begin_object();
    for (std::size_t c = 0, n = row_columns(row); c != n; ++c) {
        w.key(column_name(row, c));
        write_cell(w, row_get(row, c), options);
    }
    w.end_object().end_object();
}

} // namespace tree_detail

// The snapshot_begin record: the forms used, and every kind with its parent and its columns
template <typename Tree>
std::string tree_json_schema(const tree_json_options& options = {})
{
    std::string out;
    json_writer w(out);
    w.begin_object().member("v", 1).member("op", "snapshot_begin");
    w.member("big_integers", options.big_integers_as_strings ? "string" : "number").member("non_finite", "string").member("bytes", "hex");
    w.key("schema").begin_array();
    Tree::for_each_kind([&]<typename Kind>(std::type_identity<Kind>) {
        const Kind row{};
        w.begin_object().member("kind", tree_detail::kind_index<Tree, Kind>).member("name", tree_kind_name<Kind>).key("parent");
        if (Tree::template is_root<Kind>)
            w.null();
        else
            w.value(tree_detail::kind_index<Tree, typename Tree::template parent_t<Kind>>);
        w.key("columns").begin_array();
        for (std::size_t c = 0, n = row_columns(row); c != n; ++c) {
            const tree_detail::column_type type = tree_detail::column_type_of(row, c);
            w.begin_object().member("name", tree_detail::column_name(row, c)).member("type", tree_detail::cell_types[type.type]);
            if (type.nullable)
                w.member("nullable", true);
            if (const std::string_view semantic = tree_detail::column_semantic(row, c); !semantic.empty())
                w.member("semantic", semantic);
            w.end_object();
        }
        w.end_array().end_object();
    });
    w.end_array().end_object();
    return out;
}

// The whole tree as JSON records: snapshot_begin, an upsert for every node (parents before their children),
// snapshot_end. sink(std::string_view) for each. Returns how many nodes.
template <typename Tree, typename Sink>
std::size_t write_tree_json(const Tree& tree, Sink&& sink, const tree_json_options& options = {})
{
    sink(std::string_view(tree_json_schema<Tree>(options)));
    std::size_t nodes = 0;
    std::string record;
    for (std::size_t d = 0; d <= Tree::height; ++d)
        Tree::for_each_kind([&]<typename Kind>(std::type_identity<Kind>) {
            if (Tree::template depth<Kind> != d)
                return;
            tree.template for_each<Kind>([&](node_id<Kind> id, const auto& key, const Kind&) {
                std::uint64_t version = 0;
                const Kind row = tree.read(id, &version);            // the row with the version it is
                tree_detail::write_json_upsert(tree, id, key, row, version, options, record);
                sink(std::string_view(record));
                ++nodes;
            });
        });
    record.clear();
    json_writer(record).begin_object().member("v", 1).member("op", "snapshot_end").member("count", nodes).end_object();
    sink(std::string_view(record));
    return nodes;
}

// Every change from now on as a JSON upsert, as it is published: sink(std::string_view) on the thread that
// published it, so it must not block. The stream stops when the connections are disconnected or the tree is
// destroyed.
template <typename Tree, typename Sink>
std::vector<table_connection> publish_tree_json(Tree& tree, Sink sink, tree_json_options options = {})
{
    std::vector<table_connection> connections;
    Tree::for_each_kind([&]<typename Kind>(std::type_identity<Kind>) {
        connections.push_back(tree.template on_change<Kind>([&tree, sink, options](const auto& change) mutable {
            thread_local std::string record;
            const node_id<Kind> id{static_cast<std::uint32_t>(change.row.slot)};
            if (!tree.parent(id))
                return;                                              // in its table, not yet in the tree
            tree_detail::write_json_upsert(tree, id, change.key, change.after, change.version, options, record);
            sink(std::string_view(record));
        }));
    });
    return connections;
}

// Puts one JSON record into a tree of the same shape (mirror_of<Tree>). True for an upsert that was applied, and
// for snapshot_begin and snapshot_end; false for text that is not a record of this tree, a parent that is not
// there, or a cell that does not fit its column. It does not throw for bad text.
template <typename Tree>
bool read_json_record(Tree& into, std::string_view text)
{
    const auto parsed = basic_json_value::try_parse(text);
    if (parsed.is_err())
        return false;
    const basic_json_value& j = parsed.unwrap_unchecked();
    try {
        if (!j.is_object() || j.at("v").get<std::uint64_t>() != 1)
            return false;
        const std::string op = j.at("op").get<std::string>();
        if (op == "snapshot_begin" || op == "snapshot_end")
            return true;
        if (op != "upsert")
            return false;
        const std::size_t kind = j.at("kind").get<std::size_t>();
        const json_value_codec keys;
        bool done = false;
        Tree::for_each_kind([&]<typename Kind>(std::type_identity<Kind>) {
            if (tree_detail::kind_index<Tree, Kind> != kind)
                return;
            typename Tree::template key_t<Kind> key{};
            keys.read(j.at("key"), key);
            auto there = into.template find<Kind>(key);
            Kind row = there ? into.read(*there) : Kind{};
            const Kind shape{};
            const basic_json_value& cells = j.at("row");
            bool fits = cells.is_object();
            for (std::size_t c = 0, n = row_columns(row); fits && c != n; ++c) {
                const std::string name = tree_detail::column_name(row, c);
                const std::size_t type = tree_detail::column_type_of(shape, c).type;
                if (type == 0 || !cells.contains(name))
                    continue;                                        // a cell with no run-time value, or not sent
                table_cell cell;
                fits = tree_detail::cell_from_json(cells.at(name), type, cell) && row_set(row, c, cell);
            }
            if (!fits)
                return;
            if (there) {
                done = into.update(*there, [&row](Kind& r) { r = row; });
            } else if constexpr (Tree::template is_root<Kind>) {
                done = static_cast<bool>(into.template add<Kind>(key, row));
            } else {
                typename Tree::template key_t<typename Tree::template parent_t<Kind>> parent_key{};
                keys.read(j.at("parent"), parent_key);
                const auto above = into.template find<typename Tree::template parent_t<Kind>>(parent_key);
                done = above && into.template add<Kind>(*above, key, row);
            }
        });
        return done;
    } catch (const std::exception&) {
        return false;                                                // a member missing, or of the wrong kind
    }
}

} // namespace snicholls

#endif /* ts_moveables_tree_stream_hpp */
