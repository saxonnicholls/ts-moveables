//
//  http/ws_messages.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - messages over WebSocket: a publisher browsers and services subscribe to
//
//      // a few lines: publish on a port, and subscribe to it
//      auto quotes = http::ws_publish("0.0.0.0:8080", "/quotes");
//      quotes.broadcast("AUDUSD 0.6512 0.6514");
//
//      auto feed = http::ws_subscribe("ws://10.0.0.5:8080/quotes", [](std::string_view message, const peer_address&) {
//          std::cout << message << "\n";
//      });
//
//  The models of core's message_transport contract over this library's HTTP server and WebSocket client: the same
//  contract as net/udp_messages.hpp and net/tcp_messages.hpp, for subscribers that are browsers, or that reach the
//  publisher through proxies and load balancers that carry nothing else. A message is one binary frame (a text
//  frame that arrives is delivered as its bytes).
//
//  ------------------------------------------------------------------------------ what it costs, and what it keeps
//
//  The publisher is an http::server with one route, on a thread of its own. broadcast() hands each subscriber its
//  copy and never waits; a subscriber whose queue is full does not get the message, which is counted in
//  statistics().dropped. Every other route of an HTTP server can sit beside it: server() is the server.
//
//  The subscriber is a websocket_client on a loop and a thread of its own. It reconnects by itself with backoff
//  (ws_client_config), so open() returns once it has started: `peer_joined` is the event that says it is
//  connected, `lost` that it is not, and messages published while it is away are not kept for it.
//
//  --------------------------------------------------------------------------------------------- heartbeats
//
//  WebSocket has its own ping and pong frames, and they are the heartbeat: ping() sends each subscriber a ping
//  carrying the time, and the answer gives that subscriber's last_seen and round trip. A browser answers without
//  any code in the page.
//
//  A subscriber is named local:n, in the order they connected: the server does not hand a route the far address
//  of its connection, so that is not what peers() shows here. wss:// needs a transport in the client's
//  configuration (ws_client_config::transport_factory), as websocket_client does.
//
//  Both ends are moveable. C++20, on snicholls-core.
//

#ifndef http_ws_messages_hpp
#define http_ws_messages_hpp

#include "../net/message_peer.hpp"

#if SNICHOLLS_HAS_TCP && SNICHOLLS_HAS_EVENT_LOOP
#define SNICHOLLS_HAS_WS_MESSAGES 1

#include "../concurrent/thread_placement.hpp"
#include "server.hpp"
#include "websocket.hpp"
#include "websocket_client.hpp"

#include <string_view>

namespace snicholls {
namespace http {

struct ws_sender_options {
    std::string host = "0.0.0.0";   // the local address to listen on
    std::uint16_t port = 0;         // 0: the kernel chooses, and port() says which
    std::string path = "/feed";     // the route subscribers connect to
    ws_config socket;               // limits and extensions of each subscriber's socket
    thread_placement placement;     // the server thread's name, cores and priority
    std::chrono::milliseconds heartbeat{0};             // ping every subscriber this often; 0: only ping()
    std::chrono::milliseconds lost_after{0};            // with heartbeat: close a subscriber silent this long;
                                                        // 0: three heartbeats
};

template <transport_message S = std::string_view>
class ws_sender
{
public:
    using message_type = S;

    explicit ws_sender(ws_sender_options options) : s_(std::make_shared<state>(std::move(options))) {}

    bool open()
    {
        state& s = *s_;
        if (s.thread.joinable())
            return true;
        std::weak_ptr<state> weak = s_;
        try {
            s.srv.get(s.options.path, websocket_route(
                                          [weak](websocket ws) {
                                              if (auto live = weak.lock())
                                                  live->accepted(std::move(ws), weak);
                                          },
                                          s.options.socket));
            s.port = s.srv.listen(s.options.host, s.options.port);
        } catch (const std::exception& e) {
            s.error = e.what();
            return false;
        }
        if (s.options.heartbeat.count() > 0) {
            s.beat = s.srv.loop().every(s.options.heartbeat);
            s.beat.on_fire([weak] {
                if (auto live = weak.lock())
                    live->heartbeat();
            });
        }
        s.counters.open();
        s.is_open.store(true, std::memory_order_release);
        s.events(transport_event{transport_event_kind::opened, {}, {}});
        s.thread = placed_thread(s.options.placement, [state = s_.get()] { state->srv.run(); });
        return true;
    }

    void close()
    {
        state& s = *s_;
        const bool was_open = s.is_open.exchange(false, std::memory_order_acq_rel);
        if (s.thread.joinable()) {
            // Say goodbye to each subscriber, give the loop a moment to put that on the wire, then stop it
            s.srv.loop().post([state = s_.get()] {
                state->beat.cancel();
                state->srv.stop_accepting();
                std::vector<subscriber> all;
                {
                    std::lock_guard<std::mutex> lock(state->m);
                    all = state->subscribers;
                }
                for (subscriber& sub : all)
                    sub.socket.close();
                state->last = state->srv.loop().after(std::chrono::milliseconds(20));
                state->last.on_fire([state] { state->srv.stop(); });
            });
            s.thread.join();
        }
        {
            std::lock_guard<std::mutex> lock(s.m);
            s.subscribers.clear();
        }
        if (was_open)
            s.events(transport_event{transport_event_kind::closed, {}, {}});
    }

    // To every subscriber connected now. false: closed, or there was nobody, or nobody took it.
    bool broadcast(const S& message)
    {
        state& s = *s_;
        if (!s.is_open.load(std::memory_order_acquire))
            return false;
        const std::span<const std::byte> bytes = as_bytes_view(message);
        const auto now = transport_counters::clock::now();
        std::size_t took = 0;
        std::size_t missed = 0;
        {
            std::lock_guard<std::mutex> lock(s.m);
            for (subscriber& sub : s.subscribers) {
                if (sub.socket.send_binary(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()))) {
                    ++took;
                    ++sub.peer.messages;
                    sub.peer.bytes += bytes.size();
                } else {
                    ++missed;
                }
            }
        }
        if (missed != 0)
            s.counters.drop(missed);
        if (took == 0)
            return false;
        s.counters.count(1, bytes.size(), now);
        return true;
    }

    // To one subscriber, named as peers() names it
    bool send(const S& message, const peer_address& to)
    {
        state& s = *s_;
        if (!s.is_open.load(std::memory_order_acquire))
            return false;
        const std::span<const std::byte> bytes = as_bytes_view(message);
        const auto now = transport_counters::clock::now();
        std::lock_guard<std::mutex> lock(s.m);
        for (subscriber& sub : s.subscribers) {
            if (sub.peer.address != to)
                continue;
            if (!sub.socket.send_binary(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()))) {
                s.counters.drop();
                return false;
            }
            ++sub.peer.messages;
            sub.peer.bytes += bytes.size();
            s.counters.count(1, bytes.size(), now);
            return true;
        }
        return false;
    }

    // Ask every subscriber to answer. false: closed, or there was nobody to ask.
    bool ping()
    {
        state& s = *s_;
        return s.is_open.load(std::memory_order_acquire) && s.ping_all();
    }

    transport_statistics statistics() const
    {
        std::lock_guard<std::mutex> lock(s_->m);
        return s_->counters.read(s_->subscribers.size());
    }

    std::vector<transport_peer> peers() const
    {
        std::vector<transport_peer> out;
        std::lock_guard<std::mutex> lock(s_->m);
        out.reserve(s_->subscribers.size());
        for (const subscriber& sub : s_->subscribers)
            out.push_back(sub.peer);
        return out;
    }

    std::string error() const { return s_->error; }

    transport_subscription connect_events(transport_event_slot slot)
    {
        return net::detail::as_subscription(s_->events.connect(std::move(slot)));
    }

    std::uint16_t port() const noexcept { return s_->port; }
    // The HTTP server, for the other routes that sit beside the feed. Add them before open().
    http::server& server() noexcept { return s_->srv; }
    placement_report placement() const { return s_->thread.report(); }
    const ws_sender_options& options() const noexcept { return s_->options; }

    ~ws_sender()
    {
        if (s_)
            close();
    }
    ws_sender(ws_sender&&) noexcept = default;
    ws_sender& operator=(ws_sender&& other) noexcept
    {
        if (this != &other) {
            if (s_)
                close();
            s_ = std::move(other.s_);
        }
        return *this;
    }

private:
    struct subscriber {
        transport_peer peer;
        websocket socket;
        bool lost = false;
    };

    struct state {
        explicit state(ws_sender_options o) : options(std::move(o)) {}

        ws_sender_options options;
        http::server srv;
        std::uint16_t port = 0;
        event_loop::timer beat;
        event_loop::timer last;
        std::atomic<bool> is_open{false};
        std::atomic<std::uint64_t> next{0};
        transport_counters counters;
        moveable_signal<const transport_event&> events;
        mutable std::mutex m;                  // the list of subscribers; no slot is called while it is held
        std::vector<subscriber> subscribers;
        std::string error;
        placed_thread thread;                  // last: it stops before anything it uses goes

        bool ping_all()
        {
            const std::int64_t sent = net::detail::steady_nanoseconds();
            std::string payload(sizeof sent, '\0');
            std::memcpy(&payload[0], &sent, sizeof sent);
            std::size_t asked = 0;
            {
                std::lock_guard<std::mutex> lock(m);
                for (subscriber& sub : subscribers)
                    asked += sub.socket.ping(payload) ? 1 : 0;
            }
            if (asked != 0)
                counters.ping(asked);
            return asked != 0;
        }

        // On the server's thread, every heartbeat: close whoever has stopped answering, then ask again
        void heartbeat()
        {
            const auto limit = options.lost_after.count() > 0 ? options.lost_after : options.heartbeat * 3;
            const auto cutoff = transport_counters::clock::now() - limit;
            std::vector<subscriber> gone;
            {
                std::lock_guard<std::mutex> lock(m);
                for (subscriber& sub : subscribers)
                    if (sub.peer.last_seen < cutoff && !sub.lost) {
                        sub.lost = true;
                        gone.push_back(sub);
                    }
            }
            for (subscriber& sub : gone) {
                events(transport_event{transport_event_kind::lost, sub.peer.address, "no answer to a ping"});
                sub.socket.close();
            }
            ping_all();
        }

        // On the server's thread
        void accepted(websocket ws, const std::weak_ptr<state>& weak)
        {
            subscriber sub;
            const peer_address who = peer_address::local(next.fetch_add(1, std::memory_order_relaxed) + 1);
            sub.peer.address = who;
            sub.peer.last_seen = transport_counters::clock::now();
            sub.socket = ws.share();
            ws.on_pong([weak, who](websocket, const std::string& payload) {
                if (auto live = weak.lock())
                    live->answered(who, payload);
            });
            ws.on_close([weak, who](websocket, std::uint16_t, const std::string&) {
                if (auto live = weak.lock())
                    live->left(who);
            });
            {
                std::lock_guard<std::mutex> lock(m);
                subscribers.push_back(std::move(sub));
            }
            events(transport_event{transport_event_kind::peer_joined, who, {}});
        }

        void answered(const peer_address& who, const std::string& payload)
        {
            std::int64_t sent = 0;
            if (payload.size() != sizeof sent)
                return;                                 // an answer to somebody else's ping
            std::memcpy(&sent, payload.data(), sizeof sent);
            const std::int64_t took = net::detail::steady_nanoseconds() - sent;
            const auto now = transport_counters::clock::now();
            {
                std::lock_guard<std::mutex> lock(m);
                for (subscriber& sub : subscribers)
                    if (sub.peer.address == who) {
                        sub.peer.last_seen = now;
                        sub.peer.round_trip = std::chrono::nanoseconds(took > 0 ? took : 1);
                    }
            }
            counters.pong();
            counters.heard(now);
            events(transport_event{transport_event_kind::pong, who, {}});
        }

        void left(const peer_address& who)
        {
            bool was_lost = false;
            bool found = false;
            {
                std::lock_guard<std::mutex> lock(m);
                for (std::size_t i = 0; i != subscribers.size(); ++i)
                    if (subscribers[i].peer.address == who) {
                        was_lost = subscribers[i].lost;
                        subscribers.erase(subscribers.begin() + static_cast<std::ptrdiff_t>(i));
                        found = true;
                        break;
                    }
            }
            if (found && !was_lost && is_open.load(std::memory_order_acquire))
                events(transport_event{transport_event_kind::peer_left, who, {}});
        }
    };

    std::shared_ptr<state> s_;
};

struct ws_receiver_options {
    std::string url;                // "ws://host:port/path", or wss:// with a transport in `client`
    ws_client_config client;        // reconnecting, limits, headers, and the transport for wss://
    thread_placement placement;     // the client thread's name, cores and priority
};

template <transport_message S = std::string_view, transport_handler<S> Handler = no_transport_handler>
class ws_receiver
{
public:
    using message_type = S;
    using slot_type = transport_slot<S>;

    explicit ws_receiver(ws_receiver_options options, Handler handler = Handler{})
        : s_(std::make_unique<state>(std::move(options), std::move(handler)))
    {
    }

    // Starts connecting, and keeps trying: `peer_joined` says when it is connected. false only for a URL that
    // is not ws:// or wss://, or wss:// with no transport.
    bool open()
    {
        state& s = *s_;
        if (s.thread.joinable())
            return true;
        detail::ws_url url;
        if (!detail::parse_ws_url(s.options.url, url)) {
            s.error = "ws_receiver: not a ws:// or wss:// address: " + s.options.url;
            return false;
        }
        const net::endpoint there = net::endpoint::parse(url.host.find(':') == std::string::npos
                                                             ? url.host + ":" + url.port
                                                             : "[" + url.host + "]:" + url.port);
        s.publisher = net::to_peer_address(there);
        if (!s.publisher.valid())
            s.publisher = peer_address::local(1);       // a name that does not resolve yet: still one publisher
        state* self = s_.get();
        s.client.on_message([self](const ws_message& m) { self->deliver(m); });
        s.client.on_open([self] {
            self->connected.store(true, std::memory_order_release);
            self->counters.heard();
            self->tell(transport_event{transport_event_kind::peer_joined, self->publisher, {}});
        });
        s.client.on_close([self](ws_client_status why) {
            const bool was = self->connected.exchange(false, std::memory_order_acq_rel);
            if (was && why != ws_client_status::closed_locally)
                self->tell(transport_event{transport_event_kind::lost, self->publisher, to_string(why)});
        });
        s.client.on_ping([self](const std::string&) {
            self->counters.ping();
            self->counters.pong();                      // the client answers every ping itself
            self->counters.heard();
            self->tell(transport_event{transport_event_kind::ping, self->publisher, {}});
        });
        s.counters.open();
        if (!s.client.connect(s.loop, s.options.url)) {
            s.error = "ws_receiver: cannot connect to " + s.options.url + " (wss:// needs a transport)";
            return false;
        }
        s.is_open.store(true, std::memory_order_release);
        s.tell(transport_event{transport_event_kind::opened, {}, {}});
        s.thread = placed_thread(s.options.placement, [self] { self->loop.run(); });
        return true;
    }

    // No handler or slot is called with a message after this returns, unless one of them called it
    void close()
    {
        state& s = *s_;
        s.stopping.store(true, std::memory_order_release);
        if (s.thread.joinable() && s.thread.get_id() != std::this_thread::get_id()) {
            s.client.close();
            // the close frame goes on the next turn of the loop; then the loop stops
            s.loop.post([state = s_.get()] {
                state->last = state->loop.after(std::chrono::milliseconds(20));
                state->last.on_fire([state] { state->loop.stop(); });
            });
            s.thread.join();
        }
        s.connected.store(false, std::memory_order_release);
        if (s.is_open.exchange(false, std::memory_order_acq_rel))
            s.tell(transport_event{transport_event_kind::closed, {}, {}});
    }

    transport_subscription connect(slot_type slot)
    {
        s_->slotted.store(true, std::memory_order_release);
        return net::detail::as_subscription(s_->messages.connect(std::move(slot)));
    }

    transport_subscription connect_events(transport_event_slot slot)
    {
        return net::detail::as_subscription(s_->events.connect(std::move(slot)));
    }

    transport_statistics statistics() const
    {
        return s_->counters.read(s_->connected.load(std::memory_order_acquire) ? 1 : 0);
    }

    std::vector<transport_peer> peers() const
    {
        if (!s_->publisher.valid())
            return {};
        const transport_statistics all = statistics();
        transport_peer p;
        p.address = s_->publisher;
        p.messages = all.messages;
        p.bytes = all.bytes;
        p.last_seen = all.last_heard;
        return {p};
    }

    std::string error() const { return s_->error; }
    bool connected() const noexcept { return s_->connected.load(std::memory_order_acquire); }
    placement_report placement() const { return s_->thread.report(); }
    Handler& handler() noexcept { return s_->handler; }
    const ws_receiver_options& options() const noexcept { return s_->options; }

    ~ws_receiver()
    {
        if (s_)
            close();
    }
    ws_receiver(ws_receiver&&) noexcept = default;
    ws_receiver& operator=(ws_receiver&& other) noexcept
    {
        if (this != &other) {
            if (s_)
                close();
            s_ = std::move(other.s_);
        }
        return *this;
    }

private:
    struct state {
        state(ws_receiver_options o, Handler h) : options(std::move(o)), handler(std::move(h)), client(options.client) {}

        ws_receiver_options options;
        Handler handler;
        event_loop loop;
        websocket_client client;
        event_loop::timer last;
        peer_address publisher;
        moveable_signal<const S&, const peer_address&> messages;
        moveable_signal<const transport_event&> events;
        std::atomic<bool> slotted{false};
        transport_counters counters;
        std::atomic<bool> connected{false};
        std::atomic<bool> is_open{false};
        std::atomic<bool> stopping{false};
        std::string error;
        placed_thread thread;

        void tell(const transport_event& event)
        {
            notify_transport_handler(handler, event);
            events(event);
        }

        // On the client's thread
        void deliver(const ws_message& m)
        {
            if (stopping.load(std::memory_order_acquire))
                return;
            counters.count(m.data.size());
            counters.heard();
            const S message = from_bytes_view<S>(
                std::span<const std::byte>(reinterpret_cast<const std::byte*>(m.data.data()), m.data.size()));
            handler(message, publisher);
            if (slotted.load(std::memory_order_acquire))
                messages(message, publisher);
        }
    };

    std::unique_ptr<state> s_;
};

template <typename Handler>
ws_receiver(ws_receiver_options, Handler) -> ws_receiver<std::string_view, Handler>;

// ------------------------------------------------------------------------------------- in a few lines

inline ws_sender<> ws_publish(const std::string& on, const std::string& path = "/feed")
{
    ws_sender_options options;
    const net::endpoint where = net::endpoint::parse(on);
    if (where.valid()) {
        options.host = where.address();
        options.port = where.port();
    }
    options.path = path;
    ws_sender<> out(std::move(options));
    out.open();
    return out;
}

template <typename Handler>
ws_receiver<std::string_view, Handler> ws_subscribe(const std::string& url, Handler handler)
{
    ws_receiver_options options;
    options.url = url;
    ws_receiver<std::string_view, Handler> in(std::move(options), std::move(handler));
    in.open();
    return in;
}

static_assert(transport_sender_like<ws_sender<std::string_view>, std::string_view>);
static_assert(transport_receiver_like<ws_receiver<std::string_view>, std::string_view>);

} // namespace http
} // namespace snicholls

#else
#define SNICHOLLS_HAS_WS_MESSAGES 0
#endif

#endif /* http_ws_messages_hpp */
