//
//  tree_query.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - asking a concurrent_tree for what its rules do not already keep: the nodes of one kind
//  under any node, filtered, folded, and reduced in parallel.
//
//      // typed hops: which portfolio a fill belongs to, known from the types; nothing is searched
//      node_id<portfolio> owner = ancestor<portfolio>(tree, fill_id);
//
//      // every fill under one security: only the kinds between a security and a fill are walked
//      for_each_descendant<fill>(tree, security_id, [&](node_id<fill> id, const fill& f) { ... });
//
//      // the rows that pass, as a vector: what std::views and core's functional take
//      auto unsettled = select<fill>(tree, portfolio_id, [](const fill& f) { return !f.settled; });
//
//      // a fold, and the same in parallel: an eventual of the answer, and nobody waits until get()
//      double notional = fold<fill>(tree, portfolio_id, 0.0, [](double sum, const fill& f) { return sum + f.notional; });
//      auto total = map_reduce<fill>(pool, tree, 0.0, [](const fill& f) { return f.notional; }, std::plus<>{});
//      use(total.get());
//
//  A sum the rules keep (concurrent_tree.hpp: up, sums) is already in the row of every node above: reading it is
//  one read, at any level. This header is for the questions nobody wrote a rule for.
//
//  Any callable is a visitor, so a chain of core's pipeline stages is one:
//
//      for_each_descendant<fill>(tree, security_id,
//                                filter([](const fill& f) { return !f.settled; }) | transform(&fill::quantity) | sink);
//
//  How it is quick. Which kinds lie between two kinds is known when the program is compiled, so a walk for fills
//  under a security never looks at a branch that cannot hold one. Hops are numbers beside the rows: reaching an
//  ancestor reads no row. A whole kind is one table, scanned in order. Rows are read without waiting, alongside
//  writers: each row exact, the answer not one instant.
//
//  C++20, with snicholls-core on the include path.
//

#ifndef ts_moveables_tree_query_hpp
#define ts_moveables_tree_query_hpp

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "concurrent_tree.hpp"
#include "eventual.hpp"

namespace snicholls {

// A node with its row as it stood when it was read: what select() returns
template <typename Kind>
struct tree_row {
    node_id<Kind> id;
    Kind row;
};

// ---- hops ---------------------------------------------------------------------------------------------------------

// The node of kind Ancestor that `id` hangs from, however far up: no row is read. Ancestor must be a kind `id`'s
// kind descends from, which is checked when this is compiled. (A node is its own ancestor.)
template <typename Ancestor, typename Tree, typename Kind>
    requires Tree::template descends_from<Kind, Ancestor>
node_id<Ancestor> ancestor(const Tree& tree, node_id<Kind> id)
{
    if constexpr (std::is_same_v<Kind, Ancestor>)
        return id;
    else
        return ancestor<Ancestor>(tree, tree.parent(id));
}

// Whether `id` is `above`, or hangs from it at any depth
template <typename Tree, typename Kind, typename Above>
    requires Tree::template descends_from<Kind, Above>
bool is_under(const Tree& tree, node_id<Kind> id, node_id<Above> above)
{
    return static_cast<bool>(id) && ancestor<Above>(tree, id) == above;
}

namespace tree_detail {

// f with the node, by whichever of these it takes: (id, row), (row), (id). The row is read only if it is asked for.
template <typename Tree, typename Kind, typename F>
void give(const Tree& tree, node_id<Kind> id, F& f)
{
    if constexpr (std::invocable<F&, node_id<Kind>, const Kind&>)
        f(id, tree.read(id));
    else if constexpr (std::invocable<F&, const Kind&>)
        f(tree.read(id));
    else
        f(id);
}

template <typename Kind, typename Tree, typename From, typename F>
void descend_to(const Tree& tree, node_id<From> from, F& f)
{
    Tree::for_each_kind([&]<typename Child>(std::type_identity<Child>) {
        if constexpr (Tree::template is_child_kind<Child, From> && Tree::template descends_from<Kind, Child>) {
            tree.template for_each_child<Child>(from, [&](node_id<Child> child) {
                if constexpr (std::is_same_v<Child, Kind>)
                    give(tree, child, f);
                else
                    descend_to<Kind>(tree, child, f);
            });
        }
    });
}

} // namespace tree_detail

// ---- the nodes of one kind under a node ---------------------------------------------------------------------------

// f for every node of kind Kind under `from`, at any depth: f(node_id<Kind>, const Kind&), f(const Kind&), or
// f(node_id<Kind>) to read nothing. Only the kinds between the two are walked.
template <typename Kind, typename Tree, typename From, typename F>
    requires Tree::template descends_from<Kind, From> && (!std::is_same_v<Kind, From>)
void for_each_descendant(const Tree& tree, node_id<From> from, F&& f)
{
    tree_detail::descend_to<Kind>(tree, from, f);
}

// The nodes of a kind under `from` that pass, with their rows as read. A vector: std::views, core's functional
// and core's pipeline all take it from here.
template <typename Kind, typename Tree, typename From, typename Pass>
    requires Tree::template descends_from<Kind, From> && (!std::is_same_v<Kind, From>) && std::predicate<Pass&, const Kind&>
std::vector<tree_row<Kind>> select(const Tree& tree, node_id<From> from, Pass pass)
{
    std::vector<tree_row<Kind>> out;
    for_each_descendant<Kind>(tree, from, [&](node_id<Kind> id, const Kind& row) {
        if (pass(row))
            out.push_back({id, row});
    });
    return out;
}
// In the whole tree: the kind's table, scanned in order
template <typename Kind, typename Tree, typename Pass>
    requires std::predicate<Pass&, const Kind&>
std::vector<tree_row<Kind>> select(const Tree& tree, Pass pass)
{
    std::vector<tree_row<Kind>> out;
    tree.template for_each<Kind>([&](node_id<Kind> id, const auto&, const Kind& row) {
        if (pass(row))
            out.push_back({id, row});
    });
    return out;
}

// step(so_far, row) over every node of a kind under `from`
template <typename Kind, typename Tree, typename From, typename T, typename Step>
    requires Tree::template descends_from<Kind, From> && (!std::is_same_v<Kind, From>)
T fold(const Tree& tree, node_id<From> from, T so_far, Step step)
{
    for_each_descendant<Kind>(tree, from, [&](const Kind& row) { so_far = step(std::move(so_far), row); });
    return so_far;
}
// In the whole tree
template <typename Kind, typename Tree, typename T, typename Step>
    requires std::invocable<Step&, T, const Kind&>
T fold(const Tree& tree, T so_far, Step step)
{
    tree.template for_each<Kind>([&](node_id<Kind>, const auto&, const Kind& row) { so_far = step(std::move(so_far), row); });
    return so_far;
}

// ---- in parallel --------------------------------------------------------------------------------------------------

namespace tree_detail {

// The nodes in pieces of `grain`, each piece mapped and reduced by a call on the executor; the pieces' answers are
// reduced in pairs as they arrive, by continuation: no thread waits for another.
template <typename Kind, typename Executor, typename Tree, typename T, typename Map, typename Reduce>
eventual<T> reduce_ids(Executor& executor, const Tree& tree, std::shared_ptr<const std::vector<node_id<Kind>>> ids,
                       T identity, Map map, Reduce reduce, std::size_t grain)
{
    grain = std::max<std::size_t>(grain, 1);
    auto piece = nonblocking(executor, [&tree, ids, identity, map, reduce](std::size_t first, std::size_t last) {
        T so_far = identity;
        for (std::size_t i = first; i != last; ++i)
            so_far = reduce(std::move(so_far), map((*ids)[i], tree.read((*ids)[i])));
        return so_far;
    });
    auto join = nonblocking(executor, [reduce](T a, T b) { return reduce(std::move(a), std::move(b)); });
    std::vector<eventual<T>> answers;
    for (std::size_t first = 0; first < ids->size(); first += grain)
        answers.push_back(piece(first, std::min(first + grain, ids->size())));
    if (answers.empty())
        return nonblocking(executor, [identity] { return identity; })();
    while (answers.size() > 1) {
        std::vector<eventual<T>> next;
        for (std::size_t i = 0; i + 1 < answers.size(); i += 2)
            next.push_back(join(answers[i], answers[i + 1]));
        if (answers.size() % 2 != 0)
            next.push_back(answers.back());
        answers = std::move(next);
    }
    return answers.front();
}

template <typename Kind, typename Map>
auto with_id(Map map)
{
    return [map](node_id<Kind> id, const Kind& row) {
        if constexpr (std::invocable<const Map&, node_id<Kind>, const Kind&>)
            return map(id, row);
        else
            return (void)id, map(row);
    };
}

} // namespace tree_detail

// map(row), or map(id, row), for every node of a kind, reduced with reduce(a, b), on an executor (anything with
// submit: every pool here). Returns at once with an eventual of the answer. reduce must not care in what order
// or grouping it is given the pieces (a sum, a maximum, a merge), and identity is what it leaves alone. The tree
// must outlive the answer. The rows are read by the pool's threads, each exact, alongside writers.
template <typename Kind, typename Executor, typename Tree, typename T, typename Map, typename Reduce>
eventual<T> map_reduce(Executor& executor, const Tree& tree, T identity, Map map, Reduce reduce, std::size_t grain = 2048)
{
    auto ids = std::make_shared<std::vector<node_id<Kind>>>();
    ids->reserve(tree.template size<Kind>());
    tree.template table<Kind>().for_each([&](table_handle h, const auto&, const Kind&) {
        ids->push_back(node_id<Kind>{static_cast<std::uint32_t>(h.slot)});
    });
    return tree_detail::reduce_ids<Kind>(executor, tree, std::move(ids), std::move(identity),
                                         tree_detail::with_id<Kind>(std::move(map)), std::move(reduce), grain);
}
// The same for the nodes of a kind under `from`
template <typename Kind, typename Executor, typename Tree, typename From, typename T, typename Map, typename Reduce>
    requires Tree::template descends_from<Kind, From> && (!std::is_same_v<Kind, From>)
eventual<T> map_reduce(Executor& executor, const Tree& tree, node_id<From> from, T identity, Map map, Reduce reduce,
                       std::size_t grain = 2048)
{
    auto ids = std::make_shared<std::vector<node_id<Kind>>>();
    for_each_descendant<Kind>(tree, from, [&](node_id<Kind> id) { ids->push_back(id); });
    return tree_detail::reduce_ids<Kind>(executor, tree, std::move(ids), std::move(identity),
                                         tree_detail::with_id<Kind>(std::move(map)), std::move(reduce), grain);
}

} // namespace snicholls

#endif /* ts_moveables_tree_query_hpp */
