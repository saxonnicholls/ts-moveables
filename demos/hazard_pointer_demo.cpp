//
//  hazard_pointer_demo.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - hazard pointers at work, eight ways, each with its throughput:
//
//    1. A routing table that is replaced while it is being read (the C++26 interface: hazard_pointer_obj_base,
//       make_hazard_pointer). Readers never block and never see a table that has been freed.
//    2. A pipeline: producers, a michael_scott_queue of jobs, workers, a queue of results, and a treiber_stack as
//       the pool the job buffers come from and go back to. The pipeline is a plain struct with no special
//       members, built in one place and moved to where it runs.
//    3. Where reclamation runs: the same queue workload with each thread scanning for itself (scan_on_retire) and
//       with a dedicated reclaimer thread (hand_over_batches), with the worst single pop each way.
//    4. A hazard pointer made on one thread and handed to another, still protecting what it protected.
//    5. A session table (lock_free_hash_map): sessions log in and out and their request counts are bumped while
//       requests look them up, and the table grows from 16 buckets to thousands without stopping anybody.
//    6. One side of an order book (harris_michael_list): price levels come and go near the touch while a reader
//       walks the book in price order.
//    7. Settings behind the atomic smart pointers: a moveable_atomic_unique_ptr read by four threads while two
//       others change it with update(), and the same through a moveable_atomic_shared_ptr with load() and with
//       protect(). The service that holds them is a plain struct, moved after it is built.
//    8. A timer queue (lock_free_skip_list): four threads schedule timers and cancel some of them while one thread
//       takes whichever is due next. Deadlines come out in order and every timer is fired or cancelled, once.
//
//  Prints what it does, and exits non-zero if a reader sees a broken table, a job is lost or repeated, a checksum
//  is wrong, a session or a price level that should be there is missed, or anything retired is not reclaimed.
//
//      make demo-hazard
//

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include "concurrent/harris_michael_list.hpp"
#include "concurrent/hazard_pointer.hpp"
#include "concurrent/lock_free_hash_map.hpp"
#include "concurrent/lock_free_skip_list.hpp"
#include "concurrent/michael_scott_queue.hpp"
#include "concurrent/treiber_stack.hpp"
#include "moveable/atomic_smart_ptr.hpp"

using namespace snicholls;
using clock_type = std::chrono::steady_clock;

namespace {

double seconds_since(clock_type::time_point t0)
{
    return std::chrono::duration<double>(clock_type::now() - t0).count();
}

int failures = 0;
void expect(bool ok, const char* what)
{
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

// ---- 1. a routing table replaced under its readers ------------------------------------------------------------

std::atomic<int> tables_alive{0};

struct routing_table : hazard_pointer_obj_base<routing_table> {
    std::uint64_t version = 0;
    std::uint32_t next_hop[64];
    std::uint64_t checksum = 0;                 // of the hops: a table half-written or freed does not add up

    explicit routing_table(std::uint64_t v) : version(v)
    {
        for (std::uint32_t i = 0; i < 64; ++i) {
            next_hop[i] = std::uint32_t(v * 2654435761u + i);
            checksum += next_hop[i];
        }
        ++tables_alive;
    }
    ~routing_table()
    {
        checksum = 0xdead;
        --tables_alive;
    }
    bool intact() const noexcept
    {
        std::uint64_t sum = 0;
        for (std::uint32_t hop : next_hop)
            sum += hop;
        return sum == checksum;
    }
};

void hot_table()
{
    constexpr int readers = 4;
    constexpr std::uint64_t versions = 5000;
    std::atomic<routing_table*> current{new routing_table(0)};
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> lookups{0};
    std::atomic<int> broken{0}, went_back{0};

    std::vector<std::thread> threads;
    const auto t0 = clock_type::now();
    for (int r = 0; r < readers; ++r)
        threads.emplace_back([&] {
            hazard_pointer h = make_hazard_pointer();
            std::uint64_t mine = 0, last_version = 0;
            while (!stop.load(std::memory_order_relaxed)) {
                const routing_table* t = h.protect(current);
                if (!t->intact())
                    ++broken;
                if (t->version < last_version)
                    ++went_back;
                last_version = t->version;
                h.reset_protection();
                ++mine;
            }
            lookups += mine;
        });
    for (std::uint64_t v = 1; v <= versions; ++v) {
        routing_table* old = current.exchange(new routing_table(v));
        old->retire();                          // deleted once no reader holds it
        std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
    stop.store(true);
    for (auto& t : threads)
        t.join();
    const double took = seconds_since(t0);

    current.exchange(nullptr)->retire();
    default_hazard_domain::collect();
    std::printf("1. routing table: %d readers made %.1f million full-table lookups a second while it was replaced "
                "%llu times;\n   no reader saw a broken table, and %d tables remain\n",
                readers, double(lookups.load()) / took / 1e6, (unsigned long long)versions, tables_alive.load());
    expect(broken.load() == 0, "a reader saw a table that did not add up");
    expect(went_back.load() == 0, "a reader saw an older table after a newer one");
    expect(tables_alive.load() == 0, "a retired table was not reclaimed");
}

// ---- 2. a pipeline that is a plain, moveable struct -------------------------------------------------------------

struct buffer {
    std::vector<std::uint32_t> words;
};
struct job {
    std::uint64_t id = 0;
    std::unique_ptr<buffer> data;
};
struct result {
    std::uint64_t id = 0;
    std::uint64_t sum = 0;
};

// No special members: the queues and the stack move, so the pipeline does
struct pipeline {
    michael_scott_queue<job> jobs;
    michael_scott_queue<result> results;
    treiber_stack<std::unique_ptr<buffer>> pool;
    std::size_t words_per_job = 0;
};

pipeline build_pipeline(std::size_t buffers, std::size_t words)
{
    pipeline p;
    p.words_per_job = words;
    for (std::size_t i = 0; i < buffers; ++i) {
        auto b = std::make_unique<buffer>();
        b->words.resize(words);
        p.pool.push(std::move(b));
    }
    return p;
}

void run_pipeline()
{
    constexpr int producers = 2, workers = 4;
    constexpr std::uint64_t jobs_each = 100000;
    std::vector<pipeline> built;
    built.push_back(build_pipeline(256, 16));           // built here, moved into the vector, and run from there
    pipeline& p = built.front();

    std::atomic<int> producing{producers};
    std::atomic<std::uint64_t> buffers_made{0};
    std::vector<std::thread> threads;
    const auto t0 = clock_type::now();
    for (int w = 0; w < producers; ++w)
        threads.emplace_back([&, w] {
            for (std::uint64_t i = 0; i < jobs_each; ++i) {
                auto pooled = p.pool.try_pop();
                std::unique_ptr<buffer> b;
                if (pooled) {
                    b = std::move(*pooled);
                } else {                                // the pool ran dry: make one, it joins the pool later
                    b = std::make_unique<buffer>();
                    b->words.resize(p.words_per_job);
                    ++buffers_made;
                }
                const std::uint64_t id = std::uint64_t(w) * jobs_each + i;
                for (std::size_t k = 0; k < b->words.size(); ++k)
                    b->words[k] = std::uint32_t(id + k);
                p.jobs.push(job{id, std::move(b)});
            }
            --producing;
        });
    for (int w = 0; w < workers; ++w)
        threads.emplace_back([&] {
            for (;;) {
                const bool finished = producing.load() == 0;
                auto j = p.jobs.try_pop();
                if (!j) {
                    if (finished)
                        break;
                    continue;
                }
                std::uint64_t sum = 0;
                for (std::uint32_t word : j->data->words)
                    sum += word;
                p.results.push(result{j->id, sum});
                p.pool.push(std::move(j->data));        // the buffer goes back for the next job
            }
        });
    for (auto& t : threads)
        t.join();
    const double took = seconds_since(t0);

    const std::uint64_t total = std::uint64_t(producers) * jobs_each;
    std::vector<bool> seen(total, false);
    std::uint64_t count = 0, wrong = 0, repeated = 0;
    while (auto r = p.results.try_pop()) {
        ++count;
        if (seen[r->id])
            ++repeated;
        seen[r->id] = true;
        std::uint64_t want = 0;
        for (std::size_t k = 0; k < p.words_per_job; ++k)
            want += std::uint32_t(r->id + k);
        if (r->sum != want)
            ++wrong;
    }
    std::printf("2. pipeline: %llu jobs through two queues and a buffer pool at %.2f million jobs a second "
                "(%d producers, %d workers);\n   every job once, every checksum right, %llu buffers made beyond "
                "the 256 pooled\n",
                (unsigned long long)count, double(total) / took / 1e6, producers, workers,
                (unsigned long long)buffers_made.load());
    expect(count == total && repeated == 0, "a job was lost or done twice");
    expect(wrong == 0, "a checksum was wrong: a buffer was shared or reused too early");
}

// ---- 3. where reclamation runs -------------------------------------------------------------------------------

struct outcome {
    double millions_per_second = 0;
    double worst_pop_microseconds = 0;
    bool correct = false;
};

template <typename Queue, typename Attach>
outcome reclaim_run(Attach&& attach)
{
    constexpr int pairs = 2;
    constexpr int each = 400000;
    Queue q;
    auto attached = attach(q);                          // a reclaimer thread, or nothing
    (void)attached;
    std::atomic<int> producing{pairs};
    std::atomic<long long> sum{0};
    std::atomic<std::int64_t> worst_ns{0};
    std::vector<std::thread> threads;
    const auto t0 = clock_type::now();
    for (int p = 0; p < pairs; ++p)
        threads.emplace_back([&] {
            for (int i = 1; i <= each; ++i)
                q.push(i);
            --producing;
        });
    for (int c = 0; c < pairs; ++c)
        threads.emplace_back([&] {
            long long mine = 0;
            std::int64_t worst = 0;
            int out = 0;
            for (;;) {
                const bool finished = producing.load(std::memory_order_relaxed) == 0;
                const auto a = clock_type::now();
                const bool got = q.try_pop(out);
                const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(clock_type::now() - a).count();
                if (ns > worst)
                    worst = ns;
                if (got)
                    mine += out;
                else if (finished)
                    break;
            }
            sum += mine;
            std::int64_t seen = worst_ns.load();
            while (worst > seen && !worst_ns.compare_exchange_weak(seen, worst)) {
            }
        });
    for (auto& t : threads)
        t.join();
    outcome o;
    o.millions_per_second = double(pairs) * each / seconds_since(t0) / 1e6;
    o.worst_pop_microseconds = double(worst_ns.load()) / 1e3;
    o.correct = sum.load() == (long long)pairs * ((long long)each * (each + 1) / 2);
    return o;
}

void where_reclamation_runs()
{
    using scanning = michael_scott_queue<int>;
    using handing_over = michael_scott_queue<int, hazard_owned<hand_over_batches<>>>;

    const outcome inline_scan = reclaim_run<scanning>([](scanning&) { return 0; });
    const outcome dedicated = reclaim_run<handing_over>(
        [](handing_over& q) { return hazard_reclaimer<handing_over::domain_type>(q.domain()); });

    std::printf("3. where reclamation runs, the same 800,000 elements through one queue (2 producers, 2 consumers):\n"
                "   each thread scans for itself   %.2f million a second, worst pop %.0f microseconds\n"
                "   a dedicated reclaimer thread   %.2f million a second, worst pop %.0f microseconds\n"
                "   (the worst pop on a shared machine is mostly the scheduler; the choice is a template argument,\n"
                "   or any_hazard_reclamation at run time)\n",
                inline_scan.millions_per_second, inline_scan.worst_pop_microseconds, dedicated.millions_per_second,
                dedicated.worst_pop_microseconds);
    expect(inline_scan.correct && dedicated.correct, "elements were lost or repeated");
}

// ---- 4. a hazard pointer that changes threads ------------------------------------------------------------------

void handle_changes_threads()
{
    std::atomic<routing_table*> current{new routing_table(7)};

    hazard_pointer h = make_hazard_pointer();
    const routing_table* snapshot = h.protect(current);

    // The table is replaced and retired; the snapshot is still held by h
    current.exchange(new routing_table(8))->retire();
    default_hazard_domain::collect();
    const int while_held = tables_alive.load();

    bool intact_elsewhere = false;
    std::thread other([&intact_elsewhere, snapshot, held = std::move(h)]() mutable {
        intact_elsewhere = snapshot->intact() && snapshot->version == 7;   // read on a thread that never protected it
        held.reset_protection();                                            // and let go of here
    });
    other.join();
    default_hazard_domain::collect();
    const int after = tables_alive.load();

    current.exchange(nullptr)->retire();
    default_hazard_domain::collect();
    std::printf("4. a hazard pointer made on one thread and moved to another kept version 7 readable there "
                "(%d tables alive\n   while held, %d once released)\n",
                while_held, after);
    expect(h.empty(), "the moved-from hazard pointer is not empty");
    expect(intact_elsewhere, "the snapshot was not intact on the other thread");
    expect(while_held == 2 && after == 1, "the protected table was reclaimed early, or never");
    expect(tables_alive.load() == 0, "a table was left behind");
}

// ---- 5. a session table that grows under load -----------------------------------------------------------------

std::atomic<int> sessions_alive{0};

struct session {
    std::uint64_t user;
    std::uint64_t token;                        // derived from the user: a session read after it was freed is wrong
    std::atomic<std::uint64_t> requests{0};

    explicit session(std::uint64_t u) : user(u), token(u * 0x9e3779b97f4a7c15ull) { ++sessions_alive; }
    ~session()
    {
        token = 0;
        --sessions_alive;
    }
};

void session_table()
{
    constexpr std::uint64_t lasting = 20000;    // logged in for the whole run
    constexpr int servers = 4;
    constexpr int churners = 2;
    constexpr int churn_each = 60000;
    {
        lock_free_hash_map<std::uint64_t, session> sessions;
        const std::size_t buckets_before = sessions.bucket_count();
        std::atomic<bool> stop{false};
        std::atomic<std::uint64_t> served{0}, missed{0}, wrong{0};
        std::atomic<std::uint64_t> logged_in{0};

        std::vector<std::thread> threads;
        // Requests: look a lasting session up and count the request on it, in place
        for (int t = 0; t < servers; ++t)
            threads.emplace_back([&, t] {
                std::uint64_t x = std::uint64_t(t) + 1, n = 0, miss = 0, bad = 0;
                while (!stop.load(std::memory_order_relaxed)) {
                    x = x * 6364136223846793005ull + 1442695040888963407ull;
                    const std::uint64_t have = logged_in.load(std::memory_order_acquire);
                    if (have == 0)
                        continue;
                    const std::uint64_t user = (x >> 20) % have;
                    const bool found = sessions.visit(user, [&](session& s) {
                        if (s.user != user || s.token != user * 0x9e3779b97f4a7c15ull)
                            ++bad;
                        s.requests.fetch_add(1, std::memory_order_relaxed);
                    });
                    miss += found ? 0 : 1;
                    ++n;
                }
                served.fetch_add(n);
                missed.fetch_add(miss);
                wrong.fetch_add(bad);
            });
        const auto t0 = clock_type::now();
        // Logins: the lasting sessions arrive while requests are already being served, so the table grows under them
        threads.emplace_back([&] {
            for (std::uint64_t u = 0; u < lasting; ++u) {
                sessions.emplace(u, u);
                logged_in.store(u + 1, std::memory_order_release);
            }
        });
        // Short sessions: log in, log out
        for (int c = 0; c < churners; ++c)
            threads.emplace_back([&, c] {
                for (int i = 0; i < churn_each; ++i) {
                    const std::uint64_t user = 1000000ull * std::uint64_t(c + 1) + std::uint64_t(i % 4096);
                    sessions.emplace(user, user);
                    sessions.erase(user);
                }
            });
        for (std::size_t i = servers; i < threads.size(); ++i)
            threads[i].join();
        stop.store(true);
        for (int t = 0; t < servers; ++t)
            threads[std::size_t(t)].join();
        const double elapsed = seconds_since(t0);

        std::uint64_t counted = 0;
        std::size_t walked = 0;
        sessions.for_each([&](const std::uint64_t&, const session& s) {
            counted += s.requests.load();
            ++walked;
        });
        std::printf("5. a session table: %llu sessions logged in and %d short ones came and went while %d threads\n"
                    "   served %.1f million requests a second; the table grew from %zu buckets to %zu and nobody waited\n",
                    (unsigned long long)lasting, churners * churn_each, servers, double(served.load()) / elapsed / 1e6,
                    buckets_before, sessions.bucket_count());
        expect(missed.load() == 0, "a request missed a session that was logged in");
        expect(wrong.load() == 0, "a request read a session that was not its own");
        expect(sessions.size() == lasting && walked == lasting, "the sessions left are not the lasting ones");
        expect(counted == served.load(), "the request counts do not add up to the requests served");
        expect(sessions.bucket_count() > buckets_before, "the table did not grow");
    }
    expect(sessions_alive.load() == 0, "a session was left behind");
}

// ---- 6. one side of an order book -----------------------------------------------------------------------------

void order_book()
{
    constexpr int levels = 48;                  // resting levels at even prices, for the whole run
    constexpr int makers = 2;
    constexpr int each = 150000;
    harris_michael_list<int> asks;
    for (int i = 0; i < levels; ++i)
        asks.insert(10000 + 2 * i);

    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> walks{0};
    std::atomic<int> broken{0};
    // A reader walks the book from the best price up, as a quote would
    std::thread reader([&] {
        std::uint64_t n = 0;
        while (!stop.load(std::memory_order_relaxed)) {
            int previous = 0, resting = 0;
            asks.for_each([&](const int& price) {
                if (price <= previous)
                    ++broken;                   // out of order, or seen twice
                previous = price;
                if (price % 2 == 0)
                    ++resting;
            });
            if (resting != levels)
                ++broken;                       // a resting level was missed
            ++n;
        }
        walks.store(n);
    });
    const auto t0 = clock_type::now();
    std::vector<std::thread> threads;
    std::atomic<long> net{0};
    // Makers add and cancel levels at the odd prices between
    for (int m = 0; m < makers; ++m)
        threads.emplace_back([&, m] {
            std::uint32_t x = std::uint32_t(m) + 1;
            long mine = 0;
            for (int i = 0; i < each; ++i) {
                x = x * 1664525u + 1013904223u;
                const int price = 10001 + 2 * int((x >> 8) % levels);
                if ((x >> 30) & 1u)
                    mine += asks.insert(price) ? 1 : 0;
                else
                    mine -= asks.erase(price) ? 1 : 0;
            }
            net.fetch_add(mine);
        });
    for (auto& t : threads)
        t.join();
    const double elapsed = seconds_since(t0);
    stop.store(true);
    reader.join();

    long left = 0;
    asks.for_each([&](const int&) { ++left; });
    std::printf("6. an order book side: %d makers added and cancelled levels %.2f million times a second while a reader\n"
                "   walked all %d resting levels in price order %.2f million times a second\n",
                makers, double(makers) * each / elapsed / 1e6, levels, double(walks.load()) / elapsed / 1e6);
    expect(broken.load() == 0, "a walk saw the book out of order, or missed a resting level");
    expect(left == levels + net.load(), "the levels left are not the ones added and not cancelled");
}

// ---- 7. settings behind the atomic smart pointers --------------------------------------------------------------

std::atomic<int> settings_alive{0};

struct settings {
    std::uint64_t revision = 0;
    std::uint64_t limits[8] = {};
    std::uint64_t checksum = 0;

    explicit settings(std::uint64_t r) : revision(r)
    {
        for (std::uint64_t i = 0; i < 8; ++i) {
            limits[i] = r * 1000003u + i;
            checksum += limits[i];
        }
        ++settings_alive;
    }
    settings(const settings&) = delete;
    ~settings()
    {
        checksum = 0xdead;
        --settings_alive;
    }
    bool intact() const noexcept
    {
        std::uint64_t sum = 0;
        for (std::uint64_t l : limits)
            sum += l;
        return sum == checksum;
    }
};

// No special members: it moves because its members do
struct service {
    moveable_atomic_unique_ptr<settings> owned;
    moveable_atomic_shared_ptr<settings> shared;
};

// Readers call read(svc) until the writers have finished; returns millions of reads a second
template <typename Read>
double read_while_written(service& svc, Read read, std::atomic<int>& broken)
{
    constexpr int readers = 4;
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> reads{0};
    std::vector<std::thread> threads;
    for (int r = 0; r < readers; ++r)
        threads.emplace_back([&] {
            std::uint64_t n = 0;
            while (!stop.load(std::memory_order_relaxed)) {
                if (!read(svc))
                    ++broken;
                ++n;
            }
            reads.fetch_add(n);
        });
    const auto t0 = clock_type::now();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    stop.store(true);
    const double elapsed = seconds_since(t0);
    for (auto& t : threads)
        t.join();
    return double(reads.load()) / elapsed / 1e6;
}

void atomic_settings()
{
    constexpr int writers = 2;
    constexpr std::uint64_t each = 20000;
    std::atomic<int> broken{0};
    double unique_rate = 0, protect_rate = 0, load_rate = 0;
    std::uint64_t final_revision = 0;
    {
        service built{moveable_atomic_unique_ptr<settings>::make(0), std::make_shared<settings>(0)};
        service svc(std::move(built));              // moved to where it runs: the pointers went with it
        expect(!built.owned && built.shared.load() == nullptr, "the moved-from service still holds its settings");

        // Writers bump the revision with update(): read, copy, replace, and again if another writer got in first
        std::vector<std::thread> threads;
        for (int w = 0; w < writers; ++w)
            threads.emplace_back([&] {
                for (std::uint64_t i = 0; i < each; ++i) {
                    svc.owned.update([](const settings* old) { return std::make_unique<settings>(old->revision + 1); });
                    svc.shared.store(std::make_shared<settings>(i));
                }
            });
        unique_rate = read_while_written(svc, [](service& s) { return s.owned.load()->intact(); }, broken);
        protect_rate = read_while_written(svc, [](service& s) { return s.shared.protect()->intact(); }, broken);
        load_rate = read_while_written(svc, [](service& s) { return s.shared.load()->intact(); }, broken);
        for (auto& t : threads)
            t.join();
        final_revision = svc.owned.load()->revision;
    }
    moveable_atomic_unique_ptr<settings>::collect();
    std::printf("7. settings behind atomic smart pointers, 4 readers while 2 writers replace them, millions of reads a second:\n"
                "   moveable_atomic_unique_ptr::load      %.0f\n"
                "   moveable_atomic_shared_ptr::protect   %.0f   (no reference count touched)\n"
                "   moveable_atomic_shared_ptr::load      %.0f   (a shared_ptr of the reader's own)\n"
                "   update() from both writers reached revision %llu of %llu\n",
                unique_rate, protect_rate, load_rate, (unsigned long long)final_revision,
                (unsigned long long)(writers * each));
    expect(broken.load() == 0, "a reader saw settings that were freed or half-written");
    expect(final_revision == writers * each, "an update was lost");
    expect(settings_alive.load() == 0, "settings were left behind");
}

// ---- 8. a timer queue ------------------------------------------------------------------------------------------

void timer_queue()
{
    constexpr int schedulers = 4;
    constexpr std::uint64_t each = 50000;
    // Keyed by deadline, with the scheduler in the low bits so no two timers share a key
    lock_free_skip_list<std::uint64_t, std::uint64_t> timers;
    std::atomic<std::uint64_t> scheduled{0}, cancelled{0}, fired{0}, out_of_order{0};
    std::atomic<int> running{schedulers};

    // The firing thread: take the earliest timer, again and again. Nothing earlier can arrive once a scheduler
    // has moved past a deadline, so what it takes from one scheduler must come in that scheduler's order.
    std::thread firing([&] {
        std::uint64_t last_from[schedulers] = {};
        std::uint64_t n = 0, bad = 0;
        for (;;) {
            std::uint64_t key = 0;
            if (!timers.visit_first([&](const std::uint64_t& k, const std::uint64_t&) { key = k; })) {
                if (running.load() == 0 && timers.empty())
                    break;
                std::this_thread::yield();
                continue;
            }
            if (!timers.erase(key))
                continue;                           // its scheduler cancelled it first
            const std::uint64_t who = key % schedulers;
            if (key <= last_from[who])
                ++bad;
            last_from[who] = key;
            ++n;
        }
        fired.store(n);
        out_of_order.store(bad);
    });
    const auto t0 = clock_type::now();
    std::vector<std::thread> threads;
    for (int s = 0; s < schedulers; ++s)
        threads.emplace_back([&, s] {
            std::uint64_t made = 0, undone = 0;
            for (std::uint64_t i = 1; i <= each; ++i) {
                const std::uint64_t key = i * schedulers + std::uint64_t(s);       // later and later deadlines
                if (timers.emplace(key, i))
                    ++made;
                if (i % 4 == 0 && timers.erase(key))
                    ++undone;                       // cancelled before it fired
            }
            scheduled.fetch_add(made);
            cancelled.fetch_add(undone);
            --running;
        });
    for (auto& t : threads)
        t.join();
    firing.join();
    const double elapsed = seconds_since(t0);
    std::printf("8. a timer queue: %d threads scheduled %llu timers and cancelled %llu at %.2f million operations a second\n"
                "   while one thread fired the other %llu, each scheduler's in deadline order\n",
                schedulers, (unsigned long long)scheduled.load(), (unsigned long long)cancelled.load(),
                double(scheduled.load() + cancelled.load() + fired.load()) / elapsed / 1e6,
                (unsigned long long)fired.load());
    expect(scheduled.load() == schedulers * each, "a timer could not be scheduled");
    expect(fired.load() + cancelled.load() == scheduled.load(), "a timer was neither fired nor cancelled, or was both");
    expect(out_of_order.load() == 0, "timers fired out of deadline order");
    expect(timers.empty(), "timers were left in the queue");
}

} // namespace

int main()
{
    std::printf("hazard pointers: readers publish with %s\n\n",
                hazard_asymmetric() ? "a plain store (the operating system imposes the barrier at each scan)"
                                    : "a seq_cst store (this system has no process-wide barrier to ask for)");
    hot_table();
    run_pipeline();
    where_reclamation_runs();
    handle_changes_threads();
    session_table();
    order_book();
    atomic_settings();
    timer_queue();
    if (failures != 0) {
        std::printf("\n%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("\nok: nothing read after it was freed, nothing lost, nothing left behind\n");
    return 0;
}
