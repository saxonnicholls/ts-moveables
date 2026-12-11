//
//  message_transport_demo.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - a quote feed over every carrier, through one interface.
//
//  A desk publishes quotes; subscribers listen. Whether the quotes leave by UDP multicast, by TCP, by WebSocket or
//  inside the process is a line of configuration, and the code that publishes and the code that listens never
//  learn which. The interface is core's message_transport contract; the carriers are this library's.
//
//    1  a few lines              open, send and receive over UDP
//    2  one interface            the same publisher and the same listener over four carriers, chosen at run time
//    3  no erasure               a handler given at construction: typed quotes and events, called directly
//    4  heartbeats               ping and pong: who is there, when each was last seen, the round trip; who has gone
//    5  opening without waiting  a subscriber opened through nonblocking(), with on_error and finally
//    6  packing                  the forty quotes of a tick in one datagram
//    7  a queue                  a slow listener behind a queue that keeps the latest quote of each instrument
//    8  where it runs            a receiving thread with a name, a core and a priority
//    9  watching it              connections, quotes a second, megabytes a second, last seen
//   10  one type, lanes, freshest  net::sender<net::tcp> with four lanes by instrument, into a board that keeps
//                                only the newest quote of each
//
//  It checks every number it prints and exits non-zero if one is wrong.
//
//  Build and run:   make demo-transports
//

#include "concurrent/eventual.hpp"
#include "concurrent/thread_pool.hpp"
#include "concurrent/latest_board.hpp"
#include "net/transport.hpp"

#include <snicholls/core/interfaces/message_transport.hpp>
#include <snicholls/core/interfaces/message_transport_reference.hpp>
#include <snicholls/core/interfaces/message_transport_typed.hpp>
#include <snicholls/core/interfaces/value_codec_reference.hpp>
#include <snicholls/core/meta/enums.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace snicholls;
using namespace std::chrono_literals;

namespace {

int failures = 0;
void expect(bool ok, const char* what)
{
    if (!ok) {
        std::printf("    FAIL: %s\n", what);
        ++failures;
    }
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

// What the desk publishes. A plain struct: on one architecture its bytes are the message.
struct quote {
    std::uint64_t sequence;
    std::uint32_t instrument;
    std::uint32_t venue;
    double bid;
    double ask;
};

const char* const instruments[] = {"AUDUSD", "EURUSD", "USDJPY", "GBPUSD"};

quote make_quote(std::uint64_t sequence)
{
    const auto instrument = static_cast<std::uint32_t>(sequence % 4);
    const double mid = 0.65 + 0.1 * instrument + 0.0001 * static_cast<double>(sequence % 50);
    return quote{sequence, instrument, 1, mid - 0.0001, mid + 0.0001};
}

std::string_view bytes_of(const quote& q)
{
    return {reinterpret_cast<const char*>(&q), sizeof q};
}

// ------------------------------------------------------------------------------------------------ 1
void a_few_lines()
{
    std::printf("1  a few lines\n");
    std::atomic<int> heard{0};
    std::string last;
    std::mutex m;

    // Listen on a port, then publish to it. On an internal network the address is a group: "239.1.1.7:31337".
    net::udp_receiver in(net::udp_listen_options("127.0.0.1:0"), [&](std::string_view message, const peer_address&) {
        std::lock_guard<std::mutex> lock(m);
        last = std::string(message);
        heard.fetch_add(1);
    });
    in.open();
    auto out = net::udp_publish("127.0.0.1:" + std::to_string(in.local_port()));

    expect(out.error().empty() && in.error().empty(), "the publisher or the listener did not open");
    expect(soon([&] { out.broadcast("AUDUSD 0.6512 0.6514"); return heard.load() != 0; }), "nothing arrived");
    std::lock_guard<std::mutex> lock(m);
    std::printf("    heard \"%s\"\n\n", last.c_str());
    expect(last == "AUDUSD 0.6512 0.6514", "the message did not arrive as it was sent");
}

// ------------------------------------------------------------------------------------------------ 2
//
// The desk and the listener, written once against the interface. Neither names a carrier.
struct outcome {
    std::uint64_t heard = 0;
    std::uint64_t sequence_sum = 0;
    transport_statistics sent;
    transport_statistics got;
};

outcome run_feed(transport_sender<std::string_view>& out, transport_receiver<std::string_view>& in, std::uint64_t quotes)
{
    outcome o;
    std::atomic<std::uint64_t> heard{0};
    std::atomic<std::uint64_t> sum{0};
    std::atomic<bool> counting{false};
    auto slot = in.connect([&](const std::string_view& message, const peer_address&) {
        if (!counting.load(std::memory_order_relaxed) || message.size() != sizeof(quote))
            return;
        quote q;
        std::memcpy(&q, message.data(), sizeof q);
        sum.fetch_add(q.sequence, std::memory_order_relaxed);
        heard.fetch_add(1, std::memory_order_relaxed);
    });

    // until the two ends have found each other
    std::atomic<int> probes{0};
    auto probe = in.connect([&](const std::string_view&, const peer_address&) { probes.fetch_add(1); });
    soon([&] { out.broadcast("probe"); return probes.load() != 0; });
    probe.disconnect();
    std::this_thread::sleep_for(50ms);
    counting.store(true);

    for (std::uint64_t i = 1; i <= quotes; ++i) {
        const quote q = make_quote(i);
        while (!out.broadcast(bytes_of(q)))
            std::this_thread::yield();                      // refused with a buffer full: a publisher's choice
        if (i % 64 == 0)
            while (heard.load(std::memory_order_relaxed) + 2048 < i)
                std::this_thread::yield();                  // paced: this demo wants every quote to arrive
    }
    soon([&] { return heard.load() == quotes; }, 5000ms);
    o.heard = heard.load();
    o.sequence_sum = sum.load();
    o.sent = out.statistics();
    o.got = in.statistics();
    slot.disconnect();
    return o;
}

void one_interface()
{
    std::printf("2  one interface, four carriers: 20,000 quotes each\n");
    std::printf("    %-12s %8s %12s %8s %12s %12s\n", "carrier", "arrived", "quotes/s", "MB/s", "connections", "last seen");
    static constexpr std::uint64_t quotes = 20000;
    const auto report = [](const char* carrier, const outcome& o) {
        std::printf("    %-12s %8llu %12.0f %8.2f %12zu %9.3f s ago\n", carrier, static_cast<unsigned long long>(o.heard),
                    o.got.messages_per_second(), o.got.megabytes_per_second(), o.sent.connections,
                    o.got.seconds_since_last());
        expect(o.heard == quotes, "not every quote arrived");
        expect(o.sequence_sum == quotes * (quotes + 1) / 2, "a quote arrived changed");
        expect(o.sent.connections >= 1 && o.got.connections >= 1, "an end with traffic reports no connections");
        expect(o.got.seconds_since_last() >= 0 && o.got.seconds_since_last() < 10, "last seen is not recent");
    };

    {
        memory_transport<std::string_view> hub;
        auto out = any_transport_sender<std::string_view>::make<memory_transport_sender<std::string_view>>(hub);
        auto in = any_transport_receiver<std::string_view>::make<memory_transport_receiver<std::string_view>>(hub);
        in.open();
        out.open();
        report("in memory", run_feed(out.get(), in.get(), quotes));
    }
    {
        net::udp_receiver_options ro;
        ro.host = "127.0.0.1";
        ro.socket.receive_buffer = 4 * 1024 * 1024;
        transport_receiver_adapter<net::udp_receiver<>, std::string_view> in(ro);
        in.open();
        net::udp_sender_options so;
        so.to = net::endpoint::of("127.0.0.1", in.implementation().local_port());
        transport_sender_adapter<net::udp_sender<>, std::string_view> out(so);
        out.open();
        report("UDP", run_feed(out, in, quotes));
    }
    {
        net::tcp_sender_options so;
        so.host = "127.0.0.1";
        transport_sender_adapter<net::tcp_sender<>, std::string_view> out(so);
        out.open();
        net::tcp_receiver_options ro;
        ro.port = out.implementation().port();
        transport_receiver_adapter<net::tcp_receiver<>, std::string_view> in(ro);
        in.open();
        report("TCP", run_feed(out, in, quotes));
    }
    {
        http::ws_sender_options so;
        so.host = "127.0.0.1";
        transport_sender_adapter<http::ws_sender<>, std::string_view> out(so);
        out.open();
        http::ws_receiver_options ro;
        ro.url = "ws://127.0.0.1:" + std::to_string(out.implementation().port()) + "/feed";
        transport_receiver_adapter<http::ws_receiver<>, std::string_view> in(ro);
        in.open();
        report("WebSocket", run_feed(out, in, quotes));
    }
    std::printf("\n");
}

// ------------------------------------------------------------------------------------------------ 3
void no_erasure()
{
    std::printf("3  a handler given at construction: typed quotes and events, called directly\n");
    std::atomic<std::uint64_t> quotes{0};
    std::atomic<double> last_ask{0};
    std::mutex m;
    std::vector<std::string> told;

    net::tcp_sender_options so;
    so.host = "127.0.0.1";
    typed_sender<quote, raw_value_codec, net::tcp_sender<>> out{net::tcp_sender<>(so)};
    out.open();

    net::tcp_receiver_options ro;
    ro.port = out.transport().port();
    {
        // One value takes both: a quote, decoded once, and an event. Neither goes through a std::function.
        net::tcp_receiver in(ro, overloaded{make_typed_handler<quote>(raw_value_codec{},
                                                                      [&](const quote& q, const peer_address&) {
                                                                          last_ask.store(q.ask);
                                                                          quotes.fetch_add(1);
                                                                      }),
                                            [&](const transport_event& e) {
                                                std::lock_guard<std::mutex> lock(m);
                                                told.emplace_back(enum_name(e.kind));
                                            }});
        in.open();
        soon([&] { return out.statistics().connections == 1; });
        for (std::uint64_t i = 1; i <= 1000; ++i)
            out.broadcast(make_quote(i));
        out.ping();
        expect(soon([&] { return quotes.load() == 1000; }), "not every typed quote arrived");
        soon([&] { std::lock_guard<std::mutex> lock(m); return told.size() >= 2; });
    }
    std::lock_guard<std::mutex> lock(m);
    std::string events;
    for (const std::string& e : told)
        events += (events.empty() ? "" : ", ") + e;
    std::printf("    1,000 quotes as quotes; last ask %.4f; the receiver was told: %s\n\n", last_ask.load(), events.c_str());
    expect(last_ask.load() == make_quote(1000).ask, "the last quote is not the last one sent");
    expect(!told.empty() && told.front() == "opened" && told.back() == "closed", "opened first and closed last");
    bool pinged = false;
    for (const std::string& e : told)
        pinged = pinged || e == "ping";
    expect(pinged, "the receiver was not told of the ping");
}

// ------------------------------------------------------------------------------------------------ 4
void heartbeats()
{
    std::printf("4  heartbeats: who is there, when each was last seen, and who has gone\n");
    // What the slot writes to is declared before the transport, so it is still there when the transport, as it is
    // destroyed, tells its slots that it has closed
    std::mutex m;
    std::vector<std::string> told;
    net::tcp_sender_options so;
    so.host = "127.0.0.1";
    so.heartbeat = 20ms;                // ping every subscriber this often
    so.lost_after = 100ms;              // and let go of one that has not answered for this long
    net::tcp_sender<> out(so);
    auto events = out.connect_events([&](const transport_event& e) {
        if (e.kind == transport_event_kind::pong)
            return;
        std::lock_guard<std::mutex> lock(m);
        told.push_back(std::string(enum_name(e.kind)) + (e.detail.empty() ? "" : " (" + e.detail + ")"));
    });
    out.open();

    net::tcp_receiver_options ro;
    ro.port = out.port();
    net::tcp_receiver<> answering(ro);
    answering.open();
    ro.answer_pings = false;            // a machine that has stopped: its connection is open and it says nothing
    net::tcp_receiver<> silent(ro);
    silent.open();

    expect(soon([&] { return out.statistics().connections == 2; }), "two subscribers did not connect");
    expect(soon([&] {
               const auto peers = out.peers();
               return peers.size() == 1 && peers[0].round_trip.count() > 0;
           }),
           "the silent subscriber was not let go, or the other has no round trip");
    for (const transport_peer& p : out.peers())
        std::printf("    the publisher sees %s: round trip %lld us, last seen %.0f ms ago\n", p.address.to_string().c_str(),
                    static_cast<long long>(p.round_trip.count() / 1000),
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - p.last_seen).count());
    const auto seen = answering.peers();
    expect(seen.size() == 1, "the subscriber does not know its publisher");
    if (!seen.empty())
        std::printf("    the subscriber sees %s: last heard %.0f ms ago, %llu pings answered\n", seen[0].address.to_string().c_str(),
                    answering.statistics().seconds_since_heard() * 1000.0,
                    static_cast<unsigned long long>(answering.statistics().pongs));
    expect(soon([&] { return !silent.connected(); }), "the silent subscriber was not told it had been let go");
    std::lock_guard<std::mutex> lock(m);
    std::string events_text;
    int lost = 0;
    for (const std::string& e : told) {
        events_text += (events_text.empty() ? "" : ", ") + e;
        lost += e.rfind("lost", 0) == 0 ? 1 : 0;
    }
    std::printf("    the publisher was told: %s\n\n", events_text.c_str());
    expect(lost == 1, "exactly one subscriber should have been reported lost");
    expect(answering.statistics().seconds_since_heard() < 0.5, "a subscriber that is pinged has heard from its publisher lately");
}

// ------------------------------------------------------------------------------------------------ 5
void opening_without_waiting()
{
    std::printf("5  opening without waiting: nonblocking(), on_error, finally\n");
    work_stealing_task_pool pool(2);
    std::atomic<int> cleaned{0};

    // Connecting can wait for seconds. Asked for through nonblocking(), the caller gets an eventual at once.
    const auto subscribe = nonblocking(pool, [](std::uint16_t port) {
        net::tcp_receiver_options ro;
        ro.port = port;
        ro.connect_timeout = 300ms;
        auto in = std::make_shared<net::tcp_receiver<>>(ro);
        if (!in->open())
            throw std::runtime_error(in->error());
        return in;
    });

    const auto started = std::chrono::steady_clock::now();
    auto nobody = subscribe(std::uint16_t(1))               // nobody listens on port 1
                      .on_error(pool,
                                [](const std::runtime_error& e) {
                                    std::printf("    caught: %s\n", e.what());
                                    return std::shared_ptr<net::tcp_receiver<>>();
                                })
                      .finally(pool, [&] { cleaned.fetch_add(1); });
    const double returned_in = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    expect(nobody.get() == nullptr, "a failed open should have been caught");

    auto out = net::tcp_publish("127.0.0.1:0");
    auto somebody = subscribe(out.port()).finally(pool, [&] { cleaned.fetch_add(1); });
    const auto in = somebody.get();
    expect(in != nullptr && in->connected(), "the subscriber did not connect");
    expect(soon([&] { return cleaned.load() == 2; }), "finally did not run once for each");
    std::printf("    the call returned in %.2f ms; one open failed and was caught, one connected, both cleaned up\n\n", returned_in);
}

// ------------------------------------------------------------------------------------------------ 6
void packing()
{
    std::printf("6  packing: the quotes of a tick in one datagram\n");
    std::atomic<std::uint64_t> heard{0};
    net::udp_receiver_options ro;
    ro.host = "127.0.0.1";
    ro.socket.receive_buffer = 4 * 1024 * 1024;
    net::udp_receiver in(ro, net::unpacked([&](std::string_view one, const peer_address&) {
                             heard.fetch_add(one.size() == sizeof(quote), std::memory_order_relaxed);
                         }));
    in.open();
    net::udp_sender_options so;
    so.to = net::endpoint::of("127.0.0.1", in.local_port());
    net::packed_sender out{net::udp_sender<>(so)};
    out.open();

    static constexpr std::uint64_t ticks = 2000;
    static constexpr std::uint64_t per_tick = 40;
    std::uint64_t sequence = 0;
    const auto started = std::chrono::steady_clock::now();
    for (std::uint64_t t = 0; t != ticks; ++t) {
        for (std::uint64_t i = 0; i != per_tick; ++i) {
            const quote q = make_quote(++sequence);
            out.broadcast(bytes_of(q));
        }
        while (!out.flush())                                // one system call for the tick
            std::this_thread::yield();
        while (heard.load(std::memory_order_relaxed) + 4000 < sequence)
            std::this_thread::yield();
    }
    expect(soon([&] { return heard.load() == ticks * per_tick; }, 5000ms), "not every packed quote arrived");
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::printf("    %llu quotes in %llu datagrams (%.0f to each), %.0f quotes a second\n\n",
                static_cast<unsigned long long>(heard.load()), static_cast<unsigned long long>(out.packs()),
                double(heard.load()) / double(out.packs()), double(heard.load()) / seconds);
    expect(out.packs() == ticks, "a tick should be one datagram");
    expect(out.statistics().messages == ticks * per_tick && in.statistics().messages == ticks,
           "the sender counts quotes and the socket counts datagrams");
}

// ------------------------------------------------------------------------------------------------ 7
void a_queue()
{
    std::printf("7  a queue: a slow listener gets the latest quote of each instrument, not a backlog\n");
    memory_transport<std::string_view> hub;
    memory_transport_sender<std::string_view> out(hub);

    net::buffer_options latest;
    latest.capacity = 1024;
    latest.when_full = net::buffer_policy::keep_latest;
    latest.key = [](std::span<const std::byte> m) {
        quote q;
        std::memcpy(&q, m.data(), sizeof q);
        return std::uint64_t(q.instrument);
    };
    std::mutex m;
    std::vector<quote> handled;
    std::atomic<bool> busy{true};
    net::buffered_receiver in(memory_transport_receiver<std::string_view>(hub), latest,
                              [&](std::string_view message, const peer_address&) {
                                  while (busy.load())
                                      std::this_thread::sleep_for(1ms);   // a model that takes its time
                                  quote q;
                                  std::memcpy(&q, message.data(), sizeof q);
                                  std::lock_guard<std::mutex> lock(m);
                                  handled.push_back(q);
                              });
    in.open();
    out.open();
    const quote first = make_quote(1);
    out.broadcast(bytes_of(first));                         // the listener takes this one, and is busy with it
    soon([&] { return in.buffered().depth == 0; });
    for (std::uint64_t i = 2; i <= 10001; ++i) {
        const quote q = make_quote(i);
        out.broadcast(bytes_of(q));                         // ten thousand more arrive while it is busy
    }
    const net::buffer_statistics while_busy = in.buffered();
    busy.store(false);
    in.close();
    const net::buffer_statistics b = in.buffered();
    std::lock_guard<std::mutex> lock(m);
    std::printf("    10,001 quotes arrived; the queue never held more than %zu; the listener handled %zu:\n", while_busy.high_water,
                handled.size());
    for (std::size_t i = 1; i < handled.size(); ++i)
        std::printf("      %s  sequence %llu\n", instruments[handled[i].instrument], static_cast<unsigned long long>(handled[i].sequence));
    std::printf("    %llu were replaced where they waited by a newer one of the same instrument\n\n",
                static_cast<unsigned long long>(b.conflated));
    expect(while_busy.high_water == 4 && handled.size() == 5, "one queued quote an instrument, and the one in hand");
    bool newest = handled.size() == 5;
    for (std::size_t i = 1; newest && i < handled.size(); ++i)
        newest = handled[i].sequence > 10001 - 4;
    expect(newest, "the listener should have got the newest quote of each instrument");
    expect(b.conflated == 10000 - 4 && in.statistics().dropped == 0, "nothing is lost that a newer quote did not replace");
}

// ------------------------------------------------------------------------------------------------ 8
void where_it_runs()
{
    std::printf("8  where it runs: the receiving thread's name, core and priority\n");
    net::udp_receiver_options ro;
    ro.host = "127.0.0.1";
    ro.spin = true;                                         // never asleep: a core for the lowest latency
    ro.placement = thread_placement{"quote-feed", {static_cast<int>(core_count()) - 1}, thread_priority::high};
    std::string seen_name;
    std::atomic<int> heard{0};
    net::udp_receiver in(ro, [&](std::string_view, const peer_address&) {
        if (heard.fetch_add(1) == 0)
            seen_name = this_thread::name();
    });
    in.open();
    const placement_report placed = in.placement();
    auto out = net::udp_publish("127.0.0.1:" + std::to_string(in.local_port()));
    expect(soon([&] { out.broadcast("tick"); return heard.load() != 0; }), "nothing arrived");
    in.close();
    std::printf("    the handler ran on \"%s\"; name %s, core %s, priority %s\n", seen_name.c_str(),
                std::string(enum_name(placed.name)).c_str(), std::string(enum_name(placed.cores)).c_str(),
                std::string(enum_name(placed.priority)).c_str());
    std::printf("    (pinning is exact on Linux, a hint on an Intel Mac, and not offered on Apple silicon;\n"
                "     raising priority on Linux needs a privilege, and is refused without it)\n\n");
    expect(seen_name == "quote-feed" && placed.name_applied(), "the receiving thread does not have its name");
}

// ------------------------------------------------------------------------------------------------ 9
void watching_it()
{
    std::printf("9  watching it: what a monitor asks every transport\n");
    net::tcp_sender_options so;
    so.host = "127.0.0.1";
    net::tcp_sender<> out(so);
    out.open();
    net::tcp_receiver_options ro;
    ro.port = out.port();
    std::atomic<std::uint64_t> heard{0};
    net::tcp_receiver in(ro, [&](std::string_view, const peer_address&) { heard.fetch_add(1, std::memory_order_relaxed); });
    in.open();
    soon([&] { return out.statistics().connections == 1; });

    std::atomic<bool> stop{false};
    std::thread desk([&] {
        std::uint64_t sequence = 0;
        while (!stop.load()) {
            for (int i = 0; i != 200; ++i) {
                const quote q = make_quote(++sequence);
                out.broadcast(bytes_of(q));
            }
            std::this_thread::sleep_for(1ms);
        }
    });
    std::printf("    %-10s %11s %12s %10s %8s %14s\n", "", "connections", "quotes/s", "MB/s", "dropped", "last heard");
    transport_statistics before = in.statistics();
    bool moving = true;
    for (int tick = 0; tick != 3; ++tick) {
        std::this_thread::sleep_for(200ms);
        const transport_statistics now = in.statistics();
        const transport_rates rates = now.rate_since(before);        // over this interval, not since it opened
        std::printf("    %-10s %11zu %12.0f %10.2f %8llu %11.1f ms\n", "subscriber", now.connections, rates.events_per_second(),
                    rates.megabytes_per_second, static_cast<unsigned long long>(now.dropped),
                    now.seconds_since_heard() * 1000.0);
        moving = moving && rates.messages_per_second > 1000 && now.connections == 1;
        before = now;
    }
    stop.store(true);
    desk.join();
    expect(moving, "the rates should show a feed that is moving");
    expect(soon([&] { return heard.load() == out.statistics().messages; }), "TCP delivers every quote the publisher sent");
    std::printf("    the publisher sent %llu quotes and the subscriber has all of them\n\n",
                static_cast<unsigned long long>(out.statistics().messages));
}

// ----------------------------------------------------------------------------------------------- 10
void one_type_lanes_and_the_freshest()
{
    std::printf("10 one type, four lanes by instrument, and a board that keeps only the freshest quote\n");
    static constexpr std::uint64_t total = 40000;

    net::transport_options where;
    where.address = "127.0.0.1:21990";                      // lane i listens on the port plus i
    where.lanes = 4;
    where.key = [](std::span<const std::byte> m) {          // an instrument always takes the same lane: its quotes
        quote q;                                            // stay in order, and no number is added to any message
        std::memcpy(&q, m.data(), sizeof q);
        return std::uint64_t(q.instrument);
    };

    // The board is what the receiver writes to: one slot an instrument, overwritten. No queue anywhere.
    latest_board<quote> board(4);
    std::atomic<std::uint64_t> arrived{0};
    std::atomic<bool> in_order{true};
    std::uint64_t last_seen[4] = {0, 0, 0, 0};              // each written by its own lane's thread only

    net::sender<net::tcp> out(where);
    auto in = net::make_receiver<net::tcp>(where, [&](std::string_view message, const peer_address&) {
        quote q;
        std::memcpy(&q, message.data(), sizeof q);
        if (q.sequence <= last_seen[q.instrument])
            in_order.store(false);
        last_seen[q.instrument] = q.sequence;
        board.publish(q.instrument, q);                     // one lane a key, so one writer a key
        arrived.fetch_add(1, std::memory_order_relaxed);
    });
    expect(out.open() && in.open(), "the lanes did not open");
    expect(soon([&] {
               for (std::size_t i = 0; i != 4; ++i)
                   if (out.lane(i).statistics().connections != 1)
                       return false;
               return true;
           }),
           "not every lane connected");

    // A consumer that looks five times, however many quotes arrive between its looks
    std::uint64_t handled = 0;
    std::thread desk([&] {
        for (std::uint64_t i = 1; i <= total; ++i) {
            const quote q = make_quote(i);
            while (!out.broadcast(bytes_of(q)))
                std::this_thread::yield();
        }
    });
    for (int look = 0; look != 5; ++look) {
        std::this_thread::sleep_for(2ms);
        handled += board.drain([](std::size_t, const quote&) {});
    }
    desk.join();
    expect(soon([&] { return arrived.load() == total; }), "not every quote arrived");
    handled += board.drain([](std::size_t, const quote&) {});

    const transport_statistics sent = out.statistics();
    std::printf("    %llu quotes over %zu lanes; each instrument in order: %s\n", static_cast<unsigned long long>(arrived.load()),
                sent.lanes, in_order.load() ? "yes" : "NO");
    for (std::size_t i = 0; i != 4; ++i)
        std::printf("      %s  freshest sequence %llu\n", instruments[i], static_cast<unsigned long long>(board.read(i).sequence));
    std::printf("    the consumer looked a few times and handled %llu quotes; %llu were overwritten by a newer one first\n\n",
                static_cast<unsigned long long>(handled), static_cast<unsigned long long>(board.published() - board.delivered()));
    expect(in_order.load() && sent.lanes == 4 && sent.messages == total, "four lanes, every quote, each instrument in order");
    for (std::uint64_t i = 0; i != 4; ++i)
        expect(board.read(i).sequence == total - 3 + ((i + 3) % 4), "the board should hold the newest quote of each instrument");
    expect(handled <= 24 && board.published() == total, "the consumer handles the freshest, not a backlog");
}

} // namespace

int main()
{
    std::printf("a quote feed over every carrier, through one interface\n\n");
    a_few_lines();
    one_interface();
    no_erasure();
    heartbeats();
    opening_without_waiting();
    packing();
    a_queue();
    where_it_runs();
    watching_it();
    one_type_lanes_and_the_freshest();
    if (failures != 0) {
        std::printf("%d CHECK(S) FAILED\n", failures);
        return 1;
    }
    std::printf("every number above was checked\n");
    return 0;
}
