//
//  ws_extension_models.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Test models of ws_extension_like shared by tests/concepts/ws_extension_test.cpp and
//  tests/interfaces/ws_extension_test.cpp: a working one with no vtable whose state carries from message to message,
//  one written against the interface, two that are nearly right (the trait must refuse them), and faults to choose
//  (the conformance kit must catch each). None needs zlib.
//

#ifndef ts_moveables_tests_ws_extension_models_hpp
#define ts_moveables_tests_ws_extension_models_hpp

#include <cstddef>
#include <iostream>
#include <string>
#include <vector>

#include "../../TSMoveables/concepts/ws_extension.hpp"
#include "../../TSMoveables/interfaces/ws_extension_conformance.hpp"

namespace ws_extension_tests {

using namespace snicholls::http;

enum class extension_fault { none, nameless, loses_a_byte, forgets_its_state, refuses_its_own };

// A model of ws_extension_like with no vtable. Every byte is XORed with a key that moves on with each message, in
// each direction, so a message decoded out of step comes back wrong: the kit's check of carried state has work to do.
// An offer carrying "reject" is declined; a message under 2 bytes is left as it is (compress returns false).
class xor_extension {
public:
    xor_extension() = default;
    explicit xor_extension(extension_fault f) : fault_(f) {}
    xor_extension(unsigned char key, extension_fault f) : out_key_(key), in_key_(key), fault_(f) {}   // the factory's

    const char* name() const noexcept { return fault_ == extension_fault::nameless ? "" : "x-xor"; }
    bool negotiate(const std::string& offer_params, std::string& response_params)
    {
        if (offer_params.find("reject") != std::string::npos)
            return false;
        response_params = "rolling";
        negotiated_ = true;
        return true;
    }
    bool compress(const std::string& in, std::string& out)
    {
        if (!negotiated_ || in.size() < 2)
            return false;
        out = in;
        for (char& c : out)
            c = char(static_cast<unsigned char>(c) ^ out_key_);
        ++out_key_;
        return true;
    }
    bool decompress(const std::string& in, std::string& out)
    {
        if (!negotiated_ || fault_ == extension_fault::refuses_its_own)
            return false;
        out = in;
        for (char& c : out)
            c = char(static_cast<unsigned char>(c) ^ in_key_);
        if (fault_ != extension_fault::forgets_its_state)
            ++in_key_;
        if (fault_ == extension_fault::loses_a_byte && !out.empty())
            out.pop_back();
        return true;
    }
    bool negotiated() const noexcept { return negotiated_; }

private:
    unsigned char out_key_ = 0x5a;
    unsigned char in_key_ = 0x5a;
    extension_fault fault_ = extension_fault::none;
    bool negotiated_ = false;
};

// Written against the interface: the payload reversed
class reverse_extension final : public ws_extension {
public:
    const char* name() const noexcept override { return "x-reverse"; }
    bool negotiate(const std::string& offer_params, std::string& response_params) override
    {
        if (offer_params.find("reject") != std::string::npos)
            return false;
        response_params.clear();
        negotiated_ = true;
        return true;
    }
    bool compress(const std::string& in, std::string& out) override
    {
        if (!negotiated_)
            return false;
        out.assign(in.rbegin(), in.rend());
        return true;
    }
    bool decompress(const std::string& in, std::string& out) override
    {
        if (!negotiated_)
            return false;
        out.assign(in.rbegin(), in.rend());
        return true;
    }

private:
    bool negotiated_ = false;
};

// Nearly right: name() may throw
struct throwing_name {
    const char* name() const { return "x"; }
    bool negotiate(const std::string&, std::string&) { return true; }
    bool compress(const std::string&, std::string&) { return true; }
    bool decompress(const std::string&, std::string&) { return true; }
};
// Nearly right: compress returns the size, not whether it compressed
struct sized_compress {
    const char* name() const noexcept { return "x"; }
    bool negotiate(const std::string&, std::string&) { return true; }
    std::size_t compress(const std::string&, std::string&) { return 0; }
    bool decompress(const std::string&, std::string&) { return true; }
};

inline void print(const std::vector<std::string>& failures)
{
    for (const auto& f : failures)
        std::cerr << "  ws extension conformance: " << f << "\n";
}

} // namespace ws_extension_tests

#endif /* ts_moveables_tests_ws_extension_models_hpp */
