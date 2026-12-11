//
//  net/packed_messages.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - many small messages in one datagram, or one write
//
//      net::packed_sender out(net::udp_sender<>(to));       // packs up to one datagram's worth
//      for (const quote& q : tick)                          // the quotes of one tick
//          out.broadcast(bytes_of(q));
//      out.flush();                                         // one system call for all of them
//
//      net::udp_receiver in(from, net::unpacked([&](std::string_view quote_bytes, const peer_address&) {
//          on_quote(quote_bytes);                           // called once a quote, directly
//      }));
//
//  A system call costs about the same whether it carries thirty-two bytes or fourteen hundred, so the bytes a
//  second a socket moves is the calls a second times the bytes in each. A quote is small: sent one to a datagram,
//  a fast machine moves a few megabytes of them a second and spends all of it in the kernel. Packed, the same
//  calls carry forty times as many. This is what an exchange's own feed does.
//
//  packed_sender is a model of core's message_transport contract around any sender; packed_receiver the same
//  around any receiver; unpacked(handler) is the receiving side with no type erasure, given to a transport's
//  receiver as its handler. statistics() counts the messages, not the packs.
//
//  ------------------------------------------------------------------------------- when a pack goes
//
//  When the next message would not fit (packed_options::largest), when flush() is called, and, if
//  packed_options::linger is set, that long after its first message at the latest. The first two cost no latency
//  that was not asked for: pack what belongs together, then flush. linger is for a sender that cannot say when a
//  burst ends; it adds up to that much delay, and a thread.
//
//  On the wire a pack is each message behind its length, two bytes, most significant first, so a message is at
//  most 65,535 bytes. Both ends must pack: a packed sender is not heard by a receiver that does not unpack. A
//  message sent to one peer with send() goes at once, as a pack of one.
//
//  Moveable. C++20, on snicholls-core.
//

#ifndef net_packed_messages_hpp
#define net_packed_messages_hpp

#include "message_peer.hpp"

#if SNICHOLLS_HAS_MESSAGE_TRANSPORTS

#include "../concurrent/thread_placement.hpp"

#include <condition_variable>
#include <span>

namespace snicholls {
namespace net {

struct packed_options {
    std::size_t largest = 1472;                         // bytes in a pack: one datagram on an Ethernet network
    std::chrono::microseconds linger{0};                // send a pack this long after its first message; 0: never,
                                                        // only when it is full or flush() is called
    thread_placement placement;                         // the thread linger needs
};

namespace detail {

// Call `each` with every message of a pack. false if the bytes are not a pack.
template <typename Each>
bool unpack(std::span<const std::byte> pack, Each&& each)
{
    std::size_t at = 0;
    while (at != pack.size()) {
        if (pack.size() - at < 2)
            return false;
        const std::size_t n = (std::to_integer<std::size_t>(pack[at]) << 8) | std::to_integer<std::size_t>(pack[at + 1]);
        if (pack.size() - at - 2 < n)
            return false;
        each(pack.subspan(at + 2, n));
        at += 2 + n;
    }
    return true;
}

} // namespace detail

// ------------------------------------------------------------------ the sending side
template <typename Sender>
    requires transport_sender_like<Sender, typename Sender::message_type>
class packed_sender
{
public:
    using message_type = typename Sender::message_type;

    explicit packed_sender(Sender sender, packed_options options = {})
        : s_(std::make_unique<state>(std::move(sender), std::move(options)))
    {
    }

    bool open()
    {
        state& s = *s_;
        if (s.is_open.load(std::memory_order_acquire))
            return true;
        if (!s.sender.open())
            return false;
        s.counters.open();
        s.stop.store(false, std::memory_order_release);
        s.is_open.store(true, std::memory_order_release);
        if (s.options.linger.count() > 0)
            s.thread = placed_thread(s.options.placement, [state = s_.get()] { state->linger(); });
        return true;
    }

    // Sends what is packed, then closes the transport
    void close()
    {
        state& s = *s_;
        if (s.is_open.exchange(false, std::memory_order_acq_rel))
            flush();
        s.stop.store(true, std::memory_order_release);
        s.waiting.notify_all();
        if (s.thread.joinable() && s.thread.get_id() != std::this_thread::get_id())
            s.thread.join();
        s.sender.close();
    }

    // Into the pack; the pack goes first if this message would not fit. true: packed. false: closed, longer than
    // a message may be, or the pack that had to go first did not.
    bool broadcast(const message_type& message)
    {
        state& s = *s_;
        if (!s.is_open.load(std::memory_order_acquire))
            return false;
        const std::span<const std::byte> bytes = as_bytes_view(message);
        if (bytes.size() > 0xffff)
            return false;
        std::lock_guard<std::mutex> lock(s.m);
        if (!s.pack.empty() && s.pack.size() + 2 + bytes.size() > s.options.largest && !s.send_pack())
            return false;
        const bool first = s.pack.empty();
        s.append(bytes);
        s.counters.count(bytes.size());
        if (first && s.options.linger.count() > 0) {
            s.since = std::chrono::steady_clock::now();
            s.waiting.notify_one();
        }
        return true;
    }

    // Send what is packed, now. true: it went, or there was nothing.
    bool flush()
    {
        std::lock_guard<std::mutex> lock(s_->m);
        return s_->pack.empty() || s_->send_pack();
    }

    // To one peer, at once, as a pack of one
    bool send(const message_type& message, const peer_address& to)
    {
        state& s = *s_;
        if (!s.is_open.load(std::memory_order_acquire))
            return false;
        const std::span<const std::byte> bytes = as_bytes_view(message);
        if (bytes.size() > 0xffff)
            return false;
        std::string one;
        one.push_back(static_cast<char>(bytes.size() >> 8));
        one.push_back(static_cast<char>(bytes.size() & 0xff));
        one.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        if (!s.sender.send(s.as_message(one), to))
            return false;
        s.counters.count(bytes.size());
        return true;
    }

    bool ping() { return s_->is_open.load(std::memory_order_acquire) && s_->sender.ping(); }

    // The transport's, with messages and bytes counted a message, not a pack
    transport_statistics statistics() const
    {
        transport_statistics all = s_->sender.statistics();
        const transport_statistics mine = s_->counters.read(0);
        all.messages = mine.messages;
        all.bytes = mine.bytes;
        all.last = mine.last;
        all.dropped += s_->lost.load(std::memory_order_relaxed);
        return all;
    }
    std::vector<transport_peer> peers() const { return s_->sender.peers(); }
    std::string error() const { return std::string(s_->sender.error()); }
    transport_subscription connect_events(transport_event_slot slot) { return s_->sender.connect_events(std::move(slot)); }

    // Packs handed to the transport so far
    std::uint64_t packs() const noexcept { return s_->packs.load(std::memory_order_relaxed); }
    Sender& transport() noexcept { return s_->sender; }
    const Sender& transport() const noexcept { return s_->sender; }

    ~packed_sender()
    {
        if (s_)
            close();
    }
    packed_sender(packed_sender&&) noexcept = default;
    packed_sender& operator=(packed_sender&& other) noexcept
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
        state(Sender snd, packed_options o) : options(std::move(o)), sender(std::move(snd)) { pack.reserve(options.largest); }

        packed_options options;
        std::mutex m;                          // the pack
        std::string pack;
        std::uint32_t packed = 0;              // messages in it
        std::chrono::steady_clock::time_point since{};
        std::condition_variable waiting;
        std::atomic<bool> is_open{false};
        std::atomic<bool> stop{false};
        std::atomic<std::uint64_t> packs{0};
        std::atomic<std::uint64_t> lost{0};
        transport_counters counters;
        Sender sender;
        placed_thread thread;                  // last: it stops before the transport it sends through goes

        message_type as_message(const std::string& bytes) const
        {
            return from_bytes_view<message_type>(
                std::span<const std::byte>(reinterpret_cast<const std::byte*>(bytes.data()), bytes.size()));
        }

        void append(std::span<const std::byte> bytes)
        {
            pack.push_back(static_cast<char>(bytes.size() >> 8));
            pack.push_back(static_cast<char>(bytes.size() & 0xff));
            pack.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            ++packed;
        }

        // Under the lock. A pack the transport refuses is gone: its messages are counted as dropped.
        bool send_pack()
        {
            const bool went = sender.broadcast(as_message(pack));
            if (went)
                packs.fetch_add(1, std::memory_order_relaxed);
            else
                lost.fetch_add(packed, std::memory_order_relaxed);
            pack.clear();
            packed = 0;
            return went;
        }

        void linger()
        {
            std::unique_lock<std::mutex> lock(m);
            while (!stop.load(std::memory_order_acquire)) {
                if (pack.empty()) {
                    waiting.wait_for(lock, std::chrono::milliseconds(50));
                    continue;
                }
                const auto due = since + options.linger;
                if (std::chrono::steady_clock::now() >= due)
                    send_pack();
                else
                    waiting.wait_until(lock, due);
            }
        }
    };

    std::unique_ptr<state> s_;
};

template <typename Sender>
packed_sender(Sender) -> packed_sender<Sender>;
template <typename Sender>
packed_sender(Sender, packed_options) -> packed_sender<Sender>;

// ------------------------------------------------------------------ the receiving side, with no erasure
//
// A handler for a transport's receiver that takes each pack apart and calls `F` once a message. Events go to `F`
// too if it takes them. malformed() counts what arrived and was not a pack.
template <typename F>
class unpacking_handler
{
public:
    explicit unpacking_handler(F f) : f_(std::move(f)), malformed_(std::make_shared<std::atomic<std::uint64_t>>(0)) {}

    template <transport_message S>
    void operator()(const S& pack, const peer_address& from)
    {
        const bool whole = detail::unpack(as_bytes_view(pack), [&](std::span<const std::byte> one) {
            const S message = from_bytes_view<S>(one);
            f_(message, from);
        });
        if (!whole)
            malformed_->fetch_add(1, std::memory_order_relaxed);
    }

    void operator()(const transport_event& event)
        requires transport_event_handler<F>
    {
        f_(event);
    }

    std::uint64_t malformed() const noexcept { return malformed_->load(std::memory_order_relaxed); }
    F& function() noexcept { return f_; }

private:
    F f_;
    std::shared_ptr<std::atomic<std::uint64_t>> malformed_;     // shared: the count is readable from a copy
};

template <typename F>
unpacking_handler<F> unpacked(F f)
{
    return unpacking_handler<F>(std::move(f));
}

// ------------------------------------------------------------------ the receiving side, as a transport
//
// Around any receiver: each pack it delivers is taken apart, and the handler and the slots here get the messages.
// statistics() counts the messages.
template <typename Receiver, typename Handler = no_transport_handler>
    requires transport_receiver_like<Receiver, typename Receiver::message_type> &&
             transport_handler<Handler, typename Receiver::message_type>
class packed_receiver
{
public:
    using message_type = typename Receiver::message_type;
    using slot_type = transport_slot<message_type>;

    explicit packed_receiver(Receiver receiver, Handler handler = Handler{})
        : s_(std::make_unique<state>(std::move(receiver), std::move(handler)))
    {
        state* self = s_.get();
        s_->feed = s_->receiver.connect([self](const message_type& pack, const peer_address& from) {
            const bool slots = self->slotted.load(std::memory_order_acquire);
            const bool whole = detail::unpack(as_bytes_view(pack), [&](std::span<const std::byte> one) {
                self->counters.count(one.size());
                const message_type message = from_bytes_view<message_type>(one);
                self->handler(message, from);
                if (slots)
                    self->messages(message, from);
            });
            if (!whole)
                self->malformed.fetch_add(1, std::memory_order_relaxed);
        });
    }

    bool open()
    {
        s_->counters.open();
        return s_->receiver.open();
    }
    void close() { s_->receiver.close(); }

    transport_subscription connect(slot_type slot)
    {
        s_->slotted.store(true, std::memory_order_release);
        return detail::as_subscription(s_->messages.connect(std::move(slot)));
    }
    transport_subscription connect_events(transport_event_slot slot) { return s_->receiver.connect_events(std::move(slot)); }

    transport_statistics statistics() const
    {
        transport_statistics all = s_->receiver.statistics();
        const transport_statistics mine = s_->counters.read(0);
        all.messages = mine.messages;
        all.bytes = mine.bytes;
        all.last = mine.messages != 0 ? mine.last : all.opened;
        all.dropped += s_->malformed.load(std::memory_order_relaxed);
        return all;
    }
    std::vector<transport_peer> peers() const { return s_->receiver.peers(); }
    std::string error() const { return std::string(s_->receiver.error()); }

    std::uint64_t malformed() const noexcept { return s_->malformed.load(std::memory_order_relaxed); }
    Receiver& transport() noexcept { return s_->receiver; }
    const Receiver& transport() const noexcept { return s_->receiver; }
    Handler& handler() noexcept { return s_->handler; }

    ~packed_receiver()
    {
        if (s_)
            close();
    }
    packed_receiver(packed_receiver&&) noexcept = default;
    packed_receiver& operator=(packed_receiver&& other) noexcept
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
        state(Receiver r, Handler h) : handler(std::move(h)), receiver(std::move(r)) {}

        Handler handler;
        moveable_signal<const message_type&, const peer_address&> messages;
        std::atomic<bool> slotted{false};
        std::atomic<std::uint64_t> malformed{0};
        transport_counters counters;
        transport_subscription feed;
        Receiver receiver;                     // last: its thread stops before what its slot uses goes
    };

    std::unique_ptr<state> s_;
};

template <typename Receiver>
packed_receiver(Receiver) -> packed_receiver<Receiver, no_transport_handler>;
template <typename Receiver, typename Handler>
packed_receiver(Receiver, Handler) -> packed_receiver<Receiver, Handler>;

} // namespace net
} // namespace snicholls

#endif // SNICHOLLS_HAS_MESSAGE_TRANSPORTS
#endif /* net_packed_messages_hpp */
