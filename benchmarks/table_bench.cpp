//
//  table_bench.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - concurrent_table against the tables people write by hand.
//
//  The same work on four tables: 2,000 positions of 18 columns, where a quote sets bid, ask and last and the other
//  nine columns are derived from them and from the book (the portfolio's currency, the rates, a hedge ratio).
//
//    concurrent_table       concurrent/concurrent_table.hpp
//    one mutex              std::mutex around a std::unordered_map: the table most code starts with
//    shared_mutex           std::shared_mutex around the same map: readers share, writers exclude everybody
//    a mutex for each row   a std::vector of rows, each with its own std::mutex, and a shared_mutex for the book:
//                           the best simple table with locks
//
//  Measured: quotes a second from 1, 2, 4 and 8 threads on different rows; from 8 threads on one row; quotes and
//  reads together; and a column update (the book changes, every row is derived again) with and without quotes
//  arriving. Every table is checked at the end of each run: no quote lost, every row derived with the last book.
//
//  Build and run:   make bench-table
//

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "concurrent/concurrent_table.hpp"

using namespace snicholls;
using clock_type = std::chrono::steady_clock;

namespace {

struct position {
    std::int64_t security = 0;
    std::uint8_t ccy = 0;
    double quantity = 0, entry = 0, bid = 0, ask = 0, last = 0, beta = 1;
    std::int64_t ticks = 0;
    double mid = 0, spread_bps = 0, value = 0, pnl = 0, fx = 1, value_home = 0, pnl_home = 0, hedge = 0, over = 0;
};
struct book {
    std::uint8_t home = 0;
    double usd_per[5] = {0.66, 1.0, 1.08, 0.0067, 1.27};
    double hedge_ratio = 0.5, benchmark_entry = 7000, benchmark = 7000;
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
    p.over = p.pnl_home - p.beta * (b.benchmark / b.benchmark_entry - 1) * p.quantity * p.entry * p.fx;
}
position opening(std::int64_t id)
{
    position p;
    p.security = id;
    p.ccy = static_cast<std::uint8_t>(id % 5);
    p.quantity = 100.0 * static_cast<double>(1 + id % 7);
    p.entry = p.bid = p.ask = p.last = 20.0 + static_cast<double>(id % 180);
    return p;
}
void quote(position& p, double px)
{
    p.bid = px - 0.01;
    p.ask = px + 0.01;
    p.last = px;
    ++p.ticks;
}

constexpr std::int64_t rows = 2000;

// ---- the four tables, with one interface -------------------------------------------------------------------------

struct ours {
    static constexpr const char* name = "concurrent_table";
    concurrent_table<position, std::int64_t, book> t{{.derive = value_position}};
    std::vector<table_handle> h;
    ours()
    {
        for (std::int64_t i = 0; i < rows; ++i)
            h.push_back(*t.upsert(i, opening(i)));
    }
    void tick(std::int64_t id, double px) { t.update(h[static_cast<std::size_t>(id)], [px](position& p) { quote(p, px); }); }
    position read(std::int64_t id) const { return t.read(h[static_cast<std::size_t>(id)]); }
    void set_book(const book& b) { t.set_params(b); }
    book the_book() const { return t.params(); }
};

struct one_mutex {
    static constexpr const char* name = "one mutex, unordered_map";
    mutable std::mutex m;
    std::unordered_map<std::int64_t, position> t;
    book b;
    one_mutex()
    {
        for (std::int64_t i = 0; i < rows; ++i) {
            t[i] = opening(i);
            value_position(t[i], b);
        }
    }
    void tick(std::int64_t id, double px)
    {
        std::lock_guard<std::mutex> lock(m);
        position& p = t.find(id)->second;
        quote(p, px);
        value_position(p, b);
    }
    position read(std::int64_t id) const
    {
        std::lock_guard<std::mutex> lock(m);
        return t.find(id)->second;
    }
    void set_book(const book& now)
    {
        std::lock_guard<std::mutex> lock(m);
        b = now;
        for (auto& [id, p] : t)
            value_position(p, b);
    }
    book the_book() const
    {
        std::lock_guard<std::mutex> lock(m);
        return b;
    }
};

struct shared {
    static constexpr const char* name = "shared_mutex, unordered_map";
    mutable std::shared_mutex m;
    std::unordered_map<std::int64_t, position> t;
    book b;
    shared()
    {
        for (std::int64_t i = 0; i < rows; ++i) {
            t[i] = opening(i);
            value_position(t[i], b);
        }
    }
    void tick(std::int64_t id, double px)
    {
        std::unique_lock<std::shared_mutex> lock(m);
        position& p = t.find(id)->second;
        quote(p, px);
        value_position(p, b);
    }
    position read(std::int64_t id) const
    {
        std::shared_lock<std::shared_mutex> lock(m);
        return t.find(id)->second;
    }
    void set_book(const book& now)
    {
        std::unique_lock<std::shared_mutex> lock(m);
        b = now;
        for (auto& [id, p] : t)
            value_position(p, b);
    }
    book the_book() const
    {
        std::shared_lock<std::shared_mutex> lock(m);
        return b;
    }
};

struct row_mutexes {
    static constexpr const char* name = "a mutex for each row";
    struct alignas(64) slot {
        mutable std::mutex m;
        position p;
    };
    std::vector<slot> t{static_cast<std::size_t>(rows)};
    mutable std::shared_mutex book_mutex;           // a quote reads the book; a column update writes it
    book b;
    row_mutexes()
    {
        for (std::int64_t i = 0; i < rows; ++i) {
            t[static_cast<std::size_t>(i)].p = opening(i);
            value_position(t[static_cast<std::size_t>(i)].p, b);
        }
    }
    void tick(std::int64_t id, double px)
    {
        std::shared_lock<std::shared_mutex> shared_book(book_mutex);
        slot& s = t[static_cast<std::size_t>(id)];
        std::lock_guard<std::mutex> lock(s.m);
        quote(s.p, px);
        value_position(s.p, b);
    }
    position read(std::int64_t id) const
    {
        const slot& s = t[static_cast<std::size_t>(id)];
        std::lock_guard<std::mutex> lock(s.m);
        return s.p;
    }
    void set_book(const book& now)
    {
        std::unique_lock<std::shared_mutex> whole(book_mutex);     // no quote runs while the column changes
        b = now;
        for (slot& s : t) {
            std::lock_guard<std::mutex> lock(s.m);
            value_position(s.p, b);
        }
    }
    book the_book() const
    {
        std::shared_lock<std::shared_mutex> lock(book_mutex);
        return b;
    }
};

// ---- the runs ----------------------------------------------------------------------------------------------------

int failures = 0;

template <typename Table>
void verify(const Table& table, std::int64_t ticks_sent, const char* what)
{
    const book b = table.the_book();
    std::int64_t ticks = 0;
    bool derived = true;
    for (std::int64_t i = 0; i < rows; ++i) {
        const position p = table.read(i);
        ticks += p.ticks;
        position again = p;
        value_position(again, b);
        derived = derived && again.pnl_home == p.pnl_home && again.hedge == p.hedge && again.over == p.over;
    }
    if (ticks != ticks_sent || !derived) {
        std::printf("FAIL: %s, %s: %lld quotes of %lld; rows as derived: %s\n", Table::name, what,
                    static_cast<long long>(ticks), static_cast<long long>(ticks_sent), derived ? "yes" : "no");
        ++failures;
    }
}

// Quotes a second from `writers` threads. one_row: every thread on the same row.
template <typename Table>
double quotes(int writers, bool one_row, int each)
{
    Table table;
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (int w = 0; w < writers; ++w)
        threads.emplace_back([&, w] {
            while (!go.load(std::memory_order_acquire)) {
            }
            for (int i = 0; i < each; ++i) {
                const std::int64_t id = one_row ? 7 : (static_cast<std::int64_t>(i) * 7919 + w * 499) % rows;
                table.tick(id, 20.0 + static_cast<double>(i % 1000) * 0.01);
            }
        });
    const auto t0 = clock_type::now();
    go = true;
    for (auto& t : threads)
        t.join();
    const double took = std::chrono::duration<double>(clock_type::now() - t0).count();
    verify(table, static_cast<std::int64_t>(writers) * each, one_row ? "one row" : "many rows");
    return static_cast<double>(writers) * each / took;
}

struct mixed {
    double writes = 0, reads = 0;
};
// Quotes and reads together, for a fixed time
template <typename Table>
mixed quotes_and_reads(int writers, int readers)
{
    Table table;
    std::atomic<bool> go{false}, stop{false};
    std::atomic<std::int64_t> written{0}, read{0};
    std::vector<std::thread> threads;
    for (int w = 0; w < writers; ++w)
        threads.emplace_back([&, w] {
            while (!go.load(std::memory_order_acquire)) {
            }
            std::int64_t n = 0;
            for (std::int64_t i = 0; !stop.load(std::memory_order_relaxed); ++i, ++n)
                table.tick((i * 7919 + w * 499) % rows, 20.0 + static_cast<double>(i % 1000) * 0.01);
            written += n;
        });
    for (int r = 0; r < readers; ++r)
        threads.emplace_back([&, r] {
            while (!go.load(std::memory_order_acquire)) {
            }
            std::int64_t n = 0;
            double sum = 0;
            for (std::int64_t i = 0; !stop.load(std::memory_order_relaxed); ++i, ++n)
                sum += table.read((i * 104729 + r * 31) % rows).pnl_home;
            read += n + (sum != sum ? 1 : 0);
        });
    const auto t0 = clock_type::now();
    go = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    stop = true;
    for (auto& t : threads)
        t.join();
    const double took = std::chrono::duration<double>(clock_type::now() - t0).count();
    verify(table, written.load(), "quotes and reads");
    return mixed{static_cast<double>(written.load()) / took, static_cast<double>(read.load()) / took};
}

struct column {
    double ns_a_row = 0;                            // the column update itself
    double quotes_meanwhile = 0;                    // a second, from the quote threads beside it
    double worst_quote_us = 0;                      // the longest any one quote took while columns changed
};
// Column updates, alone or with quote threads beside them
template <typename Table>
column column_updates(int writers)
{
    Table table;
    std::atomic<bool> go{false}, stop{false};
    std::atomic<std::int64_t> written{0}, worst_ns{0};
    std::vector<std::thread> threads;
    for (int w = 0; w < writers; ++w)
        threads.emplace_back([&, w] {
            while (!go.load(std::memory_order_acquire)) {
            }
            std::int64_t n = 0, worst = 0;
            for (std::int64_t i = 0; !stop.load(std::memory_order_relaxed); ++i, ++n) {
                const auto a = clock_type::now();
                table.tick((i * 7919 + w * 499) % rows, 20.0 + static_cast<double>(i % 1000) * 0.01);
                worst = std::max<std::int64_t>(worst, std::chrono::duration_cast<std::chrono::nanoseconds>(clock_type::now() - a).count());
            }
            written += n;
            std::int64_t seen = worst_ns.load();
            while (seen < worst && !worst_ns.compare_exchange_weak(seen, worst)) {
            }
        });
    constexpr int updates = 300;
    go = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const auto t0 = clock_type::now();
    book b;
    for (int i = 0; i < updates; ++i) {
        b.home = static_cast<std::uint8_t>(i % 5);
        b.hedge_ratio = 0.3 + 0.001 * i;
        table.set_book(b);
    }
    const double took = std::chrono::duration<double>(clock_type::now() - t0).count();
    stop = true;
    for (auto& t : threads)
        t.join();
    verify(table, written.load(), "column updates");
    return column{took * 1e9 / updates / rows, static_cast<double>(written.load()) / (took + 0.02),
                  static_cast<double>(worst_ns.load()) / 1e3};
}

template <typename Table>
void run()
{
    std::printf("%-28s", Table::name);
    for (int writers : {1, 2, 4, 8})
        std::printf(" %7.1f", quotes<Table>(writers, false, 2'000'000 / writers) / 1e6);
    std::printf("   %7.1f", quotes<Table>(8, true, 250'000) / 1e6);
    const mixed m = quotes_and_reads<Table>(4, 4);
    std::printf("   %6.1f /%7.1f", m.writes / 1e6, m.reads / 1e6);
    const column alone = column_updates<Table>(0), busy = column_updates<Table>(4);
    std::printf("   %6.1f   %6.1f /%5.1f /%8.0f\n", alone.ns_a_row, busy.ns_a_row, busy.quotes_meanwhile / 1e6, busy.worst_quote_us);
}

} // namespace

int main()
{
    std::printf("2,000 positions of 18 columns (%zu bytes), 9 derived. Millions a second unless it says otherwise. %u threads here.\n\n",
                sizeof(position), std::thread::hardware_concurrency());
    std::printf("%-28s %31s   %7s   %15s   %6s   %s\n", "", "quotes, threads on many rows", "8 on", "4 write, 4 read", "column",
                "column with 4 quote threads:");
    std::printf("%-28s %7s %7s %7s %7s   %7s   %6s /%7s   %6s   %s\n", "", "1", "2", "4", "8", "one row", "quotes", "reads",
                "ns/row", "ns/row / quotes / worst quote, us");
    run<ours>();
    run<row_mutexes>();
    run<shared>();
    run<one_mutex>();
    if (failures != 0) {
        std::printf("\n%d run(s) failed their check\n", failures);
        return 1;
    }
    std::printf("\nEvery run checked: no quote lost, every row derived with the last book.\n");
    return 0;
}
