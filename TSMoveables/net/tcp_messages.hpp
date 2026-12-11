//
//  net/tcp_messages.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - messages over TCP: a publisher its subscribers connect to
//
//      // a few lines: publish on a port, and subscribe to it
//      auto quotes = net::tcp_publish("0.0.0.0:31338");
//      quotes.broadcast("AUDUSD 0.6512 0.6514");        // to every subscriber connected now
//      quotes.statistics().connections;                 // how many that is
//
//      auto feed = net::tcp_subscribe("10.0.0.5:31338", [](std::string_view message, const peer_address& from) {
//          std::cout << message << "\n";
//      });                                              // connected, or error() says why
//
//  The models of core's message_transport contract over net/tcp.hpp: the same contract as net/udp_messages.hpp,
//  for when every message must arrive and in order, or the network carries no multicast.
//
//  TCP is a stream of bytes, so each message travels behind its length: four bytes, most significant first. Two
//  lengths no message can have are the heartbeat: a ping and its answer, each followed by the time the ping was
//  sent. That is all the framing there is.
//
//  ------------------------------------------------------------------------ what it costs, and what it keeps
//
//  broadcast() writes to each subscriber's socket from the thread that calls it: one system call a subscriber,
//  and nothing waits for another thread to wake, which is the largest cost a send can have. It takes a short lock
//  on the list of subscribers and one on each socket, and copies nothing when the kernel takes the whole message.
//
//  It never waits for a subscriber. What the kernel will not take is kept and written by the sender's own loop
//  thread when there is room, so a message is never cut; a subscriber with more than
//  tcp_sender_options::connection.write_high_water waiting does not get the next message, which is counted in
//  statistics().dropped. A subscriber that misses messages still has every message it did get whole and in order.
//  The loop thread also accepts subscribers, reads their answers to pings, and keeps the heartbeat.
//
//  TCP_NODELAY is set on both ends, so a message leaves when it is sent and is not held to be joined to the next.
//
//  The receiver has one thread, placed where its options say, reading with a deadline so close() is prompt; with
//  spin it does not sleep between messages, which takes a core and gives back the wake-up. Each
//  message goes first to the handler it was built with, called directly, then to any slots. When the publisher
//  goes away it is told `lost`, statistics().connections reads 0 and seconds_since_heard() grows: it does not
//  reconnect by itself.
//
//  --------------------------------------------------------------------------------------------- heartbeats
//
//  ping() asks every subscriber to answer; each answer gives that subscriber's last_seen and round trip in
//  peers(), and the subscriber's view of the publisher is refreshed by the ping. With
//  tcp_sender_options::heartbeat the publisher pings at that interval and closes a subscriber that has not
//  answered for lost_after, reporting it lost: a connection can stay open for hours after the machine at the
//  other end has gone, and only a heartbeat finds that out.
//
//  Both ends are moveable. C++20, on snicholls-core.
//

#ifndef net_tcp_messages_hpp
#define net_tcp_messages_hpp

#include "message_peer.hpp"

#if SNICHOLLS_HAS_TCP && SNICHOLLS_HAS_EVENT_LOOP
#define SNICHOLLS_HAS_TCP_MESSAGES 1

#include "../concurrent/thread_placement.hpp"

#include <string_view>

namespace snicholls {
namespace net {

namespace detail {

// A frame: four bytes of length, most significant first, then the message. Two lengths no message has are the
// heartbeat, each followed by eight bytes: the time the ping was sent.
constexpr std::uint32_t frame_ping = 0xffffffffu;
constexpr std::uint32_t frame_pong = 0xfffffffeu;

inline void frame_length(char* out, std::uint32_t n) noexcept
{
    out[0] = static_cast<char>((n >> 24) & 0xff);
    out[1] = static_cast<char>((n >> 16) & 0xff);
    out[2] = static_cast<char>((n >> 8) & 0xff);
    out[3] = static_cast<char>(n & 0xff);
}

inline std::uint32_t frame_length(const char* in) noexcept
{
    const auto* b = reinterpret_cast<const unsigned char*>(in);
    return (std::uint32_t(b[0]) << 24) | (std::uint32_t(b[1]) << 16) | (std::uint32_t(b[2]) << 8) | std::uint32_t(b[3]);
}

inline std::string heartbeat_frame(std::uint32_t which, std::int64_t sent)
{
    std::string frame(12, '\0');
    frame_length(&frame[0], which);
    std::memcpy(&frame[4], &sent, sizeof sent);
    return frame;
}

inline void no_delay(int fd) noexcept
{
    const int on = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
}

} // namespace detail

struct tcp_sender_options {
    std::string host = "0.0.0.0";   // the local address to listen on
    std::uint16_t port = 0;         // 0: the kernel chooses, and port() says which
    int backlog = 128;
    tcp_conn_config connection;     // write_high_water: how far behind a subscriber may fall before it misses
    thread_placement placement;     // the writing thread's name, cores and priority
    std::chrono::milliseconds heartbeat{0};             // ping every subscriber this often; 0: only ping()
    std::chrono::milliseconds lost_after{0};            // with heartbeat: close a subscriber silent this long;
                                                        // 0: three heartbeats
};

template <transport_message S = std::string_view>
class tcp_sender
{
public:
    using message_type = S;

    explicit tcp_sender(tcp_sender_options options) : s_(std::make_shared<state>(std::move(options))) {}

    bool open()
    {
        state& s = *s_;
        if (s.thread.joinable())
            return true;
        tcp_listener listener = tcp_listener::bind(s.options.host, s.options.port, s.options.backlog, &s.error);
        if (!listener.valid())
            return false;
        s.port = listener.port();
        s.listen_fd = listener.release();
        detail::set_nonblocking(s.listen_fd, true);
        std::weak_ptr<state> weak = s_;
        s.listening = s.loop.watch(s.listen_fd, fd_interest::read);
        s.listening.on_readable([weak] {
            if (auto live = weak.lock())
                live->accept_ready(weak);
        });
        if (s.options.heartbeat.count() > 0) {
            s.beat = s.loop.every(s.options.heartbeat);
            s.beat.on_fire([weak] {
                if (auto live = weak.lock())
                    live->heartbeat();
            });
        }
        s.counters.open();
        s.is_open.store(true, std::memory_order_release);
        s.events(transport_event{transport_event_kind::opened, {}, {}});
        s.thread = placed_thread(s.options.placement, [state = s_.get()] { state->loop.run(); });
        return true;
    }

    void close()
    {
        state& s = *s_;
        const bool was_open = s.is_open.exchange(false, std::memory_order_acq_rel);
        if (s.thread.joinable()) {
            s.loop.post([state = s_.get()] {
                state->beat.cancel();
                state->listening.reset();
                if (state->listen_fd >= 0) {
                    ::close(state->listen_fd);
                    state->listen_fd = -1;
                }
                std::vector<sub_ptr> all;
                {
                    std::lock_guard<std::mutex> lock(state->m);
                    all.swap(state->subscribers);
                }
                for (const sub_ptr& sub : all)
                    state->hang_up(*sub);
                state->loop.stop();
            });
            s.thread.join();
        }
        if (was_open)
            s.events(transport_event{transport_event_kind::closed, {}, {}});
    }

    // To every subscriber connected now, written from this thread: nothing waits for another thread to wake.
    // false: closed, or there was nobody, or nobody took it.
    bool broadcast(const S& message)
    {
        state& s = *s_;
        if (!s.is_open.load(std::memory_order_acquire))
            return false;
        const std::span<const std::byte> bytes = as_bytes_view(message);
        char length[4];
        detail::frame_length(length, static_cast<std::uint32_t>(bytes.size()));
        std::size_t took = 0;
        std::size_t missed = 0;
        {
            std::lock_guard<std::mutex> lock(s.m);
            for (const sub_ptr& sub : s.subscribers) {
                if (s.write(*sub, length, sizeof length, bytes.data(), bytes.size())) {
                    ++took;
                    ++sub->peer.messages;
                    sub->peer.bytes += bytes.size();
                } else {
                    ++missed;
                }
            }
        }
        if (missed != 0)
            s.counters.drop(missed);
        if (took == 0)
            return false;
        s.counters.count(bytes.size());
        return true;
    }

    // To one subscriber, named as peers() names it
    bool send(const S& message, const peer_address& to)
    {
        state& s = *s_;
        if (!s.is_open.load(std::memory_order_acquire))
            return false;
        const std::span<const std::byte> bytes = as_bytes_view(message);
        char length[4];
        detail::frame_length(length, static_cast<std::uint32_t>(bytes.size()));
        {
            std::lock_guard<std::mutex> lock(s.m);
            for (const sub_ptr& sub : s.subscribers) {
                if (sub->peer.address != to)
                    continue;
                if (!s.write(*sub, length, sizeof length, bytes.data(), bytes.size())) {
                    s.counters.drop();
                    return false;
                }
                ++sub->peer.messages;
                sub->peer.bytes += bytes.size();
                s.counters.count(bytes.size());
                return true;
            }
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

    // Each subscriber connected now: what it has been sent, when it last answered, and the round trip
    std::vector<transport_peer> peers() const
    {
        std::vector<transport_peer> out;
        std::lock_guard<std::mutex> lock(s_->m);
        out.reserve(s_->subscribers.size());
        for (const sub_ptr& sub : s_->subscribers)
            out.push_back(sub->peer);
        return out;
    }

    std::string error() const { return s_->error; }

    transport_subscription connect_events(transport_event_slot slot)
    {
        return detail::as_subscription(s_->events.connect(std::move(slot)));
    }

    std::uint16_t port() const noexcept { return s_->port; }
    placement_report placement() const { return s_->thread.report(); }
    const tcp_sender_options& options() const noexcept { return s_->options; }

    ~tcp_sender()
    {
        if (s_)
            close();
    }
    tcp_sender(tcp_sender&&) noexcept = default;
    tcp_sender& operator=(tcp_sender&& other) noexcept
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
        transport_peer peer;                   // under the list's mutex
        bool lost = false;                     // under the list's mutex
        std::mutex w;                          // the descriptor, and what is waiting to be written to it
        int fd = -1;
        std::string backlog;                   // bytes taken and not yet written
        bool watching_writable = false;
        event_loop::fd_watch watch;            // the loop's thread only
        std::string in;                        // the loop's thread only
    };
    using sub_ptr = std::shared_ptr<subscriber>;

    struct state : std::enable_shared_from_this<state> {
        explicit state(tcp_sender_options o) : options(std::move(o)) {}

        tcp_sender_options options;
        event_loop loop;
        int listen_fd = -1;
        std::uint16_t port = 0;
        event_loop::fd_watch listening;
        event_loop::timer beat;
        std::atomic<bool> is_open{false};
        transport_counters counters;
        moveable_signal<const transport_event&> events;
        mutable std::mutex m;                  // the list of subscribers; no slot is called while it is held
        std::vector<sub_ptr> subscribers;
        std::string error;
        placed_thread thread;                  // last: it stops before anything it uses goes

        ~state()
        {
            if (listen_fd >= 0)
                ::close(listen_fd);
            for (const sub_ptr& sub : subscribers)
                if (sub->fd >= 0)
                    ::close(sub->fd);
        }

        static int flags() noexcept
        {
#if defined(MSG_NOSIGNAL)
            return MSG_DONTWAIT | MSG_NOSIGNAL;
#else
            return MSG_DONTWAIT;
#endif
        }

        // One frame, of one or two parts, to one subscriber, from whichever thread calls. Written now if nothing
        // is waiting; what the kernel does not take waits for the loop to write it, so a frame is never cut.
        // false: the subscriber has fallen write_high_water behind, or is gone, and none of it was taken.
        bool write(subscriber& sub, const void* head, std::size_t head_size, const void* body, std::size_t body_size)
        {
            std::lock_guard<std::mutex> lock(sub.w);
            if (sub.fd < 0)
                return false;
            const std::size_t total = head_size + body_size;
            std::size_t went = 0;
            if (sub.backlog.empty()) {
                iovec parts[2];
                parts[0].iov_base = const_cast<void*>(head);
                parts[0].iov_len = head_size;
                parts[1].iov_base = const_cast<void*>(body);
                parts[1].iov_len = body_size;
                msghdr message{};
                message.msg_iov = parts;
                message.msg_iovlen = body_size != 0 ? 2 : 1;
                const ssize_t n = ::sendmsg(sub.fd, &message, flags());
                if (n == static_cast<ssize_t>(total))
                    return true;
                if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
                    return false;                       // broken: the loop is about to find out and remove it
                went = n > 0 ? static_cast<std::size_t>(n) : 0;
            } else if (sub.backlog.size() + total > options.connection.write_high_water) {
                return false;
            }
            if (went < head_size) {
                sub.backlog.append(static_cast<const char*>(head) + went, head_size - went);
                sub.backlog.append(static_cast<const char*>(body), body_size);
            } else {
                sub.backlog.append(static_cast<const char*>(body) + (went - head_size), body_size - (went - head_size));
            }
            if (!sub.watching_writable) {
                sub.watching_writable = true;
                std::weak_ptr<state> weak = this->weak_from_this();
                subscriber* raw = &sub;
                loop.post([weak, raw] {
                    if (auto live = weak.lock())
                        if (live->known(raw) && raw->watch)
                            raw->watch.set_interest(fd_interest::read_write);
                });
            }
            return true;
        }

        bool known(const subscriber* raw) const
        {
            std::lock_guard<std::mutex> lock(m);
            for (const sub_ptr& sub : subscribers)
                if (sub.get() == raw)
                    return true;
            return false;
        }

        // The loop's thread: the kernel has room again
        void writable(subscriber& sub)
        {
            std::lock_guard<std::mutex> lock(sub.w);
            while (sub.fd >= 0 && !sub.backlog.empty()) {
                const ssize_t n = ::send(sub.fd, sub.backlog.data(), sub.backlog.size(), flags());
                if (n <= 0)
                    break;
                sub.backlog.erase(0, static_cast<std::size_t>(n));
            }
            if (sub.backlog.empty() && sub.watching_writable) {
                sub.watching_writable = false;
                if (sub.watch)
                    sub.watch.set_interest(fd_interest::read);
            }
        }

        bool ping_all()
        {
            const std::string frame = detail::heartbeat_frame(detail::frame_ping, detail::steady_nanoseconds());
            std::size_t asked = 0;
            {
                std::lock_guard<std::mutex> lock(m);
                for (const sub_ptr& sub : subscribers)
                    asked += write(*sub, frame.data(), frame.size(), nullptr, 0) ? 1 : 0;
            }
            if (asked != 0)
                counters.ping(asked);
            return asked != 0;
        }

        // The loop's thread, every heartbeat: drop whoever has stopped answering, then ask again
        void heartbeat()
        {
            const auto limit = options.lost_after.count() > 0 ? options.lost_after : options.heartbeat * 3;
            const auto cutoff = transport_counters::clock::now() - limit;
            std::vector<sub_ptr> gone;
            {
                std::lock_guard<std::mutex> lock(m);
                for (const sub_ptr& sub : subscribers)
                    if (sub->peer.last_seen < cutoff && !sub->lost) {
                        sub->lost = true;
                        gone.push_back(sub);
                    }
            }
            for (const sub_ptr& sub : gone)
                drop(sub, "no answer to a ping");
            ping_all();
        }

        // The loop's thread
        void accept_ready(const std::weak_ptr<state>& weak)
        {
            for (;;) {
                const int fd = ::accept(listen_fd, nullptr, nullptr);
                if (fd < 0) {
                    if (errno == EINTR)
                        continue;
                    return;
                }
                detail::set_nonblocking(fd, true);
                detail::no_delay(fd);
#if defined(SO_NOSIGPIPE)
                const int on = 1;
                ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
                auto sub = std::make_shared<subscriber>();
                sub->fd = fd;
                sub->peer.address = to_peer_address(peer_of(fd));
                sub->peer.last_seen = transport_counters::clock::now();
                sub->watch = loop.watch(fd, fd_interest::read);
                std::weak_ptr<subscriber> one = sub;
                sub->watch.on_readable([weak, one] {
                    auto live = weak.lock();
                    auto who = one.lock();
                    if (live && who)
                        live->readable(who);
                });
                sub->watch.on_writable([weak, one] {
                    auto live = weak.lock();
                    auto who = one.lock();
                    if (live && who)
                        live->writable(*who);
                });
                sub->watch.on_error([weak, one] {
                    auto live = weak.lock();
                    auto who = one.lock();
                    if (live && who)
                        live->drop(who, nullptr);
                });
                {
                    std::lock_guard<std::mutex> lock(m);
                    subscribers.push_back(sub);
                }
                events(transport_event{transport_event_kind::peer_joined, sub->peer.address, {}});
            }
        }

        // The loop's thread. What a subscriber sends: answers to pings. Anything else is not understood.
        void readable(const sub_ptr& sub)
        {
            char buffer[4096];
            for (;;) {
                const ssize_t n = ::recv(sub->fd, buffer, sizeof buffer, 0);
                if (n > 0) {
                    sub->in.append(buffer, static_cast<std::size_t>(n));
                    if (static_cast<std::size_t>(n) < sizeof buffer)
                        break;
                    continue;
                }
                if (n < 0 && errno == EINTR)
                    continue;
                if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                    break;
                return drop(sub, nullptr);              // it closed, or the connection failed
            }
            std::size_t at = 0;
            std::size_t answered = 0;
            const auto now = transport_counters::clock::now();
            while (sub->in.size() - at >= 12 && detail::frame_length(sub->in.data() + at) == detail::frame_pong) {
                std::int64_t sent = 0;
                std::memcpy(&sent, sub->in.data() + at + 4, sizeof sent);
                const std::int64_t took = detail::steady_nanoseconds() - sent;
                {
                    std::lock_guard<std::mutex> lock(m);
                    sub->peer.last_seen = now;
                    sub->peer.round_trip = std::chrono::nanoseconds(took > 0 ? took : 1);
                }
                at += 12;
                ++answered;
            }
            if (sub->in.size() - at >= 4 && detail::frame_length(sub->in.data() + at) != detail::frame_pong)
                sub->in.clear();
            else
                sub->in.erase(0, at);
            if (answered != 0) {
                counters.pong(answered);
                counters.heard(now);
                events(transport_event{transport_event_kind::pong, sub->peer.address, {}});
            }
        }

        // The loop's thread: stop watching and close. Under the write lock, so no thread is writing to the
        // descriptor as it closes, and none writes to it after.
        void hang_up(subscriber& sub)
        {
            sub.watch.reset();
            std::lock_guard<std::mutex> lock(sub.w);
            if (sub.fd >= 0) {
                ::close(sub.fd);
                sub.fd = -1;
            }
            sub.backlog.clear();
        }

        // The loop's thread: a subscriber has gone, or is being let go because it stopped answering
        void drop(const sub_ptr& sub, const char* lost_because)
        {
            bool found = false;
            {
                std::lock_guard<std::mutex> lock(m);
                for (std::size_t i = 0; i != subscribers.size(); ++i)
                    if (subscribers[i] == sub) {
                        subscribers.erase(subscribers.begin() + static_cast<std::ptrdiff_t>(i));
                        found = true;
                        break;
                    }
            }
            hang_up(*sub);
            if (!found || !is_open.load(std::memory_order_acquire))
                return;
            if (lost_because != nullptr)
                events(transport_event{transport_event_kind::lost, sub->peer.address, lost_because});
            else
                events(transport_event{transport_event_kind::peer_left, sub->peer.address, {}});
        }
    };

    std::shared_ptr<state> s_;
};

struct tcp_receiver_options {
    std::string host = "127.0.0.1";
    std::uint16_t port = 0;
    ip_version version = ip_version::any;               // force IPv4 or IPv6 when the host is a name
    std::chrono::milliseconds connect_timeout{2000};
    thread_placement placement;                         // the receiving thread's name, cores and priority
    bool spin = false;                                  // never sleep between messages: a core for the lowest latency
    std::chrono::milliseconds wake{50};                 // without spin: how often the thread looks at close()
    std::size_t largest_message = 16u * 1024 * 1024;    // a longer one is a broken stream: the connection closes
    std::chrono::milliseconds silent_after{0};          // nothing at all heard for this long: the feed is lost; 0: off
    bool answer_pings = true;
};

template <transport_message S = std::string_view, transport_handler<S> Handler = no_transport_handler>
class tcp_receiver
{
public:
    using message_type = S;
    using slot_type = transport_slot<S>;

    explicit tcp_receiver(tcp_receiver_options options, Handler handler = Handler{})
        : s_(std::make_unique<state>(std::move(options), std::move(handler)))
    {
    }

    // Connects, which can wait as long as connect_timeout: call it through nonblocking() where that matters
    bool open()
    {
        state& s = *s_;
        if (s.thread.joinable())
            return true;
        s.stream = tcp_stream::connect(s.options.host, s.options.port, s.options.connect_timeout, &s.error,
                                       family_of(s.options.version));
        if (!s.stream.valid())
            return false;
        s.stream.set_nodelay(true);
        s.publisher = to_peer_address(peer_of(s.stream.fd()));
        s.counters.open();
        s.connected.store(true, std::memory_order_release);
        s.stop.store(false, std::memory_order_release);
        s.is_open.store(true, std::memory_order_release);
        s.tell(transport_event{transport_event_kind::opened, s.publisher, {}});
        s.thread = placed_thread(s.options.placement, [state = s_.get()] { state->run(); });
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

    transport_subscription connect(slot_type slot)
    {
        s_->slotted.store(true, std::memory_order_release);
        return detail::as_subscription(s_->messages.connect(std::move(slot)));
    }

    transport_subscription connect_events(transport_event_slot slot)
    {
        return detail::as_subscription(s_->events.connect(std::move(slot)));
    }

    transport_statistics statistics() const
    {
        return s_->counters.read(s_->connected.load(std::memory_order_acquire) ? 1 : 0);
    }

    // The publisher, with what has come from it and when anything last did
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
    const tcp_receiver_options& options() const noexcept { return s_->options; }

    ~tcp_receiver()
    {
        if (s_)
            close();
    }
    tcp_receiver(tcp_receiver&&) noexcept = default;
    tcp_receiver& operator=(tcp_receiver&& other) noexcept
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
        state(tcp_receiver_options o, Handler h) : options(std::move(o)), handler(std::move(h)) {}

        tcp_receiver_options options;
        Handler handler;
        tcp_stream stream;
        peer_address publisher;
        moveable_signal<const S&, const peer_address&> messages;
        moveable_signal<const transport_event&> events;
        std::atomic<bool> slotted{false};
        transport_counters counters;
        std::atomic<bool> connected{false};
        std::atomic<bool> is_open{false};
        std::atomic<bool> stop{false};
        std::string error;
        placed_thread thread;

        void tell(const transport_event& event)
        {
            notify_transport_handler(handler, event);
            events(event);
        }

        void gone(const char* why)
        {
            connected.store(false, std::memory_order_release);
            if (!stop.load(std::memory_order_acquire))
                tell(transport_event{transport_event_kind::lost, publisher, why});
        }

        void run()
        {
            std::vector<char> in(64u * 1024);
            std::size_t have = 0;
            bool silent = false;
            std::uint32_t idle = 0;
            while (!stop.load(std::memory_order_acquire)) {
                if (have == in.size())
                    in.resize(in.size() * 2);
                const std::ptrdiff_t n = stream.read(in.data() + have, in.size() - have,
                                                     options.spin ? std::chrono::milliseconds(0) : options.wake);
                if (n < 0 && errno == ETIMEDOUT) {
                    if (options.spin && (++idle & 0xfffu) != 0)
                        continue;                       // a look at the clock now and then, not on every turn
                    if (options.silent_after.count() > 0 && !silent &&
                        counters.read(0).seconds_since_heard() * 1000.0 > double(options.silent_after.count())) {
                        silent = true;
                        tell(transport_event{transport_event_kind::lost, publisher, "nothing heard"});
                    }
                    continue;
                }
                if (n <= 0)
                    return gone(n == 0 ? "the publisher closed the connection" : "the connection failed");
                silent = false;
                counters.heard();
                have += static_cast<std::size_t>(n);
                std::size_t at = 0;
                while (have - at >= 4 && !stop.load(std::memory_order_acquire)) {
                    const std::uint32_t size = detail::frame_length(in.data() + at);
                    if (size == detail::frame_ping || size == detail::frame_pong) {
                        if (have - at < 12)
                            break;
                        if (size == detail::frame_ping) {
                            counters.ping();
                            if (options.answer_pings) {
                                char answer[12];
                                detail::frame_length(answer, detail::frame_pong);
                                std::memcpy(answer + 4, in.data() + at + 4, 8);
                                if (stream.write_all(answer, sizeof answer, std::chrono::milliseconds(1000)))
                                    counters.pong();
                            }
                            tell(transport_event{transport_event_kind::ping, publisher, {}});
                        }
                        at += 12;
                        continue;
                    }
                    if (size > options.largest_message) {
                        counters.drop();
                        tell(transport_event{transport_event_kind::error, publisher, "a message longer than largest_message"});
                        return gone("the stream is broken");
                    }
                    if (have - at - 4 < size) {
                        if (in.size() < std::size_t(size) + 4 && at == 0)
                            in.resize(std::size_t(size) + 4);
                        break;
                    }
                    counters.count(size);
                    const S message = from_bytes_view<S>(
                        std::span<const std::byte>(reinterpret_cast<const std::byte*>(in.data() + at + 4), size));
                    handler(message, publisher);
                    if (slotted.load(std::memory_order_acquire))
                        messages(message, publisher);
                    at += 4 + std::size_t(size);
                }
                if (at != 0) {
                    std::memmove(in.data(), in.data() + at, have - at);
                    have -= at;
                }
            }
            connected.store(false, std::memory_order_release);
        }
    };

    std::unique_ptr<state> s_;
};

template <typename Handler>
tcp_receiver(tcp_receiver_options, Handler) -> tcp_receiver<std::string_view, Handler>;

// ------------------------------------------------------------------------------------- in a few lines
//
// Both come back open; if one could not be, error() says why. tcp_subscribe connects before it returns, which
// can wait: where that matters, build a tcp_receiver and open it through nonblocking().

inline tcp_sender<> tcp_publish(const std::string& on)
{
    tcp_sender_options options;
    const std::size_t colon = on.rfind(':');
    const endpoint where = endpoint::parse(on);
    if (where.valid() && colon != std::string::npos) {
        options.host = where.address();
        options.port = where.port();
    }
    tcp_sender<> out(std::move(options));
    out.open();
    return out;
}

template <typename Handler>
tcp_receiver<std::string_view, Handler> tcp_subscribe(const std::string& to, Handler handler,
                                                      ip_version version = ip_version::any)
{
    tcp_receiver_options options;
    const std::size_t colon = to.rfind(':');
    if (colon != std::string::npos) {
        options.host = to.substr(0, colon);
        if (options.host.size() >= 2 && options.host.front() == '[' && options.host.back() == ']')
            options.host = options.host.substr(1, options.host.size() - 2);
        options.port = endpoint::parse(to, version).port();
    }
    options.version = version;
    tcp_receiver<std::string_view, Handler> in(std::move(options), std::move(handler));
    in.open();
    return in;
}

static_assert(transport_sender_like<tcp_sender<std::string_view>, std::string_view>);
static_assert(transport_receiver_like<tcp_receiver<std::string_view>, std::string_view>);

} // namespace net
} // namespace snicholls

#else
#define SNICHOLLS_HAS_TCP_MESSAGES 0
#endif

#endif /* net_tcp_messages_hpp */
