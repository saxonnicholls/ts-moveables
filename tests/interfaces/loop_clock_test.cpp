//
//  loop_clock_test.cpp (interfaces)
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the interface form of the loop's clock (interfaces/loop_clock.hpp) and the adapters between
//  the forms: steady_clock_source, manual_clock and scaled_clock through the conformance kit as themselves and as
//  loop_clock&, a model through loop_clock_adapter (by value and as a view, with its own set_waker and with the
//  interface's default), a loop_clock through any_loop_clock, and an event loop whose clock is a no-vtable model.
//

#include "../test_helpers.hpp"

#include <chrono>
#include <memory>

#include "../../TSMoveables/event/loop.hpp"
#include "../support/loop_clock_models.hpp"

namespace {

using namespace loop_clock_tests;
using namespace std::chrono_literals;

void test_shipped_clocks()
{
    steady_clock_source steady;
    auto f = check_loop_clock(steady);
    print(f);
    assert(f.empty());

    manual_clock manual;
    f = check_loop_clock(manual, [&] { manual.advance(1s); });
    print(f);
    assert(f.empty());
    manual_clock manual_to;
    f = check_loop_clock(manual_to, [&] { manual_to.advance_to(manual_to.now() + 1s); });
    print(f);
    assert(f.empty());

    // Running, sped up mid-run, and paused then resumed: each command wakes the loop
    scaled_clock fast(100.0);
    f = check_loop_clock(fast, [&] { fast.set_speed(200.0); });
    print(f);
    assert(f.empty());
    scaled_clock held(2.0);
    held.pause();
    f = check_loop_clock(held, [&] { held.resume(); });
    print(f);
    assert(f.empty());
    scaled_clock stopped(0.0);
    f = check_loop_clock(stopped);
    print(f);
    assert(f.empty());

    // The same clocks held as the interface, which models the concept too
    manual_clock m2;
    loop_clock& as_interface = m2;
    f = check_loop_clock(as_interface, [&] { m2.advance(1s); });
    print(f);
    assert(f.empty());
    pass("loop clock kit: steady_clock_source, manual_clock and scaled_clock pass, as themselves and through "
         "loop_clock&");
}

void test_model_through_adapters()
{
    // Concept to interface, by value: the model's own set_waker is the one the loop reaches
    loop_clock_adapter<step_clock> adapted;
    loop_clock& ci = adapted;
    auto f = check_loop_clock(ci, [&] { adapted.implementation().advance(1s); });
    print(f);
    assert(f.empty());

    // Bound to a model that lives elsewhere
    step_clock model;
    loop_clock_adapter<step_clock&> view(model);
    assert(&view.implementation() == &model);
    f = check_loop_clock(view, [&] { model.advance(1s); });
    print(f);
    assert(f.empty() && model.now() == time_point(1s));

    // A model without set_waker keeps the interface's default: accepted, kept, never called
    loop_clock_adapter<ahead_clock> real;
    loop_clock& ri = real;
    int woken = 0;
    ri.set_waker([&] { ++woken; });
    f = check_loop_clock(ri);
    print(f);
    assert(f.empty() && woken == 0);

    // Interface to concept: what the loop holds, as a value for templates over loop_clock_like
    auto shared = std::make_shared<manual_clock>();
    any_loop_clock any(shared);
    assert(any.clock() == shared);
    f = check_loop_clock(any, [&] { shared->advance(1s); });
    print(f);
    assert(f.empty());
    auto owned = any_loop_clock::of(step_clock());
    f = check_loop_clock(owned);
    print(f);
    assert(f.empty());

    // A broken model is still broken through the adapter
    loop_clock_adapter<faulty_clock> broken(clock_fault::never_wakes);
    assert(!check_loop_clock(broken, [&] { broken.implementation().advance(1s); }).empty());

    pass("loop clock kit: a no-vtable model passes through loop_clock_adapter (value and view), and a loop_clock "
         "through any_loop_clock");
}

// The event loop is POSIX only: the clocks and their kit are not
#if SNICHOLLS_HAS_EVENT_LOOP
void test_loop_on_a_model()
{
    event_loop loop;
    auto clk = std::make_shared<loop_clock_adapter<step_clock>>();
    loop.set_clock(clk);

    int fired = 0;
    auto t = loop.after(1h);
    auto c = t.on_fire().connect([&] { ++fired; });
    loop.run_once();
    assert(fired == 0);
    clk->implementation().advance(59min);
    loop.run_once();
    assert(fired == 0);
    clk->implementation().advance(1min);
    loop.run_once();
    assert(fired == 1);
    pass("loop clock interface: an event loop keeps time by a no-vtable model, through loop_clock_adapter");
}
#endif

} // namespace

void run_loop_clock_interface_tests()
{
    test_shipped_clocks();
    test_model_through_adapters();
#if SNICHOLLS_HAS_EVENT_LOOP
    test_loop_on_a_model();
#endif
}
