//
//  tests_instrument_tree.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  finance/instrument_tree.hpp: what hangs from what, checked at compile time; each kind valued as it should be;
//  how far a number travels; and the whole tree against a plain recalculation after writers on every level.
//

#include "test_helpers.hpp"

#if __cplusplus >= 202002L

#include "../TSMoveables/finance/instrument_tree.hpp"

#include <atomic>
#include <cmath>
#include <thread>
#include <vector>

using namespace snicholls;
using namespace snicholls::instruments;

namespace {

// ---- what hangs from what ---------------------------------------------------------------------------------------
static_assert(std::is_same_v<portfolio_tree::parent_t<portfolio>, portfolio>);       // the root is its own parent
static_assert(std::is_same_v<portfolio_tree::parent_t<currency>, portfolio>);
static_assert(std::is_same_v<portfolio_tree::parent_t<equity>, currency>);
static_assert(std::is_same_v<portfolio_tree::parent_t<option<equity>>, equity>);
static_assert(std::is_same_v<portfolio_tree::parent_t<option<future<commodity>>>, future<commodity>>);
static_assert(std::is_same_v<portfolio_tree::parent_t<option<swap_on<reference_rate>>>, swap_on<reference_rate>>);       // a swaption
static_assert(std::is_same_v<portfolio_tree::parent_t<perpetual<crypto>>, crypto>);
static_assert(!std::is_same_v<option<equity>, option<market_index>>);                // one template, distinct kinds
static_assert(portfolio_tree::has_kind<cfd<equity>> && portfolio_tree::has_kind<forward_on<fx_pair>>);
static_assert(!portfolio_tree::has_kind<option<cash>>);                              // nothing is written on cash

template <typename Kind, typename Parent>
concept hangs_from = requires(portfolio_tree& t, node_id<Parent> p) { t.template add<Kind>(p, 1, Kind{}); };
static_assert(hangs_from<option<equity>, equity> && hangs_from<bond, currency>);
static_assert(!hangs_from<option<equity>, bond>);        // an option on a share cannot be added under a bond
static_assert(!hangs_from<option<equity>, currency>);    // nor without its underlying
static_assert(!hangs_from<equity, portfolio>);           // nor a share without its currency

// Rows that are copied byte for byte: a tick allocates nothing
static_assert(std::is_trivially_copyable_v<equity> && std::is_trivially_copyable_v<option<future<market_index>>>);
static_assert(portfolio_tree::table_t<equity>::rows_in_place);

bool near(double a, double b) { return std::fabs(a - b) <= 1e-6 * (1.0 + std::fabs(a) + std::fabs(b)); }

void test_instruments_are_valued_by_kind()
{
    portfolio_tree tree(portfolio_tree::options{.capacity = 256});
    const auto fund = *tree.add<portfolio>(1, {});
    const auto usd = *tree.add<currency>(fund, 840, {.fx = 1.0});
    const auto aud = *tree.add<currency>(fund, 36, {.fx = 0.5});

    // paid for: worth quantity x multiplier x (price + accrued)
    const auto bhp = *tree.add<equity>(aud, 1001, {.quantity = 500, .cost = 44, .price = 46});
    assert(tree.read(bhp).local_value == 23000 && tree.read(bhp).local_pnl == 1000 && tree.read(bhp).value == 11500);
    const auto gilt = *tree.add<bond>(usd, 2001, {.quantity = 1000000, .cost = 99, .price = 101, .multiplier = 0.01, .accrued = 0.5});
    assert(near(tree.read(gilt).local_value, 1015000) && near(tree.read(gilt).local_pnl, 25000));
    const auto dollars = *tree.add<cash>(usd, 2002, {.quantity = 250000, .cost = 1, .price = 1});
    assert(tree.read(dollars).local_value == 250000 && tree.read(dollars).local_pnl == 0);

    // an option: paid for, and it takes its underlying's price and rate
    const auto call = *tree.add<option<equity>>(bhp, 5001, {.quantity = 10, .cost = 1, .price = 1.5, .multiplier = 100, .strike = 46, .expiry = 20270618});
    assert(tree.read(call).underlying_price == 46 && tree.read(call).fx == 0.5 && tree.read(call).local_value == 1500);
    assert(tree.read(bhp).below_value == 1500 && tree.read(bhp).local_value == 24500 && tree.read(bhp).local_pnl == 1500);

    // on margin: worth its profit
    const auto oil = *tree.add<commodity>(usd, 3001, {.price = 80});               // a reference: no quantity
    const auto cl = *tree.add<future<commodity>>(oil, 3002, {.quantity = 5, .cost = 78, .price = 80, .multiplier = 1000});
    assert(tree.read(oil).local_value == 10000 && tree.read(cl).local_value == 10000 && tree.read(cl).local_pnl == 10000);
    const auto clo = *tree.add<option<future<commodity>>>(cl, 3003, {.quantity = -2, .cost = 3, .price = 2, .multiplier = 1000, .strike = 85});
    assert(tree.read(clo).underlying_price == 80 && tree.read(clo).local_value == -4000 && tree.read(clo).local_pnl == 2000);
    assert(tree.read(cl).local_value == 6000 && tree.read(cl).local_pnl == 12000);

    const auto btc = *tree.add<crypto>(usd, 7001, {.quantity = 2, .cost = 60000, .price = 64000});
    const auto perp = *tree.add<perpetual<crypto>>(btc, 7002, {.quantity = -1, .cost = 64100, .price = 64000, .accrued = -5});
    assert(tree.read(perp).local_value == 105 && tree.read(perp).local_pnl == 105);   // short: 100 on price, 5 of funding
    assert(tree.read(btc).local_value == 128105 && tree.read(btc).local_pnl == 8105);

    const auto sofr = *tree.add<reference_rate>(usd, 4001, {.price = 4.3});
    const auto irs = *tree.add<swap_on<reference_rate>>(sofr, 4002, {.quantity = 10000000, .cost = 0, .price = 0.0125});
    const auto swaption = *tree.add<option<swap_on<reference_rate>>>(irs, 4003, {.quantity = 1, .cost = 40000, .price = 55000});
    assert(near(tree.read(irs).local_value, 125000 + 55000) && near(tree.read(swaption).local_pnl, 15000));
    const auto eurusd = *tree.add<fx_pair>(usd, 6001, {.price = 1.08});
    const auto fwd = *tree.add<forward_on<fx_pair>>(eurusd, 6002, {.quantity = 1000000, .cost = 1.07, .price = 1.085});
    assert(near(tree.read(fwd).local_value, 15000) && tree.read(fwd).underlying_price == 1.08);

    // how far a number travels: in its own currency to the currency node, in the portfolio's to the root
    const currency a = tree.read(aud), u = tree.read(usd);
    assert(a.local_value == 24500 && a.value == 12250 && a.local_pnl == 1500 && a.pnl == 750);
    const double usd_local = 1015000 + 250000 + 6000 + 128105 + 180000 + 15000;
    assert(near(u.local_value, usd_local) && near(u.value, usd_local));
    const portfolio p = tree.read(fund);
    assert(near(p.value, 12250 + usd_local) && near(p.pnl, a.pnl + u.pnl));
    assert(near(p.performance, p.pnl / (p.value - p.pnl)));

    // the rate changes: everything under the currency, however deep, and nothing else
    std::uint64_t btc_before = 0, btc_after = 0;
    tree.read(btc, &btc_before);
    tree.update(aud, [](currency& c) { c.fx = 0.6; });
    tree.read(btc, &btc_after);
    assert(tree.read(call).fx == 0.6 && near(tree.read(aud).value, 14700) && tree.read(aud).local_value == 24500);
    assert(near(tree.read(fund).value, 14700 + usd_local) && btc_after == btc_before);

    // the underlying moves: its derivatives take the price; a reference with no quantity moves nothing above it
    const double before = tree.read(fund).value;
    tree.update(oil, [](commodity& c) { c.price = 81; });
    assert(tree.read(cl).underlying_price == 81 && tree.read(fund).value == before);
    tree.update(cl, [](future<commodity>& f) { f.price = 81; });
    assert(tree.read(clo).underlying_price == 81 && near(tree.read(fund).value, before + 5000));

    // against a benchmark
    tree.update(fund, [](portfolio& f) { f.benchmark_return = 0.01; });
    assert(near(tree.read(fund).relative_performance, tree.read(fund).performance - 0.01));

    // the tree as a table: a leaf with everything it hangs from, as one row
    const auto [f, c, e, o] = tree.path(call);
    assert(f == tree.read(fund) && c.fx == 0.6 && e.price == 46 && o.strike == 46);
    assert(std::tuple_size_v<decltype(tree.flat(call))> == 5 + 5 + 12 + 16);
    pass("instrument_tree: each kind valued as it is; local sums stop at the currency, the rest reach the root");
}

void test_instruments_under_writers_match_a_recalculation()
{
    static constexpr int currencies = 3, names = 24, rounds = 3000;
    portfolio_tree tree(portfolio_tree::options{.capacity = 1024});
    const auto fund = *tree.add<portfolio>(1, {});
    std::vector<node_id<currency>> ccy;
    std::vector<node_id<equity>> shares;
    std::vector<node_id<option<equity>>> options;
    std::vector<node_id<crypto>> coins;
    std::vector<node_id<perpetual<crypto>>> perps;
    for (int c = 0; c != currencies; ++c)
        ccy.push_back(*tree.add<currency>(fund, std::uint64_t(c), {.fx = 1.0 + c}));
    for (int n = 0; n != names; ++n) {
        const auto in = ccy[std::size_t(n % currencies)];
        shares.push_back(*tree.add<equity>(in, std::uint64_t(100 + n), {.quantity = 100.0 + n, .cost = 50, .price = 50}));
        options.push_back(*tree.add<option<equity>>(shares.back(), std::uint64_t(500 + n), {.quantity = 5, .cost = 2, .price = 2, .multiplier = 100, .strike = 55}));
        coins.push_back(*tree.add<crypto>(in, std::uint64_t(900 + n), {.quantity = 3, .cost = 1000, .price = 1000}));
        perps.push_back(*tree.add<perpetual<crypto>>(coins.back(), std::uint64_t(1300 + n), {.quantity = -2, .cost = 1000, .price = 1000}));
    }

    // Prices in halves and rates in whole numbers: every product and every sum here is exact in a double
    std::vector<std::thread> writers;
    for (int w = 0; w != 2; ++w)
        writers.emplace_back([&, w] {
            for (int r = 0; r != rounds; ++r)
                for (int n = w; n < names; n += 2) {
                    tree.update(shares[std::size_t(n)], [r, n](equity& e) { e.price = 40 + ((r * 3 + n) % 40) * 0.5; });
                    tree.update(options[std::size_t(n)], [r](option<equity>& o) { o.price = 1 + (r % 8) * 0.5; });
                    tree.update(coins[std::size_t(n)], [r, n](crypto& k) { k.price = 900 + (r + n) % 200; });
                    tree.update(perps[std::size_t(n)], [r](perpetual<crypto>& p) { p.price = 950 + r % 100; });
                }
        });
    writers.emplace_back([&] {
        for (int r = 0; r != rounds; ++r)
            tree.update(ccy[std::size_t(r % currencies)], [r](currency& c) { c.fx = 1 + r % 4; });
    });
    std::atomic<bool> stop{false};
    std::thread reader([&] {
        while (!stop.load())
            tree.for_each<equity>([](node_id<equity>, std::uint64_t, const equity& e) {
                assert(e.local_value == e.quantity * e.price + e.below_value && e.value == e.local_value * e.fx);
            });
    });
    for (auto& w : writers)
        w.join();
    stop.store(true);
    reader.join();

    double total = 0, total_pnl = 0;
    for (const auto c : ccy) {
        const currency row = tree.read(c);
        double local = 0, pnl = 0;
        tree.for_each_child<equity>(c, [&](node_id<equity> s) {
            const equity e = tree.read(s);
            double below = 0;
            tree.for_each_child<option<equity>>(s, [&](node_id<option<equity>> o) {
                const option<equity> opt = tree.read(o);
                assert(opt.underlying_price == e.price && opt.fx == row.fx);
                assert(opt.local_value == opt.quantity * opt.multiplier * opt.price);
                below += opt.local_value;
            });
            assert(e.fx == row.fx && e.below_value == below && e.local_value == e.quantity * e.price + below);
            local += e.local_value;
            pnl += e.local_pnl;
        });
        tree.for_each_child<crypto>(c, [&](node_id<crypto> k) {
            const crypto coin = tree.read(k);
            tree.for_each_child<perpetual<crypto>>(k, [&](node_id<perpetual<crypto>> p) {
                const perpetual<crypto> perp = tree.read(p);
                assert(perp.underlying_price == coin.price && perp.local_value == -2 * (perp.price - 1000));
                assert(coin.below_value == perp.local_value);
            });
            local += coin.local_value;
            pnl += coin.local_pnl;
        });
        assert(row.local_value == local && row.local_pnl == pnl);
        assert(row.value == local * row.fx && row.pnl == pnl * row.fx);
        total += row.value;
        total_pnl += row.pnl;
    }
    assert(tree.read(fund).value == total && tree.read(fund).pnl == total_pnl && total != 0);
    pass("instrument_tree: after writers on every level, every node is what a recalculation gives");
}

} // namespace

void run_instrument_tree_tests()
{
    test_instruments_are_valued_by_kind();
    test_instruments_under_writers_match_a_recalculation();
}

#else

void run_instrument_tree_tests() {}

#endif
