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
#include <mutex>
#include <sstream>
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

} // namespace

void run_tree_stream_tests()
{
    test_tree_is_written_and_read_back();
    test_tree_is_followed_and_kept_in_a_file();
}

#else

void run_tree_stream_tests() {}

#endif
