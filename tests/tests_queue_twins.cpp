//
//  tests_queue_twins.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the fastest bounded queue for a use case (concurrent/queue_twins.hpp):
//    - what is chosen for the standard requests, at compile time (a type) and at run time (a key), recorded here so
//      that a new queue or a changed rank shows up as a reviewed difference;
//    - a request no queue meets is refused, and twin_explain says why;
//    - every bound queue, made by name, keeps the bounded_queue contract (the conformance kit).
//  C++20 (core's twin headers); an empty test under C++17.
//

#include "test_helpers.hpp"

#include "../TSMoveables/concepts/detect.hpp"

#if TS_MOVEABLES_HAS_CONCEPTS

#include <cstdint>
#include <memory>
#include <string_view>
#include <type_traits>

#include "../TSMoveables/concurrent/queue_twins.hpp"
#include "../TSMoveables/interfaces/bounded_queue_conformance.hpp"

using namespace snicholls;

namespace {

using qc = queue_capability;

// The standard requests, and what each chooses
static_assert(std::is_same_v<selected_queue_t<int, queue_request{}>, circular_buffer<int>>);
static_assert(std::is_same_v<selected_queue_t<int, queue_request{.needs = {qc::throughput}}>, circular_buffer<int>>);
static_assert(std::is_same_v<selected_queue_t<int, queue_request{.needs = {qc::low_latency}}>,
                             circular_buffer<int, 0, spsc_layout::low_latency>>);
static_assert(std::is_same_v<selected_queue_t<int, queue_request{.needs = {qc::many_producers}}>, mpmc_queue<int>>);
static_assert(std::is_same_v<selected_queue_t<int, queue_request{.needs = {qc::many_consumers}}>, mpmc_queue<int>>);
static_assert(std::is_same_v<selected_queue_t<int, queue_request{.needs = {qc::native_wait}}>, mpmc_queue<int>>);
static_assert(queue_twins<int>::default_name == "compact");

void test_selection_at_run_time()
{
    using twins = queue_twins<std::int64_t>;
    auto key = twin_select<twins>(queue_request{.needs = {qc::low_latency}});
    assert(key.is_ok() && (*key).second == "low_latency");
    key = twin_select<twins>(queue_request{.needs = {qc::many_producers, qc::many_consumers}});
    assert(key.is_ok() && (*key).second == "mpmc");

    // nobody is both many-producer and laid out for latency: refused, and explained
    auto none = twin_select<twins>(queue_request{.needs = {qc::many_producers, qc::low_latency}});
    assert(!none.is_ok() && none.unwrap_err().code == twin_errc::no_candidate);
    for (const auto& c : twin_explain<twins>(queue_request{.needs = {qc::many_producers, qc::low_latency}}))
        assert(c.verdict != twin_verdict::chosen);

    pass("queue twins: the standard requests choose compact, low_latency and mpmc; an impossible one is refused");
}

void test_every_bound_queue_keeps_the_contract()
{
    for (std::string_view name : queue_twins<std::int64_t>::names) {
        auto f = check_bounded_queue([name](auto element, std::size_t) {
            auto made = queue_twins<typename decltype(element)::type>::make(name);
            assert(made.is_ok());
            return std::move(made).unwrap();
        });
        for (const auto& line : f)
            std::fprintf(stderr, "  queue twin %.*s: %s\n", int(name.size()), name.data(), line.c_str());
        assert(f.empty());
    }
    auto q = queue_twins<std::int64_t>::make("low_latency");
    assert(q.is_ok() && (*q)->capacity() == 1024 && (*q)->roles() == spsc_roles);
    assert(!queue_twins<std::int64_t>::make("fastest").is_ok());
    pass("queue twins: every bound queue, made by name, keeps the bounded_queue contract");
}

} // namespace

void run_queue_twins_tests()
{
    test_selection_at_run_time();
    test_every_bound_queue_keeps_the_contract();
}

#else

void run_queue_twins_tests() {}

#endif
