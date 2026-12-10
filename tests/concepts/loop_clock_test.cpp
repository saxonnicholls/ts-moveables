//
//  loop_clock_test.cpp (concepts)
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the concept form of the loop's clock (concepts/loop_clock.hpp): the trait and the concept
//  accept the interface, the three shipped clocks and two no-vtable models, tell a clock that takes a waker from one
//  that does not, and refuse members that are nearly right; the conformance kit passes each model as itself and
//  reports a clock that goes backwards, two that answer block_for wrongly and one that moves without waking the loop.
//

#include "../test_helpers.hpp"

#include <chrono>

#include "../support/loop_clock_models.hpp"

namespace {

using namespace loop_clock_tests;
using namespace std::chrono_literals;

static_assert(is_loop_clock_like_v<ahead_clock> && is_loop_clock_like_v<step_clock> &&
              is_loop_clock_like_v<loop_clock> && is_loop_clock_like_v<steady_clock_source> &&
              is_loop_clock_like_v<manual_clock> && is_loop_clock_like_v<scaled_clock>);
static_assert(!is_loop_clock_like_v<not_const_now> && !is_loop_clock_like_v<throwing_block_for> &&
              !is_loop_clock_like_v<int_block_for> && !is_loop_clock_like_v<int>);
// set_waker is optional: a clock that follows real time leaves it out
static_assert(!is_loop_clock_waking_v<ahead_clock> && is_loop_clock_waking_v<step_clock> &&
              is_loop_clock_waking_v<manual_clock>);
#if TS_MOVEABLES_HAS_CONCEPTS
static_assert(loop_clock_like<ahead_clock> && loop_clock_like<step_clock> && loop_clock_like<manual_clock> &&
              !loop_clock_like<throwing_block_for> && !loop_clock_like<int_block_for>);
#endif

// A template over the concept where there are concepts, and over any type where there are not
template <TS_MOVEABLES_LOOP_CLOCK Clock>
long long constrained_block(const Clock& c) { return c.block_for(c.now()); }

void test_models_as_themselves()
{
    ahead_clock ahead;
    auto f = check_loop_clock(ahead);
    print(f);
    assert(f.empty());
    assert(constrained_block(ahead) == 0);

    step_clock step;
    f = check_loop_clock(step, [&] { step.advance(1s); });
    print(f);
    assert(f.empty());
    assert(step.now() == time_point(1s));

    faulty_clock sound(clock_fault::none);
    f = check_loop_clock(sound, [&] { sound.advance(1s); });
    print(f);
    assert(f.empty());
    pass("loop clock concept: no-vtable models pass the kit as themselves, with a waker and without");
}

void test_kit_catches_a_broken_clock()
{
    for (const clock_fault fault : {clock_fault::backwards, clock_fault::below_minus_one,
                                    clock_fault::waits_for_the_past, clock_fault::never_wakes}) {
        faulty_clock c(fault);
        const auto f = check_loop_clock(c, [&] { c.advance(1s); });
        assert(!f.empty());
    }
    // Without a command the kit cannot see a missing wake, and says nothing about it
    faulty_clock quiet(clock_fault::never_wakes);
    assert(check_loop_clock(quiet).empty());
    // A clock that is moved on command and takes no waker is reported
    ahead_clock ahead;
    assert(check_loop_clock(ahead, [] {}).size() == 1);
    pass("loop clock kit: time going backwards, a block_for below -1, a wait for a due deadline and a move "
         "without a wake are all reported");
}

} // namespace

void run_loop_clock_concept_tests()
{
    test_models_as_themselves();
    test_kit_catches_a_broken_clock();
}
