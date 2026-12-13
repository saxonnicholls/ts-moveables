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
#include <cstdint>
#include <istream>
#include <ostream>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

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

} // namespace snicholls

#endif /* ts_moveables_tree_stream_hpp */
