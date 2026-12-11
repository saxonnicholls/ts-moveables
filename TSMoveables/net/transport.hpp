//
//  net/transport.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - one sender and one receiver, whatever carries the messages and however
//
//      net::transport_options feed;
//      feed.address = "239.1.1.7:31337";
//
//      net::sender<net::udp> quotes(feed);                              // the carrier is in the type
//      quotes.open();
//      quotes.broadcast(bytes);
//
//      auto listener = net::make_receiver<net::udp>(feed, [&](std::string_view m, const peer_address&) { on_quote(m); });
//      listener.open();
//
//  and the same code with other words in the angle brackets, for the two things that change a program's shape and
//  so are chosen when it is compiled:
//
//      net::sender<net::tcp, net::buffered> orders(where);              // a queue before the socket
//      net::sender<net::udp, net::unbuffered, net::packed_together> ticks(feed);    // many quotes a datagram
//      auto bulk = net::make_receiver<net::tcp, net::buffered>(where, on_block);    // a queue after it
//
//  Everything else is a value in transport_options, the same for every carrier: where, how many connections side
//  by side, in what order, how much the queue may hold, where the threads run, how often to ping.
//
//  ----------------------------------------------------------------------------------------- what to choose
//
//    carrier      udp         one datagram a message; multicast; nothing waits for a slow listener
//                 tcp         every message, in order; the carrier for a lot of data
//                 websocket   browsers, and subscribers behind proxies
//                 memory      inside the process: tests
//
//    buffering    unbuffered  (default) the call that sends is the call that writes; the handler runs on the
//                             carrier's thread. The lowest latency there is.
//                 buffered    a queue on this end, limited in messages and in bytes (transport_options::buffer,
//                             1 GiB unless you say), with what happens when it is full as a policy. For a
//                             publisher that must never make a system call, or a handler that is slow.
//
//    packing      one_to_one       (default) a message is a datagram, or a frame
//                 packed_together  messages are packed until flush(), or until a pack is full. For many small
//                                  messages: one system call carries forty quotes. Both ends must pack.
//
//    lanes        transport_options::lanes connections side by side, set up and closed for you, on consecutive
//                 ports from the address. One lane moves what one core copies; lanes scale until there is a lane
//                 for every two cores and fall after that. 0 asks for that number. See net/lanes.hpp for order:
//                 in turn, by key, or strict.
//
//  A sender<...> and a receiver<...> are models of core's message_transport contract, so they go wherever a
//  transport goes, and behind core's virtual interfaces when the choice is made at run time.
//
//  Moveable. C++20, on snicholls-core.
//

#ifndef net_transport_hpp
#define net_transport_hpp

#include "buffered_messages.hpp"
#include "lanes.hpp"
#include "packed_messages.hpp"
#include "tcp_messages.hpp"
#include "udp_messages.hpp"
#include "../http/ws_messages.hpp"

#if SNICHOLLS_HAS_MESSAGE_TRANSPORTS && SNICHOLLS_HAS_EVENT_LOOP
#define SNICHOLLS_HAS_TRANSPORT 1

#include <snicholls/core/interfaces/message_transport_reference.hpp>

namespace snicholls {
namespace net {

// The carriers
struct udp {};
struct tcp {};
struct websocket {};
struct memory {};

// Whether this end has a queue of its own
struct unbuffered {};
struct buffered {};

// Whether messages travel one to a datagram or frame, or packed together
struct one_to_one {};
struct packed_together {};

// The number of lanes that pays on this machine: one for every two cores
inline std::size_t default_lanes() noexcept
{
    const std::size_t half = core_count() / 2;
    return half != 0 ? half : 1;
}

struct transport_options {
    // Where. UDP: the group or host and port, "239.1.1.7:31337". TCP and WebSocket: for a sender the local
    // address to listen on, "0.0.0.0:31338"; for a receiver the publisher's. Lane i uses the port plus i.
    std::string address;
    ip_version version = ip_version::any;               // force IPv4 or IPv6 for a name
    std::string interface_name;                         // UDP multicast: the network, by address or name
    std::string path = "/feed";                         // WebSocket: the route

    std::size_t lanes = 1;                              // connections side by side; 0: default_lanes()
    std::function<std::uint64_t(std::span<const std::byte>)> key;      // same key, same lane; and keep_latest's key
    bool strict = false;                                // lanes: hand messages on in the order they were sent

    transport_buffer_limits buffer;                     // buffered: messages, bytes, and what happens when full
    std::size_t pack_bytes = 0;                         // packed_together: bytes in a pack; 0: 1,472 (UDP), 60,000
    std::chrono::microseconds linger{0};                // packed_together: send a pack this long after its first
                                                        // message; 0: only when full or on flush()

    thread_placement placement;                         // the threads: several cores are shared out among the lanes
    bool spin = false;                                  // receivers and queues never sleep: a core for latency
    std::chrono::milliseconds heartbeat{0};             // a sender pings this often; 0: only ping()
    std::chrono::milliseconds lost_after{0};            // and lets go of a peer silent this long
    std::chrono::milliseconds silent_after{0};          // a receiver reports a feed silent this long
    std::size_t write_ahead_bytes = 8u * 1024 * 1024;   // TCP: how far behind a subscriber may fall before it misses
};

namespace detail {

inline std::size_t lane_count(const transport_options& o) noexcept
{
    return o.lanes != 0 ? o.lanes : default_lanes();
}

inline thread_placement lane_placement(const transport_options& o, std::size_t lane)
{
    thread_placement p = o.placement;
    if (lane_count(o) > 1 && !p.name.empty())
        p.name += "-" + std::to_string(lane);
    if (p.cores.size() > 1)
        p.cores = {p.cores[lane % p.cores.size()]};     // a core a lane
    return p;
}

inline endpoint lane_endpoint(const transport_options& o, std::size_t lane)
{
    endpoint e = endpoint::parse(o.address, o.version);
    if (e.valid() && lane != 0)
        e.set_port(static_cast<std::uint16_t>(e.port() + lane));
    return e;
}

inline buffer_options queue_options(const transport_options& o)
{
    buffer_options b;
    b.capacity = o.buffer.max_events;
    b.max_bytes = o.buffer.max_bytes;
    b.when_full = o.buffer.when_full;
    b.key = o.key;
    b.placement = o.placement;
    b.spin = o.spin;
    return b;
}

inline lanes_options order_options(const transport_options& o)
{
    lanes_options l;
    l.key = o.key;
    l.strict = o.strict;
    return l;
}

// What each carrier's ends are, and how one lane of each is made from the options
template <typename Carrier, typename S>
struct carrier;

template <typename S>
struct carrier<udp, S> {
    using sender_type = udp_sender<S>;
    using receiver_type = udp_receiver<S>;
    static constexpr std::size_t pack_bytes = udp_safe_payload;

    static sender_type make_sender(const transport_options& o, std::size_t lane)
    {
        udp_sender_options so;
        so.to = lane_endpoint(o, lane);
        so.interface_name = o.interface_name;
        so.heartbeat = o.heartbeat;
        so.lost_after = o.lost_after;
        so.placement = lane_placement(o, lane);
        return sender_type(std::move(so));
    }
    static receiver_type make_receiver(const transport_options& o, std::size_t lane)
    {
        const endpoint where = lane_endpoint(o, lane);
        udp_receiver_options ro;
        ro.port = where.port();
        ro.socket.version = where.family() == AF_INET6 ? ip_version::v6 : ip_version::v4;
        if (where.multicast())
            ro.group = where.address();
        ro.interface_name = o.interface_name;
        ro.spin = o.spin;
        ro.placement = lane_placement(o, lane);
        ro.silent_after = o.silent_after;
        ro.socket.receive_buffer = 8 * 1024 * 1024;     // a request: the kernel grants what its limit allows
        return receiver_type(std::move(ro));
    }
};

template <typename S>
struct carrier<tcp, S> {
    using sender_type = tcp_sender<S>;
    using receiver_type = tcp_receiver<S>;
    static constexpr std::size_t pack_bytes = 60000;

    static sender_type make_sender(const transport_options& o, std::size_t lane)
    {
        const endpoint where = lane_endpoint(o, lane);
        tcp_sender_options so;
        if (where.valid()) {
            so.host = where.address();
            so.port = where.port();
        }
        so.connection.write_high_water = o.write_ahead_bytes;
        so.heartbeat = o.heartbeat;
        so.lost_after = o.lost_after;
        so.placement = lane_placement(o, lane);
        return sender_type(std::move(so));
    }
    static receiver_type make_receiver(const transport_options& o, std::size_t lane)
    {
        const endpoint where = lane_endpoint(o, lane);
        tcp_receiver_options ro;
        ro.host = where.address();
        ro.port = where.port();
        ro.spin = o.spin;
        ro.placement = lane_placement(o, lane);
        ro.silent_after = o.silent_after;
        return receiver_type(std::move(ro));
    }
};

template <typename S>
struct carrier<websocket, S> {
    using sender_type = http::ws_sender<S>;
    using receiver_type = http::ws_receiver<S>;
    static constexpr std::size_t pack_bytes = 60000;

    static sender_type make_sender(const transport_options& o, std::size_t lane)
    {
        const endpoint where = lane_endpoint(o, lane);
        http::ws_sender_options so;
        if (where.valid()) {
            so.host = where.address();
            so.port = where.port();
        }
        so.path = o.path;
        so.heartbeat = o.heartbeat;
        so.lost_after = o.lost_after;
        so.placement = lane_placement(o, lane);
        return sender_type(std::move(so));
    }
    static receiver_type make_receiver(const transport_options& o, std::size_t lane)
    {
        const endpoint where = lane_endpoint(o, lane);
        http::ws_receiver_options ro;
        ro.url = "ws://" + (where.family() == AF_INET6 ? "[" + where.address() + "]" : where.address()) + ":" +
                 std::to_string(where.port()) + o.path;
        ro.placement = lane_placement(o, lane);
        return receiver_type(std::move(ro));
    }
};

// In memory: every end is given the hub. One lane: a hub is one conversation.
template <typename S>
struct carrier<memory, S> {
    using sender_type = memory_transport_sender<S>;
    using receiver_type = memory_transport_receiver<S>;
    static constexpr std::size_t pack_bytes = 60000;

    static sender_type make_sender(const transport_options&, std::size_t, memory_transport<S>& hub) { return sender_type(hub); }
    static receiver_type make_receiver(const transport_options&, std::size_t, memory_transport<S>& hub)
    {
        return receiver_type(hub);
    }
};

template <typename Carrier>
std::size_t lanes_for(const transport_options& o) noexcept
{
    return std::is_same_v<Carrier, memory> ? 1 : lane_count(o);
}

template <typename Lanes, typename Packing>
using packed_or_not = std::conditional_t<std::is_same_v<Packing, packed_together>, packed_sender<Lanes>, Lanes>;

} // namespace detail

// --------------------------------------------------------------------------------------------- the sender
template <typename Carrier, typename Buffering = unbuffered, typename Packing = one_to_one,
          transport_message S = std::string_view>
class sender
{
    using lane_type = typename detail::carrier<Carrier, S>::sender_type;
    using lanes_type = lanes_sender<lane_type>;
    using packed_type = detail::packed_or_not<lanes_type, Packing>;
    static constexpr bool is_buffered = std::is_same_v<Buffering, ::snicholls::net::buffered>;   // the tag, not the member
    static constexpr bool is_packed = std::is_same_v<Packing, packed_together>;

public:
    using message_type = S;
    // What this is made of: the carrier's own sender when nothing was asked for but the carrier
    using transport_type = std::conditional_t<is_buffered, buffered_sender<packed_type>, packed_type>;

    // `extra` is what the carrier needs beyond the options: for `memory`, the hub
    template <typename... Extra>
    explicit sender(transport_options options, Extra&&... extra) : impl_(make(options, extra...)), lanes_(detail::lanes_for<Carrier>(options))
    {
    }

    bool open() { return impl_.open(); }
    void close() { impl_.close(); }
    bool broadcast(const S& message) { return impl_.broadcast(message); }
    bool send(const S& message, const peer_address& to) { return impl_.send(message, to); }
    bool ping() { return impl_.ping(); }
    transport_statistics statistics() const
    {
        transport_statistics all = impl_.statistics();
        all.lanes = lanes_;
        return all;
    }
    std::vector<transport_peer> peers() const { return impl_.peers(); }
    std::string error() const { return std::string(impl_.error()); }
    transport_subscription connect_events(transport_event_slot slot) { return impl_.connect_events(std::move(slot)); }

    // buffered: what the queue holds and has cost
    transport_buffer_statistics buffered() const
        requires is_buffered
    {
        return impl_.buffered();
    }

    // packed_together: send what is packed, now
    bool flush()
        requires is_packed
    {
        if constexpr (is_buffered)
            return impl_.transport().flush();
        else
            return impl_.flush();
    }

    std::size_t lanes() const noexcept { return lanes_; }
    transport_type& transport() noexcept { return impl_; }
    const transport_type& transport() const noexcept { return impl_; }

    // One lane's own sender: its port, its placement, whatever the carrier's type offers
    lane_type& lane(std::size_t i) noexcept
    {
        if constexpr (is_buffered && is_packed)
            return impl_.transport().transport().lane(i);
        else if constexpr (is_buffered || is_packed)
            return impl_.transport().lane(i);
        else
            return impl_.lane(i);
    }

private:
    template <typename... Extra>
    static transport_type make(const transport_options& o, Extra&... extra)
    {
        std::vector<lane_type> lanes;
        const std::size_t n = detail::lanes_for<Carrier>(o);
        lanes.reserve(n);
        for (std::size_t i = 0; i != n; ++i)
            lanes.push_back(detail::carrier<Carrier, S>::make_sender(o, i, extra...));
        lanes_type together(std::move(lanes), detail::order_options(o));
        if constexpr (is_packed) {
            packed_options p;
            p.largest = o.pack_bytes != 0 ? o.pack_bytes : detail::carrier<Carrier, S>::pack_bytes;
            p.linger = o.linger;
            p.placement = o.placement;
            if constexpr (is_buffered)
                return transport_type(packed_type(std::move(together), p), detail::queue_options(o));
            else
                return transport_type(std::move(together), p);
        } else {
            if constexpr (is_buffered)
                return transport_type(std::move(together), detail::queue_options(o));
            else
                return together;
        }
    }

    transport_type impl_;
    std::size_t lanes_;
};

// --------------------------------------------------------------------------------------------- the receiver
//
// Its handler is called directly. Without lanes and without a queue that is on the carrier's thread; with lanes
// (and not strict) from every lane's thread at once; with a queue, on the queue's thread.
template <typename Carrier, typename Buffering = unbuffered, typename Packing = one_to_one,
          transport_message S = std::string_view, transport_handler<S> Handler = no_transport_handler>
class receiver
{
    using lane_type = typename detail::carrier<Carrier, S>::receiver_type;
    static constexpr bool is_buffered = std::is_same_v<Buffering, ::snicholls::net::buffered>;   // the tag, not the member
    static constexpr bool is_packed = std::is_same_v<Packing, packed_together>;
    // The handler sits on the outermost layer; the layers under it hand messages up
    using lanes_type = lanes_receiver<lane_type, std::conditional_t<is_buffered || is_packed, no_transport_handler, Handler>>;
    using queued_type = std::conditional_t<
        is_buffered, buffered_receiver<lanes_type, std::conditional_t<is_packed, no_transport_handler, Handler>>, lanes_type>;

public:
    using message_type = S;
    using slot_type = transport_slot<S>;
    using transport_type = std::conditional_t<is_packed, packed_receiver<queued_type, Handler>, queued_type>;

    template <typename... Extra>
    explicit receiver(transport_options options, Handler handler = Handler{}, Extra&&... extra)
        : impl_(make(options, std::move(handler), extra...)), lanes_(detail::lanes_for<Carrier>(options))
    {
    }

    bool open() { return impl_.open(); }
    void close() { impl_.close(); }
    transport_subscription connect(slot_type slot) { return impl_.connect(std::move(slot)); }
    transport_subscription connect_events(transport_event_slot slot) { return impl_.connect_events(std::move(slot)); }
    transport_statistics statistics() const
    {
        transport_statistics all = impl_.statistics();
        all.lanes = lanes_;
        return all;
    }
    std::vector<transport_peer> peers() const { return impl_.peers(); }
    std::string error() const { return std::string(impl_.error()); }

    transport_buffer_statistics buffered() const
        requires is_buffered
    {
        if constexpr (is_packed)
            return impl_.transport().buffered();
        else
            return impl_.buffered();
    }

    std::size_t lanes() const noexcept { return lanes_; }
    Handler& handler() noexcept { return impl_.handler(); }
    transport_type& transport() noexcept { return impl_; }

    lane_type& lane(std::size_t i) noexcept
    {
        if constexpr (is_buffered && is_packed)
            return impl_.transport().transport().lane(i);
        else if constexpr (is_buffered || is_packed)
            return impl_.transport().lane(i);
        else
            return impl_.lane(i);
    }

private:
    template <typename... Extra>
    static transport_type make(const transport_options& o, Handler handler, Extra&... extra)
    {
        std::vector<lane_type> lanes;
        const std::size_t n = detail::lanes_for<Carrier>(o);
        lanes.reserve(n);
        for (std::size_t i = 0; i != n; ++i)
            lanes.push_back(detail::carrier<Carrier, S>::make_receiver(o, i, extra...));
        if constexpr (is_buffered && is_packed)
            return transport_type(queued_type(lanes_type(std::move(lanes), detail::order_options(o)), detail::queue_options(o)),
                                  std::move(handler));
        else if constexpr (is_packed)
            return transport_type(lanes_type(std::move(lanes), detail::order_options(o)), std::move(handler));
        else if constexpr (is_buffered)
            return transport_type(lanes_type(std::move(lanes), detail::order_options(o)), detail::queue_options(o),
                                  std::move(handler));
        else
            return transport_type(std::move(lanes), detail::order_options(o), std::move(handler));
    }

    transport_type impl_;
    std::size_t lanes_;
};

// A receiver with its handler's type worked out: make_receiver<net::tcp, net::buffered>(options, handler)
template <typename Carrier, typename Buffering = unbuffered, typename Packing = one_to_one, typename Handler,
          typename... Extra>
receiver<Carrier, Buffering, Packing, std::string_view, Handler> make_receiver(transport_options options, Handler handler,
                                                                               Extra&&... extra)
{
    return receiver<Carrier, Buffering, Packing, std::string_view, Handler>(std::move(options), std::move(handler),
                                                                            std::forward<Extra>(extra)...);
}

static_assert(transport_sender_like<sender<tcp>, std::string_view> && transport_receiver_like<receiver<tcp>, std::string_view>);
static_assert(transport_sender_like<sender<udp, buffered, packed_together>, std::string_view>);
static_assert(buffered_transport_end<sender<tcp, buffered>> && !buffered_transport_end<sender<tcp>>);
static_assert(buffered_transport_end<receiver<udp, buffered>> && !buffered_transport_end<receiver<udp>>);

} // namespace net
} // namespace snicholls

#else
#define SNICHOLLS_HAS_TRANSPORT 0
#endif

#endif /* net_transport_hpp */
