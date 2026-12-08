//
//  interfaces/hazard_reclamation.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  The virtual twin of concepts/hazard_reclamation.hpp: when and where a hazard domain reclaims, chosen at run
//  time (from configuration, or swapped between a test and production) instead of by a template argument.
//
//    hazard_reclamation_interface    the contract as a pure virtual class
//    hazard_reclamation_adapter<T>   concept to interface: any model behind the interface, held by value, or bound
//                                    to one when T is a reference
//    any_hazard_reclamation          interface to concept: a value that owns an interface and is itself a model,
//                                    so hazard_domain<Node, Slots, Reclaim, any_hazard_reclamation> takes whatever
//                                    it is given at run time. One that holds nothing scans on every retire: the
//                                    safe answer, never the fast one.
//
//  The cost is one virtual call per retire. Readers (protect) never see it.
//
//  C++17.
//

#ifndef interfaces_hazard_reclamation_hpp
#define interfaces_hazard_reclamation_hpp

#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

#include "../concepts/hazard_reclamation.hpp"

namespace snicholls {

class hazard_reclamation_interface {
public:
    virtual ~hazard_reclamation_interface() = default;

    // What the thread that just retired a node does with its `waiting` nodes, in a domain of `slots` hazard slots
    virtual hazard_reclaim_action on_retire(std::size_t waiting, std::size_t slots) const noexcept = 0;

protected:
    hazard_reclamation_interface() = default;
    hazard_reclamation_interface(const hazard_reclamation_interface&) = default;
    hazard_reclamation_interface& operator=(const hazard_reclamation_interface&) = default;
};

// Concept to interface
template <typename Impl>
class hazard_reclamation_adapter final : public hazard_reclamation_interface {
    static_assert(is_hazard_reclamation_like_v<std::remove_reference_t<Impl>>,
                  "snicholls::hazard_reclamation_adapter: Impl needs "
                  "hazard_reclaim_action on_retire(std::size_t, std::size_t) const noexcept");

public:
    using implementation_type = std::remove_reference_t<Impl>;

    template <typename... Args, std::enable_if_t<std::is_constructible_v<Impl, Args...>, int> = 0>
    explicit hazard_reclamation_adapter(Args&&... args) noexcept(std::is_nothrow_constructible_v<Impl, Args...>)
        : impl_(std::forward<Args>(args)...)
    {
    }

    implementation_type& implementation() noexcept { return impl_; }
    const implementation_type& implementation() const noexcept { return impl_; }

    hazard_reclaim_action on_retire(std::size_t waiting, std::size_t slots) const noexcept override
    {
        return impl_.on_retire(waiting, slots);
    }

private:
    Impl impl_;
};

// Interface to concept. Copies share the implementation, which is const through this type
class any_hazard_reclamation {
public:
    any_hazard_reclamation() noexcept = default;
    explicit any_hazard_reclamation(std::shared_ptr<const hazard_reclamation_interface> impl) noexcept
        : impl_(std::move(impl))
    {
    }

    // Adapts and owns any model
    template <typename Impl>
    static any_hazard_reclamation of(Impl impl)
    {
        return any_hazard_reclamation(std::make_shared<const hazard_reclamation_adapter<Impl>>(std::move(impl)));
    }

    hazard_reclaim_action on_retire(std::size_t waiting, std::size_t slots) const noexcept
    {
        return impl_ ? impl_->on_retire(waiting, slots) : hazard_reclaim_action::scan;
    }

    explicit operator bool() const noexcept { return impl_ != nullptr; }

private:
    std::shared_ptr<const hazard_reclamation_interface> impl_;
};

static_assert(is_hazard_reclamation_like_v<hazard_reclamation_interface>, "the interface must model its own concept");
static_assert(is_hazard_reclamation_like_v<any_hazard_reclamation>,
              "any_hazard_reclamation must model hazard_reclamation_like");

} // namespace snicholls

#endif /* interfaces_hazard_reclamation_hpp */
