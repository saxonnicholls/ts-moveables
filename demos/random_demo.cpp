//
//  random_demo.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - os_random_source in use: a 256-bit key straight from the kernel, and UUID v4s from
//  snicholls-core's UUID generator drawing on it through core's random_source contract, which is how crypto's key
//  generation and any other consumer of the contract take it. Prints what it does, and exits non-zero if a key comes
//  back empty, a UUID is not version 4 with the RFC 9562 variant, or two of them repeat.
//
//      make demo-random
//

#include <array>
#include <cstddef>
#include <cstdio>
#include <set>
#include <string>

#include <snicholls/core/interfaces/uuid_generator_reference.hpp>
#include <snicholls/core/time/utc_clock.hpp>
#include <snicholls/core/uuid.hpp>

#include "random/os_random_source.hpp"

int main()
{
    snicholls::os_random_source os;

    // A key: 32 bytes, used only if fill succeeded
    std::array<std::byte, 32> key{};
    if (const std::errc e = os.fill(key.data(), key.size()); snicholls::random_failed(e)) {
        std::printf("the kernel refused: %s\n", std::make_error_code(e).message().c_str());
        return 1;
    }
    std::printf("a 256-bit key from the kernel: ");
    bool all_zero = true;
    for (std::byte b : key) {
        std::printf("%02x", std::to_integer<unsigned>(b));
        all_zero = all_zero && b == std::byte{0};
    }
    std::printf("\n");
    if (all_zero) {
        std::printf("FAIL: the key is all zero\n");
        return 1;
    }

    // UUID v4s from core's generator over this source. v7 would also read the clock; v4 needs only randomness,
    // so core's manual clock fills the parameter
    snicholls::basic_uuid_generator<snicholls::os_random_source, snicholls::manual_utc_clock> ids(
        os, snicholls::manual_utc_clock{});
    std::set<std::string> seen;
    for (int i = 0; i < 5; ++i) {
        auto r = ids.v4();
        if (r.is_err()) {
            std::printf("FAIL: the generator could not draw randomness\n");
            return 1;
        }
        const snicholls::uuid id = r.unwrap();
        char text[37] = {};
        snicholls::to_chars(text, text + 36, id);
        std::printf("uuid v4: %s\n", text);
        if (id.version() != 4 || id.variant() != snicholls::uuid_variant::rfc9562 || !seen.insert(text).second) {
            std::printf("FAIL: not a fresh RFC 9562 version 4 identifier\n");
            return 1;
        }
    }
    std::printf("ok: a key and five distinct v4 identifiers, every byte from the kernel\n");
    return 0;
}
