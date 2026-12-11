//
//  tests_latest_board.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - unit tests for latest_board
//
//  The claims under test: a published value replaces the one before it for its key and no other; a read gives the
//  freshest value whole; a drain gives each changed key once, with its freshest value, and nothing that has not
//  changed since the last drain; with writers on many keys and a drainer running, no value is torn, none goes
//  backwards, and every key ends on the last value published; and the board moves.
//

#include "test_helpers.hpp"

#include "../TSMoveables/concurrent/latest_board.hpp"

#include <atomic>
#include <thread>
#include <vector>

using namespace snicholls;

namespace {

struct board_quote {
    std::uint64_t sequence;
    double bid;
    double ask;
};

void test_latest_board_keeps_the_freshest()
{
    latest_board<board_quote> board(200);
    assert(board.size() == 200 && !board.changed() && !board.ever(3));
    assert(board.read(3).sequence == 0);

    board.publish(3, {1, 1.0, 2.0});
    board.publish(3, {2, 1.5, 2.5});                     // replaces the first where it stands
    board.publish(130, {9, 0.0, 0.0});                   // a key in another word of the changed set
    assert(board.changed() && board.ever(3) && !board.ever(4));
    assert(board.read(3).sequence == 2 && board.read(3).bid == 1.5);
    assert(board.read_versioned(3).second == 2 && board.read_versioned(130).second == 1);

    std::vector<std::size_t> keys;
    std::uint64_t three = 0;
    assert(board.drain([&](std::size_t key, const board_quote& q) {
        keys.push_back(key);
        if (key == 3)
            three = q.sequence;
    }) == 2);
    assert(keys.size() == 2 && keys[0] == 3 && keys[1] == 130 && three == 2);
    assert(!board.changed());
    assert(board.drain([](std::size_t, const board_quote&) { assert(false); }) == 0);    // nothing since
    assert(board.published() == 3 && board.delivered() == 2);                            // one was overwritten unseen

    board.publish(199, {5, 0, 0});
    assert(board.drain([&](std::size_t key, const board_quote&) { assert(key == 199); }) == 1);
    assert(board.read(3).sequence == 2);                 // a read does not need a drain, and a drain does not clear
    pass("latest_board_keeps_the_freshest");
}

void test_latest_board_under_writers_and_a_drainer()
{
    static constexpr std::uint64_t writes = 100000;
    latest_board<board_quote> first(256);
    latest_board<board_quote> board = std::move(first);  // moved before use: the slots go with it
    std::atomic<bool> stop{false};
    std::atomic<bool> torn{false};
    std::atomic<bool> backwards{false};
    std::vector<std::uint64_t> last(256, 0);

    std::thread drainer([&] {
        while (!stop.load(std::memory_order_acquire))
            board.drain([&](std::size_t key, const board_quote& q) {
                if (q.bid != double(q.sequence) || q.ask != double(q.sequence) + 1)
                    torn.store(true);
                if (q.sequence < last[key])
                    backwards.store(true);
                last[key] = q.sequence;
            });
    });
    std::thread reader([&] {
        while (!stop.load(std::memory_order_acquire))
            for (std::size_t key = 0; key < 256; key += 7) {
                const board_quote q = board.read(key);
                if (q.bid != double(q.sequence) || (q.sequence != 0 && q.ask != double(q.sequence) + 1))
                    torn.store(true);
            }
    });
    std::vector<std::thread> writers;
    for (std::size_t w = 0; w != 4; ++w)                  // each writer has its own keys: one writer a key
        writers.emplace_back([&, w] {
            for (std::uint64_t s = 1; s <= writes; ++s)
                for (std::size_t key = w; key < 256; key += 32)
                    board.publish(key, {s, double(s), double(s) + 1});
        });
    for (auto& t : writers)
        t.join();
    stop.store(true);
    drainer.join();
    reader.join();
    board.drain([&](std::size_t key, const board_quote& q) { last[key] = q.sequence; });

    assert(!torn.load() && !backwards.load());
    for (std::size_t key = 0; key != 256; ++key)
        assert(last[key] == (key % 32 < 4 ? writes : 0));         // every key written ends on its last value
    assert(board.published() == writes * 4 * 8);
    assert(board.delivered() <= board.published() && board.delivered() >= 32);
    pass("latest_board_under_writers_and_a_drainer");
}

} // namespace

void run_latest_board_tests()
{
    test_latest_board_keeps_the_freshest();
    test_latest_board_under_writers_and_a_drainer();
}
