//
//  tests_message_transports.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - unit tests for the message transports: UDP, TCP, WebSocket, and a queue around any
//
//  The claims under test: every transport passes core's message_transport kit, as a model and behind the virtual
//  interfaces, with text and with binary messages, and with a queue on either side; a handler given at
//  construction is called directly with messages and with events, and typed values arrive through it; a ping is
//  answered and both sides then know when the other was last seen and how long the round trip took, a peer that
//  stops answering is reported lost, and a feed that goes silent is too; the short forms open, send and receive;
//  an address converts to core's and back; each full-queue policy keeps what it says it keeps; many messages
//  packed into one datagram or one write come out as they went in, a pack goes when it is full, when it is flushed
//  or when it has waited long enough, and what is not a pack is counted; a queue is full at its limit in bytes as
//  at its limit in messages; the one sender and receiver type passes the kit for every carrier, buffered or not,
//  packed or not; lanes side by side carry every message once, keep each key in order when given a key, and in
//  strict mode hand them on in exactly the order they were sent; and every end
//  moves, while open, and cleans up whichever order things are destroyed in.
//
//  Multicast depends on the host: a container without it says so and skips.
//

#include "test_helpers.hpp"

#include "../TSMoveables/concepts/detect.hpp"

#if TS_MOVEABLES_HAS_CONCEPTS && defined(__has_include) && !defined(_WIN32)
#if __has_include(<snicholls/core/concepts/message_transport.hpp>)
#define TS_MOVEABLES_TEST_MESSAGE_TRANSPORTS 1
#endif
#endif

#if defined(TS_MOVEABLES_TEST_MESSAGE_TRANSPORTS)

#include "../TSMoveables/http/ws_messages.hpp"
#include "../TSMoveables/net/buffered_messages.hpp"
#include "../TSMoveables/net/packed_messages.hpp"
#include "../TSMoveables/net/transport.hpp"
#include "../TSMoveables/net/tcp_messages.hpp"
#include "../TSMoveables/net/udp_messages.hpp"

#include <snicholls/core/interfaces/message_transport.hpp>
#include <snicholls/core/interfaces/message_transport_conformance.hpp>
#include <snicholls/core/interfaces/message_transport_reference.hpp>
#include <snicholls/core/interfaces/message_transport_typed.hpp>
#include <snicholls/core/interfaces/value_codec_reference.hpp>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace snicholls;
using namespace std::chrono_literals;

namespace {

const auto nap = [](std::chrono::milliseconds d) { std::this_thread::sleep_for(d); };

// The kit, and what it found if it found anything
template <typename Sender, typename Receiver>
void kit(const char* what, Sender& sender, Receiver& receiver)
{
    const std::vector<std::string> failures = check_message_transport(sender, receiver, 10000ms, nap);
    for (const std::string& f : failures)
        std::cout << "FAIL  " << what << ": " << f << std::endl;        // flushed: the assert below stops the run
    assert(failures.empty());
}

template <typename Pred>
bool soon(Pred pred, std::chrono::milliseconds limit = 10000ms)
{
    const auto until = std::chrono::steady_clock::now() + limit;
    while (!pred()) {
        if (std::chrono::steady_clock::now() > until)
            return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

// What an end was told, kept for the test to read
struct told {
    std::mutex m;
    std::vector<transport_event> events;
    std::size_t count(transport_event_kind kind)
    {
        std::lock_guard<std::mutex> lock(m);
        std::size_t n = 0;
        for (const transport_event& e : events)
            n += e.kind == kind ? 1 : 0;
        return n;
    }
    auto slot()
    {
        return [this](const transport_event& e) {
            std::lock_guard<std::mutex> lock(m);
            events.push_back(e);
        };
    }
};

net::udp_receiver_options on_loopback()
{
    net::udp_receiver_options o;
    o.host = "127.0.0.1";
    return o;
}

net::udp_sender_options to_port(std::uint16_t port)
{
    net::udp_sender_options o;
    o.to = net::endpoint::of("127.0.0.1", port);
    return o;
}

void test_addresses_convert_both_ways()
{
    const net::endpoint four = net::endpoint::of("10.1.2.3", 31337);
    const peer_address p4 = net::to_peer_address(four);
    assert(p4 == peer_address::ipv4(10, 1, 2, 3, 31337) && p4.to_string() == "10.1.2.3:31337");
    assert(net::to_endpoint(p4) == four);
    assert(net::to_peer_address(net::endpoint::of("239.1.1.7", 1)).multicast());

    const net::endpoint six = net::endpoint::of("fe80::1", 9);
    if (six.valid()) {
        const peer_address p6 = net::to_peer_address(six);
        assert(p6.kind() == peer_address_kind::ipv6 && p6.port() == 9);
        assert(net::to_endpoint(p6) == six);
    }
    assert(!net::to_peer_address(net::endpoint()).valid());
    assert(!net::to_endpoint(peer_address::local(7)).valid() && !net::to_endpoint(peer_address()).valid());
    pass("addresses_convert_both_ways");
}

void test_udp_passes_the_kit()
{
    {
        net::udp_receiver<> in(on_loopback());
        assert(in.open());
        net::udp_sender<> out(to_port(in.local_port()));
        assert(out.open());
        kit("udp", out, in);
    }
    {
        // binary messages, a receiver that spins on a named thread, a sender that pings by itself
        net::udp_receiver_options ro = on_loopback();
        ro.spin = true;
        ro.placement = {"udp-test-feed"};
        net::udp_receiver<std::vector<std::uint8_t>> in(ro);
        assert(in.open());
        assert(in.placement().name_applied());
        net::udp_sender_options so = to_port(in.local_port());
        so.heartbeat = 20ms;
        net::udp_sender<std::vector<std::uint8_t>> out(so);
        assert(out.open());
        kit("udp, binary, spinning, heartbeat", out, in);
    }
    {
        // behind the virtual interfaces, chosen at run time
        auto in = any_transport_receiver<std::string_view>::make<net::udp_receiver<>>(on_loopback());
        assert(in.open());
        const std::uint16_t port =
            static_cast<transport_receiver_adapter<net::udp_receiver<>, std::string_view>&>(in.get())
                .implementation()
                .local_port();
        auto out = any_transport_sender<std::string_view>::make<net::udp_sender<>>(to_port(port));
        assert(out.open());
        kit("udp behind the interfaces", out, in);
    }
    pass("udp_passes_the_kit");
}

void test_udp_multicast_passes_the_kit()
{
    net::udp_receiver_options ro;
    ro.group = "239.255.71.21";
    ro.interface_name = "127.0.0.1";
    net::udp_receiver<> in(ro);
    if (!in.open()) {
        std::cout << "SKIP  udp_multicast_passes_the_kit (cannot join a group on loopback here: " << in.error() << ")\n";
        return;
    }
    net::udp_sender_options so;
    so.to = net::endpoint::of("239.255.71.21", in.local_port());
    so.interface_name = "127.0.0.1";
    so.ttl = 0;
    net::udp_sender<> out(so);
    assert(out.open());

    std::atomic<int> heard{0};
    auto probe = in.connect([&](const std::string_view&, const peer_address&) { heard.fetch_add(1); });
    const bool delivers = soon([&] { out.broadcast("probe"); return heard.load() != 0; }, 2000ms);
    probe.disconnect();
    std::this_thread::sleep_for(50ms);                  // let the probes still on their way arrive
    if (!delivers) {
        std::cout << "SKIP  udp_multicast_passes_the_kit (this host does not loop multicast back on loopback)\n";
        return;
    }
    assert(out.destination().multicast());
    kit("udp multicast", out, in);
    pass("udp_multicast_passes_the_kit");
}

void test_tcp_passes_the_kit()
{
    {
        net::tcp_sender_options so;
        so.host = "127.0.0.1";
        net::tcp_sender<> out(so);
        assert(out.open() && out.port() != 0);
        net::tcp_receiver_options ro;
        ro.port = out.port();
        net::tcp_receiver<> in(ro);
        assert(in.open() && in.connected());
        kit("tcp", out, in);
    }
    {
        // binary, pinging by itself, and the name resolved as IPv4 only
        net::tcp_sender_options so;
        so.host = "127.0.0.1";
        so.heartbeat = 20ms;
        net::tcp_sender<std::vector<std::byte>> out(so);
        assert(out.open());
        net::tcp_receiver_options ro;
        ro.host = "localhost";
        ro.version = net::ip_version::v4;
        ro.port = out.port();
        net::tcp_receiver<std::vector<std::byte>> in(ro);
        assert(in.open());
        kit("tcp, binary, heartbeat, IPv4 only", out, in);
    }
    {
        net::tcp_receiver_options nowhere;
        nowhere.port = 1;                                         // nobody listens there
        nowhere.connect_timeout = 500ms;
        net::tcp_receiver<> in(nowhere);
        assert(!in.open() && !in.error().empty());
        assert(in.statistics().connections == 0 && in.peers().empty());
    }
    pass("tcp_passes_the_kit");
}

void test_websocket_passes_the_kit()
{
    http::ws_sender_options so;
    so.host = "127.0.0.1";
    http::ws_sender<> out(so);
    assert(out.open() && out.port() != 0);
    http::ws_receiver_options ro;
    ro.url = "ws://127.0.0.1:" + std::to_string(out.port()) + "/feed";
    http::ws_receiver<> in(ro);
    assert(in.open());
    kit("websocket", out, in);

    http::ws_receiver_options bad;
    bad.url = "http://127.0.0.1/feed";
    http::ws_receiver<> not_ws(bad);
    assert(!not_ws.open() && !not_ws.error().empty());
    pass("websocket_passes_the_kit");
}

void test_buffered_transports_pass_the_kit()
{
    {
        net::buffered_receiver in{net::udp_receiver<>(on_loopback())};
        assert(in.open());
        net::buffered_sender out{net::udp_sender<>(to_port(in.transport().local_port()))};
        assert(out.open());
        kit("buffered udp", out, in);
    }
    {
        net::buffer_options spinning;
        spinning.spin = true;
        spinning.when_full = net::buffer_policy::drop_oldest;
        net::tcp_sender_options so;
        so.host = "127.0.0.1";
        net::buffered_sender out(net::tcp_sender<>(so), spinning);
        assert(out.open());
        net::tcp_receiver_options ro;
        ro.port = out.transport().port();
        net::buffered_receiver in(net::tcp_receiver<>(ro), spinning);
        assert(in.open());
        kit("buffered tcp, spinning", out, in);
    }
    {
        memory_transport<std::string_view> hub;
        net::buffered_sender out{memory_transport_sender<std::string_view>(hub)};
        net::buffered_receiver in{memory_transport_receiver<std::string_view>(hub)};
        assert(in.open() && out.open());
        kit("buffered in-memory", out, in);
    }
    pass("buffered_transports_pass_the_kit");
}

struct quote {
    std::uint64_t sequence;
    std::uint32_t instrument;
    double bid;
    double ask;
};

void test_direct_handler_takes_messages_events_and_typed_values()
{
    // One handler, given at construction and called directly: messages to one lambda, events to the other
    std::atomic<int> messages{0};
    std::atomic<int> opened{0};
    std::atomic<int> closed{0};
    {
        net::udp_receiver in(on_loopback(), overloaded{[&](const std::string_view& m, const peer_address& from) {
                                                           assert(m == "direct" && from.valid());
                                                           messages.fetch_add(1);
                                                       },
                                                       [&](const transport_event& e) {
                                                           opened.fetch_add(e.kind == transport_event_kind::opened);
                                                           closed.fetch_add(e.kind == transport_event_kind::closed);
                                                       }});
        assert(in.open());
        net::udp_sender<> out(to_port(in.local_port()));
        assert(out.open());
        assert(soon([&] { out.broadcast("direct"); return messages.load() != 0; }));
    }
    assert(opened.load() == 1 && closed.load() == 1);

    // Typed: a quote in, the same quote out, decoded once and handed over with no erasure, over TCP
    std::atomic<std::uint64_t> sum{0};
    std::atomic<int> quotes{0};
    net::tcp_sender_options so;
    so.host = "127.0.0.1";
    typed_sender<quote, raw_value_codec, net::tcp_sender<>> out{net::tcp_sender<>(so)};
    assert(out.open());
    net::tcp_receiver_options ro;
    ro.port = out.transport().port();
    net::tcp_receiver in(ro, make_typed_handler<quote>(raw_value_codec{}, [&](const quote& q, const peer_address&) {
                             sum.fetch_add(q.sequence);
                             quotes.fetch_add(1);
                         }));
    assert(in.open());
    assert(soon([&] { return out.statistics().connections == 1; }));
    for (std::uint64_t i = 1; i <= 100; ++i)
        assert(out.broadcast(quote{i, 7, 0.6512, 0.6514}));
    assert(out.transport().broadcast("not a quote"));             // counted, and the function is not called
    assert(soon([&] { return quotes.load() == 100 && in.handler().undecoded() == 1; }));
    assert(sum.load() == 5050);

    // and typed slots, on a receiver chosen at run time
    std::atomic<int> slotted{0};                                  // before the receiver: its thread calls the slot until it closes
    typed_receiver<quote, raw_value_codec, net::udp_receiver<>> typed{net::udp_receiver<>(on_loopback())};
    auto slot = typed.connect([&](const quote& q, const peer_address&) { slotted.fetch_add(q.instrument == 7); });
    assert(typed.open());
    typed_sender<quote, raw_value_codec, net::udp_sender<>> udp{net::udp_sender<>(to_port(typed.transport().local_port()))};
    assert(udp.open());
    assert(soon([&] { udp.broadcast(quote{1, 7, 1, 2}); return slotted.load() != 0; }));
    pass("direct_handler_takes_messages_events_and_typed_values");
}

void test_heartbeats_say_who_is_there_and_who_has_gone()
{
    // UDP has no connections: a ping is how each side learns of the other
    {
        told sender_told;
        told receiver_told;
        net::udp_receiver<> in(on_loopback());
        auto r = in.connect_events(receiver_told.slot());
        assert(in.open());
        net::udp_sender<> out(to_port(in.local_port()));
        auto s = out.connect_events(sender_told.slot());
        assert(out.open());
        assert(out.peers().size() == 1 && out.statistics().connections == 1);      // the destination, nobody known
        assert(out.ping());
        assert(soon([&] { return out.peers().size() == 2; }));
        const transport_peer subscriber = out.peers()[1];
        assert(subscriber.address.port() == in.local_port() && subscriber.round_trip.count() > 0);
        assert(subscriber.round_trip < 5s);
        assert(sender_told.count(transport_event_kind::peer_joined) == 1 && sender_told.count(transport_event_kind::pong) == 1);
        assert(soon([&] { return receiver_told.count(transport_event_kind::ping) == 1; }));
        assert(in.peers().size() == 1 && in.peers()[0].address.port() == out.local_port());
        assert(in.statistics().messages == 0 && out.statistics().messages == 0);   // a heartbeat is not a message
        assert(in.statistics().pings == 1 && in.statistics().pongs == 1 && out.statistics().pongs == 1);
    }
    // a listener that does not answer is not learned of; a sender that pings by itself reports who stops answering
    {
        told sender_told;
        net::udp_receiver_options quiet = on_loopback();
        quiet.answer_pings = false;
        net::udp_receiver<> hidden(quiet);
        assert(hidden.open());
        net::udp_sender_options so = to_port(hidden.local_port());
        so.heartbeat = 10ms;
        so.lost_after = 60ms;
        net::udp_sender<> out(so);
        auto s = out.connect_events(sender_told.slot());
        assert(out.open());
        assert(soon([&] { return hidden.statistics().pings >= 3; }));
        assert(out.peers().size() == 1 && hidden.statistics().pongs == 0);

        // one that answers, then goes away
        auto answering = std::make_unique<net::udp_receiver<>>(on_loopback());
        assert(answering->open());
        net::udp_sender_options so2 = to_port(answering->local_port());
        so2.heartbeat = 10ms;
        so2.lost_after = 60ms;
        told told2;
        net::udp_sender<> out2(so2);
        auto s2 = out2.connect_events(told2.slot());
        assert(out2.open());
        assert(soon([&] { return out2.peers().size() == 2; }));
        answering.reset();
        assert(soon([&] { return told2.count(transport_event_kind::lost) == 1; }));
        assert(out2.peers().size() == 1);
    }
    // a feed that goes silent is reported, once, and heard again when it comes back
    {
        told receiver_told;
        net::udp_receiver_options ro = on_loopback();
        ro.silent_after = 60ms;
        ro.wake = 10ms;
        net::udp_receiver<> in(ro);
        auto r = in.connect_events(receiver_told.slot());
        assert(in.open());
        net::udp_sender<> out(to_port(in.local_port()));
        assert(out.open());
        assert(out.broadcast("tick"));
        assert(soon([&] { return receiver_told.count(transport_event_kind::lost) == 1; }));
        std::this_thread::sleep_for(100ms);
        assert(receiver_told.count(transport_event_kind::lost) == 1);
        assert(in.statistics().seconds_since_heard() > 0.05);
    }
    // TCP: a subscriber that stops answering is closed and reported lost, and it is told its publisher has gone
    {
        told sender_told;
        told receiver_told;
        net::tcp_sender_options so;
        so.host = "127.0.0.1";
        so.heartbeat = 10ms;
        so.lost_after = 60ms;
        net::tcp_sender<> out(so);
        auto s = out.connect_events(sender_told.slot());
        assert(out.open());
        net::tcp_receiver_options ro;
        ro.port = out.port();
        ro.answer_pings = false;
        net::tcp_receiver<> in(ro);
        auto r = in.connect_events(receiver_told.slot());
        assert(in.open());
        assert(soon([&] { return sender_told.count(transport_event_kind::lost) == 1; }));
        assert(soon([&] { return receiver_told.count(transport_event_kind::lost) == 1 && !in.connected(); }));
        assert(soon([&] { return out.statistics().connections == 0; }));
        assert(sender_told.count(transport_event_kind::peer_joined) == 1 && sender_told.count(transport_event_kind::peer_left) == 0);
        assert(receiver_told.count(transport_event_kind::ping) >= 1);
    }
    // and one that answers stays, with its round trip, and leaves in good order when it closes
    {
        told sender_told;
        net::tcp_sender_options so;
        so.host = "127.0.0.1";
        so.heartbeat = 10ms;
        net::tcp_sender<> out(so);
        auto s = out.connect_events(sender_told.slot());
        assert(out.open());
        net::tcp_receiver_options ro;
        ro.port = out.port();
        auto in = std::make_unique<net::tcp_receiver<>>(ro);
        assert(in->open());
        assert(soon([&] { return out.peers().size() == 1 && out.peers()[0].round_trip.count() > 0; }));
        std::this_thread::sleep_for(100ms);
        assert(out.statistics().connections == 1 && sender_told.count(transport_event_kind::lost) == 0);
        in.reset();
        assert(soon([&] { return sender_told.count(transport_event_kind::peer_left) == 1; }));
    }
    pass("heartbeats_say_who_is_there_and_who_has_gone");
}

void test_a_few_lines_open_send_and_receive()
{
    {
        std::atomic<int> n{0};
        net::udp_receiver_options where = net::udp_listen_options("127.0.0.1:0");
        assert(where.group.empty() && net::udp_listen_options("239.1.1.7:31337").group == "239.1.1.7");
        assert(net::udp_listen_options("239.1.1.7:31337").port == 31337);
        net::udp_receiver in(where, [&](std::string_view m, const peer_address&) { n.fetch_add(m == "hello"); });
        assert(in.open());
        auto out = net::udp_publish("127.0.0.1:" + std::to_string(in.local_port()));
        assert(out.error().empty());
        assert(soon([&] { out.broadcast("hello"); return n.load() != 0; }));

        auto bad = net::udp_publish("not an address");
        assert(!bad.error().empty() && !bad.broadcast("x"));
    }
    {
        std::atomic<int> n{0};
        auto out = net::tcp_publish("127.0.0.1:0");
        assert(out.error().empty() && out.port() != 0);
        auto in = net::tcp_subscribe("127.0.0.1:" + std::to_string(out.port()),
                                     [&](std::string_view m, const peer_address&) { n.fetch_add(m == "hello"); });
        assert(in.error().empty());
        assert(soon([&] { out.broadcast("hello"); return n.load() != 0; }));
    }
    {
        std::atomic<int> n{0};
        auto out = http::ws_publish("127.0.0.1:0", "/quotes");
        assert(out.error().empty() && out.port() != 0);
        auto in = http::ws_subscribe("ws://127.0.0.1:" + std::to_string(out.port()) + "/quotes",
                                     [&](std::string_view m, const peer_address&) { n.fetch_add(m == "hello"); });
        assert(in.error().empty());
        assert(soon([&] { out.broadcast("hello"); return n.load() != 0; }));
    }
    pass("a_few_lines_open_send_and_receive");
}

void test_each_full_queue_policy_keeps_what_it_says()
{
    for (const net::buffer_policy policy :
         {net::buffer_policy::refuse, net::buffer_policy::drop_oldest, net::buffer_policy::keep_latest}) {
        memory_transport<std::string_view> hub;
        memory_transport_sender<std::string_view> out(hub);
        net::buffer_options o;
        o.capacity = 8;
        o.when_full = policy;
        o.key = [](std::span<const std::byte> m) { return std::uint64_t(std::to_integer<unsigned char>(m[0])); };
        std::atomic<bool> hold{true};
        std::mutex m;
        std::vector<std::string> got;
        net::buffered_receiver in(memory_transport_receiver<std::string_view>(hub), o,
                                  [&](std::string_view s, const peer_address&) {
                                      while (hold.load())
                                          std::this_thread::sleep_for(1ms);
                                      std::lock_guard<std::mutex> lock(m);
                                      got.emplace_back(s);
                                  });
        assert(in.open() && out.open());
        assert(out.broadcast("X first"));               // the consumer takes this one and is held in the handler
        assert(soon([&] { return in.buffered().depth == 0; }));
        for (int i = 0; i != 100; ++i)                  // four instruments, twenty-five quotes each
            out.broadcast(std::string(1, char('A' + i % 4)) + " " + std::to_string(i));
        const net::buffer_statistics full = in.buffered();
        hold.store(false);
        in.close();                                     // delivers what is queued, then stops
        const net::buffer_statistics b = in.buffered();
        assert(b.depth == 0 && b.capacity == 8);
        std::lock_guard<std::mutex> lock(m);
        if (policy == net::buffer_policy::refuse) {
            assert(full.high_water == 8 && b.refused == 92 && b.delivered == 9);
            assert(got[1] == "A 0" && got.back() == "D 7");             // the first eight, and nothing after
            assert(in.statistics().dropped == 92);
        } else if (policy == net::buffer_policy::drop_oldest) {
            assert(b.dropped_oldest == 92 && b.delivered == 9);
            assert(got[1] == "A 92" && got.back() == "D 99");           // the last eight
        } else {
            assert(full.high_water <= 4 && b.conflated == 96 && b.delivered == 5);
            assert(got.size() == 5 && got[1] == "A 96" && got[2] == "B 97" && got[3] == "C 98" && got[4] == "D 99");
            assert(in.statistics().dropped == 0);                       // the newest of each instrument, in line
        }
    }
    {
        // a sender refuses when its queue is full, and the caller is told
        memory_transport<std::string_view> hub;
        net::buffer_options o;
        o.capacity = 4;
        net::buffered_sender out(memory_transport_sender<std::string_view>(hub), o);
        std::atomic<bool> hold{true};
        std::atomic<int> got{0};
        auto in = make_memory_transport_receiver(hub, [&](const std::string_view&, const peer_address&) {
            while (hold.load())
                std::this_thread::sleep_for(1ms);
            got.fetch_add(1);
        });
        assert(in.open() && out.open());
        int taken = 0;
        int refused = 0;
        for (int i = 0; i != 50; ++i)
            (out.broadcast("order") ? taken : refused)++;
        assert(refused != 0 && taken >= 4 && out.buffered().refused == std::uint64_t(refused));
        hold.store(false);
        out.close();                                    // sends what it took
        assert(got.load() == taken);
    }
    {
        net::buffer_options o;
        o.when_full = net::buffer_policy::keep_latest;  // and no key
        memory_transport<std::string_view> hub;
        net::buffered_receiver in(memory_transport_receiver<std::string_view>(hub), o);
        assert(!in.open() && !in.error().empty());
    }
    pass("each_full_queue_policy_keeps_what_it_says");
}

void test_packed_messages_come_out_as_they_went_in()
{
    {
        // as a transport, with a pack going after a millisecond at the latest: the kit
        net::packed_receiver in{net::udp_receiver<>(on_loopback())};
        assert(in.open());
        net::packed_options soon_enough;
        soon_enough.linger = 1000us;
        net::packed_sender out(net::udp_sender<>(to_port(in.transport().local_port())), soon_enough);
        assert(out.open());
        kit("packed udp", out, in);
    }
    {
        // packed by hand: a tick of forty quotes is one datagram, and forty calls of the handler
        std::mutex m;
        std::vector<std::string> got;
        net::udp_receiver in(on_loopback(), net::unpacked([&](std::string_view one, const peer_address& from) {
                                 assert(from.valid());
                                 std::lock_guard<std::mutex> lock(m);
                                 got.emplace_back(one);
                             }));
        assert(in.open());
        net::packed_sender out{net::udp_sender<>(to_port(in.local_port()))};
        assert(out.open());
        for (int i = 0; i != 40; ++i)
            assert(out.broadcast("quote " + std::to_string(i)));
        assert(out.broadcast(""));                               // an empty message is a message, packed too
        assert(out.packs() == 0 && in.statistics().messages == 0);       // nothing has gone yet
        assert(out.flush() && out.packs() == 1);
        assert(out.flush() && out.packs() == 1);                 // nothing packed: nothing sent
        assert(soon([&] { std::lock_guard<std::mutex> lock(m); return got.size() == 41; }));
        {
            std::lock_guard<std::mutex> lock(m);
            for (int i = 0; i != 40; ++i)
                assert(got[std::size_t(i)] == "quote " + std::to_string(i));
            assert(got[40].empty());
        }
        assert(out.statistics().messages == 41 && out.transport().statistics().messages == 1);
        assert(in.statistics().messages == 1);                   // the transport saw one datagram

        // a pack goes by itself when the next message would not fit: 100 messages of 100 bytes, 14 to a datagram
        const std::string hundred(100, 'x');
        for (int i = 0; i != 100; ++i)
            assert(out.broadcast(hundred));
        assert(out.packs() == 1 + 7);                            // seven full ones gone, two messages still packed
        assert(out.flush() && out.packs() == 1 + 8);
        assert(soon([&] { std::lock_guard<std::mutex> lock(m); return got.size() == 141; }));

        assert(!out.broadcast(std::string(70000, 'x')));         // longer than a packed message may be
        // what arrives and is not a pack is counted, and the handler is not called
        assert(out.transport().broadcast("not a pack at all"));
        assert(soon([&] { return in.handler().malformed() == 1; }));
        std::lock_guard<std::mutex> lock(m);
        assert(got.size() == 141);
    }
    {
        // over TCP a pack is as large as you like: two thousand quotes in one write
        std::atomic<int> n{0};
        net::tcp_sender_options so;
        so.host = "127.0.0.1";
        net::packed_options large;
        large.largest = 60000;
        net::packed_sender out(net::tcp_sender<>(so), large);
        assert(out.open());
        net::tcp_receiver_options ro;
        ro.port = out.transport().port();
        net::packed_receiver in(net::tcp_receiver<>(ro), [&](std::string_view one, const peer_address&) {
            n.fetch_add(one.size() == 26);
        });
        assert(in.open());
        assert(soon([&] { return out.statistics().connections == 1; }));
        for (int i = 0; i != 2000; ++i)
            assert(out.broadcast("abcdefghijklmnopqrstuvwxyz"));
        assert(out.flush());
        assert(soon([&] { return n.load() == 2000; }));
        assert(out.packs() == 1 && in.statistics().messages == 2000 && in.malformed() == 0);
        assert(out.send("to one subscriber only!...", out.peers()[0].address));      // at once, a pack of one
        assert(soon([&] { return n.load() == 2001; }));
    }
    pass("packed_messages_come_out_as_they_went_in");
}

// A port nobody else in this run uses: lanes take consecutive ports from an address
std::uint16_t next_port(std::uint16_t count)
{
    static std::atomic<std::uint16_t> next{21100};      // below the range a system gives outgoing connections
    return next.fetch_add(static_cast<std::uint16_t>(count + 4));
}

void test_a_queue_is_full_at_its_limit_in_bytes()
{
    memory_transport<std::string_view> hub;
    memory_transport_sender<std::string_view> out(hub);
    net::buffer_options o;
    o.capacity = 1024;                                   // room for a thousand messages
    o.max_bytes = 10000;                                 // and for ten thousand bytes: that is what it reaches first
    std::atomic<bool> hold{true};
    std::atomic<int> handled{0};
    net::buffered_receiver in(memory_transport_receiver<std::string_view>(hub), o,
                              [&](std::string_view, const peer_address&) {
                                  while (hold.load())
                                      std::this_thread::sleep_for(1ms);
                                  handled.fetch_add(1);
                              });
    assert(in.open() && out.open());
    const std::string kilobyte(1000, 'x');
    assert(out.broadcast(kilobyte));                     // in the handler's hands
    assert(soon([&] { return in.buffered().depth == 0; }));
    for (int i = 0; i != 50; ++i)
        out.broadcast(kilobyte);
    const net::buffer_statistics full = in.buffered();
    assert(full.capacity == 1024 && full.capacity_bytes == 10000);
    assert(full.depth == 10 && full.depth_bytes == 10000 && full.refused == 40);
    assert(in.statistics().queued == 10 && in.statistics().queued_bytes == 10000);
    hold.store(false);
    in.close();
    assert(handled.load() == 11 && in.buffered().depth_bytes == 0);

    // dropping the oldest makes room by bytes too: one large message pushes out several small ones
    net::buffer_options d;
    d.capacity = 1024;
    d.max_bytes = 10000;
    d.when_full = net::buffer_policy::drop_oldest;
    net::buffered_sender queued(memory_transport_sender<std::string_view>(hub), d);
    std::atomic<bool> hold2{true};
    std::mutex m;
    std::vector<std::size_t> sizes;
    auto slow = make_memory_transport_receiver(hub, [&](const std::string_view& s, const peer_address&) {
        while (hold2.load())
            std::this_thread::sleep_for(1ms);
        std::lock_guard<std::mutex> lock(m);
        sizes.push_back(s.size());
    });
    assert(slow.open() && queued.open());
    assert(queued.broadcast("first"));
    assert(soon([&] { return queued.buffered().depth == 0; }));
    for (int i = 0; i != 10; ++i)
        assert(queued.broadcast(kilobyte));
    assert(queued.broadcast(std::string(4500, 'y')));    // needs the room of five of them
    assert(queued.buffered().dropped_oldest == 5 && queued.buffered().depth_bytes == 9500);
    assert(!queued.broadcast(std::string(20000, 'z')));  // longer than the whole queue may hold
    hold2.store(false);
    queued.close();
    std::lock_guard<std::mutex> lock(m);
    assert(sizes.size() == 7 && sizes.back() == 4500);
    pass("a_queue_is_full_at_its_limit_in_bytes");
}

void test_one_type_for_every_carrier()
{
    {
        net::transport_options o;
        o.address = "127.0.0.1:" + std::to_string(next_port(1));
        net::sender<net::tcp> out(o);
        net::receiver<net::tcp> in(o);
        assert(out.open() && in.open());
        assert(out.lanes() == 1 && out.statistics().lanes == 1);
        kit("sender<tcp>", out, in);
    }
    {
        net::transport_options o;
        o.address = "127.0.0.1:" + std::to_string(next_port(1));
        net::receiver<net::udp> in(o);
        net::sender<net::udp> out(o);
        assert(in.open() && out.open());
        kit("sender<udp>", out, in);
    }
    {
        net::transport_options o;
        o.address = "127.0.0.1:" + std::to_string(next_port(1));
        net::sender<net::websocket> out(o);
        net::receiver<net::websocket> in(o);
        assert(out.open() && in.open());
        kit("sender<websocket>", out, in);
    }
    {
        memory_transport<std::string_view> hub;
        net::transport_options o;
        net::sender<net::memory> out(o, hub);
        net::receiver<net::memory> in(o, no_transport_handler{}, hub);
        assert(in.open() && out.open());
        kit("sender<memory>", out, in);
    }
    {
        // a queue on both ends, limited in messages and in bytes: chosen in the type, sized in the options
        net::transport_options o;
        o.address = "127.0.0.1:" + std::to_string(next_port(1));
        o.buffer.max_events = 1024;
        o.buffer.max_bytes = 1 << 20;
        net::sender<net::tcp, net::buffered> out(o);
        net::receiver<net::tcp, net::buffered> in(o);
        assert(out.open() && in.open());
        assert(out.buffered().capacity == 1024 && out.buffered().capacity_bytes == (1u << 20));
        assert(in.buffered().capacity == 1024);
        kit("sender<tcp, buffered>", out, in);
    }
    {
        // queued and packed, over UDP
        net::transport_options o;
        o.address = "127.0.0.1:" + std::to_string(next_port(1));
        o.linger = 500us;
        net::receiver<net::udp, net::buffered, net::packed_together> in(o);
        net::sender<net::udp, net::buffered, net::packed_together> out(o);
        assert(in.open() && out.open());
        kit("sender<udp, buffered, packed_together>", out, in);
    }
    {
        // packed, flushed by hand, with the handler's type worked out
        net::transport_options o;
        o.address = "127.0.0.1:" + std::to_string(next_port(1));
        std::atomic<int> n{0};
        auto in = net::make_receiver<net::udp, net::unbuffered, net::packed_together>(
            o, [&](std::string_view m, const peer_address&) { n.fetch_add(m == "quote"); });
        net::sender<net::udp, net::unbuffered, net::packed_together> out(o);
        assert(in.open() && out.open());
        for (int i = 0; i != 40; ++i)
            assert(out.broadcast("quote"));
        assert(n.load() == 0 && out.flush());
        assert(soon([&] { return n.load() == 40; }));
        assert(out.transport().packs() == 1);
    }
    static_assert(buffered_transport_end<net::sender<net::tcp, net::buffered>>);
    static_assert(!buffered_transport_end<net::sender<net::tcp>>);
    assert(net::default_lanes() >= 1 && net::default_lanes() <= core_count());
    pass("one_type_for_every_carrier");
}

void test_lanes_side_by_side()
{
    static constexpr std::size_t lanes = 4;
    const auto connected = [](auto& out) {
        return soon([&] {
            for (std::size_t i = 0; i != lanes; ++i)
                if (out.lane(i).statistics().connections != 1)
                    return false;
            return true;
        });
    };
    {
        // in turn: every message arrives once, by whichever lane, from four sending threads at once
        net::transport_options o;
        o.address = "127.0.0.1:" + std::to_string(next_port(lanes));
        o.lanes = lanes;
        net::sender<net::tcp> out(o);
        std::mutex m;
        std::vector<char> seen(40000, 0);
        std::atomic<int> repeats{0};
        auto in = net::make_receiver<net::tcp>(o, [&](std::string_view s, const peer_address&) {
            std::uint32_t v = 0;
            std::memcpy(&v, s.data(), sizeof v);
            std::lock_guard<std::mutex> lock(m);                 // the handler runs on every lane's thread
            if (seen[v]++ != 0)
                repeats.fetch_add(1);
        });
        assert(out.open() && in.open() && connected(out));
        assert(out.lanes() == lanes && out.statistics().lanes == lanes && in.statistics().lanes == lanes);
        std::vector<std::thread> senders;
        for (std::uint32_t t = 0; t != 4; ++t)
            senders.emplace_back([&, t] {
                for (std::uint32_t i = t; i < 40000; i += 4)
                    while (!out.broadcast(std::string_view(reinterpret_cast<const char*>(&i), sizeof i)))
                        std::this_thread::yield();
            });
        for (auto& t : senders)
            t.join();
        assert(soon([&] { return in.statistics().messages == 40000; }));
        std::lock_guard<std::mutex> lock(m);
        for (const char once : seen)
            assert(once == 1);
        assert(repeats.load() == 0 && out.statistics().messages == 40000 && out.statistics().connections == 1);
        for (std::size_t i = 0; i != lanes; ++i)
            assert(out.lane(i).statistics().messages != 0);      // every lane carried its share
    }
    {
        // by key: a key's messages always take the same lane, so each key stays in order
        net::transport_options o;
        o.address = "127.0.0.1:" + std::to_string(next_port(lanes));
        o.lanes = lanes;
        o.key = [](std::span<const std::byte> b) { return std::uint64_t(std::to_integer<unsigned char>(b[0])); };
        net::sender<net::tcp> out(o);
        std::mutex m;
        std::vector<std::uint32_t> last(8, 0);
        bool in_order = true;
        std::size_t n = 0;
        auto in = net::make_receiver<net::tcp>(o, [&](std::string_view s, const peer_address&) {
            std::uint32_t v = 0;
            std::memcpy(&v, s.data() + 1, sizeof v);
            std::lock_guard<std::mutex> lock(m);
            const auto key = static_cast<std::size_t>(s[0]);
            in_order = in_order && v == last[key] + 1;
            last[key] = v;
            ++n;
        });
        assert(out.open() && in.open() && connected(out));
        for (std::uint32_t i = 1; i <= 5000; ++i)
            for (char key = 0; key != 8; ++key) {
                char bytes[5];
                bytes[0] = key;
                std::memcpy(bytes + 1, &i, sizeof i);
                while (!out.broadcast(std::string_view(bytes, sizeof bytes)))
                    std::this_thread::yield();
            }
        assert(soon([&] { std::lock_guard<std::mutex> lock(m); return n == 40000; }));
        std::lock_guard<std::mutex> lock(m);
        assert(in_order);
    }
    {
        // strict: exactly the order sent, whichever lanes; the numbers are not counted as the caller's bytes
        net::transport_options o;
        o.address = "127.0.0.1:" + std::to_string(next_port(lanes));
        o.lanes = lanes;
        o.strict = true;
        net::sender<net::tcp> out(o);
        std::vector<std::uint64_t> got;                          // no lock: strict delivers one at a time
        std::atomic<std::size_t> count{0};
        auto in = net::make_receiver<net::tcp>(o, [&](std::string_view s, const peer_address&) {
            std::uint64_t v = 0;
            std::memcpy(&v, s.data(), sizeof v);
            got.push_back(v);
            count.store(got.size(), std::memory_order_release);
        });
        got.reserve(20000);
        assert(out.open() && in.open() && connected(out));
        for (std::uint64_t i = 0; i != 20000; ++i)
            while (!out.broadcast(std::string_view(reinterpret_cast<const char*>(&i), sizeof i)))
                std::this_thread::yield();
        assert(soon([&] { return count.load(std::memory_order_acquire) == 20000; }));
        for (std::uint64_t i = 0; i != 20000; ++i)
            assert(got[i] == i);
        assert(out.statistics().bytes == 20000 * 8 && in.statistics().bytes == 20000 * 8 && in.transport().gaps() == 0);
        assert(!out.send("to one", out.peers()[0].address));     // outside the order: refused in strict mode
    }
    {
        // strict over a carrier that loses: the receiver waits for so many, then goes on and counts the gap
        memory_transport<std::string_view> hub;
        std::vector<memory_transport_sender<std::string_view>> one;
        one.emplace_back(hub);
        net::lanes_options strict;
        strict.strict = true;
        strict.window = 8;
        net::lanes_sender out(std::move(one), strict);
        std::vector<memory_transport_receiver<std::string_view>> other;
        other.emplace_back(hub);
        std::vector<std::string> got;
        net::lanes_receiver in(std::move(other), strict, [&](std::string_view s, const peer_address&) { got.emplace_back(s); });
        assert(in.open() && out.open());
        assert(out.broadcast("0") && out.broadcast("1"));
        hub.drop_every(1);
        assert(out.broadcast("2 is lost"));
        hub.drop_every(0);
        for (int i = 3; i != 12; ++i)
            assert(out.broadcast(std::to_string(i)));
        assert(got.size() == 2 + 9 && got[2] == "3" && got.back() == "11" && in.gaps() == 1);
        assert(in.statistics().dropped == 1);
    }
    {
        // a lane that cannot open closes the ones that did
        net::transport_options o;
        o.address = "127.0.0.1:" + std::to_string(next_port(lanes));
        o.lanes = lanes;
        net::receiver<net::tcp> nobody(o);                       // nobody is listening on those ports
        assert(!nobody.open() && nobody.error().rfind("lane 0", 0) == 0);
    }
    pass("lanes_side_by_side");
}

// A class that holds transports and has no special members of its own
struct desk {
    net::udp_sender<> quotes;
    net::tcp_sender<> fills;
    net::buffered_receiver<net::udp_receiver<>> feed;
};

void test_every_end_moves_and_cleans_up()
{
    static_assert(std::is_nothrow_move_constructible_v<net::udp_sender<>> && std::is_nothrow_move_assignable_v<net::udp_sender<>>);
    static_assert(std::is_nothrow_move_constructible_v<net::udp_receiver<>> && std::is_nothrow_move_assignable_v<net::udp_receiver<>>);
    static_assert(std::is_nothrow_move_constructible_v<net::tcp_sender<>> && std::is_nothrow_move_assignable_v<net::tcp_sender<>>);
    static_assert(std::is_nothrow_move_constructible_v<net::tcp_receiver<>> && std::is_nothrow_move_assignable_v<net::tcp_receiver<>>);
    static_assert(std::is_nothrow_move_constructible_v<http::ws_sender<>> && std::is_nothrow_move_assignable_v<http::ws_sender<>>);
    static_assert(std::is_nothrow_move_constructible_v<http::ws_receiver<>> && std::is_nothrow_move_assignable_v<http::ws_receiver<>>);
    static_assert(std::is_nothrow_move_constructible_v<net::buffered_sender<net::udp_sender<>>>);
    static_assert(std::is_nothrow_move_constructible_v<net::buffered_receiver<net::udp_receiver<>>>);
    static_assert(std::is_nothrow_move_constructible_v<net::packed_sender<net::tcp_sender<>>>);
    static_assert(std::is_nothrow_move_constructible_v<net::packed_receiver<net::tcp_receiver<>>>);
    static_assert(std::is_nothrow_move_constructible_v<net::sender<net::tcp, net::buffered, net::packed_together>>);
    static_assert(std::is_nothrow_move_constructible_v<net::receiver<net::udp, net::buffered>>);
    static_assert(std::is_nothrow_move_constructible_v<net::lanes_sender<net::tcp_sender<>>>);
    static_assert(std::is_nothrow_move_constructible_v<desk> && std::is_nothrow_move_assignable_v<desk>);
    static_assert(!std::is_copy_constructible_v<net::udp_sender<>> && !std::is_copy_constructible_v<net::tcp_receiver<>>);

    // Moved while open, with messages still arriving at the new object afterwards
    std::atomic<int> n{0};
    net::udp_receiver<> first(on_loopback());
    auto slot = first.connect([&](const std::string_view&, const peer_address&) { n.fetch_add(1); });
    assert(first.open());
    const std::uint16_t port = first.local_port();
    net::udp_sender<> out(to_port(port));
    assert(out.open());
    assert(soon([&] { out.broadcast("one"); return n.load() != 0; }));

    net::udp_receiver<> second = std::move(first);          // the thread, the socket and the slots go with it
    net::udp_sender<> out2 = std::move(out);
    assert(second.local_port() == port);
    const int had = n.load();
    assert(soon([&] { out2.broadcast("two"); return n.load() > had; }));

    std::vector<net::udp_receiver<>> many;                  // in a container that reallocates
    many.push_back(std::move(second));
    for (int i = 0; i != 8; ++i) {
        many.emplace_back(on_loopback());
        assert(many.back().open());
    }
    const int had2 = n.load();
    assert(soon([&] { out2.broadcast("three"); return n.load() > had2; }));

    // move assignment closes what was there: its thread stops, its socket closes, nothing is left running
    net::udp_receiver<> replaced(on_loopback());
    assert(replaced.open());
    replaced = std::move(many.front());
    const int had3 = n.load();
    assert(soon([&] { out2.broadcast("four"); return n.load() > had3; }));
    many.clear();

    // TCP and WebSocket the same: moved while a subscriber is connected, and it stays connected
    {
        net::tcp_sender_options so;
        so.host = "127.0.0.1";
        net::tcp_sender<> a(so);
        assert(a.open());
        std::atomic<int> got{0};
        auto in = net::tcp_subscribe("127.0.0.1:" + std::to_string(a.port()),
                                     [&](std::string_view, const peer_address&) { got.fetch_add(1); });
        assert(soon([&] { return a.statistics().connections == 1; }));
        net::tcp_sender<> b = std::move(a);
        auto in2 = std::move(in);
        assert(b.broadcast("moved") && soon([&] { return got.load() == 1; }));
        assert(b.statistics().connections == 1 && in2.connected());
    }

    // Destroyed in either order, open or closed, with traffic in flight: nothing hangs and nothing is used after
    for (int round = 0; round != 6; ++round) {
        auto in = std::make_unique<net::tcp_receiver<>>(net::tcp_receiver_options{});
        net::tcp_sender_options so;
        so.host = "127.0.0.1";
        so.heartbeat = 5ms;
        auto pub = std::make_unique<net::tcp_sender<>>(so);
        assert(pub->open());
        net::tcp_receiver_options ro;
        ro.port = pub->port();
        in = std::make_unique<net::tcp_receiver<>>(ro);
        assert(in->open());
        for (int i = 0; i != 50; ++i)
            pub->broadcast("in flight");
        if (round % 2 == 0) {
            pub.reset();
            in.reset();
        } else {
            in.reset();
            pub.reset();
        }
    }
    for (int round = 0; round != 4; ++round) {
        http::ws_sender_options so;
        so.host = "127.0.0.1";
        auto pub = std::make_unique<http::ws_sender<>>(so);
        assert(pub->open());
        http::ws_receiver_options ro;
        ro.url = "ws://127.0.0.1:" + std::to_string(pub->port()) + "/feed";
        auto in = std::make_unique<http::ws_receiver<>>(ro);
        assert(in->open());
        soon([&] { return pub->statistics().connections == 1; }, 2000ms);
        pub->broadcast("in flight");
        if (round % 2 == 0) {
            pub.reset();
            in.reset();
        } else {
            in.reset();
            pub.reset();
        }
    }
    {
        // never opened, and closed twice: both are nothing
        net::udp_sender<> never(to_port(9));
        never.close();
        never.close();
        net::tcp_sender<> unopened{net::tcp_sender_options{}};
        http::ws_receiver<> idle{http::ws_receiver_options{}};
        net::buffered_sender<net::udp_sender<>> wrapped{net::udp_sender<>(to_port(9))};
        assert(!never.broadcast("x") && !never.ping() && never.statistics().connections == 0);
    }
    pass("every_end_moves_and_cleans_up");
}

} // namespace

void run_message_transport_tests()
{
    test_addresses_convert_both_ways();
    test_udp_passes_the_kit();
    test_udp_multicast_passes_the_kit();
    test_tcp_passes_the_kit();
    test_websocket_passes_the_kit();
    test_buffered_transports_pass_the_kit();
    test_direct_handler_takes_messages_events_and_typed_values();
    test_heartbeats_say_who_is_there_and_who_has_gone();
    test_a_few_lines_open_send_and_receive();
    test_each_full_queue_policy_keeps_what_it_says();
    test_packed_messages_come_out_as_they_went_in();
    test_a_queue_is_full_at_its_limit_in_bytes();
    test_one_type_for_every_carrier();
    test_lanes_side_by_side();
    test_every_end_moves_and_cleans_up();
}

#else

void run_message_transport_tests() {}

#endif
