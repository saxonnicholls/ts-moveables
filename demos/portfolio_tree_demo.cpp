//
//  portfolio_tree_demo.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - a portfolio as a tree of instruments that never blocks (finance/instrument_tree.hpp on
//  concurrent/concurrent_tree.hpp).
//
//  A fund in USD holding shares and their options, index futures and options on them, bonds, a swap and a
//  swaption, an FX forward, commodity futures, and crypto with perpetuals, in four security currencies.
//
//   1. The tree, printed: each node's value in its own currency and in the portfolio's
//   2. One tick on a share: what moved, and how far each number travelled
//   3. One exchange rate: every position under that currency, and no other
//   4. The tree as a table: each option as one row with everything it hangs from
//   5. Ticks a second and the time for one tick to reach the root, from one to four threads
//   6. The storm: quote threads, a rates thread and a reader together; then every node is checked against a
//      plain recalculation from the positions
//
//  Exits non-zero if any node is wrong.
//
//  Build and run:   make demo-portfolio-tree
//

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

#include "finance/instrument_tree.hpp"

using namespace snicholls;
using namespace snicholls::instruments;
using clock_type = std::chrono::steady_clock;

namespace {

int failures = 0;
void expect(bool ok, const char* what)
{
    if (!ok) {
        std::printf("  FAILED: %s\n", what);
        ++failures;
    }
}
bool near(double a, double b) { return std::fabs(a - b) <= 1e-7 * (1.0 + std::fabs(a) + std::fabs(b)); }

struct book {
    portfolio_tree tree{portfolio_tree::options{.capacity = 8192}};
    node_id<portfolio> fund;
    std::vector<node_id<currency>> currencies;
    std::vector<node_id<equity>> shares;
    std::vector<node_id<option<equity>>> share_options;
    std::vector<node_id<crypto>> coins;
    std::vector<node_id<perpetual<crypto>>> perps;
    node_id<market_index> spx;
    node_id<future<market_index>> es;
};

const char* const currency_names[] = {"USD", "EUR", "AUD", "JPY"};
const double rates[] = {1.0, 1.08, 0.65, 0.0064};

void build(book& b, int shares_each)
{
    auto& t = b.tree;
    b.fund = *t.add<portfolio>(1, {});
    std::uint64_t key = 1000;
    for (int c = 0; c != 4; ++c) {
        const auto in = *t.add<currency>(b.fund, std::uint64_t(c), {.fx = rates[c]});
        b.currencies.push_back(in);
        t.add<cash>(in, key++, {.quantity = 1e6, .cost = 1, .price = 1});
        for (int s = 0; s != shares_each; ++s) {
            const double px = 20.0 + 3 * s + c;
            const auto share = *t.add<equity>(in, key++, {.quantity = 1000.0 + 10 * s, .cost = px, .price = px});
            b.shares.push_back(share);
            b.share_options.push_back(*t.add<option<equity>>(share, key++, {.quantity = 10, .cost = 1.5, .price = 1.5, .multiplier = 100, .strike = px + 2, .expiry = 20270618, .call = true}));
            b.share_options.push_back(*t.add<option<equity>>(share, key++, {.quantity = -10, .cost = 1.2, .price = 1.2, .multiplier = 100, .strike = px - 2, .expiry = 20270618, .call = false}));
        }
        t.add<bond>(in, key++, {.quantity = 5e6, .cost = 99.2, .price = 99.2, .multiplier = 0.01, .accrued = 0.4});
    }
    const auto usd = b.currencies[0];
    b.spx = *t.add<market_index>(usd, key++, {.price = 6000});
    b.es = *t.add<future<market_index>>(b.spx, key++, {.quantity = -20, .cost = 6005, .price = 6005, .multiplier = 50, .expiry = 20270319});
    t.add<option<future<market_index>>>(b.es, key++, {.quantity = 40, .cost = 35, .price = 35, .multiplier = 50, .strike = 5800, .expiry = 20270319, .call = false});
    const auto sofr = *t.add<reference_rate>(usd, key++, {.price = 4.3});
    const auto irs = *t.add<swap_on<reference_rate>>(sofr, key++, {.quantity = 5e7, .cost = 0, .price = 0.004});
    t.add<option<swap_on<reference_rate>>>(irs, key++, {.quantity = 1, .cost = 90000, .price = 90000});
    const auto eurusd = *t.add<fx_pair>(usd, key++, {.price = 1.08});
    t.add<forward_on<fx_pair>>(eurusd, key++, {.quantity = -2e6, .cost = 1.083, .price = 1.083});
    const auto oil = *t.add<commodity>(usd, key++, {.price = 80});
    t.add<future<commodity>>(oil, key++, {.quantity = 10, .cost = 80.4, .price = 80.4, .multiplier = 1000});
    for (int k = 0; k != 4; ++k) {
        const auto coin = *t.add<crypto>(usd, key++, {.quantity = 5.0 + k, .cost = 64000.0 / (1 + k), .price = 64000.0 / (1 + k)});
        b.coins.push_back(coin);
        b.perps.push_back(*t.add<perpetual<crypto>>(coin, key++, {.quantity = -2, .cost = 64000.0 / (1 + k), .price = 64000.0 / (1 + k)}));
    }
}

// What a position is worth by itself, from what was set and its rate: the rules, written out again
template <typename P>
double own_value(const P& p)
{
    const double size = p.quantity * p.multiplier;
    return valued_at_profit_v<P> ? size * (p.price + p.accrued - p.cost) : size * (p.price + p.accrued);
}

// Every node against a recalculation from the leaves up. Returns the portfolio's value.
double verify(const book& b, const char* when)
{
    const auto& t = b.tree;
    bool ok = true;
    double total = 0;
    // each position: its own value plus what hangs from it; summed by currency
    std::vector<double> local(b.currencies.size(), 0.0);
    const auto top = [&](const auto& row, node_id<currency> in) {
        for (std::size_t c = 0; c != b.currencies.size(); ++c)
            if (b.currencies[c] == in)
                local[c] += row.local_value;
    };
    t.for_each<equity>([&](node_id<equity> id, std::uint64_t, const equity& e) {
        double below = 0;
        t.for_each_child<option<equity>>(id, [&](node_id<option<equity>> o) {
            const auto opt = t.read(o);
            ok = ok && opt.underlying_price == e.price && opt.fx == e.fx && near(opt.local_value, own_value(opt));
            below += opt.local_value;
        });
        ok = ok && near(e.below_value, below) && near(e.local_value, own_value(e) + below) && near(e.value, e.local_value * e.fx);
        top(e, t.parent(id));
    });
    t.for_each<crypto>([&](node_id<crypto> id, std::uint64_t, const crypto& k) {
        double below = 0;
        t.for_each_child<perpetual<crypto>>(id, [&](node_id<perpetual<crypto>> p) { below += own_value(t.read(p)); });
        ok = ok && near(k.local_value, own_value(k) + below);
        top(k, t.parent(id));
    });
    const auto others = [&](auto kind) {
        using K = decltype(kind);
        t.for_each<K>([&](node_id<K> id, std::uint64_t, const K& row) { top(row, t.parent(id)); });
    };
    others(cash{}), others(bond{}), others(market_index{}), others(reference_rate{}), others(fx_pair{}), others(commodity{});
    for (std::size_t c = 0; c != b.currencies.size(); ++c) {
        const currency row = t.read(b.currencies[c]);
        ok = ok && near(row.local_value, local[c]) && near(row.value, local[c] * row.fx);
        total += row.value;
    }
    ok = ok && near(t.read(b.fund).value, total);
    expect(ok, when);
    return total;
}

double percentile(std::vector<double>& v, double p)
{
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, std::size_t(p * double(v.size())))];
}

} // namespace

int main()
{
    book b;
    build(b, 60);
    auto& t = b.tree;
    std::size_t nodes = 0;
    const auto count = [&](auto kind) { nodes += t.size<decltype(kind)>(); };
    count(portfolio{}), count(currency{}), count(cash{}), count(equity{}), count(option<equity>{}), count(bond{});
    count(market_index{}), count(future<market_index>{}), count(option<future<market_index>>{}), count(reference_rate{});
    count(swap_on<reference_rate>{}), count(option<swap_on<reference_rate>>{}), count(fx_pair{}), count(forward_on<fx_pair>{});
    count(commodity{}), count(future<commodity>{}), count(crypto{}), count(perpetual<crypto>{});

    std::printf("1. The tree: %zu nodes of 18 kinds (a holding is %zu bytes, a derivative %zu)\n\n", nodes, sizeof(equity), sizeof(option<equity>));
    std::printf("   portfolio                        %18.2f USD\n", t.read(b.fund).value);
    for (std::size_t c = 0; c != 4; ++c) {
        const currency row = t.read(b.currencies[c]);
        std::printf("     %s  at %-8.4f  %18.2f %s  %18.2f USD\n", currency_names[c], row.fx, row.local_value, currency_names[c], row.value);
    }
    {
        const auto share = b.shares[0];
        const equity e = t.read(share);
        std::printf("       a share              %18.2f      (itself %.2f, what hangs from it %.2f)\n", e.local_value, own_value(e), e.below_value);
        t.for_each_child<option<equity>>(share, [&](node_id<option<equity>> o) {
            const auto opt = t.read(o);
            std::printf("         %s %-6.2f           %18.2f      (underlying at %.2f)\n", opt.call ? "call" : "put ", opt.strike, opt.local_value, opt.underlying_price);
        });
    }
    verify(b, "the tree as built");

    std::printf("\n2. One tick on a share (EUR), 21.00 -> 21.50\n\n");
    {
        const auto share = b.shares[60];                             // the first share in EUR
        const currency eur_before = t.read(b.currencies[1]), usd_before = t.read(b.currencies[0]);
        const double fund_before = t.read(b.fund).value;
        t.update(share, [](equity& e) { e.price = 21.5; });
        const currency eur = t.read(b.currencies[1]);
        std::printf("   its options took the price:      underlying at %.2f\n", t.read(b.share_options[120]).underlying_price);
        std::printf("   EUR, in EUR:                     %+.2f   (stops here)\n", eur.local_value - eur_before.local_value);
        std::printf("   EUR, in USD:                     %+.2f\n", eur.value - eur_before.value);
        std::printf("   portfolio, in USD:               %+.2f\n", t.read(b.fund).value - fund_before);
        expect(near(eur.local_value - eur_before.local_value, 500.0), "a tick's difference in the security's currency");
        expect(near(t.read(b.fund).value - fund_before, 500.0 * 1.08), "a tick's difference at the root");
        expect(t.read(b.currencies[0]) == usd_before, "a tick in EUR left USD alone");
    }

    std::printf("\n3. One exchange rate: AUD 0.6500 -> 0.6600\n\n");
    {
        std::uint64_t eur_share_before = 0, eur_share_after = 0;
        t.read(b.shares[60], &eur_share_before);
        const double fund_before = t.read(b.fund).value;
        const currency aud_before = t.read(b.currencies[2]);
        const auto t0 = clock_type::now();
        t.update(b.currencies[2], [](currency& c) { c.fx = 0.66; });
        const double us = std::chrono::duration<double, std::micro>(clock_type::now() - t0).count();
        t.read(b.shares[60], &eur_share_after);
        const currency aud = t.read(b.currencies[2]);
        std::printf("   182 positions under AUD valued again in %.0f microseconds\n", us);
        std::printf("   AUD, in AUD:                     %+.2f   (a rate changes nothing in its own currency)\n", aud.local_value - aud_before.local_value);
        std::printf("   portfolio, in USD:               %+.2f\n", t.read(b.fund).value - fund_before);
        expect(near(aud.local_value, aud_before.local_value) && near(aud.value, aud.local_value * 0.66), "a rate change");
        expect(t.read(b.share_options[240]).fx == 0.66, "the rate reached an option two levels down");
        expect(eur_share_after == eur_share_before, "a rate change in AUD touched nothing in EUR");
    }
    verify(b, "after one tick and one rate");

    std::printf("\n4. The tree as a table: an option as one row with everything it hangs from\n\n");
    {
        std::size_t rows = 0;
        std::printf("   %-14s %-10s %-22s %s\n", "portfolio USD", "rate", "share: price, value", "option: strike, value");
        t.for_each_path<option<equity>>([&](node_id<option<equity>>, const auto& path) {
            const auto& [fund, ccy, share, opt] = path;
            if (rows++ < 3)
                std::printf("   %-14.0f %-10.4f %-8.2f %-13.2f %-8.2f %.2f\n", fund.value, ccy.fx, share.price, share.local_value, opt.strike, opt.local_value);
        });
        const auto flat = t.flat(b.share_options[0]);
        std::printf("   ... %zu rows; flat, each is %zu columns\n", rows, std::tuple_size_v<decltype(flat)>);
        expect(rows == 480, "a row for every option");
    }

    std::printf("\n5. Ticks a second, and one tick to the root\n\n");
    {
        std::vector<double> ns;
        ns.reserve(200000);
        for (int i = 0; i != 200000; ++i) {
            const auto share = b.shares[std::size_t(i) % b.shares.size()];
            const auto t0 = clock_type::now();
            t.update(share, [i](equity& e) { e.price += (i & 1) ? 0.5 : -0.5; });
            ns.push_back(std::chrono::duration<double, std::nano>(clock_type::now() - t0).count());
        }
        std::printf("   a share with two options, to the root (share, 2 options, share again, currency, portfolio):\n");
        std::printf("     median %.0f ns, 99th percentile %.0f ns\n", percentile(ns, 0.5), percentile(ns, 0.99));
        ns.clear();
        for (int i = 0; i != 200000; ++i) {
            const auto perp = b.perps[std::size_t(i) % b.perps.size()];
            const auto t0 = clock_type::now();
            t.update(perp, [i](perpetual<crypto>& p) { p.price += (i & 1) ? 1 : -1; });
            ns.push_back(std::chrono::duration<double, std::nano>(clock_type::now() - t0).count());
        }
        std::printf("   a perpetual, to the root (perpetual, coin, currency, portfolio):\n");
        std::printf("     median %.0f ns, 99th percentile %.0f ns\n\n", percentile(ns, 0.5), percentile(ns, 0.99));

        for (int threads = 1; threads <= 4; threads *= 2) {
            std::atomic<std::uint64_t> done{0};
            std::atomic<bool> stop{false};
            std::vector<std::thread> pool;
            for (int w = 0; w != threads; ++w)
                pool.emplace_back([&, w] {
                    std::uint64_t n = 0;
                    for (std::size_t i = std::size_t(w); !stop.load(std::memory_order_relaxed); i += std::size_t(threads), ++n)
                        t.update(b.share_options[i % b.share_options.size()], [n](option<equity>& o) { o.price = 1 + double((n / 7) % 16) * 0.125; });
                    done += n;
                });
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            stop.store(true);
            for (auto& th : pool)
                th.join();
            std::printf("   %d thread%s on options (each tick: option, share, currency, portfolio): %.2f million a second\n", threads, threads == 1 ? " " : "s", double(done.load()) / 0.4 / 1e6);
        }
    }
    verify(b, "after the measured ticks");

    std::printf("\n6. The storm: three quote threads, a rates thread and a reader, one second\n\n");
    {
        std::atomic<bool> stop{false};
        std::atomic<std::uint64_t> ticks{0}, rate_changes{0}, reads{0};
        std::vector<std::thread> pool;
        for (int w = 0; w != 3; ++w)
            pool.emplace_back([&, w] {
                std::uint64_t n = 0;
                for (std::size_t i = std::size_t(w); !stop.load(std::memory_order_relaxed); i += 3, ++n) {
                    t.update(b.shares[i % b.shares.size()], [n](equity& e) { e.price = 20 + double(n % 64) * 0.25; });
                    t.update(b.share_options[i % b.share_options.size()], [n](option<equity>& o) { o.price = 1 + double(n % 16) * 0.125; });
                    t.update(b.perps[i % b.perps.size()], [n](perpetual<crypto>& p) { p.price = 16000 + double(n % 100); });
                }
                ticks += n * 3;
            });
        pool.emplace_back([&] {
            std::uint64_t n = 0;
            for (; !stop.load(std::memory_order_relaxed); ++n) {
                t.update(b.currencies[1 + n % 3], [n](currency& c) { c.fx = 0.5 + double(n % 8) * 0.125; });
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
            rate_changes += n;
        });
        pool.emplace_back([&] {
            std::uint64_t n = 0;
            bool whole = true;
            while (!stop.load(std::memory_order_relaxed)) {
                t.for_each<equity>([&](node_id<equity>, std::uint64_t, const equity& e) {
                    whole = whole && e.value == e.local_value * e.fx;       // a row never disagrees with itself
                    ++n;
                });
            }
            reads += n;
            expect(whole, "a reader saw a row that disagreed with itself");
        });
        std::this_thread::sleep_for(std::chrono::seconds(1));
        stop.store(true);
        for (auto& th : pool)
            th.join();
        std::printf("   %.2f million ticks, %llu rate changes (each one %d positions), %.1f million rows read\n", double(ticks.load()) / 1e6,
                    static_cast<unsigned long long>(rate_changes.load()), 182, double(reads.load()) / 1e6);
        const double total = verify(b, "after the storm");
        std::printf("   every node checked against a recalculation: portfolio %.2f USD\n", total);
    }

    std::printf("\n%s\n", failures == 0 ? "All checks passed." : "SOME CHECKS FAILED.");
    return failures == 0 ? 0 : 1;
}
