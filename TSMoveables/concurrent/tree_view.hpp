//
//  tree_view.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - what a screen shows of a concurrent_tree, and of a concurrent_table: which nodes are
//  open, which are hidden, which rows pass, in what order, and the lines that leaves to draw.
//
//      tree_view view(tree);                     // one for each window: two windows open different nodes
//      view.open(fund);  view.open(aud);         // or open_all(), open_to(2), toggle(line)
//      view.hide<option<equity>>();              // a whole kind out of sight; hide(id) for one node
//
//      for (const auto& line : view.refresh())   // once a frame: the lines on screen, top to bottom
//          view.visit(line, overloaded{
//              [&](const currency& c) { draw(line.depth, line.open, "currency", c.fx, c.value); },
//              [&](node_id<equity> id, const equity& e, std::uint64_t version) { ... },
//          });
//
//      table_view rows(table);
//      rows.filter([](const position& p) { return p.quantity != 0; });
//      rows.order([](const position& a, const position& b) { return a.pnl > b.pnl; });
//      for (auto h : rows.refresh()) draw(table.read(h));
//
//  A view is beside the tree, not in it. The tree knows nothing of its views and does nothing for them: a tree
//  that nobody is looking at pays nothing, and one that is looked at is only read. A view belongs to the thread
//  that draws; the tree goes on being changed by any other.
//
//  For any front end. An immediate-mode one (Dear ImGui, FTXUI) calls refresh() each frame and draws the lines
//  in its window: lines(first, count) for a clipper or a scrolled list. One that is sent to (a browser on a
//  WebSocket) sends the lines when they change, and the rows through concurrent/tree_stream.hpp. This header
//  includes neither a front end nor a transport.
//
//    - a line's version is the row's: a cell is highlighted when the version is not the one drawn last
//    - children are listed in the order they were added
//    - with a deferred tree, call tree.settle() before refresh(), once a frame
//
//  C++20, with snicholls-core on the include path.
//

#ifndef ts_moveables_tree_view_hpp
#define ts_moveables_tree_view_hpp

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "concurrent_tree.hpp"

namespace snicholls {

// One line of a tree on screen
struct tree_line {
    std::uint16_t kind = 0;                              // its place in the schema
    std::uint16_t depth = 0;                             // how far to indent: 0 for a root
    std::uint32_t slot = 0;                              // with kind: the node
    bool open = false;                                   // its children are the lines below it
    bool has_children = false;                           // there is something to open (hidden children do not count)
    friend constexpr bool operator==(const tree_line&, const tree_line&) noexcept = default;
};

template <typename Tree>
class tree_view {
public:
    explicit tree_view(const Tree& tree) : tree_(&tree) {}

    // ---- open and shut ------------------------------------------------------------------------------------------

    // A node is open if open(id) opened it or open_all() or open_to(depth) covers it, unless close(id) shut it since:
    // what is said of one node wins over what is said of them all, so "open all, then shut one" shuts it.
    template <typename Kind>
    void open(node_id<Kind> id) { say(index<Kind>, id.slot, true); }
    template <typename Kind>
    void close(node_id<Kind> id) { say(index<Kind>, id.slot, false); }
    template <typename Kind>
    bool is_open(node_id<Kind> id) const noexcept { return open_at(index<Kind>, id.slot, Tree::template depth<Kind>); }
    template <typename Kind>
    void toggle(node_id<Kind> id) { say(index<Kind>, id.slot, !is_open(id)); }
    // By the line that was clicked
    void toggle(const tree_line& line) { say(line.kind, line.slot, !open_at(line.kind, line.slot, line.depth)); }

    // Every node, now and as they arrive; what close(id) shut is open again
    void open_all() noexcept
    {
        open_above_ = Tree::height + 1;
        forget(shut_);
    }
    // Every node nearer the root than `depth`: open_to(1) shows the roots and their children. What close(id) shut is
    // forgotten; what open(id) opened deeper stays open.
    void open_to(std::size_t depth) noexcept
    {
        open_above_ = depth;
        forget(shut_);
    }
    // Nothing open but what open(id) opens
    void close_all() noexcept
    {
        open_above_ = 0;
        forget(opened_);
        forget(shut_);
    }

    // ---- hidden -------------------------------------------------------------------------------------------------

    // A whole kind out of sight, with everything under it
    template <typename Kind>
    void hide() noexcept { hidden_kind_[index<Kind>] = true; }
    template <typename Kind>
    void show() noexcept { hidden_kind_[index<Kind>] = false; }
    // One node, with everything under it
    template <typename Kind>
    void hide(node_id<Kind> id) { set(hidden_[index<Kind>], id.slot, true); }
    template <typename Kind>
    void show(node_id<Kind> id) { set(hidden_[index<Kind>], id.slot, false); }

    // ---- the lines ----------------------------------------------------------------------------------------------

    // Walks what is open and gives the lines on screen, top to bottom. Call it once a frame, or when something
    // was opened, shut or added. The vector is the view's and is good until the next refresh().
    const std::vector<tree_line>& refresh()
    {
        lines_.clear();
        Tree::for_each_kind([&]<typename Kind>(std::type_identity<Kind>) {
            if (Tree::template is_root<Kind> && !hidden_kind_[index<Kind>])
                tree_->template for_each<Kind>([&](node_id<Kind> id, const auto&, const Kind&) { descend(id, 0); });
        });
        return lines_;
    }
    const std::vector<tree_line>& lines() const noexcept { return lines_; }
    // The part in a window: for a clipper, or a list scrolled to `first`
    std::span<const tree_line> lines(std::size_t first, std::size_t count) const noexcept
    {
        const std::size_t from = std::min(first, lines_.size());
        return {lines_.data() + from, std::min(count, lines_.size() - from)};
    }

    // The row a line is, as it stands now, to whichever of these f takes: f(id, row, version), f(id, row), f(row).
    // An overloaded set draws each kind its own way; kinds it does not take are not drawn.
    template <typename F>
    void visit(const tree_line& line, F&& f) const
    {
        Tree::for_each_kind([&]<typename Kind>(std::type_identity<Kind>) {
            if (index<Kind> != line.kind)
                return;
            const node_id<Kind> id{line.slot};
            if constexpr (std::invocable<F&, node_id<Kind>, const Kind&, std::uint64_t>) {
                std::uint64_t version = 0;
                const Kind row = tree_->read(id, &version);
                f(id, row, version);
            } else if constexpr (std::invocable<F&, node_id<Kind>, const Kind&>) {
                f(id, tree_->read(id));
            } else if constexpr (std::invocable<F&, const Kind&>) {
                f(tree_->read(id));
            }
        });
    }

    // A kind's place in the schema: what tree_line::kind holds
    template <typename Kind>
    static constexpr std::uint16_t index = static_cast<std::uint16_t>(meta::index_of_v<typename Tree::kinds, Kind>);

private:
    using bits = std::vector<std::uint64_t>;
    static bool get(const bits& b, std::uint32_t slot) noexcept
    {
        return slot / 64 < b.size() && ((b[slot / 64] >> (slot % 64)) & 1u) != 0;
    }
    static void set(bits& b, std::uint32_t slot, bool on)
    {
        if (slot / 64 >= b.size()) {
            if (!on)
                return;
            b.resize(slot / 64 + 1, 0);
        }
        if (on)
            b[slot / 64] |= std::uint64_t{1} << (slot % 64);
        else
            b[slot / 64] &= ~(std::uint64_t{1} << (slot % 64));
    }

    // What was said of this node if anything was, or else what was said of them all
    bool open_at(std::size_t kind, std::uint32_t slot, std::size_t depth) const noexcept
    {
        return !get(shut_[kind], slot) && (depth < open_above_ || get(opened_[kind], slot));
    }
    void say(std::size_t kind, std::uint32_t slot, bool open)
    {
        set(opened_[kind], slot, open);
        set(shut_[kind], slot, !open);
    }
    template <typename Sets>
    static void forget(Sets& sets) noexcept
    {
        for (auto& b : sets)
            b.clear();
    }

    template <typename Kind>
    void descend(node_id<Kind> id, std::uint16_t depth)
    {
        if (get(hidden_[index<Kind>], id.slot))
            return;
        const std::size_t at = lines_.size();
        const bool open = open_at(index<Kind>, id.slot, depth);
        lines_.push_back(tree_line{index<Kind>, depth, id.slot, open, false});
        bool any = false;
        Tree::for_each_kind([&]<typename Child>(std::type_identity<Child>) {
            if constexpr (Tree::template is_child_kind<Child, Kind>) {
                if (hidden_kind_[index<Child>])
                    return;
                // the tree lists the newest first: a screen wants them as they were added
                std::vector<std::uint32_t>& found = scratch_[depth % scratch_.size()];
                const std::size_t mark = found.size();
                tree_->template for_each_child<Child>(id, [&](node_id<Child> c) { found.push_back(c.slot); });
                any = any || found.size() != mark;
                if (open)
                    for (std::size_t i = found.size(); i-- != mark;)
                        descend(node_id<Child>{found[i]}, static_cast<std::uint16_t>(depth + 1));
                found.resize(mark);
            }
        });
        lines_[at].has_children = any;
        lines_[at].open = open && any;
    }

    const Tree* tree_;
    std::array<bits, Tree::kind_count> opened_{};
    std::array<bits, Tree::kind_count> shut_{};                    // close(id) since the last open_all or open_to
    std::array<bits, Tree::kind_count> hidden_{};
    std::array<bool, Tree::kind_count> hidden_kind_{};
    std::size_t open_above_ = 0;
    std::vector<tree_line> lines_;
    std::array<std::vector<std::uint32_t>, 32> scratch_{};         // one for each depth, so a walk allocates nothing
};

template <typename Tree>
tree_view(const Tree&) -> tree_view<Tree>;

// What a screen shows of a concurrent_table: the rows that pass, in an order, and the part in a window
template <typename Table>
class table_view {
public:
    using row_type = typename Table::row_type;
    using handle = typename Table::handle;

    explicit table_view(const Table& table) : table_(&table) {}

    // Only rows for which pass(row) is true; an empty function for every row
    void filter(std::function<bool(const row_type&)> pass) { pass_ = std::move(pass); }
    // before(a, b) is true when a is drawn above b; an empty function for the order the rows were put in
    void order(std::function<bool(const row_type&, const row_type&)> before) { before_ = std::move(before); }

    // The rows on screen, top to bottom: once a frame, or when the filter, the order or the rows have changed.
    // Sorted by the rows as they stood when read: a row that changes afterwards moves at the next refresh().
    const std::vector<handle>& refresh()
    {
        shown_.clear();
        rows_.clear();
        table_->for_each([&](handle h, const auto&, const row_type& row) {
            if (!pass_ || pass_(row)) {
                shown_.push_back(h);
                if (before_)
                    rows_.push_back(row);
            }
        });
        if (before_) {
            order_.resize(shown_.size());
            for (std::size_t i = 0; i != order_.size(); ++i)
                order_[i] = i;
            std::stable_sort(order_.begin(), order_.end(),
                             [&](std::size_t a, std::size_t b) { return before_(rows_[a], rows_[b]); });
            sorted_.resize(shown_.size());
            for (std::size_t i = 0; i != order_.size(); ++i)
                sorted_[i] = shown_[order_[i]];
            shown_.swap(sorted_);
        }
        return shown_;
    }
    const std::vector<handle>& rows() const noexcept { return shown_; }
    std::span<const handle> rows(std::size_t first, std::size_t count) const noexcept
    {
        const std::size_t from = std::min(first, shown_.size());
        return {shown_.data() + from, std::min(count, shown_.size() - from)};
    }

private:
    const Table* table_;
    std::function<bool(const row_type&)> pass_;
    std::function<bool(const row_type&, const row_type&)> before_;
    std::vector<handle> shown_, sorted_;
    std::vector<row_type> rows_;
    std::vector<std::size_t> order_;
};

template <typename Table>
table_view(const Table&) -> table_view<Table>;

} // namespace snicholls

#endif /* ts_moveables_tree_view_hpp */
