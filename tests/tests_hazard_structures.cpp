//
//  tests_hazard_structures.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - the ordered list, the hash map and the skip list built on hazard pointers
//  (concurrent/harris_michael_list.hpp, concurrent/lock_free_hash_map.hpp, concurrent/lock_free_skip_list.hpp).
//
//  Each: what a set or a map promises on one thread; element lifetime; moves under the rule of zero; under
//  contention, every key's successful inserts and erases add up to what is left; a key that is never removed is
//  never missed, while its neighbours churn, while the table grows and while its value is replaced; and
//  linearizability of small recorded histories against a sequential model.
//

#include "test_helpers.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "../TSMoveables/concurrent/harris_michael_list.hpp"
#include "../TSMoveables/concurrent/lock_free_hash_map.hpp"
#include "../TSMoveables/concurrent/lock_free_skip_list.hpp"
#include "support/linearizability.hpp"

using namespace snicholls;

namespace {

// An element that counts itself, and carries its complement so a reader can tell torn or freed memory
struct tracked {
    static inline std::atomic<int> alive{0};
    int v;
    int check;
    tracked(int x = 0) : v(x), check(~x) { ++alive; }
    tracked(const tracked& o) : v(o.v), check(o.check) { ++alive; }
    tracked& operator=(const tracked&) = default;
    ~tracked()
    {
        v = 0x5a5a5a5a;
        check = 0x5a5a5a5a;
        --alive;
    }
    bool sound() const { return check == ~v; }
};

// Orders tracked against tracked or int
struct by_value {
    using is_transparent = void;
    bool operator()(const tracked& a, const tracked& b) const { return a.v < b.v; }
    bool operator()(const tracked& a, int b) const { return a.v < b; }
    bool operator()(int a, const tracked& b) const { return a < b.v; }
};

// Every key lands in one bucket with one hash: the worst case, and the path for colliding keys
struct one_hash {
    std::size_t operator()(int) const noexcept { return 42; }
};
// Sixteen hashes, so collisions and distinct buckets both
struct few_hashes {
    std::size_t operator()(int k) const noexcept { return static_cast<std::size_t>(k) % 16; }
};

using list_owned = harris_michael_list<tracked, by_value>;
using list_static = harris_michael_list<tracked, by_value, hazard_static<>>;
using map_owned = lock_free_hash_map<int, tracked>;
using map_static = lock_free_hash_map<int, tracked, std::hash<int>, std::equal_to<int>, hazard_static<>>;
using skip_owned = lock_free_skip_list<int, tracked>;
using skip_static = lock_free_skip_list<int, tracked, std::less<int>, hazard_static<>>;

// The promises about moves and copies, as the compiler sees them
static_assert(std::is_move_constructible_v<list_owned> && std::is_move_assignable_v<list_owned> &&
              !std::is_copy_constructible_v<list_owned> && !std::is_copy_assignable_v<list_owned>);
static_assert(std::is_move_constructible_v<map_owned> && std::is_move_assignable_v<map_owned> &&
              !std::is_copy_constructible_v<map_owned> && !std::is_copy_assignable_v<map_owned>);

static_assert(std::is_move_constructible_v<skip_owned> && std::is_move_assignable_v<skip_owned> &&
              !std::is_copy_constructible_v<skip_owned> && !std::is_copy_assignable_v<skip_owned>);

void test_bit_helpers()
{
    using hazard_detail::floor_log2;
    using hazard_detail::reverse_bits;
    const unsigned bits = 8 * sizeof(std::size_t);
    assert(reverse_bits(0) == 0);
    assert(reverse_bits(1) == std::size_t(1) << (bits - 1));
    assert(reverse_bits(std::size_t(1) << (bits - 1)) == 1);
    assert(reverse_bits(reverse_bits(std::size_t(0x12345678u))) == std::size_t(0x12345678u));
    assert(reverse_bits(6) == (std::size_t(3) << (bits - 3)));
    assert(floor_log2(1) == 0 && floor_log2(2) == 1 && floor_log2(3) == 1 && floor_log2(64) == 6 && floor_log2(127) == 6);
    assert(floor_log2(~std::size_t(0)) == bits - 1);
    // A bucket's dummy sorts before the bucket it splits into, which is what lets a bucket start from its parent
    for (std::size_t b = 1; b < 1024; ++b) {
        const std::size_t parent = b & ~(std::size_t(1) << floor_log2(b));
        assert(reverse_bits(parent) < reverse_bits(b));
    }
    pass("split order: bit reversal, the highest bit, and a parent bucket sorts before its child");
}

// ---- the ordered list ----------------------------------------------------------------------------------------

template <typename List>
void list_basics(const char* name)
{
    {
        List l;
        assert(l.empty() && !l.contains(1) && !l.erase(1) && !l.find(1));
        for (int v : {5, 1, 9, 3, 7})
            assert(l.insert(tracked(v)));
        assert(!l.insert(tracked(5)) && !l.emplace(9));          // an equal element is refused
        assert(!l.empty() && l.contains(1) && l.contains(9) && !l.contains(4));

        std::vector<int> order;
        l.for_each([&](const tracked& t) {
            assert(t.sound());
            order.push_back(t.v);
        });
        assert((order == std::vector<int>{1, 3, 5, 7, 9}));

        assert(l.find(7) && l.find(7)->v == 7 && !l.find(8));
        int seen = 0;
        assert(l.visit(3, [&](const tracked& t) { seen = t.v; }) && seen == 3);
        assert(!l.visit(4, [&](const tracked&) { seen = -1; }) && seen == 3);

        assert(l.erase(1) && l.erase(9) && l.erase(5));          // the first, the last, the middle
        assert(!l.erase(5) && !l.contains(5));
        order.clear();
        l.for_each([&](const tracked& t) { order.push_back(t.v); });
        assert((order == std::vector<int>{3, 7}));
        assert(l.insert(tracked(5)) && l.contains(5));           // and it can come back

        // A move takes the contents and leaves the source empty and usable
        List moved(std::move(l));
        assert(l.empty() && moved.contains(3) && moved.contains(5) && moved.contains(7));
        assert(l.insert(tracked(100)) && l.contains(100));
        l = std::move(moved);                                    // what l held is destroyed
        assert(!l.contains(100) && l.contains(3) && moved.empty());
        l.domain().collect();
    }
    // The static domain keeps retired nodes until a scan: run one, so the count below is exact
    typename List::domain_type().collect();
    assert(tracked::alive.load() == 0);
    pass(name);
}

void test_list_of_strings()
{
    harris_michael_list<std::string> names;
    for (const char* n : {"mike", "alpha", "zulu", "echo"})
        assert(names.insert(n));
    std::string joined;
    names.for_each([&](const std::string& s) { joined += s + " "; });
    assert(joined == "alpha echo mike zulu ");
    assert(names.erase(std::string("mike")) && !names.contains(std::string("mike")));
    pass("harris_michael_list: a list of strings stays in order");
}

// What each thread did to each key; the totals must explain what is left
struct tally {
    std::vector<int> inserted, erased;
    explicit tally(int keys) : inserted(std::size_t(keys), 0), erased(std::size_t(keys), 0) {}
};

// Threads insert and erase random keys from a small range. For every key, successful inserts minus successful
// erases is 1 if the key is there at the end and 0 if not: nothing was inserted twice, lost, or erased twice.
template <typename Structure, typename Insert, typename Erase, typename Contains>
void accounting(Structure& s, int keys, int threads, int each, Insert insert, Erase erase, Contains contains)
{
    std::atomic<bool> go{false};
    std::vector<tally> tallies(static_cast<std::size_t>(threads), tally{keys});
    std::vector<std::thread> ts;
    for (int t = 0; t < threads; ++t)
        ts.emplace_back([&, t] {
            std::uint32_t x = std::uint32_t(t * 7919 + 1);
            tally& mine = tallies[std::size_t(t)];
            spin_until([&] { return go.load(); });
            for (int i = 0; i < each; ++i) {
                x = x * 1664525u + 1013904223u;
                const int key = int((x >> 8) % std::uint32_t(keys));
                switch ((x >> 28) % 3) {
                case 0:
                    if (insert(s, key))
                        ++mine.inserted[std::size_t(key)];
                    break;
                case 1:
                    if (erase(s, key))
                        ++mine.erased[std::size_t(key)];
                    break;
                default:
                    contains(s, key);
                    break;
                }
            }
        });
    go.store(true);
    for (auto& t : ts)
        t.join();
    for (int key = 0; key < keys; ++key) {
        int net = 0;
        for (const tally& t : tallies)
            net += t.inserted[std::size_t(key)] - t.erased[std::size_t(key)];
        assert(net == 0 || net == 1);
        assert(contains(s, key) == (net == 1));
    }
}

template <typename List>
void list_accounting(const char* name)
{
    {
        List l;
        accounting(
            l, 64, 6, 20000, [](List& s, int k) { return s.emplace(k); }, [](List& s, int k) { return s.erase(k); },
            [](List& s, int k) {
                bool sound = true;
                const bool found = s.visit(k, [&](const tracked& t) { sound = t.sound() && t.v == k; });
                assert(sound);
                return found;
            });
    }
    typename List::domain_type().collect();
    assert(tracked::alive.load() == 0);
    pass(name);
}

// Even keys stay; odd keys are inserted and erased around them. A walk must see every even key, once, in order.
void test_list_walk_under_churn()
{
    {
        list_owned l;
        constexpr int keys = 80;
        for (int k = 0; k < keys; k += 2)
            assert(l.emplace(k));
        std::atomic<bool> stop{false};
        std::vector<std::thread> churn;
        for (int t = 0; t < 3; ++t)
            churn.emplace_back([&, t] {
                std::uint32_t x = std::uint32_t(t + 1);
                while (!stop.load()) {
                    x = x * 1664525u + 1013904223u;
                    const int k = int((x >> 8) % (keys / 2)) * 2 + 1;
                    if ((x >> 30) & 1u)
                        l.emplace(k);
                    else
                        l.erase(k);
                }
            });
        for (int walk = 0; walk < 3000; ++walk) {
            int expect = 0, previous = -1;
            l.for_each([&](const tracked& t) {
                assert(t.sound() && t.v > previous);
                previous = t.v;
                if (t.v % 2 == 0) {
                    assert(t.v == expect);
                    expect += 2;
                }
            });
            assert(expect == keys);
            for (int k = 0; k < keys; k += 2)
                assert(l.contains(k));
        }
        stop.store(true);
        for (auto& t : churn)
            t.join();
    }
    assert(tracked::alive.load() == 0);
    pass("harris_michael_list: a walk sees every lasting element once and in order while its neighbours churn");
}

// ---- the hash map --------------------------------------------------------------------------------------------

template <typename Map>
void map_basics(const char* name)
{
    {
        Map m;
        assert(m.empty() && m.size() == 0 && !m.contains(1) && !m.erase(1) && !m.find(1));
        assert(m.insert(1, tracked(10)) && m.emplace(2, 20) && m.emplace(3, 30));
        assert(!m.insert(1, tracked(11)) && !m.emplace(2, 21));  // the key is there: nothing changes
        assert(m.size() == 3 && m.find(1)->v == 10 && m.find(2)->v == 20 && !m.find(4));

        assert(!m.insert_or_assign(2, tracked(22)));             // replaced
        assert(m.insert_or_assign(4, tracked(40)));              // new
        assert(m.size() == 4 && m.find(2)->v == 22 && m.find(4)->v == 40);

        int seen = 0;
        assert(m.visit(3, [&](const tracked& t) { seen = t.v; }) && seen == 30);
        assert(!m.visit(9, [&](const tracked&) { seen = -1; }) && seen == 30);

        assert(m.erase(1) && !m.erase(1) && !m.contains(1) && m.size() == 3);
        assert(m.insert(1, tracked(12)) && m.find(1)->v == 12);  // and it can come back

        int count = 0, sum = 0;
        m.for_each([&](const int& k, const tracked& t) {
            assert(t.sound());
            ++count;
            sum += k;
        });
        assert(count == 4 && sum == 1 + 2 + 3 + 4);

        // A move takes the contents and leaves the source empty and usable
        Map moved(std::move(m));
        assert(m.empty() && !m.contains(2) && moved.size() == 4 && moved.find(2)->v == 22);
        assert(m.emplace(7, 70) && m.find(7)->v == 70);
        m = std::move(moved);                                    // what m held is destroyed
        assert(!m.contains(7) && m.size() == 4 && m.find(4)->v == 40 && moved.empty());
        m.domain().collect();
    }
    typename Map::domain_type().collect();
    assert(tracked::alive.load() == 0);
    pass(name);
}

void test_map_grows()
{
    {
        map_owned m;
        const std::size_t before = m.bucket_count();
        constexpr int n = 50000;
        for (int k = 0; k < n; ++k)
            assert(m.emplace(k * 7, k));
        assert(m.size() == std::size_t(n));
        assert(m.bucket_count() > before && m.bucket_count() * 2 >= std::size_t(n));
        for (int k = 0; k < n; ++k) {
            const auto v = m.find(k * 7);
            assert(v && v->v == k && v->sound());
            assert(!m.contains(k * 7 + 1));
        }
        int count = 0;
        m.for_each([&](const int&, const tracked&) { ++count; });
        assert(count == n);
        for (int k = 0; k < n; k += 2)
            assert(m.erase(k * 7));
        assert(m.size() == std::size_t(n / 2));
        for (int k = 0; k < n; ++k)
            assert(m.contains(k * 7) == (k % 2 == 1));

        // Sized ahead: no growth needed
        lock_free_hash_map<int, int> sized(1000);
        assert(sized.bucket_count() == 1024);
        for (int k = 0; k < 2000; ++k)
            sized.emplace(k, k);
        assert(sized.bucket_count() == 1024 && sized.size() == 2000);
    }
    assert(tracked::alive.load() == 0);
    pass("lock_free_hash_map: 50,000 elements, the table doubles as it fills and every key is still found");
}

template <typename Hash>
void map_collisions(const char* name)
{
    {
        lock_free_hash_map<int, tracked, Hash> m;
        constexpr int n = 300;
        for (int k = 0; k < n; ++k)
            assert(m.emplace(k, k * 3));
        for (int k = 0; k < n; ++k)
            assert(!m.emplace(k, -1) && m.find(k)->v == k * 3);
        for (int k = 0; k < n; k += 3)
            assert(m.erase(k));
        for (int k = 1; k < n; k += 3)
            assert(!m.insert_or_assign(k, tracked(-k)));
        int count = 0;
        m.for_each([&](const int& k, const tracked& t) {
            assert(k % 3 != 0 && t.v == (k % 3 == 1 ? -k : k * 3));
            ++count;
        });
        assert(count == n - n / 3 && m.size() == std::size_t(count));
    }
    assert(tracked::alive.load() == 0);
    pass(name);
}

void test_map_strings_and_atomics()
{
    lock_free_hash_map<std::string, std::string> names;
    assert(names.emplace("alpha", "one") && names.emplace("bravo", "two"));
    assert(names.find("alpha").value() == "one" && !names.find("charlie"));
    assert(!names.insert_or_assign("alpha", std::string("uno")) && names.find("alpha").value() == "uno");

    // A value that changes often is an atomic, changed through visit: nothing is allocated
    lock_free_hash_map<int, std::atomic<long>> hits;
    for (int k = 0; k < 8; ++k)
        assert(hits.emplace(k, 0));
    std::vector<std::thread> ts;
    for (int t = 0; t < 4; ++t)
        ts.emplace_back([&] {
            for (int i = 0; i < 40000; ++i)
                assert(hits.visit(i % 8, [](std::atomic<long>& hit) { hit.fetch_add(1, std::memory_order_relaxed); }));
        });
    for (auto& t : ts)
        t.join();
    long total = 0;
    hits.for_each([&](const int&, const std::atomic<long>& n) { total += n.load(); });
    assert(total == 4 * 40000);
    pass("lock_free_hash_map: string keys and values; atomic values counted through visit");
}

template <typename Map>
void map_accounting(const char* name)
{
    {
        Map m;
        accounting(
            m, 512, 6, 30000, [](Map& s, int k) { return s.emplace(k, k); }, [](Map& s, int k) { return s.erase(k); },
            [](Map& s, int k) {
                bool sound = true;
                const bool found = s.visit(k, [&](const tracked& t) { sound = t.sound() && t.v == k; });
                assert(sound);
                return found;
            });
        std::size_t left = 0;
        m.for_each([&](const int&, const tracked&) { ++left; });
        assert(left == m.size());
    }
    typename Map::domain_type().collect();
    assert(tracked::alive.load() == 0);
    pass(name);
}

// Writers fill the map, so the table doubles many times, while readers look up keys they know are already in.
// A bucket that is started late, or from the wrong place, would lose one.
void test_map_readers_while_it_grows()
{
    {
        map_owned m;
        constexpr int writers = 3, each = 40000;
        std::atomic<int> done[writers];
        for (auto& d : done)
            d.store(0);
        std::atomic<bool> stop{false};
        std::vector<std::thread> ts;
        for (int w = 0; w < writers; ++w)
            ts.emplace_back([&, w] {
                for (int i = 0; i < each; ++i) {
                    assert(m.emplace(i * writers + w, i));
                    done[w].store(i + 1, std::memory_order_release);
                }
            });
        std::atomic<long> looked{0};
        for (int r = 0; r < 3; ++r)
            ts.emplace_back([&, r] {
                std::uint32_t x = std::uint32_t(r + 11);
                long n = 0;
                while (!stop.load()) {
                    x = x * 1664525u + 1013904223u;
                    const int w = int((x >> 8) % writers);
                    const int have = done[w].load(std::memory_order_acquire);
                    if (have == 0)
                        continue;
                    const int i = int((x >> 12) % std::uint32_t(have));
                    bool right = false;
                    assert(m.visit(i * writers + w, [&](const tracked& t) { right = t.sound() && t.v == i; }));
                    assert(right);
                    ++n;
                }
                looked.fetch_add(n);
            });
        for (int w = 0; w < writers; ++w)
            ts[std::size_t(w)].join();
        stop.store(true);
        for (std::size_t r = writers; r < ts.size(); ++r)
            ts[r].join();
        assert(m.size() == std::size_t(writers) * each && m.bucket_count() >= 32768);
        assert(looked.load() > 0);
    }
    assert(tracked::alive.load() == 0);
    pass("lock_free_hash_map: readers never miss a key while three writers make the table double");
}

// Keys that are replaced over and over are never absent and never torn: a replacement is one step
void test_map_replace_under_readers()
{
    {
        lock_free_hash_map<int, tracked, few_hashes> m;
        constexpr int keys = 48;
        for (int k = 0; k < keys; ++k)
            assert(m.emplace(k, k));
        std::atomic<bool> stop{false};
        std::vector<std::thread> ts;
        for (int w = 0; w < 2; ++w)
            ts.emplace_back([&, w] {
                std::uint32_t x = std::uint32_t(w + 3);
                for (int i = 0; i < 60000; ++i) {
                    x = x * 1664525u + 1013904223u;
                    const int k = int((x >> 8) % keys);
                    // Always a value that is k modulo keys, so a reader can tell it belongs to the key
                    assert(!m.insert_or_assign(k, tracked(k + keys * int((x >> 16) % 1000))));
                }
            });
        for (int r = 0; r < 3; ++r)
            ts.emplace_back([&, r] {
                std::uint32_t x = std::uint32_t(r + 17);
                while (!stop.load()) {
                    x = x * 1664525u + 1013904223u;
                    const int k = int((x >> 8) % keys);
                    bool right = false;
                    assert(m.visit(k, [&](const tracked& t) { right = t.sound() && t.v % keys == k; }));
                    assert(right);
                }
            });
        ts[0].join();
        ts[1].join();
        stop.store(true);
        for (std::size_t r = 2; r < ts.size(); ++r)
            ts[r].join();
        assert(m.size() == std::size_t(keys));
        int count = 0;
        m.for_each([&](const int& k, const tracked& t) {
            assert(t.v % keys == k);
            ++count;
        });
        assert(count == keys);
    }
    assert(tracked::alive.load() == 0);
    pass("lock_free_hash_map: a key whose value is replaced 120,000 times is never absent and never torn");
}

void test_map_with_reclaimer()
{
    {
        using quiet_map = lock_free_hash_map<int, tracked, std::hash<int>, std::equal_to<int>,
                                             hazard_owned<hand_over_batches<>>>;
        quiet_map m;
        hazard_reclaimer reclaimer(m.domain());
        std::vector<std::thread> ts;
        for (int t = 0; t < 4; ++t)
            ts.emplace_back([&, t] {
                for (int i = 0; i < 20000; ++i) {
                    const int k = t * 100000 + (i % 500);
                    m.insert_or_assign(k, tracked(i));
                    if (i % 3 == 0)
                        m.erase(k);
                }
            });
        for (auto& t : ts)
            t.join();
    }
    assert(tracked::alive.load() == 0);
    pass("lock_free_hash_map: with hand_over_batches and a reclaimer thread, nothing is left behind");
}

// ---- the skip list -------------------------------------------------------------------------------------------

void test_tower_heights()
{
    // A quarter as many at each level: of 400,000, about 300,000 of height 1 and 75,000 of height 2
    static constexpr unsigned most = skip_owned::max_height;
    int count[most + 1] = {};
    for (int i = 0; i < 400000; ++i) {
        const unsigned h = hazard_detail::random_tower_height(most);
        assert(h >= 1 && h <= most);
        ++count[h];
    }
    assert(count[1] > 290000 && count[1] < 310000);
    assert(count[2] > 70000 && count[2] < 80000);
    assert(count[3] > 16000 && count[3] < 21500);
    assert(hazard_detail::random_tower_height(1) == 1);
    pass("lock_free_skip_list: tower heights are geometric, a quarter as many at each level");
}

void test_skip_order()
{
    {
        skip_owned m;
        static constexpr int n = 20000;
        // Inserted in a scattered order: 7919 is prime to 20000, so every key appears once
        for (int i = 0; i < n; ++i)
            assert(m.emplace((i * 7919) % n * 3, i));
        assert(m.size() == std::size_t(n));

        int expect = 0;
        m.for_each([&](const int& k, const tracked& t) {
            assert(k == expect && t.sound());
            expect += 3;
        });
        assert(expect == n * 3);

        int first = -1;
        assert(m.visit_first([&](const int& k, const tracked&) { first = k; }) && first == 0);

        // The first key not less than the one asked for: itself, the next one up, or none
        int got = -1;
        assert(m.visit_at_least(300, [&](const int& k, const tracked&) { got = k; }) && got == 300);
        assert(m.visit_at_least(301, [&](const int& k, const tracked&) { got = k; }) && got == 303);
        assert(m.visit_at_least(-50, [&](const int& k, const tracked&) { got = k; }) && got == 0);
        assert(!m.visit_at_least(n * 3, [&](const int& k, const tracked&) { got = k; }) && got == 0);

        // A range: from a key, until f says stop
        std::vector<int> range;
        m.for_each_from(1000, [&](const int& k, const tracked&) {
            if (k > 1015)
                return false;
            range.push_back(k);
            return true;
        });
        assert((range == std::vector<int>{1002, 1005, 1008, 1011, 1014}));

        for (int k = 0; k < n * 3; k += 6)
            assert(m.erase(k));
        expect = 3;
        m.for_each([&](const int& k, const tracked&) {
            assert(k == expect);
            expect += 6;
        });
        assert(expect == n * 3 + 3 && m.size() == std::size_t(n / 2));
        assert(m.visit_first([&](const int& k, const tracked&) { first = k; }) && first == 3);
        assert(m.visit_at_least(6, [&](const int& k, const tracked&) { got = k; }) && got == 9);

        skip_owned none;
        assert(!none.visit_first([&](const int&, const tracked&) {}) &&
               !none.visit_at_least(0, [&](const int&, const tracked&) {}));
    }
    assert(tracked::alive.load() == 0);
    pass("lock_free_skip_list: 20,000 scattered keys come back in order; first, at-least and range queries");
}

void test_skip_descending_and_strings()
{
    lock_free_skip_list<int, int, std::greater<int>> high_first;
    for (int k : {5, 1, 9, 3, 7})
        assert(high_first.emplace(k, k * 10));
    std::vector<int> order;
    high_first.for_each([&](const int& k, const int& v) {
        assert(v == k * 10);
        order.push_back(k);
    });
    assert((order == std::vector<int>{9, 7, 5, 3, 1}));

    lock_free_skip_list<std::string, std::string> names;
    assert(names.emplace("mike", "m") && names.emplace("alpha", "a") && names.emplace("zulu", "z"));
    assert(!names.insert_or_assign("alpha", std::string("A")) && names.find("alpha").value() == "A");
    std::string joined;
    names.for_each([&](const std::string& k, const std::string& v) { joined += k + "=" + v + " "; });
    assert(joined == "alpha=A mike=m zulu=z ");
    pass("lock_free_skip_list: a Compare of one's own; string keys and values");
}

// Even keys stay; odd keys are inserted and erased around them. A walk must see every even key, once, in order,
// and a lookup of an even key must never miss, whatever the index is doing above it.
void test_skip_walk_under_churn()
{
    {
        skip_owned m;
        static constexpr int keys = 2000;
        for (int k = 0; k < keys; k += 2)
            assert(m.emplace(k, k));
        std::atomic<bool> stop{false};
        std::vector<std::thread> churn;
        for (int t = 0; t < 3; ++t)
            churn.emplace_back([&, t] {
                std::uint32_t x = std::uint32_t(t + 1);
                while (!stop.load()) {
                    x = x * 1664525u + 1013904223u;
                    const int k = int((x >> 8) % (keys / 2)) * 2 + 1;
                    if ((x >> 30) & 1u)
                        m.emplace(k, k);
                    else
                        m.erase(k);
                }
            });
        std::uint32_t x = 99;
        for (int walk = 0; walk < 300; ++walk) {
            int expect = 0, previous = -1;
            m.for_each([&](const int& k, const tracked& t) {
                assert(t.sound() && t.v == k && k > previous);
                previous = k;
                if (k % 2 == 0) {
                    assert(k == expect);
                    expect += 2;
                }
            });
            assert(expect == keys);
            for (int i = 0; i < 2000; ++i) {
                x = x * 1664525u + 1013904223u;
                const int k = int((x >> 8) % (keys / 2)) * 2;
                assert(m.contains(k));
                int got = -1;
                assert(m.visit_at_least(k - 1, [&](const int& found, const tracked&) { got = found; }));
                assert(got == k - 1 || got == k);
            }
        }
        stop.store(true);
        for (auto& t : churn)
            t.join();
    }
    assert(tracked::alive.load() == 0);
    pass("lock_free_skip_list: lasting keys are never missed, by a lookup or a walk, while their neighbours churn");
}

// Keys that are replaced over and over are never absent and never torn
void test_skip_replace_under_readers()
{
    {
        skip_owned m;
        static constexpr int keys = 64;
        for (int k = 0; k < keys; ++k)
            assert(m.emplace(k, k));
        std::atomic<bool> stop{false};
        std::vector<std::thread> ts;
        for (int w = 0; w < 2; ++w)
            ts.emplace_back([&, w] {
                std::uint32_t x = std::uint32_t(w + 3);
                for (int i = 0; i < 60000; ++i) {
                    x = x * 1664525u + 1013904223u;
                    const int k = int((x >> 8) % keys);
                    assert(!m.insert_or_assign(k, tracked(k + keys * int((x >> 16) % 1000))));
                }
            });
        for (int r = 0; r < 3; ++r)
            ts.emplace_back([&, r] {
                std::uint32_t x = std::uint32_t(r + 17);
                while (!stop.load()) {
                    x = x * 1664525u + 1013904223u;
                    const int k = int((x >> 8) % keys);
                    bool right = false;
                    assert(m.visit(k, [&](const tracked& t) { right = t.sound() && t.v % keys == k; }));
                    assert(right);
                }
            });
        ts[0].join();
        ts[1].join();
        stop.store(true);
        for (std::size_t r = 2; r < ts.size(); ++r)
            ts[r].join();
        assert(m.size() == std::size_t(keys));
        int expect = 0;
        m.for_each([&](const int& k, const tracked& t) {
            assert(k == expect && t.v % keys == k);
            ++expect;
        });
        assert(expect == keys);
    }
    assert(tracked::alive.load() == 0);
    pass("lock_free_skip_list: a key whose value is replaced 120,000 times is never absent and never torn");
}

// Inserters, erasers and replacers on the same few keys: the inserter of a node and its remover meet while the
// tower is still going up, which is the handover the node's state decides
void test_skip_insert_meets_erase()
{
    {
        skip_owned m;
        static constexpr int keys = 8;
        std::atomic<bool> go{false};
        std::vector<std::thread> ts;
        for (int t = 0; t < 6; ++t)
            ts.emplace_back([&, t] {
                std::uint32_t x = std::uint32_t(t * 131 + 7);
                spin_until([&] { return go.load(); });
                for (int i = 0; i < 80000; ++i) {
                    x = x * 1664525u + 1013904223u;
                    const int k = int((x >> 8) % keys);
                    switch (t % 3) {
                    case 0:
                        m.emplace(k, k);
                        break;
                    case 1:
                        m.erase(k);
                        break;
                    default:
                        m.insert_or_assign(k, tracked(k));
                        break;
                    }
                }
            });
        go.store(true);
        for (auto& t : ts)
            t.join();
        std::size_t left = 0;
        int previous = -1;
        m.for_each([&](const int& k, const tracked& t) {
            assert(k > previous && t.v == k && t.sound());
            previous = k;
            ++left;
        });
        assert(left == m.size() && left <= std::size_t(keys));
    }
    assert(tracked::alive.load() == 0);
    pass("lock_free_skip_list: inserts, erases and replacements of the same 8 keys from 6 threads leave nothing behind");
}

void test_skip_with_reclaimer()
{
    {
        using quiet = lock_free_skip_list<int, tracked, std::less<int>, hazard_owned<hand_over_batches<>>>;
        quiet m;
        hazard_reclaimer reclaimer(m.domain());
        std::vector<std::thread> ts;
        for (int t = 0; t < 4; ++t)
            ts.emplace_back([&, t] {
                for (int i = 0; i < 20000; ++i) {
                    const int k = t * 100000 + (i % 500);
                    m.insert_or_assign(k, tracked(i));
                    if (i % 3 == 0)
                        m.erase(k);
                }
            });
        for (auto& t : ts)
            t.join();
    }
    assert(tracked::alive.load() == 0);
    pass("lock_free_skip_list: with hand_over_batches and a reclaimer thread, nothing is left behind");
}

// ---- linearizability -----------------------------------------------------------------------------------------

struct list_calls {
    using structure = harris_michael_list<int>;
    static constexpr bool assigns = false;
    static bool insert(structure& s, int k, int) { return s.insert(k); }
    static bool assign(structure&, int, int) { return false; }
    static bool erase(structure& s, int k) { return s.erase(k); }
    static bool find(structure& s, int k, int& v)
    {
        v = k;                                      // a set: the model's value is the key
        return s.contains(k);
    }
};
template <typename Hash>
struct map_calls {
    using structure = lock_free_hash_map<int, int, Hash>;
    static constexpr bool assigns = true;
    static bool insert(structure& s, int k, int v) { return s.insert(k, v); }
    static bool assign(structure& s, int k, int v) { return s.insert_or_assign(k, v); }
    static bool erase(structure& s, int k) { return s.erase(k); }
    static bool find(structure& s, int k, int& v)
    {
        const auto found = s.find(k);
        if (found)
            v = *found;
        return found.has_value();
    }
};

struct skip_calls {
    using structure = lock_free_skip_list<int, int>;
    static constexpr bool assigns = true;
    static bool insert(structure& s, int k, int v) { return s.insert(k, v); }
    static bool assign(structure& s, int k, int v) { return s.insert_or_assign(k, v); }
    static bool erase(structure& s, int k) { return s.erase(k); }
    static bool find(structure& s, int k, int& v)
    {
        const auto found = s.find(k);
        if (found)
            v = *found;
        return found.has_value();
    }
};

template <typename Calls>
void linearizable_histories(const char* name)
{
    using namespace linearizability;
    using kind = map_operation::kind;
    constexpr int threads = 3, each = 4, rounds = 400;
    for (int round = 0; round < rounds; ++round) {
        typename Calls::structure s;
        std::atomic<bool> go{false};
        std::vector<std::vector<map_operation>> per_thread(threads);
        std::vector<std::thread> ts;
        for (int t = 0; t < threads; ++t)
            ts.emplace_back([&, t] {
                std::uint32_t x = std::uint32_t(round * 31 + t * 7 + 1);
                spin_until([&] { return go.load(); });
                for (int i = 0; i < each; ++i) {
                    x = x * 1664525u + 1013904223u;
                    map_operation op;
                    op.key = int((x >> 8) % 3);     // three keys, so the threads collide
                    switch ((x >> 20) % 4) {
                    case 0:
                        op.what = kind::insert;
                        break;
                    case 1:
                        op.what = Calls::assigns ? kind::assign : kind::insert;
                        break;
                    case 2:
                        op.what = kind::erase;
                        break;
                    default:
                        op.what = kind::find;
                        break;
                    }
                    // A set's value is its key; a map's says which operation wrote it
                    op.value = Calls::assigns ? t * 100 + i : op.key;
                    per_thread[std::size_t(t)].push_back(record(op, [&](map_operation& o) {
                        switch (o.what) {
                        case kind::insert:
                            o.ok = Calls::insert(s, o.key, o.value);
                            break;
                        case kind::assign:
                            o.ok = Calls::assign(s, o.key, o.value);
                            break;
                        case kind::erase:
                            o.ok = Calls::erase(s, o.key);
                            break;
                        case kind::find:
                            o.ok = Calls::find(s, o.key, o.value);
                            break;
                        }
                    }));
                }
            });
        go.store(true);
        for (auto& t : ts)
            t.join();
        std::vector<map_operation> history;
        for (auto& h : per_thread)
            history.insert(history.end(), h.begin(), h.end());
        assert(linearizable<map_model>(history));
    }
    pass(name);
}

void test_map_checker_rejects_a_wrong_history()
{
    using namespace linearizability;
    using kind = map_operation::kind;
    auto op = [](kind what, int key, int value, bool ok, std::uint64_t called, std::uint64_t returned) {
        map_operation o;
        o.what = what;
        o.key = key;
        o.value = value;
        o.ok = ok;
        o.called = called;
        o.returned = returned;
        return o;
    };
    // One after the other: insert, then find sees it
    assert(linearizable<map_model>(std::vector<map_operation>{op(kind::insert, 1, 5, true, 0, 1), op(kind::find, 1, 5, true, 2, 3)}));
    // A find that misses a key whose insert had returned
    assert(!linearizable<map_model>(std::vector<map_operation>{op(kind::insert, 1, 5, true, 0, 1), op(kind::find, 1, 0, false, 2, 3)}));
    // The same miss is fine when the two overlap
    assert(linearizable<map_model>(std::vector<map_operation>{op(kind::insert, 1, 5, true, 0, 3), op(kind::find, 1, 0, false, 1, 2)}));
    // Two inserts of one key cannot both be new
    assert(!linearizable<map_model>(std::vector<map_operation>{op(kind::insert, 1, 5, true, 0, 3), op(kind::insert, 1, 6, true, 1, 2)}));
    // A find that answers a value nobody wrote last
    assert(!linearizable<map_model>(std::vector<map_operation>{op(kind::insert, 1, 5, true, 0, 1), op(kind::assign, 1, 6, false, 2, 3),
                                                              op(kind::find, 1, 5, true, 4, 5)}));
    // An erase that succeeds twice
    assert(!linearizable<map_model>(std::vector<map_operation>{op(kind::insert, 1, 5, true, 0, 1), op(kind::erase, 1, 0, true, 2, 3),
                                                              op(kind::erase, 1, 0, true, 4, 5)}));
    pass("linearizability checker: accepts what a map could do and refuses what it could not");
}

} // namespace

void run_hazard_structures_tests()
{
    test_bit_helpers();

    list_basics<list_owned>("harris_michael_list: order, duplicates, erase, find, visit, element lifetime, moves");
    list_basics<list_static>("harris_michael_list: the same on the static domain");
    test_list_of_strings();
    list_accounting<list_owned>("harris_michael_list: 6 threads, every key's inserts and erases add up to what is left");
    list_accounting<list_static>("harris_michael_list: the same accounting on the static domain");
    test_list_walk_under_churn();

    map_basics<map_owned>("lock_free_hash_map: insert, replace, erase, find, visit, size, element lifetime, moves");
    map_basics<map_static>("lock_free_hash_map: the same on the static domain");
    test_map_grows();
    map_collisions<one_hash>("lock_free_hash_map: 300 keys with one hash between them");
    map_collisions<few_hashes>("lock_free_hash_map: 300 keys with sixteen hashes between them");
    test_map_strings_and_atomics();
    map_accounting<map_owned>("lock_free_hash_map: 6 threads, every key's inserts and erases add up to what is left");
    map_accounting<map_static>("lock_free_hash_map: the same accounting on the static domain");
    map_accounting<lock_free_hash_map<int, tracked, few_hashes>>(
        "lock_free_hash_map: the same accounting with colliding hashes");
    test_map_readers_while_it_grows();
    test_map_replace_under_readers();
    test_map_with_reclaimer();

    test_map_checker_rejects_a_wrong_history();
    linearizable_histories<list_calls>("harris_michael_list: 400 recorded histories of 3 threads are linearizable");
    linearizable_histories<map_calls<std::hash<int>>>(
        "lock_free_hash_map: 400 recorded histories of 3 threads are linearizable");
    linearizable_histories<map_calls<one_hash>>(
        "lock_free_hash_map: 400 histories are linearizable when every key has the same hash");

    test_tower_heights();
    map_basics<skip_owned>("lock_free_skip_list: insert, replace, erase, find, visit, size, element lifetime, moves");
    map_basics<skip_static>("lock_free_skip_list: the same on the static domain");
    test_skip_order();
    test_skip_descending_and_strings();
    map_accounting<skip_owned>("lock_free_skip_list: 6 threads, every key's inserts and erases add up to what is left");
    map_accounting<skip_static>("lock_free_skip_list: the same accounting on the static domain");
    test_skip_walk_under_churn();
    test_skip_replace_under_readers();
    test_skip_insert_meets_erase();
    test_skip_with_reclaimer();
    linearizable_histories<skip_calls>("lock_free_skip_list: 400 recorded histories of 3 threads are linearizable");
}
