//
//  portfolio_table_demo.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - a multi-currency portfolio as tables that never block (concurrent/concurrent_table.hpp).
//
//  Four tables, each listening to the one before:
//
//      fx matrix       5 x 5 cross rates. A row is a std::array<double, 5>. One currency's tick rewrites its whole
//                      row and one cell in every other row: a column update is a row update, and the other way.
//      portfolio       2,000 positions in five currencies. A row is a struct: bid, ask, last, entry price, the
//                      security's currency; and, derived, mid, spread, market value and profit in the security's
//                      currency and in the portfolio's, the hedge against the benchmark, the profit over it.
//                      Its parameters are the portfolio's currency, the exchange rates, the benchmark and the
//                      hedge ratio: changing any of them is a column update, and every row is derived again.
//      by currency     one row for each currency: what the portfolio holds in it. Kept up to date by the
//                      portfolio's changes (link), not recomputed.
//      risk            one row: totals, the hedge, a value at risk. It listens to "by currency".
//
//  The quote feed and the FX feed are signals (moveable/signal.hpp): the tables are slots.
//
//   1. The FX matrix: what one tick changes
//   2. A row update, a column update, and what a listener is told (cell {r, c} was x, is y)
//   3. Ticks a second, and the latency of each update: by handle, by key, through the signal, with a listener
//   4. A column update: the portfolio's currency, the hedge ratio, an exchange rate
//   5. A fetch of the whole table from a database while quotes arrive: nothing that arrived is undone
//   6. The storm: four quote threads, an FX thread, a hedge-ratio thread and a reader, all at once; then every
//      number is checked against a plain recalculation
//
//  Exits non-zero if any row is wrong, an update was lost, or a table disagrees with the one it listens to.
//
//  Build and run:   make demo-portfolio-table
//

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "concurrent/concurrent_table.hpp"
#include "moveable/signal.hpp"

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
bool close_to(double a, double b) { return std::abs(a - b) <= 1e-6 * (1.0 + std::abs(a) + std::abs(b)); }
double seconds_since(clock_type::time_point t0) { return std::chrono::duration<double>(clock_type::now() - t0).count(); }

// ---- currencies and the FX matrix --------------------------------------------------------------------------------

enum currency : std::uint8_t { AUD, USD, EUR, JPY, GBP, currencies };
constexpr const char* currency_name[currencies] = {"AUD", "USD", "EUR", "JPY", "GBP"};

// What the matrix is derived from: US dollars for one unit of each currency
struct fx_rates {
    std::array<double, currencies> usd_per{0.66, 1.0, 1.08, 0.0067, 1.27};
};
using fx_row = std::array<double, currencies>;      // row i, cell j: units of j for one unit of i
using fx_matrix = concurrent_table<fx_row, std::uint8_t, fx_rates>;

// A row of the matrix, from the rates: it needs to know which row it is, so it is derived with its key
void cross_rates(const std::uint8_t& from, fx_row& row, const fx_rates& r)
{
    for (std::size_t to = 0; to < currencies; ++to)
        row[to] = r.usd_per[from] / r.usd_per[to];
}

struct fx_tick {
    currency which;
    double usd_per;
};

// ---- the portfolio -------------------------------------------------------------------------------------------------

struct position {
    // what arrives
    std::int64_t security = 0;
    std::uint8_t ccy = USD;                         // the security's currency
    double quantity = 0;
    double entry = 0;                               // the price paid
    double bid = 0, ask = 0, last = 0;
    double beta = 1;                                // to the benchmark
    std::int64_t ticks = 0;                         // how many quotes this row has taken
    // what follows from it
    double mid = 0, spread_bps = 0;
    double value = 0, pnl = 0;                      // in the security's currency
    double fx = 1;                                  // the security's currency in the portfolio's
    double value_home = 0, pnl_home = 0;            // in the portfolio's currency
    double hedge = 0;                               // benchmark to sell against it, in the portfolio's currency
    double pnl_over_benchmark = 0;                  // profit, less what the benchmark made on the same money
};
enum : std::size_t { c_security, c_ccy, c_quantity, c_entry, c_bid, c_ask, c_last, c_beta, c_ticks, c_mid, c_spread, c_value,
                     c_pnl, c_fx, c_value_home, c_pnl_home, c_hedge, c_over };

struct book {
    std::uint8_t home = AUD;                        // the portfolio's currency
    std::array<double, currencies> usd_per{0.66, 1.0, 1.08, 0.0067, 1.27};
    double hedge_ratio = 0.5;
    double benchmark_entry = 7000, benchmark = 7000;
};

void value_position(position& p, const book& b)
{
    p.mid = (p.bid + p.ask) / 2;
    p.spread_bps = p.mid > 0 ? (p.ask - p.bid) / p.mid * 1e4 : 0;
    p.value = p.quantity * p.last;
    p.pnl = p.quantity * (p.last - p.entry);
    p.fx = b.usd_per[p.ccy] / b.usd_per[b.home];
    p.value_home = p.value * p.fx;
    p.pnl_home = p.pnl * p.fx;
    p.hedge = -b.hedge_ratio * p.beta * p.value_home;
    p.pnl_over_benchmark = p.pnl_home - p.beta * (b.benchmark / b.benchmark_entry - 1) * p.quantity * p.entry * p.fx;
}
using portfolio = concurrent_table<position, std::int64_t, book>;

struct quote {
    std::int64_t security;
    double bid, ask, last;
};

// ---- the tables that listen ----------------------------------------------------------------------------------------

struct holding {                                    // one for each currency
    double value_home = 0, pnl_home = 0, hedge = 0;
    std::int64_t positions = 0;
};
using by_currency = concurrent_table<holding, std::uint8_t>;

struct risk_row {                                   // one
    double value_home = 0, pnl_home = 0, hedge = 0, gross = 0;
    double var_99 = 0;                              // derived: one day, 99%, on the unhedged part
    std::array<double, currencies> value_in{};      // what it was told for each currency
};
struct risk_params {
    double daily_vol = 0.012;
};
using risk_table = concurrent_table<risk_row, int, risk_params>;

} // namespace

template <>
inline constexpr std::array<std::string_view, 18> snicholls::table_column_names<position> = {
    "security", "ccy", "quantity", "entry", "bid", "ask", "last", "beta", "ticks", "mid", "spread_bps", "value",
    "pnl", "fx", "value_home", "pnl_home", "hedge", "pnl_over_benchmark"};

namespace {

constexpr std::int64_t securities = 2000;

position opening(std::int64_t id)
{
    position p;
    p.security = id;
    p.ccy = static_cast<std::uint8_t>(id % currencies);
    p.quantity = 100.0 * static_cast<double>(1 + id % 7);
    p.entry = 20.0 + static_cast<double>(id % 180);
    p.bid = p.entry - 0.01;
    p.ask = p.entry + 0.01;
    p.last = p.entry;
    p.beta = 0.6 + 0.1 * static_cast<double>(id % 9);
    return p;
}

// Everything, wired together
struct desk {
    fx_matrix matrix{{.derive_with_key = cross_rates}};
    portfolio book_table{{.derive = value_position}};
    by_currency holdings;
    risk_table risk{{.derive = [](risk_row& r, const risk_params& p) {
        r.var_99 = 2.326 * p.daily_vol * std::abs(r.value_home + r.hedge);
    }}};

    moveable_signal<const quote&> quotes;           // the quote feed
    moveable_signal<const fx_tick&> fx;             // the FX feed

    std::vector<table_handle> handles;
    std::vector<table_connection> links;

    desk()
    {
        // The matrix: row i is derived from the rates, so a tick is one change to the rates
        for (std::uint8_t i = 0; i < currencies; ++i)
            matrix.upsert(i, fx_row{});
        for (std::uint8_t c = 0; c < currencies; ++c)
            holdings.upsert(c, holding{});
        risk.upsert(0, risk_row{});

        // by currency listens to the portfolio: each change moves the difference, nothing is recomputed
        links.push_back(link(book_table, holdings, [](const portfolio::change& ch, by_currency& target) {
            const double sign = ch.inserted ? 0.0 : 1.0;
            const double value = ch.after.value_home - sign * ch.before.value_home;
            const double pnl = ch.after.pnl_home - sign * ch.before.pnl_home;
            const double hedge = ch.after.hedge - sign * ch.before.hedge;
            const std::int64_t added = ch.inserted ? 1 : 0;
            target.update(ch.after.ccy, [=](holding& h) {
                h.value_home += value;
                h.pnl_home += pnl;
                h.hedge += hedge;
                h.positions += added;
            });
        }));
        // risk listens to by currency
        links.push_back(link(holdings, risk, [](const by_currency::change& ch, risk_table& target) {
            const holding before = ch.inserted ? holding{} : ch.before;
            const holding after = ch.after;
            const std::uint8_t which = ch.key;
            target.update(0, [=](risk_row& r) {
                r.value_home += after.value_home - before.value_home;
                r.pnl_home += after.pnl_home - before.pnl_home;
                r.hedge += after.hedge - before.hedge;
                r.value_in[which] = after.value_home;
                r.gross = 0;
                for (double v : r.value_in)
                    r.gross += std::abs(v);
            });
        }));

        for (std::int64_t id = 0; id < securities; ++id)
            handles.push_back(*book_table.upsert(id, opening(id)));

        // The feeds: the tables are slots
        quotes.connect([this](const quote& q) {
            book_table.update(handles[static_cast<std::size_t>(q.security)], [q](position& p) {
                p.bid = q.bid;
                p.ask = q.ask;
                p.last = q.last;
                ++p.ticks;
            });
        });
        fx.connect([this](const fx_tick& t) {
            matrix.update_params([t](fx_rates& r) { r.usd_per[t.which] = t.usd_per; });
            book_table.update_params([t](book& b) { b.usd_per[t.which] = t.usd_per; });
        });
    }
};

// ---- 1. the FX matrix ----------------------------------------------------------------------------------------------

void print_matrix(const fx_matrix& m)
{
    std::printf("            ");
    for (int j = 0; j < currencies; ++j)
        std::printf("%10s", currency_name[j]);
    std::printf("\n");
    m.for_each([](table_handle, std::uint8_t i, const fx_row& row) {
        std::printf("      1 %s =", currency_name[i]);
        for (double x : row)
            std::printf("%10.4f", x);
        std::printf("\n");
    });
}

void the_fx_matrix()
{
    std::printf("1. The FX matrix: one tick is a row update and a column update at once\n");
    // The rates are the table's parameters, and each row is derived from them: so a tick is one change to the
    // rates, and the table brings every row up to date
    fx_matrix m({.derive_with_key = cross_rates});
    for (std::uint8_t i = 0; i < currencies; ++i)
        m.upsert(i, fx_row{});
    print_matrix(m);

    // What one tick changes, cell by cell
    std::array<int, currencies> cells_in_row{};
    int cells = 0;
    table_connection watch = m.on_change([&](const fx_matrix::change& ch) {
        ch.for_each_changed([&](std::size_t, const table_cell&, const table_cell&) {
            ++cells_in_row[ch.key];
            ++cells;
        });
    });
    m.update_params([](fx_rates& r) { r.usd_per[EUR] = 1.10; });
    std::printf("   EUR moves from 1.08 to 1.10 US dollars. Cells that changed, by row:");
    for (int i = 0; i < currencies; ++i)
        std::printf("  %s %d", currency_name[i], cells_in_row[static_cast<std::size_t>(i)]);
    std::printf("   (%d in all)\n", cells);
    // EUR's row: every cell but EUR/EUR. Every other row: its EUR cell alone.
    for (int i = 0; i < currencies; ++i)
        expect(cells_in_row[static_cast<std::size_t>(i)] == (i == EUR ? currencies - 1 : 1), "a tick changed the wrong cells of the matrix");

    // Four threads move four currencies at once; then the matrix must be exactly what the last rates give
    watch.disconnect();
    std::vector<std::thread> threads;
    for (int c : {AUD, EUR, JPY, GBP})
        threads.emplace_back([&m, c] {
            for (int i = 1; i <= 20000; ++i)
                m.update_params([c, i](fx_rates& r) { r.usd_per[static_cast<std::size_t>(c)] = fx_rates{}.usd_per[static_cast<std::size_t>(c)] * (1 + 1e-6 * i); });
        });
    for (auto& t : threads)
        t.join();
    const fx_rates last = m.params();
    bool exact = true, inverse = true, triangle = true;
    const auto rows = m.snapshot();
    for (const auto& a : rows)
        for (std::size_t j = 0; j < currencies; ++j) {
            exact = exact && a.value[j] == last.usd_per[a.key] / last.usd_per[j];
            inverse = inverse && close_to(a.value[j] * rows[j].value[a.key], 1.0);
            for (std::size_t k = 0; k < currencies; ++k)
                triangle = triangle && close_to(a.value[j] * rows[j].value[k], a.value[k]);
        }
    std::printf("   80,000 ticks from four threads on four currencies: every cell is its two rates exactly: %s; a x 1/a = 1: %s; no triangle to arbitrage: %s\n",
                exact ? "yes" : "no", inverse ? "yes" : "no", triangle ? "yes" : "no");
    expect(exact && inverse && triangle, "the FX matrix is not consistent with its rates");
}

// ---- 2. what a listener is told ------------------------------------------------------------------------------------

void what_a_listener_is_told(desk& d)
{
    std::printf("\n2. A row update, a column update, and what a listener is told\n");
    int printed = 0, told = 0;
    table_connection ui = d.book_table.on_change([&](const portfolio::change& ch) {
        ch.for_each_changed([&](std::size_t column, const table_cell& was, const table_cell& is) {
            ++told;
            if (printed < 9 && std::holds_alternative<double>(was)) {
                ++printed;
                std::printf("      cell {%zu, %zu} %-18s was %12.4f, is %12.4f\n", ch.row.slot, column,
                            std::string(row_column_name(ch.after, column)).c_str(), std::get<double>(was), std::get<double>(is));
            }
        });
    });
    std::printf("   a quote for security 3 (bid 23.10, ask 23.14, last 23.12):\n");
    d.quotes(quote{3, 23.10, 23.14, 23.12});
    const int after_quote = told;
    std::printf("   that row update changed %d cells of one row. The whole state, for a listener that has just arrived: %zu rows.\n",
                after_quote, d.book_table.snapshot().size());
    expect(after_quote == 12, "a quote changed the wrong number of cells");     // bid ask last ticks, and 8 derived

    printed = 100;
    told = 0;
    d.book_table.update_params([](book& b) { b.hedge_ratio = 0.75; });
    std::printf("   the hedge ratio goes from 0.50 to 0.75: a column update. Cells that changed: %d (one in each of %lld rows)\n",
                told, static_cast<long long>(securities));
    expect(told == securities, "the hedge ratio changed the wrong cells");
    d.book_table.update_params([](book& b) { b.hedge_ratio = 0.5; });
    ui.disconnect();                                // it refers to this function's variables
}

// ---- 3. ticks a second ---------------------------------------------------------------------------------------------

struct timing {
    double per_second = 0, mean_ns = 0, p50 = 0, p99 = 0, p999 = 0, worst = 0;
};

// Runs f(i) n times and times every call
template <typename F>
timing measure(std::size_t n, F&& f)
{
    std::vector<std::uint32_t> ns(n);
    const auto t0 = clock_type::now();
    for (std::size_t i = 0; i < n; ++i) {
        const auto a = clock_type::now();
        f(i);
        ns[i] = static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(clock_type::now() - a).count());
    }
    const double whole = seconds_since(t0);
    std::sort(ns.begin(), ns.end());
    timing t;
    t.per_second = static_cast<double>(n) / whole;
    t.mean_ns = whole * 1e9 / static_cast<double>(n);
    t.p50 = ns[n / 2];
    t.p99 = ns[n * 99 / 100];
    t.p999 = ns[n * 999 / 1000];
    t.worst = ns[n - 1];
    return t;
}
// The same loop, not timed call by call: what the clock itself costs is then not in the figure
template <typename F>
double per_second(std::size_t n, F&& f)
{
    const auto t0 = clock_type::now();
    for (std::size_t i = 0; i < n; ++i)
        f(i);
    return static_cast<double>(n) / seconds_since(t0);
}

void line(const char* what, double rate, const timing& t)
{
    std::printf("   %-46s %6.1f M/s   %5.0f ns each   p50 %4.0f  p99 %5.0f  p99.9 %6.0f  worst %8.0f ns\n", what, rate / 1e6,
                1e9 / rate, t.p50, t.p99, t.p999, t.worst);
}

void ticks_a_second(desk& d)
{
    std::printf("\n3. Ticks a second, and the latency of each update (one thread; percentiles include two readings of the clock)\n");
    constexpr std::size_t n = 2'000'000;
    const timing clock_cost = measure(n, [](std::size_t) {});
    std::printf("   (two readings of the clock alone: p50 %.0f ns, p99 %.0f ns)\n", clock_cost.p50, clock_cost.p99);

    const auto tick = [](std::size_t i, std::int64_t id) {
        const double px = 20.0 + static_cast<double>(i % 1000) * 0.01;
        return quote{id, px - 0.01, px + 0.01, px};
    };
    const auto apply = [](const quote& q) {
        return [q](position& p) {
            p.bid = q.bid;
            p.ask = q.ask;
            p.last = q.last;
            ++p.ticks;
        };
    };

    // A table like the portfolio with nobody listening, for the cost of the table alone
    portfolio alone({.derive = value_position});
    std::vector<table_handle> h;
    for (std::int64_t id = 0; id < securities; ++id)
        h.push_back(*alone.upsert(id, opening(id)));

    auto by_handle = [&](std::size_t i) { alone.update(h[i % securities], apply(tick(i, 0))); };
    line("a quote, by handle (18 columns, 9 derived)", per_second(n, by_handle), measure(n, by_handle));
    auto by_key = [&](std::size_t i) { alone.update(static_cast<std::int64_t>(i % securities), apply(tick(i, 0))); };
    line("a quote, by key (the lookup included)", per_second(n, by_key), measure(n, by_key));
    auto one_cell = [&](std::size_t i) { alone.set<c_last>(h[i % securities], 20.0 + static_cast<double>(i % 1000) * 0.01); };
    line("one cell, set<last>", per_second(n, one_cell), measure(n, one_cell));
    auto read = [&](std::size_t i) {
        const position p = alone.read(h[i % securities]);
        if (p.security < 0)
            std::abort();
    };
    line("a read of one row (a consistent copy)", per_second(n, read), measure(n, read));

    // The desk: the same quote through the signal, with two tables listening behind the portfolio
    auto through_signal = [&](std::size_t i) { d.quotes(tick(i, static_cast<std::int64_t>(i % securities))); };
    line("a quote through the signal, 2 tables listening", per_second(n, through_signal), measure(n, through_signal));
}

// ---- 4. column updates ---------------------------------------------------------------------------------------------

void column_updates(desk& d)
{
    std::printf("\n4. A column update: what it costs to derive all %lld rows again (the two listening tables included)\n",
                static_cast<long long>(securities));
    const auto time = [&](const char* what, auto&& change, int rounds) {
        const auto t0 = clock_type::now();
        for (int i = 0; i < rounds; ++i)
            d.book_table.update_params([&](book& b) { change(b, i); });
        const double each = seconds_since(t0) / rounds;
        std::printf("   %-44s %7.1f microseconds, %5.1f ns a row\n", what, each * 1e6, each * 1e9 / securities);
    };
    time("the portfolio's currency (AUD, USD, EUR ...)", [](book& b, int i) { b.home = static_cast<std::uint8_t>(i % currencies); }, 200);
    time("the hedge ratio", [](book& b, int i) { b.hedge_ratio = 0.3 + 0.001 * i; }, 200);
    time("one exchange rate", [](book& b, int i) { b.usd_per[EUR] = 1.08 + 0.0001 * i; }, 200);
    time("the benchmark", [](book& b, int i) { b.benchmark = 7000 + i; }, 200);
    d.book_table.update_params([](book& b) { b = book{}; });
}

// ---- 5. a fetch of the whole table ---------------------------------------------------------------------------------

void a_fetch(desk& d)
{
    std::printf("\n5. A fetch of the whole table from a database, while quotes arrive\n");
    // The query starts: remember where every row was
    const portfolio::fetch_mark mark = d.book_table.mark();
    std::map<std::int64_t, position> rows;
    for (const auto& row : d.book_table.snapshot())
        rows.emplace(row.key, row.value);           // what the database has: the table as it was ...
    for (auto& [key, row] : rows)
        row.quantity += 100;                        // ... and a booking only the database knows about
    rows.emplace(securities, opening(securities));  // and a position nobody here has seen
    // While the query runs, three quotes arrive
    for (std::int64_t id : {10, 20, 30})
        d.quotes(quote{id, 50.00, 50.02, 50.01});
    const portfolio::merge_report merged = d.book_table.merge(mark, rows);
    std::printf("   %zu rows written from the database, %zu kept the quote that arrived after the query began, %zu new\n",
                merged.written, merged.yielded, merged.inserted);
    const position kept = *d.book_table.read(20), written = *d.book_table.read(21);
    std::printf("   security 20 kept its quote (last %.2f, quantity %.0f); security 21 took the booking (quantity %.0f)\n",
                kept.last, kept.quantity, written.quantity);
    expect(merged.written == static_cast<std::size_t>(securities) - 3 && merged.yielded == 3 && merged.inserted == 1,
           "the fetch was merged wrongly");
    expect(kept.last == 50.01 && kept.quantity == opening(20).quantity && written.quantity == opening(21).quantity + 100,
           "the fetch overwrote a quote, or lost a booking");
    d.handles.push_back(*d.book_table.find(securities));
}

// ---- 6. the storm --------------------------------------------------------------------------------------------------

void check_everything(desk& d, std::int64_t ticks_sent)
{
    const book b = d.book_table.params();
    std::int64_t ticks = 0;
    bool derived = true;
    std::array<holding, currencies> direct{};
    d.book_table.for_each([&](table_handle, std::int64_t, const position& p) {
        ticks += p.ticks;
        position again = p;
        value_position(again, b);
        derived = derived && again.mid == p.mid && again.value_home == p.value_home && again.pnl_home == p.pnl_home &&
                  again.hedge == p.hedge && again.pnl_over_benchmark == p.pnl_over_benchmark && again.fx == p.fx;
        direct[p.ccy].value_home += p.value_home;
        direct[p.ccy].pnl_home += p.pnl_home;
        direct[p.ccy].hedge += p.hedge;
        ++direct[p.ccy].positions;
    });
    std::printf("   quotes sent %lld, quotes in the rows %lld; every row is what its inputs and the last parameters give: %s\n",
                static_cast<long long>(ticks_sent), static_cast<long long>(ticks), derived ? "yes" : "no");
    expect(ticks == ticks_sent, "a quote was lost, or applied twice");
    expect(derived, "a row is not what its inputs and the parameters give");

    bool agrees = true;
    double value = 0, pnl = 0, hedge = 0;
    std::printf("   by currency (in %s):\n", currency_name[b.home]);
    for (std::uint8_t c = 0; c < currencies; ++c) {
        const holding h = *d.holdings.read(c);
        agrees = agrees && h.positions == direct[c].positions && close_to(h.value_home, direct[c].value_home) &&
                 close_to(h.pnl_home, direct[c].pnl_home) && close_to(h.hedge, direct[c].hedge);
        value += direct[c].value_home;
        pnl += direct[c].pnl_home;
        hedge += direct[c].hedge;
        std::printf("      %s  %4lld positions   value %16.2f   profit %14.2f   hedge %16.2f\n", currency_name[c],
                    static_cast<long long>(h.positions), h.value_home, h.pnl_home, h.hedge);
    }
    const risk_row r = *d.risk.read(0);
    const bool risk_agrees = close_to(r.value_home, value) && close_to(r.pnl_home, pnl) && close_to(r.hedge, hedge) &&
                             close_to(r.var_99, 2.326 * d.risk.params().daily_vol * std::abs(r.value_home + r.hedge));
    std::printf("   risk: value %.2f, profit %.2f, hedge %.2f, one-day 99%% value at risk %.2f\n", r.value_home, r.pnl_home,
                r.hedge, r.var_99);
    std::printf("   \"by currency\" agrees with a sum over the portfolio: %s; \"risk\" agrees with \"by currency\": %s\n",
                agrees ? "yes" : "no", risk_agrees ? "yes" : "no");
    bool matrix_agrees = true;
    for (const auto& row : d.matrix.snapshot())
        for (std::size_t to = 0; to < currencies; ++to)
            matrix_agrees = matrix_agrees && row.value[to] == b.usd_per[row.key] / b.usd_per[to];
    std::printf("   the FX matrix, fed by the same ticks, is exactly the portfolio's rates: %s\n", matrix_agrees ? "yes" : "no");
    expect(matrix_agrees, "the FX matrix disagrees with the portfolio's rates");
    expect(agrees, "by currency disagrees with the portfolio");
    expect(risk_agrees, "risk disagrees with by currency");
}

void the_storm(desk& d)
{
    std::printf("\n6. The storm: four quote threads, an FX thread, a hedge-ratio thread and a reader, at once\n");
    constexpr int quote_threads = 4, quotes_each = 500'000, fx_ticks = 400, hedge_changes = 200;
    std::int64_t before = 0;
    d.book_table.for_each([&](table_handle, std::int64_t, const position& p) { before += p.ticks; });

    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> reads{0}, torn{0}, cells_told{0};
    table_connection ui = d.book_table.on_change([&](const portfolio::change& ch) {
        // The broadcast: count the cells an incremental update would carry
        std::uint64_t n = 0;
        for (std::size_t c = c_bid; c <= c_over; ++c)
            n += ch.changed(c);
        cells_told.fetch_add(n, std::memory_order_relaxed);
    });
    std::thread reader([&] {
        while (!stop.load(std::memory_order_acquire))
            for (std::size_t i = 0; i < d.handles.size(); ++i) {
                const position p = d.book_table.read(d.handles[i]);
                // never torn: what is derived always matches the inputs it sits beside
                if (p.value != p.quantity * p.last || p.mid != (p.bid + p.ask) / 2)
                    torn.fetch_add(1, std::memory_order_relaxed);
                reads.fetch_add(1, std::memory_order_relaxed);
            }
    });

    const auto t0 = clock_type::now();
    std::vector<std::thread> threads;
    for (int w = 0; w < quote_threads; ++w)
        threads.emplace_back([&d, w] {
            for (int i = 0; i < quotes_each; ++i) {
                const std::int64_t id = (static_cast<std::int64_t>(i) * 7919 + w * 499) % securities;
                const double px = 20.0 + static_cast<double>((i + w) % 2000) * 0.01;
                d.quotes(quote{id, px - 0.01, px + 0.01, px});
            }
        });
    threads.emplace_back([&d] {
        for (int i = 1; i <= fx_ticks; ++i) {
            const currency c = static_cast<currency>(i % currencies == USD ? EUR : i % currencies);
            d.fx(fx_tick{c, book{}.usd_per[c] * (1 + 1e-4 * (i % 50))});
        }
    });
    threads.emplace_back([&d] {
        for (int i = 1; i <= hedge_changes; ++i)
            d.book_table.update_params([i](book& b) {
                b.hedge_ratio = 0.5 + 0.001 * (i % 100);
                b.benchmark = 7000 + i;
            });
    });
    for (auto& t : threads)
        t.join();
    const double took = seconds_since(t0);
    stop = true;
    reader.join();
    ui.disconnect();

    const std::int64_t sent = static_cast<std::int64_t>(quote_threads) * quotes_each;
    std::printf("   %lld quotes, %d FX ticks and %d hedge and benchmark changes (each deriving all %lld rows) in %.2f s:\n"
                "   %.1f million quotes a second, with %.1f million row derivations from column updates beside them\n",
                static_cast<long long>(sent), fx_ticks, hedge_changes, static_cast<long long>(securities), took,
                static_cast<double>(sent) / took / 1e6,
                static_cast<double>(fx_ticks + hedge_changes) * securities / 1e6);
    std::printf("   the reader took %llu consistent rows meanwhile, torn: %llu; the listener was told of %llu changed cells\n",
                static_cast<unsigned long long>(reads.load()), static_cast<unsigned long long>(torn.load()),
                static_cast<unsigned long long>(cells_told.load()));
    expect(torn.load() == 0, "a reader saw a torn row");
    check_everything(d, before + sent);
}

} // namespace

int main()
{
    std::printf("A row of the portfolio is %zu bytes, published in place: %s. Threads on this machine: %u.\n\n", sizeof(position),
                portfolio::rows_in_place ? "yes" : "no", std::thread::hardware_concurrency());
    the_fx_matrix();
    desk d;
    what_a_listener_is_told(d);
    ticks_a_second(d);
    column_updates(d);
    a_fetch(d);
    the_storm(d);
    if (failures != 0) {
        std::printf("\n%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("\nok: no update lost, no row torn, and every table agrees with the one it listens to\n");
    return 0;
}
