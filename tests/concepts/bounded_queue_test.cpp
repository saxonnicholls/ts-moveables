//
//  bounded_queue_test.cpp (concepts)
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the concept form of a bounded queue (concepts/bounded_queue.hpp):
//    - the trait and the concept accept the interface, mpmc_queue and a no-vtable model, and refuse two that are
//      nearly right;
//    - is_waiting_queue_v tells a queue with waiting forms of its own from one without;
//    - the conformance kit passes mpmc_queue, circular_buffer in both layouts and the model as themselves, and reports a queue that pops last in
//      first out, one that takes one element too many, and one whose failed try_push(T&&) moves from its argument.
//

#include "../test_helpers.hpp"

#include <cstdint>
#include <memory>

#include "../../TSMoveables/concurrent/circular_buffer.hpp"
#include "../../TSMoveables/concurrent/mpmc_queue.hpp"
#include "../support/bounded_queue_models.hpp"

namespace {

using namespace bounded_queue_tests;

static_assert(is_bounded_queue_like_v<mpmc_queue<int>> && is_bounded_queue_like_v<locked_queue<int>> &&
              is_bounded_queue_like_v<bounded_queue<int>>);
static_assert(!is_bounded_queue_like_v<no_roles> && !is_bounded_queue_like_v<throwing_size> &&
              !is_bounded_queue_like_v<int>);
static_assert(is_waiting_queue_v<mpmc_queue<int>> && !is_waiting_queue_v<locked_queue<int>>);
static_assert(mpmc_queue<int>::roles() == mpmc_roles);
static_assert(is_bounded_queue_like_v<circular_buffer<int>> && is_bounded_queue_like_v<circular_buffer<int, 16>> &&
              is_bounded_queue_like_v<circular_buffer<int, 0, spsc_layout::low_latency>>);
static_assert(!is_waiting_queue_v<circular_buffer<int>> && circular_buffer<int>::roles() == spsc_roles);
#if TS_MOVEABLES_HAS_CONCEPTS
static_assert(bounded_queue_like<mpmc_queue<int>> && bounded_queue_like<locked_queue<int>> &&
              !bounded_queue_like<no_roles> && !bounded_queue_like<throwing_size>);
static_assert(waiting_queue<mpmc_queue<int>> && !waiting_queue<locked_queue<int>>);
#endif

// A template over the concept where there are concepts, and over any type where there are not
template <TS_MOVEABLES_BOUNDED_QUEUE Q>
std::size_t fill(Q& q)
{
    std::size_t n = 0;
    while (q.try_push(static_cast<typename Q::value_type>(n)))
        ++n;
    return n;
}

void test_models_as_themselves()
{
    auto f = check_bounded_queue([](auto element, std::size_t capacity) {
        return std::make_unique<mpmc_queue<typename decltype(element)::type>>(capacity);
    });
    print(f);
    assert(f.empty());

    f = check_bounded_queue([](auto element, std::size_t capacity) {
        return std::make_unique<circular_buffer<typename decltype(element)::type>>(capacity);
    });
    print(f);
    assert(f.empty());

    f = check_bounded_queue([](auto element, std::size_t capacity) {
        return std::make_unique<circular_buffer<typename decltype(element)::type, 0, spsc_layout::low_latency>>(
            capacity);
    });
    print(f);
    assert(f.empty());

    f = check_bounded_queue(locked());
    print(f);
    assert(f.empty());

    mpmc_queue<std::int64_t> q{16};
    assert(fill(q) == 16);
    locked_queue<int> l{5};
    assert(fill(l) == 5);

    pass("bounded queue concept: mpmc_queue, circular_buffer (both layouts) and a no-vtable model keep the contract");
}

void test_the_kit_catches_faults()
{
    assert(reports(check_bounded_queue(locked(fault::lifo)), "first in, first out"));
    assert(reports(check_bounded_queue(locked(fault::one_too_many)), "the queue took 9 elements; capacity() is 8"));
    assert(reports(check_bounded_queue(locked(fault::moves_on_failure)), "moved from its argument"));
    pass("bounded queue concept: the kit reports LIFO, one too many, and a failed push that moves");
}

} // namespace

void run_bounded_queue_concept_tests()
{
    test_models_as_themselves();
    test_the_kit_catches_faults();
}
