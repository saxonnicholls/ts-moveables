//
//  concepts/loop_clock.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  The concept twin of interfaces/loop_clock.hpp: the event loop's sense of time as a compile-time constraint
//  instead of a vtable.
//
//  The interface stays the right tool where the loop holds its clock: event_loop::set_clock takes a
//  shared_ptr<loop_clock>, chosen at run time. The concept serves the other side: a clock written as a plain class,
//  with no vtable and no base, that is still checked against the contract at compile time, and handed to the loop
//  through an adapter.
//
//    loop_clock_like<T>        the two questions every clock answers, with their exact types, const and noexcept:
//                                  std::chrono::steady_clock::time_point now() const noexcept;
//                                  long long block_for(std::chrono::steady_clock::time_point until) const noexcept;
//                              The interface satisfies it (asserted at the bottom), so a member changed on one side
//                              and not the other fails here.
//    is_loop_clock_like_v<T>   the same test as a C++17 trait.
//    loop_clock_adapter<Impl>  concept to interface: a loop_clock that forwards to a model, held by value, or bound
//                              to one when Impl is a reference.
//    any_loop_clock            interface to concept: a value holding a shared_ptr<loop_clock> (what the loop
//                              holds), for templates written over loop_clock_like.
//
//  set_waker is optional in the concept, because the interface gives it a default. A model that moves only on command
//  declares
//
//      void set_waker(std::function<void()> wake);
//
//  keeps what it is given, and calls it whenever it moves; loop_clock_adapter forwards to it. A model without one
//  (a clock that follows real time has nobody to wake) keeps the interface's default: the adapter stores the waker
//  and never calls it. is_loop_clock_waking_v<T> says which of the two a model is.
//
//  The concept is syntactic only. The semantics - time does not go backwards, block_for answers -1, 0 or a number of
//  real milliseconds and never asks the poller to wait for a deadline that is already due, and a clock moved on
//  command wakes the loop - are the interface's contract, and interfaces/loop_clock_conformance.hpp is the one kit
//  that checks them, for either form.
//
//  C++17 like the interface; the concept itself needs C++20 concepts.
//

#ifndef concepts_loop_clock_hpp
#define concepts_loop_clock_hpp

#include <chrono>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

#include "../event/clock.hpp"
#include "../interfaces/loop_clock.hpp"
#include "detect.hpp"

namespace snicholls {

namespace loop_clock_detail {

using time_point = std::chrono::steady_clock::time_point;

template <typename T, typename = void>
struct is_clock_like : std::false_type {};

template <typename T>
struct is_clock_like<T, std::void_t<decltype(std::declval<const T&>().now()),
                                    decltype(std::declval<const T&>().block_for(std::declval<time_point>()))>>
    : std::bool_constant<
          std::is_same_v<decltype(std::declval<const T&>().now()), time_point> &&
          noexcept(std::declval<const T&>().now()) &&
          std::is_same_v<decltype(std::declval<const T&>().block_for(std::declval<time_point>())), long long> &&
          noexcept(std::declval<const T&>().block_for(std::declval<time_point>()))> {};

template <typename T, typename = void>
struct has_set_waker : std::false_type {};

template <typename T>
struct has_set_waker<T, std::void_t<decltype(std::declval<T&>().set_waker(std::declval<std::function<void()>>()))>>
    : std::true_type {};

} // namespace loop_clock_detail

// Whether T has loop_clock's two required members: the C++17 spelling of loop_clock_like
template <typename T>
inline constexpr bool is_loop_clock_like_v = loop_clock_detail::is_clock_like<std::remove_cv_t<T>>::value;

// Whether T also takes a waker (the optional member): a clock that can move on command has to
template <typename T>
inline constexpr bool is_loop_clock_waking_v =
    is_loop_clock_like_v<T> && loop_clock_detail::has_set_waker<std::remove_cv_t<T>>::value;

#if TS_MOVEABLES_HAS_CONCEPTS
template <typename T>
concept loop_clock_like = requires(const T& t, std::chrono::steady_clock::time_point until) {
    { t.now() } noexcept -> std::same_as<std::chrono::steady_clock::time_point>;
    { t.block_for(until) } noexcept -> std::same_as<long long>;
};
#define TS_MOVEABLES_LOOP_CLOCK ::snicholls::loop_clock_like
#else
#define TS_MOVEABLES_LOOP_CLOCK typename
#endif

// Concept to interface: loop_clock implemented by forwarding to a model
template <typename Impl>
class loop_clock_adapter final : public loop_clock {
    static_assert(is_loop_clock_like_v<std::remove_reference_t<Impl>>,
                  "snicholls::loop_clock_adapter: Impl needs time_point now() const noexcept and "
                  "long long block_for(time_point) const noexcept, on std::chrono::steady_clock::time_point");

public:
    using implementation_type = std::remove_reference_t<Impl>;

    template <typename... Args, std::enable_if_t<std::is_constructible_v<Impl, Args...>, int> = 0>
    explicit loop_clock_adapter(Args&&... args) noexcept(std::is_nothrow_constructible_v<Impl, Args...>)
        : impl_(std::forward<Args>(args)...)
    {
    }

    implementation_type& implementation() noexcept { return impl_; }
    const implementation_type& implementation() const noexcept { return impl_; }

    time_point now() const noexcept override { return impl_.now(); }
    long long block_for(time_point until) const noexcept override { return impl_.block_for(until); }

    // The model's own when it has one; the interface's default (kept, never called) when it has not
    void set_waker(std::function<void()> wake) override
    {
        if constexpr (loop_clock_detail::has_set_waker<implementation_type>::value)
            impl_.set_waker(std::move(wake));
        else
            loop_clock::set_waker(std::move(wake));
    }

private:
    Impl impl_;
};

// Interface to concept: a value that models loop_clock_like by forwarding to a loop_clock it shares. It always
// holds one: there is no empty state, so a null pointer is the caller's error.
class any_loop_clock {
public:
    using time_point = loop_clock::time_point;

    explicit any_loop_clock(std::shared_ptr<loop_clock> c) noexcept : c_(std::move(c)) {}

    // Adapts and owns any model
    template <typename Impl>
    static any_loop_clock of(Impl impl)
    {
        return any_loop_clock(std::make_shared<loop_clock_adapter<Impl>>(std::move(impl)));
    }

    // What event_loop::set_clock takes
    const std::shared_ptr<loop_clock>& clock() const noexcept { return c_; }

    time_point now() const noexcept { return c_->now(); }
    long long block_for(time_point until) const noexcept { return c_->block_for(until); }
    void set_waker(std::function<void()> wake) { c_->set_waker(std::move(wake)); }

private:
    std::shared_ptr<loop_clock> c_;
};

// Each side of the twin matches the other: a member changed on one side only fails here
static_assert(is_loop_clock_waking_v<loop_clock>,
              "loop_clock no longer matches is_loop_clock_like_v in concepts/loop_clock.hpp");
static_assert(is_loop_clock_waking_v<steady_clock_source> && is_loop_clock_waking_v<manual_clock> &&
              is_loop_clock_waking_v<scaled_clock>,
              "the clocks in event/clock.hpp must model the contract");
static_assert(is_loop_clock_waking_v<any_loop_clock>, "any_loop_clock must model loop_clock_like");
#if TS_MOVEABLES_HAS_CONCEPTS
static_assert(loop_clock_like<loop_clock>, "loop_clock no longer matches loop_clock_like in concepts/loop_clock.hpp");
static_assert(loop_clock_like<steady_clock_source> && loop_clock_like<manual_clock> && loop_clock_like<scaled_clock>);
static_assert(loop_clock_like<any_loop_clock>);
#endif

} // namespace snicholls

#endif /* concepts_loop_clock_hpp */
