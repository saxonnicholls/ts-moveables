//
//  interfaces/protocol_delegate_conformance.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  The one conformance kit for protocol delegates and their hosts: the semantic half of the contract that
//  concepts/protocol_delegate.hpp can only check syntactically. Every protocol runs through it - http1_protocol,
//  http2_protocol, alpn_protocol and any implementation elsewhere - in either form: a protocol_delegate is used as it
//  is, and a model of protocol_delegate_like through protocol_adapter.
//
//      http1_protocol p(limits);
//      auto failures = snicholls::http::check_protocol_delegate(p, "GET / HTTP/1.1\r\nHost: x\r\n\r\n");
//      assert(failures.empty());                   // or print them: each says what broke
//
//  The protocol must be fresh: one instance serves one connection. `wire` is one or more complete requests in the
//  protocol's own wire form, with whatever a connection opens with (a preface, settings). The kit is the connection:
//  conformance_host, below, records what the protocol asks of it, and the kit drives the protocol the way a session
//  does - consume, answer what was delivered, consume again - with no socket and no event loop. A protocol that hands
//  the connection to a successor (switch_protocol) is followed: the successor gets the bytes still buffered, once the
//  first one's consume() has returned.
//
//  What check_protocol_delegate checks:
//
//    - name() is a non-empty string
//    - a fresh protocol is not busy(), is not receiving(), does not ask to close, and holds no buffered_bytes()
//    - half of a single request delivers nothing
//    - the whole of `wire` delivers exactly the number of requests expected (1 unless told), each once
//    - the stream id of every delivery is 0, unless the protocol is declared multiplexed
//    - busy() is true while a delivered request awaits its response, and false once every one is answered
//    - an answer reaches the connection: respond() writes to the host, or leaves buffered_bytes() to be written
//    - with everything consumed and answered, receiving() is false: no partial request is buffered
//    - answered as a stream: begin_stream() either returns false and has written nothing (the protocol cannot stream,
//      and the kit then answers with respond()), or returns true, takes the pieces and end_stream(), and the request
//      is then answered like any other
//
//  The answer is given after consume() has returned (a handler that went elsewhere), or from inside deliver() (a
//  handler that answered at once): a session does both, so run both, each on a fresh protocol.
//
//  check_protocol_refuses(fresh, bytes) is the check for input that is not the protocol: nothing is delivered, and the
//  protocol ends the connection, by protocol_failure() or by close_after_flush().
//
//  check_connection_host(host) is the small half for a host: alpn() and http_date() are C strings and never null
//  (alpn() is empty when nothing was negotiated), and alpn() does not change from one call to the next.
//
//  Not checked: what the response bytes are (that is the protocol's own test), abort_stream, and that a host defers
//  switch_protocol until consume() has returned (only a host that owns its delegate can show that).
//
//  Returns the failures as messages rather than asserting, so a test framework of any kind can report them. C++17.
//

#ifndef interfaces_protocol_delegate_conformance_hpp
#define interfaces_protocol_delegate_conformance_hpp

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "../concepts/protocol_delegate.hpp"

namespace snicholls {
namespace http {

// The connection the kit gives a protocol: it records everything asked of it
class conformance_host final : public connection_host {
public:
    struct delivery {
        std::string method;
        std::string path;
        std::uint64_t stream;
    };

    std::vector<delivery> delivered;                    // every deliver(), in order
    std::string written;                                // every write_app(), concatenated
    int failures = 0;                                   // protocol_failure() calls
    int failure_status = 0;                             // the last one's status
    std::unique_ptr<protocol_delegate> next;            // what switch_protocol() was last given
    std::function<void(request&, std::uint64_t)> on_deliver;    // called from inside deliver(), when set
    server_config settings;
    std::string negotiated;                             // what alpn() answers
    bool alive = true;                                  // what live() answers

    void deliver(request& req, std::uint64_t stream) override
    {
        delivered.push_back(delivery{req.method_text, req.path, stream});
        if (on_deliver)
            on_deliver(req, stream);
    }
    void write_app(const char* data, std::size_t n) override { written.append(data, n); }
    void protocol_failure(int status, const char*) override
    {
        ++failures;
        failure_status = status;
    }
    const server_config& config() const noexcept override { return settings; }
    const char* http_date() override { return "Thu, 01 Jan 1970 00:00:00 GMT"; }
    bool live() const noexcept override { return alive; }
    const char* alpn() const noexcept override { return negotiated.c_str(); }
    void switch_protocol(std::unique_ptr<protocol_delegate> to) override { next = std::move(to); }
};

struct protocol_conformance {
    std::size_t requests = 1;           // complete requests in the wire bytes
    bool multiplexed = false;           // false: every stream id must be 0
    bool answer_in_deliver = false;     // answer from inside deliver(), not after consume() has returned
    bool streamed = false;              // answer with begin_stream / stream_write / end_stream
    std::string alpn;                   // what the connection negotiated, for a protocol that asks
};

namespace detail {

// The session's loop: consume, and while the protocol hands the connection on, give the successor what is left
inline void drive_protocol(protocol_delegate*& current, std::unique_ptr<protocol_delegate>& owned, std::string& in,
                           conformance_host& host)
{
    for (int handed_on = 0; handed_on < 8; ++handed_on) {
        current->consume(in, host);
        if (!host.next || !host.live())
            break;
        protocol_delegate* const successor = host.next.get();
        current = successor;                        // before the old one goes: an answer must never reach it
        owned = std::move(host.next);               // the old one's consume() has returned: it may go
    }
}

inline std::vector<std::string> check_protocol(protocol_delegate& fresh, const std::string& wire,
                                               const protocol_conformance& expect)
{
    std::vector<std::string> failures;
    conformance_host host;
    host.negotiated = expect.alpn;
    std::unique_ptr<protocol_delegate> owned;
    protocol_delegate* current = &fresh;

    const char* const name = fresh.name();
    if (!name || !*name)
        failures.push_back("name() is null or empty");
    if (fresh.busy())
        failures.push_back("a fresh protocol is busy(): no request has been delivered");
    if (fresh.receiving())
        failures.push_back("a fresh protocol is receiving(): no bytes have arrived");
    if (fresh.close_after_flush())
        failures.push_back("a fresh protocol asks to close");
    if (fresh.buffered_bytes() != 0)
        failures.push_back("a fresh protocol holds buffered_bytes()");

    std::size_t answered = 0;
    bool silent = false, wrote_refusing = false, busy_after_stream = false;
    const auto answer = [&](std::uint64_t stream) {
        const std::size_t before = host.written.size();
        bool done = false;
        if (expect.streamed) {
            response head(200);
            head.headers.set("Content-Type", "text/plain");
            if (current->begin_stream(stream, std::move(head), host)) {
                static const char piece[] = "conformance piece\n";
                current->stream_write(stream, piece, sizeof piece - 1, host);
                current->stream_write(stream, piece, sizeof piece - 1, host);
                current->end_stream(stream, host);
                done = true;
            } else if (host.written.size() != before) {
                wrote_refusing = true;
            }
        }
        if (!done) {
            response res(200);
            res.headers.set("Content-Type", "text/plain");
            res.body = "conformance\n";
            current->respond(stream, std::move(res), host);
        }
        if (host.written.size() == before && current->buffered_bytes() == 0)
            silent = true;
        if (done && !expect.multiplexed && current->busy())
            busy_after_stream = true;
        ++answered;
    };
    if (expect.answer_in_deliver)
        host.on_deliver = [&](request&, std::uint64_t stream) { answer(stream); };

    bool idle_while_owed = false;
    const auto settle = [&] {
        if (answered < host.delivered.size() && !current->busy())
            idle_while_owed = true;
        while (answered < host.delivered.size())
            answer(host.delivered[answered].stream);
    };

    std::string in = wire.substr(0, wire.size() / 2);
    drive_protocol(current, owned, in, host);
    if (expect.requests == 1 && !host.delivered.empty())
        failures.push_back("half of a request was delivered as a request");
    settle();
    in += wire.substr(wire.size() / 2);
    for (std::size_t round = 0; round < expect.requests + 2; ++round) {
        const std::size_t seen = host.delivered.size();
        const std::size_t left = in.size();
        drive_protocol(current, owned, in, host);
        settle();
        if (host.delivered.size() == seen && in.size() == left)
            break;                                  // nothing moved: it is waiting for more bytes, or finished
    }

    if (host.delivered.size() != expect.requests)
        failures.push_back("delivered " + std::to_string(host.delivered.size()) + " requests from bytes that hold " +
                           std::to_string(expect.requests));
    if (!expect.multiplexed)
        for (const auto& d : host.delivered)
            if (d.stream != 0) {
                failures.push_back("delivered on stream " + std::to_string(d.stream) +
                                   ": the stream id is 0 unless the protocol multiplexes");
                break;
            }
    if (idle_while_owed)
        failures.push_back("busy() was false while a delivered request awaited its response");
    if (silent)
        failures.push_back("an answer wrote nothing to the host and left no buffered_bytes()");
    if (wrote_refusing)
        failures.push_back("begin_stream() returned false, which says the protocol cannot stream, and had written "
                           "to the host");
    if (busy_after_stream)
        failures.push_back("busy() was true after end_stream()");
    if (answered == host.delivered.size() && current->busy())
        failures.push_back("busy() is true with every delivered request answered");
    if (in.empty() && !current->close_after_flush() && current->receiving())
        failures.push_back("receiving() is true with every byte consumed and every request answered");
    if (host.failures != 0)
        failures.push_back("protocol_failure(" + std::to_string(host.failure_status) + ") on well-formed requests");
    return failures;
}

inline std::vector<std::string> check_refuses(protocol_delegate& fresh, const std::string& bytes,
                                              const std::string& alpn)
{
    std::vector<std::string> failures;
    conformance_host host;
    host.negotiated = alpn;
    std::unique_ptr<protocol_delegate> owned;
    std::string in = bytes;
    protocol_delegate* current = &fresh;
    drive_protocol(current, owned, in, host);
    if (!host.delivered.empty())
        failures.push_back("delivered " + std::to_string(host.delivered.size()) +
                           " requests from bytes that are not the protocol");
    if (host.failures == 0 && !current->close_after_flush())
        failures.push_back("bytes that are not the protocol left the connection open: neither protocol_failure() "
                           "nor close_after_flush()");
    return failures;
}

} // namespace detail

// A fresh protocol, in either form, against requests in its own wire form
template <typename Protocol>
std::vector<std::string> check_protocol_delegate(Protocol& fresh, const std::string& wire,
                                                 const protocol_conformance& expect = protocol_conformance())
{
    static_assert(is_protocol_delegate_like_v<Protocol>,
                  "check_protocol_delegate: the protocol must be protocol_delegate_like");
    if constexpr (std::is_base_of_v<protocol_delegate, Protocol>) {
        return detail::check_protocol(fresh, wire, expect);
    } else {
        protocol_adapter<Protocol&> as_interface(fresh);
        return detail::check_protocol(as_interface, wire, expect);
    }
}

// A fresh protocol, in either form, against bytes it must refuse
template <typename Protocol>
std::vector<std::string> check_protocol_refuses(Protocol& fresh, const std::string& bytes,
                                                const std::string& alpn = std::string())
{
    static_assert(is_protocol_delegate_like_v<Protocol>,
                  "check_protocol_refuses: the protocol must be protocol_delegate_like");
    if constexpr (std::is_base_of_v<protocol_delegate, Protocol>) {
        return detail::check_refuses(fresh, bytes, alpn);
    } else {
        protocol_adapter<Protocol&> as_interface(fresh);
        return detail::check_refuses(as_interface, bytes, alpn);
    }
}

// A host, in either form: what a protocol reads from it is always there to read
template <typename Host>
std::vector<std::string> check_connection_host(Host& host)
{
    static_assert(is_connection_host_like_v<Host>, "check_connection_host: the host must be connection_host_like");
    std::vector<std::string> failures;
    if (!host.http_date())
        failures.push_back("http_date() is null");
    if constexpr (detail::has_host_alpn<Host>::value) {
        const char* const first = host.alpn();
        const char* const again = host.alpn();
        if (!first || !again)
            failures.push_back("alpn() is null: it is an empty string when nothing was negotiated");
        else if (std::string(first) != again)
            failures.push_back("alpn() changed from one call to the next");
    }
    return failures;
}

} // namespace http
} // namespace snicholls

#endif /* interfaces_protocol_delegate_conformance_hpp */
