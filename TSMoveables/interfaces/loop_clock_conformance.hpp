//
//  interfaces/loop_clock_conformance.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  The conformance kit for a loop clock, in either form (concepts/loop_clock.hpp, or interfaces/loop_clock.hpp): the
//  semantic half of the contract, which the concept can only check syntactically. It asks what an event loop asks and
//  reports, in words, every answer that would make timers fire late, never, or out of order. No test framework: the
//  result is the list of failures, empty when the clock conforms.
//
//      auto failures = snicholls::check_loop_clock(clock);
//      auto failures = snicholls::check_loop_clock(clock, [&] { clock.advance(std::chrono::seconds(1)); });
//
//  What is checked:
//    - now() never goes backwards, read after read and across everything else the kit does
//    - block_for() answers -1 (block indefinitely), 0 (do not block) or a positive number of real milliseconds, for a
//      deadline in the past, at now() and in the future
//    - block_for() never asks the poller to wait a positive time for a deadline that is already due: that is a
//      timer fired late
//    - a clock that has set_waker accepts one
//
//  and, with a command (the second form: a callable that moves the clock so that deadlines come nearer - an advance, a
//  speed-up, a resume):
//    - the clock has set_waker, and calls the waker it was given when the command moves it: without that the loop
//      stays asleep in the poller with a timer due
//    - the command does not take now() backwards
//
//  What is not checked, because it cannot be without knowing the clock's rate: that a positive block_for() is no
//  longer than the real time to the deadline.
//
//  The kit leaves its own waker installed (it owns nothing that can dangle); event_loop::set_clock replaces it.
//
//  C++17.
//

#ifndef interfaces_loop_clock_conformance_hpp
#define interfaces_loop_clock_conformance_hpp

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#include "../concepts/loop_clock.hpp"

namespace snicholls {

namespace loop_clock_detail {

template <typename Clock, typename Command>
std::vector<std::string> check(Clock& clock, Command* command)
{
    static_assert(is_loop_clock_like_v<Clock>, "snicholls::check_loop_clock: not a loop clock");
    std::vector<std::string> failures;

    bool backwards = false;
    auto last = clock.now();
    const auto read = [&] {
        const auto t = clock.now();
        if (t < last)
            backwards = true;
        else
            last = t;
        return t;
    };
    for (int i = 0; i < 1000; ++i)
        read();

    const auto ask = [&](time_point until, const char* which, bool due) {
        const long long ms = clock.block_for(until);
        if (ms < -1)
            failures.push_back("block_for answered " + std::to_string(ms) + " for a deadline " + which +
                               ": it is -1, 0 or a number of milliseconds");
        else if (due && ms > 0)
            failures.push_back("block_for asked the poller to wait " + std::to_string(ms) + " ms for a deadline " +
                               which + ", which is already due");
        read();
    };
    ask(read() - std::chrono::hours(1), "an hour in the past", true);
    ask(read(), "at now()", true);
    ask(read() + std::chrono::hours(1), "an hour in the future", false);

    auto woken = std::make_shared<std::atomic<int>>(0);
    if constexpr (has_set_waker<Clock>::value)
        clock.set_waker([woken] { woken->fetch_add(1, std::memory_order_relaxed); });

    if (command) {
        if (!has_set_waker<Clock>::value)
            failures.push_back("the clock moves on command but has no set_waker: a loop asleep in the poller is "
                               "never told");
        const auto before = read();
        (*command)();
        if (clock.now() < before)
            failures.push_back("the command took now() backwards");
        if (has_set_waker<Clock>::value && woken->load(std::memory_order_relaxed) == 0)
            failures.push_back("the command moved the clock and the waker was not called: the loop stays asleep with "
                               "a timer due");
        ask(read() - std::chrono::hours(1), "an hour in the past (after the command)", true);
    }

    for (int i = 0; i < 1000; ++i)
        read();
    if (backwards)
        failures.push_back("now() went backwards");
    return failures;
}

} // namespace loop_clock_detail

// A clock as an event loop sees it
template <typename Clock>
std::vector<std::string> check_loop_clock(Clock& clock)
{
    return loop_clock_detail::check(clock, static_cast<void (*)()>(nullptr));
}

// The same, and that `command` (which moves the clock so that deadlines come nearer) wakes the loop
template <typename Clock, typename Command>
std::vector<std::string> check_loop_clock(Clock& clock, Command&& command)
{
    return loop_clock_detail::check(clock, &command);
}

} // namespace snicholls

#endif /* interfaces_loop_clock_conformance_hpp */
