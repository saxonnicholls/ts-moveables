//
//  bounded_queue_test.cpp (interfaces)
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the interface form of a bounded queue (interfaces/bounded_queue.hpp) and the adapters
//  between the forms:
//    - mpmc_queue and a no-vtable model through the conformance kit as bounded_queue<T>, by bounded_queue_adapter
//      (owning the model, and as a view of one); the model has no waiting forms, so the adapter's are tested;
//    - a bounded_queue<T> through any_bounded_queue, handed to a template written over the concept;
//    - the twin's name.
//

#include "../test_helpers.hpp"

#include <cstdint>
#include <memory>

#include "../../TSMoveables/concurrent/mpmc_queue.hpp"
#include "../support/bounded_queue_models.hpp"

namespace {

using namespace bounded_queue_tests;

static_assert(bounded_queue<int>::twin_name() == "bounded_queue");

template <TS_MOVEABLES_BOUNDED_QUEUE Q>
std::int64_t round_trip(Q& q, std::int64_t v)
{
    snicholls::push_wait(q, v);
    std::int64_t out = 0;
    snicholls::pop_wait(q, out);
    return out;
}

void test_through_the_interface()
{
    // owning adapters, made as the interface
    auto f = check_bounded_queue([](auto element, std::size_t capacity) {
        using T = typename decltype(element)::type;
        return std::unique_ptr<bounded_queue<T>>(std::make_unique<bounded_queue_adapter<mpmc_queue<T>>>(capacity));
    });
    print(f);
    assert(f.empty());

    f = check_bounded_queue([](auto element, std::size_t capacity) {
        using T = typename decltype(element)::type;
        return std::unique_ptr<bounded_queue<T>>(
            std::make_unique<bounded_queue_adapter<locked_queue<T>>>(capacity));
    });
    print(f);
    assert(f.empty());

    // a view: the adapter binds to a queue it does not own
    locked_queue<std::int64_t> model{4};
    bounded_queue_adapter<locked_queue<std::int64_t>&> view(model);
    bounded_queue<std::int64_t>& q = view;
    assert(q.try_push(std::int64_t{5}) && model.size() == 1);
    std::int64_t out = 0;
    assert(q.try_pop(out) && out == 5);
    assert(q.roles() == mpmc_roles && q.capacity() == 4);

    pass("bounded queue interface: mpmc_queue and a model through the adapter, owning and as a view");
}

void test_interface_to_concept()
{
    auto any = any_bounded_queue<std::int64_t>::of(mpmc_queue<std::int64_t>(8));
    assert(round_trip(any, 42) == 42);
    assert(any.capacity() == 8 && any.roles() == mpmc_roles);

    auto f = check_bounded_queue([](auto element, std::size_t capacity) {
        using T = typename decltype(element)::type;
        return any_bounded_queue<T>::of(locked_queue<T>(capacity));
    });
    print(f);
    assert(f.empty());

    pass("bounded queue interface: any_bounded_queue hands an interface to a template over the concept");
}

} // namespace

void run_bounded_queue_interface_tests()
{
    test_through_the_interface();
    test_interface_to_concept();
}
