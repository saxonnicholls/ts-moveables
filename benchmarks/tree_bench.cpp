//
//  tree_bench.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  concurrent_tree (through finance/instrument_tree.hpp) against the same portfolio written by hand: plain structs,
//  one mutex for the whole tree, and the same arithmetic on every tick (option, share, currency, portfolio).
//  Ticks a second from one to eight threads, alone and with a reader that reads every share continuously; and
//  the tree deferred, where a tick stops at its parent and a thread settles the tree sixty times a second.
//
//  Build and run:   make bench-tree
//

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

#include "finance/instrument_tree.hpp"

using namespace snicholls;
using namespace snicholls::instruments;

namespace {

constexpr int currencies = 4, shares_each = 64;          // and two options on each share

template <bool Deferred>
struct by_tree_as {
    portfolio_tree tree{portfolio_tree::options{.capacity = 4096, .deferred = Deferred}};
    void settle() { tree.settle(); }
    std::vector<node_id<equity>> shares;
    std::vector<node_id<option<equity>>> options;
    by_tree_as()
    {
        const auto fund = *tree.add<portfolio>(1, {});
        std::uint64_t key = 10;
        for (int c = 0; c != currencies; ++c) {
            const auto in = *tree.add<currency>(fund, std::uint64_t(c), {.fx = 1.0 + c});
            for (int s = 0; s != shares_each; ++s) {
                shares.push_back(*tree.add<equity>(in, key++, {.quantity = 100, .cost = 50, .price = 50}));
                for (int o = 0; o != 2; ++o)
                    options.push_back(*tree.add<option<equity>>(shares.back(), key++, {.quantity = 10, .cost = 2, .price = 2, .multiplier = 100}));
            }
        }
    }
    void tick(std::size_t i, double price) { tree.update(options[i], [price](option<equity>& o) { o.price = price; }); }
    double read_share(std::size_t i) const { return tree.read(shares[i]).value; }
    std::size_t option_count() const { return options.size(); }
    std::size_t share_count() const { return shares.size(); }
};

using by_tree = by_tree_as<false>;
using by_tree_deferred = by_tree_as<true>;               // settled sixty times a second by a thread of its own

// The same thing with a lock: the rules applied by hand, up the same chain
struct by_mutex {
    mutable std::mutex m;
    portfolio fund;
    std::vector<currency> ccy;
    std::vector<equity> shares;
    std::vector<option<equity>> options;
    instrument_rules rules;
    by_mutex() : ccy(currencies), shares(currencies * shares_each), options(shares.size() * 2)
    {
        for (int c = 0; c != currencies; ++c)
            ccy[std::size_t(c)].fx = 1.0 + c;
        for (std::size_t s = 0; s != shares.size(); ++s)
            shares[s] = {.quantity = 100, .cost = 50, .price = 50};
        for (auto& o : options)
            o = {.quantity = 10, .cost = 2, .price = 2, .multiplier = 100};
    }
    void tick(std::size_t i, double price)
    {
        const std::lock_guard<std::mutex> lock(m);
        option<equity>& o = options[i];
        equity& e = shares[i / 2];
        currency& c = ccy[i / 2 / shares_each];
        const option<equity> o_was = o;
        o.price = price;
        o.fx = c.fx;
        rules.derive(o);
        const equity e_was = e;
        rules.up(e, o_was, o);
        e.fx = c.fx;
        rules.derive(e);
        const currency c_was = c;
        rules.up(c, e_was, e);
        rules.up(fund, c_was, c);
        rules.derive(fund);
    }
    double read_share(std::size_t i) const
    {
        const std::lock_guard<std::mutex> lock(m);
        return shares[i].value;
    }
    void settle() {}
    std::size_t option_count() const { return options.size(); }
    std::size_t share_count() const { return shares.size(); }
};

template <typename Book>
double run(int threads, bool with_reader)
{
    Book book;
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> done{0};
    std::vector<std::thread> pool;
    for (int w = 0; w != threads; ++w)
        pool.emplace_back([&, w] {
            std::uint64_t n = 0;
            for (std::size_t i = std::size_t(w); !stop.load(std::memory_order_relaxed); i += std::size_t(threads), ++n)
                book.tick(i % book.option_count(), 1 + double((n / 7) % 16) * 0.125);
            done += n;
        });
    std::thread reader;
    if (with_reader)
        reader = std::thread([&] {
            double sink = 0;
            for (std::size_t i = 0; !stop.load(std::memory_order_relaxed); ++i)
                sink += book.read_share(i % book.share_count());
            (void)sink;
        });
    std::thread settler([&] {                             // a display: sixty frames a second
        while (!stop.load(std::memory_order_relaxed)) {
            book.settle();
            std::this_thread::sleep_for(std::chrono::microseconds(16667));
        }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    stop.store(true);
    settler.join();
    for (auto& t : pool)
        t.join();
    if (reader.joinable())
        reader.join();
    return double(done.load()) / 0.5 / 1e6;
}

} // namespace

int main()
{
    std::printf("A tick on an option, carried to the root (option, share, currency, portfolio): million a second\n\n");
    for (const bool with_reader : {false, true}) {
        std::printf("%s\n\n| threads | concurrent_tree | concurrent_tree, deferred | one mutex |\n|---|---|---|---|\n", with_reader ? "With a thread reading shares continuously:" : "Writers alone:");
        for (const int threads : {1, 2, 4, 8})
            std::printf("| %d | %.2f | %.2f | %.2f |\n", threads, run<by_tree>(threads, with_reader), run<by_tree_deferred>(threads, with_reader), run<by_mutex>(threads, with_reader));
        std::printf("\n");
    }
    return 0;
}
