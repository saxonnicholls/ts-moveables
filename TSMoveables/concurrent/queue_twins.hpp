//
//  queue_twins.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  The fastest bounded queue for a use case, chosen by core's named twins (snicholls-core 0.36: twin_bindings,
//  twin_selection). Each queue says what it is good for; a caller says what it needs; the choice is made at compile
//  time (a type, no run-time cost, no vtable) or at run time (a key, then a queue behind bounded_queue<T>).
//
//      // one producer, one consumer, latency first: circular_buffer<T, 0, spsc_layout::low_latency>
//      using feed = selected_queue_t<order, queue_request{.needs = {queue_capability::low_latency}}>;
//
//      // many producers: mpmc_queue<T>
//      using work = selected_queue_t<task, queue_request{.needs = {queue_capability::many_producers}}>;
//
//      // at run time, from configuration text
//      auto q = queue_twins<order>::make("low_latency");          // result<unique_ptr<bounded_queue<order>>, ...>
//
//  What each queue says, from benchmarks/queue_bench.cpp (ts-moveables 1.20, 2026-12-15: a 4-core i7-7700K, a quiet
//  16-core Xeon W-3245; Erik Rigtorp's SPSCQueue and MPMCQueue as the reference):
//
//    compact       circular_buffer<T>, one producer, one consumer. Throughput first: on the Xeon 508 million int64 a
//                  second at capacity 65536, 3 to 7 times any 128-byte layout or Rigtorp's queue. Rank 3: the
//                  default when nothing more is asked.
//    low_latency   circular_buffer<T, 0, spsc_layout::low_latency>, one producer, one consumer. The shortest round
//                  trip: 20-30% below compact's median and p99 on both machines; on the i7 also the most 64- and
//                  256-byte messages a second. Rank 2.
//    mpmc          mpmc_queue<T>, any number of producers and consumers. Its waiting forms (a fetch_add ticket,
//                  after Rigtorp) are 1.7 to 3 times its try forms under contention, and at or above Rigtorp's
//                  blocking forms. Rank 1: chosen when many producers or consumers, or native waiting, is asked.
//
//  The choice is core's fixed meta-algorithm: keep the queues that provide every capability asked, take the highest
//  rank, break a tie by name. A request that no queue meets (many producers and low latency, say) is a compile error
//  from selected_queue_t, and no_candidate from twin_select. A queue for one producer is chosen whenever the request
//  does not ask for many_producers: say what the program does.
//
//  The bound queues are bounded_queue_adapter<Q, Capacity>, because a named twin is made with no arguments;
//  selected_queue_t gives the concrete queue itself (the adapter's implementation_type), for direct calls.
//
//  C++20 (core's twin headers); not in the C++17 single include.
//

#ifndef concurrent_queue_twins_hpp
#define concurrent_queue_twins_hpp

#include <cstddef>

#include <snicholls/core/basic_type_registry.hpp>
#include <snicholls/core/twin/twin_bindings.hpp>
#include <snicholls/core/twin/twin_selection.hpp>

#include "../concepts/bounded_queue.hpp"
#include "circular_buffer.hpp"
#include "mpmc_queue.hpp"

namespace snicholls
{
    using queue_request = twin_request<queue_capability>;

    // What a queue says about itself; specialised for each queue here
    template <typename Q>
    struct queue_selection {};

    template <typename T, std::size_t N, typename A>
    struct queue_selection<circular_buffer<T, N, spsc_layout::compact, A>> {
        static constexpr twin_selection<queue_capability> value{
            .provides = {queue_capability::lock_free, queue_capability::throughput}, .rank = 3};
    };

    template <typename T, std::size_t N, typename A>
    struct queue_selection<circular_buffer<T, N, spsc_layout::low_latency, A>> {
        static constexpr twin_selection<queue_capability> value{
            .provides = {queue_capability::lock_free, queue_capability::low_latency}, .rank = 2};
    };

    template <typename T>
    struct queue_selection<mpmc_queue<T>> {
        static constexpr twin_selection<queue_capability> value{
            .provides = {queue_capability::many_producers, queue_capability::many_consumers,
                         queue_capability::lock_free, queue_capability::native_wait},
            .rank = 1};
    };

    // A bound queue's description is its queue's
    template <typename Q, std::size_t Capacity>
        requires requires { queue_selection<Q>::value; }
    struct twin_selection_traits<bounded_queue_adapter<Q, Capacity>> {
        static constexpr twin_selection<queue_capability> value = queue_selection<Q>::value;
    };

    // The bounded queues of T, as named twins of bounded_queue<T>, each made with Capacity; compact is the default
    template <typename T, std::size_t Capacity = 1024>
    using queue_twins =
        twin_bindings<bounded_queue<T>, named<"compact", bounded_queue_adapter<circular_buffer<T>, Capacity>>,
                      named<"low_latency",
                            bounded_queue_adapter<circular_buffer<T, 0, spsc_layout::low_latency>, Capacity>>,
                      named<"mpmc", bounded_queue_adapter<mpmc_queue<T>, Capacity>>>;

    // The concrete queue chosen for a request known at compile time: a type, called directly, no vtable
    template <typename T, queue_request Request>
    using selected_queue_t = typename twin_selected_t<queue_twins<T>, Request>::implementation_type;

} // namespace snicholls

#endif /* concurrent_queue_twins_hpp */
