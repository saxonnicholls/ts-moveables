//
//  ws_extension_test.cpp (concepts)
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the concept form of ws_extension (concepts/ws_extension.hpp): the trait and the concept
//  accept the interface, an implementation of it and a no-vtable model, and refuse members that are nearly right; the
//  conformance kit passes a model as itself, accepting and declining, and reports an extension with no name, one that
//  loses a byte, one that loses step from message to message, one that refuses its own output and an offer answered
//  the wrong way. permessage-deflate links zlib and is checked where zlib is linked, not here.
//

#include "../test_helpers.hpp"

#include <string>

#include "../support/ws_extension_models.hpp"

namespace {

using namespace ws_extension_tests;

static_assert(is_ws_extension_like_v<xor_extension> && is_ws_extension_like_v<reverse_extension> &&
              is_ws_extension_like_v<ws_extension>);
static_assert(!is_ws_extension_like_v<throwing_name> && !is_ws_extension_like_v<sized_compress> &&
              !is_ws_extension_like_v<int>);
#if TS_MOVEABLES_HAS_CONCEPTS
static_assert(ws_extension_like<xor_extension> && ws_extension_like<reverse_extension> &&
              !ws_extension_like<throwing_name> && !ws_extension_like<sized_compress>);
#endif

// A template over the concept where there are concepts, and over any type where there are not
template <TS_MOVEABLES_WS_EXTENSION Extension>
std::string token(const Extension& e) { return e.name(); }

void test_a_model_as_itself()
{
    xor_extension accepts;
    auto f = check_ws_extension(accepts, "rolling");
    print(f);
    assert(f.empty() && accepts.negotiated());
    assert(token(accepts) == "x-xor");

    xor_extension declines;
    f = check_ws_extension(declines, "reject", false);
    print(f);
    assert(f.empty() && !declines.negotiated());
    pass("ws extension concept: a no-vtable model passes the kit as itself, accepting an offer and declining one");
}

void test_kit_catches_a_broken_extension()
{
    for (const extension_fault fault : {extension_fault::nameless, extension_fault::loses_a_byte,
                                        extension_fault::forgets_its_state, extension_fault::refuses_its_own}) {
        xor_extension e(fault);
        assert(!check_ws_extension(e).empty());
    }
    // The first message decodes even out of step: it is the later ones that the lost state corrupts
    xor_extension out_of_step(extension_fault::forgets_its_state);
    const auto f = check_ws_extension(out_of_step);
    assert(f.size() >= 2 && f.front().find("message 3") == std::string::npos &&
           f.front().find("message 4") != std::string::npos);

    xor_extension e1, e2;
    assert(check_ws_extension(e1, "reject").size() == 1);           // declined an offer it was to accept
    assert(check_ws_extension(e2, "rolling", false).size() == 1);   // accepted one it was to decline
    pass("ws extension kit: no name, a lost byte, lost state, refusing its own output and the wrong answer to an "
         "offer are all reported");
}

} // namespace

void run_ws_extension_concept_tests()
{
    test_a_model_as_itself();
    test_kit_catches_a_broken_extension();
}
