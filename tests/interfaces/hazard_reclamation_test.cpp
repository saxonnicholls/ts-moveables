//
//  hazard_reclamation_test.cpp (interfaces)
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the interface form of a hazard reclamation (interfaces/hazard_reclamation.hpp) and the
//  adapters between the forms: each reclamation through hazard_reclamation_adapter (by value and as a view) and the
//  conformance kit as hazard_reclamation_interface&, an interface through any_hazard_reclamation, and a domain whose
//  reclamation is chosen at run time.
//

#include "../test_helpers.hpp"

#include <atomic>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "../../TSMoveables/concurrent/hazard_pointer.hpp"
#include "../../TSMoveables/interfaces/hazard_reclamation.hpp"
#include "../../TSMoveables/interfaces/hazard_reclamation_conformance.hpp"

namespace {

using namespace snicholls;

void report(const std::vector<std::string>& failures)
{
    for (const auto& f : failures)
        std::cerr << "  hazard reclamation conformance: " << f << "\n";
}

void test_adapters_both_ways()
{
    // Concept to interface, by value
    hazard_reclamation_adapter<scan_every<4>> adapted;
    hazard_reclamation_interface& as_interface = adapted;
    auto f = check_hazard_reclamation(as_interface);
    report(f);
    assert(f.empty());
    assert(as_interface.on_retire(4, 1) == hazard_reclaim_action::scan);

    // Concept to interface, as a view of a model that lives elsewhere
    hand_over_batches<8> model;
    hazard_reclamation_adapter<hand_over_batches<8>&> view(model);
    assert(&view.implementation() == &model);
    f = check_hazard_reclamation(static_cast<hazard_reclamation_interface&>(view));
    report(f);
    assert(f.empty());

    // Interface to concept: a value that owns one, and is itself a model
    auto owned = any_hazard_reclamation::of(scan_on_retire());
    assert(owned);
    f = check_hazard_reclamation(owned);
    report(f);
    assert(f.empty());

    // One that holds nothing scans every time: safe, and the kit agrees it is bounded
    any_hazard_reclamation empty;
    assert(!empty && empty.on_retire(1, 1) == hazard_reclaim_action::scan);
    assert(check_hazard_reclamation(empty).empty());
    pass("hazard reclamation interface: adapters both ways pass the kit, by value, as a view and owned");
}

struct counted : hazard_link<counted> {
    static inline std::atomic<int> alive{0};
    counted() { ++alive; }
    ~counted() { --alive; }
};

void test_domain_chosen_at_run_time()
{
    using domain = hazard_domain<counted, 1, hazard_delete, any_hazard_reclamation>;
    for (const bool eager : {true, false}) {
        {
            domain d(hazard_delete(), eager ? any_hazard_reclamation::of(scan_every<2>())
                                            : any_hazard_reclamation::of(hand_over_batches<2>()));
            for (int i = 0; i < 6; ++i)
                d.retire(new counted);
            // scan_every<2> reclaimed all six as they were retired; hand_over_batches<2> reclaimed none
            assert(counted::alive.load() == (eager ? 0 : 6));
            assert(d.collect() == 0 && counted::alive.load() == 0);
            d.retire(new counted);                          // one below either threshold
        }
        assert(counted::alive.load() == 0);                 // the domain reclaimed it when it went
    }
    pass("hazard reclamation interface: one domain type, scanning or handing over as chosen at run time");
}

} // namespace

void run_hazard_reclamation_interface_tests()
{
    test_adapters_both_ways();
    test_domain_chosen_at_run_time();
}
