//
//  lz_tree_demo.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - one Lempel-Ziv tree, built by many threads at once (concurrent/eventual.hpp).
//
//  A Lempel-Ziv (LZ78) tree is a dictionary of phrases: read the text from the root, follow the branch for each
//  byte, and where there is no branch, add one and go back to the root. The function that does that to a piece
//  of text is an ordinary loop that knows nothing about threads being started or answers being collected:
//
//      part parse(node* root, std::string_view text);
//
//  nonblocking() makes it concurrent with no change to it. The text is cut into fragments, parse is called on
//  each as if it were instant, and the parts are merged in pairs, each merge given two eventuals:
//
//      auto parse_ = nonblocking(pool, parse);
//      auto merge_ = nonblocking(pool, merge);
//      ...
//      part whole = tree_of_merges.get();          // the one line that waits
//
//  All the fragments go into the same tree. That is cheap because of where the threads are: almost always on
//  different branches. A thread reading a branch takes no lock and writes nothing. Two threads meet only when
//  both add a branch to the same node at the same moment; then one of them succeeds, and the other looks at
//  what was added and carries on from there. The demo counts those meetings. It also builds the same kind of tree on one
//  thread with no atomics at all, to show what sharing costs when there is nobody to share with.
//
//  What this is, and is not. The phrases a fragment finds depend on what the other fragments have already put in
//  the tree, so the tree is not the one a single pass over the whole text builds, and differs from run to run.
//  It is a correct shared dictionary of the text (every phrase of every fragment is in it, once), which is what
//  dictionary building, phrase counting and model estimation want. It is not a byte-exact LZ78 compressor: a
//  decoder would need the order in which the phrases were added.
//
//  Exits non-zero if the tree is wrong (a node missing, a node counted twice, the same byte twice under one
//  node), if one fragment on one thread does not give exactly the plain tree, or if threads met on more than one
//  in a hundred of the branches they added.
//
//      make demo-lz-tree
//

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "concurrent/eventual.hpp"
#include "concurrent/thread_pool.hpp"

using namespace snicholls;
using clock_type = std::chrono::steady_clock;

namespace {

int failures = 0;
void expect(bool ok, const char* what)
{
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

// ---- the tree --------------------------------------------------------------------------------------------------

// A node's branches are a list, oldest first, so the bytes that came up first (the common ones) are found first.
// A branch is only ever added, at the end, with one compare-exchange on the pointer that ends the list; a node,
// once linked, never changes its byte. So a reader walks the list with no lock and writes nothing.
struct node {
    std::atomic<node*> child{nullptr};              // the oldest branch
    std::atomic<node*> sibling{nullptr};            // the branch added after this one, under the same parent
    unsigned char byte = 0;
};

// Where a fragment's nodes come from: its own blocks, so that threads do not meet in the allocator either
class arena {
public:
    node* take()
    {
        if (used_ == block_size) {
            blocks_.push_back(std::make_unique<node[]>(block_size));
            used_ = 0;
        }
        return &blocks_.back()[used_++];
    }
    void put_back() { --used_; }                    // the node just taken was not needed after all
    void absorb(arena&& other)
    {
        for (auto& b : other.blocks_)
            blocks_.push_back(std::move(b));
        other.blocks_.clear();
    }

private:
    static constexpr std::size_t block_size = 16384;
    std::vector<std::unique_ptr<node[]>> blocks_;
    std::size_t used_ = block_size;
};

// What parsing one fragment gives back: the nodes it added (it owns them), and what happened
struct part {
    arena nodes;
    std::uint64_t phrases = 0;                      // branches added: one per phrase
    std::uint64_t met = 0;                          // times another thread added a branch to the same node first
};

// The branch of `at` for byte c, added if it is not there. `added` says which.
node* branch(node* at, unsigned char c, part& mine, bool& added)
{
    node* fresh = nullptr;
    std::atomic<node*>* link = &at->child;          // the pointer being followed: it ends the list when it is null
    for (;;) {
        node* n = link->load(std::memory_order_acquire);
        if (n == nullptr) {
            if (fresh == nullptr) {
                fresh = mine.nodes.take();
                fresh->byte = c;
            }
            if (link->compare_exchange_strong(n, fresh, std::memory_order_release, std::memory_order_acquire)) {
                added = true;
                return fresh;
            }
            ++mine.met;                             // another thread added a branch here first: n is that branch
        }
        if (n->byte == c) {
            if (fresh != nullptr)
                mine.nodes.put_back();              // and it was this very branch
            added = false;
            return n;
        }
        link = &n->sibling;
    }
}

// The blocking function. An ordinary loop over a piece of text; it starts no thread and returns no future.
part parse(node* root, std::string_view text)
{
    part mine;
    node* at = root;
    for (const char ch : text) {
        bool added = false;
        node* next = branch(at, static_cast<unsigned char>(ch), mine, added);
        if (added) {
            ++mine.phrases;
            at = root;                              // a new phrase: back to the root
        } else {
            at = next;
        }
    }
    return mine;
}

part merge(part a, part b)
{
    a.nodes.absorb(std::move(b.nodes));
    a.phrases += b.phrases;
    a.met += b.met;
    return a;
}

// ---- the same tree with nothing shared: plain pointers, one thread -------------------------------------------

struct plain_node {
    plain_node* child = nullptr;
    plain_node* sibling = nullptr;
    unsigned char byte = 0;
};

std::uint64_t plain_parse(std::string_view text, std::vector<std::unique_ptr<plain_node[]>>& blocks)
{
    constexpr std::size_t block_size = 16384;
    std::size_t used = block_size;
    auto take = [&] {
        if (used == block_size) {
            blocks.push_back(std::make_unique<plain_node[]>(block_size));
            used = 0;
        }
        return &blocks.back()[used++];
    };
    plain_node root;
    plain_node* at = &root;
    std::uint64_t phrases = 0;
    for (const char ch : text) {
        const auto c = static_cast<unsigned char>(ch);
        plain_node** link = &at->child;
        while (*link != nullptr && (*link)->byte != c)
            link = &(*link)->sibling;
        if (*link != nullptr) {
            at = *link;
            continue;
        }
        plain_node* n = take();
        n->byte = c;
        *link = n;
        ++phrases;
        at = &root;
    }
    return phrases;
}

// ---- checking the tree ---------------------------------------------------------------------------------------

struct census {
    std::uint64_t nodes = 0;                        // not counting the root
    std::uint64_t deepest = 0;
    bool a_byte_twice = false;                      // the same byte on two branches of one node
};

census count(const node* root)
{
    census c;
    std::vector<std::pair<const node*, std::uint64_t>> todo{{root, 0}};
    while (!todo.empty()) {
        const auto [at, depth] = todo.back();
        todo.pop_back();
        if (depth > c.deepest)
            c.deepest = depth;
        bool have[256] = {};
        for (const node* n = at->child.load(std::memory_order_acquire); n != nullptr; n = n->sibling.load(std::memory_order_acquire)) {
            if (have[n->byte])
                c.a_byte_twice = true;
            have[n->byte] = true;
            ++c.nodes;
            todo.emplace_back(n, depth + 1);
        }
    }
    return c;
}

// ---- the text --------------------------------------------------------------------------------------------------

// Words drawn from a vocabulary, common ones far more often than rare ones, as in real text. Always the same.
std::string make_text(std::size_t bytes)
{
    std::uint64_t state = 0x9E3779B97F4A7C15ull;
    auto next = [&state] {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    };
    std::vector<std::string> words;
    for (int w = 0; w < 6000; ++w) {
        std::string word;
        const std::size_t length = 2 + next() % 9;
        for (std::size_t i = 0; i < length; ++i)
            word += static_cast<char>('a' + next() % 26);
        words.push_back(std::move(word));
    }
    std::string text;
    text.reserve(bytes + 16);
    while (text.size() < bytes) {
        const double u = static_cast<double>(next() >> 11) / 9007199254740992.0;      // [0, 1)
        text += words[static_cast<std::size_t>(u * u * u * static_cast<double>(words.size()))];
        text += next() % 12 == 0 ? ". " : " ";
    }
    text.resize(bytes);
    return text;
}

double seconds_since(clock_type::time_point t0) { return std::chrono::duration<double>(clock_type::now() - t0).count(); }

// ---- one run -------------------------------------------------------------------------------------------------

struct outcome {
    double seconds = 0;
    std::uint64_t phrases = 0;
    std::uint64_t met = 0;
    census found;
    double composed_ms = 0;                         // how long writing down the whole computation took
};

outcome build(std::string_view text, std::size_t threads, std::size_t fragments)
{
    work_stealing_task_pool pool(threads);
    auto parse_ = nonblocking(pool, parse);
    auto merge_ = nonblocking(pool, merge);

    node root;
    outcome out;
    const auto t0 = clock_type::now();

    // Every fragment, as if parse were instant
    std::vector<eventual<part>> parts;
    const std::size_t each = text.size() / fragments;
    for (std::size_t f = 0; f < fragments; ++f) {
        const std::size_t from = f * each;
        const std::size_t length = f + 1 == fragments ? text.size() - from : each;
        parts.push_back(parse_(&root, text.substr(from, length)));
    }
    // Merged in pairs: each merge is given two parts that do not exist yet, and waits for neither
    while (parts.size() > 1) {
        std::vector<eventual<part>> next;
        for (std::size_t i = 0; i + 1 < parts.size(); i += 2)
            next.push_back(merge_(std::move(parts[i]), std::move(parts[i + 1])));
        if (parts.size() % 2 == 1)
            next.push_back(std::move(parts.back()));
        parts = std::move(next);
    }
    out.composed_ms = seconds_since(t0) * 1000.0;

    part whole = std::move(parts.front()).get();    // the one line that waits
    out.seconds = seconds_since(t0);
    out.phrases = whole.phrases;
    out.met = whole.met;
    out.found = count(&root);                       // while `whole` still owns the nodes
    return out;
}

} // namespace

int main()
{
    const std::size_t megabytes = 24;
    const std::string text = make_text(megabytes << 20);
    const std::size_t cores = std::thread::hardware_concurrency() != 0 ? std::thread::hardware_concurrency() : 4;

    std::printf("One Lempel-Ziv tree of %zu MB of text, built by a function that knows nothing about threads.\n\n", megabytes);

    // The tree with nothing shared
    std::uint64_t plain_phrases = 0;
    double plain_seconds = 0;
    {
        std::vector<std::unique_ptr<plain_node[]>> blocks;
        const auto t0 = clock_type::now();
        plain_phrases = plain_parse(text, blocks);
        plain_seconds = seconds_since(t0);
    }
    std::printf("  %-44s %7.0f MB/s   %9llu phrases\n", "plain pointers, one thread, no pool", megabytes / plain_seconds,
                static_cast<unsigned long long>(plain_phrases));

    // The shared tree with nobody to share with: what the atomics and the wrapper cost
    const outcome alone = build(text, 1, 1);
    std::printf("  %-44s %7.0f MB/s   %9llu phrases   %+.1f%% against plain\n", "nonblocking, one thread, one fragment",
                megabytes / alone.seconds, static_cast<unsigned long long>(alone.phrases),
                (alone.seconds / plain_seconds - 1.0) * 100.0);
    expect(alone.phrases == plain_phrases, "one fragment on one thread did not build the plain tree");
    expect(alone.found.nodes == alone.phrases && !alone.found.a_byte_twice, "the tree built on one thread is wrong");
    expect(alone.met == 0, "a thread met another when there was no other");

    std::printf("\n  %7s %10s %9s %9s %12s %14s %12s\n", "threads", "fragments", "MB/s", "speed-up", "phrases", "threads met", "of branches");
    for (std::size_t threads = 2; threads <= cores && threads <= 16; threads *= 2) {
        const std::size_t fragments = threads * 8;
        const outcome run = build(text, threads, fragments);
        const double share = run.phrases != 0 ? 100.0 * static_cast<double>(run.met) / static_cast<double>(run.phrases) : 0.0;
        std::printf("  %7zu %10zu %9.0f %8.1fx %12llu %14llu %11.4f%%\n", threads, fragments, megabytes / run.seconds,
                    alone.seconds / run.seconds, static_cast<unsigned long long>(run.phrases),
                    static_cast<unsigned long long>(run.met), share);
        expect(run.found.nodes == run.phrases, "the tree does not hold exactly the branches that were added");
        expect(!run.found.a_byte_twice, "a node has the same byte on two branches");
        expect(share < 1.0, "threads met on more than one in a hundred of the branches they added");
        expect(run.composed_ms < run.seconds * 1000.0 / 2.0, "writing the computation down took as long as doing it");
    }

    if (failures != 0) {
        std::printf("\n%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("\nok: every tree holds each branch once, one fragment on one thread is the plain tree exactly, and threads\n"
                "    met on well under one in a hundred of the branches they added\n");
    return 0;
}
