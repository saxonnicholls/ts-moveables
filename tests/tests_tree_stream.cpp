//
//  tests_tree_stream.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  concurrent/tree_stream.hpp: a tree written as records and read back into a mirror, through any value codec;
//  a mirror that follows a tree's changes; a file; and records that are not records.
//

#include "test_helpers.hpp"

#if __cplusplus >= 202002L

#include "../TSMoveables/concurrent/tree_stream.hpp"
#include "../TSMoveables/finance/instrument_tree.hpp"

#include <snicholls/core/interfaces/value_codec_reference.hpp>
#include <snicholls/core/overloaded.hpp>

#include <atomic>
#include <cstddef>
#include <limits>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace snicholls;
using namespace snicholls::instruments;

namespace {

// A codec that is not the bytes in memory: each byte as two hex digits, as a text codec (base16) would write it.
// Whatever a tree is sent with, it is this contract and nothing more.
struct hex_codec {
    template <typename T>
    void encode(const T& value, std::string& out) const
    {
        static const char digits[] = "0123456789abcdef";
        const auto* bytes = reinterpret_cast<const unsigned char*>(&value);
        out.clear();
        for (std::size_t i = 0; i != sizeof(T); ++i) {
            out.push_back(digits[bytes[i] >> 4]);
            out.push_back(digits[bytes[i] & 15]);
        }
    }
    template <typename T>
    T decode(std::string_view text) const
    {
        if (text.size() != 2 * sizeof(T))
            throw std::invalid_argument("hex_codec: not a value of that type");
        const auto nibble = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
        T value{};
        auto* bytes = reinterpret_cast<unsigned char*>(&value);
        for (std::size_t i = 0; i != sizeof(T); ++i)
            bytes[i] = static_cast<unsigned char>(nibble(text[2 * i]) << 4 | nibble(text[2 * i + 1]));
        return value;
    }
};

struct built {
    node_id<portfolio> fund;
    node_id<currency> usd, aud;
    std::vector<node_id<equity>> shares;
    std::vector<node_id<option<equity>>> options;
    node_id<perpetual<crypto>> perp;
};

built build(portfolio_tree& t)
{
    built b;
    b.fund = *t.add<portfolio>(1, {});
    b.usd = *t.add<currency>(b.fund, 840, {.fx = 1});
    b.aud = *t.add<currency>(b.fund, 36, {.fx = 0.5});
    for (int s = 0; s != 10; ++s) {
        b.shares.push_back(*t.add<equity>(s % 2 ? b.usd : b.aud, std::uint64_t(100 + s), {.quantity = 100.0 + s, .cost = 40, .price = 44}));
        b.options.push_back(*t.add<option<equity>>(b.shares.back(), std::uint64_t(500 + s), {.quantity = 5, .cost = 1, .price = 2, .multiplier = 100, .strike = 45}));
    }
    const auto btc = *t.add<crypto>(b.usd, 900, {.quantity = 2, .cost = 60000, .price = 64000});
    b.perp = *t.add<perpetual<crypto>>(btc, 901, {.quantity = -1, .cost = 64000, .price = 64000});
    return b;
}

// Every node of one tree is in the other, under the same key and the same parent's key, with the same row
template <typename A, typename B>
bool same_nodes(const A& a, const B& b)
{
    bool same = a.size() == b.size();
    A::for_each_kind([&]<typename Kind>(std::type_identity<Kind>) {
        a.template for_each<Kind>([&](node_id<Kind> id, const auto& key, const Kind& row) {
            const auto there = b.template find<Kind>(key);
            same = same && there && b.read(*there) == row && b.key(b.parent(*there)) == a.key(a.parent(id));
        });
    });
    return same;
}

void test_tree_is_written_and_read_back()
{
    portfolio_tree tree(portfolio_tree::options{.capacity = 256});
    const built b = build(tree);

    // the whole tree as records, parents before their children, into a tree with no rules
    std::vector<std::string> records;
    const raw_value_codec raw;
    assert(write_tree(tree, raw, [&](std::string_view r) { records.emplace_back(r); }) == tree.size());
    mirror_of<portfolio_tree> copy(mirror_of<portfolio_tree>::options{.capacity = 256});
    for (const auto& r : records)
        assert(read_record(copy, raw, r));
    assert(same_nodes(tree, copy) && copy.read(*copy.find<portfolio>(1)).value == tree.read(b.fund).value);

    // read again: nothing is added twice, nothing changes
    for (const auto& r : records)
        assert(read_record(copy, raw, r));
    assert(same_nodes(tree, copy));

    // another codec: the same tree through text
    const hex_codec hex;
    std::size_t text_bytes = 0, raw_bytes = 0;
    mirror_of<portfolio_tree> through_text(mirror_of<portfolio_tree>::options{.capacity = 256});
    write_tree(tree, hex, [&](std::string_view r) {
        text_bytes += r.size();
        assert(read_record(through_text, hex, r));
    });
    for (const auto& r : records)
        raw_bytes += r.size();
    assert(same_nodes(tree, through_text) && text_bytes > raw_bytes);

    // what is not a record is refused, and a row the codec cannot decode throws what the codec throws
    assert(!read_record(copy, raw, "") && !read_record(copy, raw, "short"));
    std::string other_format = records[0];
    other_format[0] = 9;
    assert(!read_record(copy, raw, other_format));
    std::string no_such_kind = records[0];
    no_such_kind[1] = 0x7f;
    assert(!read_record(copy, raw, no_such_kind));
    bool threw = false;
    try {
        read_record(copy, raw, records[5].substr(0, records[5].size() - 3));       // a row cut short
    } catch (const std::exception&) {
        threw = true;
    }
    assert(threw && same_nodes(tree, copy));

    // a child whose parent is not there is refused, not put somewhere else
    mirror_of<portfolio_tree> empty(mirror_of<portfolio_tree>::options{.capacity = 256});
    assert(!read_record(empty, raw, records.back()) && empty.size() == 0);
    pass("tree_stream: a tree written as records is read back the same, through two codecs; bad records refused");
}

void test_tree_is_followed_and_kept_in_a_file()
{
    portfolio_tree tree(portfolio_tree::options{.capacity = 256});
    const built b = build(tree);
    const raw_value_codec raw;

    // a file: the whole tree, then read into a mirror
    std::stringstream file;
    assert(save_tree(tree, raw, file) == tree.size());
    mirror_of<portfolio_tree> loaded(mirror_of<portfolio_tree>::options{.capacity = 256});
    assert(load_tree(loaded, raw, file) == tree.size() && same_nodes(tree, loaded));
    std::stringstream cut(file.str().substr(0, file.str().size() / 2 + 3));         // ends inside a record
    mirror_of<portfolio_tree> half(mirror_of<portfolio_tree>::options{.capacity = 256});
    assert(load_tree(half, raw, cut) < tree.size() && half.size() != 0);

    // a mirror that follows: the tree as it is, then every change as it is published, in the order a wire gives
    mirror_of<portfolio_tree> follower(mirror_of<portfolio_tree>::options{.capacity = 256});
    std::mutex wire;
    std::atomic<std::uint64_t> sent{0};
    const auto send = [&](std::string_view record) {
        const std::lock_guard<std::mutex> lock(wire);
        read_record(follower, raw, record);
        ++sent;
    };
    auto feed = publish_tree(tree, raw, send);
    write_tree(tree, raw, send);                         // joined late: the changes first, then the tree, is as good

    std::vector<std::thread> writers;
    for (int w = 0; w != 3; ++w)
        writers.emplace_back([&, w] {
            for (int r = 0; r != 2000; ++r) {
                tree.update(b.options[std::size_t((r * 3 + w) % 10)], [r](option<equity>& o) { o.price = 1 + (r % 8) * 0.5; });
                tree.update(b.shares[std::size_t((r * 3 + w) % 10)], [r](equity& e) { e.price = 40 + (r % 20) * 0.5; });
                if (w == 0 && r % 100 == 0)
                    tree.update(b.aud, [r](currency& c) { c.fx = 0.5 + (r / 100) % 4; });
            }
        });
    // a node that arrives while the stream runs is in the mirror too, under its parent
    const auto late = *tree.add<equity>(b.usd, 777, {.quantity = 7, .cost = 1, .price = 2});
    tree.add<option<equity>>(late, 778, {.quantity = 1, .cost = 1, .price = 1, .multiplier = 100});
    for (auto& w : writers)
        w.join();
    assert(sent.load() > 12000 && same_nodes(tree, follower));
    assert(follower.read(*follower.find<portfolio>(1)).value == tree.read(b.fund).value);

    // disconnected: the tree goes on, the mirror stays where it was
    for (auto& c : feed)
        c.disconnect();
    const std::uint64_t before = sent.load();
    tree.update(b.perp, [](perpetual<crypto>& p) { p.price = 63000; });
    assert(sent.load() == before && !same_nodes(tree, follower));
    pass("tree_stream: a mirror follows a tree under writers, a late node included; a file; a file cut short");
}

// A small tree of its own, with every sort of cell a JSON record can carry
struct j_desk {
    std::int64_t count = 0;
    bool operator==(const j_desk&) const = default;
};
struct j_item {
    std::int64_t big = 0;
    double value = 0;
    bool live = false;
    std::string label{};
    std::vector<std::byte> blob{};
    std::optional<std::string> note{};
    std::optional<double> limit{};
    bool operator==(const j_item& o) const
    {
        return big == o.big && live == o.live && label == o.label && blob == o.blob && note == o.note && limit == o.limit &&
               (value == o.value || (value != value && o.value != o.value));
    }
};
using j_tree = concurrent_tree<tree_chain<j_desk, j_item>>;

void test_tree_as_json_for_a_browser()
{
    // names: columns by member, kinds short, derivatives by what they are written on
    static_assert(tree_kind_name<equity> == "equity" && tree_kind_name<portfolio> == "portfolio");
    static_assert(tree_kind_name<option<equity>> == "option_on_equity");
    static_assert(tree_kind_name<option<future<commodity>>> == "option_on_future_on_commodity");
    static_assert(tree_kind_name<perpetual<crypto>> == "perpetual_on_crypto");

    portfolio_tree tree(portfolio_tree::options{.capacity = 256});
    const built b = build(tree);
    std::vector<std::string> records;
    assert(write_tree_json(tree, [&](std::string_view r) { records.emplace_back(r); }) == tree.size());
    assert(records.size() == tree.size() + 2);

    // every record is JSON; the first is the schema, the last the count
    for (const std::string& r : records)
        assert(basic_json_value::try_parse(r).is_ok());
    const basic_json_value schema = basic_json_value::parse(records.front());
    assert(schema.at("op").get<std::string>() == "snapshot_begin" && schema.at("big_integers").get<std::string>() == "string");
    assert(schema.at("non_finite").get<std::string>() == "string" && schema.at("bytes").get<std::string>() == "hex");
    assert(schema.at("schema").size() == portfolio_tree::kind_count);
    const basic_json_value& first = schema.at("schema").at(0);
    assert(first.at("name").get<std::string>() == "portfolio" && first.at("parent").is_null() && first.at("kind").get<int>() == 0);
    assert(first.at("columns").at(0).at("name").get<std::string>() == "value" && first.at("columns").at(0).at("type").get<std::string>() == "number");
    assert(schema.at("schema").at(1).at("parent").get<int>() == 0);                          // a currency hangs from the portfolio
    assert(records.back() == R"({"v":1,"op":"snapshot_end","count":)" + std::to_string(tree.size()) + "}");

    // one record, to the byte: a root has no parent; a child names its parent's key and its place among its siblings
    assert(records[1].starts_with(R"({"v":1,"op":"upsert","kind":0,"kind_name":"portfolio","key":1,"parent":null,"ordinal":0,"version":)"));
    const basic_json_value third_share = [&] {
        for (const std::string& r : records) {
            const basic_json_value j = basic_json_value::parse(r);
            if (j.at("op").get<std::string>() == "upsert" && j.at("kind_name").get<std::string>() == "equity" && j.at("key").get<int>() == 104)
                return j;
        }
        return basic_json_value();
    }();
    assert(third_share.at("parent").get<int>() == 36 && third_share.at("ordinal").get<int>() == 2);       // 100, 102, 104 under AUD
    assert(third_share.at("row").at("quantity").get<double>() == 104.0 && third_share.at("row").at("price").get<double>() == 44.0);
    assert(third_share.at("version").get<std::uint64_t>() != 0);

    // read back into a mirror: the same nodes, rows and parents
    mirror_of<portfolio_tree> copy(mirror_of<portfolio_tree>::options{.capacity = 256});
    for (const std::string& r : records)
        assert(read_json_record(copy, r));
    assert(same_nodes(tree, copy));
    for (const std::string& r : records)                       // twice: nothing is added twice
        assert(read_json_record(copy, r));
    assert(same_nodes(tree, copy));

    // a mirror that follows the changes, under writers
    mirror_of<portfolio_tree> follower(mirror_of<portfolio_tree>::options{.capacity = 256});
    std::mutex wire;
    const auto send = [&](std::string_view r) {
        const std::lock_guard<std::mutex> lock(wire);
        read_json_record(follower, r);
    };
    auto live = publish_tree_json(tree, send);
    write_tree_json(tree, send);
    std::vector<std::thread> writers;
    for (int w = 0; w != 2; ++w)
        writers.emplace_back([&, w] {
            for (int r = 0; r != 1500; ++r)
                tree.update(b.shares[std::size_t((r * 2 + w) % 10)], [r](equity& e) { e.price = 40 + (r % 20) * 0.5; });
        });
    for (auto& w : writers)
        w.join();
    assert(same_nodes(tree, follower));
    for (auto& c : live)
        c.disconnect();

    // what is not a record of this tree is refused, and nothing is thrown
    assert(!read_json_record(follower, "") && !read_json_record(follower, "[1,2]") && !read_json_record(follower, R"({"v":2,"op":"upsert"})"));
    assert(!read_json_record(follower, R"({"v":1,"op":"delete","kind":0})") && !read_json_record(follower, R"({"v":1,"op":"upsert","kind":99,"key":1,"row":{}})"));
    assert(!read_json_record(follower, R"({"v":1,"op":"upsert","kind":3,"key":4242,"parent":777777,"ordinal":0,"version":1,"row":{}})"));       // no such parent
    assert(!read_json_record(follower, R"({"v":1,"op":"upsert","kind":0,"key":1,"parent":null,"row":{"value":"not a number"}})"));
    assert(same_nodes(tree, follower));                        // and none of it changed anything

    // every sort of cell: a big integer, a NaN and an infinity as strings, bytes as hex; and all of it back
    j_tree cells;
    const auto desk = *cells.add<j_desk>(1, {.count = 2});
    cells.add<j_item>(desk, 18446744073709551615ull, {.big = -9007199254740993, .value = std::numeric_limits<double>::quiet_NaN(), .live = true,
                                                      .label = "a \"b\"\n", .blob = {std::byte{0x00}, std::byte{0xab}, std::byte{0xff}}, .note = "first"});
    cells.add<j_item>(desk, 7, {.big = 9007199254740992, .value = -std::numeric_limits<double>::infinity(), .limit = 2.5});
    std::vector<std::string> out;
    write_tree_json(cells, [&](std::string_view r) { out.emplace_back(r); });
    assert(out[2].find(R"("key":"18446744073709551615","parent":1,"ordinal":0)") != std::string::npos);
    assert(out[2].find(R"("row":{"c0":"-9007199254740993","c1":"NaN","c2":true,"c3":"a \"b\"\n","c4":"00abff","c5":"first","c6":null})") != std::string::npos);
    assert(out[3].find(R"("row":{"c0":9007199254740992,"c1":"-Infinity","c2":false,"c3":"","c4":"","c5":null,"c6":2.5})") != std::string::npos);
    assert(out[0].find(R"({"name":"c4","type":"bytes"})") != std::string::npos);
    // an optional column has its value's type and may be null: it is not typed by the empty optional of a new row
    assert(out[0].find(R"({"name":"c5","type":"text","nullable":true})") != std::string::npos);
    assert(out[0].find(R"({"name":"c6","type":"number","nullable":true})") != std::string::npos);
    mirror_of<j_tree> cells_copy;
    for (const std::string& r : out)
        assert(read_json_record(cells_copy, r));
    assert(same_nodes(cells, cells_copy));
    {
        const auto noted = *cells_copy.find<j_item>(18446744073709551615ull);
        const auto limited = *cells_copy.find<j_item>(7);
        assert(cells_copy.read(noted).note == "first" && !cells_copy.read(noted).limit);
        assert(!cells_copy.read(limited).note && cells_copy.read(limited).limit == 2.5);
        // a later record sets one to null and the other to a value; a value of another type is refused
        assert(read_json_record(cells_copy, R"({"v":1,"op":"upsert","kind":1,"key":7,"parent":1,"ordinal":1,"version":99,"row":{"c5":"late","c6":null}})"));
        assert(cells_copy.read(limited).note == "late" && !cells_copy.read(limited).limit);
        assert(!read_json_record(cells_copy, R"({"v":1,"op":"upsert","kind":1,"key":7,"parent":1,"ordinal":1,"version":100,"row":{"c5":5}})"));
        assert(cells_copy.read(limited).note == "late");
    }
    // numbers as numbers for a reader that can hold them
    write_tree_json(cells, [&](std::string_view r) { out.emplace_back(r); }, tree_json_options{.big_integers_as_strings = false});
    assert(out[7].find(R"("key":18446744073709551615)") != std::string::npos && out[7].find(R"("c0":-9007199254740993)") != std::string::npos);
    pass("tree_stream: JSON for a browser: a schema, upserts, ordinals, a mirror that follows; strings for what JSON cannot hold");
}

} // namespace

void run_tree_stream_tests()
{
    test_tree_is_written_and_read_back();
    test_tree_is_followed_and_kept_in_a_file();
    test_tree_as_json_for_a_browser();
}

#else

void run_tree_stream_tests() {}

#endif
