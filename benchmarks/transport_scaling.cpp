//
//  transport_scaling.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - how much the transports carry when given everything: connections side by side.
//
//  The question is the most data this machine moves through the message transports, and how many connections it
//  takes to get there. One net::sender<net::tcp> and one net::receiver<net::tcp> (net/transport.hpp) with
//  transport_options::lanes set: each lane is a connection of its own, and as many threads as there are lanes
//  send flat out through the one sender.
//
//    lanes             1, 2, 4, 8, 16, 32, 64, 128, 256
//    message size      64 KiB, 1 MiB (TCP); 1,400 bytes (UDP, one socket pair a lane)
//
//  Loopback: the kernel copies each byte twice and there is no wire, so this is a ceiling for the software and the
//  memory, not a promise about a network. A 10 Gb/s network carries 1.25 GB/s and a 100 Gb/s one 12.5 GB/s:
//  whichever of the network and this figure is lower is what you get.
//
//  Build and run:   make bench-transport-scaling
//

#include "net/transport.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace snicholls;
using namespace std::chrono_literals;

namespace {

struct counter {
    alignas(64) std::atomic<std::uint64_t> bytes{0};
    std::atomic<std::uint64_t> messages{0};
};

struct count_handler {
    counter* c;
    void operator()(const std::string_view& m, const peer_address&) const noexcept
    {
        c->bytes.fetch_add(m.size(), std::memory_order_relaxed);       // every lane's thread calls this at once
        c->messages.fetch_add(1, std::memory_order_relaxed);
    }
};

struct figures {
    double gigabytes = 0;
    double messages = 0;
};

// `lanes` pairs made by `make(i, counter)` (which returns something with broadcast), each driven by its own thread
template <typename Make>
figures run(std::size_t lanes, std::size_t size, Make make, std::chrono::milliseconds length = 1500ms)
{
    std::vector<std::unique_ptr<counter>> counters;
    for (std::size_t i = 0; i != lanes; ++i)
        counters.push_back(std::make_unique<counter>());
    auto pairs = make(lanes, counters);
    const std::string payload(size, 'q');
    std::atomic<bool> go{false};
    std::atomic<bool> stop{false};
    std::vector<std::thread> senders;
    for (std::size_t i = 0; i != lanes; ++i)
        senders.emplace_back([&, i] {
            while (!go.load(std::memory_order_acquire))
                std::this_thread::yield();
            while (!stop.load(std::memory_order_relaxed))
                if (!pairs.send(i, payload))
                    std::this_thread::yield();          // the kernel and the queue are full: let the reader run
        });
    // until every lane carries
    const auto patience = std::chrono::steady_clock::now() + 20s;
    for (;;) {
        bool all = true;
        for (std::size_t i = 0; i != lanes; ++i) {
            pairs.send(i, payload);
            all = all && counters[i]->messages.load() != 0;
        }
        if (all || std::chrono::steady_clock::now() > patience)
            break;
        std::this_thread::sleep_for(2ms);
    }
    std::this_thread::sleep_for(100ms);
    const auto total = [&] {
        std::pair<std::uint64_t, std::uint64_t> t{0, 0};
        for (const auto& c : counters) {
            t.first += c->bytes.load(std::memory_order_relaxed);
            t.second += c->messages.load(std::memory_order_relaxed);
        }
        return t;
    };
    go.store(true);
    std::this_thread::sleep_for(200ms);                 // up to speed
    const auto before = total();
    const auto start = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(length);
    const auto after = total();
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    stop.store(true);
    for (auto& t : senders)
        t.join();
    figures f;
    f.gigabytes = double(after.first - before.first) / 1e9 / seconds;
    f.messages = double(after.second - before.second) / seconds;
    return f;
}

// One sender and one receiver of `lanes` lanes, from the one type: this is what a program writes
std::atomic<std::uint16_t> next_port{20000};     // below the range a system gives outgoing connections

template <typename Carrier>
struct laned {
    std::unique_ptr<net::sender<Carrier>> out;
    std::unique_ptr<net::receiver<Carrier, net::unbuffered, net::one_to_one, std::string_view, count_handler>> in;
    bool send(std::size_t, const std::string& payload) { return out->broadcast(payload); }
};

template <typename Carrier>
laned<Carrier> make_laned(std::size_t lanes, std::vector<std::unique_ptr<counter>>& counters)
{
    net::transport_options o;
    o.address = "127.0.0.1:" + std::to_string(next_port.fetch_add(static_cast<std::uint16_t>(lanes + 8)));
    o.lanes = lanes;
    laned<Carrier> l;
    if (std::is_same_v<Carrier, net::udp>) {
        l.in = std::make_unique<net::receiver<Carrier, net::unbuffered, net::one_to_one, std::string_view, count_handler>>(
            o, count_handler{counters[0].get()});
        l.in->open();
        l.out = std::make_unique<net::sender<Carrier>>(o);
        l.out->open();
    } else {
        l.out = std::make_unique<net::sender<Carrier>>(o);
        l.out->open();
        l.in = std::make_unique<net::receiver<Carrier, net::unbuffered, net::one_to_one, std::string_view, count_handler>>(
            o, count_handler{counters[0].get()});
        l.in->open();
    }
    for (std::size_t i = 1; i < counters.size(); ++i)
        counters[i]->messages.store(1);                 // one counter is used: the handler is one handler
    return l;
}

} // namespace

int main(int argc, char** argv)
{
    const std::size_t most = argc > 1 ? std::size_t(std::atoi(argv[1])) : 256;
    std::printf("how much the transports carry: lanes side by side, loopback, %u cores\n\n", core_count());
    std::printf("  %-6s %16s %16s %18s\n", "lanes", "TCP 64 KiB", "TCP 1 MiB", "UDP 1,400 bytes");
    std::printf("  %-6s %16s %16s %18s\n", "", "GB/s", "GB/s", "GB/s (arrived)");
    double best = 0;
    std::size_t best_lanes = 0;
    for (std::size_t lanes = 1; lanes <= most; lanes *= 2) {
        const figures small = run(lanes, 64 * 1024, make_laned<net::tcp>);
        const figures large = run(lanes, 1024 * 1024, make_laned<net::tcp>);
        const figures udp = lanes <= 64 ? run(lanes, 1400, make_laned<net::udp>) : figures{};
        std::printf("  %-6zu %16.2f %16.2f %18.2f\n", lanes, small.gigabytes, large.gigabytes, udp.gigabytes);
        std::fflush(stdout);
        for (const double g : {small.gigabytes, large.gigabytes})
            if (g > best) {
                best = g;
                best_lanes = lanes;
            }
    }
    std::printf("\n  the most: %.1f GB/s, with %zu lanes (%.0f Gb/s: more than a %s network carries)\n", best, best_lanes,
                best * 8, best * 8 > 100 ? "100 Gb/s" : best * 8 > 40 ? "40 Gb/s" : best * 8 > 10 ? "10 Gb/s" : "1 Gb/s");
    return 0;
}
