//
//  protocol_models.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Test models of protocol_delegate_like and connection_host_like shared by
//  tests/concepts/protocol_delegate_test.cpp and tests/interfaces/protocol_delegate_test.cpp: a working protocol with
//  no vtable that declares none of the optional members, one that declares them all, hosts with and without alpn(),
//  models that are nearly right (the traits must refuse them), and faults to choose (the conformance kit must catch
//  each). Also the bytes of one request in HTTP/1.1 and in HTTP/2, for the shipped protocols.
//

#ifndef ts_moveables_tests_protocol_models_hpp
#define ts_moveables_tests_protocol_models_hpp

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../../TSMoveables/concepts/protocol_delegate.hpp"
#include "../../TSMoveables/interfaces/protocol_delegate_conformance.hpp"

namespace protocol_tests {

using namespace snicholls::http;

enum class protocol_fault { none, never_busy, delivers_twice, stream_seven, silent, writes_then_refuses };

// A model of protocol_delegate_like with no vtable: each line "METHOD PATH\n" is a request, answered by
// "STATUS BODY". One request at a time, like HTTP/1.1. It declares none of the optional members.
class line_protocol {
public:
    line_protocol() = default;
    explicit line_protocol(protocol_fault f) : fault_(f) {}
    line_protocol(const server_config& config, protocol_fault f) : fault_(f), server_(config.server_name) {}

    const char* name() const noexcept { return "line"; }
    bool consume(std::string& in, connection_host& host)
    {
        while (!awaiting_ && !closed_) {
            const std::size_t nl = in.find('\n');
            partial_ = (nl == std::string::npos && !in.empty());
            if (nl == std::string::npos)
                break;
            const std::string line = in.substr(0, nl);
            in.erase(0, nl + 1);
            const std::size_t sp = line.find(' ');
            if (sp == std::string::npos) {
                closed_ = true;
                host.protocol_failure(400, "not a request line");
                return false;
            }
            request req;
            req.method_text = line.substr(0, sp);
            req.path = line.substr(sp + 1);
            awaiting_ = true;
            host.deliver(req, fault_ == protocol_fault::stream_seven ? 7 : 0);
            if (fault_ == protocol_fault::delivers_twice)
                host.deliver(req, 0);
            if (!host.live())
                return false;
        }
        return true;
    }
    void respond(std::uint64_t, response&& res, connection_host& host)
    {
        const std::string out = std::to_string(res.status) + " " + res.body;
        if (fault_ != protocol_fault::silent)
            host.write_app(out.data(), out.size());
        awaiting_ = false;
    }
    bool close_after_flush() const noexcept { return closed_; }
    bool busy() const noexcept { return awaiting_ && fault_ != protocol_fault::never_busy; }
    bool receiving() const noexcept { return partial_; }

    const std::string& server() const noexcept { return server_; }

protected:
    protocol_fault fault_ = protocol_fault::none;
    std::string server_;
    bool awaiting_ = false;
    bool partial_ = false;
    bool closed_ = false;
};

// The same protocol with every optional member declared: it streams, counts what it wrote and can fail one exchange
class streaming_line_protocol : public line_protocol {
public:
    using line_protocol::line_protocol;

    std::size_t last_response_bytes() const noexcept { return last_; }
    std::size_t buffered_bytes() const noexcept { return 0; }
    bool begin_stream(std::uint64_t, response&& head, connection_host& host)
    {
        const std::string out = std::to_string(head.status) + " +\n";
        host.write_app(out.data(), out.size());
        last_ = out.size();
        if (fault_ == protocol_fault::writes_then_refuses)
            return false;
        streaming_ = true;
        return true;
    }
    void stream_write(std::uint64_t, const char* data, std::size_t n, connection_host& host)
    {
        if (!streaming_)
            return;
        host.write_app(data, n);
        last_ += n;
    }
    void end_stream(std::uint64_t, connection_host& host)
    {
        if (!streaming_)
            return;
        host.write_app(".\n", 2);
        last_ += 2;
        streaming_ = false;
        awaiting_ = false;
    }
    bool abort_stream(std::uint64_t, connection_host& host)
    {
        host.write_app("!\n", 2);
        streaming_ = false;
        awaiting_ = false;
        return true;
    }

private:
    std::size_t last_ = 0;
    bool streaming_ = false;
};

// Nearly right: busy() is not const, and name() may throw
struct not_const_busy : line_protocol {
    bool busy() noexcept { return false; }
};
struct throwing_protocol_name : line_protocol {
    const char* name() const { return "line"; }
};

// A model of connection_host_like with no vtable and no alpn(): the optional member left out
struct plain_host {
    std::vector<std::string> paths;
    std::string written;
    int failed = 0;
    std::unique_ptr<protocol_delegate> next;
    server_config settings;
    bool alive = true;

    void deliver(request& req, std::uint64_t) { paths.push_back(req.path); }
    void write_app(const char* data, std::size_t n) { written.append(data, n); }
    void protocol_failure(int status, const char*) { failed = status; }
    const server_config& config() const noexcept { return settings; }
    const char* http_date() { return "Thu, 01 Jan 1970 00:00:00 GMT"; }
    bool live() const noexcept { return alive; }
    void switch_protocol(std::unique_ptr<protocol_delegate> to) { next = std::move(to); }
};

// The same host on a connection that negotiated h2, and one that answers alpn() with a null pointer
struct h2_host : plain_host {
    const char* alpn() const noexcept { return "h2"; }
};
struct null_alpn_host : plain_host {
    const char* alpn() const noexcept { return nullptr; }
};

// Nearly right: live() may throw, and write_app says how much it took
struct throwing_live_host : plain_host {
    bool live() const { return true; }
};
struct counting_write_host : plain_host {
    std::size_t write_app(const char*, std::size_t n) { return n; }
};

// One request, GET /, as each shipped protocol reads it
inline std::string http1_get(const std::string& path = "/")
{
    return "GET " + path + " HTTP/1.1\r\nHost: x\r\n\r\n";
}

inline std::string http2_get()
{
    std::string w = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";                  // the client preface
    w.append("\x00\x00\x00\x04\x00\x00\x00\x00\x00", 9);                  // SETTINGS, empty
    w.append("\x00\x00\x06\x01\x05\x00\x00\x00\x01", 9);                  // HEADERS, END_STREAM | END_HEADERS, stream 1
    w.append("\x82\x86\x84\x41\x01x", 6);                                 // GET, http, /, :authority x
    return w;
}

inline void print(const std::vector<std::string>& failures)
{
    for (const auto& f : failures)
        std::cerr << "  protocol conformance: " << f << "\n";
}

} // namespace protocol_tests

#endif /* ts_moveables_tests_protocol_models_hpp */
