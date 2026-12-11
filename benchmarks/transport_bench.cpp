//
//  transport_bench.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the message transports against each other, and against sockets written by hand.
//
//  One contract (core's message_transport), every carrier, the same work on each: a 32-byte quote from one sender
//  to one receiver on this machine.
//
//    in memory              core's reference: the sender calls the receiver, no kernel, no thread
//    UDP, by hand           sendto and recv on two sockets: the floor for a datagram
//    UDP                    net/udp_messages.hpp, a receiver that sleeps between datagrams
//    UDP, spinning          the same, a receiver that never sleeps
//    UDP, queued            the same behind net/buffered_messages.hpp on both sides
//    TCP                    net/tcp_messages.hpp, a receiver that sleeps between messages
//    TCP, spinning          the same, a receiver that never sleeps
//    UDP, batches of 64     sixty-four quotes to the kernel in one call, where it has such a call
//    UDP, packed            net/packed_messages.hpp: forty-three quotes in each datagram
//    UDP, 1,400 bytes       one large message a datagram
//    TCP, 64 KiB            one large message a write
//    TCP, packed            the quotes, some 1,760 to a write
//    WebSocket              http/ws_messages.hpp
//
//  Each is run raw (bytes to a handler called directly) and typed (a struct through core's typed layer and
//  raw_value_codec). Two numbers:
//
//    latency      one quote at a time, the next only after the last arrived; the time from just before the send to
//                 inside the handler. Median, 99th and 99.9th percentile.
//    throughput   as many as the sender can send for a fixed time; quotes a second received, megabytes a second,
//                 and what share arrived (a datagram sent faster than it is read is dropped, and is counted)
//
//  Loopback has no wire: these compare the software, not a network. A direct handler is also set against one
//  std::function slot, which is the cost of choosing a listener at run time.
//
//  Build and run:   make bench-transport
//

#include "http/ws_messages.hpp"
#include "net/buffered_messages.hpp"
#include "net/packed_messages.hpp"
#include "net/tcp_messages.hpp"
#include "net/udp_messages.hpp"

#include <snicholls/core/interfaces/message_transport_reference.hpp>
#include <snicholls/core/interfaces/message_transport_typed.hpp>
#include <snicholls/core/interfaces/value_codec_reference.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace snicholls;
using namespace std::chrono_literals;

namespace {

struct quote {
    std::int64_t sent;          // steady-clock nanoseconds, just before the send
    std::uint32_t instrument;
    std::uint32_t sequence;
    double bid;
    double ask;
};
static_assert(sizeof(quote) == 32);

std::int64_t now_ns() noexcept
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// What a receiver's handler writes to. Written by one thread, read after it is quiet.
struct probe {
    static constexpr std::size_t samples = 20000;
    std::atomic<std::uint64_t> received{0};
    std::vector<std::int64_t> latency = std::vector<std::int64_t>(samples);
    std::atomic<bool> timing{false};
    std::size_t bytes_each = sizeof(quote);     // for megabytes a second

    void take(std::int64_t sent) noexcept
    {
        const std::uint64_t i = received.load(std::memory_order_relaxed);
        if (timing.load(std::memory_order_relaxed) && i < samples)
            latency[i] = now_ns() - sent;
        received.store(i + 1, std::memory_order_release);
    }
};

struct raw_handler {
    probe* p;
    void operator()(const std::string_view& m, const peer_address&) const noexcept
    {
        std::int64_t sent = 0;
        std::memcpy(&sent, m.data(), sizeof sent);
        p->take(sent);
    }
};

auto typed_probe(probe* p)
{
    return make_typed_handler<quote>(raw_value_codec{}, [p](const quote& q, const peer_address&) noexcept { p->take(q.sent); });
}

struct result {
    double p50 = 0, p99 = 0, p999 = 0;      // microseconds
    double per_second = 0;
    double megabytes = 0;
    double arrived = 0;                     // share of what was sent
};

// `send` sends one quote stamped with the time and says whether it went; `burst` sends as many as it likes in one
// call and says how many went
template <typename Send, typename Burst>
result measure(probe& p, Send&& send, Burst&& burst)
{
    result r;
    // until the two ends have found each other
    const auto patience = std::chrono::steady_clock::now() + 10s;
    while (p.received.load() == 0 && std::chrono::steady_clock::now() < patience) {
        send(now_ns());
        std::this_thread::sleep_for(1ms);
    }
    std::this_thread::sleep_for(50ms);

    // latency: one at a time
    p.received.store(0);
    p.timing.store(true);
    for (std::uint64_t i = 0; i != probe::samples; ++i) {
        while (!send(now_ns()))
            std::this_thread::yield();
        const auto give_up = std::chrono::steady_clock::now() + 200ms;
        while (p.received.load(std::memory_order_acquire) <= i && std::chrono::steady_clock::now() < give_up) {
        }
        if (p.received.load() <= i)
            p.received.store(i + 1);        // lost: do not wait for it for ever
    }
    p.timing.store(false);
    std::vector<std::int64_t> sorted = p.latency;
    std::sort(sorted.begin(), sorted.end());
    r.p50 = double(sorted[sorted.size() / 2]) / 1000.0;
    r.p99 = double(sorted[sorted.size() * 99 / 100]) / 1000.0;
    r.p999 = double(sorted[sorted.size() * 999 / 1000]) / 1000.0;

    // throughput: flat out for a second
    std::this_thread::sleep_for(50ms);
    p.received.store(0);
    std::uint64_t sent = 0;
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < 1s)
        sent += burst();
    // what is still on its way
    for (std::uint64_t had = 0, quiet = 0; quiet < 20;) {
        std::this_thread::sleep_for(5ms);
        const std::uint64_t got = p.received.load();
        quiet = got == had ? quiet + 1 : 0;
        had = got;
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() - 0.1;
    const double got = double(p.received.load());
    r.per_second = got / seconds;
    r.megabytes = got * double(p.bytes_each) / 1e6 / seconds;
    r.arrived = sent != 0 ? got / double(sent) : 0;
    return r;
}

template <typename Send>
result measure(probe& p, Send&& send)
{
    return measure(p, send, [&send] {
        std::uint64_t went = 0;
        for (int i = 0; i != 64; ++i)
            went += send(0) ? 1 : 0;
        return went;
    });
}

void print(const char* name, const char* form, const result& r)
{
    std::printf("  %-22s %-6s %9.1f %9.1f %9.1f   %11.0f %8.1f %8.1f%%\n", name, form, r.p50, r.p99, r.p999, r.per_second,
                r.megabytes, r.arrived * 100.0);
    std::fflush(stdout);
}

// Raw and typed over one kind of transport. `make_pair(handler)` builds an open (sender, receiver).
template <typename Sender>
auto raw_send(Sender& out)
{
    return [&out](std::int64_t stamp) {
        quote q{stamp, 7, 0, 0.6512, 0.6514};
        return out.broadcast(std::string_view(reinterpret_cast<const char*>(&q), sizeof q));
    };
}

template <typename Sender>
auto typed_send(Sender& out)
{
    return [&out](std::int64_t stamp) { return out.broadcast(quote{stamp, 7, 0, 0.6512, 0.6514}); };
}

void by_hand()
{
    net::udp_socket in = net::udp_socket::bind("127.0.0.1", 0);
    net::udp_socket out = net::udp_socket::open();
    out.connect(net::endpoint::of("127.0.0.1", in.local_port()));
    probe p;
    std::atomic<bool> stop{false};
    std::thread reader([&] {
        char buffer[2048];
        while (!stop.load(std::memory_order_acquire)) {
            const auto got = in.receive_from(buffer, sizeof buffer, nullptr, 50ms);
            if (got.size >= std::ptrdiff_t(sizeof(std::int64_t))) {
                std::int64_t sent = 0;
                std::memcpy(&sent, buffer, sizeof sent);
                p.take(sent);
            }
        }
    });
    print("UDP, by hand", "raw", measure(p, [&](std::int64_t stamp) {
              quote q{stamp, 7, 0, 0.6512, 0.6514};
              return out.send(&q, sizeof q);
          }));
    stop.store(true);
    reader.join();
}

void udp(const char* name, bool spin)
{
    net::udp_receiver_options ro;
    ro.host = "127.0.0.1";
    ro.spin = spin;
    ro.placement = {"bench-feed"};
    {
        probe p;
        net::udp_receiver in(ro, raw_handler{&p});
        in.open();
        net::udp_sender_options so;
        so.to = net::endpoint::of("127.0.0.1", in.local_port());
        net::udp_sender<> out(so);
        out.open();
        print(name, "raw", measure(p, raw_send(out)));
    }
    {
        probe p;
        net::udp_receiver in(ro, typed_probe(&p));
        in.open();
        net::udp_sender_options so;
        so.to = net::endpoint::of("127.0.0.1", in.local_port());
        typed_sender<quote, raw_value_codec, net::udp_sender<>> out{net::udp_sender<>(so)};
        out.open();
        print(name, "typed", measure(p, typed_send(out)));
    }
}

// Sixty-four quotes handed to the kernel in one call (sendmmsg on Linux; a loop elsewhere), and taken sixty-four
// at a time by the receiver (recvmmsg on Linux)
void udp_batched()
{
    net::udp_receiver_options ro;
    ro.host = "127.0.0.1";
    ro.spin = true;
    ro.socket.receive_buffer = 8 * 1024 * 1024;
    probe p;
    net::udp_receiver in(ro, raw_handler{&p});
    in.open();
    net::udp_sender_options so;
    so.to = net::endpoint::of("127.0.0.1", in.local_port());
    net::udp_sender<> out(so);
    out.open();
    static constexpr std::size_t batch = 64;
    quote quotes[batch];
    net::udp_message messages[batch];
    for (std::size_t i = 0; i != batch; ++i) {
        quotes[i] = quote{0, 7, std::uint32_t(i), 0.6512, 0.6514};
        messages[i] = net::udp_message{&quotes[i], sizeof(quote)};
    }
    print("UDP, batches of 64", "raw", measure(p, raw_send(out), [&] { return std::uint64_t(out.broadcast_many(messages, batch)); }));
}

// The same quotes, packed: as many as fit in one datagram, or in one 64 KiB write, to each system call
template <typename Out, typename In>
void packed(const char* name, std::size_t largest, probe& p, Out make_sender, In make_receiver)
{
    auto in = make_receiver(net::unpacked(raw_handler{&p}));
    in.open();
    net::packed_options o;
    o.largest = largest;
    net::packed_sender out(make_sender(in), o);
    out.open();
    const std::size_t each = largest / (sizeof(quote) + 2);
    print(name, "raw", measure(
                           p,
                           [&](std::int64_t stamp) {
                               quote q{stamp, 7, 0, 0.6512, 0.6514};
                               return out.broadcast(std::string_view(reinterpret_cast<const char*>(&q), sizeof q)) && out.flush();
                           },
                           [&] {
                               quote q{0, 7, 0, 0.6512, 0.6514};
                               const std::string_view bytes(reinterpret_cast<const char*>(&q), sizeof q);
                               std::uint64_t went = 0;
                               for (std::size_t i = 0; i != each; ++i)
                                   went += out.broadcast(bytes) ? 1 : 0;
                               return out.flush() ? went : std::uint64_t(0);
                           }));
}

void udp_packed()
{
    probe p;
    packed(
        "UDP, packed", net::udp_safe_payload, p,
        [](auto& in) {
            net::udp_sender_options so;
            so.to = net::endpoint::of("127.0.0.1", in.local_port());
            return net::udp_sender<>(so);
        },
        [](auto handler) {
            net::udp_receiver_options ro;
            ro.host = "127.0.0.1";
            ro.spin = true;
            ro.socket.receive_buffer = 8 * 1024 * 1024;
            return net::udp_receiver(ro, std::move(handler));
        });
}

// Large messages: what each carrier moves when a system call is given something to carry
void udp_large()
{
    static constexpr std::size_t size = 1400;
    probe p;
    p.bytes_each = size;
    net::udp_receiver_options ro;
    ro.host = "127.0.0.1";
    ro.spin = true;
    ro.socket.receive_buffer = 8 * 1024 * 1024;
    net::udp_receiver in(ro, raw_handler{&p});
    in.open();
    net::udp_sender_options so;
    so.to = net::endpoint::of("127.0.0.1", in.local_port());
    net::udp_sender<> out(so);
    out.open();
    std::string payload(size, 'q');
    print("UDP, 1,400 bytes", "raw", measure(p, [&](std::int64_t stamp) {
              std::memcpy(&payload[0], &stamp, sizeof stamp);
              return out.broadcast(payload);
          }));
}

void tcp_large_and_packed()
{
    net::tcp_sender_options so;
    so.host = "127.0.0.1";
    so.connection.write_high_water = 64u * 1024 * 1024;
    {
        static constexpr std::size_t size = 64 * 1024;
        probe p;
        p.bytes_each = size;
        net::tcp_sender<> out(so);
        out.open();
        net::tcp_receiver_options ro;
        ro.port = out.port();
        ro.spin = true;
        net::tcp_receiver in(ro, raw_handler{&p});
        in.open();
        std::string payload(size, 'q');
        print("TCP, 64 KiB", "raw", measure(p, [&](std::int64_t stamp) {
                  std::memcpy(&payload[0], &stamp, sizeof stamp);
                  return out.broadcast(payload);
              }));
    }
    {
        probe p;
        net::tcp_sender<> publisher(so);
        publisher.open();
        const std::uint16_t port = publisher.port();
        net::tcp_receiver_options ro;
        ro.port = port;
        ro.spin = true;
        net::tcp_receiver in(ro, net::unpacked(raw_handler{&p}));
        in.open();
        net::packed_options o;
        o.largest = 60000;
        net::packed_sender out(std::move(publisher), o);
        out.open();
        const std::size_t each = o.largest / (sizeof(quote) + 2);
        print("TCP, packed", "raw", measure(
                                        p,
                                        [&](std::int64_t stamp) {
                                            quote q{stamp, 7, 0, 0.6512, 0.6514};
                                            return out.broadcast(std::string_view(reinterpret_cast<const char*>(&q), sizeof q)) &&
                                                   out.flush();
                                        },
                                        [&] {
                                            quote q{0, 7, 0, 0.6512, 0.6514};
                                            const std::string_view bytes(reinterpret_cast<const char*>(&q), sizeof q);
                                            std::uint64_t went = 0;
                                            for (std::size_t i = 0; i != each; ++i)
                                                went += out.broadcast(bytes) ? 1 : 0;
                                            return out.flush() ? went : std::uint64_t(0);
                                        }));
    }
}

void udp_queued()
{
    net::udp_receiver_options ro;
    ro.host = "127.0.0.1";
    net::buffer_options deep;
    deep.capacity = 65536;
    probe p;
    net::buffered_receiver in(net::udp_receiver<>(ro), deep, raw_handler{&p});
    in.open();
    net::udp_sender_options so;
    so.to = net::endpoint::of("127.0.0.1", in.transport().local_port());
    net::buffered_sender out(net::udp_sender<>(so), deep);
    out.open();
    print("UDP, queued", "raw", measure(p, raw_send(out)));
}

void tcp(const char* name, bool spin)
{
    net::tcp_sender_options so;
    so.host = "127.0.0.1";
    {
        probe p;
        net::tcp_sender<> out(so);
        out.open();
        net::tcp_receiver_options ro;
        ro.port = out.port();
        ro.spin = spin;
        net::tcp_receiver in(ro, raw_handler{&p});
        in.open();
        print(name, "raw", measure(p, raw_send(out)));
    }
    {
        probe p;
        typed_sender<quote, raw_value_codec, net::tcp_sender<>> out{net::tcp_sender<>(so)};
        out.open();
        net::tcp_receiver_options ro;
        ro.port = out.transport().port();
        ro.spin = spin;
        net::tcp_receiver in(ro, typed_probe(&p));
        in.open();
        print(name, "typed", measure(p, typed_send(out)));
    }
}

void websocket()
{
    http::ws_sender_options so;
    so.host = "127.0.0.1";
    {
        probe p;
        http::ws_sender<> out(so);
        out.open();
        http::ws_receiver_options ro;
        ro.url = "ws://127.0.0.1:" + std::to_string(out.port()) + "/feed";
        http::ws_receiver in(ro, raw_handler{&p});
        in.open();
        print("WebSocket", "raw", measure(p, raw_send(out)));
    }
    {
        probe p;
        typed_sender<quote, raw_value_codec, http::ws_sender<>> out{http::ws_sender<>(so)};
        out.open();
        http::ws_receiver_options ro;
        ro.url = "ws://127.0.0.1:" + std::to_string(out.transport().port()) + "/feed";
        http::ws_receiver in(ro, typed_probe(&p));
        in.open();
        print("WebSocket", "typed", measure(p, typed_send(out)));
    }
}

void in_memory()
{
    {
        probe p;
        memory_transport<std::string_view> hub;
        hub.record_limit(0);
        auto in = make_memory_transport_receiver(hub, raw_handler{&p});
        memory_transport_sender<std::string_view> out(hub);
        in.open();
        out.open();
        print("in memory", "raw", measure(p, raw_send(out)));
    }
    {
        probe p;
        memory_transport<std::string_view> hub;
        hub.record_limit(0);
        auto in = make_memory_transport_receiver(hub, typed_probe(&p));
        typed_sender<quote, raw_value_codec, memory_transport_sender<std::string_view>> out{
            memory_transport_sender<std::string_view>(hub)};
        in.open();
        out.open();
        print("in memory", "typed", measure(p, typed_send(out)));
    }
}

// The cost of choosing the listener at run time: the same UDP receiver, a handler called directly against one
// std::function slot, timed on the receiving thread alone
void handler_against_slot()
{
    static constexpr int total = 2000000;
    const auto time = [](auto&& deliver) {
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i != total; ++i)
            deliver();
        return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / total;
    };
    quote q{0, 7, 0, 0.6512, 0.6514};
    const std::string_view bytes(reinterpret_cast<const char*>(&q), sizeof q);
    const peer_address from = peer_address::ipv4(127, 0, 0, 1, 31337);

    std::atomic<std::uint64_t> sum{0};
    const auto direct = [&sum](const std::string_view& m, const peer_address&) noexcept {
        sum.store(sum.load(std::memory_order_relaxed) + m.size(), std::memory_order_relaxed);
    };
    const double direct_ns = time([&] { direct(bytes, from); });

    transport_slot<std::string_view> slot = direct;
    const double function_ns = time([&] { slot(bytes, from); });

    moveable_signal<const std::string_view&, const peer_address&> signal;
    auto c = signal.connect(direct);
    const double signal_ns = time([&] { signal(bytes, from); });

    std::printf("\n  delivering one message, on the receiving thread alone\n");
    std::printf("    a handler given at construction, called directly   %6.1f ns\n", direct_ns);
    std::printf("    one std::function                                  %6.1f ns\n", function_ns);
    std::printf("    one slot on the signal (what connect() adds)       %6.1f ns\n", signal_ns);
}

} // namespace

int main()
{
    std::printf("message transports: one sender, one receiver, a 32-byte quote, loopback, %u cores\n\n", core_count());
    std::printf("  %-22s %-6s %9s %9s %9s   %11s %8s %9s\n", "", "", "p50 us", "p99 us", "p99.9 us", "quotes/s", "MB/s",
                "arrived");
    in_memory();
    by_hand();
    udp("UDP", false);
    udp("UDP, spinning", true);
    udp_batched();
    udp_packed();
    udp_large();
    udp_queued();
    tcp("TCP", false);
    tcp("TCP, spinning", true);
    tcp_large_and_packed();
    websocket();
    handler_against_slot();
    return 0;
}
