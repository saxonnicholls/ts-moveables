//
//  interfaces/hazard_reclamation_conformance.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  The conformance kit for a hazard reclamation, in either form (concepts/hazard_reclamation.hpp, or
//  interfaces/hazard_reclamation.hpp). It asks the questions a domain asks and reports, in words, every answer
//  that would leak memory or make the domain's behaviour unpredictable. No test framework: the result is the list
//  of failures, empty when the reclamation conforms.
//
//      auto failures = snicholls::check_hazard_reclamation(my_reclamation);
//
//  What is checked, for domains of 1 to 4096 slots:
//    - the same question gets the same answer
//    - it acts (scan or hand_over) by the time max(4096, 64 x slots) nodes wait, so the memory waiting on one
//      thread is bounded by the size of the domain and not by how long the program runs
//    - once it acts at a count it acts at every larger one, and with the same action, so a thread that could not
//      act (a scan that had to be skipped) is asked again at the next retire
//
//  C++17.
//

#ifndef interfaces_hazard_reclamation_conformance_hpp
#define interfaces_hazard_reclamation_conformance_hpp

#include <cstddef>
#include <string>
#include <vector>

#include "../concepts/hazard_reclamation.hpp"

namespace snicholls {

template <typename Reclamation>
std::vector<std::string> check_hazard_reclamation(const Reclamation& r)
{
    static_assert(is_hazard_reclamation_like_v<Reclamation>,
                  "snicholls::check_hazard_reclamation: not a hazard reclamation");
    std::vector<std::string> failures;
    for (const std::size_t slots : {std::size_t(1), std::size_t(8), std::size_t(64), std::size_t(512),
                                    std::size_t(4096)}) {
        const std::string where = " (slots " + std::to_string(slots) + ")";
        const std::size_t bound = 64 * slots > 4096 ? 64 * slots : 4096;
        std::size_t first = 0;
        auto acted = hazard_reclaim_action::wait;
        for (std::size_t waiting = 1; waiting <= bound + 64; ++waiting) {
            const auto a = r.on_retire(waiting, slots);
            if (a != r.on_retire(waiting, slots)) {
                failures.push_back("two answers to one question at " + std::to_string(waiting) + " waiting" + where);
                break;
            }
            if (first == 0) {
                if (a != hazard_reclaim_action::wait) {
                    first = waiting;
                    acted = a;
                }
            } else if (a != acted) {
                failures.push_back("acted at " + std::to_string(first) + " waiting, then answered differently at " +
                                   std::to_string(waiting) + where);
                break;
            }
        }
        if (first == 0 || first > bound)
            failures.push_back("still waiting with " + std::to_string(bound) + " nodes: memory is not bounded" + where);
    }
    return failures;
}

} // namespace snicholls

#endif /* interfaces_hazard_reclamation_conformance_hpp */
