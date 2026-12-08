//
//  concepts/hazard_reclamation.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  When and where a hazard domain reclaims (concurrent/hazard_pointer.hpp), as a compile-time contract. Each time
//  a thread retires a node, the domain asks its reclamation what to do with that thread's waiting nodes:
//
//      hazard_reclaim_action on_retire(std::size_t waiting, std::size_t slots) const noexcept;
//
//          waiting    nodes this thread has retired and not yet reclaimed or handed over (at least 1)
//          slots      hazard slots in the domain now, across all threads: what one scan reads
//
//          wait       nothing yet
//          scan       this thread scans the slots now and reclaims what none of them holds
//          hand_over  this thread gives its nodes to the domain (one compare-and-swap); whoever scans next reclaims
//                     them: another thread, or a hazard_reclaimer's own
//
//  The use decides the implementation, so there are several, and the choice is a template argument (this file: no
//  vtable, the call inlines into retire) or made at run time (interfaces/hazard_reclamation.hpp: one virtual call
//  per retire, never on the reader's path).
//
//    hazard_reclamation_like<T>      the member above, with its exact type, const and noexcept
//    is_hazard_reclamation_like_v<T> the same test as a C++17 trait
//
//    scan_on_retire                  the default. The retiring thread scans once it has max(floor, 2 x slots)
//                                    nodes waiting: reclamation is amortised over retires, and at most that many
//                                    nodes wait per thread. The floor is 64, or 1024 where a scan makes a
//                                    process-wide barrier call (concurrent/hazard_barrier.hpp). Right when every
//                                    thread can afford an occasional scan.
//    scan_every<N>                   the retiring thread scans every N retires, whatever the slot count: a tighter
//                                    bound on memory, more scans (each a barrier call where that applies). Right
//                                    for few threads and large nodes.
//    hand_over_batches<N>            workers never scan: every N retires they hand their nodes over. Right with a
//                                    hazard_reclaimer (a dedicated thread), where a worker's latency matters more
//                                    than how soon memory returns. Without anything scanning, nothing is reclaimed
//                                    until the domain is destroyed.
//
//  What every implementation owes (interfaces/hazard_reclamation_conformance.hpp checks it): it is the same answer
//  for the same question; it acts before the waiting nodes pass a bound that depends only on the slot count, so
//  memory is bounded; and once it acts at some count it acts at every larger one.
//
//  C++17; the concept itself needs C++20 concepts.
//

#ifndef concepts_hazard_reclamation_hpp
#define concepts_hazard_reclamation_hpp

#include <cstddef>
#include <type_traits>
#include <utility>

#include "../concurrent/hazard_barrier.hpp"
#include "detect.hpp"

namespace snicholls {

enum class hazard_reclaim_action : unsigned char { wait, scan, hand_over };

namespace hazard_detail {

template <typename T, typename = void>
struct is_reclamation_like : std::false_type {};

template <typename T>
struct is_reclamation_like<T, std::void_t<decltype(std::declval<const T&>().on_retire(std::size_t{}, std::size_t{}))>>
    : std::bool_constant<
          std::is_same_v<decltype(std::declval<const T&>().on_retire(std::size_t{}, std::size_t{})),
                         hazard_reclaim_action> &&
          noexcept(std::declval<const T&>().on_retire(std::size_t{}, std::size_t{}))> {};

} // namespace hazard_detail

// Whether T is a reclamation: the C++17 spelling of hazard_reclamation_like
template <typename T>
inline constexpr bool is_hazard_reclamation_like_v = hazard_detail::is_reclamation_like<std::remove_cv_t<T>>::value;

#if TS_MOVEABLES_HAS_CONCEPTS
template <typename T>
concept hazard_reclamation_like = requires(const T& t, std::size_t waiting, std::size_t slots) {
    { t.on_retire(waiting, slots) } noexcept -> std::same_as<hazard_reclaim_action>;
};
#define TS_MOVEABLES_HAZARD_RECLAMATION ::snicholls::hazard_reclamation_like
#else
#define TS_MOVEABLES_HAZARD_RECLAMATION typename
#endif

// The retiring thread scans, once max(floor, 2 x slots) of its nodes wait. The floor is 64 where a scan costs only
// its own work, and 1024 where each scan asks the operating system for a process-wide barrier
// (hazard_asymmetric()), which interrupts every core: sixteen times rarer, so the cost per retire is the same.
struct scan_on_retire {
    static std::size_t floor() noexcept { return hazard_asymmetric() ? 1024 : 64; }
    hazard_reclaim_action on_retire(std::size_t waiting, std::size_t slots) const noexcept
    {
        const std::size_t twice = 2 * slots;
        const std::size_t least = floor();
        return waiting >= (twice > least ? twice : least) ? hazard_reclaim_action::scan : hazard_reclaim_action::wait;
    }
};

// The retiring thread scans every N retires
template <std::size_t N = 16>
struct scan_every {
    static_assert(N >= 1, "snicholls::scan_every: N is at least 1");
    constexpr hazard_reclaim_action on_retire(std::size_t waiting, std::size_t) const noexcept
    {
        return waiting >= N ? hazard_reclaim_action::scan : hazard_reclaim_action::wait;
    }
};

// The retiring thread never scans: every N retires it hands its nodes to the domain, for a reclaimer
template <std::size_t N = 32>
struct hand_over_batches {
    static_assert(N >= 1, "snicholls::hand_over_batches: N is at least 1");
    constexpr hazard_reclaim_action on_retire(std::size_t waiting, std::size_t) const noexcept
    {
        return waiting >= N ? hazard_reclaim_action::hand_over : hazard_reclaim_action::wait;
    }
};

static_assert(is_hazard_reclamation_like_v<scan_on_retire> && is_hazard_reclamation_like_v<scan_every<>> &&
              is_hazard_reclamation_like_v<hand_over_batches<>>,
              "the reclamations in this file must model the contract");

} // namespace snicholls

#endif /* concepts_hazard_reclamation_hpp */
