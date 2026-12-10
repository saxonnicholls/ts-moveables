//
//  concepts/protocol_delegate.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  The concept twin of interfaces/protocol_delegate.hpp: "how bytes become requests" (HTTP/1.1, HTTP/2, WebSocket
//  after an Upgrade) and what a protocol may ask of its connection, as compile-time constraints instead of vtables.
//
//  The interfaces stay the right tool where a protocol is chosen at run time and held by pointer, which is every
//  connection: the server's protocol factory returns a unique_ptr<protocol_delegate>, ALPN or an Upgrade replaces it
//  mid-connection, and each delegate is handed its connection as a connection_host&. The concepts serve the other
//  side: a protocol or a host written as a plain class, with no vtable, that is still checked against the contract at
//  compile time, and handed to that code through an adapter.
//
//    protocol_delegate_like<T>        the required members of protocol_delegate as a concept, with their exact
//                                     types, const and noexcept: name, consume, respond, close_after_flush, busy,
//                                     receiving. A model takes its connection as a connection_host& (a member
//                                     template over the host does too).
//    connection_host_like<T>          the required members of connection_host: deliver, write_app, protocol_failure,
//                                     config, http_date, live, switch_protocol.
//    is_protocol_delegate_like_v<T>, is_connection_host_like_v<T>
//                                     the same tests as C++17 traits.
//    protocol_adapter<Impl>, connection_host_adapter<Impl>
//                                     concept to interface: the interface implemented by forwarding to a model, held
//                                     by value, or bound to one when Impl is a reference.
//    delegate_protocol                interface to concept: a value type holding a unique_ptr<protocol_delegate>
//                                     (what a protocol factory returns), for templates over protocol_delegate_like.
//    connection_host_ref              interface to concept: a value that refers to a connection_host (a connection is
//                                     its own host and is never owned by its protocol), for templates over
//                                     connection_host_like.
//    make_protocol_factory<Impl>      a callable shaped like the server's protocol factory that builds
//                                     protocol_adapter<Impl>s from the server_config.
//
//  The interfaces give some members a default, and those are optional in the concepts. A model declares the ones it
//  means, with the interface's exact signature; the adapter forwards those and keeps the interface's default for the
//  rest:
//
//    protocol_delegate    last_response_bytes (0), buffered_bytes (0), begin_stream (false: cannot stream),
//                         stream_write (nothing), end_stream (nothing), abort_stream (false: cannot fail one
//                         exchange on its own)
//    connection_host      alpn ("": nothing was negotiated)
//
//  An optional member that is present with the wrong return type, or without the interface's const and noexcept,
//  does not compile in the adapter: it is never silently ignored.
//
//  The concepts are syntactic only. The semantics - a complete request is delivered once, busy() is true exactly
//  while one awaits its response, the stream id is 0 unless the protocol multiplexes, a protocol that cannot stream
//  says so and writes nothing - are the interface's contract, and interfaces/protocol_delegate_conformance.hpp is
//  the one kit that checks them, for either form.
//
//  The shipped implementations (http1_protocol and the session in http/server.hpp, http2_protocol and alpn_protocol
//  in http/http2.hpp, websocket_protocol in http/websocket.hpp) are asserted against these concepts in the tests and
//  not here: implementing a protocol should not mean including the whole server.
//
//  C++17 like the interfaces; the concepts themselves need C++20 concepts.
//

#ifndef concepts_protocol_delegate_hpp
#define concepts_protocol_delegate_hpp

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

#include "../interfaces/protocol_delegate.hpp"
#include "detect.hpp"

namespace snicholls {
namespace http {

namespace detail {

template <typename T, typename = void>
struct is_protocol_delegate_like : std::false_type {};

template <typename T>
struct is_protocol_delegate_like<T, std::void_t<
    decltype(std::declval<const T&>().name()),
    decltype(std::declval<T&>().consume(std::declval<std::string&>(), std::declval<connection_host&>())),
    decltype(std::declval<T&>().respond(std::uint64_t{}, std::declval<response&&>(),
                                        std::declval<connection_host&>())),
    decltype(std::declval<const T&>().close_after_flush()),
    decltype(std::declval<const T&>().busy()),
    decltype(std::declval<const T&>().receiving())>>
    : std::bool_constant<
          std::is_same_v<decltype(std::declval<const T&>().name()), const char*> &&
          noexcept(std::declval<const T&>().name()) &&
          std::is_same_v<decltype(std::declval<T&>().consume(std::declval<std::string&>(),
                                                             std::declval<connection_host&>())),
                         bool> &&
          std::is_same_v<decltype(std::declval<T&>().respond(std::uint64_t{}, std::declval<response&&>(),
                                                             std::declval<connection_host&>())),
                         void> &&
          std::is_same_v<decltype(std::declval<const T&>().close_after_flush()), bool> &&
          noexcept(std::declval<const T&>().close_after_flush()) &&
          std::is_same_v<decltype(std::declval<const T&>().busy()), bool> &&
          noexcept(std::declval<const T&>().busy()) &&
          std::is_same_v<decltype(std::declval<const T&>().receiving()), bool> &&
          noexcept(std::declval<const T&>().receiving())> {};

template <typename T, typename = void>
struct is_connection_host_like : std::false_type {};

template <typename T>
struct is_connection_host_like<T, std::void_t<
    decltype(std::declval<T&>().deliver(std::declval<request&>(), std::uint64_t{})),
    decltype(std::declval<T&>().write_app(std::declval<const char*>(), std::size_t{})),
    decltype(std::declval<T&>().protocol_failure(int{}, std::declval<const char*>())),
    decltype(std::declval<const T&>().config()),
    decltype(std::declval<T&>().http_date()),
    decltype(std::declval<const T&>().live()),
    decltype(std::declval<T&>().switch_protocol(std::declval<std::unique_ptr<protocol_delegate>>()))>>
    : std::bool_constant<
          std::is_same_v<decltype(std::declval<T&>().deliver(std::declval<request&>(), std::uint64_t{})), void> &&
          std::is_same_v<decltype(std::declval<T&>().write_app(std::declval<const char*>(), std::size_t{})), void> &&
          std::is_same_v<decltype(std::declval<T&>().protocol_failure(int{}, std::declval<const char*>())), void> &&
          std::is_same_v<decltype(std::declval<const T&>().config()), const server_config&> &&
          noexcept(std::declval<const T&>().config()) &&
          std::is_same_v<decltype(std::declval<T&>().http_date()), const char*> &&
          std::is_same_v<decltype(std::declval<const T&>().live()), bool> &&
          noexcept(std::declval<const T&>().live()) &&
          std::is_same_v<decltype(std::declval<T&>().switch_protocol(
                             std::declval<std::unique_ptr<protocol_delegate>>())),
                         void>> {};

// The optional members: whether a model declares one at all. The adapters assert its exact shape where they use it.
template <typename T, typename = void>
struct has_last_response_bytes : std::false_type {};
template <typename T>
struct has_last_response_bytes<T, std::void_t<decltype(std::declval<T&>().last_response_bytes())>> : std::true_type {};

template <typename T, typename = void>
struct has_buffered_bytes : std::false_type {};
template <typename T>
struct has_buffered_bytes<T, std::void_t<decltype(std::declval<T&>().buffered_bytes())>> : std::true_type {};

template <typename T, typename = void>
struct has_begin_stream : std::false_type {};
template <typename T>
struct has_begin_stream<T, std::void_t<decltype(std::declval<T&>().begin_stream(
                               std::uint64_t{}, std::declval<response&&>(), std::declval<connection_host&>()))>>
    : std::true_type {};

template <typename T, typename = void>
struct has_stream_write : std::false_type {};
template <typename T>
struct has_stream_write<T, std::void_t<decltype(std::declval<T&>().stream_write(
                               std::uint64_t{}, std::declval<const char*>(), std::size_t{},
                               std::declval<connection_host&>()))>>
    : std::true_type {};

template <typename T, typename = void>
struct has_end_stream : std::false_type {};
template <typename T>
struct has_end_stream<T, std::void_t<decltype(std::declval<T&>().end_stream(std::uint64_t{},
                                                                           std::declval<connection_host&>()))>>
    : std::true_type {};

template <typename T, typename = void>
struct has_abort_stream : std::false_type {};
template <typename T>
struct has_abort_stream<T, std::void_t<decltype(std::declval<T&>().abort_stream(std::uint64_t{},
                                                                               std::declval<connection_host&>()))>>
    : std::true_type {};

template <typename T, typename = void>
struct has_host_alpn : std::false_type {};
template <typename T>
struct has_host_alpn<T, std::void_t<decltype(std::declval<T&>().alpn())>> : std::true_type {};

} // namespace detail

// Whether T has protocol_delegate's required members: the C++17 spelling of protocol_delegate_like
template <typename T>
inline constexpr bool is_protocol_delegate_like_v = detail::is_protocol_delegate_like<std::remove_cv_t<T>>::value;

// Whether T has connection_host's required members: the C++17 spelling of connection_host_like
template <typename T>
inline constexpr bool is_connection_host_like_v = detail::is_connection_host_like<std::remove_cv_t<T>>::value;

#if TS_MOVEABLES_HAS_CONCEPTS
template <typename T>
concept protocol_delegate_like =
    requires(const T& t) {
        { t.name() } noexcept -> std::same_as<const char*>;
        { t.close_after_flush() } noexcept -> std::same_as<bool>;
        { t.busy() } noexcept -> std::same_as<bool>;
        { t.receiving() } noexcept -> std::same_as<bool>;
    } &&
    requires(T& t, std::string& in, std::uint64_t stream, response&& res, connection_host& host) {
        { t.consume(in, host) } -> std::same_as<bool>;
        { t.respond(stream, std::move(res), host) } -> std::same_as<void>;
    };

template <typename T>
concept connection_host_like =
    requires(const T& t) {
        { t.config() } noexcept -> std::same_as<const server_config&>;
        { t.live() } noexcept -> std::same_as<bool>;
    } &&
    requires(T& t, request& req, std::uint64_t stream, const char* data, std::size_t n, int status,
             std::unique_ptr<protocol_delegate> next) {
        { t.deliver(req, stream) } -> std::same_as<void>;
        { t.write_app(data, n) } -> std::same_as<void>;
        { t.protocol_failure(status, data) } -> std::same_as<void>;
        { t.http_date() } -> std::same_as<const char*>;
        { t.switch_protocol(std::move(next)) } -> std::same_as<void>;
    };
#define TS_MOVEABLES_PROTOCOL_DELEGATE ::snicholls::http::protocol_delegate_like
#define TS_MOVEABLES_CONNECTION_HOST ::snicholls::http::connection_host_like
#else
#define TS_MOVEABLES_PROTOCOL_DELEGATE typename
#define TS_MOVEABLES_CONNECTION_HOST typename
#endif

// Concept to interface: protocol_delegate implemented by forwarding to a model. The optional members go to the
// model when it declares them and to the interface's default when it does not.
template <typename Impl>
class protocol_adapter final : public protocol_delegate {
    static_assert(is_protocol_delegate_like_v<std::remove_reference_t<Impl>>,
                  "snicholls::http::protocol_adapter: Impl does not have protocol_delegate's required members "
                  "(name, consume, respond, close_after_flush, busy, receiving, with their exact types)");

public:
    using implementation_type = std::remove_reference_t<Impl>;

    template <typename... Args, std::enable_if_t<std::is_constructible_v<Impl, Args...>, int> = 0>
    explicit protocol_adapter(Args&&... args) noexcept(std::is_nothrow_constructible_v<Impl, Args...>)
        : impl_(std::forward<Args>(args)...)
    {
    }

    implementation_type& implementation() noexcept { return impl_; }
    const implementation_type& implementation() const noexcept { return impl_; }

    const char* name() const noexcept override { return impl_.name(); }
    bool consume(std::string& in, connection_host& host) override { return impl_.consume(in, host); }
    void respond(std::uint64_t stream, response&& res, connection_host& host) override
    {
        impl_.respond(stream, std::move(res), host);
    }
    bool close_after_flush() const noexcept override { return impl_.close_after_flush(); }
    bool busy() const noexcept override { return impl_.busy(); }
    bool receiving() const noexcept override { return impl_.receiving(); }

    std::size_t last_response_bytes() const noexcept override
    {
        if constexpr (detail::has_last_response_bytes<implementation_type>::value) {
            static_assert(std::is_same_v<decltype(std::declval<const implementation_type&>().last_response_bytes()),
                                         std::size_t> &&
                          noexcept(std::declval<const implementation_type&>().last_response_bytes()),
                          "protocol_adapter: std::size_t last_response_bytes() const noexcept");
            return impl_.last_response_bytes();
        } else {
            return protocol_delegate::last_response_bytes();
        }
    }
    std::size_t buffered_bytes() const noexcept override
    {
        if constexpr (detail::has_buffered_bytes<implementation_type>::value) {
            static_assert(std::is_same_v<decltype(std::declval<const implementation_type&>().buffered_bytes()),
                                         std::size_t> &&
                          noexcept(std::declval<const implementation_type&>().buffered_bytes()),
                          "protocol_adapter: std::size_t buffered_bytes() const noexcept");
            return impl_.buffered_bytes();
        } else {
            return protocol_delegate::buffered_bytes();
        }
    }
    bool begin_stream(std::uint64_t stream, response&& headers, connection_host& host) override
    {
        if constexpr (detail::has_begin_stream<implementation_type>::value) {
            static_assert(std::is_same_v<decltype(impl_.begin_stream(stream, std::move(headers), host)), bool>,
                          "protocol_adapter: bool begin_stream(std::uint64_t, response&&, connection_host&)");
            return impl_.begin_stream(stream, std::move(headers), host);
        } else {
            return protocol_delegate::begin_stream(stream, std::move(headers), host);
        }
    }
    void stream_write(std::uint64_t stream, const char* data, std::size_t n, connection_host& host) override
    {
        if constexpr (detail::has_stream_write<implementation_type>::value) {
            static_assert(std::is_same_v<decltype(impl_.stream_write(stream, data, n, host)), void>,
                          "protocol_adapter: void stream_write(std::uint64_t, const char*, std::size_t, "
                          "connection_host&)");
            impl_.stream_write(stream, data, n, host);
        } else {
            protocol_delegate::stream_write(stream, data, n, host);
        }
    }
    void end_stream(std::uint64_t stream, connection_host& host) override
    {
        if constexpr (detail::has_end_stream<implementation_type>::value) {
            static_assert(std::is_same_v<decltype(impl_.end_stream(stream, host)), void>,
                          "protocol_adapter: void end_stream(std::uint64_t, connection_host&)");
            impl_.end_stream(stream, host);
        } else {
            protocol_delegate::end_stream(stream, host);
        }
    }
    bool abort_stream(std::uint64_t stream, connection_host& host) override
    {
        if constexpr (detail::has_abort_stream<implementation_type>::value) {
            static_assert(std::is_same_v<decltype(impl_.abort_stream(stream, host)), bool>,
                          "protocol_adapter: bool abort_stream(std::uint64_t, connection_host&)");
            return impl_.abort_stream(stream, host);
        } else {
            return protocol_delegate::abort_stream(stream, host);
        }
    }

private:
    Impl impl_;
};

// Concept to interface: connection_host implemented by forwarding to a model
template <typename Impl>
class connection_host_adapter final : public connection_host {
    static_assert(is_connection_host_like_v<std::remove_reference_t<Impl>>,
                  "snicholls::http::connection_host_adapter: Impl does not have connection_host's required members "
                  "(deliver, write_app, protocol_failure, config, http_date, live, switch_protocol, with their "
                  "exact types)");

public:
    using implementation_type = std::remove_reference_t<Impl>;

    template <typename... Args, std::enable_if_t<std::is_constructible_v<Impl, Args...>, int> = 0>
    explicit connection_host_adapter(Args&&... args) noexcept(std::is_nothrow_constructible_v<Impl, Args...>)
        : impl_(std::forward<Args>(args)...)
    {
    }

    implementation_type& implementation() noexcept { return impl_; }
    const implementation_type& implementation() const noexcept { return impl_; }

    void deliver(request& req, std::uint64_t stream) override { impl_.deliver(req, stream); }
    void write_app(const char* data, std::size_t n) override { impl_.write_app(data, n); }
    void protocol_failure(int status, const char* reason) override { impl_.protocol_failure(status, reason); }
    const server_config& config() const noexcept override { return impl_.config(); }
    const char* http_date() override { return impl_.http_date(); }
    bool live() const noexcept override { return impl_.live(); }
    void switch_protocol(std::unique_ptr<protocol_delegate> next) override { impl_.switch_protocol(std::move(next)); }

    const char* alpn() const noexcept override
    {
        if constexpr (detail::has_host_alpn<implementation_type>::value) {
            static_assert(std::is_same_v<decltype(std::declval<const implementation_type&>().alpn()), const char*> &&
                          noexcept(std::declval<const implementation_type&>().alpn()),
                          "connection_host_adapter: const char* alpn() const noexcept");
            return impl_.alpn();
        } else {
            return connection_host::alpn();
        }
    }

private:
    Impl impl_;
};

// Interface to concept: a value that models protocol_delegate_like by forwarding to a protocol_delegate it owns
// (what a protocol factory hands out). It declares every optional member, because the interface answers them all.
class delegate_protocol {
public:
    explicit delegate_protocol(std::unique_ptr<protocol_delegate> p) noexcept : p_(std::move(p)) {}

    protocol_delegate& delegate() noexcept { return *p_; }
    const protocol_delegate& delegate() const noexcept { return *p_; }
    std::unique_ptr<protocol_delegate> release() noexcept { return std::move(p_); }

    const char* name() const noexcept { return p_->name(); }
    bool consume(std::string& in, connection_host& host) { return p_->consume(in, host); }
    void respond(std::uint64_t stream, response&& res, connection_host& host)
    {
        p_->respond(stream, std::move(res), host);
    }
    bool close_after_flush() const noexcept { return p_->close_after_flush(); }
    bool busy() const noexcept { return p_->busy(); }
    bool receiving() const noexcept { return p_->receiving(); }
    std::size_t last_response_bytes() const noexcept { return p_->last_response_bytes(); }
    std::size_t buffered_bytes() const noexcept { return p_->buffered_bytes(); }
    bool begin_stream(std::uint64_t stream, response&& headers, connection_host& host)
    {
        return p_->begin_stream(stream, std::move(headers), host);
    }
    void stream_write(std::uint64_t stream, const char* data, std::size_t n, connection_host& host)
    {
        p_->stream_write(stream, data, n, host);
    }
    void end_stream(std::uint64_t stream, connection_host& host) { p_->end_stream(stream, host); }
    bool abort_stream(std::uint64_t stream, connection_host& host) { return p_->abort_stream(stream, host); }

private:
    std::unique_ptr<protocol_delegate> p_;
};

// Interface to concept: a value that models connection_host_like by forwarding to a connection_host it refers to
// and does not own. The host must outlive it, as a connection outlives its protocol's calls.
class connection_host_ref {
public:
    explicit connection_host_ref(connection_host& h) noexcept : h_(&h) {}

    connection_host& host() const noexcept { return *h_; }

    void deliver(request& req, std::uint64_t stream) { h_->deliver(req, stream); }
    void write_app(const char* data, std::size_t n) { h_->write_app(data, n); }
    void protocol_failure(int status, const char* reason) { h_->protocol_failure(status, reason); }
    const server_config& config() const noexcept { return h_->config(); }
    const char* http_date() { return h_->http_date(); }
    bool live() const noexcept { return h_->live(); }
    const char* alpn() const noexcept { return h_->alpn(); }
    void switch_protocol(std::unique_ptr<protocol_delegate> next) { h_->switch_protocol(std::move(next)); }

private:
    connection_host* h_;
};

// A protocol factory for a model: each call builds Impl from the server_config and the stored arguments
// (Impl(config, args...) when that compiles, else Impl(args...)), wrapped in a protocol_adapter
template <typename Impl, typename... Args>
auto make_protocol_factory(Args... args)
{
    return [args...](const server_config& config) -> std::unique_ptr<protocol_delegate> {
        if constexpr (std::is_constructible_v<Impl, const server_config&, const Args&...>) {
            return std::make_unique<protocol_adapter<Impl>>(config, args...);
        } else {
            (void)config;
            return std::make_unique<protocol_adapter<Impl>>(args...);
        }
    };
}

} // namespace http
} // namespace snicholls

// Each side of the twin matches the other: a member changed on one side only fails here
static_assert(snicholls::http::is_protocol_delegate_like_v<snicholls::http::protocol_delegate>,
              "protocol_delegate no longer matches is_protocol_delegate_like_v in concepts/protocol_delegate.hpp");
static_assert(snicholls::http::is_connection_host_like_v<snicholls::http::connection_host>,
              "connection_host no longer matches is_connection_host_like_v in concepts/protocol_delegate.hpp");
static_assert(snicholls::http::is_protocol_delegate_like_v<snicholls::http::delegate_protocol>);
static_assert(snicholls::http::is_connection_host_like_v<snicholls::http::connection_host_ref>);
#if TS_MOVEABLES_HAS_CONCEPTS
static_assert(snicholls::http::protocol_delegate_like<snicholls::http::protocol_delegate>,
              "protocol_delegate no longer matches protocol_delegate_like in concepts/protocol_delegate.hpp");
static_assert(snicholls::http::connection_host_like<snicholls::http::connection_host>,
              "connection_host no longer matches connection_host_like in concepts/protocol_delegate.hpp");
static_assert(snicholls::http::protocol_delegate_like<snicholls::http::delegate_protocol>);
static_assert(snicholls::http::connection_host_like<snicholls::http::connection_host_ref>);
#endif

#endif /* concepts_protocol_delegate_hpp */
