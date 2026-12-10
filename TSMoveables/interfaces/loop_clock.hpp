//
//  interfaces/loop_clock.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  The event loop's sense of time as an interface: what event_loop::set_clock takes. event/clock.hpp explains why a
//  clock answers two questions and not one, and ships the implementations (steady_clock_source, manual_clock,
//  scaled_clock); it includes this header, so including it is still enough.
//
//    now()        what time it is, in the loop's timeline
//    block_for()  how long the poller may sleep in real time, waiting for a deadline in the loop's timeline
//    set_waker()  the loop's way of being told that the clock moved on command
//
//  The concept twin is concepts/loop_clock.hpp, with the adapters between the two forms;
//  interfaces/loop_clock_conformance.hpp is the kit that checks an implementation of either form.
//
//  C++17.
//

#ifndef interfaces_loop_clock_hpp
#define interfaces_loop_clock_hpp

#include <chrono>
#include <functional>
#include <utility>

namespace snicholls {

// The loop's clock. time_point keeps steady_clock's representation so the
// timer heap and every public signature are unchanged - what varies is who
// decides what the number means.
class loop_clock {
public:
    using time_point = std::chrono::steady_clock::time_point;
    using duration   = std::chrono::nanoseconds;

    virtual ~loop_clock() = default;

    virtual time_point now() const noexcept = 0;

    // Real milliseconds the poller may block while the next deadline sits at
    // `until` in this clock's timeline. -1 means "block indefinitely", 0 means
    // "do not block".
    virtual long long block_for(time_point until) const noexcept = 0;

    // The loop installs a waker here, so a clock that only moves on command can
    // say so. Without it, advance() would leave the loop asleep in the poller
    // until something unrelated woke it - the timer would be due and nobody
    // would look.
    virtual void set_waker(std::function<void()> wake) { waker_ = std::move(wake); }

protected:
    void wake() const
    {
        if (waker_)
            waker_();
    }

private:
    std::function<void()> waker_;
};

} // namespace snicholls

#endif /* interfaces_loop_clock_hpp */
