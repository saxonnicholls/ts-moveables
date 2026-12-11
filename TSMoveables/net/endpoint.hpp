//
//  net/endpoint.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - an address and a port, resolved once
//
//      const auto group = net::endpoint::of("239.1.1.7", 31337);
//      group.multicast();          // true
//      group.to_string();          // "239.1.1.7:31337"
//
//  What every transport names a peer by: a UDP destination, the far end of a TCP connection. It holds either
//  family (IPv4 or IPv6), is cheap to copy, compares by address and port, and is what the system calls take, so
//  nothing on a send path parses a string or asks a resolver.
//

#ifndef net_endpoint_hpp
#define net_endpoint_hpp

#include "tcp.hpp"

#if SNICHOLLS_HAS_TCP

#include <arpa/inet.h>

namespace snicholls {
namespace net {

// Which protocol an address may be. `any` takes what the resolver gives first; v4 and v6 force one, for a
// network where a name resolves to an address of the other kind that it cannot route.
enum class ip_version { any, v4, v6 };

constexpr int family_of(ip_version v) noexcept
{
    return v == ip_version::v4 ? AF_INET : v == ip_version::v6 ? AF_INET6 : AF_UNSPEC;
}

class endpoint
{
public:
    endpoint() noexcept { std::memset(&ss_, 0, sizeof ss_); }

    // Resolve a host and port. A numeric address never asks a resolver; a name does, and may wait for it, so
    // resolve before the fast path and keep the endpoint. An empty host is the wildcard address.
    static bool resolve(const std::string& host, std::uint16_t port, endpoint& out, std::string* err = nullptr,
                        ip_version version = ip_version::any)
    {
        addrinfo hints{};
        hints.ai_family = family_of(version);
        hints.ai_socktype = SOCK_DGRAM;
        hints.ai_flags = AI_NUMERICSERV | (host.empty() ? AI_PASSIVE : 0);
        addrinfo* found = nullptr;
        const std::string service = std::to_string(port);
        const int rc = ::getaddrinfo(host.empty() ? nullptr : host.c_str(), service.c_str(), &hints, &found);
        if (rc != 0 || found == nullptr) {
            if (err)
                *err = "resolve " + host + ": " + ::gai_strerror(rc);
            return false;
        }
        std::memset(&out.ss_, 0, sizeof out.ss_);
        std::memcpy(&out.ss_, found->ai_addr, found->ai_addrlen);
        out.len_ = static_cast<socklen_t>(found->ai_addrlen);
        ::freeaddrinfo(found);
        return true;
    }

    // The same, for an address known to be good: an endpoint that is not valid() if it was not
    static endpoint of(const std::string& host, std::uint16_t port, ip_version version = ip_version::any)
    {
        endpoint e;
        resolve(host, port, e, nullptr, version);
        return e;
    }

    // From one piece of text, as a configuration file has it: "239.1.1.7:31337", "feed.internal:31337",
    // "[ff02::1]:31337". Not valid() if it is not a host and a port.
    static endpoint parse(const std::string& text, ip_version version = ip_version::any)
    {
        endpoint e;
        const std::size_t colon = text.rfind(':');
        if (colon == std::string::npos || colon + 1 == text.size())
            return e;
        unsigned long port = 0;
        for (std::size_t i = colon + 1; i != text.size(); ++i) {
            if (text[i] < '0' || text[i] > '9')
                return e;
            port = port * 10 + static_cast<unsigned long>(text[i] - '0');
            if (port > 65535)
                return e;
        }
        std::string host = text.substr(0, colon);
        if (host.size() >= 2 && host.front() == '[' && host.back() == ']')
            host = host.substr(1, host.size() - 2);
        else if (host.find(':') != std::string::npos)
            return e;                           // an IPv6 address needs its brackets, or the port is a guess
        resolve(host, static_cast<std::uint16_t>(port), e, nullptr, version);
        return e;
    }

    bool valid() const noexcept { return len_ != 0; }
    int family() const noexcept { return ss_.ss_family; }

    std::uint16_t port() const noexcept
    {
        if (ss_.ss_family == AF_INET)
            return ntohs(reinterpret_cast<const sockaddr_in*>(&ss_)->sin_port);
        if (ss_.ss_family == AF_INET6)
            return ntohs(reinterpret_cast<const sockaddr_in6*>(&ss_)->sin6_port);
        return 0;
    }

    // The same host, another port
    void set_port(std::uint16_t port) noexcept
    {
        if (ss_.ss_family == AF_INET)
            reinterpret_cast<sockaddr_in*>(&ss_)->sin_port = htons(port);
        else if (ss_.ss_family == AF_INET6)
            reinterpret_cast<sockaddr_in6*>(&ss_)->sin6_port = htons(port);
    }

    std::string address() const
    {
        char text[INET6_ADDRSTRLEN] = {0};
        if (ss_.ss_family == AF_INET)
            ::inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(&ss_)->sin_addr, text, sizeof text);
        else if (ss_.ss_family == AF_INET6)
            ::inet_ntop(AF_INET6, &reinterpret_cast<const sockaddr_in6*>(&ss_)->sin6_addr, text, sizeof text);
        return text;
    }

    // "10.0.0.5:31337", "[ff02::1]:31337"
    std::string to_string() const
    {
        if (!valid())
            return "(no address)";
        if (ss_.ss_family == AF_INET6)
            return "[" + address() + "]:" + std::to_string(port());
        return address() + ":" + std::to_string(port());
    }

    bool multicast() const noexcept
    {
        if (ss_.ss_family == AF_INET)
            return IN_MULTICAST(ntohl(reinterpret_cast<const sockaddr_in*>(&ss_)->sin_addr.s_addr));
        if (ss_.ss_family == AF_INET6)
            return reinterpret_cast<const sockaddr_in6*>(&ss_)->sin6_addr.s6_addr[0] == 0xff;
        return false;
    }

    friend bool operator==(const endpoint& a, const endpoint& b) noexcept
    {
        if (a.family() != b.family() || a.port() != b.port())
            return false;
        if (a.family() == AF_INET)
            return reinterpret_cast<const sockaddr_in*>(&a.ss_)->sin_addr.s_addr ==
                   reinterpret_cast<const sockaddr_in*>(&b.ss_)->sin_addr.s_addr;
        if (a.family() == AF_INET6)
            return std::memcmp(&reinterpret_cast<const sockaddr_in6*>(&a.ss_)->sin6_addr,
                               &reinterpret_cast<const sockaddr_in6*>(&b.ss_)->sin6_addr, sizeof(in6_addr)) == 0;
        return a.len_ == b.len_;
    }
    friend bool operator!=(const endpoint& a, const endpoint& b) noexcept { return !(a == b); }

    // For the system calls
    const sockaddr* data() const noexcept { return reinterpret_cast<const sockaddr*>(&ss_); }
    sockaddr* data() noexcept { return reinterpret_cast<sockaddr*>(&ss_); }
    socklen_t size() const noexcept { return len_; }
    static constexpr socklen_t capacity() noexcept { return sizeof(sockaddr_storage); }
    void set_size(socklen_t n) noexcept { len_ = n; }

private:
    sockaddr_storage ss_;
    socklen_t len_ = 0;
};

// The far end of a connected socket; not valid() if it has none
inline endpoint peer_of(int fd) noexcept
{
    endpoint e;
    socklen_t len = endpoint::capacity();
    if (fd >= 0 && ::getpeername(fd, e.data(), &len) == 0)
        e.set_size(len);
    return e;
}

// For containers keyed by endpoint
struct endpoint_hash {
    std::size_t operator()(const endpoint& e) const noexcept
    {
        std::uint64_t h = 1469598103934665603ull ^ e.port();
        const auto mix = [&h](const unsigned char* p, std::size_t n) {
            for (std::size_t i = 0; i != n; ++i)
                h = (h ^ p[i]) * 1099511628211ull;
        };
        if (e.family() == AF_INET)
            mix(reinterpret_cast<const unsigned char*>(&reinterpret_cast<const sockaddr_in*>(e.data())->sin_addr), 4);
        else if (e.family() == AF_INET6)
            mix(reinterpret_cast<const unsigned char*>(&reinterpret_cast<const sockaddr_in6*>(e.data())->sin6_addr), 16);
        return static_cast<std::size_t>(h);
    }
};

} // namespace net
} // namespace snicholls

#endif // SNICHOLLS_HAS_TCP
#endif /* net_endpoint_hpp */
