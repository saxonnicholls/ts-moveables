//
//  concurrent/latest_board.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the freshest value for each key, and nothing older
//
//      latest_board<quote> board(instruments);
//
//      board.publish(q.instrument, q);                  // the feed's thread: overwrites, never waits, never queues
//
//      const quote now = board.read(instrument);        // any thread: the freshest, whole
//      board.drain([&](std::size_t instrument, const quote& q) { model.update(instrument, q); });
//                                                       // a slow consumer: only what changed since it last looked
//
//  A quote is worth something until the next one for the same security arrives, and nothing after. A queue between a
//  feed and a consumer that falls behind is therefore the wrong thing: it faithfully delivers prices nobody should
//  act on. This is the right thing: one slot a key, a seqlock on each. A newer value replaces the older where it
//  stands, so a stale one is never delivered, and the memory is the number of keys whatever the feed does.
//
//    publish(key, value)   writes the slot and marks the key changed. Wait-free. One thread at a time for a key
//                          (one feed thread, or one per lane with a key always on the same lane).
//    read(key)             the freshest value, whole. Any number of threads, never blocks a writer.
//    drain(f)              calls f(key, value) once for each key changed since the last drain, with its freshest
//                          value, and returns how many. One thread at a time. A key published during the drain is
//                          in this drain or the next, never lost.
//
//  published() less delivered() is how many values were overwritten before anybody took them: what a queue would
//  have made the consumer wade through.
//
//  T is trivially copyable. Keys are 0 to size() - 1: map a security code to an index once, at start of day.
//  Moveable.
//

#ifndef ts_moveables_latest_board_hpp
#define ts_moveables_latest_board_hpp

#include "seqlock.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace snicholls {

template <typename T>
class latest_board
{
    static_assert(std::is_trivially_copyable<T>::value, "snicholls::latest_board: T must be trivially copyable");

public:
    explicit latest_board(std::size_t keys)
        : words_((keys + 63) / 64), changed_(new std::atomic<std::uint64_t>[words_ != 0 ? words_ : 1]),
          counts_(new counters)
    {
        slots_.reserve(keys);
        for (std::size_t i = 0; i != keys; ++i)
            slots_.emplace_back();
        for (std::size_t w = 0; w != (words_ != 0 ? words_ : 1); ++w)
            changed_[w].store(0, std::memory_order_relaxed);
    }

    std::size_t size() const noexcept { return slots_.size(); }

    // The freshest value for `key`, replacing whatever was there. One thread at a time for a key.
    void publish(std::size_t key, const T& value) noexcept
    {
        slots_[key].write(value);
        std::atomic<std::uint64_t>& word = changed_[key >> 6];
        const std::uint64_t bit = std::uint64_t(1) << (key & 63);
        // Always written, never "only if it is not set already": a writer that read the bit as set, an instant
        // before drain() cleared it, would leave a value no drain ever delivers, because nothing orders the
        // slot's write before the drainer's read of it (seen on ARM64). The bit's own write does: the drainer
        // that takes this bit reads the slot after this write, and one that took it earlier finds it set again.
        word.fetch_or(bit, std::memory_order_release);
        counts_->published.fetch_add(1, std::memory_order_relaxed);
    }

    T read(std::size_t key) const noexcept { return slots_[key].read(); }

    // The value, and how many times the key has been published: 0 means never
    std::pair<T, std::uint64_t> read_versioned(std::size_t key) const noexcept
    {
        return slots_[key].read_versioned();
    }

    bool ever(std::size_t key) const noexcept { return slots_[key].version() != 0; }

    // f(key, value) for each key changed since the last drain. One thread at a time.
    template <typename F>
    std::size_t drain(F&& f)
    {
        std::size_t n = 0;
        for (std::size_t w = 0; w != words_; ++w) {
            if (changed_[w].load(std::memory_order_relaxed) == 0)
                continue;
            // Cleared before the values are read: a publish after this is seen now or marks the key again
            std::uint64_t bits = changed_[w].exchange(0, std::memory_order_acq_rel);
            while (bits != 0) {
                std::size_t b = 0;
                while (((bits >> b) & 1) == 0)
                    ++b;
                bits &= bits - 1;
                const std::size_t key = (w << 6) + b;
                f(key, slots_[key].read());
                ++n;
            }
        }
        if (n != 0)
            counts_->delivered.fetch_add(n, std::memory_order_relaxed);
        return n;
    }

    // Whether any key has changed since the last drain
    bool changed() const noexcept
    {
        for (std::size_t w = 0; w != words_; ++w)
            if (changed_[w].load(std::memory_order_acquire) != 0)
                return true;
        return false;
    }

    std::uint64_t published() const noexcept { return counts_->published.load(std::memory_order_relaxed); }
    std::uint64_t delivered() const noexcept { return counts_->delivered.load(std::memory_order_relaxed); }

private:
    struct counters {
        std::atomic<std::uint64_t> published{0};
        std::atomic<std::uint64_t> delivered{0};
    };

    std::vector<seqlock<T>> slots_;
    std::size_t words_;
    std::unique_ptr<std::atomic<std::uint64_t>[]> changed_;
    std::unique_ptr<counters> counts_;
};

} // namespace snicholls

#endif /* ts_moveables_latest_board_hpp */
