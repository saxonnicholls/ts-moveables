//
//  concepts/ws_extension.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  The concept twin of interfaces/ws_extension.hpp: a WebSocket per-message extension (RFC 6455 section 9) as a
//  compile-time constraint instead of a vtable.
//
//  The interface stays the right tool where an extension is chosen at run time and held by pointer, which is every
//  connection: ws_config::extension_factory returns a unique_ptr<ws_extension>, one per connection because its state
//  is. The concept serves the other side: an extension written as a plain class, with no vtable, that is still
//  checked against the contract at compile time, and handed to that code through an adapter.
//
//    ws_extension_like<T>             the members of ws_extension as a concept, with their exact types, const and
//                                     noexcept:
//                                         const char* name() const noexcept;
//                                         bool negotiate(const std::string& offer, std::string& response);
//                                         bool compress(const std::string& in, std::string& out);
//                                         bool decompress(const std::string& in, std::string& out);
//                                     The interface satisfies it (asserted at the bottom), so a member changed on one
//                                     side and not the other fails here.
//    is_ws_extension_like_v<T>        the same test as a C++17 trait.
//    ws_extension_adapter<Impl>       concept to interface: a ws_extension that forwards to a model, held by value,
//                                     or bound to one when Impl is a reference.
//    delegate_ws_extension            interface to concept: a value type holding a unique_ptr<ws_extension> (what an
//                                     extension factory returns), for templates written over ws_extension_like.
//    make_ws_extension_factory<Impl>  a callable shaped like ws_config::extension_factory that builds
//                                     ws_extension_adapter<Impl>s, one per connection.
//
//  ws_extension has no member with a default, so nothing is optional in the concept.
//
//  The concept is syntactic only. The semantics - the name is the extension's token, negotiate accepts or declines an
//  offer, and what compress produced decompress gives back - are the interface's contract, and
//  interfaces/ws_extension_conformance.hpp is the one kit that checks them, for either form.
//
//  The shipped implementation, permessage-deflate (http/websocket_deflate.hpp), links zlib, so it is asserted against
//  this concept where zlib is linked and not here: this header needs nothing but <string>, like the interface.
//
//  C++17 like the interface; the concept itself needs C++20 concepts.
//

#ifndef concepts_ws_extension_hpp
#define concepts_ws_extension_hpp

#include <memory>
#include <string>
#include <type_traits>
#include <utility>

#include "../interfaces/ws_extension.hpp"
#include "detect.hpp"

namespace snicholls {
namespace http {

namespace detail {

template <typename T, typename = void>
struct is_ws_extension_like : std::false_type {};

template <typename T>
struct is_ws_extension_like<T, std::void_t<
    decltype(std::declval<const T&>().name()),
    decltype(std::declval<T&>().negotiate(std::declval<const std::string&>(), std::declval<std::string&>())),
    decltype(std::declval<T&>().compress(std::declval<const std::string&>(), std::declval<std::string&>())),
    decltype(std::declval<T&>().decompress(std::declval<const std::string&>(), std::declval<std::string&>()))>>
    : std::bool_constant<
          std::is_same_v<decltype(std::declval<const T&>().name()), const char*> &&
          noexcept(std::declval<const T&>().name()) &&
          std::is_same_v<decltype(std::declval<T&>().negotiate(std::declval<const std::string&>(),
                                                               std::declval<std::string&>())),
                         bool> &&
          std::is_same_v<decltype(std::declval<T&>().compress(std::declval<const std::string&>(),
                                                              std::declval<std::string&>())),
                         bool> &&
          std::is_same_v<decltype(std::declval<T&>().decompress(std::declval<const std::string&>(),
                                                                std::declval<std::string&>())),
                         bool>> {};

} // namespace detail

// Whether T has ws_extension's members: the C++17 spelling of ws_extension_like
template <typename T>
inline constexpr bool is_ws_extension_like_v = detail::is_ws_extension_like<std::remove_cv_t<T>>::value;

#if TS_MOVEABLES_HAS_CONCEPTS
template <typename T>
concept ws_extension_like =
    requires(const T& t) {
        { t.name() } noexcept -> std::same_as<const char*>;
    } &&
    requires(T& t, const std::string& in, std::string& out) {
        { t.negotiate(in, out) } -> std::same_as<bool>;
        { t.compress(in, out) } -> std::same_as<bool>;
        { t.decompress(in, out) } -> std::same_as<bool>;
    };
#define TS_MOVEABLES_WS_EXTENSION ::snicholls::http::ws_extension_like
#else
#define TS_MOVEABLES_WS_EXTENSION typename
#endif

// Concept to interface: ws_extension implemented by forwarding to a model
template <typename Impl>
class ws_extension_adapter final : public ws_extension {
    static_assert(is_ws_extension_like_v<std::remove_reference_t<Impl>>,
                  "snicholls::http::ws_extension_adapter: Impl does not have ws_extension's members "
                  "(name, negotiate, compress, decompress, with their exact types)");

public:
    using implementation_type = std::remove_reference_t<Impl>;

    template <typename... Args, std::enable_if_t<std::is_constructible_v<Impl, Args...>, int> = 0>
    explicit ws_extension_adapter(Args&&... args) noexcept(std::is_nothrow_constructible_v<Impl, Args...>)
        : impl_(std::forward<Args>(args)...)
    {
    }

    implementation_type& implementation() noexcept { return impl_; }
    const implementation_type& implementation() const noexcept { return impl_; }

    const char* name() const noexcept override { return impl_.name(); }
    bool negotiate(const std::string& offer_params, std::string& response_params) override
    {
        return impl_.negotiate(offer_params, response_params);
    }
    bool compress(const std::string& in, std::string& out) override { return impl_.compress(in, out); }
    bool decompress(const std::string& in, std::string& out) override { return impl_.decompress(in, out); }

private:
    Impl impl_;
};

// Interface to concept: a value that models ws_extension_like by forwarding to a ws_extension it owns (what an
// extension factory hands out)
class delegate_ws_extension {
public:
    explicit delegate_ws_extension(std::unique_ptr<ws_extension> e) noexcept : e_(std::move(e)) {}

    ws_extension& delegate() noexcept { return *e_; }
    const ws_extension& delegate() const noexcept { return *e_; }
    std::unique_ptr<ws_extension> release() noexcept { return std::move(e_); }

    const char* name() const noexcept { return e_->name(); }
    bool negotiate(const std::string& offer_params, std::string& response_params)
    {
        return e_->negotiate(offer_params, response_params);
    }
    bool compress(const std::string& in, std::string& out) { return e_->compress(in, out); }
    bool decompress(const std::string& in, std::string& out) { return e_->decompress(in, out); }

private:
    std::unique_ptr<ws_extension> e_;
};

// An extension factory for a model: each call builds Impl from the stored arguments, wrapped in a
// ws_extension_adapter. One call per connection, because an extension's state is per connection.
template <typename Impl, typename... Args>
auto make_ws_extension_factory(Args... args)
{
    return [args...]() -> std::unique_ptr<ws_extension> {
        return std::make_unique<ws_extension_adapter<Impl>>(args...);
    };
}

} // namespace http
} // namespace snicholls

// Each side of the twin matches the other: a member changed on one side only fails here
static_assert(snicholls::http::is_ws_extension_like_v<snicholls::http::ws_extension>,
              "ws_extension no longer matches is_ws_extension_like_v in concepts/ws_extension.hpp");
static_assert(snicholls::http::is_ws_extension_like_v<snicholls::http::delegate_ws_extension>);
#if TS_MOVEABLES_HAS_CONCEPTS
static_assert(snicholls::http::ws_extension_like<snicholls::http::ws_extension>,
              "ws_extension no longer matches ws_extension_like in concepts/ws_extension.hpp");
static_assert(snicholls::http::ws_extension_like<snicholls::http::delegate_ws_extension>);
#endif

#endif /* concepts_ws_extension_hpp */
