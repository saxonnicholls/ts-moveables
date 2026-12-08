//
//  hazard_reclamation_test.cpp (concepts)
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the concept form of a hazard reclamation (concepts/hazard_reclamation.hpp): the trait and
//  the concept accept the three reclamations and refuse members that are nearly right; the conformance kit passes
//  each as itself and reports one that never acts, one that changes its mind and one that stops acting.
//

#include "../test_helpers.hpp"

#include <cstddef>
#include <string>
#include <vector>

#include "../../TSMoveables/concepts/hazard_reclamation.hpp"
#include "../../TSMoveables/interfaces/hazard_reclamation_conformance.hpp"

namespace {

using namespace snicholls;

struct not_const {
    hazard_reclaim_action on_retire(std::size_t, std::size_t) noexcept { return hazard_reclaim_action::scan; }
};
struct may_throw {
    hazard_reclaim_action on_retire(std::size_t, std::size_t) const { return hazard_reclaim_action::scan; }
};
struct wrong_result {
    bool on_retire(std::size_t, std::size_t) const noexcept { return true; }
};

static_assert(is_hazard_reclamation_like_v<scan_on_retire> && is_hazard_reclamation_like_v<scan_every<4>> &&
              is_hazard_reclamation_like_v<hand_over_batches<8>>);
static_assert(!is_hazard_reclamation_like_v<not_const> && !is_hazard_reclamation_like_v<may_throw> &&
              !is_hazard_reclamation_like_v<wrong_result> && !is_hazard_reclamation_like_v<int>);
#if TS_MOVEABLES_HAS_CONCEPTS
static_assert(hazard_reclamation_like<scan_on_retire> && hazard_reclamation_like<hand_over_batches<>> &&
              !hazard_reclamation_like<may_throw>);
#endif

// What the answers are, at compile time
static_assert(scan_every<4>().on_retire(3, 1000) == hazard_reclaim_action::wait &&
              scan_every<4>().on_retire(4, 1000) == hazard_reclaim_action::scan);
static_assert(hand_over_batches<8>().on_retire(7, 1) == hazard_reclaim_action::wait &&
              hand_over_batches<8>().on_retire(8, 1) == hazard_reclaim_action::hand_over);

// Models the kit must refuse
struct never_acts {
    hazard_reclaim_action on_retire(std::size_t, std::size_t) const noexcept { return hazard_reclaim_action::wait; }
};
struct acts_once {
    hazard_reclaim_action on_retire(std::size_t waiting, std::size_t) const noexcept
    {
        return waiting == 10 ? hazard_reclaim_action::scan : hazard_reclaim_action::wait;
    }
};
struct changes_its_mind {
    mutable bool flip = false;
    hazard_reclaim_action on_retire(std::size_t, std::size_t) const noexcept
    {
        flip = !flip;
        return flip ? hazard_reclaim_action::scan : hazard_reclaim_action::wait;
    }
};

void report(const std::vector<std::string>& failures)
{
    for (const auto& f : failures)
        std::cerr << "  hazard reclamation conformance: " << f << "\n";
}

void test_scan_on_retire_follows_the_barrier()
{
    // 64 where a scan costs only its own work, 1024 where it makes a process-wide barrier call
    const std::size_t floor = scan_on_retire::floor();
    assert(floor == (hazard_asymmetric() ? 1024u : 64u));
    assert(scan_on_retire().on_retire(floor - 1, 1) == hazard_reclaim_action::wait &&
           scan_on_retire().on_retire(floor, 1) == hazard_reclaim_action::scan);
    assert(scan_on_retire().on_retire(2 * 4000 - 1, 4000) == hazard_reclaim_action::wait &&
           scan_on_retire().on_retire(2 * 4000, 4000) == hazard_reclaim_action::scan);
    pass("hazard reclamation concept: scan_on_retire scans at max(floor, 2 x slots), the floor set by the barrier");
}

void test_models_pass_as_themselves()
{
    auto f = check_hazard_reclamation(scan_on_retire());
    report(f);
    assert(f.empty());
    f = check_hazard_reclamation(scan_every<4>());
    report(f);
    assert(f.empty());
    f = check_hazard_reclamation(hand_over_batches<>());
    report(f);
    assert(f.empty());
    pass("hazard reclamation concept: scan_on_retire, scan_every and hand_over_batches pass the kit as themselves");
}

void test_kit_catches_broken_reclamations()
{
    assert(check_hazard_reclamation(never_acts()).size() == 5);         // unbounded, at every domain size
    assert(!check_hazard_reclamation(acts_once()).empty());             // acts at 10, then stops
    assert(!check_hazard_reclamation(changes_its_mind()).empty());      // two answers to one question
    pass("hazard reclamation kit: never acting, acting once and answering twice are all reported");
}

} // namespace

void run_hazard_reclamation_concept_tests()
{
    test_scan_on_retire_follows_the_barrier();
    test_models_pass_as_themselves();
    test_kit_catches_broken_reclamations();
}
