//
//  browser_clock_demo.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - a clock in a browser, fed by the same sender that feeds everything else.
//
//      make demo-browser-clock         checks itself and exits (what CI runs)
//      scripts/browser_clock.sh        starts the server and opens the page in a browser; Ctrl-C to stop
//      ./build/browser_clock_demo 8080 the server alone: open http://127.0.0.1:8080 yourself
//
//  One program: the library's HTTP server gives the page at "/", and net::sender<net::websocket> publishes on
//  "/feed". Ten times a second it sends the time and the quotes that have changed. The page is one React
//  component, loaded from a CDN as ES modules: nothing to install and nothing to build, and it needs the internet
//  the first time it is opened. All of its plumbing is a WebSocket in a useEffect and one line that parses a
//  message into state.
//
//  A browser is what the WebSocket carrier is for, and what a screen wants is the freshest value, not every
//  value: a feed thread writes a thousand quotes a second into a latest_board, and the page gets only what
//  changed since the last tenth of a second. The page shows the server's time, how long each tick took to reach
//  the screen, and says so when the connection is lost and when it is back.
//

#include "concurrent/latest_board.hpp"
#include "net/transport.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace snicholls;
using namespace std::chrono_literals;

namespace {

const char* const page = R"html(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<title>ts-moveables clock</title>
<style>
  body { font: 16px/1.4 system-ui, sans-serif; background: #0e1116; color: #e6e9ee; margin: 3rem auto; max-width: 34rem; }
  #clock { font: 600 4.5rem/1 ui-monospace, Menlo, monospace; letter-spacing: 0.02em; }
  #date, #state, small { color: #8b95a5; }
  #state.up { color: #5fd38d; }  #state.down { color: #ff7a7a; }
  table { border-collapse: collapse; width: 100%; margin-top: 2rem; font-family: ui-monospace, Menlo, monospace; }
  td, th { padding: 0.35rem 0.6rem; text-align: right; border-bottom: 1px solid #222a35; }
  td:first-child, th:first-child { text-align: left; }
</style>
</head>
<body>
  <div id="root"></div>
<script type="module">
  // React from a CDN, as ES modules: nothing to install and nothing to build. No JSX, so no compiler either.
  import React, { useEffect, useState } from 'https://esm.sh/react@18';
  import { createRoot } from 'https://esm.sh/react-dom@18/client';
  const h = React.createElement;

  // The whole of the plumbing: a WebSocket in an effect, each message parsed into state
  function useFeed(path) {
    const [tick, setTick] = useState(null);
    const [up, setUp] = useState(false);
    useEffect(() => {
      let ws, again, closed = false;
      const connect = () => {
        ws = new WebSocket((location.protocol === 'https:' ? 'wss://' : 'ws://') + location.host + path);
        ws.binaryType = 'arraybuffer';
        ws.onopen = () => setUp(true);
        ws.onmessage = e => setTick(JSON.parse(new TextDecoder().decode(e.data)));
        ws.onclose = () => {                   // the server went away: say so, and keep trying
          setUp(false);
          if (!closed) again = setTimeout(connect, 1000);
        };
      };
      connect();
      return () => { closed = true; clearTimeout(again); ws.close(); };
    }, [path]);
    return [tick, up];
  }

  function Clock() {
    const [tick, up] = useFeed('/feed');
    const [quotes, setQuotes] = useState({});
    const [counts, setCounts] = useState({ ticks: 0, shown: 0 });
    useEffect(() => {
      if (!tick) return;
      setQuotes(q => Object.assign({}, q, ...tick.quotes.map(x => ({ [x.i]: x }))));
      setCounts(c => ({ ticks: c.ticks + 1, shown: c.shown + tick.quotes.length }));
    }, [tick]);

    const t = tick ? new Date(tick.ms) : null;
    return h(React.Fragment, null,
      h('div', { id: 'date' }, t ? t.toDateString() : '\u00a0'),
      h('div', { id: 'clock' }, t ? t.toTimeString().slice(0, 8) + '.' + Math.floor(t.getMilliseconds() / 100) : '--:--:--.-'),
      h('p', null,
        h('span', { id: 'state', className: up ? 'up' : 'down' }, up ? 'connected' : 'lost: reconnecting'), ' ',
        h('small', null, tick ? 'a tick reaches this screen in ' + Math.max(0, Date.now() - tick.ms) + ' ms' : '')),
      h('table', null,
        h('thead', null, h('tr', null, ['instrument', 'bid', 'ask', 'update'].map(c => h('th', { key: c }, c)))),
        h('tbody', null, Object.values(quotes).map(q =>
          h('tr', { key: q.i },
            h('td', null, q.i), h('td', null, q.b.toFixed(4)), h('td', null, q.a.toFixed(4)), h('td', null, q.s))))),
      h('p', null, h('small', null,
        'ticks ' + counts.ticks + ' \u00b7 quotes shown ' + counts.shown + ' of ' + (tick ? tick.published : 0) +
        ' published: the rest were overwritten by a newer one before the screen needed them')));
  }

  createRoot(document.getElementById('root')).render(h(Clock));
</script>
</body>
</html>
)html";

struct quote {
    std::uint64_t sequence;
    double bid;
    double ask;
};

const char* const instruments[] = {"AUDUSD", "EURUSD", "USDJPY", "GBPUSD", "USDCHF", "NZDUSD"};
constexpr std::size_t instrument_count = sizeof instruments / sizeof instruments[0];

std::atomic<bool> stopping{false};
void on_signal(int) { stopping.store(true); }

std::int64_t now_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// One tick as the page reads it: the time, and each quote that changed since the last tick
std::string tick_json(std::uint64_t sequence, latest_board<quote>& board)
{
    std::string json = "{\"seq\":" + std::to_string(sequence) + ",\"ms\":" + std::to_string(now_ms()) +
                       ",\"published\":" + std::to_string(board.published()) + ",\"quotes\":[";
    bool first = true;
    board.drain([&](std::size_t instrument, const quote& q) {
        char one[160];
        std::snprintf(one, sizeof one, "%s{\"i\":\"%s\",\"b\":%.5f,\"a\":%.5f,\"s\":%llu}", first ? "" : ",",
                      instruments[instrument], q.bid, q.ask, static_cast<unsigned long long>(q.sequence));
        json += one;
        first = false;
    });
    json += "]}";
    return json;
}

// The check CI runs: the page is served, and a subscriber gets ticks that count up and carry fresh quotes
int check(net::sender<net::websocket>& screen, std::uint16_t port)
{
    int failures = 0;
    const auto expect = [&](bool ok, const char* what) {
        std::printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
        failures += ok ? 0 : 1;
    };

    std::string err;
    net::tcp_stream http = net::tcp_stream::connect("127.0.0.1", port, 2s, &err);
    const std::string request = "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    std::string response;
    if (http.valid() && http.write_all(request.data(), request.size(), 2s)) {
        char buffer[8192];
        for (;;) {
            const std::ptrdiff_t n = http.read(buffer, sizeof buffer, 2s);
            if (n <= 0)
                break;
            response.append(buffer, static_cast<std::size_t>(n));
        }
    }
    expect(response.rfind("HTTP/1.1 200", 0) == 0 && response.find("text/html") != std::string::npos,
           "GET / answers 200 with an HTML page");
    expect(response.find("<title>ts-moveables clock</title>") != std::string::npos && response.find("new WebSocket(") != std::string::npos,
           "the page is the clock, and it opens the feed");

    std::mutex m;
    std::vector<std::string> ticks;
    net::transport_options from;
    from.address = "127.0.0.1:" + std::to_string(port);
    auto browser = net::make_receiver<net::websocket>(from, [&](std::string_view message, const peer_address&) {
        std::lock_guard<std::mutex> lock(m);
        ticks.emplace_back(message);
    });
    expect(browser.open(), "a subscriber opens ws://127.0.0.1/feed");
    const auto until = std::chrono::steady_clock::now() + 10s;
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(m);
            if (ticks.size() >= 8)
                break;
        }
        if (std::chrono::steady_clock::now() > until)
            break;
        std::this_thread::sleep_for(10ms);
    }
    std::lock_guard<std::mutex> lock(m);
    expect(ticks.size() >= 8, "ticks arrive");
    bool counting = ticks.size() >= 2;
    bool timed = !ticks.empty();
    std::size_t quotes = 0;
    std::uint64_t last = 0;
    for (const std::string& t : ticks) {
        const std::size_t at = t.find("\"seq\":");
        const std::uint64_t seq = at != std::string::npos ? std::strtoull(t.c_str() + at + 6, nullptr, 10) : 0;
        counting = counting && seq > last;
        last = seq;
        const std::size_t ms_at = t.find("\"ms\":");
        const std::int64_t ms = ms_at != std::string::npos ? std::strtoll(t.c_str() + ms_at + 5, nullptr, 10) : 0;
        timed = timed && ms > now_ms() - 60000 && ms <= now_ms() + 1000;
        for (std::size_t q = t.find("\"i\":\""); q != std::string::npos; q = t.find("\"i\":\"", q + 1))
            ++quotes;
    }
    expect(counting, "each tick's number is higher than the one before");
    expect(timed, "each tick carries the server's time");
    expect(quotes != 0 && quotes <= ticks.size() * instrument_count, "ticks carry quotes: at most one an instrument");
    expect(screen.statistics().connections == 1, "the sender counts its one subscriber");
    std::printf("  %zu ticks, %zu quotes shown\n", ticks.size(), quotes);
    return failures;
}

} // namespace

int main(int argc, char** argv)
{
    const bool interactive = argc > 1;
    const std::uint16_t port = interactive ? static_cast<std::uint16_t>(std::atoi(argv[1])) : std::uint16_t(21880);

    net::transport_options where;
    where.address = "127.0.0.1:" + std::to_string(port);
    where.path = "/feed";
    where.heartbeat = 2000ms;                               // a browser answers a WebSocket ping by itself
    net::sender<net::websocket> screen(where);
    // The page is one more route on the same server
    screen.lane(0).server().get("/", [](const http::request&, http::responder r) { r.send(200, "text/html; charset=utf-8", page); });
    if (!screen.open()) {
        std::printf("cannot listen on %s: %s\n", where.address.c_str(), screen.error().c_str());
        return 1;
    }

    // The market: a thousand quotes a second into the board. Nothing queues: a quote replaces the one before it.
    latest_board<quote> board(instrument_count);
    std::thread market([&] {
        std::mt19937 random(42);
        std::normal_distribution<double> step(0.0, 0.00005);
        double mid[instrument_count] = {0.6512, 1.0841, 151.32, 1.2710, 0.8822, 0.6021};
        std::uint64_t sequence = 0;
        while (!stopping.load()) {
            const std::size_t i = sequence % instrument_count;
            mid[i] += step(random) * mid[i];
            board.publish(i, quote{++sequence, mid[i] * 0.9999, mid[i] * 1.0001});
            std::this_thread::sleep_for(1ms);
        }
    });

    // The screen: ten ticks a second, each with the time and only what changed
    std::thread ticker([&] {
        std::uint64_t sequence = 0;
        while (!stopping.load()) {
            screen.broadcast(tick_json(++sequence, board));     // nobody watching: nothing is sent
            std::this_thread::sleep_for(100ms);
        }
    });

    int failures = 0;
    if (interactive) {
        std::signal(SIGINT, on_signal);
        std::signal(SIGTERM, on_signal);
        std::printf("a clock in a browser: open http://127.0.0.1:%u   (Ctrl-C to stop)\n", static_cast<unsigned>(port));
        while (!stopping.load()) {
            std::this_thread::sleep_for(1s);
            const transport_statistics s = screen.statistics();
            std::printf("\r  %zu watching, %llu ticks sent, %llu quotes published   ", s.connections,
                        static_cast<unsigned long long>(s.messages), static_cast<unsigned long long>(board.published()));
            std::fflush(stdout);
        }
        std::printf("\n");
    } else {
        std::printf("a clock in a browser: checking the page and the feed\n");
        failures = check(screen, port);
        std::printf("%s\n", failures == 0 ? "the page is served and the feed ticks: run it with a port to see it"
                                          : "CHECKS FAILED");
    }
    stopping.store(true);
    market.join();
    ticker.join();
    return failures == 0 ? 0 : 1;
}
