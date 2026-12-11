//
//  net/udp.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - UDP datagrams, unicast and multicast, sent without blocking
//
//      // the publisher: quotes to a multicast group on the internal network
//      auto out = net::udp_socket::open();
//      out.multicast_interface("10.0.0.5");            // which network the group goes out on
//      out.multicast_ttl(1);                           // and how far: 1 stays on the segment
//      out.connect(net::endpoint::of("239.1.1.7", 31337));
//      out.send(&quote, sizeof quote);                 // one system call, never waits
//      out.send_many(batch, count);                    // one system call for the batch, on Linux
//
//      // a subscriber with a thread of its own
//      auto in = net::udp_socket::bind("", 31337, {.reuse_address = true});
//      in.join("239.1.1.7", "10.0.0.5");
//      net::udp_batch got(64);
//      while (running) {
//          const std::size_t n = in.receive_many(got, 100ms);
//          for (std::size_t i = 0; i != n; ++i) on_quote(got.data(i), got.size(i));
//      }
//
//      // a subscriber on the event loop
//      auto ch = net::udp_channel::adopt(loop, std::move(in));
//      ch.on_datagram([&](const net::udp_datagram& d) { on_quote(d.data, d.size); });
//
//  -------------------------------------------------------------- what it costs to send, and what was removed
//
//  A datagram that reaches the kernel in one system call, with nothing done per send that could have been done
//  once, is the floor for a socket. So:
//
//    * An address is resolved once, into an endpoint. No send parses a string or asks a resolver.
//    * connect() fixes the destination, and the kernel then keeps the route: send() to a connected socket skips
//      the route lookup that send_to() pays on every datagram.
//    * Sends never wait. A full send buffer returns false with errno EAGAIN: on a quote feed the next quote
//      replaces the one that did not go, so the caller decides, and nothing queues behind a slow network.
//    * send_many() hands a batch to the kernel in one system call (sendmmsg on Linux; elsewhere a loop).
//    * Sends lock nothing and allocate nothing, and are safe from any thread at once: the kernel sends each
//      datagram whole.
//
//  And to receive:
//
//    * receive_many() takes every datagram that is waiting, up to the batch's size, in one system call
//      (recvmmsg on Linux).
//    * try_receive_from() and try_receive_many() do not wait at all, for a thread that spins on a core of its
//      own (concurrent/thread_placement.hpp pins it there). That removes the wake-up from the path, which is
//      the largest single cost of a blocking receive.
//    * udp_options::busy_poll_us asks the Linux kernel to poll the network card for that long before it sleeps.
//    * udp_options::timestamps asks the kernel for the time each datagram arrived, which is how to measure the
//      time from the wire to the application without including the application's own delay.
//
//  What a socket cannot remove is the kernel's network stack itself. Below this is kernel bypass, which needs
//  particular network cards and is not here.
//
//  ----------------------------------------------------------------------------- what UDP does not promise
//
//  A datagram arrives whole or not at all; it may be lost, duplicated, or arrive out of order. Sequence numbers,
//  gap detection, two lines carrying the same feed, and retransmission are protocols, and belong above this
//  library. Keep a datagram under the network's payload size (udp_safe_payload) or the network will fragment
//  it, and one lost fragment loses it all.
//
//  A receive buffer that is too small is where a feed loses datagrams on a healthy network: set
//  udp_options::receive_buffer, and check receive_buffer() for what the kernel granted, which is capped by a
//  system limit (net.core.rmem_max on Linux).
//
//  ------------------------------------------------------------------------------------------- multicast
//
//  A receiver binds the port and joins the group on an interface; a sender needs no join, only the outgoing
//  interface and a TTL. An interface is named by its address ("10.0.0.5") or its name ("eth0", "en0"); empty
//  is the operating system's default, which on a machine with two networks is a guess: name it. join_source()
//  takes one sender's datagrams only (source-specific multicast), which is what an exchange feed usually is.
//  Several receivers on one host need udp_options::reuse_address (and reuse_port on macOS).
//
//  --------------------------------------------------------------------------------------------- threads
//
//  A udp_socket is moveable and closes when destroyed. Sends and receives may be called from different threads
//  at once. close() is for the owner, when no other thread is in a call: closing a descriptor another thread is
//  about to use hands it somebody else's socket (see net/tcp.hpp). A blocking receive returns at its deadline,
//  so a receiving thread sees its stop flag within one deadline. udp_channel is the form with no such rule: any
//  thread may send or close.
//

#ifndef net_udp_hpp
#define net_udp_hpp

#include "endpoint.hpp"

#if SNICHOLLS_HAS_TCP
#define SNICHOLLS_HAS_UDP 1

#include <ifaddrs.h>
#include <net/if.h>
#include <sys/time.h>
#include <sys/uio.h>

#include <atomic>
#include <cerrno>
#include <thread>
#include <ctime>

namespace snicholls {
namespace net {

// The largest payload that crosses an Ethernet network of 1500 bytes in one piece over IPv4 (1500 less the IP
// and UDP headers). Over IPv6 it is 1452; through a tunnel, less.
constexpr std::size_t udp_safe_payload = 1472;

// ------------------------------------------------------------------ the options
struct udp_options {
    // Force IPv4 or IPv6 when a host name is resolved to bind; `any` takes what the resolver gives first
    ip_version version = ip_version::any;
    // Several sockets on one host bound to one port: what several receivers of a multicast group need. Linux
    // wants reuse_address for that, macOS wants reuse_port as well; setting both is right on both.
    bool reuse_address = false;
    bool reuse_port = false;
    // Kernel buffer sizes in bytes; 0 leaves the system's. The kernel may grant less: see receive_buffer().
    int send_buffer = 0;
    int receive_buffer = 0;
    // Allow sends to a broadcast address
    bool broadcast = false;
    // Ask the kernel for the arrival time of each datagram (udp_received::at, udp_batch::at)
    bool timestamps = false;
    // Linux: poll the network card for this many microseconds before sleeping in a receive. Ignored elsewhere.
    int busy_poll_us = 0;
    // The IP traffic class byte (the DSCP is its top six bits), for networks that queue by it; -1 leaves it
    int traffic_class = -1;
};

// One datagram to send, for send_many
struct udp_message {
    const void* data = nullptr;
    std::size_t size = 0;
};

// What a receive returned. size is -1 when nothing was received: errno is ETIMEDOUT for a deadline, EAGAIN for
// a try_ call that found nothing, and anything else is an error. A datagram of no bytes is a datagram: size 0.
struct udp_received {
    std::ptrdiff_t size = -1;
    bool truncated = false;                  // it was longer than the buffer, and the rest is gone
    std::chrono::nanoseconds at{0};          // kernel arrival time since the Unix epoch; 0 without timestamps

    explicit operator bool() const noexcept { return size >= 0; }
};

class udp_socket;

// ------------------------------------------------------------------ a batch
//
// Room for a number of datagrams, allocated once and reused for every receive_many.
class udp_batch
{
public:
    explicit udp_batch(std::size_t datagrams = 32, std::size_t bytes_each = 2048)
        : each_(bytes_each != 0 ? bytes_each : 1), slots_(datagrams != 0 ? datagrams : 1),
          storage_(slots_ * each_), from_(slots_), size_(slots_, 0), truncated_(slots_, 0), at_(slots_),
          control_(slots_ * control_bytes)
#if defined(__linux__)
          ,
          headers_(slots_), iov_(slots_)
#endif
    {
    }

    std::size_t capacity() const noexcept { return slots_; }
    std::size_t bytes_each() const noexcept { return each_; }
    // How many datagrams the last receive filled
    std::size_t count() const noexcept { return count_; }

    const char* data(std::size_t i) const noexcept { return storage_.data() + i * each_; }
    std::size_t size(std::size_t i) const noexcept { return size_[i]; }
    const endpoint& from(std::size_t i) const noexcept { return from_[i]; }
    bool truncated(std::size_t i) const noexcept { return truncated_[i] != 0; }
    std::chrono::nanoseconds at(std::size_t i) const noexcept { return at_[i]; }

private:
    friend class udp_socket;
    static constexpr std::size_t control_bytes = 64;

    std::size_t each_;
    std::size_t slots_;
    std::size_t count_ = 0;
    std::vector<char> storage_;
    std::vector<endpoint> from_;
    std::vector<std::size_t> size_;
    std::vector<char> truncated_;
    std::vector<std::chrono::nanoseconds> at_;
    std::vector<char> control_;
#if defined(__linux__)
    std::vector<mmsghdr> headers_;
    std::vector<iovec> iov_;
#endif
};

namespace detail {

// An interface given as an IPv4 address or as a name ("eth0"); empty is the default. The address of it.
inline bool interface_v4(const std::string& which, in_addr& out)
{
    if (which.empty()) {
        out.s_addr = htonl(INADDR_ANY);
        return true;
    }
    if (::inet_pton(AF_INET, which.c_str(), &out) == 1)
        return true;
    ifaddrs* all = nullptr;
    if (::getifaddrs(&all) != 0)
        return false;
    bool found = false;
    for (const ifaddrs* i = all; i != nullptr && !found; i = i->ifa_next)
        if (i->ifa_addr != nullptr && i->ifa_addr->sa_family == AF_INET && which == i->ifa_name) {
            out = reinterpret_cast<const sockaddr_in*>(i->ifa_addr)->sin_addr;
            found = true;
        }
    ::freeifaddrs(all);
    return found;
}

// The same interface as an index, which is how IPv6 names one. 0 is the default; false if there is no such.
inline bool interface_index(const std::string& which, unsigned& out)
{
    out = 0;
    if (which.empty())
        return true;
    out = ::if_nametoindex(which.c_str());
    if (out != 0)
        return true;
    in_addr v4{};
    in6_addr v6{};
    const bool is4 = ::inet_pton(AF_INET, which.c_str(), &v4) == 1;
    const bool is6 = !is4 && ::inet_pton(AF_INET6, which.c_str(), &v6) == 1;
    if (!is4 && !is6)
        return false;
    ifaddrs* all = nullptr;
    if (::getifaddrs(&all) != 0)
        return false;
    for (const ifaddrs* i = all; i != nullptr && out == 0; i = i->ifa_next) {
        if (i->ifa_addr == nullptr)
            continue;
        if (is4 && i->ifa_addr->sa_family == AF_INET &&
            reinterpret_cast<const sockaddr_in*>(i->ifa_addr)->sin_addr.s_addr == v4.s_addr)
            out = ::if_nametoindex(i->ifa_name);
        if (is6 && i->ifa_addr->sa_family == AF_INET6 &&
            std::memcmp(&reinterpret_cast<const sockaddr_in6*>(i->ifa_addr)->sin6_addr, &v6, sizeof v6) == 0)
            out = ::if_nametoindex(i->ifa_name);
    }
    ::freeifaddrs(all);
    return out != 0;
}

// The kernel's arrival time from a message's control data; 0 if it carries none
inline std::chrono::nanoseconds arrival_time(msghdr& m) noexcept
{
    for (cmsghdr* c = CMSG_FIRSTHDR(&m); c != nullptr; c = CMSG_NXTHDR(&m, c)) {
        if (c->cmsg_level != SOL_SOCKET)
            continue;
#if defined(SCM_TIMESTAMPNS)
        if (c->cmsg_type == SCM_TIMESTAMPNS) {
            timespec ts{};
            std::memcpy(&ts, CMSG_DATA(c), sizeof ts);
            return std::chrono::seconds(ts.tv_sec) + std::chrono::nanoseconds(ts.tv_nsec);
        }
#endif
#if defined(SCM_TIMESTAMP)
        if (c->cmsg_type == SCM_TIMESTAMP) {
            timeval tv{};
            std::memcpy(&tv, CMSG_DATA(c), sizeof tv);
            return std::chrono::seconds(tv.tv_sec) + std::chrono::microseconds(tv.tv_usec);
        }
#endif
    }
    return std::chrono::nanoseconds{0};
}

inline int send_flags() noexcept
{
#if defined(MSG_NOSIGNAL)
    return MSG_DONTWAIT | MSG_NOSIGNAL;
#else
    return MSG_DONTWAIT;
#endif
}

// A send the kernel refused for a reason that says nothing about this datagram: a signal arrived, an earlier
// datagram's error was waiting on a connected socket (ECONNREFUSED, which reading it clears), or another thread
// was sending on the same socket at that instant. macOS answers that last one with EAGAIN (measured: one thread
// sending flat out is never refused, three are refused most of the time), and a full buffer there is ENOBUFS.
// Such a send is tried again, a bounded number of times: at once at first, then giving up the rest of the time
// slice between tries, because on a machine with few cores the thread that holds the socket may not be running.
// On Linux, where threads do not refuse each other, EAGAIN is still a full buffer and a refusal.
inline bool send_refused_in_passing(int error) noexcept
{
#if defined(__APPLE__)
    return error == EINTR || error == ECONNREFUSED || error == EAGAIN;
#else
    return error == EINTR || error == ECONNREFUSED;
#endif
}
#if defined(__APPLE__)
constexpr int send_attempts = 512;      // clears three threads sending flat out on one socket, in microseconds
#else
constexpr int send_attempts = 8;
#endif
constexpr int send_attempts_at_once = 16;
inline void send_try_again(int attempt) noexcept
{
    if (attempt >= send_attempts_at_once)
        std::this_thread::yield();
}

} // namespace detail

// ------------------------------------------------------------------ the socket
class udp_socket
{
public:
    udp_socket() noexcept = default;
    udp_socket(udp_socket&& o) noexcept : fd_(o.fd_), family_(o.family_), timestamps_(o.timestamps_) { o.fd_ = -1; }
    udp_socket& operator=(udp_socket&& o) noexcept
    {
        if (this != &o) {
            close();
            fd_ = o.fd_;
            family_ = o.family_;
            timestamps_ = o.timestamps_;
            o.fd_ = -1;
        }
        return *this;
    }
    udp_socket(const udp_socket&) = delete;
    udp_socket& operator=(const udp_socket&) = delete;
    ~udp_socket() { close(); }

    // A socket with no address yet: a sender. The kernel gives it a port at its first send.
    static udp_socket open(int family = AF_INET, const udp_options& options = {}, std::string* err = nullptr)
    {
        udp_socket s;
        const int fd = ::socket(family, SOCK_DGRAM, 0);
        if (fd < 0) {
            detail::set_err(err, "socket");
            return s;
        }
        s.fd_ = fd;
        s.family_ = family;
        if (!s.apply(options, err))
            s.close();
        return s;
    }

    // A socket bound to a local address and port: a receiver (it can send too). An empty host is every
    // interface; port 0 lets the kernel choose, and local_port() says which.
    static udp_socket bind(const std::string& host, std::uint16_t port, const udp_options& options = {},
                           std::string* err = nullptr)
    {
        endpoint local;
        const ip_version version =
            options.version == ip_version::any && host.empty() ? ip_version::v4 : options.version;
        if (!endpoint::resolve(host, port, local, err, version))
            return {};
        return bind(local, options, err);
    }

    static udp_socket bind(const endpoint& local, const udp_options& options = {}, std::string* err = nullptr)
    {
        udp_socket s = open(local.family(), options, err);
        if (!s.valid())
            return s;
        if (::bind(s.fd_, local.data(), local.size()) != 0) {
            detail::set_err(err, "bind");
            s.close();
        }
        return s;
    }

    bool valid() const noexcept { return fd_ >= 0; }
    explicit operator bool() const noexcept { return valid(); }
    int fd() const noexcept { return fd_; }
    int family() const noexcept { return family_; }

    // Give up the descriptor without closing it
    int release() noexcept
    {
        const int fd = fd_;
        fd_ = -1;
        return fd;
    }

    void close() noexcept
    {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

    endpoint local_endpoint() const noexcept
    {
        endpoint e;
        socklen_t len = endpoint::capacity();
        if (fd_ >= 0 && ::getsockname(fd_, e.data(), &len) == 0)
            e.set_size(len);
        return e;
    }
    std::uint16_t local_port() const noexcept { return local_endpoint().port(); }

    // Fix the destination: send() goes there, the kernel keeps the route, and only datagrams from there are
    // received. For a sender to one group this is the fast path.
    bool connect(const endpoint& to, std::string* err = nullptr) noexcept
    {
        if (fd_ < 0 || !to.valid() || ::connect(fd_, to.data(), to.size()) != 0) {
            detail::set_err(err, "connect");
            return false;
        }
        return true;
    }

    // ------------------------------------------------------------- sending
    //
    // None of these waits. false: the datagram did not go; errno EAGAIN or ENOBUFS means the send buffer was
    // full. Safe from any thread at once.

    bool send(const void* data, std::size_t size) const noexcept
    {
        for (int attempt = 0;; ++attempt) {
            if (::send(fd_, data, size, detail::send_flags()) == static_cast<ssize_t>(size))
                return true;
            if (attempt + 1 == detail::send_attempts || !detail::send_refused_in_passing(errno))
                return false;
            detail::send_try_again(attempt);
        }
    }

    bool send_to(const void* data, std::size_t size, const endpoint& to) const noexcept
    {
        for (int attempt = 0;; ++attempt) {
            if (::sendto(fd_, data, size, detail::send_flags(), to.data(), to.size()) == static_cast<ssize_t>(size))
                return true;
            if (attempt + 1 == detail::send_attempts || !detail::send_refused_in_passing(errno))
                return false;
            detail::send_try_again(attempt);
        }
    }

    // A batch in one system call where the kernel has one. To `to`, or to the connected destination when `to`
    // is null. Returns how many went, in order: the first that did not go stops the batch.
    std::size_t send_many(const udp_message* messages, std::size_t count, const endpoint* to = nullptr) const noexcept
    {
        std::size_t done = 0;
#if defined(__linux__)
        constexpr std::size_t chunk = 64;
        mmsghdr headers[chunk];
        iovec iov[chunk];
        while (done != count) {
            const std::size_t n = count - done < chunk ? count - done : chunk;
            std::memset(headers, 0, n * sizeof(mmsghdr));
            for (std::size_t i = 0; i != n; ++i) {
                iov[i].iov_base = const_cast<void*>(messages[done + i].data);
                iov[i].iov_len = messages[done + i].size;
                headers[i].msg_hdr.msg_iov = &iov[i];
                headers[i].msg_hdr.msg_iovlen = 1;
                if (to != nullptr) {
                    headers[i].msg_hdr.msg_name = const_cast<sockaddr*>(to->data());
                    headers[i].msg_hdr.msg_namelen = to->size();
                }
            }
            const int sent = ::sendmmsg(fd_, headers, static_cast<unsigned>(n), detail::send_flags());
            if (sent <= 0)
                break;
            done += static_cast<std::size_t>(sent);
            if (static_cast<std::size_t>(sent) != n)
                break;
        }
#else
        for (; done != count; ++done) {
            const bool ok = to != nullptr ? send_to(messages[done].data, messages[done].size, *to)
                                          : send(messages[done].data, messages[done].size);
            if (!ok)
                break;
        }
#endif
        return done;
    }

    // ------------------------------------------------------------- receiving

    // One datagram, if one is waiting. Never waits: size -1 with errno EAGAIN when there is none.
    udp_received try_receive_from(void* buffer, std::size_t capacity, endpoint* from = nullptr) const noexcept
    {
        udp_received out;
        iovec iov{buffer, capacity};
        msghdr m{};
        m.msg_iov = &iov;
        m.msg_iovlen = 1;
        if (from != nullptr) {
            m.msg_name = from->data();
            m.msg_namelen = endpoint::capacity();
        }
        char control[udp_batch::control_bytes];
        if (timestamps_) {
            m.msg_control = control;
            m.msg_controllen = sizeof control;
        }
        ssize_t n;
        do {
            n = ::recvmsg(fd_, &m, MSG_DONTWAIT);
        } while (n < 0 && errno == EINTR);
        if (n < 0)
            return out;
        out.size = n;
        out.truncated = (m.msg_flags & MSG_TRUNC) != 0;
        if (from != nullptr)
            from->set_size(m.msg_namelen);
        if (timestamps_)
            out.at = detail::arrival_time(m);
        return out;
    }

    // One datagram, waiting until the deadline for it. size -1 with errno ETIMEDOUT if none came.
    udp_received receive_from(void* buffer, std::size_t capacity, endpoint* from, std::chrono::milliseconds timeout,
                              std::string* err = nullptr) const
    {
        const detail::deadline dl(timeout);
        for (;;) {
            udp_received got = try_receive_from(buffer, capacity, from);
            if (got || (errno != EAGAIN && errno != EWOULDBLOCK)) {
                if (!got)
                    detail::set_err(err, "receive");
                return got;
            }
            if (!wait_readable(dl, err))
                return got;
        }
    }

    // Every datagram that is waiting, up to the batch's capacity, in one system call where the kernel has one.
    // Never waits. Returns the count, also batch.count().
    std::size_t try_receive_many(udp_batch& batch) const noexcept
    {
        batch.count_ = 0;
#if defined(__linux__)
        for (std::size_t i = 0; i != batch.slots_; ++i) {
            batch.iov_[i].iov_base = batch.storage_.data() + i * batch.each_;
            batch.iov_[i].iov_len = batch.each_;
            msghdr& m = batch.headers_[i].msg_hdr;
            std::memset(&m, 0, sizeof m);
            m.msg_iov = &batch.iov_[i];
            m.msg_iovlen = 1;
            m.msg_name = batch.from_[i].data();
            m.msg_namelen = endpoint::capacity();
            if (timestamps_) {
                m.msg_control = batch.control_.data() + i * udp_batch::control_bytes;
                m.msg_controllen = udp_batch::control_bytes;
            }
        }
        int n;
        do {
            n = ::recvmmsg(fd_, batch.headers_.data(), static_cast<unsigned>(batch.slots_), MSG_DONTWAIT, nullptr);
        } while (n < 0 && errno == EINTR);
        if (n <= 0)
            return 0;
        for (std::size_t i = 0; i != static_cast<std::size_t>(n); ++i) {
            msghdr& m = batch.headers_[i].msg_hdr;
            batch.size_[i] = batch.headers_[i].msg_len;
            batch.truncated_[i] = (m.msg_flags & MSG_TRUNC) != 0 ? 1 : 0;
            batch.from_[i].set_size(m.msg_namelen);
            batch.at_[i] = timestamps_ ? detail::arrival_time(m) : std::chrono::nanoseconds{0};
        }
        batch.count_ = static_cast<std::size_t>(n);
#else
        while (batch.count_ != batch.slots_) {
            const std::size_t i = batch.count_;
            const udp_received got =
                try_receive_from(batch.storage_.data() + i * batch.each_, batch.each_, &batch.from_[i]);
            if (!got)
                break;
            batch.size_[i] = static_cast<std::size_t>(got.size);
            batch.truncated_[i] = got.truncated ? 1 : 0;
            batch.at_[i] = got.at;
            ++batch.count_;
        }
#endif
        return batch.count_;
    }

    // Wait until the deadline for the first datagram, then take every one that is waiting. 0 with errno
    // ETIMEDOUT if none came.
    std::size_t receive_many(udp_batch& batch, std::chrono::milliseconds timeout, std::string* err = nullptr) const
    {
        const detail::deadline dl(timeout);
        for (;;) {
            if (try_receive_many(batch) != 0)
                return batch.count_;
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                detail::set_err(err, "receive");
                return 0;
            }
            if (!wait_readable(dl, err))
                return 0;
        }
    }

    // ------------------------------------------------------------- multicast

    // Receive a group's datagrams that arrive on an interface (an address or a name; empty: the default)
    bool join(const std::string& group, const std::string& interface_name = {}, std::string* err = nullptr) noexcept
    {
        return membership(group, interface_name, true, err);
    }
    bool leave(const std::string& group, const std::string& interface_name = {}, std::string* err = nullptr) noexcept
    {
        return membership(group, interface_name, false, err);
    }

    // The same, taking the group's datagrams from one sender only (source-specific multicast)
    bool join_source(const std::string& group, const std::string& source, const std::string& interface_name = {},
                     std::string* err = nullptr) noexcept
    {
        return source_membership(group, source, interface_name, true, err);
    }
    bool leave_source(const std::string& group, const std::string& source, const std::string& interface_name = {},
                      std::string* err = nullptr) noexcept
    {
        return source_membership(group, source, interface_name, false, err);
    }

    // The interface multicast sends leave by
    bool multicast_interface(const std::string& interface_name, std::string* err = nullptr) noexcept
    {
        if (family_ == AF_INET6) {
            unsigned index = 0;
            if (!detail::interface_index(interface_name, index))
                return no_interface(interface_name, err);
            return option(IPPROTO_IPV6, IPV6_MULTICAST_IF, &index, sizeof index, "multicast interface", err);
        }
        in_addr address{};
        if (!detail::interface_v4(interface_name, address))
            return no_interface(interface_name, err);
        return option(IPPROTO_IP, IP_MULTICAST_IF, &address, sizeof address, "multicast interface", err);
    }

    // How many routers a multicast send may cross. 0 stays on this host, 1 (the default) on this network.
    bool multicast_ttl(int hops, std::string* err = nullptr) noexcept
    {
        if (family_ == AF_INET6)
            return option(IPPROTO_IPV6, IPV6_MULTICAST_HOPS, &hops, sizeof hops, "multicast hops", err);
        const unsigned char ttl = static_cast<unsigned char>(hops);
        return option(IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl, "multicast ttl", err);
    }

    // Whether this host's own receivers of the group get what this socket sends to it. On by default; turn it
    // off on a publisher that has no subscribers beside it, and the kernel does less per send.
    bool multicast_loop(bool on, std::string* err = nullptr) noexcept
    {
        if (family_ == AF_INET6) {
            const unsigned loop = on ? 1 : 0;
            return option(IPPROTO_IPV6, IPV6_MULTICAST_LOOP, &loop, sizeof loop, "multicast loop", err);
        }
        const unsigned char loop = on ? 1 : 0;
        return option(IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof loop, "multicast loop", err);
    }

    // ------------------------------------------------------------- what the kernel granted
    int receive_buffer() const noexcept { return int_option(SO_RCVBUF); }
    int send_buffer() const noexcept { return int_option(SO_SNDBUF); }

    // Whether receives carry the kernel's arrival time
    bool timestamps() const noexcept { return timestamps_; }

private:
    bool option(int level, int name, const void* value, socklen_t size, const char* what, std::string* err) noexcept
    {
        if (fd_ >= 0 && ::setsockopt(fd_, level, name, value, size) == 0)
            return true;
        detail::set_err(err, what);
        return false;
    }

    int int_option(int name) const noexcept
    {
        int value = 0;
        socklen_t len = sizeof value;
        return fd_ >= 0 && ::getsockopt(fd_, SOL_SOCKET, name, &value, &len) == 0 ? value : 0;
    }

    static bool no_interface(const std::string& which, std::string* err)
    {
        if (err)
            *err = "no interface " + which;
        errno = ENODEV;
        return false;
    }

    static bool bad_address(const std::string& which, std::string* err)
    {
        if (err)
            *err = "not an address of this socket's family: " + which;
        errno = EINVAL;
        return false;
    }

    bool apply(const udp_options& o, std::string* err) noexcept
    {
        detail::set_nonblocking(fd_, true);
        const int on = 1;
        if (o.reuse_address && !option(SOL_SOCKET, SO_REUSEADDR, &on, sizeof on, "reuse address", err))
            return false;
#if defined(SO_REUSEPORT)
        if (o.reuse_port && !option(SOL_SOCKET, SO_REUSEPORT, &on, sizeof on, "reuse port", err))
            return false;
#endif
        if (o.broadcast && !option(SOL_SOCKET, SO_BROADCAST, &on, sizeof on, "broadcast", err))
            return false;
        // Buffer sizes are requests: the kernel caps them, and receive_buffer() reports what it gave
        if (o.send_buffer > 0)
            ::setsockopt(fd_, SOL_SOCKET, SO_SNDBUF, &o.send_buffer, sizeof o.send_buffer);
        if (o.receive_buffer > 0)
            ::setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &o.receive_buffer, sizeof o.receive_buffer);
        if (o.timestamps) {
#if defined(SO_TIMESTAMPNS)
            timestamps_ = ::setsockopt(fd_, SOL_SOCKET, SO_TIMESTAMPNS, &on, sizeof on) == 0;
#elif defined(SO_TIMESTAMP)
            timestamps_ = ::setsockopt(fd_, SOL_SOCKET, SO_TIMESTAMP, &on, sizeof on) == 0;
#endif
        }
#if defined(SO_BUSY_POLL)
        if (o.busy_poll_us > 0)
            ::setsockopt(fd_, SOL_SOCKET, SO_BUSY_POLL, &o.busy_poll_us, sizeof o.busy_poll_us);
#endif
        if (o.traffic_class >= 0) {
            if (family_ == AF_INET6) {
                if (!option(IPPROTO_IPV6, IPV6_TCLASS, &o.traffic_class, sizeof o.traffic_class, "traffic class", err))
                    return false;
            } else if (!option(IPPROTO_IP, IP_TOS, &o.traffic_class, sizeof o.traffic_class, "traffic class", err)) {
                return false;
            }
        }
#if defined(SO_NOSIGPIPE)
        ::setsockopt(fd_, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
        return true;
    }

    bool wait_readable(const detail::deadline& dl, std::string* err) const
    {
        const int rc = detail::wait_for(fd_, POLLIN, dl);
        if (rc > 0)
            return true;
        if (rc == 0) {
            errno = ETIMEDOUT;
            if (err)
                *err = "receive: timed out";
        } else {
            detail::set_err(err, "receive");
        }
        return false;
    }

    bool membership(const std::string& group, const std::string& interface_name, bool joining, std::string* err) noexcept
    {
        if (family_ == AF_INET6) {
            ipv6_mreq m{};
            if (::inet_pton(AF_INET6, group.c_str(), &m.ipv6mr_multiaddr) != 1)
                return bad_address(group, err);
            unsigned index = 0;
            if (!detail::interface_index(interface_name, index))
                return no_interface(interface_name, err);
            m.ipv6mr_interface = index;
            return option(IPPROTO_IPV6, joining ? IPV6_JOIN_GROUP : IPV6_LEAVE_GROUP, &m, sizeof m,
                          joining ? "join" : "leave", err);
        }
        ip_mreq m{};
        if (::inet_pton(AF_INET, group.c_str(), &m.imr_multiaddr) != 1)
            return bad_address(group, err);
        if (!detail::interface_v4(interface_name, m.imr_interface))
            return no_interface(interface_name, err);
        return option(IPPROTO_IP, joining ? IP_ADD_MEMBERSHIP : IP_DROP_MEMBERSHIP, &m, sizeof m,
                      joining ? "join" : "leave", err);
    }

    bool source_membership(const std::string& group, const std::string& source, const std::string& interface_name,
                           bool joining, std::string* err) noexcept
    {
        if (family_ == AF_INET6) {
#if defined(MCAST_JOIN_SOURCE_GROUP)
            group_source_req req{};
            if (!detail::interface_index(interface_name, req.gsr_interface))
                return no_interface(interface_name, err);
            auto* g = reinterpret_cast<sockaddr_in6*>(&req.gsr_group);
            auto* s = reinterpret_cast<sockaddr_in6*>(&req.gsr_source);
            g->sin6_family = AF_INET6;
            s->sin6_family = AF_INET6;
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
            g->sin6_len = sizeof(sockaddr_in6);
            s->sin6_len = sizeof(sockaddr_in6);
#endif
            if (::inet_pton(AF_INET6, group.c_str(), &g->sin6_addr) != 1)
                return bad_address(group, err);
            if (::inet_pton(AF_INET6, source.c_str(), &s->sin6_addr) != 1)
                return bad_address(source, err);
            return option(IPPROTO_IPV6, joining ? MCAST_JOIN_SOURCE_GROUP : MCAST_LEAVE_SOURCE_GROUP, &req, sizeof req,
                          joining ? "join source" : "leave source", err);
#else
            errno = ENOTSUP;
            detail::set_err(err, "join source");
            return false;
#endif
        }
        ip_mreq_source m{};
        if (::inet_pton(AF_INET, group.c_str(), &m.imr_multiaddr) != 1)
            return bad_address(group, err);
        if (::inet_pton(AF_INET, source.c_str(), &m.imr_sourceaddr) != 1)
            return bad_address(source, err);
        if (!detail::interface_v4(interface_name, m.imr_interface))
            return no_interface(interface_name, err);
        return option(IPPROTO_IP, joining ? IP_ADD_SOURCE_MEMBERSHIP : IP_DROP_SOURCE_MEMBERSHIP, &m, sizeof m,
                      joining ? "join source" : "leave source", err);
    }

    int fd_ = -1;
    int family_ = AF_INET;
    bool timestamps_ = false;
};

// ------------------------------------------------------------------ on the event loop
#if SNICHOLLS_HAS_EVENT_LOOP

struct udp_channel_config {
    // How many datagrams one wake of the loop takes before it lets the loop do something else
    std::size_t batch = 32;
    // The largest datagram received whole; a longer one arrives cut, with truncated set
    std::size_t datagram_bytes = 2048;
};

// A datagram as the handler sees it. The bytes are the channel's and are reused after the handler returns.
struct udp_datagram {
    const char* data;
    std::size_t size;
    const endpoint& from;
    bool truncated;
    std::chrono::nanoseconds at;
};

// A socket on the event loop. Datagrams go to one handler on the loop thread. Sends go straight to the kernel
// from whichever thread calls: there is no queue, because a datagram is sent whole or not at all and the kernel
// never needs the rest of it later. A copyable handle over a shared core, like tcp_connection.
class udp_channel
{
public:
    udp_channel() = default;

    // Join groups and set options on the socket first, then hand it over
    static udp_channel adopt(event_loop& loop, udp_socket socket, udp_channel_config config = {})
    {
        udp_channel out;
        if (!socket.valid())
            return out;
        auto c = std::make_shared<core>(std::move(socket), config);
        c->poster = loop.make_poster();
        c->watch = loop.watch(c->socket.fd(), fd_interest::read);
        std::weak_ptr<core> weak = c;
        c->watch.on_readable([weak] {
            if (auto live = weak.lock())
                live->readable();
        });
        c->watch.on_error([weak] {
            if (auto live = weak.lock())
                live->teardown();
        });
        c->self = c;                     // an open channel keeps itself alive
        out.c_ = std::move(c);
        return out;
    }

    // One handler; setting again replaces. Set it before the loop runs, or from the loop thread. To fan a feed
    // out to several listeners, emit a moveable_signal from it.
    void on_datagram(std::function<void(const udp_datagram&)> f) const
    {
        if (c_)
            c_->on_datagram = std::move(f);
    }
    void on_close(std::function<void()> f) const
    {
        if (c_)
            c_->on_close = std::move(f);
    }

    // Safe from any thread, never wait. false: closed, or the datagram did not go (see udp_socket::send).
    bool send(const void* data, std::size_t size) const noexcept
    {
        return open() && c_->socket.send(data, size);
    }
    bool send_to(const void* data, std::size_t size, const endpoint& to) const noexcept
    {
        return open() && c_->socket.send_to(data, size, to);
    }
    std::size_t send_many(const udp_message* messages, std::size_t count, const endpoint* to = nullptr) const noexcept
    {
        return open() ? c_->socket.send_many(messages, count, to) : 0;
    }

    bool open() const noexcept { return c_ && c_->is_open.load(std::memory_order_acquire); }
    std::uint16_t local_port() const noexcept { return c_ ? c_->socket.local_port() : 0; }
    // Datagrams delivered to the handler so far
    std::uint64_t received() const noexcept { return c_ ? c_->delivered.load(std::memory_order_relaxed) : 0; }

    // Safe from any thread. The descriptor itself is closed when the last handle goes, so a send racing a close
    // on another thread fails or goes: it never reaches a descriptor that now belongs to something else.
    void close() const
    {
        if (!c_)
            return;
        auto keep = c_;
        if (keep->poster.on_loop_thread())
            keep->teardown();
        else
            keep->poster.post([keep] { keep->teardown(); });
    }

private:
    struct core {
        core(udp_socket s, const udp_channel_config& config)
            : socket(std::move(s)), batch(config.batch, config.datagram_bytes) {}

        udp_socket socket;
        udp_batch batch;
        event_loop::poster poster;
        event_loop::fd_watch watch;
        std::atomic<bool> is_open{true};
        std::atomic<std::uint64_t> delivered{0};
        std::function<void(const udp_datagram&)> on_datagram;
        std::function<void()> on_close;
        std::shared_ptr<core> self;

        void readable()
        {
            if (!is_open.load(std::memory_order_acquire))
                return;
            auto keep = self;            // a handler may close the channel
            const std::size_t n = socket.try_receive_many(batch);
            for (std::size_t i = 0; i != n && is_open.load(std::memory_order_acquire); ++i) {
                delivered.fetch_add(1, std::memory_order_relaxed);
                if (on_datagram)
                    on_datagram(udp_datagram{batch.data(i), batch.size(i), batch.from(i), batch.truncated(i), batch.at(i)});
            }
        }

        void teardown()
        {
            if (!is_open.exchange(false, std::memory_order_acq_rel))
                return;
            auto keep = std::move(self);
            watch.reset();               // the loop stops looking; the descriptor outlives this, see close()
            on_datagram = nullptr;
            auto announce = std::move(on_close);
            on_close = nullptr;
            if (announce)
                announce();
        }
    };

    std::shared_ptr<core> c_;
};

#endif // SNICHOLLS_HAS_EVENT_LOOP

} // namespace net
} // namespace snicholls

#else
#define SNICHOLLS_HAS_UDP 0
#endif // SNICHOLLS_HAS_TCP

#endif /* net_udp_hpp */
