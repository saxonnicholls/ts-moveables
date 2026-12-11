//
//  tests_thread_placement.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - unit tests for thread placement
//
//  The claims under test: a thread's name is set and read back, cut to what the operating system allows; pinning
//  says truthfully what happened (applied on Linux, where the affinity then reads back as asked; a hint or
//  unsupported on macOS; refused for a core that cannot exist); priority goes down and back to normal without a
//  privilege; place() reports each part separately and asks for nothing that was not requested; and placed_thread
//  places itself before it runs the function, takes arguments as std::thread does, joins when destroyed, and
//  moves.
//

#include "test_helpers.hpp"

#include "../TSMoveables/concepts/detect.hpp"

#if TS_MOVEABLES_HAS_CONCEPTS && defined(__has_include)
#if __has_include(<snicholls/core/meta/enums.hpp>)
#define TS_MOVEABLES_TEST_THREAD_PLACEMENT 1
#endif
#endif

#if defined(TS_MOVEABLES_TEST_THREAD_PLACEMENT)

#include "../TSMoveables/concurrent/thread_placement.hpp"

#include <atomic>
#include <string>
#include <thread>
#include <vector>

using namespace snicholls;

namespace {

void test_thread_name_round_trips()
{
    std::thread th([] {
        assert(this_thread::set_name("quote-feed") == placement_outcome::applied);
        assert(this_thread::name() == "quote-feed");

        // longer than any system allows on Linux: cut, not refused
        const std::string longer = "a-thread-name-longer-than-fifteen-characters";
        assert(this_thread::set_name(longer) == placement_outcome::applied);
        const std::string got = this_thread::name();
        assert(!got.empty() && longer.compare(0, got.size(), got) == 0);
#if defined(__linux__)
        assert(got.size() == 15);
#endif
    });
    th.join();
    pass("thread_name_round_trips");
}

void test_thread_pin_says_what_happened()
{
    std::thread th([] {
        assert(this_thread::pin(-1) == placement_outcome::refused);
        assert(this_thread::pin(std::vector<int>{}) == placement_outcome::refused);
        assert(this_thread::pin(std::vector<int>{0, -3}) == placement_outcome::refused);
#if defined(__linux__)
        // A container may be confined to some cores: pin to one this thread is allowed
        const std::vector<int> allowed = this_thread::affinity();
        assert(!allowed.empty());
        const int core = allowed.back();
        assert(this_thread::pin(core) == placement_outcome::applied);
        assert(this_thread::affinity() == std::vector<int>{core});
        for (int i = 0; i != 100; ++i) {
            std::this_thread::yield();
            assert(this_thread::current_core() == core);
        }
        assert(this_thread::pin(allowed) == placement_outcome::applied);        // and back to all of them
        assert(this_thread::affinity() == allowed);
        assert(this_thread::pin(100000) == placement_outcome::refused);         // no such core
#elif defined(__APPLE__)
        const placement_outcome o = this_thread::pin(0);
        assert(o == placement_outcome::hint || o == placement_outcome::unsupported);
        assert(this_thread::affinity().empty() && this_thread::current_core() == -1);
#elif defined(_WIN32)
        assert(this_thread::pin(0) == placement_outcome::applied);
        assert(this_thread::current_core() == 0);
#else
        assert(this_thread::pin(0) == placement_outcome::unsupported);
#endif
    });
    th.join();
    assert(core_count() >= 1);
    pass("thread_pin_says_what_happened");
}

void test_thread_priority_goes_down_and_back()
{
    std::thread th([] {
        // Lower never needs a privilege
        assert(this_thread::set_priority(thread_priority::low) == placement_outcome::applied);
        assert(this_thread::set_priority(thread_priority::background) == placement_outcome::applied);
#if defined(__linux__)
        // Back up needs CAP_SYS_NICE or a nice limit: applied or refused, and never anything else
        const placement_outcome up = this_thread::set_priority(thread_priority::normal);
        assert(up == placement_outcome::applied || up == placement_outcome::refused);
        const placement_outcome rt = this_thread::set_priority(thread_priority::realtime);
        assert(rt == placement_outcome::applied || rt == placement_outcome::refused);
        if (rt == placement_outcome::applied)
            assert(this_thread::set_priority(thread_priority::low) == placement_outcome::applied);
#elif defined(__APPLE__)
        assert(this_thread::set_priority(thread_priority::normal) == placement_outcome::applied);
        assert(this_thread::set_priority(thread_priority::high) == placement_outcome::applied);
        assert(this_thread::set_priority(thread_priority::realtime) == placement_outcome::hint);
#elif defined(_WIN32)
        assert(this_thread::set_priority(thread_priority::normal) == placement_outcome::applied);
        assert(this_thread::set_priority(thread_priority::high) == placement_outcome::applied);
#endif
    });
    th.join();
    // their names, from the enumerations themselves
    static_assert(enum_name(thread_priority::realtime) == "realtime");
    static_assert(enum_name(placement_outcome::hint) == "hint");
    pass("thread_priority_goes_down_and_back");
}

void test_place_reports_each_part()
{
    std::thread th([] {
        // nothing asked for: nothing done, everything "applied"
        const placement_report none = this_thread::place({});
        assert(none.all_applied() && none.detail.empty());

        const placement_report named = this_thread::place({"placed"});
        assert(named.name_applied() && named.all_applied());
        assert(this_thread::name() == "placed");

        const placement_report all = this_thread::place({"placed-low", {0}, thread_priority::low});
        assert(all.name_applied() && all.priority_applied());
#if defined(__APPLE__)
        assert(!all.cores_applied() && !all.all_applied());
        assert(all.detail.find("cores: ") == 0);                 // the one part that was not, and why
#endif
        const placement_report bad = this_thread::place({"", {-1}});
        assert(bad.cores == placement_outcome::refused && bad.detail == "cores: refused");
    });
    th.join();
    pass("place_reports_each_part");
}

struct worker {
    std::atomic<int> total{0};
    void add(int a, int b) { total.fetch_add(a + b); }
};

void test_placed_thread_is_a_thread_that_places_itself()
{
    std::string seen;
    {
        placed_thread t({"placed-thread"}, [&seen] { seen = this_thread::name(); });
        assert(t.joinable());
        assert(t.report().name_applied());                        // known before the function has finished
    }                                                             // joined here
    assert(seen == "placed-thread");

    // arguments as std::thread takes them: values, references, member functions
    worker w;
    int by_reference = 0;
    {
        placed_thread a({"adder"}, &worker::add, &w, 2, 3);
        placed_thread b([](int& out, int v) { out = v; }, std::ref(by_reference), 7);
        assert(b.report().all_applied());                         // no placement: nothing to report
    }
    assert(w.total.load() == 5 && by_reference == 7);

    // moveable, and a holder needs no destructor of its own
    struct holder {
        placed_thread thread;
    };
    std::atomic<int> ran{0};
    {
        holder h{placed_thread({"held"}, [&ran] { ran.fetch_add(1); })};
        holder moved = std::move(h);
        assert(!h.thread.joinable() && moved.thread.joinable());
        placed_thread empty;
        assert(!empty.joinable());
        empty = std::move(moved.thread);                          // move assignment joins nothing it should not
        assert(empty.joinable());
        std::vector<placed_thread> many;
        for (int i = 0; i != 8; ++i)
            many.emplace_back(thread_placement{"many"}, [&ran] { ran.fetch_add(1); });
    }
    assert(ran.load() == 9);
    assert(placed_thread::hardware_concurrency() == std::thread::hardware_concurrency());
    pass("placed_thread_is_a_thread_that_places_itself");
}

} // namespace

void run_thread_placement_tests()
{
    test_thread_name_round_trips();
    test_thread_pin_says_what_happened();
    test_thread_priority_goes_down_and_back();
    test_place_reports_each_part();
    test_placed_thread_is_a_thread_that_places_itself();
}

#else

void run_thread_placement_tests() {}

#endif
