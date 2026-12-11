//
//  net/lanes.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - several connections side by side, as one transport
//
//      std::vector<net::tcp_sender<>> eight = ...;          // eight publishers, eight ports
//      net::lanes_sender out(std::move(eight));
//      out.broadcast(block);                                // takes the next lane; eight threads may call at once
//
//      net::lanes_receiver in(std::move(eight_receivers), {}, [&](std::string_view block, const peer_address&) { ... });
//
//  net/transport.hpp builds these for you from one address and a count; this is what it builds.
//
//  One connection moves what one core can copy: about 5 GB/s of large messages on loopback. Several side by side
//  move several times that, each using a core at each end, until there are no more cores: measured, eight lanes on
//  sixteen cores carry 21 GB/s, and sixty-four carry less than half of it. The number of lanes that pays is about
//  half the cores of the smaller machine. More than that is slower, not faster.
//
//  Both are models of core's message_transport contract, around any transport: TCP, UDP, WebSocket, in memory.
//
//  ------------------------------------------------------------------------------------------------ order
//
//  A connection keeps its messages in order. Lanes do not keep them in order between each other, and what you get
//  is one of three things, chosen by lanes_options:
//
//    in turn         (no key, not strict) each message takes the next lane of the sending thread's share: one
//                    thread goes round them all, as many threads as lanes have one each, and a lane that is full
//                    passes the message to one that is not. Fastest; no order across lanes. For blocks of data
//                    that say where they belong.
//    by key          (lanes_options::key) messages with the same key take the same lane, so they stay in order
//                    among themselves, and it costs nothing. For quotes, the key is the instrument.
//    strict          (lanes_options::strict) every message carries a 64-bit number and the receiver hands them on
//                    in exactly the order they were sent. One slow lane holds back everything behind it, and the
//                    handler runs under a lock: correct, and slower. Both ends must set it.
//
//  Without strict, the receiver's handler is called from every lane's thread at once: it must be safe for that.
//
//  A lane that loses messages (UDP) would leave strict order waiting for ever, so it waits for at most
//  lanes_options::window messages, then goes on from the oldest it has and counts the gap as dropped.
//
//  Moveable. C++20, on snicholls-core.
//

#ifndef net_lanes_hpp
#define net_lanes_hpp

#include "message_peer.hpp"

#if SNICHOLLS_HAS_MESSAGE_TRANSPORTS

#include <map>
#include <span>

namespace snicholls {
namespace net {

struct lanes_options {
    // Messages with the same key take the same lane. Empty: each message takes the next lane.
    std::function<std::uint64_t(std::span<const std::byte>)> key;
    // The receiver hands messages on in the order they were sent, whichever lanes they came by
    bool strict = false;
    // strict: how many messages may wait for a missing one before the receiver goes on without it
    std::size_t window = 65536;
};

namespace detail {

template <typename End>
transport_statistics sum_statistics(const std::vector<End>& lanes)
{
    transport_statistics all;
    bool first = true;
    for (const End& lane : lanes) {
        const transport_statistics one = lane.statistics();
        all.messages += one.messages;
        all.bytes += one.bytes;
        all.dropped += one.dropped;
        all.pings += one.pings;
        all.pongs += one.pongs;
        if (one.connections > all.connections)
            all.connections = one.connections;          // a peer on every lane is one peer
        if (first || one.opened < all.opened)
            all.opened = one.opened;
        if (first || one.last > all.last)
            all.last = one.last;
        if (first || one.last_heard > all.last_heard)
            all.last_heard = one.last_heard;
        all.taken = one.taken;
        first = false;
    }
    return all;
}

template <typename End>
transport_subscription connect_all_events(std::vector<End>& lanes, const transport_event_slot& slot)
{
    auto all = std::make_shared<std::vector<transport_subscription>>();
    for (End& lane : lanes)
        all->push_back(lane.connect_events(slot));
    return transport_subscription(
        [all] {
            for (transport_subscription& one : *all)
                one.disconnect();
        },
        [all] { return !all->empty() && all->front().connected(); });
}

} // namespace detail

// ------------------------------------------------------------------ the sending side
template <typename Sender>
    requires transport_sender_like<Sender, typename Sender::message_type>
class lanes_sender
{
public:
    using message_type = typename Sender::message_type;

    explicit lanes_sender(std::vector<Sender> lanes, lanes_options options = {})
        : s_(std::make_unique<state>(std::move(lanes), std::move(options)))
    {
    }

    // Every lane, or none: a lane that will not open closes the ones that did
    bool open()
    {
        state& s = *s_;
        for (std::size_t i = 0; i != s.lanes.size(); ++i)
            if (!s.lanes[i].open()) {
                s.error = "lane " + std::to_string(i) + ": " + std::string(s.lanes[i].error());
                for (std::size_t j = 0; j != i; ++j)
                    s.lanes[j].close();
                return false;
            }
        return !s.lanes.empty();
    }

    void close()
    {
        for (Sender& lane : s_->lanes)
            lane.close();
    }

    // One lane carries it: the key's, or the next
    bool broadcast(const message_type& message)
    {
        state& s = *s_;
        const std::size_t n = s.lanes.size();
        if (n == 0)
            return false;
        const std::span<const std::byte> bytes = as_bytes_view(message);
        if (!s.options.strict) {
            if (s.options.key)
                return s.lanes[static_cast<std::size_t>(s.options.key(bytes) % n)].broadcast(message);
            // In turn, but each thread within its own share of the lanes: two threads that took the same lane
            // would wait for each other, and the point of lanes is that nobody waits. One thread goes round them
            // all; as many threads as lanes have one each.
            thread_local std::uint64_t owner = 0;
            thread_local std::size_t index = 0;
            thread_local std::uint64_t turn = 0;
            if (owner != s.id) {                        // by number, not by address: an address is used again
                owner = s.id;
                index = s.threads.fetch_add(1, std::memory_order_relaxed);
                turn = 0;
            }
            const std::size_t threads = s.threads.load(std::memory_order_relaxed);
            std::size_t lane = index % n;
            if (threads < n) {
                const std::size_t first = index * n / threads;
                const std::size_t share = (index + 1) * n / threads - first;
                lane = first + static_cast<std::size_t>(turn++ % (share != 0 ? share : 1));
            }
            if (s.lanes[lane].broadcast(message))
                return true;
            for (std::size_t other = 1; other != n; ++other)            // its lane is full: any lane that has room
                if (s.lanes[(lane + other) % n].broadcast(message))
                    return true;
            return false;
        }
        // strict: the number goes in front, and numbers are given out in the order of this lock
        thread_local std::string numbered;
        std::lock_guard<std::mutex> lock(s.numbering);
        const std::uint64_t number = s.sequence;
        numbered.resize(sizeof number + bytes.size());
        std::memcpy(&numbered[0], &number, sizeof number);
        if (!bytes.empty())
            std::memcpy(&numbered[sizeof number], bytes.data(), bytes.size());
        const std::size_t lane = s.options.key ? static_cast<std::size_t>(s.options.key(bytes) % n)
                                               : static_cast<std::size_t>(number % n);
        const bool went = s.lanes[lane].broadcast(from_bytes_view<message_type>(
            std::span<const std::byte>(reinterpret_cast<const std::byte*>(numbered.data()), numbered.size())));
        if (went)
            ++s.sequence;                               // a number is used only by a message that went
        return went;
    }

    // To one peer, by whichever lane knows it. Not numbered: it is outside the order of the broadcasts.
    bool send(const message_type& message, const peer_address& to)
    {
        if (s_->options.strict)
            return false;
        for (Sender& lane : s_->lanes)
            if (lane.send(message, to))
                return true;
        return false;
    }

    bool ping()
    {
        bool any = false;
        for (Sender& lane : s_->lanes)
            any = lane.ping() || any;
        return any;
    }

    // Totals over the lanes; connections is the most any lane has, since a peer on every lane is one peer
    transport_statistics statistics() const
    {
        transport_statistics all = detail::sum_statistics(s_->lanes);
        if (s_->options.strict && all.messages != 0)
            all.bytes -= all.messages * sizeof(std::uint64_t);          // the numbers are not the caller's bytes
        return all;
    }

    std::vector<transport_peer> peers() const
    {
        std::vector<transport_peer> all;
        for (const Sender& lane : s_->lanes)
            for (transport_peer& p : lane.peers())
                all.push_back(std::move(p));
        return all;
    }

    std::string error() const { return s_->error; }
    transport_subscription connect_events(transport_event_slot slot) { return detail::connect_all_events(s_->lanes, slot); }

    std::size_t lanes() const noexcept { return s_->lanes.size(); }
    Sender& lane(std::size_t i) noexcept { return s_->lanes[i]; }

    ~lanes_sender()
    {
        if (s_)
            close();
    }
    lanes_sender(lanes_sender&&) noexcept = default;
    lanes_sender& operator=(lanes_sender&& other) noexcept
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
        state(std::vector<Sender> l, lanes_options o) : options(std::move(o)), lanes(std::move(l)) {}
        lanes_options options;
        std::vector<Sender> lanes;
        std::atomic<std::size_t> threads{0};     // sending threads seen: how the lanes are shared out
        const std::uint64_t id = next_id();     // which sender this is, for a thread's memory of its share
        std::mutex numbering;
        std::uint64_t sequence = 0;
        std::string error;

        static std::uint64_t next_id() noexcept
        {
            static std::atomic<std::uint64_t> last{0};
            return last.fetch_add(1, std::memory_order_relaxed) + 1;
        }
    };

    std::unique_ptr<state> s_;
};

template <typename Sender>
lanes_sender(std::vector<Sender>) -> lanes_sender<Sender>;
template <typename Sender>
lanes_sender(std::vector<Sender>, lanes_options) -> lanes_sender<Sender>;

// ------------------------------------------------------------------ the receiving side
template <typename Receiver, typename Handler = no_transport_handler>
    requires transport_receiver_like<Receiver, typename Receiver::message_type> &&
             transport_handler<Handler, typename Receiver::message_type>
class lanes_receiver
{
public:
    using message_type = typename Receiver::message_type;
    using slot_type = transport_slot<message_type>;

    explicit lanes_receiver(std::vector<Receiver> lanes, lanes_options options = {}, Handler handler = Handler{})
        : s_(std::make_unique<state>(std::move(lanes), std::move(options), std::move(handler)))
    {
        state* self = s_.get();
        for (Receiver& lane : s_->lanes)
            s_->feeds.push_back(lane.connect([self](const message_type& message, const peer_address& from) {
                if (self->options.strict)
                    self->in_order(message, from);
                else
                    self->deliver(message, from);
            }));
    }

    bool open()
    {
        state& s = *s_;
        for (std::size_t i = 0; i != s.lanes.size(); ++i)
            if (!s.lanes[i].open()) {
                s.error = "lane " + std::to_string(i) + ": " + std::string(s.lanes[i].error());
                for (std::size_t j = 0; j != i; ++j)
                    s.lanes[j].close();
                return false;
            }
        return !s.lanes.empty();
    }

    void close()
    {
        for (Receiver& lane : s_->lanes)
            lane.close();
    }

    transport_subscription connect(slot_type slot)
    {
        s_->slotted.store(true, std::memory_order_release);
        return detail::as_subscription(s_->messages.connect(std::move(slot)));
    }
    transport_subscription connect_events(transport_event_slot slot) { return detail::connect_all_events(s_->lanes, slot); }

    transport_statistics statistics() const
    {
        transport_statistics all = detail::sum_statistics(s_->lanes);
        if (s_->options.strict && all.messages != 0)
            all.bytes -= all.messages * sizeof(std::uint64_t);
        all.dropped += s_->gaps.load(std::memory_order_relaxed);
        return all;
    }

    std::vector<transport_peer> peers() const
    {
        std::vector<transport_peer> all;
        for (const Receiver& lane : s_->lanes)
            for (transport_peer& p : lane.peers())
                all.push_back(std::move(p));
        return all;
    }

    std::string error() const { return s_->error; }

    std::size_t lanes() const noexcept { return s_->lanes.size(); }
    Receiver& lane(std::size_t i) noexcept { return s_->lanes[i]; }
    Handler& handler() noexcept { return s_->handler; }
    // strict: messages the receiver stopped waiting for
    std::uint64_t gaps() const noexcept { return s_->gaps.load(std::memory_order_relaxed); }

    ~lanes_receiver()
    {
        if (s_)
            close();
    }
    lanes_receiver(lanes_receiver&&) noexcept = default;
    lanes_receiver& operator=(lanes_receiver&& other) noexcept
    {
        if (this != &other) {
            if (s_)
                close();
            s_ = std::move(other.s_);
        }
        return *this;
    }

private:
    struct held {
        std::string bytes;
        peer_address from;
    };

    struct state {
        state(std::vector<Receiver> l, lanes_options o, Handler h)
            : options(std::move(o)), handler(std::move(h)), lanes(std::move(l))
        {
        }

        lanes_options options;
        Handler handler;
        moveable_signal<const message_type&, const peer_address&> messages;
        std::atomic<bool> slotted{false};
        std::atomic<std::uint64_t> gaps{0};
        std::mutex ordering;                   // strict: the next number, and what is waiting for it
        std::uint64_t expected = 0;
        std::map<std::uint64_t, held> waiting;
        std::string error;
        std::vector<transport_subscription> feeds;
        std::vector<Receiver> lanes;           // last: their threads stop before what their slots use goes

        void deliver(const message_type& message, const peer_address& from)
        {
            handler(message, from);
            if (slotted.load(std::memory_order_acquire))
                messages(message, from);
        }

        void deliver_bytes(const char* data, std::size_t size, const peer_address& from)
        {
            deliver(from_bytes_view<message_type>(std::span<const std::byte>(reinterpret_cast<const std::byte*>(data), size)), from);
        }

        // On a lane's thread: hand on what is next, keep what is early
        void in_order(const message_type& numbered, const peer_address& from)
        {
            const std::span<const std::byte> bytes = as_bytes_view(numbered);
            std::uint64_t number = 0;
            if (bytes.size() < sizeof number) {
                gaps.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            std::memcpy(&number, bytes.data(), sizeof number);
            const char* body = reinterpret_cast<const char*>(bytes.data()) + sizeof number;
            const std::size_t size = bytes.size() - sizeof number;

            std::lock_guard<std::mutex> lock(ordering);
            if (number < expected)
                return;                                 // a repeat, or one already given up on
            if (number != expected) {
                waiting.emplace(number, held{std::string(body, size), from});
                if (waiting.size() <= options.window)
                    return;
                // too many waiting for one that is not coming: go on from the oldest there is
                gaps.fetch_add(waiting.begin()->first - expected, std::memory_order_relaxed);
                expected = waiting.begin()->first;
            } else {
                deliver_bytes(body, size, from);
                ++expected;
            }
            for (auto next = waiting.begin(); next != waiting.end() && next->first == expected; next = waiting.begin()) {
                deliver_bytes(next->second.bytes.data(), next->second.bytes.size(), next->second.from);
                waiting.erase(next);
                ++expected;
            }
        }
    };

    std::unique_ptr<state> s_;
};

template <typename Receiver>
lanes_receiver(std::vector<Receiver>) -> lanes_receiver<Receiver, no_transport_handler>;
template <typename Receiver>
lanes_receiver(std::vector<Receiver>, lanes_options) -> lanes_receiver<Receiver, no_transport_handler>;
template <typename Receiver, typename Handler>
lanes_receiver(std::vector<Receiver>, lanes_options, Handler) -> lanes_receiver<Receiver, Handler>;

} // namespace net
} // namespace snicholls

#endif // SNICHOLLS_HAS_MESSAGE_TRANSPORTS
#endif /* net_lanes_hpp */
