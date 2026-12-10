//
//  ws_extension_test.cpp (interfaces)
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the interface form of ws_extension (interfaces/ws_extension.hpp) and the adapters between
//  the forms: an implementation of the interface through the conformance kit as itself and as ws_extension&, a model
//  through ws_extension_adapter (by value and as a view) and make_ws_extension_factory, and a ws_extension through
//  delegate_ws_extension. permessage-deflate links zlib and is checked where zlib is linked, not here.
//

#include "../test_helpers.hpp"

#include <functional>
#include <memory>
#include <string>

#include "../support/ws_extension_models.hpp"

namespace {

using namespace ws_extension_tests;

void test_interface_in_both_forms()
{
    reverse_extension e;
    auto f = check_ws_extension(e);
    print(f);
    assert(f.empty());

    // Held as the interface, which models the concept too
    reverse_extension e2;
    ws_extension& ei = e2;
    f = check_ws_extension(ei, "any; params=1");
    print(f);
    assert(f.empty());

    reverse_extension declined;
    ws_extension& di = declined;
    f = check_ws_extension(di, "reject", false);
    print(f);
    assert(f.empty());
    pass("ws extension kit: an implementation of the interface passes, as itself and through ws_extension&");
}

void test_model_through_adapters()
{
    // Concept to interface, by value and bound to a model by reference
    ws_extension_adapter<xor_extension> adapted;
    ws_extension& ai = adapted;
    auto f = check_ws_extension(ai, "rolling");
    print(f);
    assert(f.empty() && adapted.implementation().negotiated());

    xor_extension model;
    ws_extension_adapter<xor_extension&> view(model);
    f = check_ws_extension(view);
    print(f);
    assert(f.empty() && model.negotiated() && &view.implementation() == &model);

    // A factory of them, the shape ws_config::extension_factory takes: one extension per connection
    std::function<std::unique_ptr<ws_extension>()> factory =
        make_ws_extension_factory<xor_extension>(static_cast<unsigned char>(0x33), extension_fault::none);
    std::unique_ptr<ws_extension> made = factory();
    std::unique_ptr<ws_extension> other = factory();
    assert(made && other && made != other && std::string(made->name()) == "x-xor");

    // Interface to concept: what a factory hands out, as a value for templates over ws_extension_like
    delegate_ws_extension owned(std::move(made));
    f = check_ws_extension(owned);
    print(f);
    assert(f.empty());
    assert(std::string(owned.delegate().name()) == "x-xor");
    made = owned.release();
    assert(made != nullptr);

    // A broken model is still broken through both adapters
    ws_extension_adapter<xor_extension> lossy(extension_fault::loses_a_byte);
    assert(!check_ws_extension(lossy).empty());
    delegate_ws_extension lossy_owned(
        std::make_unique<ws_extension_adapter<xor_extension>>(extension_fault::refuses_its_own));
    assert(!check_ws_extension(lossy_owned).empty());

    pass("ws extension kit: a no-vtable model passes through ws_extension_adapter (value and view), a factory and "
         "delegate_ws_extension");
}

} // namespace

void run_ws_extension_interface_tests()
{
    test_interface_in_both_forms();
    test_model_through_adapters();
}
