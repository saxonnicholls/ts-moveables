//
//  interfaces/ws_extension_conformance.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  The one conformance kit for WebSocket per-message extensions: the semantic half of the contract that
//  concepts/ws_extension.hpp can only check syntactically. It is a template over anything ws_extension_like, and a
//  ws_extension& is, so every extension runs through it in either form. No socket and no handshake: an extension is a
//  byte transformer with negotiated state.
//
//      auto failures = snicholls::http::check_ws_extension(fresh_extension, "client_max_window_bits");
//      assert(failures.empty());                   // or print them: each says what broke
//
//  The extension must be fresh (not yet negotiated): one instance serves one connection. `offer_params` is what the
//  client's offer carried after the extension's name. What is checked:
//
//    - name() is a non-empty string, the same before and after negotiation: it is the token matched against the
//      client's offer and sent back
//    - negotiate() answers as expected (accept by default; pass false for an offer the extension must decline)
//    - after a declined offer nothing more is asked of it: the connection proceeds without the extension
//    - after an accepted one, a series of messages (empty, one byte, text that compresses well, bytes that do not, up
//      to 64 KiB, and one repeated) goes through compress() in order. For each, either compress() returns false -
//      the message is sent as it is, which an extension may always choose - or it returns true and decompress()
//      gives back exactly the message. State carried from one message to the next must not corrupt a later one.
//
//  One instance is asked to decompress what it compressed, the way a connection's one extension handles both
//  directions. Each call is given an empty output string.
//
//  Returns the failures as messages rather than asserting, so a test framework of any kind can report them. C++17.
//

#ifndef interfaces_ws_extension_conformance_hpp
#define interfaces_ws_extension_conformance_hpp

#include <cstddef>
#include <string>
#include <vector>

#include "../concepts/ws_extension.hpp"

namespace snicholls {
namespace http {

namespace detail {

// Deterministic messages: `text` repeats a phrase (it compresses), otherwise the bytes cover every value
inline std::string ws_conformance_message(std::size_t n, bool text, unsigned seed)
{
    static const char phrase[] = "the quick brown fox jumps over the lazy dog; ";
    std::string s;
    s.resize(n);
    unsigned x = seed * 2654435761u + 12345u;
    for (std::size_t i = 0; i < n; ++i) {
        if (text) {
            s[i] = phrase[i % (sizeof phrase - 1)];
        } else {
            x = x * 1103515245u + 12345u;
            s[i] = char((x >> 16) & 0xff);
        }
    }
    return s;
}

} // namespace detail

template <typename Extension>
std::vector<std::string> check_ws_extension(Extension& fresh, const std::string& offer_params = std::string(),
                                            bool expect_accept = true)
{
    static_assert(is_ws_extension_like_v<Extension>, "check_ws_extension: the extension must be ws_extension_like");
    std::vector<std::string> failures;

    const char* const before = fresh.name();
    const std::string name = before ? before : "";
    if (name.empty())
        failures.push_back("name() is null or empty: it is the token matched against the client's offer");

    std::string response_params;
    const bool accepted = fresh.negotiate(offer_params, response_params);
    if (accepted != expect_accept)
        failures.push_back(std::string("negotiate(\"") + offer_params + "\") " +
                           (accepted ? "accepted an offer it was expected to decline"
                                     : "declined an offer it was expected to accept"));
    const char* const after = fresh.name();
    if (name != (after ? after : ""))
        failures.push_back("name() changed across negotiate(): \"" + name + "\" then \"" + (after ? after : "") + "\"");
    if (!accepted)
        return failures;

    struct message {
        std::size_t size;
        bool text;
    };
    static constexpr message messages[] = {{0, true},     {1, true},      {100, true}, {100, true},
                                           {4096, false}, {65536, true},  {65536, false}, {100, true}};
    unsigned seed = 1;
    for (const message& m : messages) {
        const std::string in = detail::ws_conformance_message(m.size, m.text, seed);
        const std::string what = "message " + std::to_string(seed) + " (" + std::to_string(m.size) + " bytes)";
        ++seed;
        std::string wire;
        if (!fresh.compress(in, wire))
            continue;                               // sent as it is
        std::string back;
        if (!fresh.decompress(wire, back))
            failures.push_back(what + ": compress() succeeded and decompress() refused what it produced");
        else if (back != in)
            failures.push_back(what + ": decompress(compress(m)) is not m (" + std::to_string(back.size()) +
                               " bytes came back)");
    }
    return failures;
}

} // namespace http
} // namespace snicholls

#endif /* interfaces_ws_extension_conformance_hpp */
