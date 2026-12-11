//
//  net/message_peer.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - what the message transports share: addresses both ways, the peers an end knows, events
//
//  core's message_transport contract names a peer by peer_address, which is standard C++ only; a socket names it
//  by net::endpoint, which is what the system calls take. to_peer_address and to_endpoint convert between them
//  without a resolver or a string. The rest is for the transports in this directory, so that UDP, TCP and
//  WebSocket keep their peers and report their events the same way.
//
//  C++20, on snicholls-core.
//

#ifndef net_message_peer_hpp
#define net_message_peer_hpp

#include "endpoint.hpp"

#if SNICHOLLS_HAS_TCP
#define SNICHOLLS_HAS_MESSAGE_TRANSPORTS 1

#include "../moveable/signal.hpp"

#include <snicholls/core/concepts/message_transport.hpp>

#include <mutex>
#include <vector>

namespace snicholls {
namespace net {

inline peer_address to_peer_address(const endpoint& e) noexcept
{
    if (e.family() == AF_INET) {
        const auto* a = reinterpret_cast<const sockaddr_in*>(e.data());
        const auto* b = reinterpret_cast<const std::uint8_t*>(&a->sin_addr);
        return peer_address::ipv4(b[0], b[1], b[2], b[3], ntohs(a->sin_port));
    }
    if (e.family() == AF_INET6) {
        const auto* a = reinterpret_cast<const sockaddr_in6*>(e.data());
        peer_address::bytes_type bytes{};
        std::memcpy(bytes.data(), &a->sin6_addr, bytes.size());
        return peer_address::ipv6(bytes, ntohs(a->sin6_port), a->sin6_scope_id);
    }
    return {};
}

// Not valid() for an address that is not an IP address (a local one, or none)
inline endpoint to_endpoint(const peer_address& p) noexcept
{
    endpoint e;
    if (p.kind() == peer_address_kind::ipv4) {
        auto* a = reinterpret_cast<sockaddr_in*>(e.data());
        a->sin_family = AF_INET;
        a->sin_port = htons(p.port());
        std::memcpy(&a->sin_addr, p.bytes().data(), 4);
        e.set_size(sizeof(sockaddr_in));
    } else if (p.kind() == peer_address_kind::ipv6) {
        auto* a = reinterpret_cast<sockaddr_in6*>(e.data());
        a->sin6_family = AF_INET6;
        a->sin6_port = htons(p.port());
        std::memcpy(&a->sin6_addr, p.bytes().data(), 16);
        a->sin6_scope_id = p.scope();
        e.set_size(sizeof(sockaddr_in6));
    }
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
    if (e.valid())
        e.data()->sa_len = static_cast<std::uint8_t>(e.size());
#endif
    return e;
}

namespace detail {

// The peers one end knows, each with its totals. One short lock; nothing is called while it is held.
class peer_table
{
public:
    using clock = std::chrono::steady_clock;

    // A message, or anything else, came from this peer or went to it. True if it was not known before.
    bool seen(const peer_address& who, clock::time_point when, std::uint64_t messages = 0, std::uint64_t bytes = 0)
    {
        std::lock_guard<std::mutex> lock(m_);
        bool fresh = false;
        transport_peer& p = find(who, fresh);
        p.messages += messages;
        p.bytes += bytes;
        p.last_seen = when;
        return fresh;
    }

    // It answered a ping. True if it was not known before.
    bool answered(const peer_address& who, clock::time_point when, std::chrono::nanoseconds round_trip)
    {
        std::lock_guard<std::mutex> lock(m_);
        bool fresh = false;
        transport_peer& p = find(who, fresh);
        p.last_seen = when;
        p.round_trip = round_trip;
        return fresh;
    }

    bool remove(const peer_address& who)
    {
        std::lock_guard<std::mutex> lock(m_);
        for (std::size_t i = 0; i != peers_.size(); ++i)
            if (peers_[i].address == who) {
                peers_.erase(peers_.begin() + static_cast<std::ptrdiff_t>(i));
                return true;
            }
        return false;
    }

    // Take out every peer not seen since `cutoff`, and say who they were
    std::vector<peer_address> remove_silent_since(clock::time_point cutoff)
    {
        std::vector<peer_address> gone;
        std::lock_guard<std::mutex> lock(m_);
        for (std::size_t i = 0; i != peers_.size();) {
            if (peers_[i].last_seen < cutoff) {
                gone.push_back(peers_[i].address);
                peers_.erase(peers_.begin() + static_cast<std::ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
        return gone;
    }

    std::vector<transport_peer> all() const
    {
        std::lock_guard<std::mutex> lock(m_);
        return peers_;
    }

    std::size_t size() const
    {
        std::lock_guard<std::mutex> lock(m_);
        return peers_.size();
    }

    void clear()
    {
        std::lock_guard<std::mutex> lock(m_);
        peers_.clear();
    }

private:
    transport_peer& find(const peer_address& who, bool& fresh)
    {
        for (transport_peer& p : peers_)
            if (p.address == who)
                return p;
        fresh = true;
        peers_.emplace_back();
        peers_.back().address = who;
        return peers_.back();
    }

    mutable std::mutex m_;
    std::vector<transport_peer> peers_;
};

// A signal's connection, as the contract's subscription
inline transport_subscription as_subscription(connection c)
{
    return transport_subscription([c]() mutable { c.disconnect(); }, [c] { return c.connected(); });
}

// A heartbeat on the wire: a marker no message is, what it is, the time the ping was sent, and the port its
// answer goes to. A ping is answered with the same time, so whoever sent it knows the round trip without keeping
// anything; the port lets a sender keep its fast, connected socket for messages and hear answers on another.
struct heartbeat {
    static constexpr std::size_t size = 27;
    static constexpr unsigned char marker[16] = {0x9d, 0x53, 0x4e, 0x49, 0x43, 0x48, 0x4f, 0x4c,
                                                 0x4c, 0x53, 0x00, 0x48, 0x42, 0x1e, 0xc7, 0x3a};
    enum kind : unsigned char { ping = 1, pong = 2 };

    static void write(char* out, kind what, std::int64_t sent, std::uint16_t reply_port) noexcept
    {
        std::memcpy(out, marker, sizeof marker);
        out[16] = static_cast<char>(what);
        std::memcpy(out + 17, &sent, sizeof sent);
        out[25] = static_cast<char>(reply_port >> 8);
        out[26] = static_cast<char>(reply_port & 0xff);
    }

    // 0 if these bytes are not a heartbeat
    static unsigned char read(const char* in, std::size_t n, std::int64_t& sent, std::uint16_t& reply_port) noexcept
    {
        if (n != size || std::memcmp(in, marker, sizeof marker) != 0)
            return 0;
        const auto what = static_cast<unsigned char>(in[16]);
        if (what != ping && what != pong)
            return 0;
        std::memcpy(&sent, in + 17, sizeof sent);
        reply_port = static_cast<std::uint16_t>((static_cast<unsigned char>(in[25]) << 8) | static_cast<unsigned char>(in[26]));
        return what;
    }
};

inline std::int64_t steady_nanoseconds() noexcept
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

} // namespace detail

} // namespace net
} // namespace snicholls

#else
#define SNICHOLLS_HAS_MESSAGE_TRANSPORTS 0
#endif // SNICHOLLS_HAS_TCP

#endif /* net_message_peer_hpp */
