//
//  tests_tree_query.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  concurrent/tree_query.hpp: typed hops, the nodes of one kind under a node, select and fold, map and reduce on an
//  executor given as a concept and as the interface, a pipeline chain as the visitor; and all of it under writers.
//

#include "test_helpers.hpp"

#if __cplusplus >= 202002L

#include "../TSMoveables/concurrent/thread_pool.hpp"
#include "../TSMoveables/concurrent/tree_query.hpp"

#include <snicholls/core/pipeline/stages.hpp>

#include <atomic>
#include <functional>
#include <thread>
#include <vector>

using namespace snicholls;

namespace {

struct q_desk { std::int64_t open = 0; bool operator==(const q_desk&) const = default; };
struct q_book { std::int32_t code = 0; std::int64_t open = 0; bool operator==(const q_book&) const = default; };
struct q_order { std::int64_t open = 0; bool operator==(const q_order&) const = default; };
struct q_fill { std::int64_t quantity = 0; bool settled = false; bool operator==(const q_fill&) const = default; };
struct q_note { std::int32_t tag = 0; bool operator==(const q_note&) const = default; };

struct q_rules {
    auto sums(const q_order&) const { return std::tuple{&q_order::open}; }
    auto sums(const q_book&) const { return std::tuple{&q_book::open}; }
    auto sums(const q_desk&) const { return std::tuple{&q_desk::open}; }
    void up(q_order& o, const q_fill& was, const q_fill& is) const
    {
        o.open += (is.settled ? 0 : is.quantity) - (was.settled ? 0 : was.quantity);
    }
    void up(q_book& b, const q_order& was, const q_order& is) const { b.open += is.open - was.open; }
    void up(q_desk& d, const q_book& was, const q_book& is) const { d.open += is.open - was.open; }
};

// a desk's books; a book's orders and its notes; an order's fills
using q_tree = concurrent_tree<tree_of<q_desk, node<q_book, node<q_order, q_fill>, q_note>>, q_rules>;

template <typename Ancestor, typename Kind>
concept q_hops = requires(const q_tree& t, node_id<Kind> id) { ancestor<Ancestor>(t, id); };
static_assert(q_hops<q_desk, q_fill> && q_hops<q_book, q_note> && q_hops<q_fill, q_fill>);
static_assert(!q_hops<q_fill, q_desk> && !q_hops<q_order, q_note>);                  // a note does not hang from an order
template <typename Kind, typename From>
concept q_reaches = requires(const q_tree& t, node_id<From> from) { for_each_descendant<Kind>(t, from, [](node_id<Kind>) {}); };
static_assert(q_reaches<q_fill, q_desk> && q_reaches<q_note, q_book> && !q_reaches<q_note, q_order> && !q_reaches<q_desk, q_fill>);

struct q_built {
    node_id<q_desk> desk;
    std::vector<node_id<q_book>> books;
    std::vector<node_id<q_order>> orders;
    std::vector<node_id<q_fill>> fills;
};

q_built q_build(q_tree& t, int books, int orders, int fills)
{
    q_built b;
    std::uint64_t key = 1;
    b.desk = *t.add<q_desk>(key++, {});
    for (int k = 0; k != books; ++k) {
        b.books.push_back(*t.add<q_book>(b.desk, key++, {.code = k}));
        t.add<q_note>(b.books.back(), key++, {.tag = k});
        for (int o = 0; o != orders; ++o) {
            b.orders.push_back(*t.add<q_order>(b.books.back(), key++, {}));
            for (int f = 0; f != fills; ++f)
                b.fills.push_back(*t.add<q_fill>(b.orders.back(), key++, {.quantity = 10 + f, .settled = f % 2 == 1}));
        }
    }
    return b;
}

void test_query_hops_selects_and_folds()
{
    q_tree t(q_tree::options{.capacity = 4096});
    const q_built b = q_build(t, 3, 4, 5);

    // hops: no row is read, and the answer is typed
    assert(ancestor<q_book>(t, b.fills[0]) == b.books[0] && ancestor<q_desk>(t, b.fills[59]) == b.desk);
    assert(ancestor<q_fill>(t, b.fills[7]) == b.fills[7] && ancestor<q_book>(t, b.fills[25]) == b.books[1]);
    assert(is_under(t, b.fills[25], b.books[1]) && !is_under(t, b.fills[25], b.books[0]) && is_under(t, b.orders[3], b.desk));
    assert(!is_under(t, node_id<q_fill>{}, b.desk));

    // the nodes of one kind under a node: with the row, the row alone, or the node alone
    std::size_t with_both = 0, with_row = 0, with_id = 0;
    for_each_descendant<q_fill>(t, b.books[1], [&](node_id<q_fill> id, const q_fill& f) { with_both += t.read(id) == f ? 1 : 0; });
    for_each_descendant<q_fill>(t, b.orders[2], [&](const q_fill&) { ++with_row; });
    for_each_descendant<q_fill>(t, b.desk, [&](node_id<q_fill>) { ++with_id; });
    assert(with_both == 20 && with_row == 5 && with_id == 60);
    std::size_t notes = 0;
    for_each_descendant<q_note>(t, b.desk, [&](const q_note&) { ++notes; });      // the other branch of a book
    assert(notes == 3);

    // select, under a node and in the whole tree
    const auto open_in_book = select<q_fill>(t, b.books[2], [](const q_fill& f) { return !f.settled; });
    assert(open_in_book.size() == 12);
    for (const auto& r : open_in_book)
        assert(!r.row.settled && is_under(t, r.id, b.books[2]) && t.read(r.id) == r.row);
    assert(select<q_fill>(t, [](const q_fill& f) { return f.quantity == 14; }).size() == 12);
    assert(select<q_fill>(t, b.orders[0], [](const q_fill&) { return false; }).empty());

    // fold: what the rules keep, recounted
    const auto open = [](std::int64_t sum, const q_fill& f) { return sum + (f.settled ? 0 : f.quantity); };
    assert(fold<q_fill>(t, b.books[0], std::int64_t{0}, open) == t.read(b.books[0]).open);
    assert(fold<q_fill>(t, std::int64_t{0}, open) == t.read(b.desk).open && t.read(b.desk).open == 12 * (10 + 12 + 14));

    // a chain of core's pipeline stages is a visitor
    using namespace snicholls::pipeline;
    std::int64_t piped = 0;
    auto chain = filter([](const q_fill& f) { return !f.settled; }) | transform([](const q_fill& f) { return f.quantity; }) |
                 [&](std::int64_t q) { piped += q; };
    for_each_descendant<q_fill>(t, b.desk, chain);
    assert(piped == t.read(b.desk).open);
    pass("tree_query: typed hops, descendants of one kind, select, fold, a pipeline chain as the visitor");
}

void test_query_map_reduce_on_any_executor()
{
    q_tree t(q_tree::options{.capacity = 1 << 16});
    const q_built b = q_build(t, 6, 20, 40);
    const auto quantity = [](const q_fill& f) { return f.settled ? std::int64_t{0} : f.quantity; };
    const std::int64_t expected = t.read(b.desk).open;

    // the executor as a concept: any pool, the calling thread, a thread for each call
    work_stealing_task_pool pool(4);
    assert(map_reduce<q_fill>(pool, t, std::int64_t{0}, quantity, std::plus<>{}).get() == expected);
    assert(map_reduce<q_fill>(pool, t, std::int64_t{0}, quantity, std::plus<>{}, 1).get() == expected);          // a piece a node
    assert(map_reduce<q_fill>(pool, t, std::int64_t{0}, quantity, std::plus<>{}, 1 << 20).get() == expected);    // one piece
    inline_executor here;
    assert(map_reduce<q_fill>(here, t, std::int64_t{0}, quantity, std::plus<>{}, 100).get() == expected);
    // and as the interface: the pool chosen at run time, behind task_pool&
    mutex_task_pool other(2);
    task_pool& chosen = other;
    assert(map_reduce<q_fill>(chosen, t, std::int64_t{0}, quantity, std::plus<>{}, 64).get() == expected);

    // under a node; with the node as well as the row; a reduce that is not a sum; nothing to reduce
    assert(map_reduce<q_fill>(pool, t, b.books[3], std::int64_t{0}, quantity, std::plus<>{}, 50).get() == t.read(b.books[3]).open);
    const auto largest = map_reduce<q_fill>(pool, t, std::uint32_t{0}, [](node_id<q_fill> id, const q_fill&) { return id.slot; },
                                            [](std::uint32_t x, std::uint32_t y) { return x > y ? x : y; }, 97);
    assert(largest.get() == b.fills.back().slot);
    q_tree empty(q_tree::options{.capacity = 64});
    assert(map_reduce<q_fill>(pool, empty, std::int64_t{7}, quantity, std::plus<>{}).get() == 7);

    // eventuals compose: a third answer from two that do not exist yet
    auto ratio = nonblocking(pool, [](std::int64_t part, std::int64_t whole) { return double(part) / double(whole); });
    const double share = ratio(map_reduce<q_fill>(pool, t, b.books[0], std::int64_t{0}, quantity, std::plus<>{}),
                               map_reduce<q_fill>(pool, t, std::int64_t{0}, quantity, std::plus<>{})).get();
    assert(share > 0.16 && share < 0.17);

    // alongside writers: every answer is between what was open before and after (fills only settle here)
    std::atomic<bool> stop{false};
    std::thread writer([&] {
        for (std::size_t i = 0; i != b.fills.size(); ++i)
            t.update(b.fills[i], [](q_fill& f) { f.settled = true; });
        stop.store(true);
    });
    std::int64_t last = expected;
    while (!stop.load()) {
        const std::int64_t now = map_reduce<q_fill>(pool, t, std::int64_t{0}, quantity, std::plus<>{}, 256).get();
        assert(now >= 0 && now <= last);
        last = now;
        assert(select<q_fill>(t, b.books[5], [](const q_fill& f) { return !f.settled; }).size() <= 20 * 20);
    }
    writer.join();
    assert(map_reduce<q_fill>(pool, t, std::int64_t{0}, quantity, std::plus<>{}).get() == 0 && t.read(b.desk).open == 0);
    pass("tree_query: map and reduce on a pool, inline, and behind task_pool&; composed eventuals; alongside a writer");
}

} // namespace

void run_tree_query_tests()
{
    test_query_hops_selects_and_folds();
    test_query_map_reduce_on_any_executor();
}

#else

void run_tree_query_tests() {}

#endif
