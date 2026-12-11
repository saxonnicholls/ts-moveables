//
//  transport_link.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - what your own network carries: one machine sends, another sends it back.
//
//  The other benchmarks run both ends in one process, on loopback, and so measure the software. This one measures
//  a network: run it on two machines and it reports the round trip between them, there and back.
//
//      on the far machine:    transport_link far  tcp <near machine's address> 31400
//      on the near machine:   transport_link near tcp <far machine's address>  31400 [bytes] [seconds] [lanes]
//
//  The carrier is tcp or udp. The near machine sends messages of `bytes` (65536 unless said; 1400 for udp) to the
//  far machine, which sends each one back; the near machine counts what returns. It reports
//
//    round trip     one small message at a time: the time from just before it is sent to when it is back.
//                   Median and 99th percentile.
//    throughput     flat out for `seconds` (5): megabytes and megabits a second that made the round trip, and the
//                   share of what was sent that came back (UDP loses what a network or a buffer cannot take)
//
//  Each machine listens for the other: the near one on the port given (and the ports above it, one a lane), the far
//  one on that port plus 100. Both must be able to reach those ports on each other, which is so on one network and
//  is not so across the internet without help.
//
//  Megabits a second is what a network is sold by: 1 Gb/s carries 125 MB/s at the very most, and this says how
//  near to that the two machines get.
//
//  Build:   make build/transport_link     (then copy the binary, or build it, on the other machine)
//

#include "net/transport.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace snicholls;
using namespace std::chrono_literals;

namespace {

std::int64_t now_ns() noexcept
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

net::transport_options options(const std::string& host, unsigned port, std::size_t lanes)
{
    net::transport_options o;
    o.address = host + ":" + std::to_string(port);
    o.lanes = lanes;
    o.write_ahead_bytes = 32u * 1024 * 1024;
    return o;
}

// The far machine: everything that arrives goes back
template <typename Carrier>
int far(const std::string& near_host, unsigned port, std::size_t lanes)
{
    const bool is_tcp = std::is_same_v<Carrier, net::tcp>;
    // TCP: a publisher listens, a subscriber connects. So the far machine connects to the near one's publisher for
    // what comes, and has a publisher of its own for what goes back. UDP: it binds a port, and sends to the near.
    net::sender<Carrier> back(options(is_tcp ? "0.0.0.0" : near_host, port + 100, lanes));
    if (!back.open()) {
        std::printf("cannot open the way back: %s\n", back.error().c_str());
        return 1;
    }
    std::atomic<std::uint64_t> returned{0};
    std::atomic<std::uint64_t> refused{0};
    auto in = net::make_receiver<Carrier>(options(is_tcp ? near_host : "0.0.0.0", port, lanes),
                                          [&](std::string_view message, const peer_address&) {
                                              if (back.broadcast(message))
                                                  returned.fetch_add(1, std::memory_order_relaxed);
                                              else
                                                  refused.fetch_add(1, std::memory_order_relaxed);
                                          });
    std::printf("far end: waiting for the near machine%s\n", is_tcp ? " (start it now: this end connects to it)" : "");
    std::fflush(stdout);
    // TCP: the near machine's publisher may not be up yet
    const auto patience = std::chrono::steady_clock::now() + 120s;
    while (!in.open()) {
        if (std::chrono::steady_clock::now() > patience) {
            std::printf("cannot reach the near machine: %s\n", in.error().c_str());
            return 1;
        }
        std::this_thread::sleep_for(500ms);
    }
    std::printf("far end: sending back everything that arrives (Ctrl-C to stop)\n");
    std::fflush(stdout);
    std::uint64_t last = 0;
    for (int idle = 0; idle < 30;) {                    // stops by itself half a minute after the traffic does
        std::this_thread::sleep_for(1s);
        const std::uint64_t now = returned.load();
        idle = now == last && now != 0 ? idle + 1 : 0;
        if (now != last)
            std::printf("  returned %llu, could not return %llu\n", static_cast<unsigned long long>(now),
                        static_cast<unsigned long long>(refused.load()));
        std::fflush(stdout);
        last = now;
    }
    return 0;
}

// The near machine: sends, and measures what comes back
template <typename Carrier>
int near(const std::string& far_host, unsigned port, std::size_t bytes, int seconds, std::size_t lanes)
{
    const bool is_tcp = std::is_same_v<Carrier, net::tcp>;
    static constexpr std::size_t samples = 2000;
    std::vector<std::int64_t> round_trip(samples, 0);
    std::atomic<std::uint64_t> back_count{0};
    std::atomic<std::uint64_t> back_bytes{0};
    std::atomic<bool> timing{false};

    net::sender<Carrier> out(options(is_tcp ? "0.0.0.0" : far_host, port, lanes));
    if (!out.open()) {
        std::printf("cannot open the way out: %s\n", out.error().c_str());
        return 1;
    }
    auto in = net::make_receiver<Carrier>(options(is_tcp ? far_host : "0.0.0.0", port + 100, lanes),
                                          [&](std::string_view message, const peer_address&) {
                                              const std::uint64_t i = back_count.fetch_add(1, std::memory_order_relaxed);
                                              back_bytes.fetch_add(message.size(), std::memory_order_relaxed);
                                              if (timing.load(std::memory_order_relaxed) && i < samples &&
                                                  message.size() >= sizeof(std::int64_t)) {
                                                  std::int64_t sent = 0;
                                                  std::memcpy(&sent, message.data(), sizeof sent);
                                                  round_trip[i] = now_ns() - sent;
                                              }
                                          });
    std::printf("near end: finding the far machine\n");
    std::fflush(stdout);
    const auto patience = std::chrono::steady_clock::now() + 120s;
    while (!in.open()) {
        if (std::chrono::steady_clock::now() > patience) {
            std::printf("cannot reach the far machine: %s\n", in.error().c_str());
            return 1;
        }
        std::this_thread::sleep_for(500ms);
    }
    std::string payload(bytes, 'q');
    const auto stamp = [&] {
        const std::int64_t t = now_ns();
        std::memcpy(&payload[0], &t, sizeof t);
    };
    // until a message makes the whole trip
    while (back_count.load() == 0) {
        if (std::chrono::steady_clock::now() > patience) {
            std::printf("nothing came back: is the far end running, and can each machine reach the other's ports?\n");
            return 1;
        }
        stamp();
        out.broadcast(payload);
        std::this_thread::sleep_for(20ms);
    }
    std::this_thread::sleep_for(300ms);

    // Nothing still on its way, so that what is timed next is timed alone
    const auto settle = [&] {
        for (std::uint64_t had = back_count.load(), quiet = 0; quiet < 5;) {
            std::this_thread::sleep_for(100ms);
            const std::uint64_t got = back_count.load();
            quiet = got == had ? quiet + 1 : 0;
            had = got;
        }
    };
    settle();

    // round trip: one small message at a time, whatever size the throughput is measured with, so that this is the
    // time the network takes and not the time a large message takes to squeeze through it
    std::string small(bytes < 64 ? bytes : 64, 'q');
    back_count.store(0);
    timing.store(true);
    std::size_t lost = 0;
    for (std::uint64_t i = 0; i != samples; ++i) {
        const std::int64_t t = now_ns();
        std::memcpy(&small[0], &t, sizeof t);
        while (!out.broadcast(small))
            std::this_thread::yield();
        const auto give_up = std::chrono::steady_clock::now() + 2s;
        while (back_count.load(std::memory_order_acquire) <= i && std::chrono::steady_clock::now() < give_up)
            std::this_thread::yield();
        if (back_count.load() <= i) {
            back_count.store(i + 1);
            ++lost;
        }
    }
    timing.store(false);
    std::vector<std::int64_t> sorted;
    for (const std::int64_t t : round_trip)
        if (t > 0)
            sorted.push_back(t);
    std::sort(sorted.begin(), sorted.end());

    // throughput: as many threads as lanes, flat out
    settle();
    const std::uint64_t bytes_before = back_bytes.load();
    std::atomic<std::uint64_t> sent{0};
    std::atomic<bool> stop{false};
    std::vector<std::thread> senders;
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t t = 0; t != lanes; ++t)
        senders.emplace_back([&] {
            const std::string mine(bytes, 'q');
            while (!stop.load(std::memory_order_relaxed)) {
                if (out.broadcast(mine))
                    sent.fetch_add(1, std::memory_order_relaxed);
                else
                    std::this_thread::yield();
            }
        });
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    stop.store(true);
    for (auto& t : senders)
        t.join();
    const double sending = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    // Everything sent is given time to come back, and the rate is what came back over the time it all took: a
    // sender's own queue and the kernel's buffers hold seconds of traffic on a slow link, and stopping the clock
    // when the sending stops would count none of that
    auto last_arrival = std::chrono::steady_clock::now();
    for (std::uint64_t had = back_bytes.load(), quiet = 0; quiet < 20;) {
        std::this_thread::sleep_for(100ms);
        const std::uint64_t got = back_bytes.load();
        if (got != had)
            last_arrival = std::chrono::steady_clock::now();
        quiet = got == had ? quiet + 1 : 0;
        had = got;
    }
    const double returned = double(back_bytes.load() - bytes_before);
    const double took = std::chrono::duration<double>(last_arrival - start).count();
    const double megabytes = returned / 1e6 / (took > sending ? took : sending);
    (void)stamp;
    std::printf("\n  %s, messages of %zu bytes, %zu lane%s, there and back\n", is_tcp ? "TCP" : "UDP", bytes, lanes,
                lanes == 1 ? "" : "s");
    if (!sorted.empty())
        std::printf("  round trip     median %.0f us, 99th percentile %.0f us%s\n", double(sorted[sorted.size() / 2]) / 1000.0,
                    double(sorted[sorted.size() * 99 / 100]) / 1000.0,
                    lost != 0 ? ("  (" + std::to_string(lost) + " of " + std::to_string(samples) + " did not come back)").c_str() : "");
    std::printf("  throughput     %.1f MB/s, %.0f Mb/s made the round trip\n", megabytes, megabytes * 8);
    std::printf("  came back      %.1f%% of the %llu messages sent\n",
                sent.load() != 0 ? 100.0 * returned / (double(sent.load()) * double(bytes)) : 0.0,
                static_cast<unsigned long long>(sent.load()));
    return 0;
}

int usage()
{
    std::printf("usage:  transport_link far  tcp|udp <near machine's address> <port> [lanes]\n"
                "        transport_link near tcp|udp <far machine's address>  <port> [bytes] [seconds] [lanes]\n");
    return 2;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 5)
        return usage();
    const std::string end = argv[1];
    const std::string carrier = argv[2];
    const std::string host = argv[3];
    const unsigned port = static_cast<unsigned>(std::atoi(argv[4]));
    const bool tcp = carrier == "tcp";
    if ((!tcp && carrier != "udp") || port == 0 || port > 65000)
        return usage();
    if (end == "far") {
        const std::size_t lanes = argc > 5 ? std::size_t(std::atoi(argv[5])) : 1;
        return tcp ? far<net::tcp>(host, port, lanes) : far<net::udp>(host, port, lanes);
    }
    if (end == "near") {
        const std::size_t bytes = argc > 5 ? std::size_t(std::atoi(argv[5])) : (tcp ? 65536 : 1400);
        const int seconds = argc > 6 ? std::atoi(argv[6]) : 5;
        const std::size_t lanes = argc > 7 ? std::size_t(std::atoi(argv[7])) : 1;
        if (bytes < 8 || seconds < 1 || lanes == 0)
            return usage();
        return tcp ? near<net::tcp>(host, port, bytes, seconds, lanes) : near<net::udp>(host, port, bytes, seconds, lanes);
    }
    return usage();
}
