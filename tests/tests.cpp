//
//  tests.cpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - unit tests for the moveable primitives, plus main
//
//  Deliberately lightweight: cassert only, no test framework.
//  Build and run with `make test` from the repository root.
//

#include "test_helpers.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <iterator>
#include <string_view>
#include <shared_mutex>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "../TSMoveables/ts_moveables.hpp"

// Defined in the per-area test translation units
void run_synchronized_tests();
void run_circular_buffer_tests();
void run_intern_pool_tests();
void run_websocket_client_tests();
void run_disruptor_tests();
void run_signal_tests();
void run_mpmc_queue_tests();
void run_seqlock_tests();
void run_thread_pool_tests();
void run_parallel_for_tests();
void run_moveability_tests();
void run_tcp_tests();
void run_udp_tests();
void run_thread_placement_tests();
void run_message_transport_tests();
void run_latest_board_tests();
void run_event_loop_tests();
void run_http_server_tests();
void run_websocket_tests();
void run_ws_broadcast_hub_tests();
void run_ws_deflate_tests();
void run_logging_tests();
void run_http2_tests();
void run_global_tests();
void run_transport_concept_tests();
void run_transport_interface_tests();
void run_random_tests();
void run_hazard_pointer_tests();
void run_hazard_structures_tests();
void run_atomic_smart_ptr_tests();
void run_eventual_tests();
void run_concurrent_table_tests();
void run_concurrent_tree_tests();
void run_instrument_tree_tests();
void run_tree_query_tests();
void run_tree_stream_tests();
void run_tree_view_tests();
void run_protocol_delegate_concept_tests();
void run_protocol_delegate_interface_tests();
void run_ws_extension_concept_tests();
void run_ws_extension_interface_tests();
void run_loop_clock_concept_tests();
void run_table_row_concept_tests();
void run_table_row_interface_tests();
void run_bounded_queue_concept_tests();
void run_bounded_queue_interface_tests();
void run_queue_twins_tests();
void run_loop_clock_interface_tests();
void run_hazard_reclamation_concept_tests();
void run_hazard_reclamation_interface_tests();

using namespace snicholls;
using namespace std::chrono_literals;

// Some libstdc++ versions disable their pthread clocklock path under TSan but
// leave the steady_clock try_lock_until overloads of the timed mutexes calling
// it (GCC bug 113327), so those overloads fail to compile. Use system_clock
// deadlines for the timed-mutex tests there; every other build uses
// steady_clock as normal.
#if defined(_GLIBCXX_TSAN)
using deadline_clock = std::chrono::system_clock;
#else
using deadline_clock = std::chrono::steady_clock;
#endif

namespace {

// The constexpr constructors make statics of these types constant-initialized;
// constinit (C++20) is the compiler-enforced proof
#if defined(__cpp_constinit)
constinit moveable_atomic_int constinit_counter{7};
constinit moveable_atomic_flag constinit_flag{true};
constinit moveable_spin_lock constinit_lock;
#endif

// ------------------------------------------------- constexpr and noexcept ---

void test_constexpr_and_noexcept()
{
    static_assert(moveable_atomic_int::is_always_lock_free);
    static_assert(moveable_atomic_bool::is_always_lock_free);

    // try_lock and unlock throw nothing, as the standard requires of every
    // standard mutex; lock may throw std::system_error and stays unmarked
    static_assert(noexcept(std::declval<moveable_mutex<>&>().try_lock()));
    static_assert(noexcept(std::declval<moveable_mutex<>&>().unlock()));
    static_assert(!noexcept(std::declval<moveable_mutex<>&>().lock()));
    static_assert(noexcept(std::declval<moveable_shared_mutex&>().unlock_shared()));
    static_assert(noexcept(std::declval<moveable_spin_lock&>().lock()));

#if defined(__cpp_constinit)
    assert(constinit_counter.get() == 7);
    assert(constinit_flag.test());
    constinit_lock.lock();
    constinit_lock.unlock();
#endif

    pass("constexpr construction and noexcept guarantees");
}

// ---------------------------------------------------------- zero overhead ---

void test_zero_size_overhead()
{
    // The composition wrappers add nothing to the primitive they wrap -
    // this backs the "no overhead" claim in the README
    static_assert(sizeof(moveable_atomic<int>) == sizeof(std::atomic<int>));
    static_assert(sizeof(moveable_atomic<double>) == sizeof(std::atomic<double>));
    static_assert(sizeof(moveable_atomic_uint64_t) == sizeof(std::atomic<std::uint64_t>));
    static_assert(sizeof(moveable_atomic_flag) == sizeof(std::atomic<bool>));
    static_assert(sizeof(moveable_mutex<>) == sizeof(std::mutex));
    static_assert(sizeof(moveable_recursive_mutex) == sizeof(std::recursive_mutex));
    static_assert(sizeof(moveable_timed_mutex) == sizeof(std::timed_mutex));
    static_assert(sizeof(moveable_shared_mutex) == sizeof(std::shared_mutex));
    static_assert(sizeof(moveable_spin_lock) == sizeof(std::atomic<bool>));

    pass("zero size overhead (composition wrappers)");
}

// ---------------------------------------------------------------- atomics ---

void test_atomic_basics()
{
    moveable_atomic_int a{42};
    assert(a.get() == 42);
    assert(a.load() == 42);

    a.store(7);
    assert(a == 7);                         // operator T

    assert(a.exchange(9) == 7);
    assert(a.get() == 9);

    int expected = 9;
    assert(a.compare_exchange_strong(expected, 11));
    assert(a.get() == 11);
    expected = 999;
    assert(!a.compare_exchange_strong(expected, 0));
    assert(expected == 11);

    a = 100;                                // operator= from T
    assert(a.fetch_add(5) == 100);
    assert(a.fetch_sub(5) == 105);
    assert(a.get() == 100);
    assert(++a == 101);
    assert(a++ == 101);
    assert(a.get() == 102);
    assert(--a == 101);
    assert((a += 9) == 110);
    assert((a &= 0xFF) == 110);
    assert((a |= 0x01) == 111);
    assert((a ^= 0x02) == 109);

    moveable_atomic<unsigned> bits{0b1100};
    assert(bits.fetch_and(0b1010) == 0b1100);
    assert(bits.get() == 0b1000);
    assert(bits.fetch_or(0b0001) == 0b1000);
    assert(bits.fetch_xor(0b1001) == 0b1001);
    assert(bits.get() == 0b0000);

    (void)a.is_lock_free();

    // Non-integral specialisation still works for the value operations
    moveable_atomic<double> d{1.5};
    assert(d.get() == 1.5);
    d.store(2.5);
    assert(d.load() == 2.5);

    // A pointer moves by a distance, as std::atomic<T*> does
    int cells[8] = {};
    moveable_atomic<int*> cursor{cells};
    static_assert(std::is_same_v<moveable_atomic<int*>::difference_type, std::ptrdiff_t>);
    static_assert(std::is_same_v<moveable_atomic<int>::difference_type, int>);
    assert(cursor.fetch_add(3) == cells && cursor.load() == cells + 3);
    assert(cursor.fetch_sub(1) == cells + 3 && cursor.load() == cells + 2);
    assert((cursor += 4) == cells + 6 && (cursor -= 5) == cells + 1);
    assert(++cursor == cells + 2 && cursor++ == cells + 2 && --cursor == cells + 2 && cursor-- == cells + 2);
    assert(cursor.load() == cells + 1);
    moveable_atomic<int*> moved_cursor(std::move(cursor));
    assert(moved_cursor.load() == cells + 1);

    pass("atomic basics");
}

void test_atomic_copy_move()
{
    moveable_atomic_int a{42};

    moveable_atomic_int b(a);               // copy construct
    assert(b.get() == 42);

    moveable_atomic_int c = a;              // copy initialise (was broken by explicit)
    assert(c.get() == 42);

    moveable_atomic_int d(std::move(a));    // move construct
    assert(d.get() == 42);
    assert(a.get() == 42);                  // source unchanged by design

    moveable_atomic_int e;
    e = b;                                  // copy assign
    assert(e.get() == 42);
    e = 5;
    e = std::move(b);                       // move assign
    assert(e.get() == 42);

    std::atomic<int> raw{17};
    moveable_atomic_int f{raw};             // construct from std::atomic
    assert(f.get() == 17);

    static_assert(std::is_copy_constructible_v<moveable_atomic_int>);
    static_assert(std::is_move_constructible_v<moveable_atomic_int>);
    static_assert(std::is_copy_assignable_v<moveable_atomic_int>);
    static_assert(std::is_move_assignable_v<moveable_atomic_int>);

    pass("atomic copy/move");
}

void test_atomic_threaded()
{
    constexpr int n_threads = 8;
    constexpr int n_iters = 10000;

    moveable_atomic_int counter{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < n_threads; ++t)
        threads.emplace_back([&] {
            for (int i = 0; i < n_iters; ++i)
                ++counter;
        });
    for (auto& t : threads)
        t.join();
    assert(counter.get() == n_threads * n_iters);

    pass("atomic threaded increment");
}

void test_atomic_in_container()
{
    // The whole point: structs full of atomics get compiler-generated
    // copy/move and can live in vectors
    struct Stats {
        moveable_atomic_uint64_t hits{0};
        moveable_atomic_bool     enabled{true};
    };
    static_assert(std::is_move_constructible_v<Stats>);
    static_assert(std::is_copy_constructible_v<Stats>);

    std::vector<Stats> v;
    for (int i = 0; i < 100; ++i) {         // Forces reallocations
        v.emplace_back();
        v.back().hits.store(static_cast<std::uint64_t>(i));
    }
    for (int i = 0; i < 100; ++i)
        assert(v[static_cast<std::size_t>(i)].hits.get() == static_cast<std::uint64_t>(i));

    pass("atomic in vector");
}

void test_atomic_flag()
{
    moveable_atomic_flag f;
    assert(!f.test());
    assert(!f.test_and_set());              // returns previous value
    assert(f.test());
    assert(f.test_and_set());
    f.clear();
    assert(!f.test());

    moveable_atomic_flag set_flag{true};
    moveable_atomic_flag copied(set_flag);
    assert(copied.test());
    moveable_atomic_flag moved(std::move(set_flag));
    assert(moved.test());

    moveable_atomic_flag assigned;
    assigned = moved;
    assert(assigned.test());

    pass("atomic flag");
}

// ---------------------------------------------------------------- mutexes ---

void test_mutex_basics()
{
    moveable_mutex<> m;
    m.lock();
    m.unlock();
    assert(m.try_lock());
    m.unlock();

    {
        std::lock_guard< moveable_mutex<> > lock(m);
    }
    {
        std::unique_lock< moveable_mutex<> > lock(m);
        assert(lock.owns_lock());
    }

    pass("mutex basics");
}

void test_mutex_exclusion()
{
    constexpr int n_threads = 8;
    constexpr int n_iters = 10000;

    moveable_mutex<> m;
    long long counter = 0;                  // Deliberately not atomic
    std::vector<std::thread> threads;
    for (int t = 0; t < n_threads; ++t)
        threads.emplace_back([&] {
            for (int i = 0; i < n_iters; ++i) {
                std::lock_guard< moveable_mutex<> > lock(m);
                ++counter;
            }
        });
    for (auto& t : threads)
        t.join();
    assert(counter == static_cast<long long>(n_threads) * n_iters);

    pass("mutex mutual exclusion");
}

void test_mutex_move()
{
    // Moving an unlocked mutex succeeds
    moveable_mutex<> a;
    moveable_mutex<> b(std::move(a));
    b.lock();
    b.unlock();
    a.lock();                               // moved-from mutex remains usable
    a.unlock();

    moveable_mutex<> c;
    c = std::move(b);
    c.lock();
    c.unlock();

    // Moving a mutex locked by another thread throws
    moveable_mutex<> locked;
    moveable_atomic_bool release{false};
    std::thread holder([&] {
        locked.lock();
        spin_until([&] { return release.get(); });
        locked.unlock();
    });
    // Wait until the holder actually owns it
    spin_until([&] {
        if (locked.try_lock()) {
            locked.unlock();
            return false;
        }
        return true;
    });

    assert(throws_runtime_error([&] { moveable_mutex<> stolen(std::move(locked)); }));
    assert(throws_runtime_error([&] { moveable_mutex<> target; target = std::move(locked); }));

    release = true;
    holder.join();

    // After the holder released it, the move succeeds
    moveable_mutex<> fine(std::move(locked));
    fine.lock();
    fine.unlock();

    pass("mutex move semantics");
}

void test_mutex_variants()
{
    // Recursive
    moveable_recursive_mutex rm;
    rm.lock();
    rm.lock();
    assert(rm.try_lock());
    rm.unlock();
    rm.unlock();
    rm.unlock();

    // Timed
    moveable_timed_mutex tm;
    assert(tm.try_lock_for(10ms));
    tm.unlock();
    assert(tm.try_lock_until(deadline_clock::now() + 10ms));
    tm.unlock();

    // Shared - two simultaneous readers
    moveable_shared_mutex sm;
    sm.lock_shared();
    assert(sm.try_lock_shared());
    assert(!sm.try_lock());                 // writer blocked while readers hold it
    sm.unlock_shared();
    sm.unlock_shared();
    {
        std::shared_lock< moveable_shared_mutex > reader(sm);
        assert(reader.owns_lock());
    }
    sm.lock();
    sm.unlock();

    // Shared timed
    moveable_shared_timed_mutex stm;
    assert(stm.try_lock_shared_for(10ms));
    stm.unlock_shared();
    assert(stm.try_lock_shared_until(deadline_clock::now() + 10ms));
    stm.unlock_shared();

    // A shared-locked mutex refuses to move
    moveable_shared_mutex held;
    held.lock_shared();
    assert(throws_runtime_error([&] { moveable_shared_mutex stolen(std::move(held)); }));
    held.unlock_shared();

    pass("mutex variants (recursive/timed/shared)");
}

void test_mutex_in_container()
{
    struct Guarded {
        moveable_mutex<> m;
        int value{0};
    };
    std::vector<Guarded> v;
    for (int i = 0; i < 50; ++i) {          // Forces reallocations while unlocked
        v.emplace_back();
        v.back().value = i;
    }
    for (int i = 0; i < 50; ++i) {
        std::lock_guard< moveable_mutex<> > lock(v[static_cast<std::size_t>(i)].m);
        assert(v[static_cast<std::size_t>(i)].value == i);
    }

    pass("mutex in vector");
}

// -------------------------------------------------------------- spin lock ---

void test_spin_lock()
{
    moveable_spin_lock s;
    s.lock();
    assert(!s.try_lock());
    s.unlock();
    assert(s.try_lock());
    s.unlock();
    {
        std::lock_guard<moveable_spin_lock> lock(s);
    }
    {
        std::unique_lock<moveable_spin_lock> lock(s);
        assert(lock.owns_lock());
    }

    // Mutual exclusion
    constexpr int n_threads = 8;
    constexpr int n_iters = 10000;
    long long counter = 0;                  // Deliberately not atomic
    std::vector<std::thread> threads;
    for (int t = 0; t < n_threads; ++t)
        threads.emplace_back([&] {
            for (int i = 0; i < n_iters; ++i) {
                std::lock_guard<moveable_spin_lock> lock(s);
                ++counter;
            }
        });
    for (auto& t : threads)
        t.join();
    assert(counter == static_cast<long long>(n_threads) * n_iters);

    // Moving an unheld lock succeeds; the source stays usable
    moveable_spin_lock a;
    moveable_spin_lock b(std::move(a));
    b.lock();
    b.unlock();
    a.lock();
    a.unlock();
    moveable_spin_lock c;
    c = std::move(b);
    c.lock();
    c.unlock();

    // Moving a held lock throws
    moveable_spin_lock held;
    held.lock();
    assert(throws_runtime_error([&] { moveable_spin_lock stolen(std::move(held)); }));
    assert(throws_runtime_error([&] { moveable_spin_lock target; target = std::move(held); }));
    held.unlock();

    // In a vector
    struct Guarded {
        moveable_spin_lock lock;
        int value{0};
    };
    std::vector<Guarded> v;
    for (int i = 0; i < 50; ++i) {
        v.emplace_back();
        v.back().value = i;
    }
    for (int i = 0; i < 50; ++i) {
        std::lock_guard<moveable_spin_lock> lock(v[static_cast<std::size_t>(i)].lock);
        assert(v[static_cast<std::size_t>(i)].value == i);
    }

    pass("spin lock");
}

// --------------------------------------------------- condition variables ---

void test_condition_variable()
{
    moveable_mutex<> m;
    moveable_condition_variable<> cv;
    bool ready = false;
    bool processed = false;

    std::thread worker([&] {
        std::unique_lock<std::mutex> lock(m.native());
        cv.wait(lock, [&] { return ready; });
        processed = true;
        lock.unlock();
        cv.notify_all();
    });

    spin_until([&] { return cv.waiting() > 0; });

    // Moving while a thread waits throws
    assert(throws_runtime_error([&] { moveable_condition_variable<> stolen(std::move(cv)); }));
    assert(throws_runtime_error([&] { moveable_condition_variable<> target; target = std::move(cv); }));

    {
        std::lock_guard<std::mutex> lock(m.native());
        ready = true;
    }
    cv.notify_one();
    {
        std::unique_lock<std::mutex> lock(m.native());
        cv.wait(lock, [&] { return processed; });
    }
    worker.join();
    assert(processed);
    assert(cv.waiting() == 0);

    // Quiescent now - moving succeeds and the target works
    moveable_condition_variable<> cv2(std::move(cv));
    {
        std::unique_lock<std::mutex> lock(m.native());
        assert(cv2.wait_for(lock, 1ms, [] { return true; }));
        assert(cv2.wait_until(lock, std::chrono::steady_clock::now() + 1ms,
                              [] { return true; }));
    }

    pass("condition variable");
}

void test_condition_variable_any()
{
    // condition_variable_any waits directly on a moveable_mutex
    moveable_mutex<> m;
    moveable_condition_variable_any cv;
    bool ready = false;

    std::thread worker([&] {
        std::unique_lock< moveable_mutex<> > lock(m);
        cv.wait(lock, [&] { return ready; });
    });

    spin_until([&] { return cv.waiting() > 0; });
    {
        std::lock_guard< moveable_mutex<> > lock(m);
        ready = true;
    }
    cv.notify_all();
    worker.join();

    moveable_condition_variable_any cv2(std::move(cv));
    (void)cv2;

    pass("condition variable any");
}

// -------------------------------------------------------------- once flag ---

void test_once_flag()
{
    moveable_once_flag flag;
    assert(!flag.called());

    moveable_atomic_int runs{0};
    constexpr int n_threads = 8;
    std::vector<std::thread> threads;
    for (int t = 0; t < n_threads; ++t)
        threads.emplace_back([&] { call_once(flag, [&] { ++runs; }); });
    for (auto& t : threads)
        t.join();
    assert(runs.get() == 1);
    assert(flag.called());

    // Copy and move both preserve the "already ran" state
    moveable_once_flag copied(flag);
    assert(copied.called());
    copied.call_once([&] { ++runs; });
    assert(runs.get() == 1);                // Does not run again

    moveable_once_flag moved(std::move(flag));
    assert(moved.called());

    moveable_once_flag assigned;
    assigned = moved;
    assert(assigned.called());

    // A throwing callable does not consume the flag - matches std::call_once
    moveable_once_flag retry;
    bool threw = false;
    try {
        retry.call_once([] { throw std::logic_error("boom"); });
    } catch (const std::logic_error&) {
        threw = true;
    }
    assert(threw);
    assert(!retry.called());
    retry.call_once([] {});
    assert(retry.called());

    // Arguments are forwarded
    moveable_once_flag args_flag;
    int target = 0;
    args_flag.call_once([](int& t, int v) { t = v; }, target, 99);
    assert(target == 99);

    pass("once flag");
}

// -------------------------------------------------------------- semaphore ---

void test_semaphore()
{
    moveable_semaphore sem{2};
    assert(sem.available() == 2);
    sem.acquire();
    assert(sem.try_acquire());
    assert(!sem.try_acquire());             // Exhausted
    assert(!sem.try_acquire_for(1ms));
    sem.release(2);
    assert(sem.available() == 2);
    assert(sem.try_acquire_for(1ms));
    assert(sem.try_acquire_until(std::chrono::steady_clock::now() + 1ms));
    sem.release(2);

    // Blocked acquirer is woken by release
    moveable_semaphore gate{0};
    moveable_atomic_bool acquired{false};
    std::thread waiter([&] {
        gate.acquire();
        acquired = true;
    });
    gate.release();
    spin_until([&] { return acquired.get(); });
    waiter.join();

    // Semaphore as a mutual-exclusion limiter
    moveable_semaphore limiter{3};
    moveable_atomic_int in_flight{0};
    moveable_atomic_bool over_limit{false};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t)
        threads.emplace_back([&] {
            for (int i = 0; i < 200; ++i) {
                limiter.acquire();
                if (++in_flight > 3)
                    over_limit = true;
                --in_flight;
                limiter.release();
            }
        });
    for (auto& t : threads)
        t.join();
    assert(!over_limit.get());

    // Move transfers the count and zeroes the source
    moveable_semaphore src{5};
    moveable_semaphore dst(std::move(src));
    assert(dst.available() == 5);
    assert(src.available() == 0);
    moveable_semaphore dst2;
    dst2 = std::move(dst);
    assert(dst2.available() == 5);
    assert(dst.available() == 0);

    pass("semaphore");
}

// ------------------------------------------------------------------ latch ---

void test_latch()
{
    constexpr int n_workers = 6;
    moveable_latch latch{n_workers};
    assert(!latch.try_wait());
    assert(latch.remaining() == n_workers);

    std::vector<std::thread> threads;
    for (int t = 0; t < n_workers; ++t)
        threads.emplace_back([&] { latch.count_down(); });
    latch.wait();                           // Blocks until all have counted down
    assert(latch.try_wait());
    assert(latch.remaining() == 0);
    for (auto& t : threads)
        t.join();

    // arrive_and_wait: all workers rendezvous
    moveable_latch rendezvous{3};
    moveable_atomic_int through{0};
    threads.clear();
    for (int t = 0; t < 3; ++t)
        threads.emplace_back([&] {
            rendezvous.arrive_and_wait();
            ++through;
        });
    for (auto& t : threads)
        t.join();
    assert(through.get() == 3);

    // Counting below zero throws instead of undefined behaviour
    moveable_latch tiny{1};
    bool threw = false;
    try {
        tiny.count_down(2);
    } catch (const std::logic_error&) {
        threw = true;
    }
    assert(threw);
    assert(tiny.remaining() == 1);

    // Move transfers the remaining count
    moveable_latch src{4};
    src.count_down();
    moveable_latch dst(std::move(src));
    assert(dst.remaining() == 3);
    assert(src.try_wait());                 // Source is left released
    moveable_latch dst2;
    dst2 = std::move(dst);
    assert(dst2.remaining() == 3);

    pass("latch");
}

// ---------------------------------------------------------------- barrier ---

void test_barrier()
{
    constexpr int n_threads = 4;
    constexpr int n_phases = 5;

    moveable_atomic_int completions{0};
    moveable_barrier barrier{n_threads, [&completions]() noexcept { ++completions; }};

    // Each phase: all threads bump a per-phase counter, then rendezvous;
    // after the barrier every thread must observe the full count.
    moveable_atomic_int phase_counter{0};
    moveable_atomic_bool mismatch{false};
    std::vector<std::thread> threads;
    for (int t = 0; t < n_threads; ++t)
        threads.emplace_back([&] {
            for (int p = 0; p < n_phases; ++p) {
                ++phase_counter;
                barrier.arrive_and_wait();
                if (phase_counter.get() < n_threads * (p + 1))
                    mismatch = true;
                barrier.arrive_and_wait();  // Second rendezvous before next phase
            }
        });
    for (auto& t : threads)
        t.join();
    assert(!mismatch.get());
    assert(completions.get() == n_phases * 2);
    assert(barrier.phase() == n_phases * 2);

    // arrive_and_drop reduces the expected count for subsequent phases
    moveable_barrier<> b2{2};
    std::thread dropper([&] { b2.arrive_and_drop(); });
    b2.arrive_and_wait();                   // Completes the phase with the dropper
    dropper.join();
    b2.arrive_and_wait();                   // Now a 1-thread barrier - returns at once
    assert(b2.phase() == 2);

    // Move transfers configuration and phase while quiescent
    moveable_barrier<> src{1};
    src.arrive_and_wait();
    moveable_barrier<> dst(std::move(src));
    assert(dst.phase() == 1);
    dst.arrive_and_wait();
    assert(dst.phase() == 2);
    moveable_barrier<> dst2;
    dst2 = std::move(dst);
    assert(dst2.phase() == 2);

    pass("barrier");
}

// ----------------------------------------------------------- integration ---

void test_everything_in_one_object()
{
    // The library's reason to exist: a struct using every primitive still gets
    // compiler-generated moves and can be moved and stored freely.
    struct Everything {
        moveable_atomic_int             counter{0};
        moveable_atomic_flag            flag;
        moveable_mutex<>                mutex;
        moveable_spin_lock              spin;
        moveable_shared_mutex           shared_mutex;
        moveable_condition_variable<>   cv;
        moveable_condition_variable_any cv_any;
        moveable_once_flag              once;
        synchronized<int>               sync{0};
        synchronized_waitable<int>      sync_waitable{0};
        circular_buffer<int>            ring{8};
        circular_buffer<int, 4>         static_ring;
        disruptor<int>                  events{8};
        moveable_signal<int>            changed;
        moveable_semaphore              semaphore{1};
        moveable_latch                  latch{1};
        moveable_barrier<>              barrier{1};
    };
    static_assert(std::is_move_constructible_v<Everything>);
    static_assert(std::is_move_assignable_v<Everything>);
    static_assert(!std::is_copy_constructible_v<Everything>);   // mutex et al. are move-only

    Everything e1;
    e1.counter = 41;
    e1.once.call_once([&] { ++e1.counter; });

    Everything e2(std::move(e1));
    assert(e2.counter.get() == 42);
    assert(e2.once.called());
    e2.mutex.lock();
    e2.mutex.unlock();
    e2.semaphore.acquire();
    e2.semaphore.release();
    e2.latch.count_down();
    e2.latch.wait();
    e2.barrier.arrive_and_wait();

    Everything e3;
    e3 = std::move(e2);
    assert(e3.counter.get() == 42);

    std::vector<Everything> v;
    for (int i = 0; i < 10; ++i)
        v.emplace_back();                   // Reallocation exercises all the moves
    assert(v.size() == 10);

    pass("everything in one moveable object");
}

} // namespace

// ./build/tests                          every suite
// ./build/tests concurrency              only the suites whose bugs are interleavings
// ./build/tests tests/tests_tcp.cpp ...  only the suites of these sources (tests/tests.cpp: the ones in this file),
//                                        as tooling's affected-tests step names them; with `concurrency`, only those
//                                        of them that are concurrency suites
// ./build/tests --changed='<list>'       changed_since_green.py's output: ALL or nothing given runs every suite,
//                                        else the suites whose sources are in the ';'-separated list
// ./build/tests --list                   every suite's source, and whether it is a concurrency suite
//
// The concurrency filter exists so the concurrency suites can be run MANY times under a
// sanitizer without paying for the HTTP, WebSocket and logging suites each
// round. Race detection is probabilistic: a single green TSan run is weak
// evidence for a library whose entire subject is concurrency, and the cheapest
// way to strengthen it is repetition of the part that can actually race.
// Selecting by source lets CI run only the suites whose code changed.
namespace {

// The tests written in this file: the moveable primitives
void run_this_file_tests(bool concurrency_only)
{
    if (!concurrency_only) {
        test_constexpr_and_noexcept();
        test_zero_size_overhead();
    }
    test_atomic_basics();
    test_atomic_copy_move();
    test_atomic_threaded();
    test_atomic_in_container();
    test_atomic_flag();
    test_mutex_basics();
    test_mutex_exclusion();
    test_mutex_move();
    test_mutex_variants();
    if (!concurrency_only)
        test_mutex_in_container();
    test_spin_lock();
    test_condition_variable();
    test_condition_variable_any();
}

void run_this_file_sync_tests(bool concurrency_only)
{
    test_once_flag();
    test_semaphore();
    test_latch();
    test_barrier();
    if (!concurrency_only)
        test_everything_in_one_object();
}

struct suite {
    const char* source;
    void (*run)();
    bool concurrency;
};

constexpr suite suites[] = {
        {"tests/tests_synchronized.cpp", run_synchronized_tests, true},
        {"tests/tests_circular_buffer.cpp", run_circular_buffer_tests, true},
        {"tests/tests_intern_pool.cpp", run_intern_pool_tests, false},
        {"tests/tests_websocket_client.cpp", run_websocket_client_tests, false},
        {"tests/tests_disruptor.cpp", run_disruptor_tests, true},
        {"tests/tests_signal.cpp", run_signal_tests, true},
        {"tests/tests_mpmc_queue.cpp", run_mpmc_queue_tests, true},
        {"tests/tests_seqlock.cpp", run_seqlock_tests, true},
        {"tests/tests_thread_pool.cpp", run_thread_pool_tests, true},
        {"tests/tests_parallel_for.cpp", run_parallel_for_tests, true},
        {"tests/tests_moveability.cpp", run_moveability_tests, false},
        {"tests/tests_tcp.cpp", run_tcp_tests, false},
        {"tests/tests_udp.cpp", run_udp_tests, false},
        {"tests/tests_thread_placement.cpp", run_thread_placement_tests, false},
        {"tests/tests_message_transports.cpp", run_message_transport_tests, false},
        {"tests/tests_latest_board.cpp", run_latest_board_tests, false},
        {"tests/tests_event_loop.cpp", run_event_loop_tests, false},
        {"tests/tests_http_server.cpp", run_http_server_tests, false},
        {"tests/tests_websocket.cpp", run_websocket_tests, false},
        {"tests/tests_ws_broadcast_hub.cpp", run_ws_broadcast_hub_tests, false},
        {"tests/tests_ws_deflate.cpp", run_ws_deflate_tests, false},
        {"tests/tests_logging.cpp", run_logging_tests, false},
        {"tests/tests_http2.cpp", run_http2_tests, false},
        {"tests/tests_global.cpp", run_global_tests, true},
        {"tests/concepts/transport_delegate_test.cpp", run_transport_concept_tests, false},
        {"tests/interfaces/transport_delegate_test.cpp", run_transport_interface_tests, false},
        {"tests/tests_random.cpp", run_random_tests, false},
        {"tests/concepts/protocol_delegate_test.cpp", run_protocol_delegate_concept_tests, false},
        {"tests/interfaces/protocol_delegate_test.cpp", run_protocol_delegate_interface_tests, false},
        {"tests/concepts/ws_extension_test.cpp", run_ws_extension_concept_tests, false},
        {"tests/interfaces/ws_extension_test.cpp", run_ws_extension_interface_tests, false},
        {"tests/concepts/loop_clock_test.cpp", run_loop_clock_concept_tests, false},
        {"tests/interfaces/loop_clock_test.cpp", run_loop_clock_interface_tests, false},
        {"tests/concepts/table_row_test.cpp", run_table_row_concept_tests, false},
        {"tests/interfaces/table_row_test.cpp", run_table_row_interface_tests, false},
        {"tests/concepts/bounded_queue_test.cpp", run_bounded_queue_concept_tests, false},
        {"tests/interfaces/bounded_queue_test.cpp", run_bounded_queue_interface_tests, false},
        {"tests/tests_queue_twins.cpp", run_queue_twins_tests, false},
        {"tests/concepts/hazard_reclamation_test.cpp", run_hazard_reclamation_concept_tests, true},
        {"tests/interfaces/hazard_reclamation_test.cpp", run_hazard_reclamation_interface_tests, true},
        {"tests/tests_hazard_pointer.cpp", run_hazard_pointer_tests, true},
        {"tests/tests_hazard_structures.cpp", run_hazard_structures_tests, true},
        {"tests/tests_atomic_smart_ptr.cpp", run_atomic_smart_ptr_tests, true},
        {"tests/tests_eventual.cpp", run_eventual_tests, true},
        {"tests/tests_concurrent_table.cpp", run_concurrent_table_tests, true},
        {"tests/tests_concurrent_tree.cpp", run_concurrent_tree_tests, true},
        {"tests/tests_instrument_tree.cpp", run_instrument_tree_tests, true},
        {"tests/tests_tree_query.cpp", run_tree_query_tests, true},
        {"tests/tests_tree_stream.cpp", run_tree_stream_tests, true},
        {"tests/tests_tree_view.cpp", run_tree_view_tests, true},
};

} // namespace

int main(int argc, char** argv)
{
    bool concurrency_only = false;
    std::vector<std::string_view> only;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "concurrency")
            concurrency_only = true;
        else if (a == "--list") {
            std::cout << "tests/tests.cpp concurrency\n";
            for (const auto& s : suites)
                std::cout << s.source << (s.concurrency ? " concurrency" : "") << '\n';
            return 0;
        } else if (a.rfind("--changed=", 0) == 0) {
            // tooling's selection: the sources it names that are suites here; the rest are other targets' business
            std::string_view list = a.substr(10);
            if (list.empty() || list == "ALL")
                continue;
            bool any = false;
            while (!list.empty()) {
                const auto cut = list.find(';');
                const auto path = list.substr(0, cut);
                list = cut == std::string_view::npos ? std::string_view{} : list.substr(cut + 1);
                if (path == "tests/tests.cpp"
                    || std::any_of(std::begin(suites), std::end(suites), [&](const suite& s) { return path == s.source; })) {
                    only.push_back(path);
                    any = true;
                }
            }
            if (!any) {
                std::cout << "no suite here is reached by the change\n";
                return 0;
            }
        } else
            only.push_back(a);
    }
    for (const auto o : only)
        if (o != "tests/tests.cpp"
            && std::none_of(std::begin(suites), std::end(suites), [&](const suite& s) { return o == s.source; })) {
            std::cerr << "no suite for " << o << " (--list names them)\n";
            return 2;
        }
    const auto chosen = [&](std::string_view source) {
        return only.empty() || std::find(only.begin(), only.end(), source) != only.end();
    };

    if (chosen("tests/tests.cpp"))
        run_this_file_tests(concurrency_only);
    for (const auto& s : suites)
        if (chosen(s.source) && (!concurrency_only || s.concurrency))
            s.run();
    if (chosen("tests/tests.cpp"))
        run_this_file_sync_tests(concurrency_only);

    std::cout << "\nAll " << tests_run << (concurrency_only ? " concurrency" : "") << " tests passed\n";
    return 0;
}
