//
//  tests_udp.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - unit tests for UDP datagrams
//
//  The claims under test: a datagram arrives whole, byte for byte, an empty one among them; a receive honours its
//  deadline and a try_ receive never waits; a datagram longer than the buffer arrives cut and says so; a batch
//  goes out and comes in, in order, each with who sent it; a connected socket hears only its peer; sends never
//  wait, whatever the buffer holds; handles move without closing a descriptor twice; IPv6 works as IPv4 does;
//  a multicast group is joined by interface address and by interface name, left, and joined for one source; the
//  kernel's arrival time is there when asked for; and on the event loop datagrams reach the handler on the loop
//  thread while any thread sends and closes.
//
//  Multicast and IPv6 depend on the host: a container without either says so and skips, and does not fail.
//

#include "test_helpers.hpp"

#include "../TSMoveables/net/udp.hpp"

#if SNICHOLLS_HAS_UDP

#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace snicholls;
using namespace std::chrono_literals;

namespace {

void skip(const char* name, const std::string& why)
{
    std::cout << "SKIP  " << name << " (" << why << ")\n";
}

// A bound receiver and a sender connected to it, on loopback
struct udp_pair {
    net::udp_socket in;
    net::udp_socket out;
    net::endpoint to;

    explicit udp_pair(const net::udp_options& options = {})
    {
        std::string err;
        in = net::udp_socket::bind("127.0.0.1", 0, options, &err);
        assert(in.valid() && err.empty());
        assert(in.local_port() != 0);
        to = net::endpoint::of("127.0.0.1", in.local_port());
        assert(to.valid());
        out = net::udp_socket::open();
        assert(out.valid());
        assert(out.connect(to));
    }
};

void test_endpoint_is_an_address_resolved_once()
{
    const auto a = net::endpoint::of("127.0.0.1", 31337);
    assert(a.valid() && a.family() == AF_INET && a.port() == 31337);
    assert(a.address() == "127.0.0.1" && a.to_string() == "127.0.0.1:31337");
    assert(!a.multicast());
    assert(net::endpoint::of("239.1.2.3", 1).multicast());
    assert(a == net::endpoint::of("127.0.0.1", 31337));
    assert(a != net::endpoint::of("127.0.0.1", 31338));
    assert(a != net::endpoint::of("127.0.0.2", 31337));
    assert(!net::endpoint().valid() && net::endpoint().to_string() == "(no address)");

    const auto six = net::endpoint::of("ff02::1", 9);
    if (six.valid()) {
        assert(six.family() == AF_INET6 && six.multicast() && six.to_string() == "[ff02::1]:9");
    }

    net::endpoint bad;
    std::string err;
    assert(!net::endpoint::resolve("not an address at all", 1, bad, &err));
    assert(!bad.valid() && !err.empty());

    // forced to one protocol: a name that has both gives the one asked for, an address of the other kind fails
    const auto v4 = net::endpoint::of("localhost", 9, net::ip_version::v4);
    assert(v4.valid() && v4.family() == AF_INET && v4.address() == "127.0.0.1");
    const auto v6 = net::endpoint::of("localhost", 9, net::ip_version::v6);
    assert(!v6.valid() || v6.family() == AF_INET6);              // a host without IPv6 has no such answer
    assert(!net::endpoint::of("127.0.0.1", 9, net::ip_version::v6).valid());
    assert(!net::endpoint::of("::1", 9, net::ip_version::v4).valid());
    assert(net::family_of(net::ip_version::any) == AF_UNSPEC);

    // from one piece of text, as a configuration file has it
    assert(net::endpoint::parse("239.1.1.7:31337") == net::endpoint::of("239.1.1.7", 31337));
    assert(net::endpoint::parse("localhost:80", net::ip_version::v4) == net::endpoint::of("127.0.0.1", 80));
    if (six.valid())
        assert(net::endpoint::parse("[ff02::1]:9") == six);
    for (const char* wrong : {"", "239.1.1.7", "239.1.1.7:", ":31337x", "239.1.1.7:99999", "ff02::1:9", "host:12a"})
        assert(!net::endpoint::parse(wrong).valid());

    // a key in a hashed container
    assert(net::endpoint_hash{}(a) == net::endpoint_hash{}(net::endpoint::of("127.0.0.1", 31337)));
    assert(net::endpoint_hash{}(a) != net::endpoint_hash{}(net::endpoint::of("127.0.0.1", 31338)));
    pass("endpoint_is_an_address_resolved_once");
}

void test_udp_round_trip()
{
    udp_pair p;
    assert(p.out.send("quote", 5));
    char buf[64];
    net::endpoint from;
    const auto got = p.in.receive_from(buf, sizeof buf, &from, 2s);
    assert(got && got.size == 5 && !got.truncated);
    assert(std::memcmp(buf, "quote", 5) == 0);
    assert(from.valid() && from.address() == "127.0.0.1" && from.port() == p.out.local_port());

    // and back, to wherever it came from
    assert(p.in.send_to("fill", 4, from));
    const auto back = p.out.receive_from(buf, sizeof buf, nullptr, 2s);
    assert(back.size == 4 && std::memcmp(buf, "fill", 4) == 0);
    pass("udp_round_trip");
}

void test_udp_carries_arbitrary_bytes_and_an_empty_datagram()
{
    udp_pair p;
    std::string every;
    for (int i = 0; i != 1024; ++i)
        every.push_back(static_cast<char>(i));               // every byte value, zero among them
    assert(p.out.send(every.data(), every.size()));
    std::vector<char> buf(2048);
    auto got = p.in.receive_from(buf.data(), buf.size(), nullptr, 2s);
    assert(got.size == 1024 && std::memcmp(buf.data(), every.data(), every.size()) == 0);

    assert(p.out.send("", 0));                               // a datagram of no bytes is a datagram
    got = p.in.receive_from(buf.data(), buf.size(), nullptr, 2s);
    assert(got && got.size == 0);
    pass("udp_carries_arbitrary_bytes_and_an_empty_datagram");
}

void test_udp_receive_honours_its_deadline()
{
    udp_pair p;
    char buf[16];
    std::string err;
    const auto t0 = std::chrono::steady_clock::now();
    const auto got = p.in.receive_from(buf, sizeof buf, nullptr, 100ms, &err);
    const auto took = std::chrono::steady_clock::now() - t0;
    assert(!got && got.size == -1 && errno == ETIMEDOUT && !err.empty());
    assert(took >= 90ms && took < 5s);

    net::udp_batch batch(4);
    const auto t1 = std::chrono::steady_clock::now();
    assert(p.in.receive_many(batch, 100ms) == 0 && errno == ETIMEDOUT);
    assert(std::chrono::steady_clock::now() - t1 >= 90ms);
    pass("udp_receive_honours_its_deadline");
}

void test_udp_try_receive_never_waits()
{
    udp_pair p;
    char buf[16];
    const auto none = p.in.try_receive_from(buf, sizeof buf);
    assert(!none && (errno == EAGAIN || errno == EWOULDBLOCK));
    net::udp_batch batch(4);
    assert(p.in.try_receive_many(batch) == 0 && batch.count() == 0);

    // a thread that spins: it gets the datagram without ever sleeping in the kernel
    assert(p.out.send("tick", 4));
    net::udp_received got;
    assert(spin_until_for([&] { return bool(got = p.in.try_receive_from(buf, sizeof buf)); }));
    assert(got.size == 4);
    pass("udp_try_receive_never_waits");
}

void test_udp_says_when_a_datagram_was_cut()
{
    udp_pair p;
    const std::string longer(100, 'x');
    assert(p.out.send(longer.data(), longer.size()));
    char small[10];
    const auto got = p.in.receive_from(small, sizeof small, nullptr, 2s);
    assert(got && got.truncated && got.size == 10);

    // the rest is gone: the next receive is the next datagram, not the tail of this one
    assert(p.out.send("next", 4));
    char buf[64];
    const auto next = p.in.receive_from(buf, sizeof buf, nullptr, 2s);
    assert(next.size == 4 && !next.truncated && std::memcmp(buf, "next", 4) == 0);

    assert(p.out.send(longer.data(), longer.size()));
    net::udp_batch batch(2, 10);
    assert(p.in.receive_many(batch, 2s) == 1 && batch.truncated(0));
    pass("udp_says_when_a_datagram_was_cut");
}

void test_udp_batches_go_out_and_come_in_in_order()
{
    udp_pair p;
    static constexpr std::size_t total = 200;
    std::vector<std::string> texts;
    std::vector<net::udp_message> messages;
    for (std::size_t i = 0; i != total; ++i)
        texts.push_back("message " + std::to_string(i));
    for (const auto& t : texts)
        messages.push_back({t.data(), t.size()});

    // more than one system call's worth, and to an address as well as to the connected peer
    assert(p.out.send_many(messages.data(), 100) == 100);
    net::udp_socket other = net::udp_socket::open();
    assert(other.send_many(messages.data() + 100, 100, &p.to) == 100);

    net::udp_batch batch(64);
    std::size_t seen = 0;
    while (seen != total) {
        const std::size_t n = p.in.receive_many(batch, 2s);
        assert(n != 0 && n <= batch.capacity() && n == batch.count());
        for (std::size_t i = 0; i != n; ++i, ++seen) {
            assert(std::string(batch.data(i), batch.size(i)) == texts[seen]);
            assert(batch.from(i).port() == (seen < 100 ? p.out.local_port() : other.local_port()));
            assert(!batch.truncated(i));
        }
    }
    pass("udp_batches_go_out_and_come_in_in_order");
}

void test_udp_connected_socket_hears_only_its_peer()
{
    udp_pair p;
    // p.in connects back to p.out, so a third socket's datagrams are not for it
    assert(p.out.send("hello", 5));
    char buf[16];
    net::endpoint from;
    assert(p.in.receive_from(buf, sizeof buf, &from, 2s));
    assert(p.in.connect(from));

    net::udp_socket stranger = net::udp_socket::open();
    assert(stranger.send_to("intruder", 8, p.to));
    assert(p.out.send("friend", 6));
    const auto got = p.in.receive_from(buf, sizeof buf, nullptr, 2s);
    assert(got.size == 6 && std::memcmp(buf, "friend", 6) == 0);
    assert(!p.in.receive_from(buf, sizeof buf, nullptr, 50ms));
    pass("udp_connected_socket_hears_only_its_peer");
}

void test_udp_sends_never_wait()
{
    // Nobody reads. However many go, each send returns at once: sent, or refused with the buffer full.
    net::udp_options small;
    small.send_buffer = 4096;
    small.receive_buffer = 4096;
    net::udp_socket in = net::udp_socket::bind("127.0.0.1", 0, small);
    net::udp_socket out = net::udp_socket::open(AF_INET, small);
    assert(in.valid() && out.valid());
    assert(in.receive_buffer() > 0 && out.send_buffer() > 0);
    assert(out.connect(net::endpoint::of("127.0.0.1", in.local_port())));
    const std::string payload(1000, 'q');
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i != 20000; ++i)
        (void)out.send(payload.data(), payload.size());
    assert(std::chrono::steady_clock::now() - t0 < 20s);
    pass("udp_sends_never_wait");
}

void test_udp_handles_move_without_double_closing()
{
    net::udp_socket a = net::udp_socket::bind("127.0.0.1", 0);
    const int fd = a.fd();
    const std::uint16_t port = a.local_port();
    net::udp_socket b = std::move(a);
    assert(!a.valid() && b.valid() && b.fd() == fd && b.local_port() == port);
    net::udp_socket c;
    c = std::move(b);
    assert(!b.valid() && c.fd() == fd);
    c.close();
    c.close();
    assert(!c.valid());

    net::udp_socket d = net::udp_socket::bind("127.0.0.1", 0);
    const int released = d.release();
    assert(!d.valid() && released >= 0);
    ::close(released);

    std::string err;
    assert(!net::udp_socket::bind("203.0.113.77", 1, {}, &err).valid() && !err.empty());     // not ours to bind
    pass("udp_handles_move_without_double_closing");
}

void test_udp_ipv6()
{
    std::string err;
    net::udp_socket in = net::udp_socket::bind("::1", 0, {}, &err);
    if (!in.valid())
        return skip("udp_ipv6", "no IPv6 loopback here: " + err);
    assert(in.family() == AF_INET6);
    const auto to = net::endpoint::of("::1", in.local_port());
    net::udp_socket out = net::udp_socket::open(AF_INET6);
    assert(out.valid() && out.send_to("six", 3, to));
    char buf[16];
    net::endpoint from;
    const auto got = in.receive_from(buf, sizeof buf, &from, 2s);
    assert(got.size == 3 && from.family() == AF_INET6 && from.address() == "::1");
    pass("udp_ipv6");
}

// The name of the loopback interface, whatever this system calls it
std::string loopback_name()
{
    for (const char* name : {"lo", "lo0"}) {
        in_addr a{};
        if (net::detail::interface_v4(name, a) && a.s_addr == htonl(INADDR_LOOPBACK))
            return name;
    }
    return {};
}

void test_udp_interfaces_by_name_and_by_address()
{
    in_addr a{};
    assert(net::detail::interface_v4("", a) && a.s_addr == htonl(INADDR_ANY));
    assert(net::detail::interface_v4("127.0.0.1", a) && a.s_addr == htonl(INADDR_LOOPBACK));
    assert(!net::detail::interface_v4("no-such-interface-0", a));
    unsigned index = 99;
    assert(net::detail::interface_index("", index) && index == 0);
    assert(!net::detail::interface_index("no-such-interface-0", index));
    const std::string lo = loopback_name();
    if (lo.empty())
        return skip("udp_interfaces_by_name_and_by_address", "no loopback interface called lo or lo0");
    unsigned by_name = 0;
    unsigned by_address = 0;
    assert(net::detail::interface_index(lo, by_name) && by_name != 0);
    assert(net::detail::interface_index("127.0.0.1", by_address) && by_address == by_name);

    net::udp_socket s = net::udp_socket::open();
    std::string err;
    assert(!s.multicast_interface("no-such-interface-0", &err) && !err.empty());
    assert(!s.join("not a group", "", &err));
    pass("udp_interfaces_by_name_and_by_address");
}

// One datagram to a group on loopback, and whether a receiver joined that way gets it
bool multicast_delivers(net::udp_socket& in, const std::string& group, const char* text)
{
    net::udp_socket out = net::udp_socket::open();
    if (!out.multicast_interface("127.0.0.1") || !out.multicast_ttl(0) || !out.multicast_loop(true))
        return false;
    const auto to = net::endpoint::of(group, in.local_port());
    char buf[64];
    for (int attempt = 0; attempt != 20; ++attempt) {
        if (!out.send_to(text, std::strlen(text), to))
            return false;
        const auto got = in.receive_from(buf, sizeof buf, nullptr, 100ms);
        if (got && std::string(buf, static_cast<std::size_t>(got.size)) == text)
            return true;
    }
    return false;
}

void drain(net::udp_socket& in)
{
    char buf[64];
    while (in.receive_from(buf, sizeof buf, nullptr, 100ms)) {
    }
}

void test_udp_multicast()
{
    static constexpr const char* group = "239.255.71.11";
    net::udp_options shared;
    shared.reuse_address = true;
    shared.reuse_port = true;
    std::string err;
    net::udp_socket in = net::udp_socket::bind("", 0, shared, &err);
    assert(in.valid());
    if (!in.join(group, "127.0.0.1", &err))
        return skip("udp_multicast", "cannot join a group on loopback here: " + err);
    if (!multicast_delivers(in, group, "by address"))
        return skip("udp_multicast", "this host does not loop multicast back on loopback");

    // two receivers of one group on one host both hear it
    net::udp_socket second = net::udp_socket::bind("", in.local_port(), shared, &err);
    assert(second.valid() && second.join(group, "127.0.0.1"));
    net::udp_socket out = net::udp_socket::open();
    assert(out.multicast_interface("127.0.0.1") && out.multicast_ttl(0));
    assert(out.connect(net::endpoint::of(group, in.local_port())));
    assert(out.send("both", 4));
    char buf[16];
    assert(in.receive_from(buf, sizeof buf, nullptr, 2s).size == 4);
    assert(second.receive_from(buf, sizeof buf, nullptr, 2s).size == 4);
    second.close();

    // after leave, nothing more
    assert(in.leave(group, "127.0.0.1"));
    drain(in);
    assert(out.send("gone", 4));
    assert(!in.receive_from(buf, sizeof buf, nullptr, 200ms));

    // joined by the interface's name, which is how a configuration file usually has it
    const std::string lo = loopback_name();
    if (!lo.empty()) {
        assert(in.join(group, lo, &err));
        assert(multicast_delivers(in, group, "by name"));
        assert(in.leave(group, lo));
        drain(in);
    }

    // turned off, this host's receivers do not hear its own sends. Linux cannot show that here: sent out of the
    // loopback interface itself, everything comes back whatever the option says, so there only the option is set.
    assert(in.join(group, "127.0.0.1"));
    assert(out.multicast_loop(false));
#if !defined(__linux__)
    assert(out.send("quiet", 5));
    assert(!in.receive_from(buf, sizeof buf, nullptr, 200ms));
#endif
    pass("udp_multicast");
}

void test_udp_multicast_from_one_source()
{
    static constexpr const char* group = "232.71.71.12";         // the source-specific range
    net::udp_options shared;
    shared.reuse_address = true;
    shared.reuse_port = true;
    std::string err;
    net::udp_socket in = net::udp_socket::bind("", 0, shared);
    assert(in.valid());
    if (!in.join_source(group, "127.0.0.1", "127.0.0.1", &err))
        return skip("udp_multicast_from_one_source", "cannot join a source on loopback here: " + err);
    if (!multicast_delivers(in, group, "from the source"))
        return skip("udp_multicast_from_one_source", "this host does not loop source-specific multicast back");
    assert(in.leave_source(group, "127.0.0.1", "127.0.0.1"));
    assert(!in.join_source(group, "not a source", "127.0.0.1", &err));
    pass("udp_multicast_from_one_source");
}

void test_udp_arrival_times()
{
    net::udp_options stamped;
    stamped.timestamps = true;
    udp_pair p(stamped);
    if (!p.in.timestamps())
        return skip("udp_arrival_times", "this kernel gives no arrival times");
    const auto before = std::chrono::system_clock::now().time_since_epoch();
    assert(p.out.send("timed", 5));
    char buf[16];
    const auto got = p.in.receive_from(buf, sizeof buf, nullptr, 2s);
    const auto after = std::chrono::system_clock::now().time_since_epoch();
    assert(got.size == 5);
    assert(got.at > before - 1s && got.at < after + 1s);         // the kernel's clock, near ours

    assert(p.out.send("timed", 5));
    net::udp_batch batch(4);
    assert(p.in.receive_many(batch, 2s) == 1);
    assert(batch.at(0) > before - 1s && batch.at(0) < std::chrono::system_clock::now().time_since_epoch() + 1s);

    udp_pair plain;                                               // not asked for: not there
    assert(plain.out.send("plain", 5));
    assert(plain.in.receive_from(buf, sizeof buf, nullptr, 2s).at.count() == 0);
    pass("udp_arrival_times");
}

#if SNICHOLLS_HAS_EVENT_LOOP

void test_udp_channel_on_the_loop()
{
    event_loop loop;
    net::udp_socket bound = net::udp_socket::bind("127.0.0.1", 0);
    const std::uint16_t port = bound.local_port();
    net::udp_channel channel = net::udp_channel::adopt(loop, std::move(bound));
    assert(channel.open() && channel.local_port() == port);

    static constexpr int total = 500;
    std::atomic<int> seen{0};
    std::atomic<int> off_loop{0};
    std::atomic<int> closed{0};
    std::atomic<bool> in_order{true};
    channel.on_datagram([&](const net::udp_datagram& d) {
        if (!loop.on_loop_thread())
            off_loop.fetch_add(1);
        if (std::string(d.data, d.size) != "tick " + std::to_string(seen.load()))
            in_order.store(false);
        seen.fetch_add(1);
        channel.send_to("ack", 3, d.from);                       // a reply from the loop thread
    });
    channel.on_close([&] { closed.fetch_add(1); });

    std::thread th([&] { loop.run(); });
    spin_until([&] { return loop.running(); });

    net::udp_socket out = net::udp_socket::open();
    assert(out.connect(net::endpoint::of("127.0.0.1", port)));
    int acks = 0;
    char buf[16];
    for (int i = 0; i != total; ++i) {
        const std::string text = "tick " + std::to_string(i);
        assert(out.send(text.data(), text.size()));
        assert(out.receive_from(buf, sizeof buf, nullptr, 5s).size == 3);        // paced by the reply
        ++acks;
    }
    assert(acks == total && seen.load() == total && off_loop.load() == 0 && in_order.load());
    assert(channel.received() == std::uint64_t(total));

    // any thread sends through the channel: straight to the kernel, no queue
    net::udp_socket listener = net::udp_socket::bind("127.0.0.1", 0);
    const auto there = net::endpoint::of("127.0.0.1", listener.local_port());
    std::vector<std::thread> senders;
    for (int t = 0; t != 4; ++t)
        senders.emplace_back([&] {
            for (int i = 0; i != 50; ++i)
                while (!channel.send_to("x", 1, there))          // refused with the buffer full: send it again
                    std::this_thread::yield();
        });
    for (auto& s : senders)
        s.join();
    int heard = 0;
    while (heard != 200 && listener.receive_from(buf, sizeof buf, nullptr, 2s))
        ++heard;
    assert(heard == 200);

    // and any thread closes it: once, and nothing is sent or delivered after
    net::udp_channel copy = channel;
    channel.close();
    copy.close();
    assert(spin_until_for([&] { return closed.load() == 1; }));
    assert(!channel.open() && !channel.send_to("x", 1, there));
    assert(out.send("late", 4));
    std::this_thread::sleep_for(20ms);
    assert(seen.load() == total && closed.load() == 1);

    loop.post([&] { loop.stop(); });
    th.join();
    pass("udp_channel_on_the_loop");
}

#endif

// Threads that send on one socket at the same instant do not refuse each other. macOS answers such a send with
// EAGAIN, which the socket tries again at once; a reader that keeps up leaves no other reason for a refusal there.
void test_udp_threads_share_a_socket()
{
    net::udp_socket in = net::udp_socket::bind("127.0.0.1", 0);
    net::udp_socket out = net::udp_socket::bind("127.0.0.1", 0);
    assert(out.connect(net::endpoint::of("127.0.0.1", in.local_port())));
    std::atomic<bool> stop{false};
    std::atomic<long> refused{0};
    std::atomic<long> heard{0};
    std::thread reader([&] {
        char buffer[64];
        while (!stop.load())
            if (in.try_receive_from(buffer, sizeof buffer).size >= 0)
                heard.fetch_add(1);
    });
    std::vector<std::thread> senders;
    for (int t = 0; t != 3; ++t)
        senders.emplace_back([&] {
            const char datagram[27] = {};
            for (int i = 0; i != 20000; ++i)
                if (!out.send(datagram, sizeof datagram))
                    refused.fetch_add(1);
        });
    for (auto& s : senders)
        s.join();
    stop.store(true);
    reader.join();
    assert(heard.load() > 0);
#if defined(__APPLE__)
    // Without the retry most of these are refused (88% measured). The retry is bounded, so a machine with fewer
    // cores than senders may still refuse a few: under one in a hundred is the retry at work.
    assert(refused.load() * 100 < 3 * 20000);
#endif
    pass("udp_threads_share_a_socket");
}

} // namespace

void run_udp_tests()
{
    test_endpoint_is_an_address_resolved_once();
    test_udp_round_trip();
    test_udp_carries_arbitrary_bytes_and_an_empty_datagram();
    test_udp_receive_honours_its_deadline();
    test_udp_try_receive_never_waits();
    test_udp_says_when_a_datagram_was_cut();
    test_udp_batches_go_out_and_come_in_in_order();
    test_udp_connected_socket_hears_only_its_peer();
    test_udp_sends_never_wait();
    test_udp_threads_share_a_socket();
    test_udp_handles_move_without_double_closing();
    test_udp_ipv6();
    test_udp_interfaces_by_name_and_by_address();
    test_udp_multicast();
    test_udp_multicast_from_one_source();
    test_udp_arrival_times();
#if SNICHOLLS_HAS_EVENT_LOOP
    test_udp_channel_on_the_loop();
#endif
}

#else // !SNICHOLLS_HAS_UDP

void run_udp_tests() {}

#endif
