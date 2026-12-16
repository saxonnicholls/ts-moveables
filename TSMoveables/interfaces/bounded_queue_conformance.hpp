//
//  interfaces/bounded_queue_conformance.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  The one conformance kit for a bounded queue, in either form (concepts/bounded_queue.hpp, or
//  interfaces/bounded_queue.hpp): the contract in interfaces/bounded_queue.hpp, which the concept can only check
//  syntactically. No test framework: the result is the list of failures, empty when the queue conforms.
//
//      auto failures = snicholls::check_bounded_queue([](auto element, std::size_t capacity) {
//          return std::make_unique<mpmc_queue<typename decltype(element)::type>>(capacity);
//      });
//
//  The factory is called with bounded_queue_kit::element<T> for each element type the kit uses (std::int64_t, and
//  bounded_queue_kit::tracked, which counts its lives and can be made to throw when copied) and the capacity to ask
//  for. It returns the queue by value, or a pointer that owns it (unique_ptr, shared_ptr) - an interface pointer too.
//
//  What is checked:
//    - a new queue is empty, and has at least the capacity asked for;
//    - it takes exactly capacity() elements, then refuses: try_push returns false and changes nothing, the queue or
//      the argument (a failed try_push(T&&) has not moved from it);
//    - first in, first out, across several wraps of the ring;
//    - try_pop on an empty queue returns false and leaves `out` as it was;
//    - every element constructed is destroyed: popped, or still inside when the queue is destroyed;
//    - a copy that throws leaves the queue as it was, and it goes on working;
//    - the waiting forms (the queue's own, or the adapter's) deliver;
//    - under the roles the queue declares - three producers and three consumers when it allows many, one when it
//      allows one - every element arrives exactly once, and each consumer sees each producer's elements in order.
//
//  C++17.
//

#ifndef interfaces_bounded_queue_conformance_hpp
#define interfaces_bounded_queue_conformance_hpp

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "../concepts/bounded_queue.hpp"

namespace snicholls {

namespace bounded_queue_kit {

// The element type a factory is asked for: element<T>::type
template <typename T>
struct element {
    using type = T;
};

// An element that counts its lives and throws when copied while copies_throw is set. Its move never throws, as the
// contract asks of every element.
struct tracked {
    static inline std::atomic<long> alive{0};
    static inline std::atomic<bool> copies_throw{false};

    std::int64_t value = 0;
    std::string payload;   // something a move takes away and a failed push must leave

    tracked() noexcept { ++alive; }
    explicit tracked(std::int64_t v) : value(v), payload("payload " + std::to_string(v)) { ++alive; }
    tracked(const tracked& o) : value(o.value), payload(o.payload) {
        if (copies_throw.load())
            throw std::runtime_error("bounded_queue_kit::tracked: copy");
        ++alive;
    }
    tracked(tracked&& o) noexcept : value(o.value), payload(std::move(o.payload)) { ++alive; }
    tracked& operator=(const tracked&) = default;
    tracked& operator=(tracked&&) noexcept = default;
    ~tracked() { --alive; }
};

template <typename P, typename = void>
struct is_pointer_like : std::false_type {};
template <typename P>
struct is_pointer_like<P, std::void_t<decltype(*std::declval<P&>()), decltype(std::declval<P&>().get())>>
    : std::true_type {};

// The queue a factory's result holds: itself, or what a pointer to it points at
template <typename Q>
decltype(auto) deref(Q& q) {
    if constexpr (is_pointer_like<Q>::value || std::is_pointer_v<Q>)
        return (*q);
    else
        return (q);
}

inline void fail(std::vector<std::string>& failures, const std::string& what) { failures.push_back(what); }

template <typename Make>
void single_thread(Make& make, std::size_t asked, std::vector<std::string>& failures) {
    auto holder = make(element<std::int64_t>{}, asked);
    auto& q = deref(holder);
    using Q = std::remove_reference_t<decltype(q)>;
    static_assert(is_bounded_queue_like_v<Q>, "check_bounded_queue: the factory's queue is not bounded_queue_like");

    if (q.size() != 0)
        fail(failures, "a new queue's size() is " + std::to_string(q.size()) + ", not 0");
    const std::size_t cap = q.capacity();
    if (cap < asked)
        fail(failures, "capacity() is " + std::to_string(cap) + ", less than the " + std::to_string(asked) +
                           " asked for");
    std::int64_t out = -1;
    if (q.try_pop(out) || out != -1)
        fail(failures, "try_pop on a new queue returned true or changed out");

    // exactly capacity() elements, then full
    std::size_t taken = 0;
    while (taken < cap + 1 && q.try_push(static_cast<std::int64_t>(taken)))
        ++taken;
    if (taken != cap)
        fail(failures, "the queue took " + std::to_string(taken) + " elements; capacity() is " + std::to_string(cap));
    if (q.size() != taken)
        fail(failures, "a quiet queue's size() is " + std::to_string(q.size()) + " after " + std::to_string(taken) +
                           " pushes");
    const std::int64_t c = 7;
    if (q.try_push(c) || q.try_push(std::int64_t{8}))
        fail(failures, "try_push on a full queue returned true");

    // first in, first out
    for (std::size_t i = 0; i < taken; ++i) {
        if (!q.try_pop(out) || out != static_cast<std::int64_t>(i)) {
            fail(failures, "first in, first out: element " + std::to_string(i) + " came out as " +
                               std::to_string(out));
            break;
        }
    }
    out = -2;
    if (q.try_pop(out) || out != -2)
        fail(failures, "try_pop on an emptied queue returned true or changed out");

    // several wraps, a few elements in flight
    std::int64_t next_in = 0, next_out = 0;
    for (std::size_t round = 0; round < 3 * cap + 5; ++round) {
        for (int k = 0; k < 3 && q.try_push(next_in); ++k)
            ++next_in;
        for (int k = 0; k < 2 && q.try_pop(out); ++k) {
            if (out != next_out++) {
                fail(failures, "first in, first out across a wrap: expected " + std::to_string(next_out - 1) +
                                   ", got " + std::to_string(out));
                return;
            }
        }
    }
    while (q.try_pop(out)) {
        if (out != next_out++) {
            fail(failures, "first in, first out while draining after wraps");
            return;
        }
    }
    if (next_out != next_in)
        fail(failures, "pushed " + std::to_string(next_in) + " across the wraps, popped " + std::to_string(next_out));

    // the waiting forms, one thread: nothing to wait for
    snicholls::push_wait(q, std::int64_t{41});
    snicholls::pop_wait(q, out);
    if (out != 41)
        fail(failures, "push_wait then pop_wait on one thread gave " + std::to_string(out));
}

template <typename Make>
void lifetimes(Make& make, std::size_t asked, std::vector<std::string>& failures) {
    const long before = tracked::alive.load();
    {
        auto holder = make(element<tracked>{}, asked);
        auto& q = deref(holder);
        const std::size_t cap = q.capacity();

        // a failed try_push(T&&) leaves its argument
        std::size_t n = 0;
        while (n < cap && q.try_push(tracked(static_cast<std::int64_t>(n))))
            ++n;
        tracked extra(999);
        if (q.try_push(std::move(extra)))
            fail(failures, "try_push(T&&) on a full queue returned true");
        else if (extra.payload != "payload 999")
            fail(failures, "a failed try_push(T&&) moved from its argument");

        // a copy that throws changes nothing
        tracked one;
        if (!q.try_pop(one))
            fail(failures, "try_pop on a full queue of tracked returned false");
        const std::size_t size_before = q.size();
        tracked::copies_throw = true;
        bool threw = false;
        try {
            (void)q.try_push(extra);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        tracked::copies_throw = false;
        if (!threw)
            fail(failures, "a copy that throws did not reach the caller of try_push(const T&)");
        if (q.size() != size_before)
            fail(failures, "a copy that threw changed size() from " + std::to_string(size_before) + " to " +
                               std::to_string(q.size()));
        if (!q.try_push(extra))
            fail(failures, "after a copy threw, try_push into the free slot failed");
        // drain half, leave the rest inside for the destructor
        for (std::size_t i = 0; i < cap / 2; ++i) {
            tracked t;
            if (!q.try_pop(t)) {
                fail(failures, "after a copy threw, the queue would not give its elements back");
                break;
            }
        }
    }
    const long after = tracked::alive.load();
    if (after != before)
        fail(failures, std::to_string(after - before) + " tracked elements were constructed and never destroyed "
                       "(or destroyed twice): popped, or left inside the queue when it was destroyed");
}

template <typename Make>
void under_roles(Make& make, std::vector<std::string>& failures) {
    auto holder = make(element<std::int64_t>{}, 64);
    auto& q = deref(holder);
    const queue_roles r = q.roles();
    const int producers = r.many_producers ? 3 : 1;
    const int consumers = r.many_consumers ? 3 : 1;
    constexpr std::int64_t per_producer = 20000;
    const std::int64_t total = per_producer * producers;

    std::atomic<std::int64_t> remaining{total};
    std::vector<std::vector<std::int64_t>> seen(static_cast<std::size_t>(consumers));
    std::vector<std::thread> threads;
    for (int c = 0; c < consumers; ++c) {
        threads.emplace_back([&, c] {
            auto& mine = seen[static_cast<std::size_t>(c)];
            while (remaining.fetch_sub(1, std::memory_order_relaxed) > 0) {
                std::int64_t v = 0;
                snicholls::pop_wait(q, v);
                mine.push_back(v);
            }
        });
    }
    for (int p = 0; p < producers; ++p) {
        threads.emplace_back([&, p] {
            for (std::int64_t i = 0; i < per_producer; ++i)
                snicholls::push_wait(q, (static_cast<std::int64_t>(p) << 32) | i);
        });
    }
    for (auto& t : threads)
        t.join();

    std::vector<int> count(static_cast<std::size_t>(total), 0);
    for (const auto& mine : seen) {
        std::vector<std::int64_t> last(static_cast<std::size_t>(producers), -1);
        for (std::int64_t v : mine) {
            const std::int64_t p = v >> 32, i = v & 0xffffffff;
            if (p < 0 || p >= producers || i >= per_producer) {
                fail(failures, "a consumer popped a value no producer pushed");
                return;
            }
            if (i <= last[static_cast<std::size_t>(p)]) {
                fail(failures, "a consumer saw producer " + std::to_string(p) + "'s elements out of order");
                return;
            }
            last[static_cast<std::size_t>(p)] = i;
            ++count[static_cast<std::size_t>(p * per_producer + i)];
        }
    }
    for (std::size_t k = 0; k < count.size(); ++k) {
        if (count[k] != 1) {
            fail(failures, "with " + std::to_string(producers) + " producers and " + std::to_string(consumers) +
                               " consumers, an element arrived " + std::to_string(count[k]) + " times");
            return;
        }
    }
}

} // namespace bounded_queue_kit

// The failures, empty when every queue the factory makes keeps the contract in interfaces/bounded_queue.hpp
template <typename Make>
std::vector<std::string> check_bounded_queue(Make make, std::size_t capacity = 8) {
    std::vector<std::string> failures;
    bounded_queue_kit::single_thread(make, capacity, failures);
    bounded_queue_kit::lifetimes(make, capacity, failures);
    bounded_queue_kit::under_roles(make, failures);
    return failures;
}

} // namespace snicholls

#endif /* interfaces_bounded_queue_conformance_hpp */
