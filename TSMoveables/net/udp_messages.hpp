//
//  net/udp_messages.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - messages over UDP: one datagram a message, to a group or to a host
//
//      // a few lines: publish to a group, and listen to it
//      auto quotes = net::udp_publish("239.1.1.7:31337");
//      quotes.broadcast("AUDUSD 0.6512 0.6514");                       // one system call, never waits
//
//      auto feed = net::udp_subscribe("239.1.1.7:31337", [](std::string_view message, const peer_address& from) {
//          std::cout << from.to_string() << ": " << message << "\n";
//      });
//
//      // or with everything said
//      net::udp_sender_options to;
//      to.to = net::endpoint::parse("239.1.1.7:31337");
//      to.interface_name = "10.0.0.5";                                 // the internal network it leaves by
//      to.heartbeat = 1s;                                              // ping the subscribers every second
//      net::udp_sender<> out(to);
//
//      net::udp_receiver_options from;
//      from.port = 31337;
//      from.group = "239.1.1.7";
//      from.interface_name = "10.0.0.5";
//      from.placement = {"quote-feed", {3}, thread_priority::high};    // its thread, on its own core
//      from.spin = true;                                               // and never asleep
//      net::udp_receiver in(from, overloaded{
//          [&](const std::string_view& m, const peer_address&) { on_quote(m); },      // called directly: no erasure
//          [&](const transport_event& e) { log(enum_name(e.kind), e.peer.to_string()); }});
//
//  The models of core's message_transport contract (snicholls/core/concepts/message_transport.hpp) over
//  net/udp.hpp, which has the detail of what a send and a receive cost. A message is one datagram: at most what a
//  datagram carries, and lost, repeated or reordered as datagrams are. The message type S is any of core's byte
//  types: std::string_view (nothing copied), std::string, std::span<const std::byte>, std::vector<std::uint8_t>.
//
//  ------------------------------------------------------------------------------------------ the sender
//
//  broadcast() and send() lock nothing, allocate nothing and never wait; any number of threads may call them at
//  once. broadcast() goes out of a socket connected to the destination, so the kernel keeps the route and does not
//  look it up for each datagram: on some systems that is half the cost of a send. send() to one peer, and the
//  answers to a ping, use a second socket, so a message sent to one peer comes from another port than a broadcast.
//
//  ------------------------------------------------------------------------------------------ the receiver
//
//  One thread, placed where the options say; with spin it does not sleep between datagrams, which takes a core
//  and gives back the time a wake-up costs. Each message goes first to the handler the receiver was built with,
//  called directly, so it inlines; then to any slots connected at run time. A handler that also takes a
//  transport_event is told the events.
//
//  --------------------------------------------------------------------------------------------- heartbeats
//
//  UDP has no connections, so a heartbeat is the only way either side knows the other is there. ping() sends one
//  small datagram to the destination; every receiver answers it to the sender's address. The sender then has each
//  receiver that answered in peers(), with when it last answered and the round trip, and each receiver has the
//  sender with when it was last heard. Neither is counted as a message, and no handler or slot sees them as one.
//
//  A heartbeat is recognised by sixteen marker bytes at the front of a datagram of exactly twenty-seven. A message
//  that happens to be exactly that is taken for one; nothing else is added to any datagram, so a sender here talks
//  to any UDP receiver and a receiver here hears any UDP sender.
//
//  With udp_sender_options::heartbeat set the sender has a thread that pings at that interval, and a subscriber
//  that has not answered for lost_after is reported as lost. Without it, ping() is yours to call, and the answers
//  are read whenever ping(), peers() or statistics() is called: nothing waits and no thread is started. The round
//  trip uses the kernel's arrival time where there is one, so it does not include how long the answer sat unread.
//
//  On the receiver, silent_after reports the feed as lost when nothing at all (no message and no ping) has come
//  for that long: with a sender that pings, that is how a quiet market is told from a dead feed.
//
//  Both ends are moveable, and a class that holds one needs no special members. C++20, on snicholls-core.
//

#ifndef net_udp_messages_hpp
#define net_udp_messages_hpp

#include "udp.hpp"

#if SNICHOLLS_HAS_UDP

#include "message_peer.hpp"
#include "../concurrent/thread_placement.hpp"
#include "../utils/cpu_relax.hpp"

#include <snicholls/core/overloaded.hpp>

#include <string_view>

namespace snicholls {
namespace net {

struct udp_sender_options {
    endpoint to;                    // where broadcast() goes: a multicast group, a broadcast address, or one host
    std::string interface_name;     // the network a multicast send leaves by (an address or a name); empty: default
    int ttl = 1;                    // routers a multicast send may cross: 1 stays on the network, 0 on this host
    bool loop = true;               // whether receivers on this host hear it; false does less work per send
    udp_options socket;
    std::chrono::milliseconds heartbeat{0};             // ping this often on a thread of the sender's; 0: only ping()
    std::chrono::milliseconds lost_after{0};            // with heartbeat: a subscriber silent this long is lost;
                                                        // 0: three heartbeats
    thread_placement placement;                         // the heartbeat thread, if there is one
};

template <transport_message S = std::string_view>
class udp_sender
{
public:
    using message_type = S;

    explicit udp_sender(udp_sender_options options) : s_(std::make_unique<state>(std::move(options))) {}

    bool open()
    {
        state& s = *s_;
        if (s.is_open.load(std::memory_order_acquire))
            return true;
        if (!s.options.to.valid()) {
            s.error = "udp_sender: no destination";
            return false;
        }
        // Two sockets. One connected, for broadcast() and for pings: the kernel keeps its route. One not, bound
        // to a port of its own: send() to any peer leaves by it, and the answers to pings come back to it.
        udp_options answers = s.options.socket;
        answers.timestamps = true;                      // for the round trip of a ping; harmless where there is none
        answers.version = s.options.to.family() == AF_INET6 ? ip_version::v6 : ip_version::v4;
        s.socket = udp_socket::open(s.options.to.family(), s.options.socket, &s.error);
        s.other = udp_socket::bind("", 0, answers, &s.error);
        if (!s.socket.valid() || !s.other.valid() || !s.prepare(s.socket) || !s.prepare(s.other) ||
            !s.socket.connect(s.options.to, &s.error)) {
            s.socket.close();
            s.other.close();
            return false;
        }
        s.destination = to_peer_address(s.options.to);
        s.subscribers.clear();
        s.counters.open();
        s.stop.store(false, std::memory_order_release);
        s.is_open.store(true, std::memory_order_release);
        s.events(transport_event{transport_event_kind::opened, {}, {}});
        if (s.options.heartbeat.count() > 0)
            s.thread = placed_thread(s.options.placement, [state = s_.get()] { state->beat(); });
        return true;
    }

    // Sends nothing more. The socket itself closes when the sender is destroyed, so a send on another thread that
    // is already past the check goes or fails, and never reaches a descriptor that now belongs to something else.
    void close()
    {
        state& s = *s_;
        const bool was_open = s.is_open.exchange(false, std::memory_order_acq_rel);
        s.stop.store(true, std::memory_order_release);
        if (s.thread.joinable() && s.thread.get_id() != std::this_thread::get_id())
            s.thread.join();
        if (was_open)
            s.events(transport_event{transport_event_kind::closed, {}, {}});
    }

    bool broadcast(const S& message) noexcept
    {
        state& s = *s_;
        if (!s.is_open.load(std::memory_order_acquire))
            return false;
        const std::span<const std::byte> bytes = as_bytes_view(message);
        return s.counted(s.socket.send(bytes.data(), bytes.size()), bytes.size());
    }

    bool send(const S& message, const peer_address& to) noexcept
    {
        state& s = *s_;
        if (!s.is_open.load(std::memory_order_acquire))
            return false;
        const endpoint there = to_endpoint(to);
        if (!there.valid())
            return false;
        const std::span<const std::byte> bytes = as_bytes_view(message);
        return s.counted(s.other.send_to(bytes.data(), bytes.size(), there), bytes.size());
    }

    // A batch to the destination in one system call where the kernel has one; how many went
    std::size_t broadcast_many(const udp_message* messages, std::size_t count) noexcept
    {
        state& s = *s_;
        if (!s.is_open.load(std::memory_order_acquire))
            return 0;
        const std::size_t sent = s.socket.send_many(messages, count);
        std::uint64_t bytes = 0;
        for (std::size_t i = 0; i != sent; ++i)
            bytes += messages[i].size;
        if (sent != 0)
            s.counters.count(sent, bytes, transport_counters::clock::now());
        if (sent != count)
            s.counters.drop(count - sent);
        return sent;
    }

    // Ask every receiver to answer. Never waits: the answers are read by the heartbeat thread if there is one,
    // and otherwise by the next ping(), peers() or statistics().
    bool ping()
    {
        state& s = *s_;
        if (!s.is_open.load(std::memory_order_acquire))
            return false;
        s.collect();
        return s.send_ping();
    }

    // connections: the receivers that have answered a ping, or 1 (the destination) while none has
    transport_statistics statistics() const
    {
        state& s = *s_;
        if (!s.is_open.load(std::memory_order_acquire))
            return s.counters.read(0);
        s.collect();
        const std::size_t answered = s.subscribers.size();
        return s.counters.read(answered != 0 ? answered : 1);
    }

    // The destination first, with everything sent; then each receiver that has answered a ping
    std::vector<transport_peer> peers() const
    {
        state& s = *s_;
        if (!s.is_open.load(std::memory_order_acquire))
            return {};
        s.collect();
        const transport_statistics all = s.counters.read(0);
        std::vector<transport_peer> out;
        transport_peer destination;
        destination.address = s.destination;
        destination.messages = all.messages;
        destination.bytes = all.bytes;
        destination.last_seen = all.last;
        out.push_back(destination);
        for (transport_peer& p : s.subscribers.all())
            out.push_back(std::move(p));
        return out;
    }

    std::string error() const { return s_->error; }

    transport_subscription connect_events(transport_event_slot slot)
    {
        return detail::as_subscription(s_->events.connect(std::move(slot)));
    }

    const udp_sender_options& options() const noexcept { return s_->options; }
    // The port receivers see this sender's messages come from, once it has sent
    std::uint16_t local_port() const noexcept { return s_->socket.local_port(); }
    // The address broadcast() goes to
    const peer_address& destination() const noexcept { return s_->destination; }

    ~udp_sender()
    {
        if (s_)
            close();
    }
    udp_sender(udp_sender&&) noexcept = default;
    udp_sender& operator=(udp_sender&& other) noexcept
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
        explicit state(udp_sender_options o) : options(std::move(o)) {}

        udp_sender_options options;
        udp_socket socket;                     // connected to the destination: broadcasts and pings
        udp_socket other;                      // bound, not connected: directed sends, and the answers to pings
        peer_address destination;
        std::atomic<bool> is_open{false};
        std::atomic<bool> stop{false};
        transport_counters counters;
        detail::peer_table subscribers;
        moveable_signal<const transport_event&> events;
        std::mutex collecting;                 // one reader of the answers at a time; never waited for
        udp_batch answers{16, 64};
        std::string error;
        placed_thread thread;                  // last: it stops before anything it uses goes

        bool prepare(udp_socket& one)
        {
            return !options.to.multicast() ||
                   ((options.interface_name.empty() || one.multicast_interface(options.interface_name, &error)) &&
                    one.multicast_ttl(options.ttl, &error) && one.multicast_loop(options.loop, &error));
        }

        bool counted(bool sent, std::size_t bytes) noexcept
        {
            if (sent)
                counters.count(bytes);
            else
                counters.drop();
            return sent;
        }

        // The time a ping carries: the system clock when the kernel will give the answer's arrival on that clock,
        // the steady clock otherwise
        std::int64_t now_for_ping() const noexcept
        {
            if (other.timestamps())
                return std::chrono::duration_cast<std::chrono::nanoseconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                    .count();
            return detail::steady_nanoseconds();
        }

        bool send_ping() noexcept
        {
            char datagram[detail::heartbeat::size];
            detail::heartbeat::write(datagram, detail::heartbeat::ping, now_for_ping(), other.local_port());
            if (!socket.send(datagram, sizeof datagram))
                return false;
            counters.ping();
            return true;
        }

        // Read the answers that are waiting. Skipped, not waited for, if another thread is already reading.
        void collect()
        {
            std::unique_lock<std::mutex> lock(collecting, std::try_to_lock);
            if (!lock.owns_lock())
                return;
            std::vector<transport_event> told;
            for (;;) {
                const std::size_t n = other.try_receive_many(answers);
                if (n == 0)
                    break;
                const auto when = transport_counters::clock::now();
                for (std::size_t i = 0; i != n; ++i) {
                    std::int64_t sent = 0;
                    std::uint16_t unused = 0;
                    if (detail::heartbeat::read(answers.data(i), answers.size(i), sent, unused) != detail::heartbeat::pong)
                        continue;                       // a sender is not written to: anything else is not for it
                    const std::int64_t arrived = answers.at(i).count() != 0 ? answers.at(i).count() : now_for_ping();
                    const std::chrono::nanoseconds round_trip(arrived > sent ? arrived - sent : 1);
                    const peer_address who = to_peer_address(answers.from(i));
                    counters.pong();
                    counters.heard(when);
                    if (subscribers.answered(who, when, round_trip))
                        told.push_back(transport_event{transport_event_kind::peer_joined, who, {}});
                    told.push_back(transport_event{transport_event_kind::pong, who, {}});
                }
            }
            lock.unlock();
            for (const transport_event& e : told)
                events(e);
        }

        // The heartbeat thread: ping, read answers until the next one is due, say who has gone quiet
        void beat()
        {
            const auto lost_after = options.lost_after.count() > 0 ? options.lost_after : options.heartbeat * 3;
            while (!stop.load(std::memory_order_acquire)) {
                send_ping();
                const auto due = std::chrono::steady_clock::now() + options.heartbeat;
                while (!stop.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < due) {
                    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                        due - std::chrono::steady_clock::now());
                    const detail::deadline wake(left.count() < 50 ? left + std::chrono::milliseconds(1)
                                                                   : std::chrono::milliseconds(50));
                    if (detail::wait_for(other.fd(), POLLIN, wake) > 0)
                        collect();
                }
                for (const peer_address& gone : subscribers.remove_silent_since(std::chrono::steady_clock::now() - lost_after))
                    events(transport_event{transport_event_kind::lost, gone, "no answer to a ping"});
            }
        }
    };

    std::unique_ptr<state> s_;
};

struct udp_receiver_options {
    std::uint16_t port = 0;         // 0: the kernel chooses, and local_port() says which
    std::string host;               // the local address to bind; empty: every interface
    std::string group;              // a multicast group to join; empty: unicast
    std::string source;             // with a group: take it from this sender only
    std::string interface_name;     // the network the group arrives on (an address or a name); empty: default
    udp_options socket = shared_port();
    thread_placement placement;     // the receiving thread's name, cores and priority
    bool spin = false;              // never sleep between datagrams: a core for the lowest latency
    std::size_t batch = 64;         // datagrams taken per system call
    std::size_t datagram_bytes = 2048;                  // the largest message received whole
    std::chrono::milliseconds wake{50};                 // without spin: how often the thread looks at close()
    std::chrono::milliseconds silent_after{0};          // nothing at all heard for this long: the feed is lost; 0: off
    bool answer_pings = true;       // false: a listener the sender does not learn of

    // Several receivers of one group on one host is the usual case, so that is the default
    static udp_options shared_port()
    {
        udp_options o;
        o.reuse_address = true;
        o.reuse_port = true;
        return o;
    }
};

template <transport_message S = std::string_view, transport_handler<S> Handler = no_transport_handler>
class udp_receiver
{
public:
    using message_type = S;
    using slot_type = transport_slot<S>;

    explicit udp_receiver(udp_receiver_options options, Handler handler = Handler{})
        : s_(std::make_unique<state>(std::move(options), std::move(handler)))
    {
    }

    bool open()
    {
        state& s = *s_;
        if (s.thread.joinable())
            return true;
        const udp_receiver_options& o = s.options;
        s.socket = udp_socket::bind(o.host, o.port, o.socket, &s.error);
        if (!s.socket.valid())
            return false;
        if (!o.group.empty()) {
            const bool joined = o.source.empty() ? s.socket.join(o.group, o.interface_name, &s.error)
                                                 : s.socket.join_source(o.group, o.source, o.interface_name, &s.error);
            if (!joined) {
                s.socket.close();
                return false;
            }
        }
        s.senders.clear();
        s.counters.open();
        s.stop.store(false, std::memory_order_release);
        s.is_open.store(true, std::memory_order_release);
        s.tell(transport_event{transport_event_kind::opened, {}, {}});
        s.thread = placed_thread(o.placement, [state = s_.get()] { state->run(); });
        return true;
    }

    // No handler or slot is called with a message after this returns, unless one of them called it
    void close()
    {
        state& s = *s_;
        s.stop.store(true, std::memory_order_release);
        if (s.thread.joinable() && s.thread.get_id() != std::this_thread::get_id())
            s.thread.join();
        if (s.is_open.exchange(false, std::memory_order_acq_rel))
            s.tell(transport_event{transport_event_kind::closed, {}, {}});
    }

    // A slot for each message and who sent it, after the handler. Any thread, any time.
    transport_subscription connect(slot_type slot)
    {
        s_->slotted.store(true, std::memory_order_release);
        return detail::as_subscription(s_->messages.connect(std::move(slot)));
    }

    transport_subscription connect_events(transport_event_slot slot)
    {
        return detail::as_subscription(s_->events.connect(std::move(slot)));
    }

    // connections: the senders heard from
    transport_statistics statistics() const { return s_->counters.read(s_->senders.size()); }
    std::vector<transport_peer> peers() const { return s_->senders.all(); }
    std::string error() const { return s_->error; }

    std::uint16_t local_port() const noexcept { return s_->socket.local_port(); }
    // What the kernel granted for the receive buffer: the first thing to look at when a feed loses datagrams
    int receive_buffer() const noexcept { return s_->socket.receive_buffer(); }
    // What the operating system did with the placement; waits for the thread to have placed itself
    placement_report placement() const { return s_->thread.report(); }
    Handler& handler() noexcept { return s_->handler; }
    const udp_receiver_options& options() const noexcept { return s_->options; }

    ~udp_receiver()
    {
        if (s_)
            close();
    }
    udp_receiver(udp_receiver&&) noexcept = default;
    udp_receiver& operator=(udp_receiver&& other) noexcept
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
        state(udp_receiver_options o, Handler h) : options(std::move(o)), handler(std::move(h)) {}

        udp_receiver_options options;
        Handler handler;
        udp_socket socket;
        moveable_signal<const S&, const peer_address&> messages;
        moveable_signal<const transport_event&> events;
        std::atomic<bool> slotted{false};      // whether a message slot was ever connected: none costs nothing
        transport_counters counters;
        detail::peer_table senders;
        std::atomic<bool> is_open{false};
        std::atomic<bool> stop{false};
        std::string error;
        placed_thread thread;                  // last: it stops before anything it uses goes

        void tell(const transport_event& event)
        {
            notify_transport_handler(handler, event);
            events(event);
        }

        void run()
        {
            udp_batch batch(options.batch, options.datagram_bytes);
            std::vector<peer_address> from(batch.capacity());
            std::vector<char> is_message(batch.capacity());
            const bool spin = options.spin;
            bool silent = false;
            std::uint32_t idle = 0;
            while (!stop.load(std::memory_order_acquire)) {
                const std::size_t n = spin ? socket.try_receive_many(batch) : socket.receive_many(batch, options.wake);
                if (n == 0) {
                    if (spin)
                        utils::cpu_relax();
                    // a look at the clock now and then, not on every turn of a spinning loop
                    if (options.silent_after.count() > 0 && !silent && (!spin || (++idle & 0xfffu) == 0) &&
                        counters.read(0).seconds_since_heard() * 1000.0 > double(options.silent_after.count())) {
                        silent = true;
                        tell(transport_event{transport_event_kind::lost, {}, "nothing heard"});
                    }
                    continue;
                }
                silent = false;

                // Counted before delivered: whoever is told of a message can already see it in the totals
                const auto now = transport_counters::clock::now();
                std::uint64_t count = 0;
                std::uint64_t bytes = 0;
                std::uint64_t cut = 0;
                for (std::size_t i = 0; i != n; ++i) {
                    from[i] = to_peer_address(batch.from(i));
                    std::int64_t sent = 0;
                    std::uint16_t reply_port = 0;
                    const unsigned char beat = detail::heartbeat::read(batch.data(i), batch.size(i), sent, reply_port);
                    is_message[i] = beat == 0 ? 1 : 0;
                    bool fresh = false;
                    if (beat == 0) {
                        ++count;
                        bytes += batch.size(i);
                        cut += batch.truncated(i) ? 1 : 0;
                        fresh = senders.seen(from[i], now, 1, batch.size(i));
                    } else if (beat == detail::heartbeat::ping) {
                        fresh = senders.seen(from[i], now);
                        counters.ping();
                        if (options.answer_pings) {
                            char answer[detail::heartbeat::size];
                            detail::heartbeat::write(answer, detail::heartbeat::pong, sent, 0);
                            endpoint reply = batch.from(i);
                            reply.set_port(reply_port);             // the sender's own choice of where it listens
                            if (socket.send_to(answer, sizeof answer, reply))
                                counters.pong();
                        }
                    }
                    if (fresh)
                        tell(transport_event{transport_event_kind::peer_joined, from[i], {}});
                    if (beat == detail::heartbeat::ping)
                        tell(transport_event{transport_event_kind::ping, from[i], {}});
                }
                counters.heard(now);
                if (count != 0)
                    counters.count(count, bytes, now);
                if (cut != 0) {
                    counters.drop(cut);
                    tell(transport_event{transport_event_kind::error, {}, "a datagram longer than datagram_bytes was cut"});
                }
                const bool slots = slotted.load(std::memory_order_acquire);
                for (std::size_t i = 0; i != n && !stop.load(std::memory_order_acquire); ++i) {
                    if (!is_message[i])
                        continue;
                    const S message = from_bytes_view<S>(
                        std::span<const std::byte>(reinterpret_cast<const std::byte*>(batch.data(i)), batch.size(i)));
                    handler(message, from[i]);
                    if (slots)
                        messages(message, from[i]);
                }
            }
        }
    };

    std::unique_ptr<state> s_;
};

template <typename Handler>
udp_receiver(udp_receiver_options, Handler) -> udp_receiver<std::string_view, Handler>;

// ------------------------------------------------------------------------------------- in a few lines
//
// "239.1.1.7:31337" is a group: the publisher sends to it and the subscriber joins it. "10.0.0.9:31337" is one
// host: the publisher sends there, and the subscriber binds that port. Both come back open; if one could not be,
// error() says why and nothing is sent or received. `version` forces IPv4 or IPv6 for a name.

inline udp_sender<> udp_publish(const std::string& to, const std::string& interface_name = {},
                                ip_version version = ip_version::any)
{
    udp_sender_options options;
    options.to = endpoint::parse(to, version);
    options.interface_name = interface_name;
    udp_sender<> out(std::move(options));
    out.open();
    return out;
}

inline udp_receiver_options udp_listen_options(const std::string& on, const std::string& interface_name = {},
                                               ip_version version = ip_version::any)
{
    udp_receiver_options options;
    const endpoint where = endpoint::parse(on, version);
    options.port = where.port();
    options.interface_name = interface_name;
    options.socket.version = where.family() == AF_INET6 ? ip_version::v6 : ip_version::v4;
    if (where.multicast())
        options.group = where.address();
    return options;
}

template <typename Handler>
udp_receiver<std::string_view, Handler> udp_subscribe(const std::string& on, Handler handler,
                                                      const std::string& interface_name = {},
                                                      ip_version version = ip_version::any)
{
    udp_receiver<std::string_view, Handler> in(udp_listen_options(on, interface_name, version), std::move(handler));
    in.open();
    return in;
}

static_assert(transport_sender_like<udp_sender<std::string_view>, std::string_view>);
static_assert(transport_receiver_like<udp_receiver<std::string_view>, std::string_view>);
static_assert(transport_sender_like<udp_sender<std::vector<std::uint8_t>>, std::vector<std::uint8_t>>);

} // namespace net
} // namespace snicholls

#endif // SNICHOLLS_HAS_UDP
#endif /* net_udp_messages_hpp */
