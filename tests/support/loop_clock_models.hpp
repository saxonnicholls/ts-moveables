//
//  loop_clock_models.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Test models of loop_clock_like shared by tests/concepts/loop_clock_test.cpp and
//  tests/interfaces/loop_clock_test.cpp: two working ones with no vtable (one follows real time and takes no waker,
//  one moves on command), two that are nearly right (the trait must refuse them), and one with a fault to choose (the
//  conformance kit must catch each).
//

#ifndef ts_moveables_tests_loop_clock_models_hpp
#define ts_moveables_tests_loop_clock_models_hpp

#include <chrono>
#include <functional>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include "../../TSMoveables/concepts/loop_clock.hpp"
#include "../../TSMoveables/interfaces/loop_clock_conformance.hpp"

namespace loop_clock_tests {

using namespace snicholls;
using time_point = std::chrono::steady_clock::time_point;

// Real time, an hour ahead. Nothing moves it on command, so it has no set_waker: the optional member left out.
struct ahead_clock {
    time_point now() const noexcept { return std::chrono::steady_clock::now() + std::chrono::hours(1); }
    long long block_for(time_point until) const noexcept
    {
        const auto ms = std::chrono::ceil<std::chrono::milliseconds>(until - now()).count();
        return ms < 0 ? 0 : ms;
    }
};

// Time that moves only when told, with no vtable and no base: it keeps the waker it is given and calls it
class step_clock {
public:
    time_point now() const noexcept { return t_; }
    long long block_for(time_point) const noexcept { return 0; }
    void set_waker(std::function<void()> wake) { wake_ = std::move(wake); }
    void advance(std::chrono::nanoseconds d)
    {
        t_ += d;
        if (wake_)
            wake_();
    }

private:
    time_point t_{};
    std::function<void()> wake_;
};

// Nearly right: now() is not const, and block_for may throw
struct not_const_now {
    time_point now() noexcept { return {}; }
    long long block_for(time_point) const noexcept { return 0; }
};
struct throwing_block_for {
    time_point now() const noexcept { return {}; }
    long long block_for(time_point) const { return 0; }
};
// Nearly right: milliseconds as an int
struct int_block_for {
    time_point now() const noexcept { return {}; }
    int block_for(time_point) const noexcept { return 0; }
};

// A clock that moves on command, with one thing wrong
enum class clock_fault { none, backwards, below_minus_one, waits_for_the_past, never_wakes };

class faulty_clock {
public:
    explicit faulty_clock(clock_fault f) : fault_(f) {}

    time_point now() const noexcept
    {
        if (fault_ == clock_fault::backwards)
            t_ -= std::chrono::nanoseconds(1);
        return t_;
    }
    long long block_for(time_point until) const noexcept
    {
        if (fault_ == clock_fault::below_minus_one)
            return -5;
        if (fault_ == clock_fault::waits_for_the_past)
            return 1000;
        return until > t_ ? -1 : 0;                 // nothing but advance() brings a deadline: wait to be woken
    }
    void set_waker(std::function<void()> wake) { wake_ = std::move(wake); }
    void advance(std::chrono::nanoseconds d)
    {
        t_ += d;
        if (wake_ && fault_ != clock_fault::never_wakes)
            wake_();
    }

private:
    clock_fault fault_;
    mutable time_point t_{std::chrono::hours(100)};
    std::function<void()> wake_;
};

inline void print(const std::vector<std::string>& failures)
{
    for (const auto& f : failures)
        std::cerr << "  loop clock conformance: " << f << "\n";
}

} // namespace loop_clock_tests

#endif /* ts_moveables_tests_loop_clock_models_hpp */
