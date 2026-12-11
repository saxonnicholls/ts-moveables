//
//  net/buffered_messages.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - a queue between a transport and the code that uses it, on either side
//
//      // a slow handler never makes the socket drop: the socket's thread only queues, another thread handles
//      net::buffered_receiver feed(net::udp_receiver<>(from), {.capacity = 65536},
//                                  [&](std::string_view message, const peer_address&) { slow_work(message); });
//
//      // quotes: when the consumer falls behind, the latest price of each instrument is what it gets next
//      net::buffer_options latest;
//      latest.when_full = net::buffer_policy::keep_latest;
//      latest.key = [](std::span<const std::byte> m) { return instrument_of(m); };
//      net::buffered_receiver quotes(net::udp_receiver<>(from), latest, on_quote);
//
//      // the publishing thread never makes a system call: it queues, and one thread sends
//      net::buffered_sender out(net::udp_sender<>(to), {.capacity = 4096});
//      out.broadcast(bytes);              // false: the queue is full, and nothing was taken (policy refuse)
//
//  Both are themselves models of core's message_transport contract, so a buffer goes anywhere a transport goes,
//  around any transport: UDP, TCP, WebSocket, the in-memory one, or another buffer.
//
//  ---------------------------------------------------------------------------- what happens when it is full
//
//  That is the decision that matters, and it depends on what the messages are:
//
//      refuse        the new message is not taken. A sender's broadcast() returns false and the caller decides;
//                    a receiver counts it as dropped. For orders and fills: nothing already accepted is ever lost.
//      drop_oldest   the oldest queued message makes room. For a stream where recent matters more than complete.
//      keep_latest   one queued message per key: a newer one with the same key replaces it where it waits, so the
//                    queue never holds more than one per key and is never full of stale ones. For quotes, the key
//                    is the instrument. Needs buffer_options::key.
//
//  The queue is full at buffer_options::capacity messages or at max_bytes of them (1 GiB unless you say), whichever
//  comes first. buffered() says how deep it is in messages and in bytes, how deep it has been, and how many
//  messages each policy cost; statistics() has the depth too.
//
//  --------------------------------------------------------------------------------------------- the queues
//
//  The library's own, chosen by what the policy needs: refuse with one producer (a receiver) is a circular_buffer,
//  one producer and one consumer with no lock; refuse with many producers (a sender) and drop_oldest are an
//  mpmc_queue, no lock either; keep_latest is a table under one short mutex, because replacing a value where it
//  waits is not something a lock-free queue does.
//
//  The consuming thread sleeps when the queue is empty and is woken by the next message; with spin it does not
//  sleep, which takes a core and gives back the wake-up. A message is copied once, into the queue.
//
//  close() delivers what is still queued, then stops. Both are moveable. C++20, on snicholls-core.
//

#ifndef net_buffered_messages_hpp
#define net_buffered_messages_hpp

#include "message_peer.hpp"

#if SNICHOLLS_HAS_MESSAGE_TRANSPORTS

#include "../concurrent/circular_buffer.hpp"
#include "../concurrent/mpmc_queue.hpp"
#include "../concurrent/thread_placement.hpp"
#include "../utils/cpu_relax.hpp"

#include <condition_variable>
#include <deque>
#include <span>
#include <unordered_map>

namespace snicholls {
namespace net {

// The policy and the statistics are core's, part of the contract: the same words for every buffered transport
using buffer_policy = transport_buffer_policy;
using buffer_statistics = transport_buffer_statistics;

struct buffer_options {
    std::size_t capacity = 4096;                        // messages; rounded up to a power of two
    std::uint64_t max_bytes = std::uint64_t(1) << 30;   // and bytes: 1 GiB. Whichever is reached first is "full"
    buffer_policy when_full = buffer_policy::refuse;
    // keep_latest: which queued message a new one replaces. Messages with the same key are the same thing, newer.
    std::function<std::uint64_t(std::span<const std::byte>)> key;
    thread_placement placement;                         // the consuming thread's name, cores and priority
    bool spin = false;                                  // never sleep on an empty queue
    std::chrono::milliseconds wake{50};                 // asleep: how often the thread looks at close()
};

namespace detail {

struct buffered_item {
    std::string bytes;
    peer_address peer;      // a receiver: who sent it. A sender: who it is for, when directed.
    bool directed = false;
};

inline std::size_t power_of_two(std::size_t n) noexcept
{
    std::size_t p = 2;
    while (p < n)
        p <<= 1;
    return p;
}

// The queue, whichever one the policy needs, and the sleeping and waking around it
class message_buffer
{
public:
    message_buffer(const buffer_options& options, bool one_producer)
        : policy_(options.when_full), capacity_(power_of_two(options.capacity)),
          max_bytes_(options.max_bytes != 0 ? options.max_bytes : ~std::uint64_t(0)), key_(options.key)
    {
        if (policy_ == buffer_policy::keep_latest)
            return;
        if (policy_ == buffer_policy::refuse && one_producer)
            ring_ = std::make_unique<circular_buffer<buffered_item>>(capacity_);
        else
            queue_ = std::make_unique<mpmc_queue<buffered_item>>(capacity_);
    }

    bool usable() const noexcept { return policy_ != buffer_policy::keep_latest || static_cast<bool>(key_); }

    // false: refused (only under buffer_policy::refuse)
    bool push(buffered_item&& item)
    {
        const std::uint64_t size = item.bytes.size();
        if (size > max_bytes_) {
            refused_.fetch_add(1, std::memory_order_relaxed);
            return false;                                   // longer than the whole queue may hold: nothing makes room
        }
        if (policy_ == buffer_policy::keep_latest) {
            const std::uint64_t key = key_(std::span<const std::byte>(
                reinterpret_cast<const std::byte*>(item.bytes.data()), item.bytes.size()));
            std::lock_guard<std::mutex> lock(table_m_);
            auto found = latest_.find(key);
            if (found != latest_.end()) {
                bytes_.fetch_add(size - found->second.bytes.size(), std::memory_order_relaxed);
                found->second = std::move(item);            // newer, in the older one's place in the line
                conflated_.fetch_add(1, std::memory_order_relaxed);
                accepted_.fetch_add(1, std::memory_order_relaxed);
                return true;
            }
            if (bytes_.load(std::memory_order_relaxed) + size > max_bytes_) {
                refused_.fetch_add(1, std::memory_order_relaxed);
                return false;                               // a new key, and no room for one
            }
            latest_.emplace(key, std::move(item));
            order_.push_back(key);
        } else if (ring_) {
            if (bytes_.load(std::memory_order_relaxed) + size > max_bytes_ || !ring_->try_push(std::move(item))) {
                refused_.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
        } else {
            // full by count (the push fails, and leaves the item where it was) or by bytes
            while (bytes_.load(std::memory_order_relaxed) + size > max_bytes_ || !queue_->push(std::move(item))) {
                if (policy_ == buffer_policy::refuse) {
                    refused_.fetch_add(1, std::memory_order_relaxed);
                    return false;
                }
                buffered_item oldest;
                if (queue_->try_pop(oldest)) {
                    dropped_oldest_.fetch_add(1, std::memory_order_relaxed);
                    popped_.fetch_add(1, std::memory_order_relaxed);
                    bytes_.fetch_sub(oldest.bytes.size(), std::memory_order_relaxed);
                }
            }
        }
        bytes_.fetch_add(size, std::memory_order_relaxed);
        const std::uint64_t in = accepted_.fetch_add(1, std::memory_order_relaxed) + 1;
        const std::uint64_t pushed = pushed_.fetch_add(1, std::memory_order_relaxed) + 1;
        (void)in;
        const std::uint64_t out = popped_.load(std::memory_order_relaxed);
        const std::size_t depth = pushed > out ? static_cast<std::size_t>(pushed - out) : 0;
        std::size_t high = high_water_.load(std::memory_order_relaxed);
        while (depth > high && !high_water_.compare_exchange_weak(high, depth, std::memory_order_relaxed)) {
        }
        if (sleeping_.load(std::memory_order_seq_cst)) {
            { std::lock_guard<std::mutex> lock(sleep_m_); }
            wake_.notify_one();
        }
        return true;
    }

    bool pop(buffered_item& out)
    {
        bool got = false;
        if (policy_ == buffer_policy::keep_latest) {
            std::lock_guard<std::mutex> lock(table_m_);
            if (!order_.empty()) {
                auto found = latest_.find(order_.front());
                out = std::move(found->second);
                latest_.erase(found);
                order_.pop_front();
                got = true;
            }
        } else if (ring_) {
            got = ring_->try_pop(out);
        } else {
            got = queue_->try_pop(out);
        }
        if (got) {
            popped_.fetch_add(1, std::memory_order_relaxed);
            bytes_.fetch_sub(out.bytes.size(), std::memory_order_relaxed);
        }
        return got;
    }

    void delivered() noexcept { delivered_.fetch_add(1, std::memory_order_relaxed); }

    // Sleep until a message is pushed, or for `longest`
    void wait(std::chrono::milliseconds longest)
    {
        std::unique_lock<std::mutex> lock(sleep_m_);
        sleeping_.store(true, std::memory_order_seq_cst);
        if (pushed_.load(std::memory_order_seq_cst) == popped_.load(std::memory_order_seq_cst))
            wake_.wait_for(lock, longest);
        sleeping_.store(false, std::memory_order_seq_cst);
    }

    void wake()
    {
        { std::lock_guard<std::mutex> lock(sleep_m_); }
        wake_.notify_all();
    }

    buffer_statistics statistics() const noexcept
    {
        buffer_statistics s;
        s.capacity = capacity_;
        s.capacity_bytes = max_bytes_;
        const std::uint64_t held = bytes_.load(std::memory_order_relaxed);
        s.depth_bytes = held > (std::uint64_t(1) << 62) ? 0 : held;      // read between an add and a subtract
        const std::uint64_t in = pushed_.load(std::memory_order_relaxed);
        const std::uint64_t out = popped_.load(std::memory_order_relaxed);
        s.depth = in > out ? static_cast<std::size_t>(in - out) : 0;
        s.high_water = high_water_.load(std::memory_order_relaxed);
        s.accepted = accepted_.load(std::memory_order_relaxed);
        s.delivered = delivered_.load(std::memory_order_relaxed);
        s.refused = refused_.load(std::memory_order_relaxed);
        s.dropped_oldest = dropped_oldest_.load(std::memory_order_relaxed);
        s.conflated = conflated_.load(std::memory_order_relaxed);
        return s;
    }

    // Messages lost to the policy: what a transport's statistics count as dropped
    std::uint64_t lost() const noexcept
    {
        return refused_.load(std::memory_order_relaxed) + dropped_oldest_.load(std::memory_order_relaxed);
    }

private:
    buffer_policy policy_;
    std::size_t capacity_;
    std::uint64_t max_bytes_;
    std::atomic<std::uint64_t> bytes_{0};
    std::function<std::uint64_t(std::span<const std::byte>)> key_;
    std::unique_ptr<circular_buffer<buffered_item>> ring_;
    std::unique_ptr<mpmc_queue<buffered_item>> queue_;
    std::mutex table_m_;
    std::unordered_map<std::uint64_t, buffered_item> latest_;
    std::deque<std::uint64_t> order_;
    std::atomic<std::uint64_t> pushed_{0};
    std::atomic<std::uint64_t> popped_{0};
    std::atomic<std::uint64_t> accepted_{0};
    std::atomic<std::uint64_t> delivered_{0};
    std::atomic<std::uint64_t> refused_{0};
    std::atomic<std::uint64_t> dropped_oldest_{0};
    std::atomic<std::uint64_t> conflated_{0};
    std::atomic<std::size_t> high_water_{0};
    std::atomic<bool> sleeping_{false};
    std::mutex sleep_m_;
    std::condition_variable wake_;
};

inline buffered_item as_item(std::span<const std::byte> bytes, const peer_address& peer, bool directed)
{
    buffered_item item;
    item.bytes.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    item.peer = peer;
    item.directed = directed;
    return item;
}

} // namespace detail

// ------------------------------------------------------------------ a receiver, with a queue after it
//
// The transport's thread queues each message; a second thread calls the handler and the slots. Events are the
// transport's own, on its thread. statistics() is the transport's, with the messages the queue lost added to
// dropped: `messages` is what arrived, buffered().delivered what was handled.
template <typename Receiver, typename Handler = no_transport_handler>
    requires transport_receiver_like<Receiver, typename Receiver::message_type> &&
             transport_handler<Handler, typename Receiver::message_type>
class buffered_receiver
{
public:
    using message_type = typename Receiver::message_type;
    using slot_type = transport_slot<message_type>;

    explicit buffered_receiver(Receiver receiver, buffer_options options = {}, Handler handler = Handler{})
        : s_(std::make_unique<state>(std::move(receiver), std::move(options), std::move(handler)))
    {
        state* self = s_.get();
        s_->feed = s_->receiver.connect([self](const message_type& message, const peer_address& from) {
            self->buffer.push(detail::as_item(as_bytes_view(message), from, false));
        });
    }

    bool open()
    {
        state& s = *s_;
        if (s.thread.joinable())
            return true;
        if (!s.buffer.usable()) {
            s.error = "buffered_receiver: buffer_policy::keep_latest needs buffer_options::key";
            return false;
        }
        s.stop.store(false, std::memory_order_release);
        s.thread = placed_thread(s.options.placement, [state = s_.get()] { state->run(); });
        if (s.receiver.open())
            return true;
        s.halt();
        return false;
    }

    // The transport stops, what is queued is delivered, then nothing more is
    void close()
    {
        state& s = *s_;
        s.receiver.close();
        s.halt();
    }

    transport_subscription connect(slot_type slot)
    {
        s_->slotted.store(true, std::memory_order_release);
        return detail::as_subscription(s_->messages.connect(std::move(slot)));
    }

    transport_subscription connect_events(transport_event_slot slot) { return s_->receiver.connect_events(std::move(slot)); }

    transport_statistics statistics() const
    {
        transport_statistics all = s_->receiver.statistics();
        const buffer_statistics queue = s_->buffer.statistics();
        all.dropped += s_->buffer.lost();
        all.queued += queue.depth;
        all.queued_bytes += queue.depth_bytes;
        return all;
    }
    std::vector<transport_peer> peers() const { return s_->receiver.peers(); }
    std::string error() const { return s_->error.empty() ? std::string(s_->receiver.error()) : s_->error; }

    buffer_statistics buffered() const noexcept { return s_->buffer.statistics(); }
    Receiver& transport() noexcept { return s_->receiver; }
    const Receiver& transport() const noexcept { return s_->receiver; }
    Handler& handler() noexcept { return s_->handler; }

    ~buffered_receiver()
    {
        if (s_)
            close();
    }
    buffered_receiver(buffered_receiver&&) noexcept = default;
    buffered_receiver& operator=(buffered_receiver&& other) noexcept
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
        state(Receiver r, buffer_options o, Handler h)
            : options(std::move(o)), handler(std::move(h)), buffer(options, true), receiver(std::move(r))
        {
        }

        buffer_options options;
        Handler handler;
        detail::message_buffer buffer;
        moveable_signal<const message_type&, const peer_address&> messages;
        std::atomic<bool> slotted{false};
        std::atomic<bool> stop{false};
        std::string error;
        placed_thread thread;
        transport_subscription feed;
        Receiver receiver;                     // last: its thread stops before the queue it fills goes

        void halt()
        {
            stop.store(true, std::memory_order_release);
            buffer.wake();
            if (thread.joinable() && thread.get_id() != std::this_thread::get_id())
                thread.join();
        }

        void run()
        {
            detail::buffered_item item;
            for (;;) {
                if (buffer.pop(item)) {
                    const message_type message = from_bytes_view<message_type>(std::span<const std::byte>(
                        reinterpret_cast<const std::byte*>(item.bytes.data()), item.bytes.size()));
                    handler(message, item.peer);
                    if (slotted.load(std::memory_order_acquire))
                        messages(message, item.peer);
                    buffer.delivered();
                    continue;
                }
                if (stop.load(std::memory_order_acquire))
                    return;                             // empty and told to stop: everything queued was delivered
                if (options.spin)
                    utils::cpu_relax();
                else
                    buffer.wait(options.wake);
            }
        }
    };

    std::unique_ptr<state> s_;
};

template <typename Receiver>
buffered_receiver(Receiver) -> buffered_receiver<Receiver, no_transport_handler>;
template <typename Receiver>
buffered_receiver(Receiver, buffer_options) -> buffered_receiver<Receiver, no_transport_handler>;
template <typename Receiver, typename Handler>
buffered_receiver(Receiver, buffer_options, Handler) -> buffered_receiver<Receiver, Handler>;

// ------------------------------------------------------------------ a sender, with a queue before it
//
// broadcast() and send() queue and return: one thread makes the transport's calls. true means queued, not sent;
// what the transport then did with it is in statistics(), which is the transport's with the queue's losses added
// to dropped.
template <typename Sender>
    requires transport_sender_like<Sender, typename Sender::message_type>
class buffered_sender
{
public:
    using message_type = typename Sender::message_type;

    explicit buffered_sender(Sender sender, buffer_options options = {})
        : s_(std::make_unique<state>(std::move(sender), std::move(options)))
    {
    }

    bool open()
    {
        state& s = *s_;
        if (s.thread.joinable())
            return true;
        if (!s.buffer.usable()) {
            s.error = "buffered_sender: buffer_policy::keep_latest needs buffer_options::key";
            return false;
        }
        if (!s.sender.open())
            return false;
        s.stop.store(false, std::memory_order_release);
        s.is_open.store(true, std::memory_order_release);
        s.thread = placed_thread(s.options.placement, [state = s_.get()] { state->run(); });
        return true;
    }

    // Takes nothing more, sends what is queued, then closes the transport
    void close()
    {
        state& s = *s_;
        s.is_open.store(false, std::memory_order_release);
        s.stop.store(true, std::memory_order_release);
        s.buffer.wake();
        if (s.thread.joinable() && s.thread.get_id() != std::this_thread::get_id())
            s.thread.join();
        s.sender.close();
    }

    bool broadcast(const message_type& message)
    {
        state& s = *s_;
        return s.is_open.load(std::memory_order_acquire) &&
               s.buffer.push(detail::as_item(as_bytes_view(message), {}, false));
    }

    bool send(const message_type& message, const peer_address& to)
    {
        state& s = *s_;
        return s.is_open.load(std::memory_order_acquire) &&
               s.buffer.push(detail::as_item(as_bytes_view(message), to, true));
    }

    // A heartbeat is not queued behind the messages: it goes now
    bool ping() { return s_->is_open.load(std::memory_order_acquire) && s_->sender.ping(); }

    transport_subscription connect_events(transport_event_slot slot) { return s_->sender.connect_events(std::move(slot)); }

    transport_statistics statistics() const
    {
        transport_statistics all = s_->sender.statistics();
        const buffer_statistics queue = s_->buffer.statistics();
        all.dropped += s_->buffer.lost();
        all.queued += queue.depth;
        all.queued_bytes += queue.depth_bytes;
        return all;
    }
    std::vector<transport_peer> peers() const { return s_->sender.peers(); }
    std::string error() const { return s_->error.empty() ? std::string(s_->sender.error()) : s_->error; }

    buffer_statistics buffered() const noexcept { return s_->buffer.statistics(); }
    Sender& transport() noexcept { return s_->sender; }
    const Sender& transport() const noexcept { return s_->sender; }

    ~buffered_sender()
    {
        if (s_)
            close();
    }
    buffered_sender(buffered_sender&&) noexcept = default;
    buffered_sender& operator=(buffered_sender&& other) noexcept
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
        state(Sender snd, buffer_options o) : options(std::move(o)), buffer(options, false), sender(std::move(snd)) {}

        buffer_options options;
        detail::message_buffer buffer;
        std::atomic<bool> is_open{false};
        std::atomic<bool> stop{false};
        std::string error;
        Sender sender;
        placed_thread thread;                  // last: it stops before the transport it sends through goes

        void run()
        {
            detail::buffered_item item;
            for (;;) {
                if (buffer.pop(item)) {
                    const message_type message = from_bytes_view<message_type>(std::span<const std::byte>(
                        reinterpret_cast<const std::byte*>(item.bytes.data()), item.bytes.size()));
                    if (item.directed)
                        sender.send(message, item.peer);
                    else
                        sender.broadcast(message);
                    buffer.delivered();
                    continue;
                }
                if (stop.load(std::memory_order_acquire))
                    return;
                if (options.spin)
                    utils::cpu_relax();
                else
                    buffer.wait(options.wake);
            }
        }
    };

    std::unique_ptr<state> s_;
};

template <typename Sender>
buffered_sender(Sender) -> buffered_sender<Sender>;
template <typename Sender>
buffered_sender(Sender, buffer_options) -> buffered_sender<Sender>;

} // namespace net
} // namespace snicholls

#endif // SNICHOLLS_HAS_MESSAGE_TRANSPORTS
#endif /* net_buffered_messages_hpp */
