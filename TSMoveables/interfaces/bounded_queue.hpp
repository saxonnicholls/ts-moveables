//
//  interfaces/bounded_queue.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  A queue of fixed capacity between threads: the interface the bounded queues share, for when one is held by
//  pointer and chosen at run time (a benchmark, a configuration, a named twin made from text). Code that has the
//  concrete queue in hand uses it directly, or the concept (concepts/bounded_queue.hpp), and pays no indirect call.
//
//  The contract, which interfaces/bounded_queue_conformance.hpp checks:
//    - try_push never waits: false when the queue is full, and then nothing is changed - the queue, and the argument
//      (a failed try_push(T&&) has not moved from it, so the same value can be offered again);
//    - try_pop never waits: false when the queue is empty, and then `out` is unchanged;
//    - push_wait and pop_wait wait until they can (a queue without its own waiting forms has them from
//      bounded_queue_adapter, which retries the try forms with a pause);
//    - first in, first out: from one producer, elements arrive in the order pushed;
//    - every element pushed is popped exactly once, by the producers and consumers roles() allows;
//    - capacity() is fixed and at least what was asked for; size() is a snapshot, exact only when the queue is quiet;
//    - a push whose construction or copy throws leaves the queue as it was;
//    - roles() says who may call: one producer or many, one consumer or many. Calling outside it is undefined.
//
//  twin_name() is "bounded_queue", for core's named twins.
//

#ifndef interfaces_bounded_queue_hpp
#define interfaces_bounded_queue_hpp

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace snicholls
{
    // Who may call a queue at once
    struct queue_roles {
        bool many_producers = false;   ///< more than one thread may push at the same time
        bool many_consumers = false;   ///< more than one thread may pop at the same time

        friend constexpr bool operator==(queue_roles a, queue_roles b) noexcept {
            return a.many_producers == b.many_producers && a.many_consumers == b.many_consumers;
        }
        friend constexpr bool operator!=(queue_roles a, queue_roles b) noexcept { return !(a == b); }
    };

    // What a queue can say about itself, for choosing one by use case (core's twin_selection; the choices are in
    // concurrent/queue_twins.hpp, from benchmarks/queue_bench.cpp)
    enum class queue_capability : std::uint8_t {
        many_producers,    ///< pushes from many threads at once
        many_consumers,    ///< pops from many threads at once
        lock_free,         ///< its try forms are lock-free
        native_wait,       ///< has waiting forms of its own, faster under contention than retrying the try forms
        low_latency,       ///< laid out for the shortest hand-off from producer to consumer
        throughput,        ///< laid out for the most elements per second when streaming
    };

    inline constexpr queue_roles spsc_roles{false, false};   ///< one producer, one consumer
    inline constexpr queue_roles mpsc_roles{true, false};    ///< many producers, one consumer
    inline constexpr queue_roles spmc_roles{false, true};    ///< one producer, many consumers
    inline constexpr queue_roles mpmc_roles{true, true};     ///< many producers, many consumers

    template <typename T>
    struct bounded_queue {
        using value_type = T;
        using capability = queue_capability;

        static constexpr std::string_view twin_name() noexcept { return "bounded_queue"; }

        virtual ~bounded_queue() = default;

        virtual bool try_push(const T& v) = 0;              // false when full; nothing changed
        virtual bool try_push(T&& v) = 0;
        virtual bool try_pop(T& out) = 0;                   // false when empty; out unchanged

        virtual void push_wait(const T& v) = 0;             // waits while full
        virtual void push_wait(T&& v) = 0;
        virtual void pop_wait(T& out) = 0;                  // waits while empty

        virtual std::size_t capacity() const noexcept = 0;
        virtual std::size_t size() const noexcept = 0;      // a snapshot
        virtual queue_roles roles() const noexcept = 0;
    };
} // namespace snicholls

#endif /* interfaces_bounded_queue_hpp */
