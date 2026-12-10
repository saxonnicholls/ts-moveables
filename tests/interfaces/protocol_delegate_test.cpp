//
//  protocol_delegate_test.cpp (interfaces)
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the interface form of protocol_delegate and connection_host
//  (interfaces/protocol_delegate.hpp) and the adapters between the forms: http1_protocol, http2_protocol and
//  alpn_protocol through the conformance kit as themselves and as protocol_delegate&, a model through
//  protocol_adapter (by value and as a view) and make_protocol_factory, a protocol_delegate through
//  delegate_protocol, and the shipped protocols run on a no-vtable host through connection_host_adapter and
//  connection_host_ref.
//

#include "../test_helpers.hpp"

#include <functional>
#include <memory>
#include <string>

#include "../../TSMoveables/http/http2.hpp"
#include "../../TSMoveables/http/server.hpp"
#include "../support/protocol_models.hpp"

// The server and its protocols are POSIX only: elsewhere there is nothing to run the kit against
#if SNICHOLLS_HAS_HTTP_SERVER

namespace {

using namespace protocol_tests;

protocol_conformance how(bool in_deliver, bool streamed, bool multiplexed = false, const char* alpn = "",
                         std::size_t requests = 1)
{
    protocol_conformance c;
    c.answer_in_deliver = in_deliver;
    c.streamed = streamed;
    c.multiplexed = multiplexed;
    c.alpn = alpn;
    c.requests = requests;
    return c;
}

void test_shipped_protocols()
{
    const parse_limits limits{};
    for (const bool in_deliver : {false, true})
        for (const bool streamed : {false, true}) {
            http1_protocol h1(limits);
            auto f = check_protocol_delegate(h1, http1_get(), how(in_deliver, streamed));
            print(f);
            assert(f.empty());

            http1_protocol pipelined(limits);
            protocol_delegate& as_interface = pipelined;        // held as the interface, which models the concept too
            f = check_protocol_delegate(as_interface, http1_get("/a") + http1_get("/b"),
                                        how(in_deliver, streamed, false, "", 2));
            print(f);
            assert(f.empty());

            http2_protocol h2(limits);
            f = check_protocol_delegate(h2, http2_get(), how(in_deliver, streamed, true));
            print(f);
            assert(f.empty());

            // alpn_protocol decides and hands on: by what was negotiated, and by looking when nothing was
            alpn_protocol sniffs_h1(limits);
            f = check_protocol_delegate(sniffs_h1, http1_get(), how(in_deliver, streamed));
            print(f);
            assert(f.empty());
            alpn_protocol sniffs_h2(limits);
            f = check_protocol_delegate(sniffs_h2, http2_get(), how(in_deliver, streamed, true));
            print(f);
            assert(f.empty());
            alpn_protocol told_h2(limits);
            f = check_protocol_delegate(told_h2, http2_get(), how(in_deliver, streamed, true, "h2"));
            print(f);
            assert(f.empty());
        }

    http1_protocol h1(limits);
    auto f = check_protocol_refuses(h1, "\x01\x02 this is not HTTP\r\n\r\n");
    print(f);
    assert(f.empty());
    http2_protocol h2(limits);
    f = check_protocol_refuses(h2, "GET / HTTP/1.1\r\nHost: x\r\n\r\n");
    print(f);
    assert(f.empty());

    // HTTP/2 multiplexes: told it does not, the kit reports stream 1
    http2_protocol not_zero(limits);
    assert(check_protocol_delegate(not_zero, http2_get()).size() == 1);
    pass("protocol kit: http1_protocol, http2_protocol and alpn_protocol pass, as themselves and through "
         "protocol_delegate&, answered late, at once and as a stream");
}

void test_model_through_adapters()
{
    // Concept to interface, by value and bound to a model by reference
    protocol_adapter<line_protocol> adapted;
    protocol_delegate& ai = adapted;
    auto f = check_protocol_delegate(ai, "GET /a\n");
    print(f);
    assert(f.empty());
    line_protocol model;
    protocol_adapter<line_protocol&> view(model);
    f = check_protocol_delegate(view, "GET /a\n", how(true, false));
    print(f);
    assert(f.empty() && &view.implementation() == &model);

    // The optional members: the model's own where it declares them, the interface's defaults where it does not
    conformance_host host;
    protocol_adapter<line_protocol> without;
    assert(!without.begin_stream(0, response(200), host) && host.written.empty());
    assert(!without.abort_stream(0, host) && without.last_response_bytes() == 0 && without.buffered_bytes() == 0);
    protocol_adapter<streaming_line_protocol> with;
    assert(with.begin_stream(0, response(200), host) && host.written == "200 +\n");
    with.stream_write(0, "abc", 3, host);
    with.end_stream(0, host);
    assert(host.written == "200 +\nabc.\n" && with.last_response_bytes() == host.written.size());
    assert(with.abort_stream(0, host));
    protocol_adapter<streaming_line_protocol> streams;
    f = check_protocol_delegate(streams, "GET /a\n", how(false, true));
    print(f);
    assert(f.empty());

    // A factory of them, the shape server::protocol_factory takes; the server_config reaches the model
    std::function<std::unique_ptr<protocol_delegate>(const server_config&)> factory =
        make_protocol_factory<line_protocol>(protocol_fault::none);
    server_config config;
    config.server_name = "twin";
    std::unique_ptr<protocol_delegate> made = factory(config);
    assert(std::string(made->name()) == "line");
    assert(static_cast<protocol_adapter<line_protocol>&>(*made).implementation().server() == "twin");

    // Interface to concept: what a factory hands out, as a value for templates over protocol_delegate_like
    delegate_protocol owned(std::move(made));
    f = check_protocol_delegate(owned, "GET /a\n");
    print(f);
    assert(f.empty());
    delegate_protocol owned_h1(std::make_unique<http1_protocol>(parse_limits{}));
    f = check_protocol_delegate(owned_h1, http1_get(), how(false, true));
    print(f);
    assert(f.empty() && std::string(owned_h1.delegate().name()) == "http/1.1");

    // A broken model is still broken through both adapters
    protocol_adapter<line_protocol> broken(protocol_fault::silent);
    assert(check_protocol_delegate(broken, "GET /a\n").size() == 1);
    delegate_protocol broken_owned(std::make_unique<protocol_adapter<line_protocol>>(protocol_fault::never_busy));
    assert(check_protocol_delegate(broken_owned, "GET /a\n").size() == 1);

    pass("protocol kit: a no-vtable model passes through protocol_adapter (value and view), a factory and "
         "delegate_protocol; optional members forward or keep the interface's default");
}

void test_hosts_through_adapters()
{
    // Concept to interface: http1_protocol runs on a host with no vtable
    connection_host_adapter<plain_host> host;
    host.implementation().settings.server_name = "twin";
    http1_protocol h1(parse_limits{});
    std::string in = http1_get("/hello");
    assert(h1.consume(in, host) && in.empty());
    assert(host.implementation().paths.size() == 1 && host.implementation().paths[0] == "/hello");
    response res(200);
    res.body = "hi";
    h1.respond(0, std::move(res), host);
    const std::string& out = host.implementation().written;
    assert(out.rfind("HTTP/1.1 200", 0) == 0 && out.find("Server: twin\r\n") != std::string::npos);
    assert(out.find("Date: Thu, 01 Jan 1970 00:00:00 GMT\r\n") != std::string::npos);

    // alpn() is optional: a host without one answers "", and alpn_protocol looks at the bytes; a host bound by
    // reference that negotiated h2 is taken at its word
    assert(std::string(host.alpn()).empty());
    alpn_protocol sniff(parse_limits{});
    connection_host_adapter<plain_host> quiet;
    in = http1_get();
    assert(sniff.consume(in, quiet) && quiet.implementation().next);
    assert(std::string(quiet.implementation().next->name()) == "http/1.1");
    h2_host negotiated;
    connection_host_adapter<h2_host&> view(negotiated);
    assert(std::string(view.alpn()) == "h2" && &view.implementation() == &negotiated);
    alpn_protocol told(parse_limits{});
    in.clear();
    assert(told.consume(in, view) && negotiated.next && std::string(negotiated.next->name()) == "h2");

    // Interface to concept: a host as a value, for templates over connection_host_like
    conformance_host recorded;
    recorded.negotiated = "h2";
    connection_host_ref ref(recorded);
    assert(&ref.host() == &recorded && std::string(ref.alpn()) == "h2" && ref.live());
    ref.write_app("abc", 3);
    assert(recorded.written == "abc");

    auto f = check_connection_host(host);
    print(f);
    assert(f.empty());
    f = check_connection_host(ref);
    print(f);
    assert(f.empty());
    connection_host& as_interface = view;
    f = check_connection_host(as_interface);
    print(f);
    assert(f.empty());

    // A broken model is still broken through the adapter
    connection_host_adapter<null_alpn_host> null_alpn;
    assert(check_connection_host(null_alpn).size() == 1);

    pass("protocol kit: the shipped protocols run on a no-vtable host through connection_host_adapter (value and "
         "view), and a connection_host through connection_host_ref");
}

} // namespace

void run_protocol_delegate_interface_tests()
{
    test_shipped_protocols();
    test_model_through_adapters();
    test_hosts_through_adapters();
}

#else // !SNICHOLLS_HAS_HTTP_SERVER

void run_protocol_delegate_interface_tests() {}

#endif
