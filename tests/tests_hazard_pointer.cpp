//
//  tests_hazard_pointer.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - hazard pointers (concurrent/hazard_pointer.hpp) and the two structures built on them
//  (concurrent/treiber_stack.hpp, concurrent/michael_scott_queue.hpp).
//
//  The domains: a protected node survives a scan and an unprotected one does not; a thread's exit, a domain's
//  destruction and a move each leave every node accounted for; handles cross threads; the reclamations do what
//  they say; the standard's interface behaves as the standard says (and, where the standard library has
//  <hazard_pointer>, the same test body runs against it). The structures: order, element lifetime, moves under the
//  rule of zero, every element exactly once under contention, and linearizability of small recorded histories.
//

#include "test_helpers.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(__has_include)
#if __has_include(<version>)
#include <version>
#endif
#endif
#if defined(__cpp_lib_hazard_pointer)
#include <hazard_pointer>
#endif

#include "../TSMoveables/concurrent/hazard_pointer.hpp"
#include "../TSMoveables/concurrent/michael_scott_queue.hpp"
#include "../TSMoveables/concurrent/treiber_stack.hpp"
#include "../TSMoveables/interfaces/hazard_reclamation.hpp"
#include "support/linearizability.hpp"

using namespace snicholls;

namespace {

// A node that counts itself, and carries a value and its complement so a reader can tell torn or freed memory
struct counted : hazard_link<counted> {
    static inline std::atomic<int> alive{0};
    std::uint64_t value;
    std::uint64_t check;
    explicit counted(std::uint64_t v = 0) : value(v), check(~v) { ++alive; }
    ~counted()
    {
        value = 0xdeaddeaddeaddeadull;
        check = 0xdeaddeaddeaddeadull;
        --alive;
    }
};

// An element that counts itself, for the structures
struct element {
    static inline std::atomic<int> alive{0};
    int v{0};
    explicit element(int x = 0) : v(x) { ++alive; }
    element(const element& o) : v(o.v) { ++alive; }
    element(element&& o) noexcept : v(o.v) { ++alive; }
    element& operator=(const element&) = default;
    element& operator=(element&&) = default;
    ~element() { --alive; }
};

// ---- the domains ---------------------------------------------------------------------------------------------

// The promises about moves and copies, as the compiler sees them
static_assert(std::is_move_constructible_v<hazard_domain<counted>> && std::is_move_assignable_v<hazard_domain<counted>> &&
              !std::is_copy_constructible_v<hazard_domain<counted>>);
static_assert(std::is_nothrow_move_constructible_v<basic_hazard_pointer<hazard_domain<counted>>> &&
              !std::is_copy_constructible_v<basic_hazard_pointer<hazard_domain<counted>>>);
static_assert(!std::is_move_constructible_v<hazard_guard<hazard_domain<counted>>> &&
              !std::is_copy_constructible_v<hazard_guard<hazard_domain<counted>>>);
static_assert(std::is_nothrow_move_constructible_v<hazard_pointer> && std::is_nothrow_default_constructible_v<hazard_pointer>);
static_assert(std::is_empty_v<static_hazard_domain<counted>>);
// A handle is a slot and where to return it: two pointers
static_assert(sizeof(hazard_pointer) == 2 * sizeof(void*));

template <typename Domain>
void protected_survives(const Domain& d, const char* name)
{
    assert(counted::alive.load() == 0);
    std::atomic<counted*> src{new counted(7)};
    auto& me = d.local();
    counted* p = me.protect(0, src);
    assert(p != nullptr && p->value == 7);

    src.store(nullptr);                     // unlink
    me.retire(p);
    assert(me.collect() == 1);              // still held in slot 0: it waits
    assert(counted::alive.load() == 1 && p->value == 7 && p->check == ~std::uint64_t(7));

    me.clear(0);
    assert(me.collect() == 0 && counted::alive.load() == 0);

    // try_protect: true when the source still holds the pointer, false and updated when it moved on
    counted* a = new counted(1);
    counted* b = new counted(2);
    src.store(a);
    counted* seen = a;
    assert(me.try_protect(0, seen, src) && seen == a);
    src.store(b);
    seen = a;
    assert(!me.try_protect(0, seen, src) && seen == b);
    me.clear(0);
    me.retire(a);
    me.retire(b);
    assert(me.collect() == 0 && counted::alive.load() == 0);
    pass(name);
}

void test_scans_are_amortised()
{
    hazard_domain<counted> d;
    for (int i = 0; i < 5000; ++i)
        d.retire(new counted);
    // scan_on_retire: with 2 slots the threshold is its floor, so fewer than that can be waiting
    assert(counted::alive.load() < int(scan_on_retire::floor()));
    assert(d.collect() == 0 && counted::alive.load() == 0);

    hazard_domain<counted, 1, hazard_delete, scan_every<4>> tight;
    for (int i = 0; i < 4; ++i)
        tight.retire(new counted);
    assert(counted::alive.load() == 0);     // the fourth retire scanned
    pass("hazard domain: retiring scans by itself, at the bound its reclamation sets");
}

void test_thread_exit_and_block_reuse()
{
    hazard_domain<counted> d;
    (void)d.local();
    for (int round = 0; round < 8; ++round) {
        std::thread t([&] {
            for (int i = 0; i < 10; ++i)
                d.retire(new counted);          // below the threshold: the thread exits holding them
        });
        t.join();
    }
    assert(counted::alive.load() == 80);        // handed to the domain, not lost and not yet reclaimed
    assert(d.threads() == 2);                   // main's block, and one the eight threads took in turn
    assert(d.collect() == 0 && counted::alive.load() == 0);
    pass("hazard domain: a thread that exits hands over its nodes and leaves its block for the next");
}

void test_destruction_reclaims()
{
    {
        hazard_domain<counted> d;
        for (int i = 0; i < 10; ++i)
            d.retire(new counted);
        std::thread t([&] {
            for (int i = 0; i < 10; ++i)
                d.retire(new counted);
        });
        t.join();
        assert(counted::alive.load() == 20);
    }
    assert(counted::alive.load() == 0);

    // A thread that used a domain may outlive it: the engine stays until the thread lets go
    std::atomic<int> stage{0};
    std::thread survivor;
    {
        hazard_domain<counted> d;
        survivor = std::thread([&] {
            d.retire(new counted);
            stage.store(1);
            spin_until([&] { return stage.load() == 2; });
        });
        spin_until([&] { return stage.load() == 1; });
    }
    assert(counted::alive.load() == 0);         // the domain reclaimed the survivor's node as it went
    stage.store(2);
    survivor.join();
    pass("hazard domain: destroying one reclaims everything retired to it, and its threads may exit later");
}

// Rule of zero: a class with a domain, atomics and a handle, and no special members of its own
struct composite {
    hazard_domain<counted> domain;
    basic_hazard_pointer<hazard_domain<counted>> handle;
    std::vector<int> other{1, 2, 3};
};
static_assert(std::is_move_constructible_v<composite> && std::is_move_assignable_v<composite>);

void test_moves()
{
    {
        hazard_domain<counted> a;
        for (int i = 0; i < 5; ++i)
            a.retire(new counted);
        hazard_domain<counted> b(std::move(a));         // b has a's engine and its five nodes; a is fresh
        assert(counted::alive.load() == 5);
        a.retire(new counted);
        assert(a.collect() == 0 && counted::alive.load() == 5);   // a is a working domain, and does not see b's
        assert(b.collect() == 0 && counted::alive.load() == 0);
        b.retire(new counted);
        a.retire(new counted);
        a = std::move(b);                               // a's own node is reclaimed, b's comes over
        assert(counted::alive.load() == 1);
    }
    assert(counted::alive.load() == 0);

    {
        composite c;
        c.handle = basic_hazard_pointer<hazard_domain<counted>>(c.domain);
        std::atomic<counted*> src{new counted(9)};
        counted* p = c.handle.protect(src);
        std::vector<composite> v;
        v.push_back(std::move(c));
        v.emplace_back();
        v.reserve(64);                                   // moves them again
        assert(v[0].other.size() == 3);
        src.store(nullptr);
        v[0].domain.retire(p);                           // the handle moved with its domain, still protecting
        assert(v[0].domain.collect() == 1 && p->value == 9);
    }
    pass("hazard domain: moveable, and a class composed from it keeps the rule of zero");
}

// A Reclaim that retires: reclaiming a node retires its child to the same domain
struct tree;
struct retire_child {
    void operator()(tree* p) const noexcept;
};
struct tree : hazard_link<tree> {
    static inline std::atomic<int> alive{0};
    tree* child = nullptr;
    tree() { ++alive; }
    ~tree() { --alive; }
};
using tree_domain = static_hazard_domain<tree, 1, retire_child, scan_every<1>>;
void retire_child::operator()(tree* p) const noexcept
{
    if (p->child != nullptr)
        tree_domain::retire(p->child);
    delete p;
}

void test_reclaim_may_retire()
{
    tree* root = nullptr;
    for (int i = 0; i < 500; ++i) {
        tree* t = new tree;
        t->child = root;
        root = t;
    }
    tree_domain::retire(root);                  // scan_every<1>: scans at once, and its Reclaim retires the child
    assert(tree::alive.load() == 499);          // which waited, rather than being reclaimed inside the scan
    int scans = 0;
    while (tree::alive.load() != 0) {
        (void)tree_domain::collect();
        ++scans;
    }
    assert(scans == 499);                       // one level per scan
    pass("hazard domain: a Reclaim may retire to its own domain; what it retires waits for the next scan");
}

void test_many_domains_on_one_thread()
{
    // More domains than the thread's cache has ways, used in turn: every one is found again, and all are left
    {
        std::vector<hazard_domain<counted>> domains(9);
        std::vector<std::atomic<counted*>> src(9);
        for (int round = 0; round < 200; ++round)
            for (std::size_t i = 0; i < domains.size(); ++i) {
                auto& me = domains[i].local();
                counted* fresh = new counted(std::uint64_t(round));
                counted* old = src[i].exchange(fresh);
                counted* p = me.protect(0, src[i]);
                assert(p == fresh && p->check == ~p->value);
                me.clear(0);
                if (old != nullptr)
                    me.retire(old);
            }
        for (std::size_t i = 0; i < domains.size(); ++i)
            domains[i].retire(src[i].load());
    }
    assert(counted::alive.load() == 0);
    // And domains that come and go: the thread lets go of each one that was destroyed
    for (int i = 0; i < 1000; ++i) {
        hazard_domain<counted> d;
        d.retire(new counted);
    }
    assert(counted::alive.load() == 0);
    pass("hazard domain: one thread across nine domains at once, and a thousand in turn");
}

// A handle that outlives its thread's hold on the domain: a thread_local constructed before the thread joined
struct late_holder {
    basic_hazard_pointer<static_hazard_domain<counted>> handle;
};

void test_handle_destroyed_late_in_thread_exit()
{
    static_hazard_domain<counted> d;
    std::atomic<counted*> src{new counted(21)};
    std::thread t([&] {
        thread_local late_holder late;          // constructed first, so destroyed after the thread's slots are gone
        late.handle = basic_hazard_pointer<static_hazard_domain<counted>>(d);
        assert(late.handle.protect(src)->value == 21);
    });
    t.join();
    counted* p = src.exchange(nullptr);
    d.retire(p);
    assert(d.collect() == 0 && counted::alive.load() == 0);     // the slot was cleared and returned
    basic_hazard_pointer<static_hazard_domain<counted>> again(d);
    assert(!again.empty());
    pass("hazard pointer handles: one destroyed late in its thread's exit still returns its slot");
}

template <typename Domain>
void handles(const Domain& d, const char* name)
{
    using handle = basic_hazard_pointer<Domain>;
    std::atomic<counted*> src{new counted(11)};

    handle none;
    assert(none.empty());
    handle h(d);
    assert(!h.empty());
    counted* p = h.protect(src);
    assert(p->value == 11);

    handle moved(std::move(h));                 // the protection moves with the slot
    assert(h.empty() && !moved.empty());
    src.store(nullptr);
    d.retire(p);
    assert(d.collect() == 1 && counted::alive.load() == 1);

    // To another thread: used there, and destroyed there
    std::thread other([&d, held = std::move(moved)]() mutable {
        assert(d.collect() == 0);               // nothing retired on this thread, and main's node is not its own
        assert(counted::alive.load() == 1);     // still protected, by a handle this thread now owns
        held.reset_protection();
    });
    other.join();
    assert(d.collect() == 0 && counted::alive.load() == 0);

    // More handles at once than a block holds, then all returned
    {
        std::vector<handle> many;
        for (int i = 0; i < 40; ++i)
            many.emplace_back(d);
        counted* q = new counted(3);
        src.store(q);
        for (auto& m : many)
            assert(m.protect(src) == q);
        src.store(nullptr);
        d.retire(q);
        many.resize(1);
        assert(d.collect() == 1);               // one handle is enough
        swap(many[0], none);
        assert(many[0].empty() && !none.empty());
        assert(d.collect() == 1);               // and it went with the swap
        none.reset_protection();
        assert(d.collect() == 0);
    }

    // The immovable form
    {
        counted* q = new counted(5);
        src.store(q);
        hazard_guard<Domain> g(d);
        assert(g.protect(src) == q);
        src.store(nullptr);
        d.retire(q);
        assert(d.collect() == 1);
    }
    assert(d.collect() == 0 && counted::alive.load() == 0);
    pass(name);
}

void test_reclaimer_thread()
{
    using domain = hazard_domain<counted, 1, hazard_delete, hand_over_batches<8>>;
    domain d;
    for (int i = 0; i < 64; ++i)
        d.retire(new counted);
    assert(counted::alive.load() == 64);        // handed over eight at a time, and nobody scans
    {
        hazard_reclaimer<domain> reclaimer(d, std::chrono::microseconds(100));
        spin_until([] { return counted::alive.load() == 0; });      // its thread did, not this one
        std::vector<std::thread> workers;
        for (int t = 0; t < 4; ++t)
            workers.emplace_back([&] {
                for (int i = 0; i < 2000; ++i)
                    d.retire(new counted);
            });
        for (auto& w : workers)
            w.join();
        hazard_reclaimer<domain> moved(std::move(reclaimer));       // moveable, like everything here
    }
    assert(counted::alive.load() == 0);         // stopping scans once more, after the workers' last batches
    pass("hazard reclaimer: with hand_over_batches, a dedicated thread reclaims and workers never scan");
}

// Readers chase a pointer that writers keep replacing. A reader that ever saw freed or torn memory fails the
// value/check test; under AddressSanitizer it stops at the read.
template <typename Domain>
void stress(const Domain& d, const char* name)
{
    std::atomic<counted*> shared{new counted(0)};
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> reads{0};
    std::atomic<int> bad{0};

    std::vector<std::thread> threads;
    for (int r = 0; r < 4; ++r)
        threads.emplace_back([&, r] {
            std::uint64_t mine = 0;
            if (r % 2 == 0) {
                auto& me = d.local();
                while (!stop.load(std::memory_order_relaxed)) {
                    counted* p = me.protect(0, shared);
                    if (p->check != ~p->value)
                        ++bad;
                    me.clear(0);
                    ++mine;
                }
            } else {
                basic_hazard_pointer<Domain> h(d);
                while (!stop.load(std::memory_order_relaxed)) {
                    counted* p = h.protect(shared);
                    if (p->check != ~p->value)
                        ++bad;
                    h.reset_protection();
                    ++mine;
                }
            }
            reads += mine;
        });
    for (int w = 0; w < 2; ++w)
        threads.emplace_back([&, w] {
            for (std::uint64_t i = 1; i <= 20000; ++i) {
                counted* fresh = new counted(i * 2 + std::uint64_t(w));
                counted* old = shared.exchange(fresh);
                d.retire(old);
            }
        });
    for (std::size_t i = 4; i < threads.size(); ++i)
        threads[i].join();
    stop.store(true);
    for (std::size_t i = 0; i < 4; ++i)
        threads[i].join();

    assert(bad.load() == 0);
    assert(reads.load() > 0);
    d.retire(shared.exchange(nullptr));
    assert(d.collect() == 0 && counted::alive.load() == 0);
    pass(name);
}

// ---- the standard's interface ----------------------------------------------------------------------------------

struct ours {
    template <typename T, typename D = std::default_delete<T>>
    using obj_base = snicholls::hazard_pointer_obj_base<T, D>;
    using pointer = snicholls::hazard_pointer;
    static pointer make() { return snicholls::make_hazard_pointer(); }
};
#if defined(__cpp_lib_hazard_pointer)
struct standard {
    template <typename T, typename D = std::default_delete<T>>
    using obj_base = std::hazard_pointer_obj_base<T, D>;
    using pointer = std::hazard_pointer;
    static pointer make() { return std::make_hazard_pointer(); }
};
#endif

inline std::atomic<int> std_deleted{0};

// One body, written to C++26's <hazard_pointer> and nothing else
template <typename Lib>
void standard_interface()
{
    struct counting_delete {
        int* extra = nullptr;                   // a deleter with state
        void operator()(void* p) const
        {
            ++std_deleted;
            if (extra)
                ++*extra;
            ::operator delete(p);
        }
    };
    struct plain : Lib::template obj_base<plain> {
        int v = 42;
    };
    struct custom : Lib::template obj_base<custom, counting_delete> {
        int v = 43;
    };

    typename Lib::pointer empty;
    assert(empty.empty());
    typename Lib::pointer h = Lib::make();
    assert(!h.empty());

    std::atomic<plain*> src{new plain};
    plain* p = h.protect(src);
    assert(p->v == 42);
    src.store(nullptr);
    p->retire();
    assert(p->v == 42);                         // retired and still readable: h holds it
    h.reset_protection();

    plain* a = new plain;
    plain* b = new plain;
    src.store(a);
    plain* seen = a;
    assert(h.try_protect(seen, src) && seen == a);
    src.store(b);
    seen = a;
    assert(!h.try_protect(seen, src) && seen == b);
    h.reset_protection(b);                      // publish by hand, then confirm
    assert(src.load() == b);
    h.reset_protection(nullptr);
    src.store(nullptr);
    a->retire();
    b->retire();

    typename Lib::pointer other = std::move(h);
    assert(h.empty() && !other.empty());
    swap(h, other);
    assert(!h.empty() && other.empty());
    h.swap(other);
    assert(h.empty() && !other.empty());

    int extra = 0;
    std_deleted.store(0);
    auto* c = new (::operator new(sizeof(custom))) custom;
    std::atomic<custom*> csrc{c};
    assert(other.protect(csrc) == c);
    csrc.store(nullptr);
    c->retire(counting_delete{&extra});
    other.reset_protection();
    // The standard does not say when; retiring enough nodes forces a scan in any implementation
    for (int i = 0; i < 4096 && std_deleted.load() == 0; ++i)
        (new plain)->retire();
    assert(std_deleted.load() == 1 && extra == 1);
}

void test_standard_interface()
{
    standard_interface<ours>();
    // The object pays one pointer for the reclaim function over the retired list's link, and nothing for an empty
    // deleter
    struct tiny : hazard_pointer_obj_base<tiny> {};
    static_assert(sizeof(tiny) == 2 * sizeof(void*));
    default_hazard_domain::collect();
#if defined(__cpp_lib_hazard_pointer)
    standard_interface<standard>();
    pass("hazard_pointer: the C++26 interface, the same test body against ours and the standard library's");
#else
    pass("hazard_pointer: the C++26 interface (this standard library has no <hazard_pointer> to run beside it)");
#endif
}

void test_standard_objects_in_own_domain()
{
    // More than the standard: hazard_pointer_obj_base objects in a domain that is a value
    struct item : hazard_pointer_obj_base<item> {
        counted body;
    };
    {
        hazard_domain<hazard_pointer_object, 1, hazard_detail::erased_reclaim> d;
        auto h = make_hazard_pointer(d);
        std::atomic<item*> src{new item};
        item* p = h.protect(src);
        src.store(nullptr);
        p->retire({}, d);
        assert(d.collect() == 1 && counted::alive.load() == 1);
        h.reset_protection();
        (new item)->retire({}, d);
    }
    assert(counted::alive.load() == 0);
    pass("hazard_pointer_obj_base: the standard's objects, retired to a domain of your own");
}

// ---- the structures ----------------------------------------------------------------------------------------------

template <typename Stack>
void stack_basics(const char* name)
{
    assert(element::alive.load() == 0);
    {
        Stack s;
        assert(s.empty());
        for (int i = 0; i < 100; ++i)
            s.emplace(i);
        s.push(element(100));
        const element e(101);
        s.push(e);
        assert(!s.empty());
        element out;
        for (int i = 101; i >= 50; --i) {
            assert(s.try_pop(out) && out.v == i);          // LIFO
        }
        auto top = s.try_pop();
        assert(top && top->v == 49);
        top.reset();
        assert(element::alive.load() == 49 + 1 + 1);       // 49 in the stack, `out`, and e: popped ones are gone

        Stack moved(std::move(s));                         // contents transfer, the source is empty and usable
        assert(s.empty() && !moved.empty());
        s.emplace(-1);
        assert(s.try_pop(out) && out.v == -1 && !s.try_pop(out));
        assert(moved.try_pop(out) && out.v == 48);
        s = std::move(moved);
        assert(moved.empty() && s.try_pop(out) && out.v == 47);
    }
    assert(element::alive.load() == 0);                    // destroyed with 47 elements still in it
    pass(name);
}

template <typename Queue>
void queue_basics(const char* name)
{
    assert(element::alive.load() == 0);
    {
        Queue q;
        assert(q.empty());
        element out;
        assert(!q.try_pop(out) && !q.try_pop().has_value());
        for (int i = 0; i < 100; ++i)
            q.emplace(i);
        q.push(element(100));
        const element e(101);
        q.push(e);
        for (int i = 0; i < 50; ++i) {
            assert(q.try_pop(out) && out.v == i);          // FIFO
        }
        auto front = q.try_pop();
        assert(front && front->v == 50);
        front.reset();
        assert(element::alive.load() == 51 + 1 + 1);

        Queue moved(std::move(q));
        assert(q.empty() && !moved.empty());
        q.emplace(-1);
        assert(q.try_pop(out) && out.v == -1 && !q.try_pop(out));
        assert(moved.try_pop(out) && out.v == 51);
        q = std::move(moved);
        assert(moved.empty() && q.try_pop(out) && out.v == 52);
        moved.emplace(7);                                  // the moved-from queue works
        assert(moved.try_pop(out) && out.v == 7);
    }
    assert(element::alive.load() == 0);
    pass(name);
}

void test_structures_compose()
{
    // Rule of zero again, and a type that only moves
    struct inbox {
        michael_scott_queue<std::unique_ptr<int>> letters;
        treiber_stack<std::unique_ptr<int>> spare;
        std::atomic<int> seen{0};
        inbox() = default;
        inbox(inbox&& o) noexcept(false) : letters(std::move(o.letters)), spare(std::move(o.spare)), seen(o.seen.load())
        {
        }
    };
    struct plain_owner {                                    // no special members at all
        michael_scott_queue<int> q;
        treiber_stack<int> s;
    };
    static_assert(std::is_move_constructible_v<plain_owner> && std::is_move_assignable_v<plain_owner> &&
                  !std::is_copy_constructible_v<plain_owner>);

    plain_owner a;
    a.q.push(1);
    a.s.push(2);
    std::vector<plain_owner> owners;
    owners.push_back(std::move(a));
    owners.emplace_back();
    owners.reserve(32);
    int out = 0;
    assert(owners[0].q.try_pop(out) && out == 1 && owners[0].s.try_pop(out) && out == 2);

    inbox in;
    in.letters.push(std::make_unique<int>(5));
    in.spare.push(std::make_unique<int>(6));
    inbox elsewhere(std::move(in));
    auto letter = elsewhere.letters.try_pop();
    auto spare = elsewhere.spare.try_pop();
    assert(letter && **letter == 5 && spare && **spare == 6);
    pass("treiber_stack, michael_scott_queue: members of a class with no special members; move-only elements");
}

// Every element pushed comes out exactly once, and (for a queue) each producer's elements in the order pushed
template <typename Structure>
void exactly_once(bool fifo, const char* name)
{
    constexpr int producers = 4, consumers = 4, each = 20000;
    {
        Structure s;
        std::atomic<int> producing{producers};
        std::vector<std::vector<int>> got(consumers);
        std::vector<std::thread> threads;
        for (int p = 0; p < producers; ++p)
            threads.emplace_back([&, p] {
                for (int i = 0; i < each; ++i)
                    s.emplace(p * each + i);
                --producing;
            });
        for (int c = 0; c < consumers; ++c)
            threads.emplace_back([&, c] {
                element out;
                for (;;) {
                    const bool finished = producing.load() == 0;    // read before the pop: empty after this is final
                    if (s.try_pop(out))
                        got[std::size_t(c)].push_back(out.v);
                    else if (finished)
                        break;
                }
            });
        for (auto& t : threads)
            t.join();

        std::vector<int> seen(std::size_t(producers) * each, 0);
        for (const auto& g : got) {
            std::vector<int> last(producers, -1);
            for (int v : g) {
                ++seen[std::size_t(v)];
                if (fifo) {
                    const int p = v / each;
                    assert(v > last[std::size_t(p)]);       // one consumer never sees a producer out of order
                    last[std::size_t(p)] = v;
                }
            }
        }
        for (int n : seen)
            assert(n == 1);
        assert(s.empty());
        (void)s.domain().collect();
    }
    assert(element::alive.load() == 0);
    pass(name);
}

template <typename Structure, typename Model>
void linearizable_histories(const char* name)
{
    using namespace linearizability;
    constexpr int threads = 3, each = 4, rounds = 400;
    for (int round = 0; round < rounds; ++round) {
        Structure s;
        std::atomic<bool> go{false};
        std::vector<std::vector<operation>> per_thread(threads);
        std::vector<std::thread> ts;
        for (int t = 0; t < threads; ++t)
            ts.emplace_back([&, t] {
                std::uint32_t x = std::uint32_t(round * 31 + t * 7 + 1);
                spin_until([&] { return go.load(); });
                for (int i = 0; i < each; ++i) {
                    x = x * 1664525u + 1013904223u;
                    if ((x >> 16) % 2 == 0)
                        per_thread[std::size_t(t)].push_back(record_push(s, t * 100 + i));
                    else
                        per_thread[std::size_t(t)].push_back(record_pop(s));
                }
            });
        go.store(true);
        for (auto& t : ts)
            t.join();
        std::vector<operation> history;
        for (auto& h : per_thread)
            history.insert(history.end(), h.begin(), h.end());
        assert(linearizable<Model>(history));
    }
    pass(name);
}

void test_checker_rejects_a_wrong_history()
{
    using namespace linearizability;
    // push 1 returned before push 2 was called, both before the pop: a stack must give 2 and a queue 1
    auto op = [](bool push, int v, bool found, std::uint64_t called, std::uint64_t returned) {
        operation o;
        o.is_push = push;
        o.value = v;
        o.found = found;
        o.called = called;
        o.returned = returned;
        return o;
    };
    const std::vector<operation> pops_1{op(true, 1, false, 0, 1), op(true, 2, false, 2, 3), op(false, 1, true, 4, 5)};
    const std::vector<operation> pops_2{op(true, 1, false, 0, 1), op(true, 2, false, 2, 3), op(false, 2, true, 4, 5)};
    assert(!linearizable<stack_model>(pops_1) && linearizable<stack_model>(pops_2));
    assert(linearizable<queue_model>(pops_1) && !linearizable<queue_model>(pops_2));
    // Overlapping pushes may be ordered either way
    const std::vector<operation> overlap{op(true, 1, false, 0, 3), op(true, 2, false, 1, 2), op(false, 1, true, 4, 5)};
    assert(linearizable<stack_model>(overlap) && linearizable<queue_model>(overlap));
    // A pop that found nothing after a push returned is wrong for both
    const std::vector<operation> lost{op(true, 1, false, 0, 1), op(false, 0, false, 2, 3)};
    assert(!linearizable<stack_model>(lost) && !linearizable<queue_model>(lost));
    pass("linearizability checker: accepts the orders a stack and a queue allow, and no others");
}

void test_queue_with_reclaimer()
{
    using queue = michael_scott_queue<element, hazard_owned<hand_over_batches<>>>;
    {
        queue q;
        hazard_reclaimer<queue::domain_type> reclaimer(q.domain());
        std::atomic<long long> sum{0};
        std::vector<std::thread> threads;
        for (int p = 0; p < 2; ++p)
            threads.emplace_back([&] {
                for (int i = 1; i <= 20000; ++i)
                    q.emplace(i);
            });
        std::atomic<int> popped{0};
        for (int c = 0; c < 2; ++c)
            threads.emplace_back([&] {
                element out;
                while (popped.load() < 40000)
                    if (q.try_pop(out)) {
                        sum += out.v;
                        ++popped;
                    }
            });
        for (auto& t : threads)
            t.join();
        assert(sum.load() == 2LL * (20000LL * 20001LL / 2));
    }
    assert(element::alive.load() == 0);
    pass("michael_scott_queue: with hand_over_batches and a reclaimer thread, workers never scan");
}

} // namespace

void run_hazard_pointer_tests()
{
    {
        hazard_domain<counted> d;
        protected_survives(d, "hazard_domain: a protected node survives a scan; cleared, it is reclaimed");
    }
    protected_survives(static_hazard_domain<counted>(),
                       "static_hazard_domain: a protected node survives a scan; cleared, it is reclaimed");
    test_scans_are_amortised();
    test_thread_exit_and_block_reuse();
    test_destruction_reclaims();
    test_moves();
    test_reclaim_may_retire();
    test_many_domains_on_one_thread();
    test_handle_destroyed_late_in_thread_exit();
    {
        hazard_domain<counted> d;
        handles(d, "hazard pointer handles: moveable, across threads, more than a block, swap, and the guard");
    }
    handles(static_hazard_domain<counted>(), "hazard pointer handles: the same on the static domain");
    test_reclaimer_thread();
    {
        hazard_domain<counted> d;
        stress(d, "hazard_domain: readers by index and by handle against two writers, nothing freed under a reader");
    }
    stress(static_hazard_domain<counted>(), "static_hazard_domain: the same stress");
    {
        hazard_domain<counted, 2, hazard_delete, any_hazard_reclamation> d(
            hazard_delete(), any_hazard_reclamation::of(scan_every<8>()));
        stress(d, "hazard_domain: the same stress with the reclamation behind its virtual interface");
    }
    test_standard_interface();
    test_standard_objects_in_own_domain();

    stack_basics<treiber_stack<element>>("treiber_stack: LIFO, element lifetime, moves (its own domain)");
    stack_basics<treiber_stack<element, hazard_static<>>>("treiber_stack: the same on the static domain");
    queue_basics<michael_scott_queue<element>>("michael_scott_queue: FIFO, element lifetime, moves (its own domain)");
    queue_basics<michael_scott_queue<element, hazard_static<>>>("michael_scott_queue: the same on the static domain");
    test_structures_compose();
    exactly_once<treiber_stack<element>>(false, "treiber_stack: 4 producers, 4 consumers, every element exactly once");
    exactly_once<treiber_stack<element, hazard_static<>>>(false, "treiber_stack: exactly once on the static domain");
    exactly_once<michael_scott_queue<element>>(
        true, "michael_scott_queue: 4 producers, 4 consumers, exactly once and each producer in order");
    exactly_once<michael_scott_queue<element, hazard_static<>>>(
        true, "michael_scott_queue: exactly once and in order on the static domain");
    test_checker_rejects_a_wrong_history();
    linearizable_histories<treiber_stack<int>, linearizability::stack_model>(
        "treiber_stack: 400 recorded histories of 3 threads are linearizable");
    linearizable_histories<michael_scott_queue<int>, linearizability::queue_model>(
        "michael_scott_queue: 400 recorded histories of 3 threads are linearizable");
    test_queue_with_reclaimer();
}
