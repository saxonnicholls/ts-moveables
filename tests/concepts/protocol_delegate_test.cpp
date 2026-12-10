//
//  protocol_delegate_test.cpp (concepts)
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the concept form of protocol_delegate and connection_host
//  (concepts/protocol_delegate.hpp): the traits and the concepts accept the interfaces, the shipped protocols, the
//  server's session and no-vtable models with and without the optional members, and refuse members that are nearly
//  right; the conformance kit passes a model as itself, however it is answered, and reports a protocol that is never
//  busy, delivers twice, invents a stream id, answers with nothing, writes before refusing to stream, or lets
//  garbage through, and a host whose alpn() is null.
//

#include "../test_helpers.hpp"

#include <string>

#include "../../TSMoveables/http/http2.hpp"
#include "../../TSMoveables/http/server.hpp"
#include "../../TSMoveables/http/websocket.hpp"
#include "../support/protocol_models.hpp"

// The server and its protocols are POSIX only: elsewhere there is nothing to run the kit against
#if SNICHOLLS_HAS_HTTP_SERVER

namespace {

using namespace protocol_tests;

static_assert(is_protocol_delegate_like_v<line_protocol> && is_protocol_delegate_like_v<streaming_line_protocol> &&
              is_protocol_delegate_like_v<protocol_delegate>);
static_assert(!is_protocol_delegate_like_v<not_const_busy> && !is_protocol_delegate_like_v<throwing_protocol_name> &&
              !is_protocol_delegate_like_v<int>);
static_assert(is_connection_host_like_v<plain_host> && is_connection_host_like_v<h2_host> &&
              is_connection_host_like_v<connection_host> && is_connection_host_like_v<conformance_host>);
static_assert(!is_connection_host_like_v<throwing_live_host> && !is_connection_host_like_v<counting_write_host> &&
              !is_connection_host_like_v<int>);

// The shipped implementations model the concepts
static_assert(is_protocol_delegate_like_v<http1_protocol> && is_protocol_delegate_like_v<http2_protocol> &&
              is_protocol_delegate_like_v<alpn_protocol> && is_protocol_delegate_like_v<websocket_protocol>);
static_assert(is_connection_host_like_v<snicholls::http::detail::session_core>);

#if TS_MOVEABLES_HAS_CONCEPTS
static_assert(protocol_delegate_like<line_protocol> && protocol_delegate_like<streaming_line_protocol> &&
              !protocol_delegate_like<not_const_busy> && !protocol_delegate_like<throwing_protocol_name>);
static_assert(connection_host_like<plain_host> && connection_host_like<h2_host> &&
              !connection_host_like<throwing_live_host> && !connection_host_like<counting_write_host>);
static_assert(protocol_delegate_like<http1_protocol> && protocol_delegate_like<http2_protocol> &&
              protocol_delegate_like<alpn_protocol> && protocol_delegate_like<websocket_protocol>);
static_assert(connection_host_like<snicholls::http::detail::session_core>);
#endif

// Templates over the concepts where there are concepts, and over any type where there are not
template <TS_MOVEABLES_PROTOCOL_DELEGATE Protocol>
std::string protocol_name(const Protocol& p) { return p.name(); }
template <TS_MOVEABLES_CONNECTION_HOST Host>
bool host_live(const Host& h) { return h.live(); }

protocol_conformance how(bool in_deliver, bool streamed, std::size_t requests = 1)
{
    protocol_conformance c;
    c.answer_in_deliver = in_deliver;
    c.streamed = streamed;
    c.requests = requests;
    return c;
}

void test_models_as_themselves()
{
    for (const bool in_deliver : {false, true})
        for (const bool streamed : {false, true}) {
            line_protocol plain;                    // cannot stream: the kit falls back to respond()
            auto f = check_protocol_delegate(plain, "GET /a\n", how(in_deliver, streamed));
            print(f);
            assert(f.empty());
            streaming_line_protocol streams;
            f = check_protocol_delegate(streams, "GET /a\n", how(in_deliver, streamed));
            print(f);
            assert(f.empty());
            line_protocol pipelined;
            f = check_protocol_delegate(pipelined, "GET /a\nPUT /b\nGET /c\n", how(in_deliver, streamed, 3));
            print(f);
            assert(f.empty());
        }
    line_protocol refuses;
    auto f = check_protocol_refuses(refuses, "no-space-is-not-a-request\n");
    print(f);
    assert(f.empty());

    line_protocol named;
    assert(protocol_name(named) == "line");

    plain_host host;
    h2_host negotiated;
    f = check_connection_host(host);
    print(f);
    assert(f.empty());
    f = check_connection_host(negotiated);
    print(f);
    assert(f.empty() && host_live(negotiated));
    pass("protocol concept: no-vtable protocols and hosts pass the kit as themselves, with the optional members and "
         "without");
}

void test_kit_catches_a_broken_protocol()
{
    for (const protocol_fault fault : {protocol_fault::never_busy, protocol_fault::delivers_twice,
                                       protocol_fault::stream_seven, protocol_fault::silent}) {
        line_protocol p(fault);
        assert(check_protocol_delegate(p, "GET /a\n").size() == 1);
    }
    streaming_line_protocol half_hearted(protocol_fault::writes_then_refuses);
    assert(check_protocol_delegate(half_hearted, "GET /a\n", how(false, true)).size() == 1);

    // The bytes hold two requests and the kit is told one; and a request line is not garbage
    line_protocol two;
    assert(!check_protocol_delegate(two, "GET /a\nGET /b\n").empty());
    line_protocol lenient;
    assert(check_protocol_refuses(lenient, "GET /a\n").size() == 2);

    null_alpn_host null_alpn;
    assert(check_connection_host(null_alpn).size() == 1);
    pass("protocol kit: never busy, delivered twice, an invented stream id, a silent answer, writing before "
         "refusing to stream, garbage let through and a null alpn() are all reported");
}

} // namespace

void run_protocol_delegate_concept_tests()
{
    test_models_as_themselves();
    test_kit_catches_a_broken_protocol();
}

#else // !SNICHOLLS_HAS_HTTP_SERVER

void run_protocol_delegate_concept_tests() {}

#endif
