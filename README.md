# ts-moveables
Thread Safe Moveable Objects

[![CI](https://github.com/saxonnicholls/ts-moveables/actions/workflows/ci.yml/badge.svg)](https://github.com/saxonnicholls/ts-moveables/actions/workflows/ci.yml)

We often need to move, so called "immovable" objects in C++ such as atomics, mutexes and condition variables. This library provides portable mechanisms to do this — and the same discipline, applied consistently, has grown into a small header-only concurrency toolkit:

- **[the moveable primitives](#the-types)** — atomic, the full mutex family, spin lock, condition variable, once flag, semaphore, latch, barrier: every "immovable" synchronisation type, moveable with its state integrity intact
- **[`synchronized<T>`](#synchronizedt)** — a value bonded to its mutex, reachable only under the lock, plus ready-made thread-safe heterogeneous containers (variant / tuple / any / type map / bag)
- **[`circular_buffer`](#circular_buffer)** — a wait-free SPSC ring with two honest cache-line-separated atomics; ~2 ns/op batched
- **[`disruptor`](#disruptor)** — the LMAX pattern: pre-allocated events, consumer dependency graphs, batch consumption, single **and** multi-producer; ~1 ns/event batched
- **[`concurrent_table`](#a-table-that-never-blocks-concurrentconcurrent_tablehpp)** — a table any thread updates, reads and listens to, and nobody waits for: row updates, column updates, change by change to listeners, tables that listen to tables; a row is a struct, a tuple, an array, a vector or another library's object
- **[`concurrent_tree`](#a-tree-that-never-blocks-concurrentconcurrent_treehpp)** — a tree whose shape is a list of types, a `concurrent_table` for each kind of node: children follow their parents, parents sum their children, any thread updates any node and nobody waits; walks with an `overloaded` visitor, the tree read as a table, clones for scenarios; and a portfolio of every kind of instrument on it (`finance/instrument_tree.hpp`)
- **[`eventual` and `nonblocking`](#eventual-and-nonblocking-concurrenteventualhpp)** — write blocking functions and call them without blocking: one wrapper per function, results passed to the next call before they exist, no thread waiting on an argument, on any pool, `std::thread` or `std::async`
- **[hazard pointers](#hazard-pointers-concurrenthazard_pointerhpp)** — safe memory reclamation for lock-free structures: the C++26 `<hazard_pointer>` interface member for member, plus domains that are moveable values, handles that cross threads, a reader path that is a plain store where the operating system allows it, and a choice of where reclamation runs. On them, an unbounded lock-free stack and queue, an ordered list, a hash map that grows without moving anything, an ordered map (a skip list), and atomic `unique_ptr` and `shared_ptr` whose readers take no lock and no reference
- **[`intern_pool`](#intern_pool)** — content-addressed interning: identical values collapse to one shared, immutable instance (equal data ⇒ one pointer), self-cleaning via weak references, collision-safe by exact compare
- **[`moveable_signal`](#moveable_signal)** — thread-safe signal/slot whose connections survive moves, with no lock held while slots run
- **[`event_loop`](#event_loop)** — a clean, typed POSIX reactor (epoll / kqueue) whose dispatch is signals: handler lifetimes safe by construction, moveable watches and timers, replayable by design
- **[`time_master`](#time_master)** — the legendary periodic scheduler, rebuilt on the loop: drift-free *and* burst-free timers, events added and cancelled from any thread while running, and the whole scheduler is a moveable value
- **[`websocket`](#websocket)** — RFC 6455 as a protocol delegate swapped onto a live connection: **all 517 Autobahn cases clean, including permessage-deflate**, and `wss` for free
- **[`logging`](#logging)** — log and telemetry from any thread with no locks and no logger threaded through your call graph: bounded lock-free hand-off so producers never block, independent lanes so a slow sink cannot stall a fast one, and live JSON over the WebSocket
- **[`http_server`](#http_server)** — a non-blocking HTTP/1.1 server (plus [WebSocket](#websocket) and TLS) on that reactor, with runtime delegates instead of `#ifdef`s and handlers that can answer *later*: 10,000 concurrent connections on one thread, available as a single drop-in header
- **[`http2`](#http2)** — HTTP/2 as a protocol delegate: framing, HPACK with compile-time Huffman tables, flow control, multiplexing. **h2spec: 147 of 147**
- **[`ws_broadcast_hub`](#ws_broadcast_hub)** — webhook → WebSocket fan-out on the reactor: any number of POST endpoints in, a crowd of topic-subscribed browsers out, per-topic replay history. One immutable frame is shared across every subscriber, so publish cost is flat in payload size
- **[How much traffic can it carry?](#how-much-traffic-can-it-carry)** — the relay measured against a model: **~100 k deliveries/s** or **~0.9 GB/s** on one thread, **~10 KB per subscriber**, cost linear in M and flat in N
- **[`websocket_client`](#websocket_client)** — the outbound half: connect *out* to N upstream feeds and stay connected. Exponential backoff with full jitter, the accept key verified rather than assumed, and client frames masked as RFC 6455 requires
- **[working demos](#demos)** — event capture and bit-exact replay over multi-hop topologies, real pcap decode and replay, Taskflow-style dependency graphs, and **[one of the fastest BPE tokenizers there is](#bpe-tokenizer-demo)**: token for token tiktoken's, level with the fastest of eleven open-source encoders we raced it against at 32 threads and on new text, **1.9–2.2 GB/s** on 32 threads, and the only one that spreads a single text across every core

One theme unifies all of it: **simplicity, one rule, nominal overhead**. The rule: every type keeps the **integrity of its state** across a move — a move happens on a quiescent object or fails loudly — which hands classes composed from these types the [rule of zero](https://en.cppreference.com/cpp/language/rule_of_three) back: write no special member functions, and the compiler generates correct moves. The overhead: composition wrappers are the same size as what they wrap (the tests `static_assert` it), the safety checks are a `try_lock` probe or a relaxed flag, and everything is header-only, C++17 and later, dependency-free, `cassert`-tested, and ThreadSanitizer-verified across the CI matrix.

## Quick start

Header-only, C++17 or later — **nothing to build**. One header-only dependency, [snicholls-core](https://github.com/saxonnicholls/core) (`third_party/core`, for `constexpr_for`), which the single-header builds carry inline. Drop the headers and `third_party/core/include` on your include path (or use CMake [FetchContent / `find_package`](#cmake)), then include the umbrella — or just the one header you need:

```cpp
#include "ts_moveables.hpp"        // everything, or just what you need:
#include "moveable/mutex.hpp"
#include "http/server.hpp"
```

Headers are organised by what they are, and one directory is worth knowing about: **`interfaces/`** holds the extension points. Writing a TLS backend means implementing `interfaces/transport_delegate.hpp` — about sixty lines that need only `<string>` — not including the server.

```
moveable/     the original rule: immovable made moveable
concurrent/   lock-free containers, synchronized, thread pools
event/        the reactor and what runs on it
http/         server, HTTP/2, WebSocket, compression
tls/          transport backends (opt-in — these link a library)
logging/      records, lanes, sinks, replay
interfaces/   the extension points you implement
```

The whole point, in five lines — a concurrent class that just *moves*:

```cpp
struct Account {
    snicholls::moveable_mutex<>           m;          // a plain std::mutex here would delete Account's move
    snicholls::moveable_atomic<long long> balance{0};
};
std::vector<Account> accounts;                         // grows and reallocates fine — moves are compiler-generated
```

No special member functions to write; the rule of zero is back. **Now reach for:**

| You want to… | Use |
|---|---|
| make a class holding a mutex / atomic / cv / … **moveable** | the [moveable primitive](#the-types) — `moveable_mutex`, `moveable_atomic`, `moveable_semaphore`, `moveable_latch`, … |
| keep a **table that many threads update** and others watch, with no lock | [`concurrent_table<Row, Key, Params>`](#a-table-that-never-blocks-concurrentconcurrent_tablehpp) |
| keep a **tree of typed nodes** (a portfolio: currency, share, option) current at every level while many threads update it | [`concurrent_tree<Schema, Rules>`](#a-tree-that-never-blocks-concurrentconcurrent_treehpp) |
| call **blocking functions without blocking**, and pass results on before they exist | [`nonblocking(executor, f)` and `eventual<T>`](#eventual-and-nonblocking-concurrenteventualhpp) |
| touch a value **only under its lock** | [`synchronized<T>`](#synchronizedt) (+ heterogeneous `variant` / `tuple` / `any` / type-map / bag) |
| **publish a latest value** to many readers — a quote, a portfolio, a limit | [`seqlock<T>`](#seqlock) — readers write nothing shared, the writer never waits |
| **hand off between two threads**, lock-free | [`circular_buffer<T>`](#circular_buffer) — reach for `push_n`/`pop_n` when you need throughput |
| **broadcast an event** to many typed listeners | [`moveable_signal`](#moveable_signal) |
| a **pipeline** with consumer dependency graphs | [`disruptor<T>`](#disruptor) |
| **run tasks on a pool** | [`task_pool`](#thread_pool) — `work_stealing_` for fork-join, `mpmc_` for general submit, `dispatch_` for a single feed |
| **run a loop across cores** | [`parallel_for`](#parallel_for) / `parallel_for_each` — over any `task_pool`, blocking, exception-propagating |
| **unroll a loop at compile time**, or index by a constant | [`constexpr_for`](#constexpr_for) — a step, nested to any depth, and the index as a template argument |
| **fork/join a few tasks** and wait | [`task_group`](#task_group) — run, wait, first exception rethrown; safe to nest |
| **run a dependency graph**, or ask what can run at once | [`task_graph`](#task_graph) — level-synchronous, reports its own `depth()` and `width()` |
| **reduce / map-reduce** a range | [`parallel_reduce`](#parallel-algorithms) — deterministic, only needs associativity |
| a **prefix scan**, or a **parallel sort** | [`parallel_inclusive_scan`](#parallel-algorithms), [`parallel_sort`](#parallel-algorithms) |
| an **event loop** for fds and timers without the usual scars | [`event_loop`](#event_loop) — POSIX reactor, typed dispatch, loud contracts |
| an **HTTP server** that does not park a thread per connection | [`http_server`](#http_server) — routes, async responders, or one drop-in header |
| **WebSockets**, or `wss` | [`websocket`](#websocket) — Autobahn-clean, one route handler |
| **just move bytes over TCP**, with timeouts | [`tcp_stream`](#tcp_stream) — connect/accept/read/write-all on a deadline, TLS plugs in |
| to **run closures on a schedule** | [`time_master`](#time_master) — periodic and one-shot, cancellable, moveable |
| to **log or emit telemetry** from anywhere | [`logging`](#logging) — `SN_LOG_INFO() << ...`, any thread, sinks in isolated lanes |
| the **fastest possible raw single-op queue** | honestly? [moodycamel](#which-should-you-use). We tell you when *not* to pick us. |

Build and test locally: clone with `git clone --recurse-submodules` (or run `git submodule update --init` in an existing clone, for `third_party/core`), then `make test` (or `cmake -B build && ctest --test-dir build --output-on-failure`). The library needs C++17; the Makefile builds the tests as C++20 by default, and `make test STD=c++17` picks the minimum. CI runs both. That's it.

## Why this library?

One line of code silently deletes your class's move and copy operations:

```cpp
struct Account {
    std::mutex m;               // Account is now immovable
    long long  balance{0};
};

std::vector<Account> accounts;
accounts.emplace_back();        // error: somewhere deep inside <vector>
```

Everyone who writes concurrent classes hits this, and the standard workarounds all cost something:

| Workaround | Cost |
|---|---|
| `std::unique_ptr<std::mutex>` | a heap allocation per object, a pointer chase on every lock, weaker cache locality, a null state to reason about |
| Hand-written move constructor and assignment | the rule of zero is lost: per-class boilerplate that must be revisited every time a member changes, and the concurrency is easy to get wrong |
| Bend the design — `std::deque`, `reserve()` up front, external lock tables, indices instead of objects | your data structures are dictated by a member's quirk |

What this library restores is the **[rule of zero](https://en.cppreference.com/cpp/language/rule_of_three)**. Compose your class from these types and the compiler generates correct move (and, where meaningful, copy) operations. The decision of what a move *means* for each primitive — value copied, permits transferred, "nobody may be waiting" — is made once, here, instead of ad hoc in every class that owns a mutex.

Beyond that, you get three things the workarounds do not give you:

- **No overhead where it matters.** The composition wrappers have the same size and layout as the primitive they wrap — `sizeof(moveable_mutex<>) == sizeof(std::mutex)` — with no allocation and no indirection; the unit tests `static_assert` this. (`moveable_condition_variable` pays one `int` for waiter tracking; the reimplemented types are small mutex + condition-variable classes.)
- **Defined behaviour where the language gives you none.** Destroying or replacing a mutex that another thread holds is undefined behaviour. Here, moving an in-use primitive throws `std::runtime_error` — misuse becomes a deterministic, debuggable exception instead of silent corruption.
- **Portability.** The semaphore, latch and barrier work on C++17, three years before their std equivalents.

To be honest about the limits: no library can make it meaningful to move an object *while other threads are using it* — that is a design problem, not a library problem. Moves belong to the quiescent phases of an object's life: building up containers, returning from factories, handing off between pipeline stages. This library makes those phases ergonomic, and makes everything else fail loudly.

## The contract

Every type here follows the same rule: **a move either happens on a quiescent object or it does not happen at all.**

- Types whose state is a plain value (atomics, once flags) copy/move that value atomically.
- Types whose state is "who is blocked on me" (mutexes, condition variables, spin locks) verify nobody holds or waits on them, and otherwise throw `std::runtime_error` rather than silently corrupting a lock another thread relies on.
- Types whose state is a protected count (semaphores, latches, barriers) transfer that count under their own lock, and throw `std::runtime_error` if any thread is blocked on either side of the move.

Moved-from objects are always left valid and usable.

## The types

| Header | Type | Wraps / replaces | Copy | Move |
|---|---|---|---|---|
| `moveable/atomic.hpp` | `moveable_atomic<T>` (+ aliases such as `moveable_atomic_int`) | `std::atomic<T>` | value | value |
| `moveable/atomic_smart_ptr.hpp` | `moveable_atomic_unique_ptr<T>`, `moveable_atomic_shared_ptr<T>`, `protected_ptr<T>` | (no `std::atomic<std::unique_ptr>` exists) / C++20 `std::atomic<std::shared_ptr<T>>` | shares (`shared`) / — (`unique`) | takes the pointer, source null |
| `moveable/atomic.hpp` | `moveable_atomic_flag` | `std::atomic_flag` (built on `std::atomic<bool>`) | value | value |
| `moveable/mutex.hpp` | `moveable_mutex<M>` (+ aliases for recursive / timed / shared / shared timed) | any std mutex | — | checked |
| `moveable/spin_lock.hpp` | `moveable_spin_lock` | the classic `std::atomic_flag` spin lock | — | checked |
| `moveable/condition_variable.hpp` | `moveable_condition_variable<CV>` / `moveable_condition_variable_any` | `std::condition_variable(_any)` | — | checked |
| `moveable/once_flag.hpp` | `moveable_once_flag` + `snicholls::call_once` | `std::once_flag` / `std::call_once` | state | state, checked |
| `moveable/semaphore.hpp` | `moveable_semaphore` | `std::counting_semaphore` | — | count transfers |
| `moveable/latch.hpp` | `moveable_latch` | `std::latch` | — | count transfers |
| `moveable/barrier.hpp` | `moveable_barrier<Completion>` | `std::barrier` | — | config + phase transfer |
| `moveable/signal.hpp` | `moveable_signal<Args...>` + `connection` / `scoped_connection` | Boost.Signals2 / sigslot | — | connections survive the move |
| `concurrent/synchronized.hpp` | `synchronized<T, M>` / `synchronized_waitable<T, M>` | `folly::Synchronized` / P0290 | locked | locked / checked |
| `concurrent/synchronized_heterogeneous.hpp` | `synchronized_variant<Ts...>`, `synchronized_tuple<Ts...>`, `synchronized_any`, `synchronized_type_map`, `synchronized_bag` | — | locked | locked |
| `concurrent/seqlock.hpp` | `seqlock<T>` — one writer, many lock-free readers, trivially copyable `T` | Linux kernel `seqlock_t` / folly | — | quiescent |
| `concurrent/circular_buffer.hpp` | `circular_buffer<T>` / `circular_buffer<T, N>` / `circular_buffer<T, N, spsc_layout::low_latency>` | `boost::lockfree::spsc_queue` (immovable) | checked | checked, contents transfer |
| `concurrent/intern_pool.hpp` | `intern_pool<T, Hash, Eq>` — content-addressed interning (hash-consing) | `boost::flyweight` | — (would fork identity) | quiescent; canonical pointers survive |
| `concurrent/mpmc_queue.hpp` | `mpmc_queue<T>` (bounded; lock-free try forms, fast waiting forms) | Vyukov bounded MPMC / moodycamel | — | quiescent, contents transfer |
| `concurrent/hazard_pointer.hpp` | `hazard_pointer`, `hazard_pointer_obj_base`, `make_hazard_pointer` (the C++26 interface) + `hazard_domain`, `static_hazard_domain`, `basic_hazard_pointer`, `hazard_guard`, `hazard_reclaimer` | C++26 `<hazard_pointer>` / `folly::hazptr` | — | the domain takes its engine with it; a handle transfers its slot |
| `concurrent/eventual.hpp` | `eventual<T>` (with `on_error`, `finally`), `nonblocking(executor, f)`, `attempt(executor, f)`, `nonblocking_overloaded`, `eventual_scope` (cancel, deadlines), `eventual_stop_token`, `eventual_source<T>`, `thread_executor`, `async_executor`, `inline_executor` | `std::future` + `std::async` / `folly::Future` / HPX `dataflow` | shares the value (a handle) | the handle |
| `concurrent/concurrent_table.hpp` | `concurrent_table<Row, Key, Params>`, `table_change`, `table_handle`, `table_connection`, `link` (C++20, with core); the row contract in `concepts/table_row.hpp` and `interfaces/table_row.hpp` | a mutex and a map | not copyable | not moveable in this version |
| `concurrent/concurrent_tree.hpp` | `concurrent_tree<Schema, Rules>`, `tree_schema`, `child_of`, `tree_of`, `node`, `tree_chain`, `node_id<Kind>` (C++20, with core) | a tree of pointers under one mutex | not copyable; `clone()` | moveable |
| `concurrent/tree_query.hpp` | `ancestor`, `is_under`, `for_each_descendant`, `select`, `fold`, `map_reduce`, `tree_row<Kind>` (C++20, with core) | — | — | — |
| `concurrent/tree_stream.hpp` | `write_tree`, `publish_tree`, `read_record`, `save_tree`, `load_tree`, `mirror_of<Tree>`; in JSON: `write_tree_json`, `publish_tree_json`, `read_json_record`, `tree_json_schema` (C++20, with core) | — | — | — |
| `concurrent/tree_view.hpp` | `tree_view<Tree>`, `tree_line`, `table_view<Table>` (C++20, with core) | — | copyable | moveable |
| `finance/instrument_tree.hpp` | `instruments::portfolio_tree`, `portfolio`, `currency`, `equity`, `bond`, `crypto`, `option<U>`, `future<U>`, `perpetual<U>`, `swap_on<U>`, …, `instrument_rules` (C++20, with core) | — | as the tree | as the tree |
| `concurrent/treiber_stack.hpp` | `treiber_stack<T>` (unbounded, lock-free LIFO) | `boost::lockfree::stack` | — | quiescent, contents transfer |
| `concurrent/michael_scott_queue.hpp` | `michael_scott_queue<T>` (unbounded, lock-free FIFO) | `boost::lockfree::queue` / `folly::UMPMCQueue` | — | quiescent, contents transfer |
| `concurrent/harris_michael_list.hpp` | `harris_michael_list<T, Compare>` (lock-free ordered set) | `cds::container::MichaelList` | — | quiescent, contents transfer |
| `concurrent/lock_free_hash_map.hpp` | `lock_free_hash_map<Key, T, Hash, KeyEqual>` (lock-free, grows in place) | `boost::concurrent_flat_map` / `folly::ConcurrentHashMap` / `cds::container::SplitListMap` | — | quiescent, contents transfer |
| `concurrent/lock_free_skip_list.hpp` | `lock_free_skip_list<Key, T, Compare>` (lock-free ordered map) | `folly::ConcurrentSkipList` / `cds::container::SkipListMap` / Java's `ConcurrentSkipListMap` | — | quiescent, contents transfer |
| `concurrent/work_stealing_deque.hpp` | `work_stealing_deque<T>` (bounded Chase-Lev) | Chase-Lev / Taskflow internals | — | — (internal, stable) |
| `concurrent/disruptor.hpp` | `disruptor<T, WaitStrategy>` + `multi_producer_disruptor<T>` | the LMAX Disruptor pattern | — | handle transfer, always safe |
| `concurrent/thread_pool.hpp` | `task_pool` interface + `mutex_` / `sharded_` / `dispatch_` / `mpmc_` / `work_stealing_task_pool` | Taskflow / TBB / `std::async` | — | moveable handle (heap core) |
| `concurrent/parallel_for.hpp` | `parallel_for` / `parallel_for_each` over any `task_pool_like` pool | `tbb::parallel_for` / `std::for_each(par)` | — | free functions (stateless) |
| `net/tcp.hpp` | `tcp_stream` / `tcp_listener` — blocking byte stream with deadlines (POSIX) | Asio's blocking sockets / hand-rolled POSIX | — | moveable, owns one fd |
| `event/loop.hpp` | `event_loop` + `fd_watch` / `timer` (POSIX; self-disables on Windows) | Asio / libuv / libevent | — | moveable handles, loop handle moves mid-run |
| `event/time_master.hpp` | `time_master` — named, cancellable, repeating timers on the loop | Boost.Asio timer wrappers | — | moveable handle (heap core) |
| `http/server.hpp` | `server` + `responder` / `response_stream`, HTTP/1.1 delegate | cpp-httplib (blocking) / Asio | — | moveable handle (heap core) |
| `http/http2.hpp` | `http2_protocol` — framing, HPACK, flow control | nghttp2 | — | owned by the connection |
| `http/websocket_client.hpp` | `websocket_client` — outbound WebSocket with auto-reconnect | libwebsockets client / Boost.Beast | — | moveable handle (heap core) |
| `http/websocket.hpp`, `http/websocket_deflate.hpp` | RFC 6455 protocol delegate + RFC 7692 `permessage-deflate` | uWebSockets / libwebsockets | — | owned by the connection |
| `http/ws_broadcast_hub.hpp` | `ws_broadcast_hub` — webhook → WebSocket fan-out with per-topic replay | — | — | moveable handle (heap core) |
| `tls/openssl.hpp`, `tls/mbedtls.hpp` | memory-BIO transport delegates (**opt-in** — these link a library) | Asio SSL streams | — | owned by the connection |
| `logging/logger.hpp` | `logger` + `lane`, `record`, console / JSON / file sinks, `journal` / `replayer` | spdlog | — | moveable handle (heap core) |
| `interfaces/*.hpp` | `transport_delegate`, `protocol_delegate`, `task_pool`, `ws_extension` — the extension points | — | — | — (pure interfaces) |
| `concepts/task_pool.hpp` | `task_pool_like` and `pool_task` — the [concept twin](#concrete-pool-or-task_pool-the-concept-and-the-interface) of `task_pool`, with `task_pool_adapter` | — | — | — (compile-time only) |
| `ts_moveables.hpp` | umbrella header — includes everything | | | |

Two implementation strategies are used:

1. **Composition** (`moveable_atomic`, `moveable_mutex`, `moveable_condition_variable`): the std type is held by value and its full API is forwarded (`lock`, `try_lock_for`, `lock_shared`, `wait_until`, …). Forwarding members are only instantiated when called, so `moveable_mutex<std::mutex>` compiles even though `std::mutex` has no `lock_shared`. A `native()` accessor exposes the wrapped std object.
2. **Portable reimplementation** (`moveable_semaphore`, `moveable_latch`, `moveable_barrier`, `moveable_once_flag`, `moveable_spin_lock`): the std types are immovable *and* their state is unobservable, so a wrapper could never preserve it. These are small mutex + condition-variable (or single-atomic) implementations whose state is fully protected, which makes the move guarantee exact rather than best-effort. They also work on C++17, where `<semaphore>`, `<latch>` and `<barrier>` do not exist.

The lockable types satisfy the standard *BasicLockable* / *Lockable* / *SharedLockable* requirements, so they compose with `std::lock_guard`, `std::unique_lock`, `std::shared_lock`, `std::scoped_lock` and `std::condition_variable_any`.

## Example

```cpp
#include "ts_moveables.hpp"

struct Account
{
    snicholls::moveable_mutex<>              m;
    snicholls::moveable_condition_variable<> funds_arrived;
    snicholls::moveable_once_flag            opened;
    snicholls::moveable_atomic_uint64_t      deposits{0};
    long long                                balance{0};

    void deposit(long long amount)
    {
        opened.call_once([]{ /* open the account */ });
        {
            std::lock_guard<snicholls::moveable_mutex<>> lock(m);
            balance += amount;
            ++deposits;
        }
        funds_arrived.notify_all();
    }
};

// The compiler generates the move operations - and Account can now
// live in a vector, which was the whole point:
std::vector<Account> accounts;
accounts.emplace_back();        // reallocation moves Accounts safely
```

Moving while another thread holds a lock or waits refuses loudly instead of corrupting state:

```cpp
snicholls::moveable_mutex<> m;
// ... another thread calls m.lock() ...
auto stolen = std::move(m);     // throws std::runtime_error
```

## synchronized&lt;T&gt;

Built on the primitives: a value bonded to its mutex, where the *only* way to reach the value is a closure that runs with the lock held. Closures that try to return a reference are rejected at compile time — the lock cannot be escaped.

```cpp
snicholls::synchronized<std::vector<int>> items;

items.with_lock([](auto& v) { v.push_back(42); });
auto n = items.with_lock([](const auto& v) { return v.size(); });
```

`M` may be any BasicLockable: `std::shared_mutex` enables `with_read_lock`, `std::recursive_mutex` allows nesting, `moveable_spin_lock` suits very short sections. Copy and move take the source's lock, and the mutex itself never moves — so `synchronized` needs no quiescent contract at all; its copy and move are themselves thread-safe with respect to the source. `synchronized_waitable<T>` adds the producer/consumer vocabulary — `update()` (mutate then wake all waiters), `wait(pred)`, `wait_then(pred, consume)` — with waiter tracking, so moving while threads are blocked throws, exactly like the raw condition variable.

It is also the answer to "a thread-safe heterogeneous container": compose it with the standard heterogeneous types rather than inventing a new container. `synchronized_heterogeneous.hpp` ships the compositions ready made, each with the typed conveniences that make it pleasant:

```cpp
snicholls::synchronized_variant<Idle, Running, Done> state;     // closed set
state = Running{};
state.visit([](const auto& s) { /* runs under the lock */ });

snicholls::synchronized_tuple<Config, Stats> bundle;            // fixed bundle
bundle.set<Config>(Config{5});
auto stats = bundle.get<Stats>();

snicholls::synchronized_type_map ctx;                           // one value per type
ctx.put(Config{3});
ctx.with<Config>([](Config& c) { ++c.retries; });               // race-free read-modify-write

snicholls::synchronized_bag bag;                                // open, ordered bag
bag.push(42);
bag.push(std::string("x"));
auto ints = bag.extract<int>();
```

(plus `synchronized_any` for a single value of unknown type). Value-returning reads (`try_get`, `holds`, `count`) are snapshots; the closure forms (`visit`, `apply`, `with`, `for_each`) are the race-free read-modify-write paths. Everything is built on `synchronized<T>`, so the whole structure still moves.

## seqlock

One writer publishes a value; any number of readers take consistent copies; nobody waits on anybody.

```cpp
snicholls::seqlock<quote> top;

top.write(q);                                   // the one writer - never blocks, never fails
quote now = top.read();                         // any reader - retries while a write overlaps, never blocks the writer
if (top.try_read(now)) { /* ... */ }            // one attempt, for a reader that must not spin
auto [value, version] = top.read_versioned();   // "has it changed since?" without comparing values
```

A reader writes **nothing shared**: it reads a sequence number, copies the value, reads the number again, and retries if a write happened in between. Every reader of a mutex or `shared_mutex` writes the lock's cache line instead, so they slow each other — and the writer — down. The rules: `T` is trivially copyable and default constructible, there is one writer at a time, and `T` should be small, because every read copies all of it.

**Without the textbook data race.** The usual seqlock copies the value with `memcpy` while the writer may be writing it and relies on the retry to throw a torn copy away — but in C++ that concurrent non-atomic access is undefined behaviour whatever happens afterwards, and ThreadSanitizer reports it. Here the value is an array of `std::atomic<std::uint64_t>` words (Boehm, *Can seqlocks get along with programming language memory models?*, 2012), ordered by release stores and acquire loads rather than fences, which ThreadSanitizer cannot model. On x86-64 each of those is a plain `mov`; on ARM64, one `ldar`/`stlr` per 8 bytes.

**Measured** (`make bench`, a 32-byte quote, one writer paced to ~1 write/µs like a busy feed, 8 readers, best of 3):

| | Linux, GCC 13, 20 cores | macOS, 32 cores |
|---|---:|---:|
| `synchronized<T>` (mutex) | 11.7 M reads/s, writer at 0.43 M/s | 15.9 M reads/s, writer at 0.11 M/s |
| `std::shared_mutex` | 24.5 M reads/s, writer at 0.01 M/s | 2.9 M reads/s, writer at 0.03 M/s |
| `seqlock<T>` | **2,762 M reads/s, writer at 0.97 M/s** | **1,519 M reads/s, writer at 0.89 M/s** |

Reads scale with the number of readers, and the writer keeps its pace — where a reader-writer lock nearly starves it, which is the failure that matters when the writer is the one publishing fresh prices. With the writer flat out (the worst case: every overlapping write is a retry) the seqlock still reads at least 20x faster than either lock at 8 readers, on both.

## circular_buffer

A single-producer / single-consumer ring whose entire concurrent state is two indices you can point at — `tail` (producer) and `head` (consumer), each an atomic on its own cache line, each side keeping a private cached copy of the other's index so the common push/pop touches no shared cache line at all. Capacity is a power of two; indices increase monotonically and wrap by mask, so full and empty are distinguished by the difference and no slot is wasted. Every memory-ordering choice is commented in the header with the reason it is what it is.

```cpp
snicholls::circular_buffer<Message> ring{1024};     // runtime capacity, one allocation ever
snicholls::circular_buffer<Message, 1024> fixed;    // compile-time capacity, zero allocation

// producer thread                     // consumer thread
ring.try_push(msg);                    auto m = ring.try_pop();          // optional<Message>
ring.push_n(first, n);                 ring.pop_n(out_iterator, max);    // batched - amortises the atomic traffic
```

`try_push`/`try_pop` are wait-free. `size()`/`empty()`/`full()` are safe from any thread, as snapshots. Moves transfer the queued elements in order and leave the source empty but fully usable, capacity intact; copies are snapshots.

The quiescent move-check costs the hot path **nothing**. A lock-free ring has no lock to probe, so rather than flag every op, move/copy samples `head_`/`tail_` over a short window and throws `std::runtime_error` if either index advances — a live push or pop moves an index and is caught, while push/pop themselves maintain no activity flag and pay nothing. It is best-effort by design (it makes concurrent misuse loud, not impossible), and there is no safety-vs-speed knob to choose: one ring type, always checked, always free on the hot path.

### Layouts, in-place consumption, an allocator

`circular_buffer<T, N, Layout, Allocator>` takes its cache-line layout at compile time, by what the ring is for. `spsc_layout::compact`, the default, is the layout above, unchanged, and the fastest for streaming. `spsc_layout::low_latency` spaces everything 128 bytes apart and gives the consumer a private copy of its own index, so it never reloads it from the line the producer polls: the round trip is 20-30% shorter (`benchmarks/queue_bench.cpp`). `try_consume(f)` and `front()`/`pop()` consume an element where it lies; they are for types that cannot move, not for speed (they measured no faster). `Allocator` allocates a runtime ring's slot array.

## Queues by use case: the concept, the twin, and the choice

Every bounded queue models one concept, `bounded_queue_like` (`concepts/bounded_queue.hpp`), and its virtual twin, `bounded_queue<T>` (`interfaces/bounded_queue.hpp`), with adapters both ways and one conformance kit (`interfaces/bounded_queue_conformance.hpp`): first in first out, exact capacity, a failed push changes nothing and does not move from its argument, a throwing copy leaves the queue as it was, and every element arrives exactly once under the producers and consumers the queue's `roles()` allows. The names follow the standard's concurrent-queue proposal (P0260): `try_push`, `try_pop`, and `push_wait`, `pop_wait`, which wait.

`concurrent/queue_twins.hpp` (C++20) chooses the fastest queue for a use case with snicholls-core's named twins. Each queue says what it is good for; the caller says what it needs:

```cpp
using feed  = selected_queue_t<order, queue_request{.needs = {queue_capability::low_latency}}>;     // low_latency ring
using work  = selected_queue_t<task, queue_request{.needs = {queue_capability::many_producers}}>;  // mpmc_queue
using bulk  = selected_queue_t<tick, queue_request{}>;                                              // compact ring
auto chosen = queue_twins<order>::make("low_latency");      // by name at run time, behind bounded_queue<order>
```

What each one is chosen for, measured against Erik Rigtorp's SPSCQueue and MPMCQueue (Mops/s; a quiet 16-core Xeon W-3245 and a 4-core i7-7700K, 2026-12-15; `make bench-queue`, and every CI leg, ARM64 included, prints the tables):

| Use | Queue | What it measured |
|---|---|---|
| streaming, one producer, one consumer | `circular_buffer<T>` (`compact`) | 508 int64 at capacity 65536 on the Xeon, against 83 for Rigtorp's SPSCQueue and 72 for `low_latency` |
| latency, one producer, one consumer | `circular_buffer<T, 0, spsc_layout::low_latency>` | round trip 254-269 ns median (compact 279-389, Rigtorp 248-295); p99 354-401 ns (compact 398-518, Rigtorp 430-480) |
| many producers or consumers | `mpmc_queue<T>`, its waiting forms | 4 producers, 1 consumer: 16.0 (its try forms 5.1, Rigtorp blocking 7.8); 2x2: 12.7 (Rigtorp blocking 12.1) |

**Credit.** The `low_latency` layout's 128-byte spacing and private index, in-place consumption, the allocator, `mpmc_queue`'s waiting forms (a ticket taken with `fetch_add`, then a wait on the slot) and the rule that a constructor that can throw never runs after a ticket is taken are Erik Rigtorp's ideas, from [SPSCQueue](https://github.com/rigtorp/SPSCQueue) and [MPMCQueue](https://github.com/rigtorp/MPMCQueue) (MIT). We took them where they measured faster, and left the rest: his full SPSC layout, padding every MPMC slot to a line, and capacity by `%`, which our mask beats at one producer and one consumer.

## disruptor

The [LMAX Disruptor](https://lmax-exchange.github.io/disruptor/) pattern: a pre-allocated ring of events, sequence counters instead of queue locks, consumers that see contiguous batches, and explicit dependency graphs. Each consumer is pumped by one thread via `poll()` or `run()`. Wait strategies (busy-spin / yielding / blocking) plug in per disruptor.

```cpp
snicholls::disruptor<Trade> d{4096};
auto& journal = d.add_consumer();               // parallel stage
auto& enrich  = d.add_consumer();               // parallel stage
auto& publish = d.add_consumer({&journal, &enrich});  // sees events only after both

// producer thread                       // consumer threads
d.publish([&](Trade& t) {                journal.run(keep_going, [](Trade& t, std::int64_t seq, bool end_of_batch) {
    t = incoming;                            // handlers get batches, in order
});                                      });
```

The producer claims, mutates in place, and publishes with one release store — no allocation after construction, gated so it can never lap the slowest consumer. A design note on moveability: all shared state lives behind a stable heap core, so the disruptor *handle* moves freely even while producer and consumers are running — consumer references stay valid — at the price of one pointer indirection on the hot path.

**Two producer disciplines, chosen at compile time.** `disruptor<T>` is single-producer. `multi_producer_disruptor<T>` lets any number of threads publish concurrently: producers CAS for their slot, then mark it available on publication, so a consumer only ever sees a run of slots that are genuinely all written — the case that matters is sequence *N+1* being published before *N*, which a naive cursor would hand out as a contiguous batch containing a hole.

The split is a template parameter rather than a runtime flag because the single-producer path is the one people benchmark, and it must not pay for a facility it does not use. The multi-producer bookkeeping — the availability marks and their per-lap tagging — lives in a template specialisation whose primary template is *empty*, declared last in the core so the single-producer layout above it is untouched and nothing extra is allocated. The mode you did not choose costs you nothing.

```cpp
snicholls::multi_producer_disruptor<Trade> d{4096};
auto& risk = d.add_consumer();
// any number of threads, no external lock
d.publish([&](Trade& t) { t = incoming; });
```

Both disciplines get the same dependency graphs, batch publication, wait strategies and mid-flight handle moves; the multi-producer path has its own tests for exactly-once delivery, out-of-order publication being gated, wraparound (where the availability marks must distinguish laps), dependency graphs and moves.

## intern_pool

Content-addressed interning ("hash-consing"): identical values collapse to a
single shared, immutable instance, so equal data is stored once and compared by
pointer.

```cpp
snicholls::intern_pool<std::string> pool;
auto a = pool.intern(body);          // first time: adopts `body`
auto b = pool.intern(body);          // same bytes: returns the SAME pointer
assert(a.get() == b.get());          // equal data ⇒ one pointer
```

The pool holds **weak** references, so a value is freed as soon as the last user
drops it — memory is bounded by the live working set, never by history, and there
is no eviction policy to tune. It is **collision-safe**: the hash only selects a
bucket, an exact equality compare decides membership, so two different values can
never alias even in the same bucket (a probabilistic filter cannot promise that).
Templated on `Hash` / `Eq`, so a faster byte hash drops in without touching the
pool; `find()` probes without allocating and `snapshot()` reports interned / hits
/ live.

Its natural home is collapsing repeats at an ingress boundary (idempotency, keyed
by a short id) — one buffer however many times the same message arrives. It is
deliberately *not* wired into the hub's publish hot path: hashing a full frame on
every publish costs more than the allocation a hit would save, so the win there is
the shared-frame fan-out (see [`ws_broadcast_hub`](#ws_broadcast_hub)), not
interning. Right tool, placed where it pays.

## `eventual` and `nonblocking` (`concurrent/eventual.hpp`)

Write blocking functions. Call them without blocking.

**What it is for.** Code that already exists and blocks: a database call, a file read, a pricing routine, a library you cannot change. `nonblocking` makes it asynchronous **with no change to its logic**. The functions keep their signatures and their bodies: plain values in, a plain value out, no future, no callback, no `co_await`, no thread. The code that calls them keeps its shape too: the same calls, in the same order, with the same arguments. One line per function wraps it, and one line at the end asks for the answer.

```cpp
int         fast();
std::string slow();                              // blocks for a while
std::string combine(int, std::string);           // plain values in, plain value out

auto fast_    = snicholls::nonblocking(pool, fast);      // wrap each function, once
auto slow_    = snicholls::nonblocking(pool, slow);
auto combine_ = snicholls::nonblocking(pool, combine);

auto a = fast_();                                // eventual<int>: returns at once
auto b = slow_();                                // eventual<std::string>: returns at once
auto c = combine_(a, b);                         // returns at once: b does not exist yet, and nobody waits for it

std::string answer = c;                          // the one line that blocks
```

An `eventual<T>` is a value that will exist. A wrapped function takes plain values or eventuals and returns an eventual at once. The call is handed to the executor only when every eventual it was given has arrived, and that is done by continuation: **no thread waits for an argument**. Which call waits on which is simply how you passed the results around; two calls that share no argument run side by side. Converting an `eventual<T>` to a `T`, or `get()`, is the only thing that blocks, and it belongs to the code that finally needs the answer.

`std::future` cannot be composed like this. It has no continuation, so handing one result to the next call costs a thread blocked in `get()`: a chain of a thousand `std::async` calls is a thousand threads.

### What `eventual` adds

Everything else here that runs work elsewhere asks you to write your code its way. `eventual` is the one that takes the code as it is.

| | What you write | What it leaves to you |
|---|---|---|
| [`thread_pool`](#thread_pool) | `pool.submit(task)`: a task with no arguments and no answer | getting the answer back, and knowing when it is there |
| [`task_group`](#task_group), [`parallel_for`](#parallel_for) | a batch of tasks, and a wait for all of them | passing one task's answer to another |
| [`task_graph`](#task_graph) | the graph, by hand: every node, and a `precede` for every edge; results passed through variables the tasks share | keeping the edges true to the data as the code changes |
| [`event_loop`](#event_loop) | callbacks, and functions that never block | rewriting every blocking function so that it does not |
| `std::async`, `std::future`, `std::promise` | a future per call, and `get()` wherever one answer feeds another | a thread blocked at every `get()`; the deadlock when a pool waits on itself |
| **`nonblocking`, `eventual`** | **the blocking functions you have, called as you call them now** | **one `get()`, where the answer is finally used** |

What the wrapper works out, and you no longer write:

- **Who waits on what.** It is read off the arguments. Pass a result to a call and that call follows it; two calls that share nothing run side by side. There is no graph to declare and none to keep in step with the code.
- **The promises, futures and threads.** There are none in your code. The executor is named once, where a function is wrapped, and can be any pool, a `std::thread` per call or `std::async`; changing it changes no other line.
- **Errors.** An exception or a failed `result` skips every call that needed the answer and arrives, unchanged, at the `get()`.
- **Waiting inside the pool.** A wrapped function may call another and wait for it, on a pool of any size, one thread included.
- **Stopping.** A scope gives every call made through it one `cancel()` and one deadline.

It is the right tool when the functions block and take microseconds or more. It does not make a blocking call hold no thread: for that the code must change, and the [event loop](#event_loop) is where it goes.

### Anything that can be called

A wrapped function is called through `std::invoke`, so `nonblocking` takes whatever `std::invoke` takes: a lambda (generic, capturing or `mutable`), a function, a function pointer, a struct with a call operator, an overload set, a `std::function`, a `std::bind` result, a member function (on a pointer, a copy or a `std::ref`) and a member. The callable is kept as its own type and called directly, so the compiler sees through it as it would in a plain call. What a call through `nonblocking` costs is the hand-over to the executor, in the table below, and that is the same whatever was wrapped.

```cpp
struct describe {                                // an overload set: one wrapper, called with either
    std::string operator()(int) const;
    std::string operator()(const std::string&) const;
};
auto describe_ = nonblocking(pool, describe{});
auto a = describe_(7);                           // eventual<std::string>
auto b = describe_(std::string("seven"));

auto balance_after = nonblocking(pool, &account::after);          // a member function
auto c = balance_after(&savings, 100);
```

One rule: the callable must be copyable, because each call takes its own copy of it. A lambda that captured a `unique_ptr` is therefore refused, at compile time (a `unique_ptr` as an argument or an answer is fine). And a `mutable` lambda starts every call from the same state, so two calls can never race on it; state that should be shared between calls is captured by reference or held in a `shared_ptr`.

### Composing, every way

Wrapped functions compose as functions do, and they compose with snicholls-core's functional programming (`overloaded`, `first_match`, and `compose`, `pipe`, `then`, `partial`, `bind`, `juxt` in `snicholls::fn`), in both directions. Core's callables can be the function that is wrapped; and a wrapper is itself a function, taking and returning eventuals, so core's combinators compose wrappers. These all compute `plus_one(twice(5))`:

```cpp
auto twice_    = nonblocking(pool, twice);
auto plus_one_ = nonblocking(pool, plus_one);

eventual<int> a = plus_one_(twice_(5));                           // as a function of its arguments
eventual<int> b = twice_(5).then(pool, plus_one);                 // then, on the eventual
eventual<int> c = fn::pipe(twice_, plus_one_)(5);                 // core: left to right
eventual<int> d = fn::compose(plus_one_, twice_)(5);              // core: right to left
eventual<int> e = 5 | fn::then(twice_) | fn::then(plus_one_);     // core: a value through a pipe

eventual<int> f = nonblocking(pool, fn::pipe(twice, plus_one))(5);   // composed first, wrapped once
```

The first five are two calls on the pool each, the second handed the eventual of the first, and none of them waits to be built. The last composes the plain functions at compile time and wraps the result, so it is **one** call on the pool. That is the choice to make: stages that block, or that should run beside other work, are wrapped one by one; stages that are cheap are composed first and wrapped together, and cost nothing extra at run time.

```cpp
auto visit = nonblocking(pool, snicholls::overloaded{              // core's overloaded, wrapped
    [](int v)                { return "int "  + std::to_string(v); },
    [](const std::string& s) { return "text " + s; }});
```

`make demo-eventual` shows one example of each kind of callable and each way of composing, and checks every answer and the number of calls each makes.

### An example: one tree, many threads

`make demo-lz-tree` builds a Lempel-Ziv tree, the phrase dictionary of LZ78: follow the branch for each byte, and where there is none, add one and go back to the root. The function that does this to a piece of text is an ordinary loop. The text is cut into fragments, the function is called on each, and the parts are merged in pairs:

```cpp
part parse(node* root, std::string_view text);   // an ordinary loop: no thread, no future
part merge(part a, part b);

auto parse_ = nonblocking(pool, parse);
auto merge_ = nonblocking(pool, merge);

std::vector<eventual<part>> parts;
for (std::string_view fragment : fragments)
    parts.push_back(parse_(&root, fragment));    // every fragment, into the same tree
// ... merge_(std::move(parts[i]), std::move(parts[i + 1])), in pairs, down to one ...
part whole = std::move(parts.front()).get();     // the one line that waits
```

Every fragment goes into the same tree, and that costs almost nothing because of where the threads are: nearly always on different branches. A thread following a branch takes no lock and writes nothing. Two threads meet only when both add a branch to the same node at the same moment; one succeeds, and the other reads what was added and carries on. On 24 MB of text (16 cores, a busy machine):

| | MB/s | Threads met, of branches added |
|---|---:|---:|
| Plain pointers, one thread, no pool | 5 | |
| `nonblocking`, one thread, one fragment: the same tree exactly | 5 (within 2% of plain, either way, over two runs) | 0 |
| 2 threads, 16 fragments | 13 | 9 of 3.06 million (0.0003%) |
| 4 threads, 32 fragments | 25 | 29 (0.0009%) |
| 8 threads, 64 fragments | 43 | 47 (0.0015%) |
| 16 threads, 128 fragments | 101 | 115 (0.0038%) |

So sharing the tree costs nothing measurable when there is nobody to share with, and threads met about once in thirty thousand branches at sixteen threads. The speed-up is more than the number of threads on this run. The likely reason, which the demo does not prove, is that each fragment's nodes sit together in memory, so a thread's recent branches stay in its cache. The demo checks the tree and the meetings, not the speed.

One caution. The phrases a fragment finds depend on what the others have already added, so this is a correct shared dictionary of the text (every phrase of every fragment, once), not the tree a single pass builds, and not a byte-exact LZ78 compressor: a decoder would need the order in which phrases were added.

### What `nonblocking` takes and gives

| | |
|---|---|
| **The executor** | anything with `submit(callable)`: every pool here, `task_pool&` when the pool is chosen at run time, `thread_executor` (a `std::thread` per call), `async_executor` (`std::async`), `inline_executor` (the calling thread, for tests) |
| **Arguments** | a plain value is kept and then moved into the call; an eventual is read where it is; an eventual given up with `std::move` has its value moved into the call (for a `unique_ptr`); a reference goes in `std::ref` |
| **Order** | only what the data says. Where one call must follow another for its side effect, pass the first's `eventual<void>` to the second: it is waited for, then dropped from the arguments |
| **Waiting inside a pool** | never deadlocks it. A thread that waits on a call that has not started runs that call itself, and the calls it depends on first; it blocks only on a call another thread is running at that moment. A pool of one thread can wait on its own work |
| **Exceptions** | kept in the eventual. A call that takes a failed eventual is not made; its own eventual carries the same exception, and `get()` rethrows the original |
| **Results** | when a function takes a `V` and is given a `result<V, E>`, the result is opened for it. On an error the function is not called and the error is passed on, in a result of what the function would have returned. A function that takes the `result` itself is given it as it is |
| **Values from elsewhere** | `eventual_source<T>` is the writing end, set once from any thread: an event-loop callback, a message. `eventual_from(executor, std::future)` brings another library's future in, at the cost of one blocked call |
| **Not blocking** | `ready()`, `failed()`, `try_get()` |
| **Waiting no longer than** | `wait_for(2s)`, `wait_until(when)`: the caller stops waiting; the work carries on. To stop the work, use a scope (below) |

With snicholls-core's `result`, a chain of functions that know nothing about results short-circuits the way `SNICHOLLS_TRY` would:

```cpp
result<customer, error> find_customer(int id);                     // blocks: a database
result<int, error>      count_orders(int id);                      // blocks: another service
std::string             format_report(const customer&, int);       // plain values: no result, no future, no thread

auto c      = find_customer_(id);
auto n      = count_orders_(id);                 // runs beside find_customer: they share nothing
auto report = format_report_(c, n);              // eventual<result<std::string, error>>
// If either lookup fails, format_report is never called and report holds that error.
```

The header itself is C++17 and does not include snicholls-core: a result is recognised by its members (`is_ok`, `unwrap_unchecked`, `map`, `and_then`), so it works with core's `result` and with any type shaped like it.

**What it does not do.** It makes blocking code concurrent and composable; it does not make it cheap.

- A function that sleeps or reads a socket still holds a thread while it does. Ten blocking calls at once need ten threads, and a pool of four will run four and queue six. For I/O that holds no thread, use the [event loop](#event_loop).
- Branching on a value needs the value: `if (text.get().empty())` blocks. Put the branch inside a wrapped function and it does not.
- A plain argument is moved into the call, and a reference in `std::ref` must outlive it.
- A call that is already running cannot be stopped from outside; see the next section for what cancelling and deadlines can and cannot do.

### Catching and cleaning up: `on_error`, `finally`, `attempt`

The language's `try`, `catch` and destructors work on the code that is running now. A call made through `nonblocking` has not happened yet: the `try` block around it is left before it runs, and a destructor runs when the scope is left, not when the chain has settled. So before these, the only place to catch was around the final `get()`, on the thread that blocks, and clean-up after several calls that may each fail had to be written there by hand.

```cpp
auto report = format_(find_(id))
                  .on_error(pool, [](const not_found&) { return std::string("nobody"); },   // catch one type
                                  [](const std::exception&) -> std::string { throw; })      // rethrow the rest
                  .finally(pool, [&] { connection.close(); });                              // always, once
```

Both are attached now, return an eventual at once, and run later.

| | `on_error(executor, handlers...)` | `finally(executor, f)` |
|---|---|---|
| **Runs when** | the eventual failed: an exception from its call or from anything it depended on, or (for an `eventual<result<V, E>>`) a result holding an error | the eventual has settled, however: a value, a failure, a call given up by a cancelled scope or by a deadline. Exactly once |
| **Is given** | the exception, by the handler's parameter type; or the result's error | nothing, or the settled eventual (`failed()`, `try_get()` and `get()` say how it ended) |
| **Gives** | an eventual of the same type: the value untouched, or what the handler returned, or the failure if no handler takes it | an eventual of the same type: the same value or failure |
| **If it throws** | that replaces the failure; a bare `throw;` passes the original on | that replaces the value or the failure, as in Dart and Java |
| **Cost when nothing failed** | nothing goes to the executor: the value passes through on the thread that delivered it | one call on the executor |

**Handlers are tried in order, as `catch` clauses are.** The first that fits is called, and what it throws is not offered to the ones after it.

| A handler that takes | Is called for |
|---|---|
| one type, `[](const not_found&)` or a function `int recover(const std::exception&)` | an exception of that type or derived from it |
| nothing, `[] { ... }` | any exception; and a result's error |
| a `std::exception_ptr` | any exception |
| a result's error type, or an `overloaded` of several | a result holding that error |

A handler returns the value to carry on with, so its return type must convert to the eventual's (a handler that only rethrows says so: `-> std::string { throw; }`). A cancelled or timed-out call fails with `eventual_cancelled`; catch that type to handle it.

**`attempt` is the three as one wrapped function.** It wraps the body in `nonblocking` itself, and is called as a `nonblocking` function is:

```cpp
auto balance_ = attempt(pool, balance_of)                       // legacy blocking code, unchanged
                    .on_error([](const no_such_account&) { return 0; },
                              [](const ledger_down&) { return -1; })
                    .finally(close_connection);
auto total = add_(balance_(a), balance_(b));                    // eventuals, at once
```

Each function is held by its own type, so nothing is type-erased, and an `attempt` with no handlers or no finally function does not pay for one. `on_error` may be given more than once and the handlers add up in order; the handlers always run before the finally function.

`make demo-try-catch-finally` shows all of it: eight kinds of failure and the handler each reaches, throw and rethrow, `finally` after every way a call can end, a transfer of three steps cleaned up from whatever state a failure left it in, nesting, a deadline caught, results, and 3,000 calls at once each cleaned up exactly once. `make demo-eventual` has a shorter version as its eighth section.

**`nonblocking_overloaded(executor, f, g, h)`** is `nonblocking(executor, overloaded{f, g, h})` spelled once: one wrapped function, the overload chosen by the arguments' types (an `eventual<int>` chooses the `int` overload). It is there where snicholls-core is on the include path and the build is C++20.

### Cancelling, and deadlines: `eventual_scope`

A scope is a group of calls that can be stopped together, by hand or by a deadline.

```cpp
snicholls::eventual_scope scope(pool, 2s);       // everything made through it has 2 seconds
auto find_   = scope.nonblocking(find_customer);
auto format_ = scope.nonblocking(format_report);

auto report = format_(find_(id));
report.get();                                    // the report, or snicholls::eventual_timed_out after 2 seconds

scope.cancel();                                  // or by hand, from any thread: snicholls::eventual_cancelled
```

A blocking function that is already running cannot be stopped from outside; nothing in C++ can do that safely. So this is what stopping a scope means:

| | When the scope is cancelled, or its deadline passes |
|---|---|
| **A call that has not started** | is given up at once. It is never made; its eventual fails with `eventual_cancelled` or `eventual_timed_out` (which is an `eventual_cancelled`), and so does everything that depends on it. It does not wait for its arguments to arrive first |
| **A call made through the scope afterwards** | fails the same way, at once |
| **Anyone waiting in `get()`** | is released, with that exception |
| **A call that is running** | finishes, and its result stands. If its first parameter is an `eventual_stop_token` (or, as C++20, a `std::stop_token`) it is given the scope's, and can look at it between steps and return early |
| **Finished work** | stands |

So a waiter is released on time and no new work starts; the one thing left to finish by itself is whatever was already inside a blocking call that does not look at its token.

**Who keeps the time.** A deadline is measured on a [`loop_clock`](#event_loop): real time unless you give one. With a `manual_clock` a test makes a two-second deadline pass by advancing the clock, with no sleeping; with a `scaled_clock` deadlines pass at the speed of a replay. Deadlines are fired by one small thread shared by every scope in the process, so this works with every executor and on every platform, with no event loop. If you do have a loop or a `time_master`, it can keep the deadline instead, because `expire()` is public and is all a deadline calls:

```cpp
snicholls::eventual_scope scope(pool);                    // no deadline of its own
tm.add_once(2s, [scope] { scope.expire(); });             // the time_master keeps it
```

One caution: a `loop_clock` has a single waker. A clock given to a scope must not be the one a running `event_loop` is using; drive the scope from that loop with `expire()` instead.

A scope is a handle (copies stop the same calls). Destroying it stops nothing: the calls are values that outlive it.

### What `eventual` costs

`make bench-eventual`, macOS, Apple Clang `-O3`, on the development machine; thousands per second. The function does nothing, so this is the mechanism alone.

| One call, started and waited for | 1 worker | 4 workers | 8 workers |
|---|---:|---:|---:|
| `nonblocking(pool, f)` → `eventual` | 540 | 497 | 623 |
| `async(pool, f)` → `std::future`, the same pool | 518 | 516 | 495 |
| `std::async(std::launch::async, f)` | 60 | | |

| A chain, each call taking the last one's result | 10 long | 100 long | 1,000 long |
|---|---:|---:|---:|
| `eventual`, 4 workers | 196 | 248 | 328 |
| `std::async`, each stage blocked on the one before | 51 | 60 | 59 |

A call through `nonblocking` costs about 2 microseconds, the same as a `std::future` on the same pool within the noise of this machine, and a dependent call costs 3 to 5. A chain is four to five times faster than `std::async`'s, and holds four threads, not one per stage. A tree that sums 1,024 values in pairs (2,047 calls, each inner one taking two results) runs at 340 thousand calls a second. It is the right tool for functions that take microseconds or more; do not wrap an addition.

### How `eventual` is tested

31 tests in the main suite, and two more with snicholls-core when built as C++20. Nothing sleeps to make a point: a call is held back by a gate the test opens when it chooses, so "not ready yet" is a fact and not a race against a clock.

- On a pool of one thread, 41 dependent calls are composed on a value that does not exist; other work still goes through the pool, and nothing has been called.
- Two calls that share no argument each wait to see the other running.
- A wrapped function waits on wrapped calls, three levels deep, on a pool of one thread.
- An exception at the head of a chain: nothing downstream is called, and `get()` rethrows the original.
- Results: opened, passed on, not wrapped twice, first error of two; once with a result type written for the test and, as C++20, again with snicholls-core's own.
- Scopes: cancel gives up a chain that is waiting on a value that never comes, at once, and calls nothing; a running call is not interrupted, and one that takes a token (ours or `std::stop_token`) returns early; a two-second deadline on a manual clock holds at 1,999 ms and passes at 2,000; a real-time deadline releases a waiter blocked in `get()`; a scope cancelled under three threads making calls leaves every eventual with its value or `eventual_cancelled`.
- `on_error`: handlers tried in order by type, a base of what was thrown, anything; no handler fits and the failure passes on; a handler recovers, throws another, or rethrows with a bare `throw;`, and what it throws is not offered to the handlers after it; a value sends nothing to the executor (counted); a result's error handled by the same handlers.
- `finally`: once after a value, a failure and a call given up by a cancelled scope; it sees how things ended; what it throws replaces them; after `on_error`, in that order.
- `attempt`: 3,000 calls at once, a third failing each way, every one cleaned up exactly once; and on a pool of one thread, waited for from that thread.
- Every executor runs the same body: a pool, `task_pool&`, `thread_executor`, `async_executor`, `inline_executor`.
- Four threads build and wait on 240 trees of 63 calls each, on four workers and again on one.

## A table that never blocks (`concurrent/concurrent_table.hpp`)

A table of rows that any thread may update, read and listen to, and that never makes a thread wait: for a portfolio, a quote board, a risk report, anything displayed or streamed while it changes. C++20, with snicholls-core on the include path.

```cpp
struct position { std::int64_t security; double quantity, entry, last, pnl, pnl_home; };
struct book { double fx = 1; };                                   // what every row depends on

concurrent_table<position, std::int64_t, book> table({.derive = [](position& p, const book& b) {
    p.pnl = p.quantity * (p.last - p.entry);                      // the rest of the row, from its inputs
    p.pnl_home = p.pnl * b.fx;
}});

auto jpm = *table.upsert(1001, position{1001, 500, 240.0, 240.0});
table.update(jpm, [](position& p) { p.last = 251.5; });           // a row update: any thread, never waits
table.set<3>(jpm, 252.0);                                         // one cell, by its column
table.update_params([](book& b) { b.fx = 1.52; });                // a column update: every row is derived again
position now = table.read(jpm);                                   // a consistent copy: never waits

auto c = table.on_change([](const auto& change) {                 // every change, in order for each row
    change.for_each_changed([&](std::size_t column, const table_cell& was, const table_cell& is) { /* ... */ });
});
```

**How nobody waits.** Each row has a gate of one word.

- A writer takes the row with one compare-exchange, applies its change to a copy, derives the rest of the row, publishes it, and lets go.
- A writer that finds the row held does not wait. It leaves its change on the gate and returns; the holder applies what has been left before it lets go, with one derivation and one notification for the lot. Three prices arriving at once for one security cost one recalculation.
- A reader takes no part in that: it copies the row and checks a sequence number, and writes nothing.
- A column update is not a lock on a column. What every row depends on (the portfolio's currency, an exchange rate, a hedge ratio) is the table's *parameters*, one value with a version. When it changes, the thread that changed it has each row derived again through the row's own gate. A row update that arrives meanwhile derives with the parameters current at that moment, so the two can meet in either order and the row comes out the same.

**What a row can be.** Anything the row contract accepts ([`concepts/table_row.hpp`](TSMoveables/concepts/table_row.hpp), with its interface twin [`interfaces/table_row.hpp`](TSMoveables/interfaces/table_row.hpp) and one conformance kit):

| Row | Columns | How it is published |
|---|---|---|
| a plain struct of numbers, ids and fixed strings; a `std::array` | at compile time (`set<3>`, `row_cell<3>`) and at run time | in place: a sequence number and atomic words, as [`seqlock`](#seqlock) does it. Nothing is allocated |
| a `std::tuple` or `std::pair` | the same | in place where the standard library's tuple is trivially copyable; otherwise as below |
| a `std::vector`; a struct with a `std::string` or a `std::vector` in it | at run time (and at compile time for the struct) | each update publishes a new immutable copy behind an atomic pointer, reclaimed by hazard pointers |
| a row of another library (an object whose columns are the leaves of its fields) | as that library says, through `table_row_traits` | by the same rule |
| `any_table_row` | at run time | a row whose shape is chosen while the program runs |

A cell is reached at run time three ways: as a value (`table_cell`, which is snicholls-core's `sql_value`, so a SQL fetch and a listener use one type); by `set(row, column, value)`, which refuses a value the column's type cannot hold exactly and never truncates; and as the typed cell itself, with snicholls-core's `overloaded`, which converts and allocates nothing:

```cpp
table.visit(jpm, column, overloaded{[](double& price) { price *= 1.01; }, [](std::int64_t&) {}});
```

**The rest of the interface.**

| | |
|---|---|
| `update_each(f)` | a column whose values differ by row: `f(key, row)` on every row, through each row's gate |
| `options::derive_with_key` | a derivation that needs the row's key (a row of a matrix needs to know which row it is) |
| `on_change(f)`, `on_params(f)` | listeners, called on the thread that published, before the row is let go: so one row's changes arrive in order. A listener that changes the same row again leaves its change for the holder, which is itself |
| `link(source, target, map)` | a table that listens to a table: `map(change, target)` updates `target` from each change of `source` |
| `for_each(f)`, `snapshot()` | the whole state, for a listener that has just arrived: each row exact, with its version |
| `mark()`, `merge(mark, rows)` | a fetch of the whole table from somewhere slow. A row published since the mark keeps what it has, and is reported, not overwritten |

**What it costs.** `make demo-portfolio-table`: a portfolio of 2,000 positions in five currencies, a row of 18 columns (144 bytes) of which 9 are derived. macOS, Apple Clang `-O2`, on the development machine, one thread unless it says otherwise.

| | Each | A second |
|---|---:|---:|
| A quote (bid, ask, last), by handle, the row derived | 49 ns | 20 million |
| The same by key, the lookup included | 70 ns | 14 million |
| A read of one row, a consistent copy | 6 ns | 170 million |
| A quote through a signal, with two tables listening behind the portfolio and updated by it | 181 ns | 5.5 million |
| A column update (the portfolio's currency), every row derived again and both listening tables updated | 150 ns a row | 300 microseconds for 2,000 rows |

Latency of one quote by handle, with the two readings of the clock that measure it (about 40 ns) included: p50 88 ns, p99 96 ns, p99.9 137 ns.

Under load the figure that matters is a different one. With four quote threads, an FX thread (400 ticks) and a thread changing the hedge ratio and the benchmark (200 changes), each of those 600 deriving all 2,000 rows, a reader, and a listener counting every changed cell, the demo takes 2 million quotes in 1.2 seconds: 1.7 million a second. That is a twelfth of the single-thread figure, and the reasons are in what it is doing: every quote goes through a signal, whose emit takes a mutex; every change updates a table of five rows and then a table of one row, which all four threads meet on; and the listener compares 14 cells of every change. Meanwhile the reader took over 100 million consistent rows, none torn; no quote was lost; and every table agreed with the one it listens to.

**Against the tables written by hand.** `make bench-table`: the same 2,000 positions and the same derivation on four tables. macOS, Apple Clang `-O3`, on the development machine (32 threads); millions a second unless it says otherwise. Every run is checked: no quote lost, every row derived with the last book.

| Quotes a second, each thread on many rows | 1 thread | 2 | 4 | 8 |
|---|---:|---:|---:|---:|
| `concurrent_table` | 19.2 | 13.2 | 26.6 | 51.9 |
| a mutex for each row, a `shared_mutex` for the book | 15.9 | 2.3 | 2.2 | 2.3 |
| a `shared_mutex` and a `std::unordered_map` | 20.7 | 1.6 | 0.6 | 0.7 |
| one `std::mutex` and a `std::unordered_map` | 44.0 | 5.6 | 3.8 | 4.0 |

| | 8 threads on one row | 4 writing and 4 reading: quotes | reads |
|---|---:|---:|---:|
| `concurrent_table` | 6.4 | 28.2 | 145.6 |
| a mutex for each row | 4.2 | 1.0 | 40.6 |
| a `shared_mutex` and a map | 2.2 | 0.3 | 0.4 |
| one mutex and a map | 13.2 | 2.0 | 3.9 |

| A column update (the book changes, all 2,000 rows derived again) | alone, ns a row | with 4 quote threads, ns a row | quotes a second meanwhile | the longest one quote took |
|---|---:|---:|---:|---:|
| `concurrent_table` | 45 | 46 | 14.4 | 74 microseconds |
| a mutex for each row | 18 | 23 | 1.1 | 4,515 microseconds |
| a `shared_mutex` and a map | 5 | 8 | 0.5 | 2,255 microseconds |
| one mutex and a map | 5 | 6 | 1.7 | 2,898 microseconds |

What these say, the unflattering parts included:

- **With one thread, a mutex nobody else wants is faster:** 44 million quotes a second against 19. An uncontended lock costs almost nothing, and `concurrent_table` pays for publishing 18 atomic words and for calling `derive` through a `std::function`. If one thread writes and nobody reads, use a plain container.
- **With two threads or more it is the other way round, by 4 to 40 times.** The locked tables stop scaling at one thread and get slower; `concurrent_table` goes from 13 to 52 million a second between 2 and 8 threads. (Its own step down from 1 thread to 2 is the rows moving between cores: a row last written by another core has to be fetched from it.)
- **Readers do not slow writers, and are not slowed:** 146 million reads a second beside 28 million quotes.
- **Eight threads on one row is the case a single mutex wins,** 13 million against 6: a change that finds its row held allocates a node, where a lock just waits a moment. Changes that meet are still published together, and no thread waits.
- **A column update alone costs ten times a plain loop under a lock:** 45 ns a row against 5, because each row is published through its own gate. What that buys is in the last two columns: while the column changes, quotes keep arriving at 14 million a second and the slowest of them takes 74 microseconds. Under a lock they wait for the whole column, 2 to 4.5 milliseconds.

**What "never blocks" does not promise.**

- A change left on a held row is applied when its holder gets to it. That is at once, unless the operating system has taken that thread off its core; the thread that left it is free either way.
- A reader of one row tries again if that row is published while it copies.
- A function given to the table (a change, `derive`, a listener) runs on whichever thread applies it. It must not block and must not throw: the table cannot give an exception back to a thread that has already returned.

**The limits of this version.**

- Rows are never removed, and a table holds at most `options::capacity` rows (allocated 64 at a time, as they are needed).
- A snapshot is exact row by row, not one instant across rows.
- A change that finds its row held allocates one small node; a row that is not trivially copyable allocates a copy at each update.
- Deriving a row again publishes it even when nothing came out different, so a listener can be told of a change with no cell that differs, and `merge` treats that row as changed.
- Listeners run on the writing thread. A slow one (a UI) should hand the change to a queue of its own; a conflating feed for that is not built yet.
- `concurrent_table` does not move.
- Three costs the benchmark shows, not yet worked on: the single-thread quote (the `std::function` call and 18 atomic words), the column update's 45 ns a row, and the node allocated when a change finds its row held.
- Not with MSVC yet: the rule that gives a plain struct its columns uses snicholls-core's struct reflection, which MSVC does not compile (C1009), so the table's tests do not run there.

**How it is tested.** 9 tests in the main suite for the table and 5 for the row contract, as C++20:

- Rows put in, found, and updated by handle, key, compile-time cell, run-time value and typed cell, the rest of the row derived each time.
- A change to the parameters derives every row; a row that arrives afterwards is derived with what is current.
- A listener is given each change before and after, cell by cell and in order, and may change the row again.
- Every kind of row: a tuple, an array, a vector, a struct with strings, a run-time row, an object of fields.
- Six writers on every row, a currency changing 300 times and a reader: 360,000 updates, none lost, no row torn or stale.
- Eight writers on one row: every change applied once, and every publication told to the listener once.
- A fetched table merged while a price arrives: the row that changed keeps what it has.
- A table of sums that listens to a table of positions agrees with it after 80,000 updates and a currency change.
- The row contract: each kind of row passes the one conformance kit, as itself and behind the interface, and a row that truncates, changes when refusing, writes a neighbour, repeats a name or answers past the end is caught.

## A tree that never blocks (`concurrent/concurrent_tree.hpp`)

A portfolio is not a table but a tree: a portfolio, its security currencies, the shares in each, the options on each
share. `concurrent_tree` is that tree with its shape written as types, so the compiler knows what hangs from what,
and with a `concurrent_table` for each kind of node, so any thread updates any node and none waits.

```cpp
struct book     { double value = 0;                    bool operator==(const book&) const = default; };
struct currency { double fx = 1, local = 0, value = 0; bool operator==(const currency&) const = default; };
struct stock    { double quantity = 0, last = 0, fx = 1, local = 0, value = 0;
                  bool operator==(const stock&) const = default; };

struct rules {
    void down(const currency& c, stock& s) const { s.fx = c.fx; }       // what a child takes from its parent
    void derive(stock& s) const { s.local = s.quantity * s.last; s.value = s.local * s.fx; }
    void up(currency& c, const stock& was, const stock& is) const       // what a parent sums
    { c.local += is.local - was.local; c.value += is.value - was.value; }
    void up(book& b, const currency& was, const currency& is) const { b.value += is.value - was.value; }
};

concurrent_tree<tree_chain<book, currency, stock>, rules> tree;         // book -> currency -> stock

auto fund = *tree.add<book>(1, {});
auto aud  = *tree.add<currency>(fund, 36, {.fx = 0.65});
auto bhp  = *tree.add<stock>(aud, 1001, {.quantity = 500});
tree.update(bhp, [](stock& s) { s.last = 45.10; });     // a row update: any thread, never waits
tree.update(aud, [](currency& c) { c.fx = 0.66; });     // a column update: every stock under AUD follows
book now = tree.read(fund);                             // already has both
```

**The shape** is the one thing you declare, three ways that mean the same:

```cpp
tree_chain<book, currency, stock, option>                              // a single line of descent
tree_of<book, index, node<currency, node<stock, option, warrant>>>     // as it is drawn: node<Kind, Children...>
tree_schema<child_of<book, book>, child_of<currency, book>, ...>       // relation by relation
```

A root is its own parent, so every node has one. From the list the compiler knows that a stock can only be added
under a currency, that `parent(stock)` is a currency and that `path(option)` is (book, currency, stock, option).

**No pointers between nodes.** Each kind is a table. A node is a `node_id<Kind>`, the 32-bit number of its row; its
parent is a number beside the row, and a parent's children are a chain of numbers.

**The rules** are members found at compile time; a kind or a relation without one costs nothing.

| rule | what it does | when |
|---|---|---|
| `down(const Parent&, Child&)` | copies into a child what it takes from its parent (a rate, the underlying's price) | the parent changes; the child is added |
| `derive(Kind&)` | the rest of the row, from its inputs | after every change |
| `up(Parent&, const Child& was, const Child& is)` | moves the parent by the difference the child's change made | the child changes |
| `sums(const Parent&)` | names the columns `up` adds to, as a tuple of members | lets writers add to a held parent and go; needed for deferred |
| `clear(Kind&)` | forgets what `up` summed into a row; not needed where `sums` is given | `clone()` |

A relation's `up` decides how far a number travels. Profit in the security's currency is summed into the currency
node and stops there; profit in the portfolio's currency is carried on to the root. Nothing is walked that need
not be: a tick on one stock costs its own chain to the root, not its siblings, and a parent whose change is nothing
a child takes touches no child.

**Events.** A change can have a name. An event is any type, and what it does to a kind is a rule:

```cpp
struct price_tick { double price; };
void on(equity& e, const price_tick& t) const { e.price = t.price; }      // in the rules

tree.process_event(bhp, price_tick{45.6});     // one node
tree.process_event(end_of_day{});              // every node of every kind that has a rule for it
```

`process_event` is `update` with the change found by the event's type, so it costs what `update` costs. A new kind
of input is a new type and a rule, and the interface does not change; an event with no rule for that node does not
compile. Events are values, so one can be sent through a codec and applied where it arrives. `concurrent_table`
has the same, with the change as a function beside the row's type: `void on_event(position&, const price_tick&)`.

**Walking it.** A visitor is called with each node it can take and skips the rest, so an `overloaded` set handles
each kind its own way:

```cpp
tree.walk(overloaded{[&](const stock& s) { ... }, [&](node_id<currency> id, const currency& c) { ... }});
tree.walk(aud, f);                   // a subtree, parents first      tree.walk_children_first(f);   // leaves first
tree.for_each_node(f);               // kind by kind: the fastest     tree.for_each_leaf(f);
tree.for_each_ancestor(bhp, f);      // the nearest first             tree.for_each_child<stock>(aud, f);
tree.update_each<stock>(change);     // every node of a kind          tree.update_subtree(aud, overloaded{...});
tree.size(); tree.count_children(aud); tree.count_descendants(fund); tree.count_leaves(); tree.is_leaf(bhp);
```

and the shape itself is types and constants: `tree::kinds`, `children_t<Kind>`, `leaf_kinds`, `root_kinds`,
`path_t<Kind>` (core `type_list`s), `depth<Kind>`, `height`, `is_leaf_kind<Kind>`, `descends_from<Kind, Ancestor>`,
`for_each_kind(f)`.

**As a table.** `tree.path(id)` is the row with its ancestors as a tuple, root first; `tree.trace(id)` the same
from the node to the root; `tree.trace_ids(id)` the nodes themselves as a tuple of typed `node_id`s, which are the
tree's references (each can be read and updated); `path_t`, `trace_t`, `path_tuple_t` and `trace_tuple_t` are
their types. Then `tree.flat(id)` the same as one flat row
of every cell, `tree.for_each_path<option>(f)` a row for each option with everything it hangs from, and
`tree.table<stock>()` the level itself, a `concurrent_table`.

**A scenario.** `tree.clone()` is a tree of its own with the same nodes under the same ids. The original is only
read, so nobody waits for a clone. With `sums` (or a `clear` rule) the copy sums itself again from its own children, so it is
whole in itself even where a change was on its way up the original at that moment.

```cpp
auto what_if = tree.clone();
what_if.update(aud, [](currency& c) { c.fx = 0.60; });
double loss = what_if.read(fund).value - tree.read(fund).value;
```

### Asking it questions (`concurrent/tree_query.hpp`)

A sum the rules keep is already in the row of every node above it, so an aggregate at any level (a portfolio's
profit in the portfolio's currency, an account's unsettled quantity) is one read: about 3 nanoseconds. This header
is for the questions nobody wrote a rule for.

```cpp
node_id<portfolio> owner = ancestor<portfolio>(tree, fill_id);          // a typed hop: no row is read
bool mine = is_under(tree, fill_id, portfolio_id);

for_each_descendant<fill>(tree, security_id, [&](node_id<fill> id, const fill& f) { ... });
auto unsettled = select<fill>(tree, portfolio_id, [](const fill& f) { return !f.settled; });   // a vector of rows
double notional = fold<fill>(tree, portfolio_id, 0.0, [](double s, const fill& f) { return s + f.notional; });

auto total = map_reduce<fill>(pool, tree, 0.0, [](const fill& f) { return f.notional; }, std::plus<>{});
use(total.get());                                                       // an eventual: nobody waits until here
```

- **Only what can hold the answer is walked.** Which kinds lie between a security and a fill is known when the
  program is compiled, so no other branch is looked at. `ancestor<Portfolio>(tree, fill)` compiles only if a fill
  does hang from a portfolio.
- **Any callable is the visitor**, so a chain of core's pipeline stages is one (`filter(...) | transform(...) |
  sink`), and `select` returns a vector that `std::views` and core's functional take from there.
- **`map_reduce` returns an `eventual`**, so answers compose before they exist: `ratio_(part, whole)` takes two of
  them and blocks nobody. The executor is any pool, by concept, or a `task_pool&` chosen at run time.
- **Alongside writers:** rows are read without waiting; each row is exact, the answer is not one instant.

Measured on an 8-core x86-64 Mac over 3,456 nodes nine levels down: the nodes of one kind under one ancestor,
filtered, take 14 microseconds through the tree and 215 by scanning them all. **Parallel is not free:** a sum over
those nodes takes 11 microseconds on one thread and 85 on a pool. `map_reduce` pays for tens of thousands of rows
or a map that costs something.

### Kept, sent and followed (`concurrent/tree_stream.hpp`)

A tree as records: one record is one node as it stands (its kind, its key, its parent's key, its row), the same
for a node that is new and one that has changed. So a record can be read twice, a stream can be joined late, and a
record that was lost is made good by the next one for that node.

```cpp
raw_value_codec codec;                                            // or JSON, binary, base64 over either
write_tree(tree, codec, [&](std::string_view r) { out.broadcast(r); });        // the whole tree, parents first
auto feed = publish_tree(tree, codec, [&](std::string_view r) { out.broadcast(r); });   // and every change

mirror_of<portfolio_tree> copy;                                   // the other end: the same shape, no rules
auto in = net::tcp_subscribe("10.0.0.5:31338", [&](std::string_view r, const peer_address&) {
    read_record(copy, codec, r);
});

save_tree(tree, codec, file);    load_tree(copy, codec, file);    // std::ostream, std::istream
```

**The codec is the hook.** Rows and keys go through any value codec of snicholls-core's contract (`encode(value,
std::string&)`, `decode<T>(bytes)`), which is the shape the family's JSON, binary and base-N codecs already have:
a JSON codec gives rows a person or a browser can read, base64 rows that go through text, and core's
`raw_value_codec` the row's bytes as they are (the fastest; machines of one kind). The sink is any function of a
`std::string_view`, so the same records go to a TCP or UDP sender, a WebSocket, a file or a string.

Nodes are known by their keys, not their ids, and the two ends are compiled with the same schema. The tree that
reads has no rules: a record carries the whole row, sums included.

**For a browser: pure JSON.** The same stream with no binary frame, one JSON text a record, written by
snicholls-core's `json_writer` (the bytes nlohmann would write):

```cpp
write_tree_json(tree, [&](std::string_view json) { socket.broadcast(json); });               // a snapshot
auto live = publish_tree_json(tree, [&](std::string_view json) { socket.broadcast(json); }); // and every change
```

```json
{"v":1,"op":"snapshot_begin","big_integers":"string","non_finite":"string","bytes":"hex","schema":[
  {"kind":0,"name":"portfolio","parent":null,"columns":[{"name":"value","type":"number"}, ...]}, ...]}
{"v":1,"op":"upsert","kind":3,"kind_name":"equity","key":1001,"parent":36,"ordinal":0,"version":7,
 "row":{"quantity":500.0,"cost":44.0,"price":46.0, ...}}
{"v":1,"op":"snapshot_end","count":751}
```

- **The schema comes first**, so a client builds its tables from it with no generated code: every kind, its
  parent kind, and each column's name and type.
- **One operation.** An upsert carries the whole row, so a record can be applied twice, a stream joined late, and
  a lost record is made good by the next for that node. `version` is the row's, to drop a record that is older.
- **`parent` is the parent's key, `null` for a root; `ordinal` is the node's place among its siblings** in the order
  they were added, so every client lists children the same way.
- **What JSON cannot hold is a string**, and the header says so once: integers beyond 2^53 as their digits, NaN and
  the infinities by name, bytes as lower-case hexadecimal.
- **Names:** a kind is `tree_kind_name<Kind>` (the type's name unless specialised); a column is its
  `table_column_names` entry, or `c<n>`; a column may carry a `semantic` hint for a front end
  (`table_column_semantics<Row>`, or `column_semantic(i)` in a row type's own traits).
- `read_json_record(mirror, json)` applies a record to a `mirror_of<Tree>`, for a C++ follower and for tests.

A cell whose type has no run-time value in a row (a plain struct inside a row) is sent as `null`.

### On a screen (`concurrent/tree_view.hpp`)

What is open and what is hidden belongs to a window, not to the tree: two windows on one tree open different
nodes. `tree_view` is that state, beside the tree, and the lines it leaves to draw. The tree knows nothing of its
views and does nothing for them.

```cpp
tree_view view(tree);                              // one for each window
view.open(fund);  view.open_to(2);  view.open_all();  view.toggle(line);     // a click on a line
view.hide<option<equity>>();  view.hide(aud);      // a kind, or one node, with what is under it

for (const tree_line& line : view.refresh())       // once a frame: kind, depth, open, has_children
    view.visit(line, overloaded{                   // the row as it stands now, each kind its own way
        [&](const currency& c) { ... },
        [&](node_id<equity> id, const equity& e, std::uint64_t version) { ... },   // version: highlight a change
    });
view.lines(first, count);                          // the part in a window: a clipper, a scrolled list
```

It is for any front end and includes none. An immediate-mode one (Dear ImGui, FTXUI) calls `refresh()` each frame
and draws the lines; with a deferred tree it calls `tree.settle()` first. A browser on a WebSocket is sent the
records of `tree_stream.hpp` through a JSON codec. `table_view` does the same for a `concurrent_table`: `filter`,
`order`, `refresh()`, `rows(first, count)`.

### Every kind of instrument (`finance/instrument_tree.hpp`)

`instruments::portfolio_tree` is the tree of snicholls-core's instrument kinds (`finance/instruments.hpp`, where
the rows and the valuation rules are): a portfolio, its security currencies, and under each

| holding | what is written on it |
|---|---|
| `cash`, `fund` | |
| `equity` | `option`, `future`, `warrant`, `cfd` |
| `market_index` | `option`, `future` and `option` on the future |
| `bond` | `option`, `future` and `option` on the future |
| `reference_rate` | `future` and its `option`, `swap_on` and its `option` (a swaption) |
| `credit` | `swap_on` (a default swap) |
| `fx_pair` | `forward_on`, `option`, `swap_on` |
| `commodity` | `option`, `future` and `option` on the future |
| `crypto` | `perpetual`, `future`, `option` |

A derivative is a kind made from its underlying's kind (`option<equity>`, `option<future<commodity>>`), so each can
only be added under what it is written on. Every position has the same columns (quantity, cost, price, multiplier,
accrued; value and profit in its own currency and in the portfolio's); a derivative also has its underlying's
price, strike, expiry and call or put. Futures, forwards, swaps, perpetuals and CFDs are valued at their profit.
Prices are set, not modelled: the models are snicholls-core's `finance/`. Codes (ISIN, ticker) are not in these
rows; a node's key is the instrument's number.

`make demo-portfolio-tree` builds a fund of 751 nodes in four currencies, prints it, moves a price and a rate,
reads it as a table, measures it, and checks every node against a plain recalculation after a storm of writers.

`make demo-telemetry-tree` is the same tree for something that is not finance: a launch vehicle's avionics, six
levels deep (vehicle, stage, subsystem, board, bus, device), with three kinds of device under one bus as three
kinds of node, not a variant. One walk prints it, a reading over its limit becomes an alarm at every level above,
an inhibit set at the vehicle reaches every pyro valve five levels down, and a clone answers a what-if. Its rows
hold text, which the tree takes as readily as rows copied byte for byte.

`make demo-disaster-response` is the tree at its deepest: a mass-casualty response under an incident command
system, twelve levels down (region, incident, section, branch, division, task force, unit, resource, system, link,
bay, device), with twelve kinds of device under one bay and 54 helicopters, ambulances, drones, robots, boats and
trucks. It shows what a command system needs of such a tree:

- **the picture at every level is one read** (5 nanoseconds for a branch), while six threads report about ten
  million times a second, each report carried up twelve levels;
- **an order given at any level reaches everything below it and nothing else:** radio silence in one division
  switches off its 30 transmitters and leaves the command post's uplink alone;
- **an interlock no order can lift:** a hoist is ready only when its own crew has authorised it. A withdrawal from
  above stops it; nothing from above can start it, because there is no such event for a level and it does not
  compile;
- **questions nobody wrote a rule for** (who is low on fuel, which patients are critical and aboard what), a
  **scenario on a clone** (the satellite link fails: what goes dark), and the tree **drawn as a console would**.

Its rows hold fixed-size text (core's `inplace_string`), so they are published in place and a report allocates
nothing.

### What it costs, and the two ways to run it

A tick on an option carried to the root (option, share, currency, portfolio), `make bench-tree`, in millions a
second on an 8-core x86-64 Mac, writers alone:

| threads | `concurrent_tree` | `concurrent_tree`, deferred | the same tree under one mutex |
|---|---|---|---|
| 1 | 6.0 | 17.7 | 36.4 |
| 2 | 5.9 | 23.0 | 11.6 |
| 4 | 5.0 | 25.7 | 4.6 |
| 8 | 7.1 | 35.6 | 3.3 |

and with one more thread reading shares continuously:

| threads | `concurrent_tree` | `concurrent_tree`, deferred | the same tree under one mutex |
|---|---|---|---|
| 1 | 5.2 | 17.1 | 8.3 |
| 4 | 5.0 | 25.4 | 3.3 |
| 8 | 6.6 | 34.1 | 2.8 |

The mutex column is the same portfolio written by hand: plain structs, one lock around the whole tree, the same
arithmetic. Alone on one thread nothing beats it, because an uncontended lock costs almost nothing. It is the
only cell in which it wins by much: a reader, or a second writer, and it falls to a quarter.

**As it comes (`deferred = false`).** Every change is carried to the root at once, so a read of any node is
current. Each level is a row publication of about 40 nanoseconds, which is what a `concurrent_table` row costs,
so four levels are about 170. Rules that name their sums (`sums()`) keep writers from queueing where they meet: a
thread that finds a currency or the root held adds its differences to what is waiting there, a few atomic
additions, and goes, and the holder puts the lot into the row at once.

**Deferred (`options{.deferred = true}`).** A change is put in its own row and added to what is waiting for its
parent, and goes no further. `tree.settle()` brings every level up to date, from the deepest; any thread calls
it, as often as it wants the parents current, alongside the writers. A node's own columns are always current; its
sums are as of the last settle. This is the mode for a feed that is written more often than its totals are read:
a display that redraws sixty times a second, a risk check, a snapshot. The benchmark settles sixty times a second
while it measures.

```cpp
portfolio_tree tree({.deferred = true});
// feed threads: tree.update(option, ...) at 17 million a second each
// the display: tree.settle(); then read(fund), read(aud), walk(...)
```

In both modes no writer and no reader ever waits, an exchange rate over a whole currency does not stop a quote,
and a clone is taken without anyone stopping.

## Hazard pointers (`concurrent/hazard_pointer.hpp`)

A lock-free structure can unlink a node while another thread is still reading it. Hazard pointers are how the reader says so: it publishes the node's address in a *hazard slot* before using it, and a node that has been unlinked is *retired*, to be reclaimed only once no slot holds it. Readers never block and never wait; memory waiting to be reclaimed is bounded.

**The C++26 interface, member for member.** Code written to `<hazard_pointer>` works by changing the namespace:

```cpp
struct config : snicholls::hazard_pointer_obj_base<config> { /* ... */ };
std::atomic<config*> current;

// a reader, on any thread
snicholls::hazard_pointer h = snicholls::make_hazard_pointer();
const config* c = h.protect(current);        // safe to read until h is reset or destroyed
use(*c);

// the writer
config* old = current.exchange(next);
old->retire();                               // deleted when no hazard pointer holds it
```

One test body is written to the standard alone; it runs against this library everywhere and against the standard library's own `<hazard_pointer>` wherever one exists.

**More than the standard has.** The standard gives one process-wide, type-erased domain. Here a domain is also a typed value you can own:

```cpp
struct node : snicholls::hazard_link<node> { std::atomic<node*> next; int value; };

struct my_structure {                        // no special members: it moves, and so does its domain
    std::atomic<node*> head{nullptr};
    snicholls::hazard_domain<node> domain;
};

auto& me = s.domain.local();                 // this thread's slots, by index: no acquisition at all
node* n = me.protect(0, s.head);
// ...
me.clear(0);
me.retire(unlinked);
```

| | What it is | Use it when |
|---|---|---|
| `hazard_domain<T, Slots, Reclaim, Reclamation>` | a **moveable value** that owns its engine. A move takes the engine with it (retired nodes, and handles made from it, stay valid) and leaves the source a fresh, working domain. Destroying it reclaims everything retired to it | the structure should own its reclamation: a member, the rule of zero, nothing outliving the object |
| `static_hazard_domain<T, Slots, Reclaim, Reclamation>` | the pinned form: one per node type for the life of the process. The standard's domain is one of these | there is nothing to hold or move, and nodes may outlive the structure they came from |
| `domain.local().protect(i, src)` | the calling thread's own block of `Slots` slots, by index | inside a structure that knows it needs slot 0 and slot 1 |
| `basic_hazard_pointer<Domain>` (`hazard_pointer` is this on the standard's domain) | a **moveable handle** that owns one slot outright. It can be made on one thread and moved to, used on and destroyed on another, and `protect` is the same single store wherever it runs. It is a `unique_ptr` inside, so a class holding one keeps the rule of zero | the protection must travel: across a scope, into a task, to another thread |
| `hazard_guard<Domain>` | the same, immovable | a scope |

**What a reader pays.** Publishing a slot has to be ordered before re-reading the source, which is a store-load barrier on every `protect`. Where the operating system can impose that barrier on every thread from outside (`membarrier` on Linux 4.14+, `FlushProcessWriteBuffers` on Windows), the reader does a plain store and the reclaimer pays instead, once per scan. macOS and the BSDs have no such call; there the reader's store is `seq_cst`. Which it is, is fixed when the library is compiled wherever the platform allows, so the reader's path has no test in it: asking at run time measured 2.8 ns a read against 0.8 ns. On x86 Linux a kernel or sandbox that refuses `membarrier` makes the reclaimer fall back to an `mprotect` call that interrupts every core (how Folly and the .NET runtime do it), and readers are unaffected; ARM64 Linux, where that method proves nothing, decides once at first use. `hazard_asymmetric()` reports the choice. Each thread's slots sit on their own cache lines and are found through `thread_local` storage, with a four-way cache so a thread working on several domains at once finds each without a search.

**Where reclamation runs is a choice,** and a contract in both of the library's forms: a concept (`concepts/hazard_reclamation.hpp`, a template argument, no virtual call) and a pure virtual interface (`interfaces/hazard_reclamation.hpp`, chosen at run time), with adapters both ways and one conformance kit (`check_hazard_reclamation`) for any implementation of either.

| Reclamation | What happens on retire | Use it when |
|---|---|---|
| `scan_on_retire` (default) | the retiring thread scans once `max(floor, 2 x slots)` of its nodes wait. The floor is 64, or 1,024 where each scan makes the process-wide barrier call, which interrupts every core | every thread can afford an occasional scan: the usual case |
| `scan_every<N>` | the retiring thread scans every `N` retires | few threads and large nodes: a tighter bound on memory |
| `hand_over_batches<N>` + `hazard_reclaimer` | the retiring thread hands over `N` nodes with one compare-and-swap; a dedicated thread scans | a worker's latency matters more than how soon memory returns |
| `any_hazard_reclamation` | whichever of the above it was given at run time, through one virtual call per retire | the choice comes from configuration |

A node's memory is reused, not returned to the allocator: `hazard_recycle` reclaims into a per-thread free list with a shared depot behind it (`node_cache`), so a producer and a consumer on different threads trade batches of 128 nodes under one lock acquisition, not single allocations. That alone doubled the queue's throughput and tripled the stack's.

### This or `std::hazard_pointer`?

The two share an interface, so the choice is not about how the code reads. It is about what C++26 left out. The standard specifies one process-wide domain, a handle and a base class, and says nothing about the rest:

| | `std::hazard_pointer` (C++26) | Here |
|---|---|---|
| **Availability** | needs C++26 and a standard library that has `<hazard_pointer>`, which few have yet: GCC 13, Clang 18 and Apple Clang, which this library is tested with, do not | C++17, on Linux, macOS, the BSDs and Windows, today |
| **Domains** | one, global and type-erased. Custom domains were left out of C++26 | that one, and typed domains you own as values, moveable or static |
| **When a retired object is deleted** | unspecified: on some thread, at some later time, possibly after the structure it belonged to is gone. There is no call to force it | destroying a `hazard_domain` reclaims everything retired to it; `collect()` scans now; a thread's exit hands its nodes on |
| **What a deleter may touch** | only things that live for the whole process, because of the row above | anything the structure owns: its allocator, its counters, its pool |
| **Where reclamation runs** | the implementation's choice, on whichever thread happens to retire | a contract you choose: the retiring thread, every `N` retires, or a dedicated thread |
| **What `protect` costs** | the implementation's choice, and not reported | a plain store where the operating system allows it, `seq_cst` elsewhere, and `hazard_asymmetric()` says which |
| **Getting a slot** | `make_hazard_pointer()` every time; its cost is unspecified | the same, or `local().protect(i, src)`: the thread's own slot by index, with nothing to acquire |
| **Retirement cost** | one domain shared by every type and every structure, so a scan for one structure has to consider every other's hazard pointers | a domain per structure or per node type: a scan looks only at its own slots and its own nodes |
| **Node memory** | `delete`, or the deleter you pass on every `retire` | `Reclaim` is a template argument; `hazard_recycle` reuses nodes across threads in batches |
| **How much can wait** | unspecified | bounded, and the bound is the reclamation policy's to set |

**Use this library when:**

- you are writing a lock-free structure, not just protecting one object. It needs slots by index, a domain of its own, and node reuse; the standard has none of the three.
- the structure's memory must be gone when the structure is: a test that counts live nodes, a plugin that unloads, a deleter that touches the structure's own state.
- a reader's cost has to be known and as low as the platform allows, or a worker thread must never pay for a scan.
- the toolchain is older than C++26, or its standard library has no `<hazard_pointer>` yet.

**Use the standard library's when:**

- it is available on every toolchain you build with, and you protect a few long-lived objects (a configuration, a routing table) whose deleters touch nothing that can go away.
- the code must share a domain with other code written to `std::`: an object derived from `std::hazard_pointer_obj_base` can only be retired to the standard's domain.
- you can take no dependency at all.

Because the interface is the same member for member, starting with one and moving to the other is a change of namespace. The standard-conformance test in this repository is one body written to compile against either, for that reason.

### `treiber_stack` and `michael_scott_queue`

Two unbounded lock-free structures built on the above, and the model for writing your own:

```cpp
snicholls::michael_scott_queue<job> jobs;           // unbounded MPMC FIFO
snicholls::treiber_stack<std::unique_ptr<buffer>> pool;   // unbounded MPMC LIFO: a free list

jobs.push(std::move(j));
if (auto next = jobs.try_pop()) run(*next);

// the domain and its reclamation are a template argument
snicholls::michael_scott_queue<job, snicholls::hazard_static<>> shared_domain;
snicholls::michael_scott_queue<job, snicholls::hazard_owned<snicholls::hand_over_batches<>>> quiet;
snicholls::hazard_reclaimer reclaimer(quiet.domain());    // its nodes are reclaimed on this thread
```

Both are moveable and declare no special members of their own; a move transfers the contents and leaves the source empty and usable. A popped element is destroyed by the pop itself; only its node waits for reclamation.

**Which queue?** [`mpmc_queue`](#throughput) (bounded, a ring, no allocation) is faster and is the right default. `michael_scott_queue` is for when no bound can be chosen, or when "full" must not be a state the producer has to handle.

### `harris_michael_list` and `lock_free_hash_map`

A lock-free ordered set and a lock-free hash map, both on the same traversal (Harris's marked links, in the form Michael gave them for hazard pointers):

```cpp
snicholls::lock_free_hash_map<user_id, session> sessions;      // starts at 16 buckets, doubles as it fills

sessions.emplace(id, id, now);                                 // false if the key is there; nothing is built
sessions.insert_or_assign(id, session(id, now));               // insert, or replace in one step
sessions.erase(id);
if (auto s = sessions.find(id)) use(*s);                       // a copy
sessions.visit(id, [](session& s) { s.requests.fetch_add(1); });   // in place, protected while the call runs
sessions.for_each([](const user_id& id, const session& s) { /* ... */ });

snicholls::harris_michael_list<price> asks;                    // sorted; Compare is a template argument
asks.insert(101.25);
asks.erase(101.25);
asks.for_each([](const price& p) { /* in price order */ });
```

**The hash map** is Shalev and Shavit's split-ordered list: every element lives in one lock-free list, sorted by its hash with the bits reversed. In that order a bucket's elements are contiguous, and stay contiguous when the bucket splits in two. So the table doubles without moving an element, without a lock and without stopping anybody: it only links one marker node per new bucket, the first time the bucket is used. Three things here differ from the paper:

- **The markers are the bucket array itself,** not nodes the array points to, so a lookup goes from the array straight to the elements: one cache miss fewer.
- **Nobody waits for a bucket to be set up.** If another thread is still linking a bucket's marker, the bucket is entered from the one it split off, by a slightly longer walk.
- **`insert_or_assign` replaces in one compare-and-swap.** The old element's link takes its removal mark and the new element's address together, so a reader finds the old value or the new one, never neither. The test replaces values 120,000 times under three readers that must never miss the key.

**The list** is the building block, and a structure in its own right for a short ordered collection: timers, price levels near the touch, subscribers by priority. Every operation walks from the head, so it costs O(n); past a few dozen elements use the hash map, or the skip list below when order matters.

What both promise, and what they do not:

| | |
|---|---|
| **Lock-free and linearizable** | `insert`, `emplace`, `insert_or_assign`, `erase`, `contains`, `find`, `visit`, from any number of threads |
| **A value is never changed in place** | replace it with `insert_or_assign`; or make the part that changes an atomic and reach it with `visit`, which allocates nothing |
| **`visit` and `for_each` protect what they show** | the element cannot be destroyed while your function runs, even if another thread erases it meanwhile |
| **`for_each` is a walk, not a snapshot** | an element present for the whole call is visited exactly once; one that comes or goes meanwhile may or may not be |
| **The map never shrinks** | erased elements are reclaimed; buckets are kept |
| **`size()` is one shared counter** | exact when nothing is changing; it is the one cache line every writer touches |
| **Rule of zero** | both are moveable and declare no copy, move or destructor; a move transfers the contents and leaves the source empty and usable |

**Which map?** For a map behind one lock that is rarely contended, `synchronized<std::unordered_map>` is simpler and faster on one thread. `boost::concurrent_flat_map` is faster on one or two threads (open addressing: one cache miss, not a chain of them) and locks a group of slots for each operation. Choose `lock_free_hash_map` when many threads read, when a thread must never wait for another (it may be descheduled, or killed, mid-operation), or when the table must grow under load without a pause.

### `lock_free_skip_list`

A lock-free ordered map: the hash map's interface, O(log n), plus the queries that need order.

```cpp
snicholls::lock_free_skip_list<deadline, timer> timers;       // Compare is a template argument

timers.emplace(when, callback);
timers.insert_or_assign(when, timer(callback));               // insert, or replace in one step
timers.erase(when);
timers.visit(when, [](timer& t) { /* ... */ });

timers.visit_first([](const deadline& d, const timer& t) { /* the earliest */ });
timers.visit_at_least(now, [](const deadline& d, const timer& t) { /* the first not before now */ });
timers.for_each([](const deadline& d, const timer& t) { /* in order */ });
timers.for_each_from(now, [&](const deadline& d, const timer& t) { return d < horizon; });   // false stops
```

A skip list is a sorted list with an index over it: every element is in level 0, and each level above holds about a quarter of the one below, so a search walks right and steps down. The published lock-free designs (Fraser; Herlihy and Shavit) assume a garbage collector. On hazard pointers two things have to be settled, and this is how:

- **Three hazard slots per thread, whatever the height.** The textbook search remembers a predecessor and a successor at every level, which would be 32 slots a thread here. This one holds two nodes at any moment, and an insert links its tower one level at a time, each with a search that stops at that level. Towers average four thirds of a level, so the extra searches are few.
- **A removed node is freed only when it is out of every level, by exactly one thread.** Its inserter may still be linking upper levels while its remover unlinks them. Each node records which of the two finishes last, with one compare-and-swap; that one sweeps the node out of every level and retires it. Other threads unlink marked nodes they meet but never retire one. A test has inserters, erasers and replacers fight over the same eight keys to exercise exactly this.

It promises what the list and the hash map promise (the table above), and `insert_or_assign` is the same single compare-and-swap. Two differences: it holds its keys in order, and its memory is one allocation per element with no table to grow.

**Which ordered map?** On one thread a `std::map` under a mutex is as fast, and simpler. Choose `lock_free_skip_list` when several threads use the map at once (a lock around `std::map` gets slower with every thread added), or when a thread must never wait for another. If order does not matter, `lock_free_hash_map` is five to ten times faster.

### Atomic smart pointers (`moveable/atomic_smart_ptr.hpp`)

`moveable_atomic<T>` wraps `std::atomic<T>`, which holds only trivially copyable types, so it cannot hold an owner. The standard does not fill the gap: `std::atomic<std::shared_ptr<T>>` is C++20, is missing from some standard libraries, and where it exists a load takes a lock or spins on a bit of the pointer; `std::atomic<std::unique_ptr<T>>` does not exist at all, because nothing a load returned could be safe once another thread stores. Hazard pointers are what makes both possible:

```cpp
snicholls::moveable_atomic_unique_ptr<config> current = snicholls::moveable_atomic_unique_ptr<config>::make(args);

auto c = current.load();                       // protected_ptr<config>: safe to use until c goes
use(c->limit);

current.store(std::make_unique<config>(next)); // the old one is destroyed when no reader holds it
current.update([](const config* old) {         // read, copy, replace; runs again if another writer got in first
    return std::make_unique<config>(*old, change);
});

snicholls::moveable_atomic_shared_ptr<config> shared(std::make_shared<config>(args));
std::shared_ptr<config> mine = shared.load();  // std::atomic<std::shared_ptr>'s interface, on C++17
auto view = shared.protect();                  // or look without taking a reference at all
```

| | `moveable_atomic_unique_ptr<T, D>` | `moveable_atomic_shared_ptr<T>` |
|---|---|---|
| **Standard equivalent** | none | C++20 `std::atomic<std::shared_ptr<T>>`, all of it: `load`, `store`, `exchange`, `compare_exchange_weak` and `_strong`, `wait`, `notify_one`, `notify_all`, conversion, assignment. The same test bodies run against both, except that `wait` and `notify` are not compared with libstdc++'s, which fails that test on two cores |
| **A reader gets** | `load()`: a `protected_ptr<T>`, which keeps that one object alive while it lives. It moves, to another thread too, and may outlive the atomic pointer | `load()`: a `shared_ptr` of its own. `protect()`: a `protected_ptr<T>`, with no reference count touched |
| **A reader costs** | one published hazard slot; nothing other threads read is written | `load()` writes the reference count, a line every reader shares. `protect()` costs what the unique pointer's `load()` does |
| **A writer** | `store`, `emplace`, `reset`, `compare_exchange(expected_view, desired)`, `update(f)` | `store`, `exchange`, `compare_exchange` |
| **Waiting for a change** | not provided | `wait(old)` blocks until the pointer is no longer `old`; `notify_one` and `notify_all` wake waiters. The pointer stays one word: waiters are kept in a table shared by all atomic smart pointers, and a notify with nobody waiting costs one load |
| **Move** | takes the pointer; the source is null, as a moved `unique_ptr` is | takes the pointer; the source is null |
| **Copy** | not copyable | shares the object, as copying a `shared_ptr` does |
| **Size** | one pointer | one pointer |

What to know before using them:

- **There is no `exchange` or `release` that returns a `unique_ptr`.** A reader may still be using the old object, so nobody can be handed sole ownership of it. That is the reason the standard has no atomic `unique_ptr`; here the old object goes to the hazard domain instead.
- **A replaced object is destroyed a little later, not at the store:** once no reader holds it, on a thread that stores. At most 16 wait per storing thread; the bound is the `Reclamation` template argument (`scan_every<1>` for the tightest), and `collect()` reclaims now. For the shared pointer the same applies to dropping the old reference; `exchange()` hands it back to you immediately if you need it dropped now.
- **`emplace()` and `make()` put the object beside the pointer's own record,** which saves a reader one cache miss over adopting a `unique_ptr`.
- **The deleter must be stateless,** as `std::default_delete` is.
- **Moves are unchecked,** as everywhere in this library: move or assign only when no other thread is storing to the target. Readers may hold `protected_ptr`s across a move.

**Which one?** `moveable_atomic_unique_ptr` when one place owns the object and everyone else only looks: a configuration, a routing table, a snapshot. `moveable_atomic_shared_ptr` when readers must keep the object beyond a scope, or when the code is already written to `std::atomic<std::shared_ptr>`; and then prefer `protect()` wherever the reader only looks.

### Hazard pointer throughput

`make bench-hazard`, on the 16-core Intel Xeon W this library is developed on, macOS, Apple Clang `-O3`, while the machine was busy with other work. Treat the numbers as relative and rerun on your own hardware.

Protected reads of one shared object while a writer replaces it 10,000 times a second, in millions of reads per second:

| readers | 1 | 2 | 4 | 8 |
|---|---:|---:|---:|---:|
| hazard slot by index (`local().protect`) | 143 | 281 | 559 | 1024 |
| `hazard_pointer` handle (the C++26 interface) | 140 | 273 | 571 | 1130 |
| `moveable_atomic_unique_ptr::load` | 79 | 159 | 302 | 601 |
| `moveable_atomic_shared_ptr::protect` (no reference taken) | 80 | 156 | 309 | 601 |
| `moveable_atomic_shared_ptr::load` (a `shared_ptr`) | 44 | 23 | 22 | 22 |
| `std::atomic_load` of a `shared_ptr` | 31 | 12 | 13 | 13 |
| `std::shared_mutex`, shared lock | 17 | 9 | 9 | 9 |

A protected read costs about 7 ns and scales linearly, because readers write only their own cache line. `shared_ptr` and `shared_mutex` get slower as readers are added, because every reader writes the same one. At eight readers that is a factor of 80 and more. The atomic smart pointers sit between: a `load` that returns a `protected_ptr` takes a slot and gives it back each time, about 13 ns, and scales the same way. `moveable_atomic_shared_ptr::load` hands out a real `shared_ptr`, so it shares the reference count as the standard's does; it is still about twice as fast, because it takes no lock.

The same benchmark on Linux (Ubuntu 24.04 in Docker on the same machine, GCC 13 `-O3`), where readers get the plain store, beside Folly's hazard pointers (`make bench-hazard-docker`):

| readers | 1 | 2 | 4 | 8 |
|---|---:|---:|---:|---:|
| hazard slot by index (`local().protect`) | 672 | 1315 | 2368 | 4228 |
| `hazard_pointer` handle (the C++26 interface) | 781 | 1473 | 2972 | 5057 |
| `folly::hazptr_holder` | 775 | 1574 | 2884 | 5258 |
| `moveable_atomic_shared_ptr::protect` | 89 | 178 | 319 | 597 |
| `moveable_atomic_shared_ptr::load` (a `shared_ptr`) | 40 | 21 | 19 | 18 |
| `std::atomic_load` of a `shared_ptr` | 20 | 8 | 10 | 9 |
| `std::shared_mutex`, shared lock | 45 | 15 | 12 | 11 |

With the plain store a protected read costs about 1.3 ns, five times less than with the `seq_cst` store macOS must use, and five billion reads a second across eight readers. That is level with Folly, which is the reference for this technique. It was not at first: this library used to ask at run time which barrier the process had, and the first comparison showed Folly three times faster (998 against 311 million a second). The question itself was the cost, so it is now settled at compile time.

The plain store moves the cost to the scan, which is why `scan_on_retire` scans sixteen times less often there: with a scan every 64 retires, the queue at 4 + 4 managed 0.37 million elements a second on Linux; every 1,024, it manages 3.6 million.

Two million elements through each structure, in millions per second:

| producers + consumers | 1 + 1 | 2 + 2 | 4 + 4 |
|---|---:|---:|---:|
| `michael_scott_queue` (its own domain) | 8.6 | 4.4 | 2.8 |
| `michael_scott_queue` (static domain) | 8.4 | 4.5 | 2.9 |
| `michael_scott_queue` (reclaimer thread) | 10.4 | 4.3 | 2.8 |
| `boost::lockfree::queue` | 3.4 | 2.4 | 2.3 |
| `mpmc_queue` (this library's bounded ring) | 78.5 | 8.7 | 4.7 |
| `moodycamel::ConcurrentQueue` | 14.1 | 9.5 | 8.6 |
| `std::mutex` + `std::deque` | 11.2 | 8.2 | 7.4 |
| `treiber_stack` (its own domain) | 5.9 | 3.3 | 3.4 |
| `treiber_stack` (static domain) | 6.9 | 3.6 | 3.2 |
| `boost::lockfree::stack` | 4.9 | 2.9 | 2.5 |
| `std::mutex` + `std::vector` | 10.7 | 8.4 | 7.6 |

What these say, plainly:

- Against the same algorithms in Boost.Lockfree, the queue is 1.2 to 2.5 times faster and the stack 1.1 to 1.4 times.
- A queue with one head and one tail is one contended cache line at each end, whoever implements it, so throughput falls as threads are added. moodycamel's queue is faster because it is a different design (a sub-queue per producer, and no ordering between producers).
- A mutex around a `std::deque` moves more elements per second than either lock-free queue at these thread counts. What the lock-free structures buy is not throughput: no thread ever waits for another, so a thread that is descheduled, or killed, while inside an operation cannot stall the rest. Choose them for that, and for readers, where the gap is two orders of magnitude.

A map of 100,000 keys, in millions of operations per second. Lookups are of keys that are present; the rest are inserts and erases of 100,000 other keys:

| 100% lookups, threads | 1 | 2 | 4 | 8 |
|---|---:|---:|---:|---:|
| `lock_free_hash_map` | 15.6 | 33.1 | 81.0 | 196.3 |
| `boost::concurrent_flat_map` | 35.7 | 33.5 | 55.8 | 108.9 |
| `std::shared_mutex` + `std::unordered_map` | 12.2 | 1.9 | 2.2 | 2.5 |
| `std::mutex` + `std::unordered_map` | 21.1 | 3.8 | 4.4 | 4.7 |
| `lock_free_skip_list` (ordered) | 2.9 | 6.4 | 13.9 | 26.9 |
| `std::shared_mutex` + `std::map` (ordered) | 3.0 | 1.2 | 1.2 | 1.2 |
| `std::mutex` + `std::map` (ordered) | 3.5 | 0.8 | 0.8 | 0.8 |

| 90% lookups, threads | 1 | 2 | 4 | 8 |
|---|---:|---:|---:|---:|
| `lock_free_hash_map` | 11.4 | 35.4 | 77.6 | 156.5 |
| `boost::concurrent_flat_map` | 30.1 | 32.2 | 51.8 | 85.4 |
| `std::shared_mutex` + `std::unordered_map` | 9.7 | 1.1 | 0.6 | 0.4 |
| `std::mutex` + `std::unordered_map` | 16.5 | 3.5 | 3.0 | 3.2 |
| `lock_free_skip_list` (ordered) | 2.5 | 5.0 | 10.5 | 19.0 |
| `std::shared_mutex` + `std::map` (ordered) | 2.9 | 0.7 | 0.5 | 0.3 |
| `std::mutex` + `std::map` (ordered) | 3.3 | 0.8 | 0.6 | 0.5 |

| 50% lookups, threads | 1 | 2 | 4 | 8 |
|---|---:|---:|---:|---:|
| `lock_free_hash_map` | 7.9 | 17.4 | 32.3 | 34.1 |
| `boost::concurrent_flat_map` | 26.1 | 23.6 | 29.4 | 30.4 |
| `std::shared_mutex` + `std::unordered_map` | 6.5 | 0.9 | 0.4 | 0.3 |
| `std::mutex` + `std::unordered_map` | 10.1 | 2.5 | 1.9 | 2.0 |
| `lock_free_skip_list` (ordered) | 1.9 | 3.8 | 7.4 | 14.4 |
| `std::shared_mutex` + `std::map` (ordered) | 2.2 | 0.4 | 0.3 | 0.2 |
| `std::mutex` + `std::map` (ordered) | 2.4 | 0.7 | 0.5 | 0.4 |

The map tables were measured when the machine was quieter than for the tables above, so compare rows within a table, not across them.

- **One thread:** Boost's flat map is two to three times faster than the hash map. A lookup there is one cache miss; here it is the bucket and then each node of a short chain, and each node costs a published hazard slot. That is the price of a node-based lock-free map.
- **Many threads:** this map roughly doubles with each doubling of threads until writes dominate, is ahead of Boost from four threads, and at eight is tens to hundreds of times a locked `std::unordered_map`. A `shared_mutex` gets slower as readers are added, and collapses with one writer in ten.
- **The skip list** matches a locked `std::map` on one thread (both chase about seventeen pointers through a map this size) and, unlike it, scales: at eight threads it is 20 to 70 times faster.
### Against Folly and libcds

`make bench-hazard-docker` runs the same benchmark on Linux beside Folly and libcds, in an image derived from tooling's Ubuntu 24.04 image (`docker/hazard-bench/Dockerfile`; Folly `v2024.05.06.00`, libcds 2.3.3, Boost 1.83, GCC 13). libcds is the closest comparison: the same algorithms, on its own hazard pointers. The numbers are from Docker on the development machine, a virtual machine on a shared host, so they are lower than the macOS tables above and vary from run to run by tens of per cent; compare rows within a table.

Queue and stack, millions of elements per second:

| producers + consumers | 1 + 1 | 2 + 2 | 4 + 4 |
|---|---:|---:|---:|
| `michael_scott_queue` | 9.6 | 5.6 | 3.6 |
| `cds::container::MSQueue` | 4.6 | 3.8 | 2.7 |
| `boost::lockfree::queue` | 3.6 | 2.5 | 2.3 |
| `folly::UMPMCQueue` | 39.7 | 22.2 | 13.7 |
| `moodycamel::ConcurrentQueue` | 13.4 | 9.0 | 7.6 |
| `treiber_stack` | 6.0 | 4.1 | 3.8 |
| `cds::container::TreiberStack` | 5.4 | 3.1 | 2.1 |
| `boost::lockfree::stack` | 5.0 | 3.5 | 3.0 |

Maps, 100,000 keys, millions of operations per second at 1 and 8 threads:

| | 100% lookups: 1 | 8 | 90% lookups: 1 | 8 | 50% lookups: 1 | 8 |
|---|---:|---:|---:|---:|---:|---:|
| `lock_free_hash_map` | 3.0 | 51.7 | 3.2 | 32.0 | 3.1 | 19.2 |
| `folly::ConcurrentHashMap` | 4.2 | 48.6 | 4.7 | 32.8 | 4.0 | 11.5 |
| `cds::container::SplitListMap` | 2.6 | 29.8 | 2.8 | 21.8 | 2.3 | 15.7 |
| `boost::concurrent_flat_map` | 13.5 | 54.8 | 13.7 | 58.5 | 13.9 | 29.1 |
| `lock_free_skip_list` | 0.8 | 9.3 | 0.9 | 7.7 | 1.0 | 5.7 |
| `folly::ConcurrentSkipList` (a set) | 1.2 | 4.8 | 1.0 | 4.6 | 1.0 | 4.0 |
| `cds::container::SkipListMap` | 0.6 | 5.5 | 0.6 | 5.4 | 0.6 | 3.8 |

What these say:

- **Against libcds,** the same algorithms: ahead in every row, from a little (the stack on one pair of threads) to twice (the queue on one pair); the maps are 1.2 to 1.7 times ahead at eight threads.
- **Against Folly:** level on hazard pointer reads; level or ahead on the hash map; ahead on the skip list at eight threads, level or behind on one. Folly's queue is three to four times faster than any linked-node queue here, because it is a different design: elements live in segments of 256, so most operations touch no shared pointer. If an unbounded queue's throughput is what matters, use that design, or the bounded `mpmc_queue` here, which is faster still on one pair of threads (67.8 million).
- **`boost::concurrent_flat_map` remains the fastest map on one thread,** here by four times, and on Linux it stays ahead at eight threads when there are writes. With half the operations writing, the barrier call at each scan costs this library throughput; `hand_over_batches` with a reclaimer thread is the reclamation to choose there.
- **Not measured:** Folly's skip list is a set and takes an accessor per operation, which is how a call site that owns no thread would use it; held across operations it would do better.

### How it is tested

81 tests in the main suite, so every CI job runs them, MSVC's and the ThreadSanitizer and ASan jobs included:

- **Every node accounted for:** a protected node survives a scan and an unprotected one does not; a thread's exit, a domain's destruction and a move each leave nothing lost and nothing leaked; a `Reclaim` may itself retire.
- **Handles:** moved, swapped, handed to another thread and destroyed there, more of them at once than a block holds, and one destroyed late in its thread's exit.
- **Under contention:** readers by index and by handle against two writers; four producers and four consumers with every element seen exactly once and, for the queue, each producer's elements in order.
- **The list and the map:** for every key, successful inserts minus successful erases across six threads equals what is left; a key that is never removed is never missed while its neighbours churn, while three writers make the table double, and while its value is replaced 120,000 times; 300 keys sharing one hash, and sharing sixteen.
- **The skip list:** everything the map is put through, and: 20,000 scattered keys come back in order; the first, at-least and range queries; lasting keys never missed by a lookup or a walk while their neighbours churn; six threads inserting, erasing and replacing the same eight keys, so that a node's inserter and its remover meet while its tower is still going up.
- **The atomic smart pointers:** every object destroyed exactly once and never while a `protected_ptr` holds it, across a store, a move, another thread and the end of the pointer itself; `std::atomic<std::shared_ptr>`'s contract as one test body, run against the standard's too where there is one; reference counts after every operation; four threads incrementing through `update` and through `compare_exchange` with nothing lost.
- **Linearizability:** 400 recorded histories of three threads per structure, each checked exhaustively against a sequential model (after Wing and Gong): a stack, a queue, and a map for the list, the hash map (once more with every key given the same hash) and the skip list. The checker has its own tests, which confirm it refuses histories a stack, a queue or a map could not have produced.
- **Sanitizers:** clean under ThreadSanitizer and under ASan with UBSan on Linux, GCC 13 and Clang 18, five runs each, with the asymmetric barrier active in the ASan and plain builds.

## Memory-mapped storage (`mmap/`)

Containers that live in a file or in reserved address space instead of on the heap. They can be far larger than RAM,
survive the process, and reopen with their contents. The types are in `TSMoveables/mmap/` (C++20, POSIX: macOS and
Linux). The platform-free parts are in snicholls-core: the file header, the index-addressed pool, `offset_ptr`, and
`object_pool` on any `std::pmr::memory_resource`.

```cpp
struct tick { std::int64_t time; double price; std::int32_t size, venue; };   // trivially copyable
constexpr std::uint64_t tag = snicholls::fnv1a_64("tick v1");                 // names the type and its schema

auto v = snicholls::mapped_vector<tick>::create("ticks.bin", {.type_tag = tag});
for (const tick& t : feed)
    if (auto r = v->push_back(t); r.is_err()) return r.err();   // a full disk is ENOSPC here, never a crash
v->flush();                                                     // durable: the elements, then the size

// Later, in another run or another process:
auto again = snicholls::mapped_vector<tick>::open("ticks.bin", {.type_tag = tag});
// again->size() is the size at the last flush. A torn, foreign or mistyped file is refused with a reason.
```

### What memory mapping buys you

- **Bigger than the heap, and bigger than RAM.** The data is in the page cache, not in your process's private memory.
  The kernel keeps the hot pages resident and drops cold ones when memory is short. Nothing is swapped, because the
  file *is* the backing store. A 500 GB tick history is one `mapped_vector`.
- **No load and no save.** Reopening is an `mmap` and a 64-byte header check, whatever the size: there is no parse
  and no deserialisation, and nothing is read until it is touched. Shutting down is a `flush()`.
- **Survives a process crash for free.** Every store goes straight into the page cache, so a process killed with
  SIGKILL loses nothing it wrote. The tests kill a child after a flush and 200,000 further unflushed pushes; the
  parent reopens with every flushed element intact. `flush()` adds durability against power loss.
- **Growth without copying.** A large range of address space is reserved once, costing page tables at most, and the
  file grows inside it. `data()` does not move and nothing is copied when the vector doubles, where a `std::vector`
  of 100 GB would copy 100 GB. (macOS has no `mremap`, so this reservation is the portable way to grow in place.)
- **Shared between processes.** A second process can map the same file and see elements as they are written:
  one writer, many readers, no sockets, no copies.
- **Refuses what it does not understand.** Each file starts with core's checksummed header: magic, format version,
  element size and alignment, your type tag, count and capacity. Opening a file of another type, an older schema,
  a truncated file or a torn header returns `mapped_errc::type_mismatch`, `element_mismatch`, `file_too_small` or
  `bad_checksum` instead of reading garbage.
- **A full disk is an error, not a crash.** Growing a file with `ftruncate` alone leaves a hole. The first store into
  a hole on a full disk cannot allocate a block, and the kernel's only answer is SIGBUS, far from the cause. `grow()`
  allocates the blocks first (`posix_fallocate` on Linux, `F_PREALLOCATE` on macOS), so a full disk is ENOSPC from
  `push_back`, and every element already accepted stays valid. This is tested on a 1 MB tmpfs.

### What it costs

Measured on 5 million 24-byte elements, best of 5, against `std::vector`, with checksums checked for fairness
(`make bench-mmap`):

| | macOS (Xeon W-3245) | Linux (Docker) |
|---|---:|---:|
| `push_back`, growing from empty | 14.9 vs 10.1 ns | 19.3 vs 15.2 ns |
| `push_back` into reserved capacity | 14.5 vs 4.3 ns | 18.9 vs 5.0 ns |
| random read of resident data | 9.7 vs 9.9 ns | 14.0 vs 10.7 ns |
| `flush()` of 120 MB | 59 ms | 101 ms |

Reads of resident pages cost what heap reads cost. On Linux they are 1.3× slower, because file pages do not get the
transparent huge pages that anonymous memory does. Writes pay for the first touch of each new file page: a page
fault, about 2 µs per 4 KiB page, which a `madvise(WILLNEED)` up front mostly removes. Durability costs a `flush()`.
If none of the benefits above matter, `std::vector` is faster to write.

### When to use which

| You need | Use | Why |
|---|---|---|
| An ordinary growable array that fits in RAM and dies with the process | `std::vector` | fastest writes; nothing to manage |
| An array that persists, reopens, or outgrows RAM (histories, journals, feature tables, embeddings) | `mapped_vector<T>` | the size lives in the file's header; growth never copies; crash-safe at `flush()` |
| Records created and deleted in any order that must persist and be reopened (orders, nodes, sessions) | `mapped_pool<T>` | core's `index_pool` in a file. Records are named by 32-bit index, not pointer, so the file reopens at any address with its free list, and links stored as indices stay valid |
| Many objects of one type, in-process, with stable addresses and no per-object `new` | core's `object_pool<T>` | the pointer-addressed pool, 18× faster than `new`/`delete` in core's benchmark |
| Those objects, or any `std::pmr` container, outside the heap | `object_pool<T>` or `std::pmr::vector` on a `mapped_memory_resource` | an anonymous region for scratch larger than the heap; a file region to spill to disk. The memory is persistent, the pointers are not |
| A huge scratch space that grows without moving and is never persisted | `mapped_region::anonymous(1 << 40)` | reserve a terabyte of address space, use what you touch |
| Raw control: your own layout in a file | `mapped_region` | `open`, `grow`, `flush`, `advise(sequential / random / willneed)`; `grow_or_move` when the reservation is outgrown |
| Read a file you may not write (a read-only cache, another user's file) without copying it | `mapped_region::open_read_only` | `O_RDONLY`, `PROT_READ`, `MAP_SHARED`: needs read permission only; `grow` answers `mapped_errc::read_only` |
| Links inside a region that moves as a whole | core's `offset_ptr<T>` | stores the distance, so the links survive a remap; about 0.8 ns per hop over a raw pointer |

### Allocating in a mapping

`mapped_memory_resource` is a `std::pmr::memory_resource` over a `mapped_region`, so any pmr container, and core's
`object_pool`, can put its memory in a mapping instead of on the heap:

```cpp
auto region = *snicholls::mapped_region::anonymous(std::size_t{1} << 40);   // a terabyte of address space
snicholls::mapped_memory_resource mem(region);
snicholls::containers::object_pool<order> pool(&mem);   // its chunks are in the mapping
std::pmr::vector<double> prices(&mem);                  // and so are these elements
```

- **It is a bump allocator.** `allocate()` aligns a cursor and moves it forward, a few instructions. `deallocate()`
  does nothing: memory comes back only on `reset()` or when the resource is destroyed, as with
  `std::pmr::monotonic_buffer_resource`.
- **That suits callers that take memory and keep it.** `object_pool` takes a chunk at a time and recycles objects
  inside its chunks, and a container that only grows wastes at most what its last reallocations left behind. A
  container that reallocates often should allocate through `std::pmr::unsynchronized_pool_resource pooled(&mem);`,
  which frees and reuses, and takes fresh memory from the mapping only when it needs more.
- **The region grows in place and never moves**, by at least `grow_step` (1 MiB by default) at a time. Allocation
  fails once the reservation is used up, so reserve generously. `used()` and `available()` say how far it has got.
- **It is not thread-safe.** For several threads, allocate through a `std::pmr::synchronized_pool_resource` on top
  of it.
- **A file-backed region persists the bytes, not the pointers.** A structure that must be reopened stores indices
  (`mapped_pool`) or `offset_ptr`s.

**Rules of thumb.**
- Elements must be trivially copyable: they are stored byte for byte in this machine's layout, which the header's
  element shape and your type tag guard.
- Reserve generously. 64 GiB of address space is the default and costs nothing; growth inside it never moves
  `data()`. Past it, `mapped_vector` moves the mapping to a larger reservation, as `std::vector` reallocates, unless
  `allow_move = false` makes the reservation a hard limit.
- Call `flush()` at the points that must survive a power cut. Between flushes, a process crash loses nothing, and an
  OS crash loses at most what was written since the last flush. The header never counts an element that is not
  durable.
- One writer per file. Readers in other processes see elements as they are written, and the size as of the last
  flush.
- Every error is a `result<..., std::error_code>`, either errno or `mapped_errc`, and nothing throws on the hot
  path. `mapped_memory_resource` is the exception: the `memory_resource` interface can only fail with
  `std::bad_alloc`, and `last_error()` keeps the reason.
- Not for Windows yet, and not for a type with pointers, virtual functions or owned resources.

**In practice:** [persistent_index_demo](demos/text_index/persistent_index_demo.cpp) (`make demo-text-index`) puts a
full-text suffix-array index in three `mapped_vector`s. The build is parallel and checkpointed after every round, so it
resumes after a kill. It happens once; every later run reopens the index in 0.3 ms and searches it in microseconds.
A reader that never grows its files can pass `.reserve = 0` to reserve only each file's size: on macOS, reserving
and releasing 64 GiB of address space costs about 0.25 ms a file.

**On real DNA:** `make demo-genome` downloads human chromosome 21 (UCSC hg38, 12 MB compressed, checked against its
SHA-256, kept in `~/.cache/snicholls/genomes`) and indexes its 46.7 million bases with the same demo. It reports what
it read: 14.2% N, 44.4% soft-masked repeats, GC 40.9%, and CpG at 0.28 of what the base composition predicts. Then it
searches both strands for a restriction site, a TATA box, the telomere repeat, the start of an Alu element, a CpG run
and a nonsense sequence. Each count is checked against a scan of the whole chromosome: about 10 µs from the index,
against 100 to 270 ms for the scan, with positions 1-based as genome browsers show them. On the development machine
the build took 79 s and the index is 241 MB; reopening it takes 1.4 s. Pass `--fasta F` to index any other FASTA
file.

**How fast the build is:** `make bench-suffix-array` builds suffix arrays of DNA, English text, random bytes and
repetitive text with the demo's builder, beside [libsais](https://github.com/IlyaGrebnov/libsais) and
[divsufsort](https://github.com/y-256/libdivsufsort) (benchmark-only submodules), and checks every result against
libsais. `SA_OPENMP=1` adds libsais's OpenMP build; `--size=MB` and `--pages` (4 KB against 2 MB pages) are its
options. At 256 MB, single-threaded libsais builds 13 to 21 MB/s on the development machine, divsufsort a quarter to a
half of that, and the demo's prefix-doubling builder a tenth to a sixth. Faster construction (SA-IS, with LCP) is
coming in snicholls-core.

`make test-mmap` runs the tests. Set `TSM_MMAP_SMALL_FS=/some/small/fs` to include the full-disk test. The
`mmap/` headers need snicholls-core 0.8.0 or later.

## Reading and replacing files (`fs/`)

Whole-file reads, and a replace that no reader and no crash can catch halfway (`TSMoveables/fs/file.hpp`, C++20 and
POSIX, opt-in like `mmap/`):

```cpp
#include "fs/file.hpp"

auto text = snicholls::read_file("book.csv");           // result<std::string, std::error_code>
if (text.is_err() && text.unwrap_err_unchecked() == std::errc::no_such_file_or_directory) { /* first run */ }

auto bytes = snicholls::read_file_bytes("key.bin");      // result<std::vector<std::uint8_t>, std::error_code>

if (auto w = snicholls::write_file_atomically("book.csv", updated); w.is_err())
    log(w.unwrap_err_unchecked().message());             // the old book.csv is untouched

auto out = snicholls::atomic_file_writer::create("model.bin");   // the same replace, streamed
if (out.is_err()) return out.unwrap_err_unchecked();
out->reserve(total_bytes);                               // optional: a full disk fails here, not halfway
for (auto chunk : chunks) out->append(chunk);            // spans of bytes, any number, any size
out->commit();                                           // sync, rename, sync the directory
```

- **`read_file` tells a missing file from an empty one.** Every failure is a `std::error_code` you can compare:
  `no_such_file_or_directory`, `is_a_directory`, `permission_denied`. It opens once, sizes from `fstat`, reads to end
  of file (so `/proc` files and FIFOs come back whole), and retries `EINTR`.
- **`write_file_atomically` is all or nothing.** It writes a temporary beside the file and renames it over the old
  one, so a reader opens the whole old file or the whole new one, and concurrent writers leave one writer's complete
  contents. The tests race 4 writers against 3 readers and kill a writer mid-replace 20 times; no read ever sees a
  mixture.
- **Durable by default.** The temporary is synced before the rename and the directory after it (`F_FULLFSYNC` on
  macOS), so after a power cut the file holds the old contents or the new, never an empty file under the new name.
  `{.durable = false}` skips both syncs, for files that are cheap to lose.
- **The mode carries over.** The new file takes `.mode` if given, else the replaced file's mode, else 0666 less the
  umask. `{.create_directories = true}` makes missing parents. A symbolic link at `path` is itself replaced, not its
  target.
- **`atomic_file_writer` streams it.** For contents too large to build in memory (a 10 GB checkpoint): `create()`
  makes the temporary by the same rules, `append()` takes byte spans (small ones gathered into 64 KiB writes),
  `reserve(n)` preallocates, and `commit()` syncs, renames and syncs the directory. Destroyed or `abandon()`ed before
  `commit()`, it removes its temporary and the target is untouched. The first error removes the temporary at once
  and is returned by every later call. `write_file_atomically` is `create`, one `append`, `commit`.
- `full_sync(fd)` (`fs/sync.hpp`) is the one place the library pushes data through the drive's cache; `mapped_region`
  uses it too.

`make test-fs` runs the tests.

## Secure random bytes (`random/os_random_source.hpp`)

The kernel's cryptographically secure random bytes, as snicholls-core's `random_source` (C++17, every platform):

```cpp
snicholls::os_random_source rng;
std::array<std::byte, 32> key;
if (const std::errc e = rng.fill(key.data(), key.size()); snicholls::random_failed(e))
    return e;                                     // the buffer must not be used
```

- **The kernel is the generator:** `getrandom` on Linux, `getentropy` on macOS and the BSDs, and `BCryptGenRandom`
  on Windows. Nothing is buffered in the process, so a forked child never repeats its parent's bytes, and one
  source can be shared across any number of threads.
- **It fails closed.** When the kernel cannot answer, `fill` returns an error. There is no fallback to a weaker
  generator, to an unseeded pool or to the clock.
- **It meets core's contract** (`fill(std::byte*, std::size_t) noexcept -> std::errc`). Anything written
  against that contract takes it: core's UUID generator, key generation, a `random_source_adapter` for code that
  holds a `random_source_interface`. Core's conformance kit grades it in all three forms.

`make demo-random` draws a key and UUID v4s through core's generator. `make bench-random` compares it with
OpenSSL's `RAND_bytes` and libc's `arc4random_buf`. On macOS x86-64 (Release, 2026-12-06, a loaded machine) it
takes about 1.8 µs for 16 or 32 bytes, against 0.5 µs (OpenSSL) and 0.26 µs (`arc4random_buf`). For 64 KiB it
takes 0.48 ms, against 17 µs (OpenSSL), because `getentropy` allows 256 bytes per call. That is the cost of a
system call per fill, the price of having no buffer. Keys and identifiers, the sizes it exists for, are a few
microseconds.

## Process-wide initialisers (`global<T>`)

An SDK's `InitAPI`, `curl_global_init`, OpenSSL, a connection pool: things that must start once per process, from
whichever thread needs them first, and stop in a known order before static destruction
(`TSMoveables/process/global.hpp`, C++17, in the single header):

```cpp
struct aws_sdk {
    static constexpr std::string_view name = "aws_sdk";
    aws_sdk()  { Aws::InitAPI(options); }       // may throw: the next get() retries
    ~aws_sdk() { Aws::ShutdownAPI(options); }
    Aws::SDKOptions options;
};

int main() {
    snicholls::global_scope globals;              // shutdown_globals() when main returns
    snicholls::global<aws_sdk>::get();            // any thread, any number of times: constructed once
}
```

- **Once, from any thread.** After the first call `get()` is one acquire load; racing first callers wait for one
  constructor. A constructor that throws leaves nothing behind, and the next `get()` tries again.
- **Dependencies in order.** A constructor that calls `global<dep>::get()` makes `dep` complete first, so it shuts
  down last. A cycle on one thread throws `global_init_error` instead of deadlocking.
- **Explicit shutdown.** `shutdown_globals()` (or a `global_scope`) destroys every global in reverse order of
  completion and returns their names. Nothing runs from a static destructor, so the order of static destruction
  across files never matters. After shutdown, `get()` throws unless the type says `reinitialisable = true`.
- `active_globals()` lists what is running; `set_global_observer(fn)` reports each start and stop, for a logger.

## Process lifecycle (`process/`)

Everything a long-running service does around its real work: start only when it is safe to, read its
configuration, report its health, and stop cleanly when told to (`TSMoveables/process/`, C++20 and POSIX, opt-in):

```cpp
#include "process/config.hpp"
#include "process/environment.hpp"
#include "process/health.hpp"
#include "process/http_health.hpp"
#include "process/signals.hpp"

int main() {
    auto cfg = snicholls::load_config({.defaults = {{"PORT", "8080"}}, .env_files = {".env"}});
    cfg.require({"DATABASE_URL"});                              // every missing key named at once
    auto env = snicholls::environment_or(cfg, snicholls::run_environment::staging);
    if (env.is_err()) return snicholls::to_int(snicholls::exit_code::config);

    auto gate = std::make_shared<snicholls::boot_gate>();
    gate->add("clock", snicholls::check_severity::hard, snicholls::clock_check());
    gate->add("database", snicholls::check_severity::hard, [&] { return ping(cfg); });
    if (auto r = gate->enforce(*env); r.is_err()) {             // hard failure in staging or production
        std::cerr << r.unwrap_err_unchecked().failures() << "\n";
        return snicholls::to_int(snicholls::exit_code::unavailable);
    }

    snicholls::http::server srv;
    auto health = std::make_shared<snicholls::health_registry>();
    snicholls::serve_health(srv, health);                         // /healthz and /readyz
    snicholls::boot_monitor monitor(srv.loop(), gate, std::chrono::seconds{30}, on_change, health);
    snicholls::signal_watcher stop(srv.loop(), [&](int) { srv.stop(); });   // SIGTERM as a loop task
    srv.listen("0.0.0.0", cfg.get<std::uint16_t>("PORT"));
    srv.run();
}
```

| Header | What it gives you |
|---|---|
| `signals.hpp` | `signal_watcher`: signals as ordinary calls, on a thread of its own or as tasks on an event loop (the self-pipe trick, so the callback may lock and allocate). A second SIGINT or SIGTERM exits at once; previous handlers come back when it is destroyed. `install_crash_handlers()` reports fatal signals from an alternate stack and re-raises; `scoped_ignore_sigpipe` |
| `exit_code.hpp` | sysexits-style exit statuses (64 usage, 70 software, 75 restart me, 78 bad config, 124 shutdown timeout, 128+n for a signal), so a supervisor can tell "restart" from "fix the config first" |
| `dotenv.hpp` | `.env` files as people write them: `export`, both quote styles, multi-line values, `${NAME}`, `${NAME:-default}`, `${NAME:?message}`; errors give `file:line` and never quote a value |
| `config.hpp` | defaults < `.env` files < environment < command line, each value knowing its source; strict typed `get` (numbers, bools, durations like `250ms`, lists, maps, core's `secret<T>`), `try_get` returning a result, `require` naming every missing key, `describe()` with secrets masked |
| `environment.hpp` | local, staging or production from `ENVIRONMENT`, read through the config so a `.env` value counts; an unknown value is an error, never a guess |
| `health.hpp` | a health registry (live, ready, JSON), systemd notify without libsystemd, an atomically written health file, and the boot gate: hard and soft checks, `enforce` that returns an error in staging and production (the library never exits the process), `clock_check`, and `boot_monitor` re-running the gate on an event-loop timer and reporting regressions and recoveries |
| `http_health.hpp` | `/healthz` and `/readyz` on `http::server`, 200 or 503, holding the registry by `shared_ptr` |

Most of it is ported from an earlier application framework, moved here because the operating-system layer is this
library's job; the boot gate is new. `make test-process` runs the 60 tests, death tests included.

## HTTP client (`http/client.hpp`)

The other direction: requests out, on the same event loop as everything else (C++20, opt-in):

```cpp
snicholls::event_loop loop;
snicholls::http::client http(loop);
http.post("http://hooks.internal/notify", R"({"order":42})", "application/json",
          [](snicholls::http::client_result r) {
              if (r.is_err()) log(r.unwrap_err_unchecked().what());   // timed_out, connect_failed, ...
              else if (r->status >= 300) log("rejected: " + std::to_string(r->status));
          });

auto r = snicholls::http::fetch({.url = "http://127.0.0.1:8080/health"});   // one blocking call, its own loop
```

- **Keep-alive by default**, a pool per `scheme://host:port`: five sequential requests to one service use one
  connection. At most `max_connections_per_host` (4) are open per destination; the rest queue in order.
- **A dead pooled connection is not your problem.** A server may close an idle keep-alive connection, and that only
  shows when the next request goes out. A GET, HEAD, PUT, DELETE or OPTIONS that received no byte back is retried
  once on a fresh connection; a POST never is, because it may already have taken effect.
- **The server's parser, pointed the other way.** Responses go through the same strict code as requests
  (`response_parser` is `basic_parser<response>`): Content-Length, chunked with trailers kept in
  `response::trailers`, bodies that run to the close, no body for HEAD, 1xx, 204 and 304, interim 1xx skipped.
  Conflicting lengths are a `protocol_error`, never a guess.
- **Every failure is a value.** `client_result` is `result<response, client_error>`; an HTTP 404 is a response, and
  a refused connection, a timeout, a malformed response, a body over the limit or a header that would inject a line
  are errors with a code. Requests may be made from any thread; the callback runs on the loop's.
- `https://` uses the same `transport_factory` as `websocket_client`; without one it is an error, never plain text.

### HTTP/2

The same client speaks HTTP/2 when the server agrees, with no change to how requests are made:

```cpp
snicholls::http::openssl_client_config tls_cfg;
tls_cfg.alpn = {"h2", "http/1.1"};                        // offer h2; the server chooses
auto tls = std::make_shared<snicholls::http::openssl_client_context>(tls_cfg);

snicholls::http::client_config cfg;
cfg.transport_factory = [tls](const std::string& host) {
    return std::unique_ptr<snicholls::http::transport_delegate>(tls->connect(host).release());
};
cfg.http2_prior_knowledge = true;                         // and h2c to plaintext http:// destinations
snicholls::http::client http(loop, cfg);
```

- **Over TLS, ALPN decides.** Offer `h2` on the TLS context and a server that picks it gets HTTP/2; one that picks
  `http/1.1` gets the HTTP/1.1 client above. Plaintext has nothing to negotiate, so h2c is spoken only when
  `http2_prior_knowledge` says so.
- **One connection per destination, multiplexed.** Every request to that destination becomes a stream on the
  same connection, up to the server's `SETTINGS_MAX_CONCURRENT_STREAMS`, and completes in whatever order the
  server answers. On first contact over TLS, further requests wait for the first handshake rather than each
  opening a connection that would turn out to be one more h2 session. If it settles on HTTP/1.1 they fan out
  as before.
- **Trailers**, where gRPC puts its status, land in `response::trailers`, as they do for a chunked HTTP/1.1 body.
- **Failures stay as narrow as the protocol allows.** A timeout cancels its own stream (`RST_STREAM CANCEL`) and
  leaves the connection alone. A stream the server reset fails as `stream_reset`, and a malformed head resets
  only its own stream. A stream the server never processed (`REFUSED_STREAM`, or above a `GOAWAY`'s last stream)
  is retried, even a POST, because RFC 9113 §8.7 says the server did not act on it.
- **The server's codec, both ways.** `http/h2_wire.hpp` holds HPACK, the frame layout and the field rules,
  shared by the server (`http2.hpp`) and the client (`h2_client.hpp`), so the decoder the RFC 7541 Appendix C
  vectors grade is the one both directions run. `h2_client_session` is the client's protocol as a state
  machine with no I/O: bytes in, bytes and completed exchanges out. That is how it is tested frame by frame,
  and how a protocol on top of h2 (gRPC) can drive it directly.

`make test-client` runs 20 tests against `http::server`, the library's h2 server, and scripted servers that
misbehave on purpose: trailers, interim heads, `REFUSED_STREAM`, `GOAWAY`, resets, malformed heads, `PUSH_PROMISE`,
and a cancelled stream whose header block must still be decoded. `make test-tls` covers h2 by ALPN on both TLS
backends. **`make h2-client-interop` grades it against servers that are not ours:** Go's standard library (h2c, and
h2 over TLS by ALPN, with trailers and an aborted stream) and nghttp2's `nghttpd`. In CI, Go and nghttpd are
graders, like h2spec and Autobahn, not dependencies.

Not yet: request and response bodies streamed in chunks (an h2 response is buffered whole, up to `max_body`),
redirects (follow them in the callback), compression.

## Collectives over TCP (`net/collective.hpp`)

The transport for data-parallel training on a handful of machines: N ranks, a full TCP mesh, and an
allreduce whose sum is the same bits on every rank and the same bits as summing on one machine (C++20 and POSIX,
opt-in):

```cpp
#include "net/collective.hpp"

snicholls::net::collective_config cfg;
cfg.rank   = 2;
cfg.peers  = {"10.0.0.1:7100", "10.0.0.2:7100", "10.0.0.3:7100"};   // every rank, in rank order
cfg.run_id = 0x5eed;                                                // the same on every rank of one job
auto c = snicholls::net::collective::connect(cfg);                  // result<collective, collective_error>
if (c.is_err()) die(c.unwrap_err_unchecked().what());               // names the rank and its endpoint

c->broadcast(weights.data(), weights.size(), 0);    // rank 0's initial weights, everywhere
c->allreduce_sum(grads.data(), grads.size());       // ((g_0 + g_1) + g_2) + ... in rank order, in float
c->all_to_all_v(rows, send_counts, send_offsets,    // rank r's segment for each rank, and each rank's
                got, recv_counts, recv_offsets);    // segment for r, in rank order (expert parallelism)
c->barrier();
```

- **One summation order, fixed.** `allreduce_sum` leaves, per element, `((x_0 + x_1) + x_2) + ... + x_{N-1}`, added
  left to right in rank order in `float` - not pairwise, not in the order a ring visits the ranks. Float addition
  is not associative, so a ring allreduce sums each chunk in a different order; this one sums every element in the
  same order, which is what snicholls-core's `ml::ordered_sum` computes on one machine, so a training run can check
  the two bit for bit. The header refuses to compile under `-ffast-math`.
- **Ring bandwidth, two steps.** The buffer is cut into N chunks and rank c owns chunk c. Every rank sends its piece
  of chunk c straight to rank c, the owner adds the N pieces in rank order (its own at its own position), and sends
  the reduced chunk to everyone. Each rank sends and receives 2(N-1)/N of the buffer - what a ring moves - with
  every link busy both ways at once. `n` need not divide by N; `n = 0` and N = 1 (no network) work.
- **Bounded memory, no deadlock.** The owner reduces in segments (1 MiB by default) as pieces arrive, holding at
  most two per peer, and forwards each reduced segment at once, so the two halves overlap. Sends go from the
  caller's buffer and the gathered chunks land in it: a 0.5 GB allreduce on 10 ranks needs about 19 MiB more. One
  thread runs one `poll()` loop over every socket, non-blocking both ways, so two ranks sending each other half a
  gigabyte never wait on each other's full buffers.
- **Broadcast sends the buffer once.** The root scatters N-1 pieces, and each rank forwards its piece to the others
  as it arrives, rather than the root sending the whole buffer N-1 times.
- **The mesh checks who it is talking to.** `connect` listens at `peers[rank]`, dials every lower rank and retries
  while they start, within `connect_timeout`. The handshake carries the world size, both ranks, the run id and the
  byte order; a mismatch is refused, so two jobs on the same ports never exchange a gradient. A stray connection is
  refused and the wait goes on. Every collective then opens with a header (operation, `n`, root, sequence number),
  so a rank that called something else, or with another `n`, is a `mismatched_call`, not corrupted weights.
- **Nothing hangs.** Every collective fails with `timed_out` when a transfer that is waiting on a peer moves no byte
  for `io_timeout` (30 s) - a stall deadline, since half a gigabyte at 1 Gbit/s takes seconds and a frozen peer
  should not. A peer that dies is `peer_closed` as soon as its socket says so. **Every rank blames the same peer:**
  each pair has a second, idle connection, and a rank whose collective fails sends every other rank one 8-byte
  notice on it - the code and the rank at fault - before anything closes. Without it, when one rank dies, a third
  rank often sees a second rank give up and close first, and blames the wrong one. After a failure the collective is
  `broken`; destroy it (that closes the sockets) and connect again, or, if it is elastic, `reform()` (below).
- **A slow link is not a stall.** A rank still moving bytes sends every other rank an 8-byte progress notice on the
  control connection, at most every `io_timeout / 4`. A peer that finished a collective early, its last bytes still
  in a slow tunnel's buffers, does not time out waiting in the next one.
- **bfloat16.** `allreduce_sum_bf16(std::uint16_t* bits, n)` sums bfloat16 values. Each chunk's owner decodes the
  pieces to float, adds them in rank order in float, and rounds the sum to bfloat16 once, to nearest even (core's
  `ml::to_bfloat16`), so every rank holds `bf16(ordered_sum_bf16)` bit for bit. It moves exactly half the bytes of
  the float all-reduce, because bfloat16 travels in both phases.
- **All-to-all** (`all_to_all_v`, MPI's Alltoallv): each rank sends every rank its own segment of the caller's
  buffer and receives one from each, counts and offsets in elements, over `float`, bfloat16 bits or any element size.
  It is expert parallelism's dispatch and combine: with the receive offsets the prefix sums of the counts, every rank
  gets the segments for it in source order, which is snicholls-core's `ml::moe_all_to_all` bit for bit. Segments go
  straight between the caller's buffers, both directions of every pair at once, so memory does not grow with the
  sizes and two ranks sending each other gigabytes do not deadlock. Each pair's header carries the count for its
  receiver, checked against the count the receiver expects before any element lands (`exchange_counts` tells each
  rank what to expect), so a disagreement is a `mismatched_call`, not rows in the wrong place.
- **Elastic membership** (`cfg.elastic`; `cfg.rank` is then the rank's fixed *slot* in `peers`). After a failure the
  survivors call `reform()`. Each registers with the lowest live slot below it; the lowest of them coordinates and
  sends the new membership (the survivors in slot order, the epoch one higher). Ranks are renumbered densely in the
  old order. A restarted process calls `join()`: it finds the rendezvous (rank 0 of the epoch), is refused if its
  run id differs, and waits. `admit()`, called by every member at a round boundary, lets the waiting joiners into a
  new epoch. `poll()` between collectives sees a failure early and takes joiners' requests. Every mesh handshake and
  op header carries the epoch and a digest of the members, so ranks holding different memberships never run a
  collective together. Which rounds count after a rank died mid-collective is the caller's to settle (see the header
  comment). Deadlines: `probe_timeout`, `gather_window`, `reform_timeout`, `join_timeout`.

`make test-collective` runs 30 tests: 1, 2, 3 and 5 ranks over 0, 1, N-1, N+1 and 10,000,007 floats whose sum
provably depends on the order of addition, each rank's result compared bit for bit with the sequential reference;
segments of one float, so the reduction ring wraps thousands of times; broadcast from every root; a barrier held by a late rank;
fifteen collectives in a row; a different run id, a different world size and a stray connection; mismatched calls;
a rank that never calls (`timed_out`, naming it, within `io_timeout`); and a rank in a forked process killed in the
middle of an allreduce (every survivor names it, in milliseconds); the bfloat16 all-reduce on 1 to 5 ranks against
its reference, specials included; a 2 MB/s buffering link with `io_timeout` 400 ms; a rank still receiving a collective that the others finished and then failed the next one in (it completes, and its next call takes their blame); and elastic membership: a rank
that leaves is seen by `poll()`, the survivors re-form, a joiner of another run is refused, the slot rejoins; slot 0
leaving; a middle slot leaving and rejoining (the rank above it dials the joiner); a process killed mid-allreduce and a new process for its slot admitted, every epoch's sums compared with its
membership's reference; and `all_to_all_v` on 1 to 5 ranks (empty, random and skewed segments, float, bfloat16 and
whole rows as bytes, the counts given or exchanged, and back again) against a re-implementation of core's
`ml::moe_all_to_all`, bit for bit; 64 MB each way between two ranks at once; bad arguments and four kinds of
mismatched call; a rank killed in the middle of one; a 2 MB/s buffering link; and an all-to-all in each of two
elastic epochs. `make demo-collective` runs four processes
through a broadcast and five training steps; `collective_demo rank R host:port,...` runs one rank of a real job.

`make bench-collective` moves 0.5 GB between processes on loopback (Xeon W-3245, macOS 26, `-O3`, 2026-11-19):

| ranks | allreduce_sum | algbw GB/s | busbw GB/s | broadcast | algbw GB/s |
|---:|---:|---:|---:|---:|---:|
| 2 | 0.734 s | 0.73 | 0.73 | 0.290 s | 1.85 |
| 4 | 1.171 s | 0.46 | 0.69 | 0.541 s | 0.99 |

`all_to_all_v` with the buffer cut into N equal segments (the same machine and build, 2026-11-19, load average about
70): 0.180 s with two ranks and 0.464 s with four, 1.49 and 0.87 GB/s of what each rank sends ((N-1)/N of the buffer);
in the same run the allreduce took 0.363 s and 0.860 s.

algbw is the buffer over the time; busbw is what each rank sends (2(N-1)/N of the buffer) over the time. The
machine was shared (load average near 100 on 32 threads), so these are floors; with 128 MiB on a quieter moment two
ranks reached 1.4 GB/s.

Loopback is not the network: it measures the implementation, over a "wire" of memory shared by every rank. On ten
machines at 1 Gbit/s (about 117 MB/s of TCP payload each way per link) each rank sends 1.8 times the buffer per
allreduce, so **GPT-2 small (124M floats, 0.5 GB) takes about 7.6 s per allreduce and GPT-2 medium (350M floats,
1.4 GB) about 21 s**. The network, not this code, is the limit: even on the loaded machine above, loopback moved
bytes four to six times faster than a 1 Gbit/s link can. Sending bfloat16
gradients would halve both; that variant is not built.

## Messages over any carrier: UDP, TCP, WebSocket, in memory

A desk publishes quotes and subscribers listen. Whether the quotes leave by UDP multicast, by TCP, by WebSocket or
inside the process is a line of configuration: the code that publishes and the code that listens are written once,
against one contract, and never learn which.

```cpp
#include "net/udp_messages.hpp"

auto quotes = net::udp_publish("239.1.1.7:31337");              // a multicast group on the internal network
quotes.broadcast("AUDUSD 0.6512 0.6514");                       // one system call, never waits

auto feed = net::udp_subscribe("239.1.1.7:31337", [](std::string_view message, const peer_address& from) {
    std::cout << from.to_string() << ": " << message << "\n";
});
```

Or with the carrier in the type and everything else in one value, the same for every carrier
(`net/transport.hpp`):

```cpp
net::transport_options feed;
feed.address = "239.1.1.7:31337";

net::sender<net::udp> quotes(feed);                                     // udp, tcp, websocket or memory
auto listener = net::make_receiver<net::udp>(feed, on_quote);

net::sender<net::tcp, net::buffered> orders(where);                     // a queue on this end
net::sender<net::udp, net::unbuffered, net::packed_together> ticks(feed);  // many quotes a datagram
```

The carrier, whether an end has a queue, and whether messages are packed change a program's shape, so they are
chosen when it is compiled and cost nothing when not asked for. Where, how many connections side by side, their
order, how much the queue may hold, where the threads run and how often to ping are fields of `transport_options`.

`net::tcp_publish` / `net::tcp_subscribe` and `http::ws_publish` / `http::ws_subscribe` are the same two lines for
the other carriers. Everything those two lines choose for you is an option on the full form
(`net::udp_sender_options`, `net::udp_receiver_options`, and the TCP and WebSocket equivalents).

The contract is snicholls-core's `message_transport` (`snicholls/core/concepts/message_transport.hpp`): a concept
for a choice made at compile time and a pure virtual twin (`transport_sender<S>`, `transport_receiver<S>`) for one
made at run time, with adapters both ways, an in-memory implementation for tests, and one conformance kit. Every
carrier here passes that kit, as itself and behind the virtual interface. C++20, POSIX; not in the single header.

| A sender | |
|---|---|
| `open()` / `close()` | `false` and `error()` if it could not open |
| `broadcast(message)` | to every peer; never waits; `false` if nobody took it |
| `send(message, peer)` | to one peer, named as `peers()` names it |
| `ping()` | asks every peer to answer |

| A receiver | |
|---|---|
| a handler, given at construction | called directly with each message: no `std::function`, so it inlines |
| `connect(slot)` | a listener added at run time, any number, any thread |

| Both | |
|---|---|
| `statistics()` | connections, messages, bytes, dropped, pings and pongs, when a message last came, when anything last came; `rate_since(earlier)` gives messages (events) and megabytes a second over an interval |
| `peers()` | each peer: its address, its totals, when it was last seen, the round trip of its last ping |
| `connect_events(slot)` | opened, peer joined, peer left, lost, error, ping, pong, closed |

A message is any of core's byte types: `std::string_view` (nothing is copied), `std::string`,
`std::span<const std::byte>`, `std::vector<std::uint8_t>`. Binary goes as it is.

### The carriers

| | A message is | Arrives | Use it for |
|---|---|---|---|
| **UDP** `net/udp_messages.hpp` | one datagram | whole or not at all; may be lost, repeated or reordered | quotes to many listeners on an internal network: multicast, nothing waits for a slow listener |
| **TCP** `net/tcp_messages.hpp` | four bytes of length, then the message | every one, in order, or the connection closes | orders, fills, anything that must not be lost; networks without multicast |
| **WebSocket** `http/ws_messages.hpp` | one binary frame | as TCP | browsers; subscribers behind proxies |
| **in memory** (core) | a function call | at once, on the sender's thread | tests, with messages dropped, repeated and reordered on request |

UDP sends lock nothing and allocate nothing. A TCP broadcast is written from the thread that calls it, one system
call a subscriber; what the kernel will not take is written later by the sender's event loop (epoll or kqueue), and
a subscriber that falls too far behind misses messages, which are counted, and never delays the others. The UDP and
TCP receivers have one thread each, placed where you say, and with `spin` it never sleeps.

### WebSocket is for browsers

WebSocket is here for one reader: a browser, which can open neither a TCP nor a UDP socket, and for subscribers
that reach the publisher through proxies. A React front end subscribes to the same publisher code that feeds a
strategy over UDP: the carrier is one word in the type. It will always be the slow one (every frame goes through the
HTTP server's loop, about 100 µs and 200,000 messages a second), and that is far more than a screen can draw, so
nothing here tries to make it faster: no lanes, no packing of its own.

What a screen wants is the freshest value, not every value. Put the conflation in front of the sender and the
browser gets the newest quote of each instrument at whatever rate it can take:

```cpp
latest_board<quote> board(instruments);                         // the feed writes here: board.publish(i, q)

net::sender<net::websocket> screen(where);                      // ws://host:port/feed for the page
// every 50 ms, on a timer: only what changed since the last look
board.drain([&](std::size_t, const quote& q) { screen.broadcast(bytes_of(q)); });
```

`scripts/browser_clock.sh` is this as a program: it builds the demo, starts its server and opens the page, a React
clock and a table of quotes (`scripts/browser_clock.sh 9000` for another port; Ctrl-C stops it).
`make demo-browser-clock` is the same program checking itself without a browser.

or, with nothing to schedule, a queue that keeps one quote an instrument:
`net::sender<net::websocket, net::buffered>` with `buffer.when_full = keep_latest` and a `key`.

### A handler with no erasure, typed values, and events

```cpp
struct quote { std::uint64_t sequence; std::uint32_t instrument, venue; double bid, ask; };

net::tcp_receiver feed(options, overloaded{
    make_typed_handler<quote>(raw_value_codec{}, [&](const quote& q, const peer_address&) { book.update(q); }),
    [&](const transport_event& e) { log(enum_name(e.kind), e.peer.to_string()); }});

typed_sender<quote, raw_value_codec, net::tcp_sender<>> out{net::tcp_sender<>(where)};
out.broadcast(q);                                               // a quote, not bytes
```

The handler is a template parameter of the receiver, so a message reaches your code through no `std::function`
and no virtual call. A codec is any class with `encode(const T&, std::string&)` and `decode<T>(std::string_view)`:
the family's existing value codecs fit as they are. `raw_value_codec` is the bytes of a plain struct, which is the
fastest there is and right between programs of one architecture.

### Heartbeats

`ping()` asks every peer to answer. Afterwards the sender's `peers()` has each one with when it last answered and
the round trip, and each receiver has the sender with when it was last heard: both sides know the other is there.
With `heartbeat` set the sender pings by itself, and a subscriber that stops answering for `lost_after` is reported
lost (and, on TCP, closed: a connection can stay open for hours after the machine behind it has gone). A receiver's
`silent_after` reports a feed that has gone quiet, which with a pinging sender tells a quiet market from a dead feed.
A heartbeat is never counted or delivered as a message.

### Many small messages: packing (`net/packed_messages.hpp`)

A system call costs about the same whether it carries 32 bytes or 1,400, so one quote a datagram spends everything
in the kernel. Pack what belongs together and flush:

```cpp
net::packed_sender out(net::udp_sender<>(to));
for (const quote& q : tick) out.broadcast(bytes_of(q));
out.flush();                                                    // one datagram for the tick

net::udp_receiver in(from, net::unpacked([&](std::string_view one, const peer_address&) { on_quote(one); }));
```

### A queue on either side (`net/buffered_messages.hpp`)

```cpp
net::buffer_options latest;
latest.when_full = net::buffer_policy::keep_latest;             // one queued quote an instrument: the newest
latest.key = [](std::span<const std::byte> m) { return instrument_of(m); };
net::buffered_receiver feed(net::udp_receiver<>(from), latest, slow_model);
```

`buffered_receiver` puts a queue between the socket's thread and a slow handler; `buffered_sender` between a
publishing thread and the system call. Both are transports themselves, around any transport. What happens when the
queue is full is the decision that matters: `refuse` (orders: nothing accepted is lost, and the caller is told),
`drop_oldest`, or `keep_latest` by key (quotes: a newer one replaces the older where it waits). The queues are the
library's own `circular_buffer` and `mpmc_queue`.

A queue is full at `capacity` messages or at `max_bytes` of them (1 GiB unless you say), whichever comes first;
`buffered()` reports its depth in messages and bytes, and `statistics()` has it as `queued` and `queued_bytes`.

### The freshest value for each key (`concurrent/latest_board.hpp`)

For quotes there is something better than a queue. A quote is worth nothing once the next one for the same security
arrives, so keep one slot a security and overwrite it:

```cpp
latest_board<quote> board(instruments);
board.publish(q.instrument, q);                                 // the feed's thread: overwrites, never waits
const quote now = board.read(instrument);                       // any thread: the freshest, whole
board.drain([&](std::size_t instrument, const quote& q) { model.update(instrument, q); });   // only what changed
```

A seqlock on each slot: the writer never waits, a reader never blocks it, a stale quote is never delivered, and the
memory is the number of keys whatever the feed does. C++17, in the single header.

### Lanes: several connections side by side (`net/lanes.hpp`)

One connection moves what one core can copy. `transport_options::lanes` opens that many, on consecutive ports from
the address, and sets them up and closes them for you:

```cpp
net::transport_options bulk;
bulk.address = "10.0.0.5:31400";
bulk.lanes = 8;                                                 // 0: one for every two cores of this machine
net::sender<net::tcp> out(bulk);                                // eight threads may broadcast through it at once
```

| Order across lanes | How | Cost |
|---|---|---|
| in turn | nothing set | none; no order between lanes. For blocks that say where they belong |
| by key | `key` returns the same number for messages that must stay in order | none: a key always takes the same lane. For quotes, the instrument |
| strict | `strict = true` on both ends | a 64-bit number on each message and a lock at the receiver; one slow lane holds back the rest |

Without `strict` the receiver's handler is called from every lane's thread at once.

### How much do I need? Sizing

`make bench-transport-scaling`: one sender and one receiver through `net::sender<net::tcp>`, as many sending
threads as lanes. Linux (Ubuntu 24.04 in Docker, GCC 13, sixteen cores of an Intel Xeon W-3245 shared with other
work, 2026-12-11), loopback.

| Lanes | TCP, 64 KiB messages | TCP, 1 MiB messages | UDP, 1,400 bytes |
|---|---|---|---|
| 1 | 4.8 GB/s | 6.1 GB/s | 0.6 GB/s |
| 2 | 8.9 | 10.1 | 1.2 |
| 4 | 16.4 | 19.4 | 2.0 |
| **8** | **24.9** | **26.8** | **3.1** |
| 16 | 20.4 | 20.5 | 1.6 |
| 32 | 18.8 | 16.7 | 0.3 |
| 64 | 15.6 | 14.2 | 0.6 |

To estimate what you need:

1. **Work out bytes a second**: messages a second times their size.
2. **The network is usually the limit.** A 1 Gb/s network carries 0.125 GB/s, 10 Gb/s 1.25, 25 Gb/s 3.1,
   100 Gb/s 12.5. On 10 Gb/s one lane is already more than the wire takes.
3. **A lane carries about 5 GB/s of large messages** and needs one core at each end. Lanes scale almost in step
   until there is a lane for every two cores of the smaller machine, and more than that is slower: 64 lanes here
   carry less than 8. `lanes = 0` asks for that number. Thousands of connections are for thousands of subscribers,
   not for throughput between two machines.
4. **Small messages are limited by calls, not bytes.** One message a system call is about 0.2 to 0.5 million a
   second on any carrier. Pack them (`net::packed_together`) and a datagram carries forty: 8.5 million quotes a
   second over UDP, 13.6 million over TCP.
5. **Latency:** a receiver that sleeps is woken in about 20 µs; one that spins (`spin`) answers in 3 µs over UDP and
   6 µs over TCP, and takes a core.
6. **Memory:** each TCP connection can hold its socket buffers in the kernel (a few hundred kilobytes each way) and
   up to `write_ahead_bytes` (8 MiB) in the sender for a subscriber that has fallen behind; a queue holds what its
   limits allow.
7. **Descriptors:** each lane is one at each end, and a publisher uses one a subscriber. A login shell usually
   allows 1,024 (`ulimit -n`); a service with many subscribers should raise it.

Loopback has no wire, so these are ceilings for the software and the memory. What you get is the lower of this and
your network.

To measure your own network instead of estimating it, `make build/transport_link` and run it on two machines: one
sends, the other sends everything back, and the first reports the round trip time and the megabits a second that
made the trip.

```
far machine:    ./build/transport_link far  tcp <near machine's address> 31400
near machine:   ./build/transport_link near tcp <far machine's address>  31400 [bytes] [seconds] [lanes]
```

A wired gigabit network carries 125 MB/s at the very most; Wi-Fi carries a small and variable fraction of what it
claims, and a round trip between two machines on the same Wi-Fi crosses the air four times.

### What it carries

`make bench-transport`: one sender, one receiver, loopback. Linux (Ubuntu 24.04 in Docker, GCC 13, eight cores of
an Intel Xeon W-3245 shared with other work, 2026-12-11). Loopback has no wire: this compares the software.

| | Median latency | 99th | A second | MB/s |
|---|---|---|---|---|
| in memory | 0.1 µs | 0.1 µs | 15,000,000 quotes | 480 |
| UDP, sockets written by hand | 27.6 µs | 162 µs | 460,000 quotes | 15 |
| UDP | 21.6 µs | 167 µs | 444,000 quotes | 14 |
| UDP, receiver spinning | 2.9 µs | 10 µs | 489,000 quotes | 16 |
| **UDP, packed** (43 quotes a datagram) | 2.9 µs | 9 µs | **8,500,000 quotes** | 273 |
| UDP, 1,400-byte messages | 3.1 µs | 11 µs | 410,000 messages | 573 |
| TCP | 26.4 µs | 173 µs | 216,000 quotes | 7 |
| TCP, receiver spinning | 6.0 µs | 23 µs | 195,000 quotes | 6 |
| **TCP, packed** | 8.5 µs | 48 µs | **13,600,000 quotes** | 436 |
| **TCP, 64 KiB messages** | 21.4 µs | 153 µs | 51,000 messages | **3,360** |
| WebSocket | 137 µs | 340 µs | 202,000 quotes | 6.5 |
| UDP, a queue on both sides | 205 µs | 583 µs | 317,000 quotes | 10 |

- A quote is 32 bytes. Latency is one quote at a time, from just before the send to inside the handler.
- **The library costs nothing over sockets written by hand**, and a receiver that spins takes the median from 22 µs
  to 3 µs: the difference is one thread being woken.
- **Megabytes a second is calls a second times bytes a call.** One quote a call is a few megabytes whatever the
  carrier; packed, the same calls carry forty times as many, and TCP with large messages is 3.4 GB/s on one
  connection.
- A typed quote through `raw_value_codec` measures the same as raw bytes.
- A queue adds a wake-up on each side it is on, unless that side spins: use one where the handler is slow, not
  where latency is what matters.
- WebSocket hands each message to the server's loop thread; it is there for browsers, and is not tuned further.
- A handler given at construction costs 2 ns a message; one slot added with `connect()` costs 33 ns.

`make demo-transports` runs a quote feed through all of it and checks every number it prints.

## UDP sockets (`net/udp.hpp`) and addresses (`net/endpoint.hpp`)

The floor under the UDP transport, for code that wants the socket itself. C++17, POSIX, in the single header.

```cpp
auto in = net::udp_socket::bind("", 31337, {.reuse_address = true});    // C++20 for the designated initialiser
in.join("239.1.1.7", "10.0.0.5");                                       // a group, on an interface by address or name
net::udp_batch got(64);
const std::size_t n = in.receive_many(got, 100ms);                      // every datagram waiting, one system call on Linux

auto out = net::udp_socket::open();
out.multicast_interface("10.0.0.5");
out.connect(net::endpoint::parse("239.1.1.7:31337"));
out.send(&quote, sizeof quote);                                         // never waits
```

- IPv4 and IPv6; `net::ip_version::v4` or `v6` forces one when a name resolves to both (`tcp_stream::connect` takes
  the same).
- Multicast by group, by one source (`join_source`), by interface address or name; TTL, loop, outgoing interface.
- Sends never wait: a full buffer returns `false`. `send_many` and `receive_many` are one system call for a batch on
  Linux (`sendmmsg`, `recvmmsg`).
- `try_receive_from` and `try_receive_many` do not wait at all, for a thread that spins.
- `udp_options::timestamps` gives the kernel's arrival time of each datagram; `busy_poll_us` asks Linux to poll the
  network card before sleeping; `traffic_class` sets the DSCP.
- `udp_channel` is the same socket on the event loop.

## Thread placement (`concurrent/thread_placement.hpp`)

```cpp
snicholls::placed_thread feed({"quote-feed", {3}, snicholls::thread_priority::high}, [&] { run_feed(); });
const auto report = feed.report();          // what the operating system did with each part
```

A thread's name, the cores it may run on and its priority, for the calling thread (`this_thread::place`) or a new
one (`placed_thread`, which joins when destroyed and is moveable). Every call says what happened, because pinning
does not mean the same everywhere:

| | Name | Cores | Priority |
|---|---|---|---|
| Linux | 15 characters | exact | nice; `realtime` is SCHED_FIFO and needs a privilege |
| macOS | 63 characters | a hint on Intel, not offered on Apple silicon | quality-of-service classes |
| Windows | no limit | an affinity mask | thread priority |

The outcome is `applied`, `hint`, `unsupported` or `refused`; its text is core's `enum_name(outcome)`. C++20, on
snicholls-core; not in the single header. The transports' receivers take a `thread_placement` in their options.

## moveable_signal

Thread-safe signal/slot for any object. Everything — connect, disconnect, emit, slot execution — may happen from any thread, and the classic failure modes are designed out:

- **Emission never holds the signal's lock while calling user code.** An emit grabs an immutable snapshot of the slot list (one brief lock, a `shared_ptr` copy) and invokes without it — slots may freely connect, disconnect or re-emit, deadlock-free by construction, and the emit path allocates nothing.
- **Slots run in connection order** (several popular libraries do not promise this).
- **Lifetime tracking**: `connect(shared_ptr, &Object::method)` auto-disconnects when the object dies, and holds the object alive for the duration of any call already dispatched to it.
- **Connections survive moves** — the differentiator none of the incumbents offer: connections bind to the signal's shared internal state, never to the signal object's address, so a signal member moves freely with its owner.

```cpp
struct Button {
    snicholls::moveable_signal<int> clicked;    // Button still gets the rule of zero
};

Button b;
auto c = b.clicked.connect([](int n) { /* ... */ });
snicholls::scoped_connection sc(b.clicked.connect(obj, &Handler::on_click));

std::vector<Button> panel;
panel.push_back(std::move(b));                  // move it anywhere -
panel[0].clicked(1);                            // every connection still fires
```

(The name is `moveable_signal` rather than `signal` because POSIX declares a global C function `::signal`, which makes the unqualified short name ambiguous the moment `<csignal>` leaks into a translation unit.)

The architecture this enables at scale — typed emitters, observers, meshes, capture and replay — is shown working in the [Demos](#demos) section below.

### Connect and park — the pattern worth stealing

Every signal in this library is exposed twice. The raw form hands you a `connection` you must keep alive:

```cpp
auto c = w.on_readable().connect([&] { drain(fd); });   // drop `c` and the slot dies
```

That is the single most common way to wire a handler that silently never fires — the connection is a temporary, it disconnects at the end of the statement, and nothing complains. So every component whose state lives in a heap-stable core also offers a **connect-and-park** overload, which ties the connection's life to the object it is watching:

```cpp
w.on_readable([&] { drain(fd); });                 // event_loop fd watch
t.on_fire([&] { tick(); });                        // event_loop timer
srv.on_access([](const auto& e) { log(e); });      // http server tap
ws.on_message([](auto sock, const auto& m) {       // websocket
    sock.send_text(m.data);
});
```

Nothing to hold, nothing to forget, and the slot dies exactly when the thing it watches does.

The WebSocket form shows why it is more than sugar. The socket arrives **as an argument rather than a capture**, so the slot holds only a weak reference to the connection state. Capturing a socket handle instead would have the state own the slot that owns the state — a reference cycle that leaks the connection on every close. We shipped that bug, and this API is what makes it unrepresentable rather than merely fixed. `time_master` has worked this way from the start: it parks each event's connection beside its timer, which is why cancelling one event cannot leave a dangling callback behind.

## Building and testing

The library is header-only — just add the headers to your include path.

The unit tests are deliberately lightweight: plain `cassert`, no framework.

```sh
make test    # build and run the unit tests
make tsan    # the same tests under ThreadSanitizer
make asan    # the same tests under Address + UB Sanitizers
make demo    # build and run the demo
make bench   # dependency-free throughput benchmarks (ring vs mutex/spin/cv baselines)
make bench-compare   # head-to-head vs moodycamel (fetches its headers on demand; not a dependency)
make bench-suffix-array   # suffix array builds against libsais and divsufsort
make demo-genome     # human chromosome 21, indexed and searched (downloads 12 MB once)

make test STD=c++17   # any target can be built against a different standard
```

By name, with a time limit on each so that a hang is reported and not waited for:

```sh
scripts/run_demo.sh eventual          # make demo-eventual
scripts/run_demo.sh --all             # every demo, then a summary
scripts/run_test.sh fs mmap           # make test-fs, make test-mmap
scripts/run_test.sh --tsan main       # make tsan
scripts/run_test.sh --all -- CXX=clang++ STD=c++20
scripts/run_demo.sh --list            # the names; --help for the rest
```

### Xcode

```sh
make xcode   # generate the Xcode project from CMakeLists.txt and open it
```

The project is generated, not kept in the repository, so it cannot fall behind: it is written to `build-xcode/`
by CMake's Xcode generator and has every CMake target (the unit tests, the demos, the benchmarks) with the headers
in the navigator. A build in Xcode runs CMake again when `CMakeLists.txt` has changed; run `make xcode` again after
adding a header, so that it appears in the navigator.

### CMake

The library exports the interface target `snicholls::ts_moveables`, which carries the C++17 requirement, Threads, (on Linux) libatomic, and snicholls-core's include directory. It takes only core's include directory (and, on MSVC, core's `/utf-8 /Zc:preprocessor`), not the `snicholls::core` target, so a C++17 consumer stays C++17 (core itself is C++20; the core headers used here are kept C++17-clean). If your build adds snicholls-core first, ts-moveables uses that copy: one core per build. An installed ts-moveables needs an installed snicholls-core: `find_package(ts_moveables)` finds it (`find_dependency(snicholls_core)`), and no core header is copied into ts-moveables' own tree. The easiest integration is FetchContent, which fetches the core submodule too:

```cmake
include(FetchContent)
FetchContent_Declare(ts_moveables
    GIT_REPOSITORY https://github.com/saxonnicholls/ts-moveables.git
    GIT_TAG v1.20.1)
FetchContent_MakeAvailable(ts_moveables)

target_link_libraries(my_app PRIVATE snicholls::ts_moveables)

# Last line of your top-level CMakeLists.txt: fail configure if two versions of snicholls-core were reached
snicholls_core_assert_single_version()
```

### Which version am I compiling against?

`find_package` answers that for CMake users, but the pitch above is "copy one file" — and someone who dropped the single include `ts_moveables.hpp` into a tree with no build system has no CMake to ask. So the version is in the headers too, and travels with the amalgamated file:

```cpp
#if SNICHOLLS_VERSION >= SNICHOLLS_VERSION_CHECK(1, 1, 0)
    // something that only exists from 1.1 onwards
#endif

std::cout << snicholls::version_string();      // "1.0.0", constexpr
```

That number, the `project(... VERSION)` in CMakeLists, and the git tag are three copies of one fact, so `make check-version` compares them and CI runs it on every job — including on the release tag itself. Three places holding the same number is exactly how a number goes quietly wrong.

`add_subdirectory` works the same way. Or build, test and install it system-wide:

```sh
cmake -B build-cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build-cmake
ctest --test-dir build-cmake --output-on-failure   # the same cassert unit tests
cmake --install build-cmake                        # then: find_package(ts_moveables REQUIRED)
```

Or with vcpkg, from the family registry, which also brings snicholls-core: add the registry to `vcpkg-configuration.json`, then depend on `ts-moveables`.

```json
{
  "registries": [
    {
      "kind": "git",
      "repository": "https://github.com/saxonnicholls/vcpkg-registry",
      "baseline": "<a commit of the registry>",
      "packages": [ "snicholls-*", "ts-moveables" ]
    }
  ]
}
```

```json
{ "dependencies": [ "ts-moveables" ] }
```

and `find_package(ts_moveables CONFIG REQUIRED)` as above. The port lives here, in [`vcpkg/ports/ts-moveables`](vcpkg/ports/ts-moveables). Every build checks it: the CTest `check.vcpkg` installs it from the working tree with a pinned vcpkg, takes snicholls-core from the registry, and builds [`vcpkg/consumer`](vcpkg/consumer) on it in C++17. Turn the check off with `-DTS_MOVEABLES_VCPKG_CHECK=OFF`. Its first run on a machine fetches vcpkg (about a minute and a half).

However the library arrives — vendored, fetched, installed or by vcpkg — `#include "ts_moveables.hpp"` is the same.

CI runs the test suite on every push across Linux (x86-64 and ARM64, GCC and Clang), macOS (Apple Silicon and Intel, Apple Clang), and Windows (MSVC), in both C++17 and C++20, with ThreadSanitizer on every POSIX platform and Address + UB Sanitizers on Linux. Both TLS backends are built and run on every POSIX job, and a missing mbedTLS fails the job rather than quietly compiling itself out.

### About ThreadSanitizer

A library whose entire promise is concurrent state integrity should be held to more than "the tests pass". ThreadSanitizer verifies the synchronization this library *claims*, not just the answers it produces: TSan models C++ atomics and their memory orderings precisely, so the acquire/release pairing in the spin lock and once flag, the atomic waiter counts in the condition variable, and the lock-protected count transfers in the semaphore, latch and barrier moves are all checked against the C++ memory model as the tests run. A race between a move and a concurrent lock, wait or arrival is exactly the class of bug TSan exists to catch.

Four practical notes:

- TSan is a dynamic tool — it reports races in executions that *happen*, not in all executions that *could*. The tests are written to give it something to bite on: contended counters across eight threads, waiters genuinely blocked while a move is attempted, repeated barrier phases. A clean TSan run is strong evidence, not a proof.
- Expect a 5–15× slowdown, and do not combine it with AddressSanitizer in the same binary — `make asan` is a separate target for exactly that reason.
- `make tsan` loads one suppression file, `tests/tsan.supp`: libstdc++'s timed mutexes take their locks through `pthread_mutex_clocklock`, which some libtsan builds (GCC's on current Ubuntu, for instance) do not intercept, so TSan never sees the lock and misreports the matched unlock as "unlock of an unlocked mutex". The suppression is scoped to the std timed mutex unlock frames only — genuine mutex misuse still reports. (Newer libstdc++ disables that path under TSan but leaves the `steady_clock` `try_lock_until` overload calling it — GCC bug 113327 — so under TSan the tests use `system_clock` deadlines for the timed mutexes.)
- If `make tsan` dies immediately with an illegal instruction before printing anything, the toolchain's TSan runtime is broken, not the tests — we have seen this on some Xcode/Intel macOS combinations. The CI matrix is the reliable reference.

To check your own code that composes these types, the same single flag applies: `-fsanitize=thread` with Clang or GCC, or enable "Thread Sanitizer" in your Xcode scheme's diagnostics.

## Throughput

Measured on the reference machine — a 2014 Intel iMac, Apple Clang, `-O3` — via `make bench` and `make demo-signals`. Treat them as *relative* guidance and rerun on your own hardware. CI runs both harnesses on every push and publishes these same tables to each run's **Summary page**, per platform (informational — never a pass/fail gate; both harnesses accept `--markdown`). Single-op SPSC numbers swing severalfold with thread placement (sibling hyperthreads share cache; separate cores bounce it) — the batched numbers are stable precisely because batching amortises that traffic.

> **On Apple Silicon** (macOS ARM64, measured by CI) the numbers reach genuinely elite territory:
> - **batched disruptor: 1827 Mops/s — 0.5 ns/event**, sub-nanosecond per event
> - **batched ring: 965 Mops/s — 1.0 ns/op**
> - **signal mesh: 128 GB/s**, ~300 billion events/hour sustained in constant memory
> - **work-stealing fork-join: 14.7 M tasks/s**, double the mutex pool (7.4 M) — the locality win, on hardware with a weaker memory model that stresses the lock-free orderings hardest
>
> The reference-machine tables below are the older Intel box; every platform's live numbers are on the CI run's Summary page.

`make bench` — SPSC, 2M items, one producer and one consumer thread, best of 5:

| Case | Throughput | Per op |
|---|---|---|
| `circular_buffer` singles | 30–260 Mops/s (placement-sensitive) | 4–33 ns |
| `circular_buffer` batched (64) | ~420–480 Mops/s | ~2.3 ns |
| `disruptor` publish/poll | ~25–29 Mops/s | ~38 ns |
| **`disruptor` publish_n/poll (64)** | **~860 Mops/s** | **~1.2 ns** |
| `std::mutex` + `std::queue` | ~9 Mops/s | ~110 ns |
| `moveable_spin_lock` + `std::queue` | ~14 Mops/s | ~70 ns |
| `synchronized_waitable<std::queue>` (cv) | ~6 Mops/s | ~160 ns |

Thread pools (`make bench` also, 500k trivial tasks, submit + `wait_idle`):

| Pool | Throughput | Per task |
|---|---|---|
| **`dispatch_task_pool`** (lock-free ring, single-dispatcher) | **~6–7 M tasks/s** | **~150 ns** |
| `mpmc_task_pool` (lock-free MPMC, submit-anywhere) | ~3.6 M tasks/s | ~280 ns |
| `work_stealing_task_pool` (external submit → injector) | ~1.7 M tasks/s | ~570 ns |
| `mutex_task_pool` (one cv-blocked queue) | ~0.5 M tasks/s | ~1900 ns |
| `sharded_task_pool` (K cv-blocked queues) | ~0.4 M tasks/s | ~2200 ns |
| `std::async` (thread per task) | ~0.07 M tasks/s | ~15000 ns |

And fork-join, where tasks spawn sub-tasks from inside a worker — work-stealing's home turf:

| Pool | Throughput | Per task |
|---|---|---|
| **`work_stealing_task_pool`** (fork-join) | **~7.5 M tasks/s** | **~130 ns** |
| `mutex_task_pool` (fork-join) | ~3.4 M tasks/s | ~300 ns |

Two honest shapes here. First, the cv-backed pools are wakeup-latency-bound (~2 µs per task is condition-variable signalling, not the queue); the lock-free pools avoid that and run several times faster. Second, `work_stealing_task_pool` looks mid-pack on *external* trivial submits (every task funnels through the injector and pays a heap allocation) but is the fastest of all on **fork-join** — 4× its own external number — because spawned work lands in hot local deques instead of a shared queue. That is exactly why work-stealing exists, and why the comparison harness matters: no single pool wins every shape.

### Head-to-head vs moodycamel

To ground the claims honestly, `make bench-compare` runs the *same* harness against [moodycamel](https://github.com/cameron314/concurrentqueue)'s lock-free queues — the field's reference implementations. The headers are fetched on demand (`scripts/fetch_bench_deps.sh`, gitignored); they are **not** a library dependency. On the Intel reference machine:

| Case | Implementation | Throughput (this Intel box, unpinned) |
|---|---|---|
| SPSC | `snicholls::circular_buffer` | ~45 Mops/s typical (spikes to ~300–480 when the two threads share cache) |
| SPSC | `moodycamel::ReaderWriterQueue` | **~430 Mops/s** (placement-robust) |
| MPMC 4×4 | `snicholls::mpmc_queue` (bounded) | ~3.5 Mops/s (stable) |
| MPMC 4×4 | `moodycamel::ConcurrentQueue` (unbounded) | **~6.5 Mops/s** (stable) |

**moodycamel wins — ~9× on SPSC single-op, ~1.9× on MPMC — and that is the honest answer to "do we beat the specialists on raw single-op throughput": no.** The gap is architectural, and understanding it is worth more than the number:

- **moodycamel's queues are block-based**: they touch their shared atomics roughly *once per block* (~hundreds of elements). Our ring is slot-based: it touches a shared atomic *every op*. So moodycamel's coherence traffic is ~1/512 of ours, which makes it both faster and placement-robust. Our ring's throughput swings with thread placement (~45 Mops/s on separate cores, spiking to ~300–480 when the OS happens to land producer and consumer on cache-sharing sibling threads) — moodycamel holds its number regardless. Closing that gap would mean *becoming* moodycamel — a fundamentally more complex queue — the opposite of this ring's teaching-quality design.
- **The move-check is free, so there is no safety/performance tradeoff to expose.** It samples the indices at move time rather than flagging every op, so push/pop pay nothing for it (this is what "one ring type, always safe" buys — no knob, and ~27 % faster than the earlier flag-based ring as a bonus). The remaining gap is entirely the block-vs-slot difference above, not the check.
- **Where batching applies, we close the gap on our own terms.** `circular_buffer::push_n` and the disruptor's `publish_n` hit 400–1800 Mops/s (tables above) because batching amortises the atomic traffic the same way moodycamel's blocks do — and *stably*, no placement drama, since each atomic op now covers 64 elements. On Apple Silicon the batched disruptor's 0.5 ns/event is squarely in moodycamel's single-op league. (`mpmc_queue`'s stable ~1.9× gap to `ConcurrentQueue` is the same story — per-cell CAS vs block-based.)

So the positioning the [non-goals](FUTURE_DIRECTIONS.md) always stated holds: we do **not** compete with the specialist lock-free queues on raw single-op throughput, and don't claim to. We offer what they don't — moveability, the quiescent contract, a bounded option, and a toolkit that composes — at throughput that is more than enough for the overwhelming majority of concurrent code, and genuinely fast in batch. Run `make bench-compare` yourself; the single-op numbers move run to run with placement, so understanding *why* beats any single row.

### Which should you use?

A fair decision guide — this is not a "we're best" pitch:

- **Reach for [moodycamel](https://github.com/cameron314/concurrentqueue) (or Boost.Lockfree, or TBB)** when a *single queue on a hot path* is your measured bottleneck and you need tens-to-hundreds of millions of single-item enqueue/dequeue per second. They are specialist, battle-hardened, and faster than us there by design (~9× SPSC, ~1.9× MPMC). If that is your problem, use them — our own non-goals say so.
- **Reach for this library's `circular_buffer` / `mpmc_queue`** when you want any of: the queue to be a **member of a moveable object** (moodycamel's are immovable — this is the gap nobody else fills); a **bounded, header-only, dependency-free, C++17** queue with a loud misuse check that costs the hot path nothing; or one coherent, composable toolkit alongside the disruptor, pools, and signal. Their single-op throughput (~tens of millions/s) is not the bottleneck in almost any real system.
- **Reach for the batch APIs** — `push_n`/`pop_n`, the disruptor's `publish_n` — when you *do* need high throughput from this library. Batching amortises the per-op atomic and lands at 400–1800 Mops/s, competitive with moodycamel and placement-stable. This is the right tool for streaming and market-data fan-out.

**Realistic use cases for our queues:** inter-thread messaging, event pipelines, task dispatch, market-data fan-out, journal/replay — anywhere millions of items/second is plenty (i.e. nearly everywhere), and where moveability, boundedness, or the toolkit matter. **Not a realistic expectation:** beating the specialist queues on a raw single-op microbenchmark. We lose that by ~9×, on purpose, and no flag or trick in this library changes it — if that microbenchmark is genuinely your production bottleneck, use the specialist. The library's value is *moveable concurrent objects and a toolkit that composes*, delivered at throughput that suffices for the vast majority of real code — not a new lock-free speed record.

`make demo-signals` — the typed signal/slot architecture, 5M emissions per scenario:

| Scenario | Rate | Bandwidth |
|---|---|---|
| 1 emitter → 1 observer | ~32 M events/s | |
| 1 emitter → 8 observers | ~163 M deliveries/s | |
| multi-type plant (Tick/Trade/Heartbeat) | ~41 M deliveries/s | |
| 4 threads emitting into 1 observer | ~9 M events/s | |
| many-to-many mesh 4×4 | ~12 M deliveries/s | |
| 4 KiB frames → 1 observer, checksummed | ~12 M frames/s | ~48 GB/s |
| many-to-many mesh 4×4, 4 KiB frames | ~15 M deliveries/s | ~64 GB/s |

Sustained across the whole signal demo: ~27M deliveries/s — on the order of **95 billion events per hour** — in constant memory. The GB/s figures are bytes actually checksummed by consumers; payloads move zero-copy by `const&`, which is why delivery bandwidth can exceed DRAM bandwidth. The batched disruptor headline is the LMAX thesis in one row: amortise the coordination and the cost per event approaches a nanosecond.

The self-verifying demos (every number below was produced while asserting ordering and bit-exact replay hashes):

| `make demo-capture` — 3-hop capture/replay topology | Result |
|---|---|
| pipeline, 3 reentrant hops, no capture | ~10 M events/s (~35 billion events/hour) |
| ingress journal overhead | **~10–13 ns/event** |
| replay from journal (fresh topology, hashes identical) | ~10 M events/s |
| 4 partitioned pipelines on 4 threads | ~11–14 M events/s total |

| `make demo-pcap` — packet decode + flow partition | Result |
|---|---|
| live: decode → 4 flow nodes, every payload byte hashed | ~6.8 M packets/s, ~0.6 GB/s |
| replay from the offset journal (hashes identical) | ~6.9 M packets/s |

| `make demo-taskflow` — dependency graphs on signals | Result |
|---|---|
| fan-out/fan-in 1→64→1, join counter as the scheduler | ~23 M task executions/s |
| 4 independent diamond graphs on 4 threads | ~15 M waves/s |
| 4-stage pipeline, 4 concurrent producers | ~1.7 M tokens/s end to end |
| computation-as-event (submit → compute → result) | ~16 M jobs/s round-tripped |

## Demos

Working programs, not snippets. Each builds and runs with one make target, and most verify their own correctness and fail loudly — so CI runs those on every push, on all six platforms, as cross-platform integration tests.

| Demo | Run with | What it shows |
|---|---|---|
| [signal_slot_demo](demos/signal_slot_demo.cpp) | `make demo-signals` | the typed emitter/observer architecture: per-type emitters, virtual observers with RAII subscriptions, multi-type plants and many-to-many 4×4 meshes wired with fold expressions — measured in events/s and checksummed GB/s |
| [capture_replay_demo](demos/capture_replay_demo.cpp) | `make demo-capture` | the HFT discipline: journal every ingress event (~13 ns/event), replay through a fresh multi-hop topology, and prove the egress stream hash reproduces exactly — ordering asserted at every hop, live and replayed, single-threaded and across four partitioned pipelines |
| [pcap_replay_demo](demos/pcap_replay_demo.cpp) | `make demo-pcap` | the same discipline over real network captures: a dependency-free classic-pcap reader, packets travelling zero-copy by `const&` through decode and flow-partition nodes, a journal of 4-byte offsets, and a bit-exact replay |
| [taskflow_style_demo](demos/taskflow_style_demo.cpp) | `make demo-taskflow` | [Taskflow](https://taskflow.github.io)-style dependency graphs on signals: diamonds, 1→64→1 fan-in joins, graph reuse, concurrent pipelines and computation-as-event — with no scheduler, so no thread starvation: a task runs inline on the thread that completes its last dependency |
| [http_server_demo](demos/http_server_demo.cpp) | `make demo-http` | the [HTTP server](#http_server) under load, with every response verified: keep-alive and pipelined throughput, 1 KiB payload bandwidth, async responders answered off the loop thread, 2 MiB bodies round-tripped — and **10,000 simultaneous connections held open and served by a single loop on a single thread** |
| [drone_fleet_demo](demos/drone_fleet_demo.cpp) | `make demo-drones` | the shape this was built for: ten aircraft streaming telemetry, five operators on live consoles, fifteen flight logs, and one listener relaying to New York, London, San Francisco and Sydney — with a training replay paced by the original timestamps. Verifies that the flight record loses nothing, every office receives its stream **in order**, and logging never stalls an aircraft thread (0.041 ms worst case across 4,000 calls) |
| [replay_loop_demo](demos/replay_loop_demo.cpp) | `make demo-replay` | determinism: a scripted session over sockets, timers and cross-thread posts is journalled through the loop's dispatch tap, replayed into a *fresh* handler graph with no sockets, timers, threads or clock, and the digests match bit for bit — with a negative control that drops one event and asserts they then diverge |
| [bwt_dna_demo](demos/bwt_dna_demo.cpp) | `make demo-bwt` | the [parallel algorithms](#parallel-algorithms) composing into a real one: a Burrows-Wheeler transform over DNA, whose suffix array is prefix doubling — and each round is literally a `parallel_sort` followed by a prefix scan, where **the inclusive scan of the "these differ" flags *is* the new rank**. Round-trip verified exactly; the clustering BWT exists to create shows up as longest-run 8 → 9,790. Dependency-free, including of [base-encode-decode](https://github.com/saxonnicholls/base-encode-decode), whose 2-bit ACGT packing suggested the alphabet but is not linked |
| [persistent_index_demo](demos/text_index/persistent_index_demo.cpp) | `make demo-text-index` | a full-text index that is **built once and never rebuilt**: the BWT demo's parallel suffix array, written to [memory-mapped files](#memory-mapped-storage-mmap) with the text and a 2-byte prefix table. Building 8 million bases takes 2.5 s on 32 threads; every later run reopens the index in 0.3 ms (8,000×) and searches in about 2 µs, checked against a naive scan. A build killed in the middle resumes from its last completed round, and produces the same suffix array byte for byte. An index of other data, or one with a damaged header, is refused. Four reader processes search one copy in the page cache. `query PATTERN...` searches a kept index; `--file` indexes your own text. C++20 and POSIX |
| [remote_compute_demo](demos/remote_compute/remote_compute_demo.cpp) | `make demo-remote` | remote `std::async` / `std::invoke` on named machines, over this library's TCP and thread pools: kernels dispatched by a compile-time perfect hash, a field-wise binary wire format refused on a signature mismatch, mutual HMAC-SHA256 authentication, long jobs with progress and cancel, health pings, sessions that survive a reconnect, and UDP discovery. The self-test puts the client and every worker in one process on 127.0.0.1, so CI runs the whole protocol on one runner. C++20 and POSIX (the library stays C++17); [details below](#remote-execution-demo) |
| [tokenizer_bench](demos/tokenizer/tokenizer_bench.cpp) | `make bench-tokenizer` | byte-level BPE, the tokenizer of GPT-4 and its relatives, **token for token tiktoken's**: on GPT-4's vocabulary level with toktok, the fastest of the eleven encoders we raced, at 32 threads (1,922 MB/s) and on new text, second to it from 2 to 16 threads, and first on every measure with a vocabulary of your own. The split pattern written as code with an SSE2 fast path, a per-thread memo of short pieces, one long text cut at proved piece boundaries across [`parallel_for`](#parallel_for), on snicholls-core's merge. Checks every document against tiktoken before timing anything. C++20 (the library stays C++17); [details below](#bpe-tokenizer-demo) |
| [collective_demo](demos/collective_demo.cpp) | `make demo-collective` | [collectives over TCP](#collectives-over-tcp-netcollectivehpp) as data-parallel training uses them: four processes connect a full mesh, broadcast rank 0's weights and run five steps of allreduce and SGD; every rank checks every sum against the sequential rank-order reference, bit for bit, and the weights stay identical everywhere. `collective_demo rank R host:port,...` runs one rank of a real job. C++20 and POSIX |
| [eventual_demo](demos/eventual_demo.cpp) | `make demo-eventual` | [`eventual` and `nonblocking`](#eventual-and-nonblocking-concurrenteventualhpp) eight ways: three blocking functions composed in microseconds on a pool, on a `std::thread` per call and through `std::async`; a report built from three lookups that the wrapper runs side by side (194 ms where one after another is 400 ms); the same report when a lookup fails, where the functions after it are never called; a call waiting on a hundred others on a pool of one thread; and a report with 300 ms to finish and a lookup that takes 5 seconds, where the waiter is released at the deadline and the lookup sees its stop token; one example of every kind of callable; and snicholls-core's `overloaded`, `first_match` and combinators, with one sum composed six ways and the calls each makes on the pool counted; and `on_error`, `finally` and `attempt` on blocking code that opens a connection and throws half way, with every connection closed. It fails if an answer is wrong, something ran that should not have, or composing took the time of the work |
| [try_catch_finally_demo](demos/try_catch_finally_demo.cpp) | `make demo-try-catch-finally` | [`on_error`, `finally` and `attempt`](#catching-and-cleaning-up-on_error-finally-attempt) on blocking code that throws: a `try` block and a guard's destructor around a call that has not happened, which catch and guard nothing; eight things thrown (two families of exception, `std::bad_alloc`, an enum, an `int`) at five handlers, and which handler each reaches; a handler that translates, one that rethrows with a bare `throw;`, one that retries; `finally` once after a value, a failure, a handled failure, a handler that throws, a cancellation and a deadline; a transfer of three steps, any of which may fail, settled or given back from whatever state it was left in; an attempt nested in an attempt; a deadline caught and answered from a cache; snicholls-core's `result` errors handled by the same handlers, with `overloaded` and `nonblocking_overloaded`; and 3,000 calls at once failing five ways, each cleaned up exactly once. It fails if a failure reaches the wrong handler or clean-up runs other than once |
| [portfolio_table_demo](demos/portfolio_table_demo.cpp) | `make demo-portfolio-table` | [`concurrent_table`](#a-table-that-never-blocks-concurrentconcurrent_tablehpp) as a multi-currency portfolio: an FX matrix whose rows are arrays, where one tick is a row update and a column update at once; 2,000 positions with bid, ask, last, entry price, profit in the security's currency and the portfolio's, a hedge against a benchmark; a table by currency and a risk table that listen; quote and FX feeds as signals; what a listener is told, cell by cell; ticks a second and the latency of each update; column updates; a fetch merged while quotes arrive; and four quote threads, an FX thread, a hedge thread and a reader at once. It fails if an update is lost, a row is torn, or a table disagrees with the one it listens to |
| [lz_tree_demo](demos/lz_tree_demo.cpp) | `make demo-lz-tree` | one Lempel-Ziv (LZ78) tree of 24 MB of text built by up to 16 threads at once. The function that parses a fragment is an ordinary loop; [`nonblocking`](#eventual-and-nonblocking-concurrenteventualhpp) runs it on every fragment and merges the parts in pairs. Readers take no lock; two threads meet only when both add a branch to the same node at the same moment, which was 0.0003% to 0.004% of branches. On one thread it builds exactly the plain tree, at the plain tree's speed. It fails if a tree is wrong or threads met on more than 1% of branches |
| [hazard_pointer_demo](demos/hazard_pointer_demo.cpp) | `make demo-hazard` | [hazard pointers](#hazard-pointers-concurrenthazard_pointerhpp) eight ways, each with its throughput: a routing table replaced 5,000 times under four readers that never block; a pipeline of two lock-free queues and a buffer pool, held in a plain struct that is built in one place and moved to where it runs; the same workload with each thread reclaiming for itself and with a dedicated reclaimer thread; a hazard pointer made on one thread and handed to another; a session table (`lock_free_hash_map`) that grows from 16 buckets to 16,384 while four threads serve requests from it; one side of an order book (`harris_michael_list`) walked in price order while levels come and go; and settings behind `moveable_atomic_unique_ptr` and `moveable_atomic_shared_ptr`, read by four threads while two replace them; and a timer queue (`lock_free_skip_list`) that four threads schedule into and cancel from while one fires whatever is due next. It fails if a reader sees a freed table, a job is lost or repeated, a session or a price level that should be there is missed, or anything retired is left unreclaimed |
| [time_master_demo](demos/time_master_demo.cpp) | `make demo-timemaster` | a production periodic-event scheduler (TimeMaster) rebuilt on [`event_loop`](#event_loop) in ~60 lines: closures at intervals, add-while-running from any thread, cancel by id, drift-free *and* burst-free cadence asserted, teardown measured in microseconds — and the whole scheduler is a moveable value, which its Boost.Asio ancestor never was |

### Remote execution demo

```cpp
r::worker<kernels> w(key, "pi-3", "0.0.0.0", 7400);      // on the far machine
r::cluster<kernels> c(key);                               // here
c.add("pi-3", "pi-3.local", 7400);                        // or c.discover(): UDP multicast beacons
auto f   = c.async(r::on{"pi-3"}, price_chunk, spec, 0, 1'000'000);   // a std::future
auto job = c.submit(r::any{}, long_price, spec, 400'000'000);         // progress(), cancel(), health
int  n   = c.invoke(r::on{"pi-3"}, add, 40, 2);                       // remote std::invoke
```

Only functions registered in a compile-time `kernel_set` can be called - never arbitrary code - and both ends must hold the same 32-byte key. `make demo-remote` runs the self-test; to use real machines, `remote_compute_demo keygen`, copy `~/.snicholls_remote_key` to each, then `remote_compute_demo worker <name>` there and `remote_compute_demo run` here. Messages are authenticated but **not encrypted**: on a network you do not trust, bind workers to 127.0.0.1 and reach them through an SSH tunnel. `make bench-remote` splits a remote call's cost layer by layer; on loopback the full call is about 82 µs, and across a LAN the network is over 90% of it. It is a demo, not library API: the wire format belongs with the other codecs in base-encode-decode, and SHA-256 too, when this becomes a component.

### BPE tokenizer demo

A byte-level BPE encoder, the kind GPT-4, LLaMA 3 and nanochat tokenize with, that gives **exactly tiktoken's tokens**. We raced it against eleven other open-source encoders on 12.3 MB of Python source (778 files), on a Xeon W-3245 (16 cores, 32 threads), 2026-11-11: every encoder's tokens checked against tiktoken's on every document, five full passes, each cell the best of the five (the machine was shared, and the slow passes are the ones something else interfered with), every timing itself the best of five repetitions. MB/s on GPT-4's vocabulary, cl100k_base:

| cl100k_base | 1 thread | 1 thread, cold | 2 threads | 8 | 16 | **32** |
|---|---:|---:|---:|---:|---:|---:|
| **this demo** | 181 | **116** | 169 | 891 | 1,281 | **1,922** |
| [toktok-rs](https://docs.rs/toktok-rs) 0.3.0 (Rust) | **220** | **120** | **432** | **1,269** | **1,739** | **1,887** |
| [splintr](https://crates.io/crates/splintr) 0.22.2 (Rust) | 112 | 71 | 215 | 809 | 1,432 | 1,315 |
| [quicktok](https://github.com/dmatth1/quicktok) 0.4.0 (C++) | 90 | — | 182 | 704 | 1,037 | 1,151 |
| [tiktoken](https://crates.io/crates/tiktoken) 4.1.2 (goliajp, Rust) | 76 | 72 | 134 | 419 | 669 | 734 |
| [TokenDagger](https://github.com/M4THYOU/TokenDagger) 0.1.1 (C++) | 14.7 | — | 30 | 109 | 163 | 157 |
| [bpe-openai](https://github.com/github/rust-gems) 0.3.2 (Rust) | 15.9 | 15.9 | 26 | 80 | 120 | 153 |
| [tiktoken-rs](https://github.com/zurawiki/tiktoken-rs) 0.12.1 (Rust) | 11.1 | 11.1 | 12.6 | 36 | 44 | 51 |
| [kitoken](https://github.com/Systemcluster/kitoken) 0.11.1 (Rust) | 5.2 | 5.1 | 8.1 | 26 | 41 | 46 |
| [tiktoken](https://github.com/openai/tiktoken) 0.14.0 (from Python) | 9.4 | — | 11.5 | 35 | 38 | 41 |
| [HF tokenizers](https://github.com/huggingface/tokenizers) 0.23.2 (Rust, `Xenova/gpt-4`) | 1.5 | 1.5 | 2.8 | 8.6 | 9.2 | 9.5 |

"1 thread" is each encoder's own single-text call over the documents, best of five; "cold" is the first of those five, before any cache an encoder keeps has seen the corpus, which is what one pass over new text costs. toktok keeps a large per-thread memo of pieces, and warm it is ahead on one thread; on new text the two are level. The thread columns are each encoder's own batch call (or rayon over documents for those without one). [tokie](https://crates.io/crates/tokie) 0.1.4 was also raced and is left out: its single-text call cuts any document of 64 KB or more across every core and gives wrong tokens on 38 of them.

What this demo does that none of the others do is spread **one** text across every core: the 12.3 MB corpus as a single text runs at **1,697 MB/s** on 32 threads with exactly its serial tokens, where every other encoder here takes one text on one thread.

With a vocabulary of your own - 32,768 tokens trained by [rustbpe](https://github.com/karpathy/rustbpe), loaded from its raw ranks with its own split pattern - it is first on every measure: 194 MB/s on one thread (128 cold) and **2,158 MB/s** on 32, against splintr's 39 and 487, TokenDagger's 21 and 221, and tiktoken-rs's 13.9 and 60. toktok, quicktok, bpe-openai and goliajp's tiktoken ship their vocabularies built in and cannot load one. The full tables are in [docs/bpe_throughput.html](docs/bpe_throughput.html).

Where the speed comes from, in order of what it bought:

- **The split pattern as code.** tiktoken spends most of its time in a regex engine. The cl100k and GPT-4 patterns are short and fixed, so [split.hpp](demos/tokenizer/tok/split.hpp) writes them out. On ASCII, every decision the pattern makes is a function of one byte's kind, so the first byte is classified once through a 256-entry table and runs of letters, spaces and punctuation are measured 16 bytes at a time with SSE2; the moment a decision would depend on a non-ASCII character, the piece is finished by the character-by-character code it replaced, which stays as the reference. `split_check` compares the two at every position of the corpus and of 300,000 adversarial texts; it runs first in `make bench-tokenizer`. The split runs at about 420 MB/s on one thread.
- **A memo of short pieces.** 99% of pieces are 15 bytes or fewer, and this corpus has only 63,000 distinct ones. Each thread keeps a 4 MB table of them with their tokens - a key of two overlapping 8-byte words and the length, built without reading past the piece, so it is exact and clean under AddressSanitizer - and a piece seen before never touches the vocabulary. One- and two-byte pieces, a third of all, are answered from tables built from the vocabulary when the encoder is made. The idea is toktok's.
- **Everything on the path inlined.** Forcing the splitter and the per-piece code inline into the encode loop bought more than any data structure: as calls, their live values went through memory.
- **One text across every core.** A long text is cut where the whole-text split is *proved* to start a piece (an ASCII letter then an ASCII non-letter, or a newline then non-whitespace; the proof is beside `find_boundary`), and the chunks go to [`parallel_for`](#parallel_for) with a grain of one, claimed from a shared cursor on the work-stealing pool.
- **The merge**, for the 7% of pieces that are not one token, is snicholls-core's `bpe_encode_piece`, tiktoken's `byte_pair_merge` step for step, allocation-free and `constexpr`, behind a 4 MB per-thread cache of merged pieces. Pieces of 1 KB or more take an O(n log n) heap merge with the same tokens (in core from 0.6.1), about 100× faster than the quadratic one at 128 KB.

Where it is still behind, and why: from 2 to 16 threads toktok is 1.4-2.6× faster. At 2 threads the gap is ours to close: "2 threads" is one worker plus the calling thread, and `parallel_for` treats a one-worker pool as serial (the rule that keeps `inline_task_pool` deterministic), so the worker sits idle. Warm on one thread toktok's memo, larger and keyed with a single masked load, is 1.2× ahead.

To reproduce: `python scripts/tokenizer/prepare.py build/tokdata` (needs `pip install tiktoken rustbpe`) writes the corpus, both vocabularies and tiktoken's tokens, then `make bench-tokenizer`. The comparison is [scripts/tokenizer/run_comparison.sh](scripts/tokenizer/run_comparison.sh), one pass over every encoder ([rust_baselines](scripts/tokenizer/rust_baselines), [cpp_baselines](scripts/tokenizer/cpp_baselines), [compare_python_libs.py](scripts/tokenizer/compare_python_libs.py)), and [best_of_passes.py](scripts/tokenizer/best_of_passes.py) for the table; this demo was built with `-march=native` like the Rust baselines (`-C target-cpu=native`).

What the numbers are not: one corpus, mostly code, on one machine. Only the cl100k and GPT-4 split patterns are supported, not o200k's, and not special tokens. It is a demo, not library API.

For the pcap demo, bring your own data — `./build/pcap_replay_demo capture.pcap` — or capture live traffic with [scripts/capture_pcap.sh](scripts/capture_pcap.sh), which auto-detects your default interface (`en0` on macOS, `eth0`-style on Linux), runs `sudo tcpdump -s 0 -w`, and prints the replay command. Public capture files to experiment with are indexed at [netresec.com/?page=PcapFiles](https://www.netresec.com/?page=PcapFiles) — note that many are pcapng or gzipped, and the reader takes classic pcap, so convert first: `tcpdump -r in.pcapng -w out.pcap`. Without any file, the demo synthesises a capture, so it always runs.

**What the BWT demo measures**, since it is the one demo whose number is about this library rather than about the demo (`--bases N` to reproduce):

| bases | serial | parallel (32 threads) | speedup |
|---:|---:|---:|---:|
| 100,000 | 27.6 ms | 9.9 ms | 2.79× |
| 400,000 | 138.7 ms | 38.9 ms | 3.57× |
| 1,600,000 | 791.0 ms | 177.0 ms | 4.47× |
| 6,400,000 | 6,902.9 ms | 1,517.9 ms | **4.55×** |

It climbs as per-round overhead amortises, then plateaus on [`parallel_sort`](#parallel-algorithms)'s own measured ceiling of 4.7× — which is what log2(n) synchronising rounds predict, and the prediction was written into the demo before it was measured.

Two things that number is **not**. The serial baseline is the *same code path with a one-worker pool*, so this measures what parallelism buys this implementation, not that it beats a serial BWT. And it doesn't: prefix doubling is O(n log²n), while `libdivsufsort` and SA-IS are O(n) and would beat this baseline single-threaded before any parallelism enters. It is 4.55× faster than itself. The demo exists to show the primitives composing with an honest number attached, not to compete with specialised suffix-array libraries.

## thread_pool

A pure-virtual `task_pool` interface — the point is *comparison*: good thread pools are rare, and the design choices (one shared queue vs. sharded vs. lock-free hand-off; block vs. spin) are hard to weigh without a common surface. Three implementations, each built visibly from this library's own primitives, span the spectrum:

```cpp
snicholls::mutex_task_pool         pool{4};   // one synchronized_waitable queue — the honest baseline
snicholls::sharded_task_pool       pool{4};   // K queues, round-robin — one hot lock becomes K cool ones
snicholls::dispatch_task_pool      pool{4};   // one lock-free circular_buffer per worker (single-dispatcher)
snicholls::mpmc_task_pool          pool{4};   // one shared lock-free MPMC queue — general submit-anywhere
snicholls::work_stealing_task_pool pool{4};   // per-worker Chase-Lev deques + stealing — best for fork-join

pool.submit([] { /* work */ });
auto fut = snicholls::async(pool, [] { return 42; });   // result-returning, over any pool
pool.wait_idle();
```

Each is built visibly from the library's own parts. `dispatch_task_pool` is where the SPSC `circular_buffer` fits — its **single-dispatcher** contract (submit from one thread) is the deterministic feed-handler pattern, named honestly rather than hidden behind a submission lock. `mpmc_task_pool` is the general submit-anywhere pool, built on the lock-free [`mpmc_queue`](#the-types). `work_stealing_task_pool` is the design that competes with the incumbents on load balance: each worker owns a Chase-Lev deque (a task that spawns work pushes to its own hot deque), a shared `mpmc_queue` absorbs external submissions, and idle workers steal from random victims — with an inline-on-saturation policy so a fork-join can never deadlock. Pools are moveable (heap core, disruptor-style); polymorphic users hold them through `std::unique_ptr<task_pool>`.

We do **not** claim to beat the work-stealing greats (Taskflow, TBB, Tokio) — they have years of hardening. What we add is narrow and real: pools composed from the toolkit, moveable handles, a bounded lock-free MPMC queue and a Chase-Lev deque as reusable components, dependency-free, and a level comparison harness. It also completes the [taskflow demo](#demos)'s story — *static* graphs need no pool; *dynamic* submission is where a pool earns its place.

The two lock-free building blocks stand alone too: `mpmc_queue<T>` is a bounded Vyukov MPMC ring (moveable when quiescent), and `work_stealing_deque<T>` is a bounded Chase-Lev deque with the memory-model-verified orderings from Le et al. (2013).

### Concrete pool or `task_pool&`: the concept and the interface

Every pool can be used two ways, and the call site picks:

```cpp
snicholls::work_stealing_task_pool pool;

snicholls::parallel_for(pool, 0, n, body);          // the concrete type: direct calls
pool.submit([big_capture] { /* ... */ });           // the callable goes into the pool as it is

snicholls::task_pool& any = pool;                   // a pool chosen at run time, held by pointer
snicholls::parallel_for(any, 0, n, body);           // the same algorithm, virtual calls
any.submit([big_capture] { /* ... */ });            // wrapped in a std::function, as before
```

**The interface stays.** Many uses need a pool that can be passed around by pointer or reference, behind one type, with the implementation chosen somewhere else; a template parameter cannot do that, and the concept below is an addition, not a replacement. `task_pool` (`interfaces/task_pool.hpp`) is still how a pool is held when the choice is made at run time: `task_group` and `task_graph` keep a `task_pool*`, a service can take a `std::unique_ptr<task_pool>` from configuration, and the comparison harness swaps implementations behind it. Nothing that took a `task_pool&` changed.

**Its concept twin is new.** `concepts/task_pool.hpp` states the interface's members as a concept, `task_pool_like`: `submit(task)`, `wait_idle()`, and `worker_count() const noexcept`, with their exact types, `const` and `noexcept`. This is the pattern our other libraries use for an interface that has to serve both static and dynamic code: one header per interface under `concepts/`, mirroring `interfaces/`, holding

- the concept (`task_pool_like<P>`);
- an adapter (`task_pool_adapter<Impl>`) that implements the interface by forwarding to anything that satisfies the concept, held by value or, with `Impl` a reference, as a non-owning view, so a type that is only `task_pool_like` can still be handed to code that holds a `task_pool*`;
- a `static_assert` that the interface satisfies its own concept, so a member changed on one side and not the other fails to compile instead of drifting.

`parallel_for`, `parallel_for_each`, `parallel_reduce`, the scans, the sorts and `async` are now templates over any `task_pool_like` pool. Handed a concrete pool, they call it directly (every pool is `final`, so nothing is virtual); handed a `task_pool&`, they call through the vtable exactly as they did when they took one. One algorithm serves both, and the pool type is deduced, so no call site changed.

**`submit(F&&)` where it pays.** A virtual function cannot be a template, so the interface's `submit` must take a `std::function<void()>`. That costs a type-erased call on every task, and a heap allocation whenever the capture outgrows `std::function`'s small buffer (16 to 24 bytes, depending on the standard library). A concrete pool can do better *if it can store the callable more cheaply than a `std::function`*, and two can: `inline_task_pool` just calls it, and `work_stealing_task_pool`, whose tasks were already heap nodes, now allocates one node that holds the callable itself and runs it with one virtual call. Both have a `submit(F&&)` beside their `submit(task)` override, constrained by a second concept, `pool_task` (callable with no arguments, movable into the pool). Called on the concrete pool, overload resolution picks the template; called through `task_pool&`, only the override is visible. A side effect: the concrete path accepts move-only callables, a lambda owning a `std::unique_ptr` for instance, which no `std::function` can hold.

The other three pools keep only `submit(task)`, deliberately. Their queues (`synchronized_waitable<std::deque>`, `circular_buffer`, `mpmc_queue`) hold tasks *by value*, and a queue of values needs one type, so a template `submit` would build the very same `std::function` and gain nothing. Doing better there means changing what the queue stores (a small-buffer move-only task, or nodes as work-stealing does) and is a separate decision for each pool, not part of this one.

**C++17 still builds.** ts-moveables' minimum is C++17, so the constraints are spelled through two macros. `template <TS_MOVEABLES_TASK_POOL Pool>` is `template <task_pool_like Pool>` under C++20 and `template <typename Pool>` under C++17, where the algorithm checks the C++17 trait `is_task_pool_like_v` in a `static_assert` instead; `TS_MOVEABLES_POOL_TASK_TEMPLATE(F)` is `template <pool_task F>` or the equivalent `enable_if`. `TS_MOVEABLES_HAS_CONCEPTS` is 1 when both the language feature (`__cpp_concepts`) and the library one (`__cpp_lib_concepts`, from `<version>`) are there. The tests check the trait under both standards and the concepts under C++20.

**What it buys, measured.** `make bench-pool-dispatch` (`benchmarks/pool_dispatch.cpp`) runs the same pool and the same work both ways, its dynamic type hidden behind a volatile function pointer so the compiler cannot devirtualise the `task_pool&`. The two paths are interleaved rep by rep, alternating which goes first: measured one after the other on a loaded machine, whichever ran second looked up to 24% faster, which is an artefact, not dispatch. Best of 15, ns per call, an 8-core Intel iMac (macOS 13, Apple clang 14, `-O3`), 7 workers, 2026-11-11, two runs that agree:

| pool | `parallel_for` over 4096 ints | submit, 8-byte capture | submit, 48-byte capture |
|---|---|---|---|
| `work_stealing_task_pool` | 7,693 vs 7,911 (1.03×) | 134 vs 140 (1.04×) | **143 vs 240 (1.68×)** |
| `inline_task_pool` | 271 vs 274 (1.01×) | **4.1 vs 7.3 (1.78×)** | **5.7 vs 46.8 (8.2×)** |
| `mpmc_task_pool` | 1.00× | 1.01× | 1.00× |
| `sharded_task_pool` | 0.99× | 1.01× | 0.99× |
| `mutex_task_pool` | 1.00× | 1.01× | 1.00× |

Concrete first, `task_pool&` second; a ratio above 1 is what the interface costs. Three readings:

- **The virtual call itself is close to free.** Where the two paths store the same `std::function` (the three by-value pools, and work-stealing with a capture that fits the small buffer) they are within a few percent. A task's cost is its allocation, its atomics and, for the condition-variable pools, the wakeup; one indirect call does not show next to those.
- **Type erasure is what costs, and the template `submit` removes it.** Past the small buffer, `std::function` allocates, and the work-stealing pool used to allocate its node as well: two allocations per task where the template path makes one, hence 1.7×. The inline pool has no queue to hide anything, so there the wrapper is nearly all of it: 8× with the large capture.
- **`parallel_for` barely notices either way.** It submits one task per worker, not one per element or per chunk, and spends the rest of its time claiming chunks from an atomic cursor, so its dispatch is paid a handful of times per call.

So: take the concrete pool when you have it, and submit to it directly when tasks are small and many; hold a `task_pool&` when the choice belongs to configuration, and lose nothing measurable in the parallel algorithms for doing so.

The roadmap and the reasoning behind every component — including the non-goals and what was deliberately *not* built — live in [FUTURE_DIRECTIONS.md](FUTURE_DIRECTIONS.md). Nearly all of it has shipped: disruptor phase 2 (multi-producer), the event loop, and §8 phases 1–4 of the HTTP server — TLS on two backends, WebSocket with `permessage-deflate`, and HTTP/2. What remains is **QUIC and HTTP/3** (§8 phase 5, and the plan there is explicitly to *wrap* a QUIC library rather than write one), the **event loop's phase 2 comforts** (POSIX signals as emissions, a Windows `WSAPoll` backend), and the **two-machine head-to-head** against nginx, which needs hardware rather than code.

## parallel_for

The pools answer "run this somewhere". This answers the question asked more often — *run this loop across the cores I have, and come back when it's done*:

```cpp
snicholls::work_stealing_task_pool pool;

snicholls::parallel_for(pool, 0, n, [&](int i) { out[i] = f(in[i]); });
snicholls::parallel_for_each(pool, v.begin(), v.end(), [](auto& x) { x *= 2; });
```

Both block until every element is done and rethrow the first exception a body threw once the rest have settled. They take any pool that models [`task_pool_like`](#concrete-pool-or-task_pool-the-concept-and-the-interface), so the same loop runs on any of the five pools, or on a `task_pool&` chosen at run time, and a benchmark can swap between them without touching the call.

Two decisions carry it, and neither is the obvious one.

**The range is cut into many more chunks than there are workers, and workers claim them from a shared cursor.** The obvious design — one slice per worker — is only correct when every element costs the same, which is exactly the assumption that fails: one slice lands on the expensive rows and everyone else idles. Claiming means the imbalance costs one chunk, not one slice.

**The calling thread runs chunks too, and that is what makes the call safe to nest.** A `parallel_for` invoked from inside a pool task occupies a worker while it waits; if it waited passively and every worker did the same, no thread would be left to run the work they are all waiting on. Because the caller drains the same cursor it can finish the range alone, so nested calls degrade to serial rather than stopping. That is verified by a negative control: with caller participation removed, the nested test deadlocks.

`grain_size` defaults to roughly four chunks per worker — raise it when the body is tiny, lower it when its cost varies a lot. `parallel_for_each` requires random-access iterators, deliberately: chunking a `std::list` would spend more time seeking than working, and refusing is more honest than looking like a performance bug in the caller's code.

There is **no global pool and no implicit parallelism** — you pass the pool you want, because a library that quietly spawns threads is one you cannot put inside someone else's thread budget.

**Measured** (`make bench-parallel`, 32-thread x86-64, macOS):

| body | serial | best parallel | speedup | what stops it |
|---|---|---|---|---|
| compute-bound (1M elements, 12 transcendental ops) | 128.9 ms | 7.6 ms @ 32 | **17.1×** | SMT siblings past 16 — efficiency 96% at 8, 53% at 32 |
| memory-bound (16M elements, one multiply-add) | 29.0 ms | 5.1 ms @ 16 | **5.7×** (~79 GB/s) | DRAM bandwidth — cores do not add any |

The second row is the one worth publishing. A streaming body stops scaling long before it runs out of threads, and a benchmark that only showed the first row would be advertising. Efficiency above 100% at 2–4 workers is cache residency, not magic: each worker's slice fits a private cache level the whole array did not.

The parallel call pays for itself from roughly **128 elements** of a non-trivial body and loses below that — the crossover is printed too, because it is the number a caller actually needs. The default grain lands within 5% of the best hand-picked value; grain 1 is 10× worse.

## task_group

Fork/join over any pool — the shape most divide-and-conquer code actually wants:

```cpp
snicholls::task_group g(pool);
g.run([&] { left  = solve(a); });
g.run([&] { right = solve(b); });
g.wait();                            // both done, or the first throw rethrown here
```

Exceptions are collected, not lost: the first one is rethrown from `wait()` after every other task has finished. The destructor waits, because every task captures the caller's frame and returning from it early is a dangling reference, not a race you might get away with — a forgotten `wait()` should stall visibly rather than corrupt quietly.

**The waiting thread runs tasks too**, and that is what makes a group safe to nest. A group waited on from inside a pool task occupies a worker; if every worker did that, no thread would be left to run what they are all waiting for. So `run()` keeps the closure in the group as well as offering it to the pool, exactly one of the two executes it, and `wait()` runs whatever nobody started. Nested groups degrade to serial instead of deadlocking — tested on a deliberately two-worker pool.

## task_graph

A dependency graph, executed level by level:

```cpp
snicholls::task_graph g(pool);
const auto fetch = g.add([&] { data = fetch_it(); });
const auto parse = g.add([&] { tree = parse(data); });
g.precede(fetch, parse);
g.run();
```

`precede` is spelled the way [stl-topological-sorting](https://github.com/saxonnicholls/stl-topological-sorting) spells it, because it's the same relation.

**It answers a different question from a topological sort.** A sequential topo sort answers *in what order may these run?* and returns one linearisation. This returns **levels** — antichains, where every node has its dependencies satisfied by earlier levels and none by its neighbours, so the whole level runs at once. That set is the useful product; the linear order is a by-product of concatenating the levels. If a linear order is all you want, a sequential sort is the better tool.

**The ceiling is a property of the graph, not the machine**, which is why `depth()` and `width()` are public:

- **`width()`** — the largest level, i.e. the most parallelism that exists. Eight cores don't help a graph whose widest level is three.
- **`depth()`** — the number of levels, i.e. the critical path. A hard serial floor: a 10,000-node chain has depth 10,000 and width 1, and runs at exactly serial speed on any number of cores.

Every level also pays a join, so a deep narrow graph can finish *slower* than running it on one thread. Those two numbers are what explain a disappointing speedup; a benchmark reporting speedup without them isn't reporting anything. Cycles are refused loudly, with a count of how many nodes are stuck.

This is deliberately **not** a graph library — no traversal, no shortest path, no components. Just enough to say what can run together, and a runner that does it.

## Parallel algorithms

Built on the same chunk engine as [`parallel_for`](#parallel_for), so they inherit its claiming, its exception handling and its caller-participates nesting safety.

```cpp
double total = parallel_reduce(pool, 0, n, 0.0,
                               [&](int i) { return v[i] * w[i]; },   // map
                               std::plus<double>{});                 // reduce

parallel_inclusive_scan(pool, v.begin(), v.end(), out.begin(), 0.0, std::plus<double>{});
parallel_sort(pool, v.begin(), v.end());
parallel_stable_sort(pool, v.begin(), v.end(), std::greater<>{});
```

`parallel_reduce` **is** map-reduce — the `map` is the transform — which is why there's no separate `parallel_map_reduce`.

**Its result is deterministic**, and that's the decision worth knowing about. Each chunk folds locally, then the per-chunk results fold **in chunk order, never completion order**, so the answer doesn't depend on how the scheduler interleaved the work and a floating-point sum is reproducible run to run. Completion-ordered reduction is the obvious implementation, and what TBB's `parallel_reduce` does by default; it's also how a total that won't reconcile ends up in a support ticket. Verified bit-identical across 50 runs. A useful consequence: `reduce` must be **associative but need not be commutative**, so string concatenation and matrix products are safe here.

**Measured** (`make bench-parallel`, 32 threads, 8M elements):

| algorithm | serial | parallel | speedup | ceiling |
|---|---|---|---|---|
| `parallel_reduce` (sum) | 9.6 ms | 0.61 ms | **15.7×** | one pass — scales like `parallel_for` |
| `parallel_inclusive_scan` | 11.1 ms | 2.4 ms | **4.6×** | traverses the data **twice** |
| `parallel_sort` (int) | 356.5 ms | 75.3 ms | **4.7×** | each merge round halves parallelism |

The last two columns are the honest part. A scan does two passes where the serial version does one, so it starts a factor behind and needs cores to climb back. A sort loses half its parallelism every merge round — the final round is a single merge on one thread. Neither reaches the core count, and neither should be expected to.

## constexpr_for

Compile-time unrolling, from [snicholls-core](https://github.com/saxonnicholls/core): `#include <snicholls/core/constexpr_for.hpp>`. It moved there in 1.4.0 with the code unchanged; `utils/constexpr_for.hpp` still works, forwards to core's header, and is deprecated. The umbrella `ts_moveables.hpp` and the single headers include it for you.

```cpp
constexpr_for<0, 4>      ([&](auto I) { use<I.value>(); });        // fully unrolled
constexpr_for<0, 10, 2>  ([&](auto I) { even(I); });               // with a step
constexpr_for<10, 0, -1> ([&](auto I) { down(I); });               // backwards
constexpr_for<0, 3>      (f, a, b);                                // f(I, a, b)
constexpr_nest<2, 3, 4>  ([&](auto I, auto J, auto K) { ... });    // nested, any depth
unrolled_for<4>(0, n, [&](std::size_t i) { out[i] = g(in[i]); });  // run-time range
```

The body is handed `std::integral_constant`, not a bare value, and **that is the point**: a function parameter is never a constant expression, so a body taking `std::size_t i` cannot write `std::get<i>(tuple)` or use `i` as a template argument — which is usually the whole reason to unroll by hand. `I.value` is a constant expression; `I` still converts implicitly, so ordinary arithmetic keeps working.

It expands an `index_sequence` through a fold rather than recursing. The recursive spelling instantiates one template per iteration, so template depth grows with the count and meets the compiler's instantiation limit a few hundred iterations in; the fold is depth 1 at any count. C++17 throughout.

**On unrolling as a speed tool, be sceptical.** The benchmark prints hand-unrolled against not, and the answer is a **3.4% spread across factors 1–16** — noise. At `-O2` the compiler already unrolled that loop. `constexpr_for` earns its place where no compiler unroll can help: bodies that must be *instantiated* per index.

## event_loop

Most event loops age you. The failure modes have not changed in thirty years: a handler fires after its object died, a cross-thread mutation races the poll, a timer drifts — or your laptop wakes from sleep and four hundred "periodic" ticks fire in a burst — teardown deadlocks on a lost wakeup, and none of it reproduces in a debugger. The incumbents don't help much: Asio is the powerful everything-machine (famously baroque — io_context, strands, work guards, and an asynchronous model or three before your first socket); libuv and libevent are C, so lifetime management is baton-passing by hand; Qt's loop is welded to QObject and a meta-compiler; and C++26 standardised `std::execution` but standard IO integration didn't land. Between the giants and the hand-rolled `poll()` loop, most C++ programs still run on a callback and a prayer.

`event_loop` is a small, typed POSIX reactor — epoll on Linux, kqueue on macOS/BSD, `poll()` fallback — built visibly from this library's own parts, with each classic failure addressed *by construction*:

```cpp
snicholls::event_loop loop;

auto w = loop.watch(fd, snicholls::fd_interest::read);
auto c = w.on_readable().connect([&] { /* drain fd */ });   // a signal, not a raw callback

auto t = loop.every(10ms);                                  // drift-free periodic
auto ct = t.on_fire().connect([&] { /* tick */ });

loop.post([&] { /* runs on the loop thread — callable from any thread */ });
loop.run();                                                 // stop() from anywhere
```

- **Use-after-free** — dispatch is [`moveable_signal`](#moveable_signal): let the `scoped_connection` die and the handler can never fire again; slots can be `weak_ptr`-tracked so a dead object silently unsubscribes. The #1 event-loop bug class is closed structurally, not by documentation.
- **Cross-thread races** — the loop has a single-thread contract and *enforces* it: touching watches or timers from a foreign thread while the loop runs throws `std::logic_error` instead of racing. `post()` is the one sanctioned door in, backed by the lock-free `mpmc_queue` and a self-pipe, so cross-thread wakeups are never lost. `stop()` and `timer::cancel()` are safe from any thread.
- **Reentrancy** — handlers may create and destroy watches and timers mid-dispatch; the classic corruption case is a unit test here, not a footnote.
- **Timer drift and bursts** — periodic timers reschedule from the *previous deadline* (no cumulative drift) but clamp to now after a stall, so the wake-from-sleep burst is one tick, not four hundred.
- **Teardown** — destroying a watch from a foreign thread marshals itself through `post()`; `run()` keeps the core alive, so handles can be dropped while the loop runs and it winds down cleanly on `stop()`.
- **Irreproducibility** — `on_dispatch()` announces every delivery (task, timer, fd event), and `make demo-replay` shows what that is worth: a scripted session over sockets, timers and cross-thread posts is journalled, replayed into a *fresh* handler graph with no sockets, timers, threads or clock, and the digests match bit for bit. There is a negative control that drops exactly one event and asserts the digests then diverge — a replay test that cannot fail proves nothing. Event-driven bugs are the ones that do not reproduce; "it happened once on Tuesday under load" is not a report you can act on, and a journal that replays deterministically is.

And the library's signature applies where nobody else has it: watches, timers, and the loop handle are all moveable (heap-stable core — libuv handles are pinned, Asio objects are entangled with their `io_context`). An `fd_watch` can be a plain member of a session object that lives in a `std::vector`; the rule of zero holds.

The economics are why elegance is affordable here, and `make bench-dispatch` measures it rather than asserting it: against a raw `epoll`/`kqueue` loop calling a plain function, typed signal dispatch costs about **90 ns per event on syscalls costing ~1.5 µs — roughly 6%** (an 8-core Intel iMac; it was ~114 ns before 1.6.0 made an emit with no slots return without taking the signal's lock). Not free, which is what an earlier draft of this paragraph claimed; small. What that buys is the entire bug class in the list above — lifetime safety, ordered dispatch, reentrancy, RAII teardown, and a replayable journal — for a tenth of what the kernel already charges you. Contrast the [queue head-to-head](#head-to-head-vs-moodycamel), where there is no syscall to hide behind and every nanosecond showed.

The honest boundary: that ratio holds because the workload is syscall-dominated, which readiness-driven IO inherently is. A loop that batches many events per syscall would see the abstraction take a larger share.

Phase 1 is POSIX-only and says so: on Windows the header self-disables (`SNICHOLLS_HAS_EVENT_LOOP` is 0) rather than shipping a pretend port — IOCP is a *proactor*, a structurally different model, and bridging the two badly is precisely how loops get baroque. For IOCP-grade Windows IO, use Asio; that's the same honesty as the moodycamel section. The remaining phases are in [FUTURE_DIRECTIONS.md](FUTURE_DIRECTIONS.md).

## time_master

The legendary TimeMaster — a workhorse through decades of trading — rebuilt on the [event loop](#event_loop). Register closures at intervals, call `run()`, and the right things happen at the right times:

```cpp
snicholls::time_master tm;
tm.add_event(1000ms, [] { heartbeat(); });          // periodic
tm.add_once(5s,      [] { warm_up_done(); });       // one-shot
const auto id = tm.add_event(50ms, [] { poll(); });
tm.cancel(id);                                      // from any thread, while running
tm.run();                                           // stop() from anywhere
```

Its Boost.Asio ancestor carried the scars of its era, and each one is now closed by construction rather than by hope:

- **The scheduler is a value.** Heap-stable core, so a fully wired `time_master` can be built in a factory, parked in a `std::vector`, and moved into an engine. `io_context` is immovable, so the original was welded to wherever it was constructed.
- **No raw `this` in a handler.** Events are signal slots with RAII connections; cancelling one cannot leave a dangling callback behind.
- **Drift-free *and* burst-free.** Periodic events reschedule from the previous deadline so they never drift — but clamp to now after a stall, so waking a laptop from sleep produces one tick rather than four hundred queued catch-up ticks. The original's `expires_at() + interval` was drift-free and burst-prone; the demo asserts both properties rather than claiming them.
- **Open while running.** Events are added and cancelled from any thread mid-run, marshalled through the loop's `post()`. The original's add-then-run was a fixed menu, and it could only stop the world.
- **Teardown is immediate** — measured at ~0.06 ms. The original's destructor called `io.stop()` and then slept for a hard-coded second, hoping the loop had noticed.

`make demo-timemaster` runs the original's own test at 1/100th the intervals and verifies every claim above.

## websocket

RFC 6455, as a **protocol delegate swapped onto a live connection**. A WebSocket *is* an HTTP connection that changed protocol mid-flight, so that is exactly what happens — `responder::upgrade()` hands the socket over and a `websocket_protocol` owns every byte after. Nothing in the server had to learn what a WebSocket is:

```cpp
srv.get("/chat", snicholls::http::websocket_route([](auto ws) {
    auto c = ws.on_message().connect([ws = ws.share()](const auto& m) {
        ws.send_text("echo: " + m.data);
    });
    ws.keep(std::move(c));
}));
```

**Graded by [Autobahn|Testsuite](https://github.com/crossbario/autobahn-testsuite) `25.10.1`, the external RFC 6455 conformance suite — `make autobahn`:**

| Result | Cases |
|---|---|
| OK | 510 |
| NON-STRICT (accepted) | 4 |
| INFORMATIONAL | 3 |
| UNIMPLEMENTED | 0 |
| **FAILED** | **0** |
| **Total** | **517** |

That is the whole suite, including groups 12 and 13 — `permessage-deflate` compression, all 216 cases. The 4 NON-STRICT are UTF-8 cases where we validate the *assembled* message rather than closing mid-fragment the instant a bad byte appears; Autobahn accepts both, and validating the whole message is what makes multi-byte sequences split across frames come out right.

Finding the bugs took the suite doing its job. It caught that we echoed back *invalid* close codes (1004, 1005, 1006, 2000 …) instead of rejecting them with 1002 — precisely the class of defect a hand-written suite cannot find, because the tests and the implementation share the author's assumption.

**Compression is a third delegate axis** ([`http/websocket_deflate.hpp`](TSMoveables/http/websocket_deflate.hpp), opt-in, needs zlib). Transport decides how bytes arrive, protocol decides what they mean, and an extension transforms the message payload — and it needed no new machinery, because RFC 7692 is a byte transformer with negotiated state, the same shape as the TLS engine:

```cpp
snicholls::http::ws_config ws;
ws.extension_factory = snicholls::http::deflate_factory();   // per connection
srv.get("/chat", snicholls::http::websocket_route(on_open, ws));
```

Context takeover, both `no_context_takeover` flags and both window-bits parameters are negotiated per connection. A `server_max_window_bits` of 8 is **declined** rather than silently widened to 9 — zlib cannot do a raw 8-bit window, and claiming 8 while using 9 would be an interop lie. There is a decompression-bomb cap, because a few compressed bytes can expand without limit.

And because transport and protocol are separate axes, **`wss://` needed no code at all** — it is this over the [TLS transport](#https-tls), and the two never meet. That is asserted by a test, not assumed.

## How much traffic can it carry?

Measured on this machine (32-core x86-64, macOS, loopback) with `make bench-relay`, which runs a real N-in / M-out relay — N `websocket_client`s feeding a `ws_broadcast_hub` that fans out to M subscribers, **all on one loop and one thread**.

![Relay scaling: cost is linear in M, flat in N, and throughput by payload](docs/relay_scaling.svg)

**The model, and how well it holds.** Per inbound message the loop does a fixed amount of work and then a per-subscriber amount:

> **cost = a + b·M**, with **a ≈ 74 µs** fixed and **b ≈ 9.4 µs** per subscriber

| M subscribers | measured | model | residual |
|---|---|---|---|
| 100 | 1000 µs | 1001 µs | **−0.1 %** |
| 200 | 1982 µs | 1997 µs | **+0.5 %** |

Linearity in M is the shared-frame design showing up as a straight line: the JSON envelope is built **once** per publish, and only the per-socket encode and copy repeat. If the envelope were still built per subscriber, that line would bend.

**Capacity, by payload.** Deliveries hold near 100 k/s until the payload gets big enough for bandwidth to take over:

| payload | inbound msg/s | deliveries/s | out |
|---|---|---|---|
| 64 B | 2,087 | 104,000 | 6 MB/s |
| 256 B | 2,031 | 102,000 | 25 MB/s |
| 1 KB | 1,974 | 99,000 | 96 MB/s |
| 4 KB | 1,747 | 87,000 | 341 MB/s |
| 16 KB | 1,174 | 59,000 | **917 MB/s** |

Two regimes, and knowing which you are in is the whole game: **small messages are syscall-bound** (~100 k `send()`s per second per thread, and `b` is that syscall, not our code), **large messages are bandwidth-bound** (~0.9 GB/s). Inbound capacity is simply `deliveries/s ÷ M`.

**Memory: ~10 KB per subscriber.** 2,000 subscribers took RSS from 0.9 MB to 20.6 MB, so **10,000 connections ≈ 100 MB** — dominated by socket buffers, not our per-subscriber state. Measured in a fresh process per `make bench-relay-memory`, because RSS deltas taken between sweeps in one process read near zero: the allocator reuses pages it already faulted in.

**N is free — and that answers the threading question.** Cost is flat across N=1…8 at fixed M (1 % spread), so the inbound side costs nothing the fan-out does not. That made the obvious next experiment worth running rather than assuming: giving eight inbound sockets eight loops and eight threads, instead of sharing the relay's one, came out at **−1 %**. Nothing, slightly worse.

So the shape is **not** N threads in and M threads out. N is free, and "M threads" would mean a thread per browser — the blocking model this library exists to replace. The parallelism worth having is a *bounded* pool sharding the fan-out, which is what [`work_stealing_task_pool`](#thread_pool) is for; that is filed rather than built, because at ~100 k deliveries/s the ceiling is the kernel's `send()` path and a pool only helps once you have cores to spend on it.

**Order survives all of it**, and that is asserted rather than hoped: with **32 concurrent publisher threads**, every subscriber sees one gapless total order — `seq` strictly increasing by exactly one — and *the same* order as every other subscriber, not merely a sorted view of its own. That last property is what breaks first if fan-out is ever made concurrent per subscriber, which is exactly the change the pool above would tempt someone into.

## websocket_client

Every WebSocket piece above is the server side: browsers connect to us. This is the other direction — we connect **out** and stay connected. That is what turns the [broadcast hub](#ws_broadcast_hub) into a *relay*: N upstream feeds in, one fan-out core, M browsers out, on one reactor and one thread.

```cpp
snicholls::event_loop loop;
snicholls::http::ws_broadcast_hub hub;

snicholls::http::websocket_client up;
up.on_message([&hub](const auto& m) { hub.publish("prices", m.data); });
up.connect(loop, "ws://feed.internal:9000/stream");
```

**Staying connected is the whole component.** A relay that dies when its upstream restarts is not a relay, it is an outage waiting for a deploy — so reconnect is the default rather than something you remember to add:

- **Exponential backoff with full jitter** — the delay is random in `[0, min(cap, base × 2^attempt)]`. The jitter is not decoration: when a feed restarts, every relay attached to it reconnects at once, and undithered backoff synchronises them into a thundering herd that knocks the feed straight back over.
- **Backoff resets on a *working* session, not a successful connect.** A server that accepts and immediately drops would otherwise reset the delay on every attempt and spin at full rate. `session_grace` is how long a connection must survive to count.
- **`close()` is final.** Only failures reconnect, so shutdown does not race the backoff timer forever.

**Three RFC 6455 obligations that differ at this end**, because it is the end that gets them wrong. Client frames **must** be masked (§5.3) with a fresh key per frame — an unmasked one is a protocol error a real server closes on. Server frames must **not** be masked (§5.1), so a masked inbound frame fails the connection rather than being quietly unmasked. And the handshake is **verified**: `Sec-WebSocket-Accept` must equal `base64(SHA-1(key + GUID))`. Skipping that means happily talking framed binary at anything that answered `101` — which is how a relay ends up silently pointed at the wrong service. There is a test that a plain `200 OK` is not mistaken for an upgrade.

Survivability is tested the only way it means anything: the test connects, **kills the upstream**, restarts it on the same port, and requires the client to come back on its own and still carry traffic.

### `wss://` — and the default that matters

The client takes a **transport factory**, the same two-axis split the server uses, so this header never learns what TLS is and the backend stays a run-time choice:

```cpp
snicholls::http::openssl_client_context tls;          // verifies by default
snicholls::http::ws_client_config cfg;
cfg.transport_factory = [&tls](const std::string& host) {
    return tls.connect(host);
};
snicholls::http::websocket_client up{cfg};
up.connect(loop, "wss://feed.example.com/stream");
```

**A client's job is to check a certificate, not to present one** — and a client that skips the check isn't "TLS without the fuss", it's plaintext that looks encrypted, because anyone who can answer the connection can present any certificate and be believed. So verification is **on by default** and has to be disabled by name, on a field called `insecure_skip_verify`.

Two checks, both required, and the second is the one that gets forgotten: the chain must be trusted **and the certificate must be for the host you dialled**. A valid certificate for a host you didn't ask for is exactly what an interception proxy presents; OpenSSL will not check it unless asked. Both are tested, and the tests were confirmed to fail with verification disabled — an untrusted certificate is refused, and so is a trusted one issued for the wrong name.

A name is checked against the certificate's DNS names and an IP literal against its IP addresses: `SSL_set1_host` on OpenSSL 3, and on OpenSSL 4, which deprecates that call, `SSL_set1_dnsname` or `SSL_set1_ipaddr` by the same classification. The library builds warning-free against both. OpenSSL's own default decides the rest, so verification is never looser than the OpenSSL you link: OpenSSL 4.1 no longer falls back to the subject CN when a certificate has no DNS subjectAltName (RFC 9525), and a CN-only certificate that OpenSSL 3 and 4.0 accept is refused there. The tests pin both behaviours.

A `wss://` URL with no transport factory is **refused, never downgraded**. Silently connecting in plaintext would be the worst available failure.

`ws_client_config::ca_file` pins a private CA; empty means the system trust store.

**What TLS costs**, measured by `make bench-wss` — the same server, the same client, the same messages, once plaintext and once through OpenSSL, so the only difference is TLS:

| payload | ws msg/s | wss msg/s | ws MB/s | wss MB/s | wss/ws |
|---|---|---|---|---|---|
| 64 B | 182,034 | 151,166 | 11 | 9 | **0.83×** |
| 256 B | 167,997 | 146,999 | 41 | 36 | **0.88×** |
| 1 KB | 169,515 | 138,474 | 166 | 135 | **0.82×** |
| 4 KB | 150,794 | 108,202 | 589 | 423 | **0.72×** |
| 16 KB | 100,523 | 58,570 | **1,571** | **915** | **0.58×** |

So roughly **12–42%**, and the shape falsifies the obvious guess. TLS has a fixed per-record cost and a per-byte cost, and you would expect the fixed part to punish small messages hardest — the opposite is true here. The ratio is *best* at 256 B and *worst* at 16 KB, so what dominates is per-byte encryption, not per-record overhead. That is why this is a sweep and not a single percentage.

Read the ratio rather than the rate: the rate is loopback on one machine.

## ws_broadcast_hub

A `webhook → WebSocket` fan-out built on the [event_loop](#event_loop),
[http_server](#http_server) and [websocket](#websocket): any number of POST
endpoints publish messages in, a crowd of browsers subscribe by topic and receive
them live, and a small per-topic history is replayed to whoever connects next. The
hub knows nothing about what the messages mean — topics are strings, payloads are
bytes.

```cpp
snicholls::http::server           server;
snicholls::http::ws_broadcast_hub hub;

hub.mount(server);                              // GET /ws?topic=..  +  POST /ingest/:topic

// or run several independent webhook endpoints, each feeding its own topic:
server.post("/hook1", hub.ingest_handler("hook1"));
server.post("/hook2", hub.ingest_handler("hook2"));

server.listen("0.0.0.0", 8080);   // browser: new WebSocket("ws://host:8080/ws?topic=hook1")
```

**One frame, shared across the crowd.** A publish frames the message once and
hands every subscriber a `shared_ptr<const std::string>` to that one buffer — the
per-subscriber queues and the replay ring hold the shared pointer, never a copy.
So publish cost is **flat in payload size**: fanning a message to 1000 subscribers
costs the publishing thread ~23 µs whether the payload is 64 bytes or 8 KB (copying
it per subscriber previously cost ~2 ms at 8 KB — a ~94× gap). On one thread that is
~44 million fan-out deliveries/second; end-to-end you then meet the kernel's
`send()` path, which is the real ceiling for remote subscribers (batch it with
`io_uring`/`sendmmsg`, or use a shared-memory ring for same-host consumers).
`websocket::send_text_shared` exposes the same zero-extra-copy send for any fan-out.

Per-subscriber queues are **bounded** (trim-oldest with a high-water mark — never
unbounded growth, and the publisher never blocks on the slowest reader).

**Every frame carries an `epoch`, and a consumer must compare it first.**

```json
{"epoch":7719238401993,"seq":1,"ts_ms":1757...,"topic":"prices","payload":"..."}
```

`seq` restarts at 1 when the hub does. The obvious consumer — remember the last
`seq`, ignore anything not above it — is correct within one hub lifetime and
**silently wrong across a restart**: every frame then looks older than what it
already has, so it discards all of them, with the socket up and frames arriving.
No error, no gap, nothing to see. That cost a downstream consumer 11 hours of
journal and 5 hours of an uplink on one restart. `epoch` is constant for one
hub's life and different for the hub that replaces it, so a change means *drop
the watermark and resynchronise*. It is deliberately not a timestamp — what you
need is distinctness, `ts_ms` already carries time, and a clock-derived id gets
distinctness wrong exactly when it matters (NTP stepping back, a VM restored
from snapshot). Read it for equality, never for order. Also on `hub.epoch()`
and `stats::epoch` for a health endpoint.

**Topic cardinality is capped** (`config::max_topics`, default 4096). A topic is
whatever a publisher named and a ring is created the first time one is seen, so
distinct topics *multiply* the per-topic count and byte bounds rather than being
capped by them — 20,000 topics cost ~140MB holding almost no history. Over the
cap the least-recently-published topic's history is dropped; **delivery is never
affected**, only replay depth, and only for topics nobody is publishing to.
`stats.topics_evicted` climbing against a flat `published` is the signature of
unbounded topic naming.

**Both doors check `Origin`, and this is on by default.** Browsers do not apply
the same-origin policy to WebSockets — a `fetch()` to `http://127.0.0.1:8080/` is
stopped before it is sent, a `WebSocket` to `ws://127.0.0.1:8080/` is not — so
without a check, any page the user visits can open your hub and read every topic
on it, replay history included. Binding to loopback is not a boundary against
the browser, which is already on that side. `config::origin` decides:

```cpp
snicholls::http::ws_broadcast_hub::config cfg;
cfg.origin.allow.push_back("https://app.example.com");   // the deployed browser app
snicholls::http::ws_broadcast_hub hub(cfg);
```

No `Origin` header at all is allowed (curl, a native client, a webhook sender —
no browser is involved); a loopback origin is allowed (the tool's own console on
localhost); anything listed is allowed; everything else gets `403` **before the
upgrade**. The same policy guards the ingest side, where it closes CSRF — a
cross-origin `no-cors` `text/plain` POST is a "simple request" that crosses with
no preflight, and the page never needs to read the response to have injected a
forged event, but the browser attaches `Origin` to it regardless. That is why
`/ingest` needs no CORS to be safe. `origin_policy::any()` opts out if you mean
it. See [`http/config.hpp`](TSMoveables/http/config.hpp) for what the default
does and does not claim.

**The check covers the handlers `mount()` registers, and nothing else** — worth
being exact about, because it is easy to over-read as "the hub is guarded" and a
downstream consumer shipped the unguarded version. Routes match in registration
order, first match wins, so a route of your own on the same path registered
*before* `mount()` shadows the hub's; and `publish()` takes a topic and bytes
with no request to read an `Origin` from, so any route you write that publishes
is guarded by you. One line fixes it:

```cpp
srv.post("/ingest/:topic", [&hub](const auto& req, auto res) {
    if (!hub.origin_allowed(req)) {               // the line
        res.send(403, "text/plain", "403 Forbidden\n");
        return;
    }
    hub.publish(req.param("topic"), req.body);
    res.send(202, "text/plain", "ok\n");
});
```

Or register `hub.ingest_handler()` and get the hub's semantics plus the check
rather than re-implementing it.

## tcp_stream

Sometimes you just want to move bytes:

```cpp
auto l = snicholls::net::tcp_listener::bind("127.0.0.1", 0);   // 0 = pick one
auto peer = l.accept(5s);

auto s = snicholls::net::tcp_stream::connect("127.0.0.1", l.port(), 2s);
s.write_all(data, n, 1s);
const auto got = s.read(buf, sizeof buf, 1s);    // 0 = peer closed, -1 = error
```

The library had a reactor, an HTTP server and a WebSocket client and no way to do that, so consumers wrote their own sockets.

**Blocking, with deadlines — deliberately.** Request/response code, tools and test harnesses read better written straight through, and blocking is only a problem when it can block *forever*. Every call takes a timeout and means it: the deadline is computed once and respected across `EINTR` and partial transfers, rather than being restarted by each retry, which is the usual way a one-second timeout quietly becomes unbounded. A timeout reports `ETIMEDOUT`, so it is distinguishable from EOF, which reads as `0`. For many connections on one thread, use the reactor and the protocols on top of it.

**`shutdown()` is the one call safe from another thread**, and the distinction from `close()` is load-bearing rather than pedantic. Closing an fd that another thread is about to use is a use-after-free with extra steps — the number is immediately reusable, so the racing read can end up pointed at whatever the next `accept()` returned, silently reading somebody else's socket. `shutdown()` leaves the descriptor in place and tears the connection down under it, so the parked call returns and the owner closes when it is ready.

**TLS is one line**, through the same `transport_delegate` the server uses — the stream moves bytes, the delegate transforms them, neither knows what the other is:

```cpp
snicholls::http::openssl_client_context ctx;       // verifies by default
auto s = snicholls::net::tcp_stream::connect(host, 443, 2s);
s.set_transport(ctx.connect(host));                // the one line
s.handshake(5s);
```

**For many connections on one thread**, the same header has the reactor-driven half:

```cpp
snicholls::net::tcp_acceptor acc(loop, "127.0.0.1", 9000);
acc.on_accept([](snicholls::net::tcp_connection c) {
    c.on_data([](auto conn, std::string& buf) {
        conn.send(consume_frames(buf));     // leave a partial frame in buf
    });
});
```

`on_data` hands over the connection's **own** read buffer, so whatever the handler doesn't consume stays for the next readable event — a length-prefixed frame arriving in pieces costs nothing to handle. `send()` is **bounded**: above `write_high_water` it returns false and queues nothing rather than growing until the process dies, and `on_drain` says when to resume, so nobody polls `backlog()`.

An open connection **owns itself**. That matters because the code above is the natural spelling, and without self-ownership it does nothing: `c` is a handle, it dies when the handler returns, the watch holds only a weak reference, and the peer sees a connection accepted and then hung up on. Requiring every caller to park the handle somewhere would be a lifetime puzzle set by the library for no reason. Ownership is released on teardown, and closing the acceptor closes what it accepted.

## http_server

The reactor's first real customer, and the component that composes everything else in the library. Phase 1 is a **non-blocking HTTP/1.1 server**: routes, keep-alive, chunked bodies, `Expect: 100-continue`, backpressure, timeouts — with the ergonomics of [cpp-httplib](https://github.com/yhirose/cpp-httplib), which set the standard for "drop in one header and it works".

```cpp
snicholls::http::server srv;

srv.get("/hello/:name", [](const auto& req, auto res) {
    res.send(200, "text/plain", "hello " + req.param("name"));
});
srv.post("/echo", [](const auto& req, auto res) {
    res.send(200, "application/octet-stream", req.body);
});

srv.listen("0.0.0.0", 8080);
srv.run();
```

**Single file, if you want one.** Download `ts_http_server.hpp` (the server alone) or `ts_moveables.hpp` (the whole library) from the [release](https://github.com/saxonnicholls/ts-moveables/releases) you pin — copy that one file into your project, `#include` it, link pthreads, done. Each is the headers, and the snicholls-core headers they use, flattened into one file by snicholls-tooling's `single_include.py`; it is generated, never committed, so it cannot be stale, and `make single-include` writes it for any other commit (`single_include/README.md`). CI generates it and compiles *and runs* the drop-in against it on every push, so the drop-in claim cannot quietly rot.

Three things make it different from the blocking servers it resembles:

**1. Handlers can answer later.** A handler is given a moveable, complete-once `responder`. Answer inline, or move it into a queue, a thread pool, or another loop and answer from any thread — the completion marshals itself back onto the loop. That is the thing a blocking server structurally cannot do, and it is *why* a thread-per-request pool's ceiling is its thread count. Dropping a responder without answering sends 500 rather than leaving the client hanging: loud failure over undefined behaviour, applied to HTTP.

```cpp
srv.get("/slow", [&pool](const auto& req, auto res) {
    pool.submit([res = std::move(res)]() mutable {   // no thread parked on the loop
        res.send(200, "application/json", expensive());
    });
});
```

**2. Responses can stream.** `res.send()` needs the whole body in memory, which is fine for JSON and hopeless for a file, a query result or an events feed. `res.stream()` sends the headers now and the body in pieces:

```cpp
srv.get("/download", [](const auto&, auto res) {
    auto out = res.stream(snicholls::http::response(200).type("application/octet-stream"));
    while (auto block = source.next()) {
        if (out.pending() > 1 << 20)         // the client is behind: wait for room
            break;
        out.write(std::move(block));
    }
    out.end();
});
```

Length unknown at header time means `Transfer-Encoding: chunked`; set `Content-Length` yourself and it is framed that way instead. On HTTP/1.0, which has no chunked coding, the body is delimited by closing the connection and the response says so rather than pretending. Dropping the handle without calling `end()` terminates the body cleanly instead of leaving the client waiting on a chunked stream that never finishes — the same "loud rather than hung" rule as the auto-500 responder.

`pending()` and `on_drain()` are the backpressure surface, and they are the reason streaming is worth having: a producer faster than its client will otherwise queue the entire body in memory, which is precisely the problem streaming exists to solve. The write path already pauses reading at high water, so the machinery is shared.

**3. Policy is a runtime delegate, not a `#ifdef`.** The design separates two axes that servers usually conflate — the **transport** (how bytes arrive: plaintext today; TLS engines and QUIC later) and the **protocol** (how bytes become requests: HTTP/1.1 today; h2, h3, WebSocket later). Both are chosen per connection at run time, which is what lets one binary serve `http/1.1` and `h2` by ALPN, or swap a live connection's protocol delegate to speak WebSocket after an `Upgrade`. TLS engines are transport-agnostic byte transformers that never touch a socket, so the reactor owns all IO and every backend is testable without a network. The full plan — HTTP/2 with HPACK, WebSocket, QUIC and HTTP/3, and why we will **wrap** a QUIC stack rather than write one — is [FUTURE_DIRECTIONS §8](FUTURE_DIRECTIONS.md).

**4. The parser is deliberately strict.** Request smuggling is a parsing-leniency bug, so `Content-Length` with `Transfer-Encoding`, conflicting duplicate `Content-Length`, whitespace before a colon, obsolete line folding, and bare-LF line endings are all **rejected with 400**, not guessed at. Every one of those is a unit test, and every test input is replayed one byte at a time so no fragment boundary can change the verdict.

Cross-cutting concerns are signals — `on_open`, `on_access`, `on_close`, `on_error` — so logging and metrics attach without touching the hot path. The `EMFILE` trap gets the classic reserve-descriptor treatment rather than a 100%-CPU spin. And the server itself is moveable: build it configured in a factory, move it into place, run it.

`make demo-http` runs a load generator against it and verifies every byte it gets back. On an Apple M-series laptop, one loop on **one thread**:

| Scenario | Result |
|---|---|
| keep-alive throughput, 4-byte bodies | ~94,000 req/s over 16 connections |
| 1 KiB payloads | ~87,000 req/s, ~85 MiB/s of response body |
| pipelined on one connection (depth 64) | ~370,000 req/s |
| **simultaneous connections** | **10,000 held open and all served in 175 ms** |
| async responders | 200 in flight, all answered off-loop |
| large bodies | 2 MiB up and back in 10 ms |

Honest framing on those numbers: the load generator shares the machine with the server, so they are single-box figures — good for tracking regressions and comparing designs on identical hardware. The number that already means something is the fourth row: ten thousand simultaneous connections, one thread, no thread pool, 175 ms to serve them all.

### Head-to-head vs cpp-httplib

`make bench-http` runs the **same load generator** against both servers, one at a time, in one binary. httplib is measured twice — as it ships, and tuned with a 1024-thread pool and raised keep-alive limits, which is the best case its design allows. Its listen backlog is raised to match ours, because losing on a backlog constant would say nothing about the design.

**The headline is not "we are faster". It is that the two designs fail in different places, and the throughput answer flips depending on the platform.**

Linux, 4-core CI runner, GCC:

| Scenario | ts-moveables (1 thread) | httplib (as shipped) | httplib (tuned) |
|---|---|---|---|
| keep-alive, 16 connections | 64,853 req/s | **95,101 req/s** | **102,161 req/s** |
| keep-alive, 256 connections | 63,421 req/s | **94,073 req/s** | **94,591 req/s** |
| 1 KiB payloads | 62,693 req/s | **92,865 req/s** | **100,083 req/s** |
| 1,000 held open | **all 1,000 in 14 ms** | 32 of 1,000, rest unserved at 20 s | all 1,000 in 25 ms |
| 10,000 held open | **all 10,000 in 156 ms** | 32 of 10,000, rest unserved at 20 s | 3,391 of 10,000, rest unserved at 20 s |

macOS, 32-core laptop, Apple Clang — measured on an idle machine after the request-path work:

| Scenario | ts-moveables (**1 thread**) | cpp-httplib `v0.51.0` (as shipped) | cpp-httplib `v0.51.0` (tuned) |
|---|---|---|---|
| keep-alive, 16 connections | **~104,000 req/s** | ~11,300 req/s | ~11,700 req/s |
| keep-alive, 256 connections | **~108,000 req/s** | ~7,200 req/s | ~7,200 req/s |
| 1 KiB payloads | **~99,000 req/s** | ~11,600 req/s | ~11,900 req/s |
| 1,000 connections held open | **all 1,000 in 11 ms** | 496 of 1,000 | 294 of 1,000 |
| 10,000 connections held open | **all 10,000 in 175 ms** | 124 of 10,000 | only 1,711 could *connect* in 20 s |

The Linux table above **predates the 40% request-path cut** and is the one to re-read, not this one: on the ARM CI runner the same optimisation took keep-alive from ~64,900 to ~127,400 req/s, against httplib's ~95,100. `bench-http` now runs in CI on every push, so the current figure is in the job summary rather than in a table someone has to remember to update.

Read those together, because either one alone would mislead you:

- **On raw throughput at low concurrency, httplib beat us on Linux by about 1.5×** in the run above. The convenient explanation was architectural — a reactor pays a `epoll_wait` syscall and an extra wakeup hop per readiness event, while a blocking thread parked in `read()` is woken directly with its data — and that is true as far as it goes. It is also exactly the kind of explanation that stops you looking. Measuring the request path with no sockets in it at all ([`make bench-request`](#what-one-request-costs)) said one request cost **3,666 ns of pure CPU**, capping a core at 273k req/s before a single syscall was paid for. Roughly 40% of that was ours to give back, and has been. The table above predates that work and will be re-measured; the deficit was substantially our code, not our architecture, and saying otherwise would have been the comfortable answer rather than the true one.
- **On concurrency, the gap is categorical on both platforms.** 10,000 held-open connections: 156 ms for us on Linux, versus 32 served by httplib as shipped and 3,391 by httplib with a thousand threads. That is not a tuning difference. A blocking server pins a thread per live keep-alive connection, so the connections it can hold is the threads it has, and adding threads eventually costs more than it buys.
- **The macOS httplib numbers are anomalous and we do not claim them.** httplib measures ~8–9k req/s on macOS and ~95k on Linux — a 10× platform gap in *their* numbers, with our client and our machine constant. Something in their macOS path is pathological, and until it is understood the honest position is that the macOS throughput comparison proves nothing about either design. The Linux row is the one to trust.

So the fair summary: **choose a reactor for connection count, not for request rate.** If you serve a few dozen busy connections, a good blocking server is at least as fast and simpler to reason about — and cpp-httplib is a good blocking server. If you need to *hold* thousands of mostly-idle connections (WebSockets, long polling, streaming, IoT fleets), the blocking model runs out of threads and this one does not notice.

Two honest caveats on all of the above: our server does less per request than theirs — no compression negotiation, multipart, ranges or static files — so some of any throughput difference is feature cost rather than architecture. And every number here is loopback on a single box with the load generator competing for the same cores. A two-machine run is owed, and is tracked in [FUTURE_DIRECTIONS](FUTURE_DIRECTIONS.md).

**Next opponent: nginx.** httplib is a *different* architecture, so these numbers grade the design rather than the code. nginx is the same architecture done extremely well — a mature multi-process reactor with two decades of tuning — so it is the opponent that grades our implementation. Expect to lose; the gap size is the useful number. Run it all yourself with `make bench-http`, which fetches httplib on demand: nothing third-party is committed here, and the library stays dependency-free.

### What benchmarking found

Two things, both worth stating because neither was visible from reading the code:

- **Write coalescing — 2.7× on pipelined traffic.** Responses were flushed one at a time, so a batch of 32 pipelined requests cost 32 `send()` calls instead of one. The tell was a throughput ceiling with the machine 90% idle — not CPU-bound, not connection-bound, just too many small packets. Coalescing inside the read loop (while still flushing immediately for off-thread completions, which have no read loop coming back for them) took pipelined throughput from ~135,000 to ~370,000 req/s on one connection.
- **`constexpr` character tables — 3% to 8%.** Every byte of every method and header name is classified, and every chunk size and percent escape is hex-decoded. Built as 256-entry tables by a `constexpr` function instead of a chain of comparisons, that is worth ~3% on a one-header request and ~8% on a realistic twelve-header one — measured A/B, five runs each, with the gain scaling with parsing work as you would expect. It also cut run-to-run variance from 14% to 2%, since a table lookup cannot mispredict. (`consteval` would express the intent more precisely but does not exist in C++17 and generates identical code, so it is not worth a version fence.)

### What one request costs

`make bench-request` runs the request path with no sockets, no loop and no kernel — parse, route, serialise, repeat — so whatever it reports is CPU we are spending before any I/O. That number sets a hard ceiling per core, and it is the honest place to look before blaming the architecture:

| Stage | Per request |
|---|---|
| parse (cold — first request on a connection) | ~1,520 ns |
| parse (warm — keep-alive steady state) | ~1,150 ns |
| route (8 routes, capture in the winner) | ~300 ns |
| serialise | ~590 ns |
| **full request, keep-alive** | **~2,200 ns → ~454k req/s per core** |

Down from ~3,670 ns when first measured, a 40% cut, from three things that were nothing to do with I/O: the router built a **fresh hash map for every route it tried** rather than only for the one that won (962 → 300 ns); the parser copied the request target before touching it and let its header vector grow one reallocation at a time; and the request was *moved* out of the parser on every request, so its buffers could never be reused — passing it by reference instead makes keep-alive genuinely warm. The access-log snapshot, three string copies per request, now happens only when something is actually connected to `on_access`.

Measuring properly mattered more than the fixes: the first version of this benchmark constructed a fresh parser per iteration, which is exactly the case buffer reuse cannot help, and reported no gain at all from a change that is worth 24% on a real connection.

### Scaling across cores

One reactor is one thread. For more, run several — each with its own loop, its own thread and its own sessions, sharing one listening socket (`listen_shared`), with **nothing shared between them**: no queue, no lock, no session table. `make bench-scale` sweeps it:

| Reactors | Throughput | vs 1 | CPU in use |
|---|---|---|---|
| 1 | ~610,000 req/s | 1.00× | 1.4 of 32 cores |
| 4 | ~1,880,000 req/s | ~2.9× | 4.3 of 32 cores |
| 8 | ~2,890,000 req/s | ~4.8× | 7.5 of 32 cores |
| 16–32 | ~2,900,000 req/s | ~4.8× | ~8 of 32 cores |

The plateau is the *load generator*, not the server — it lives on the same box and the sweep reports CPU precisely so that ceiling is visible rather than implied. With 24 of 32 cores still idle at the top of the table, this measures how much load one machine can generate against itself, and the real scaling curve needs a second machine.

A portability note worth having: `SO_REUSEPORT` load-balances accepts on **Linux**, but on macOS and the BSDs it only permits the duplicate bind — delivery still goes to one socket, so N reactors silently become 1. The benchmark reports per-reactor connection counts precisely to catch that, and did: the first run showed 31 of 32 reactors never receiving a single connection. `listen_shared()` works everywhere. (FreeBSD's balancing flag is `SO_REUSEPORT_LB`, used automatically where it exists.)

**Scope, plainly.** POSIX only — it follows the [event loop](#event_loop), so `SNICHOLLS_HAS_HTTP_SERVER` is 0 on Windows rather than shipping a pretend port. Of the four protocols designed in [FUTURE_DIRECTIONS §8](FUTURE_DIRECTIONS.md), three have shipped and each cleared the external grader it was required to pass before it did: [TLS](#https-tls) on two backends, [WebSocket](#websocket) at 517/517 Autobahn, and [HTTP/2](#http2) at 147/147 h2spec. **HTTP/3 remains**, and the plan there is deliberately to wrap a QUIC library rather than write one — its grader is the QUIC interop runner.

## http2

HTTP/2 as a **protocol delegate** — the second axis of the same matrix TLS sits on. Enable it and ALPN picks per connection; nothing else about the server changes:

```cpp
snicholls::http::server srv;
snicholls::http::enable_http2(srv);        // h2 by ALPN, h2c by prior knowledge
```

**Graded by [h2spec](https://github.com/summerwind/h2spec) `2.6.0` — `make h2spec`: 147 tests, 147 passed, 0 failed.** Framing, HPACK, the stream state machine, bidirectional flow control, and the abuse limits from the start rather than after the first incident: header-list caps against HPACK bombs, concurrent-stream bounds, and RST/SETTINGS rate limits for the 2023 Rapid Reset class.

Two things worth pulling out.

**The `stream` parameter paid off.** `deliver`, `respond`, `begin_stream` and `stream_write` have carried a stream id since phase 1, always `0` for HTTP/1.x, specifically so a multiplexed protocol would need no interface change. Building HTTP/2 needed none — and async responders and streaming already complete out of order, which is most of what multiplexing wants. That was the one piece of forward design paid for up front, and it was worth it.

**The Huffman tables are compile-time**, like the parser's character tables: a 4-bit-nibble DFA built by a `constexpr` function, landing 14 KiB in `.rodata` with **zero startup initialisers** — verified with `nm`, not assumed. HPACK is graded against the RFC 7541 Appendix C vectors including the C.5/C.6 series the RFC sets to a 256-octet table specifically to force evictions, because that is the check that catches a decoder which merely agrees with its own encoder.

**A stalled window cannot make us buffer without bound.** A client may legally open a stream, ask for a large response, and then simply never send a `WINDOW_UPDATE` — nothing in RFC 9113 obliges it to, and staying silent costs the client nothing while the server holds everything it was told to send. `h2_config::max_outbound_buffer` is a budget for the whole connection (8 MiB by default, not per stream — a per-stream limit multiplies by `max_concurrent_streams`, and 100 × 8 MiB is not a bound anyone wanted). The stream whose write crosses the line is reset with `ENHANCE_YOUR_CALM`; streams already inside the budget are untouched, because one greedy exchange is not grounds to punish the rest of the connection.

That limit is the backstop. The signal that should stop a well-behaved producer first is `response_stream::pending()`, which now reports the socket backlog **plus whatever the protocol is holding because flow control will not let it out**. On HTTP/2 the second part is usually the larger one, and it used to be invisible — `pending()` read zero precisely when the flow-control backlog was biggest, so a producer checking it against a budget was told the stalled peer was idle. Both halves are covered by tests that were checked to fail with the fix disabled, because a test that passes either way proves nothing.

The client side shares this codec: HPACK, framing and the field rules live in `http/h2_wire.hpp`, and the
[HTTP client](#http-client-httpclienthpp) speaks h2 on top of it.

Deliberately not done, and said plainly: `Upgrade: h2c` (RFC 9113 removed it), server push (we advertise `ENABLE_PUSH=0`), CONNECT, and PRIORITY beyond parse-and-ignore (RFC 9113 deprecates the scheme). A whole-body `respond()` is still bounded only by what the application chose to allocate — the same argument the inbound side makes for `max_body`: the ceiling is a configuration decision the application already made, and the server never multiplies it.

## logging

Log and emit telemetry from any thread, any function, any destructor, without threading a logger through your call graph:

```cpp
SN_LOG_INFO() << "order " << id << " filled at " << px;
SN_LOG_WARN().channel(7).field("venue", "XLON") << "reject: " << why;
```

**The architecture is one decision.** `moveable_signal` runs its slots on the emitting thread, so a logger that emitted straight from `LOG()` would run every sink there too — a Postgres round trip or a WebSocket write to another continent, on whatever thread happened to log. That is worse than no logging library, because it couples your latency to your slowest observer. So `LOG()` does not emit: it stamps a record, pushes it to a bounded lock-free `mpmc_queue`, and returns.

**Sinks live in lanes**, because one drain thread would mean a slow sink holding up a fast one. Each lane is a queue and a thread with its own policy:

```cpp
lg.add_sink(console_sink());                       // default lane
lg.add_sink(file_sink("app.log"));                 // same lane, still fast
lg.add_lane("postgres").add_sink(pg_sink());       // its own thread
lg.add_ordered_lane("relay").add_sink(json_sink(broadcast));
```

The policies *are* the design: `block` for a flight record that must lose nothing, `drop_newest` for consoles where a missed line hurts nobody, `drop_oldest` for a live view where **stale data is worse than missing data** — an operator wants where the aircraft *is*, not a backlog of where it was. Drops are counted, never silent.

**Ordering needed more than a timestamp.** Two threads can read the same clock, and a thread can be descheduled between stamping and queueing, so records do not arrive in creation order. Every record carries a `seq` from a single atomic — the number an investigator sorts by, and gaps in which prove nothing was lost. An *ordered lane* puts a bounded reordering window in front of its sinks, and flushes it when the stream ends so nobody has to remember to. For sequence numbers that survive a restart, `persistent_sequence` reserves blocks: numbers are skipped, never reused, because a gap means "we restarted" and a repeat would make the ordering a lie.

**Replay** falls out: a `journal` is just another sink, and `replayer` re-emits at the original pace, so a trainee sees an incident unfold the way the operator did. Nothing downstream can tell a replayed record from a live one — the training console *is* the production console.

Honest positioning against [spdlog](https://github.com/gabime/spdlog): it is faster at formatting, far more mature, and has a battle-tested rotating-file story we do not. What this has is the fabric — one pipeline, any thread, sinks that are ordinary signal slots with lifetime tracking, and a live WebSocket sink that falls out of composition rather than a plugin API. See [`make demo-drones`](#demos) for the whole thing under load.

## Interfaces twice: a concept and its virtual twin

Every capability a user can implement exists in two forms. The pure virtual interface (`interfaces/`) is for a choice made at run time and held by pointer. The concept (`concepts/`) is for a plain class with no vtable, checked against the same contract at compile time. Adapters go both ways, and one conformance kit grades any implementation of either form, returning its failures as messages so any test framework can report them.

| Capability | Interface | Concept (C++17 trait `is_..._v`) | Concept to interface | Interface to concept | Conformance kit |
|---|---|---|---|---|---|
| How bytes reach a connection | `transport_delegate` | `transport_like` | `transport_adapter<Impl>` | `delegate_transport` | `check_transport_pair`, `check_rejects_garbage` |
| How bytes become requests | `protocol_delegate` | `protocol_delegate_like` | `protocol_adapter<Impl>` | `delegate_protocol` | `check_protocol_delegate`, `check_protocol_refuses` |
| What a protocol may ask of its connection | `connection_host` | `connection_host_like` | `connection_host_adapter<Impl>` | `connection_host_ref` | `check_connection_host` |
| A WebSocket extension | `ws_extension` | `ws_extension_like` | `ws_extension_adapter<Impl>` | `delegate_ws_extension` | `check_ws_extension` |
| The event loop's clock | `loop_clock` | `loop_clock_like` | `loop_clock_adapter<Impl>` | `any_loop_clock` | `check_loop_clock` |
| Where hazard reclamation runs | `hazard_reclamation_interface` | `hazard_reclamation_like` | `hazard_reclamation_adapter<Impl>` | `any_hazard_reclamation` | `check_hazard_reclamation` |

Members the interface gives a default (a protocol's streaming calls, a clock's `set_waker`, a host's `alpn`) are optional in the concept: the adapter forwards them when the model has them and keeps the interface's default when it does not. Each header ends with `static_assert`s that the interface itself satisfies the concept, so a member changed on one side and not the other fails to compile.

The shipped implementations run through the kits in the tests: the HTTP/1.1, HTTP/2 and ALPN protocols; the steady, manual and scaled clocks; the plain, OpenSSL and mbedTLS transports; and permessage-deflate, in the one binary that links zlib.

## HTTPS (TLS)

**Writing a backend.** A backend implements `transport_delegate` (`interfaces/transport_delegate.hpp`), or, with no
vtable, models its concept twin `transport_like` (`concepts/transport_delegate.hpp`) and is wrapped in
`transport_adapter<Impl>`. Either form is graded by the one conformance kit
(`interfaces/transport_delegate_conformance.hpp`): `check_transport_pair(client, server, {"h2"})` runs the
handshake, ALPN, payloads to 1 MiB both ways and shutdown in memory, and `check_rejects_garbage` checks that
anything that encrypts refuses bytes that are not a handshake. The OpenSSL and mbedTLS backends here pass it.

The other axis. A protocol delegate turns bytes into requests; a **transport delegate** decides how those bytes arrive — and TLS is just a transport:

```cpp
#include "tls/openssl.hpp"

snicholls::http::openssl_context tls;
tls.use_certificate_file("cert.pem");
tls.use_private_key_file("key.pem");
tls.set_alpn({"http/1.1"});

srv.transport_factory(tls.factory());       // chosen at run time, not by #ifdef
srv.listen("0.0.0.0", 8443);
```

The engine is deliberately **transport-agnostic**: OpenSSL is driven through a pair of memory BIOs, so it never sees a socket, never calls `read()` or `write()`, and never blocks. The reactor keeps all I/O; this is a byte transformer with a handshake. Three things follow, and they are the whole argument for the shape — every backend becomes testable without a network; the `WANT_READ`/`WANT_WRITE` dance is explicit rather than buried in a blocking call, which is what makes non-blocking TLS tractable at all; and **nothing above knows TLS exists**. ALPN is negotiated and reported here too, because that is the selector a later phase uses to choose between h2 and http/1.1 per connection.

This is the **one opt-in part of the library** — the only file that needs a third party. Nothing includes it unless you do, `make test-tls` builds and runs it separately, and the core keeps its no-dependencies promise.

**There are two backends**, because one implementation behind an interface proves nothing: OpenSSL and mbedTLS, one test binary, and every test body run against both — 12 tests, 6 per backend. The interface needed no change to fit the second one, which is the only evidence worth having that it was an interface rather than a description of OpenSSL.

Both are built in CI, and that is a deliberately recent correction. The Makefile compiles the mbedTLS backend out when its headers are absent and the suite reports that half skipped — which reads as a pass. CI never installed mbedTLS, so those 537 lines shipped without any automated system ever compiling them. `make check-mbedtls` now fails the job rather than letting the absence look like success.

**mbedTLS 3.x specifically, and the bounds are the interesting part.** Ubuntu 24.04 packages 2.28 LTS, which has no `build_info.h` at all; Homebrew now pours 4.x, which moved the RNG out to TF-PSA-Crypto so `<mbedtls/ctr_drbg.h>` does not exist. The two platforms ship versions on either side of what this backend supports, so "install the system package" gets you a different and unbuildable library on each. CI builds **3.6.4** from the release tarball, pinned by version *and* SHA-256, and the header refuses 2.x and 4.x at compile time with a message that says which — rather than failing four includes later on a missing file, which reads like a broken install instead of an unsupported version.

## The bigger picture: the host side of accelerated systems

The heavy parallel math increasingly runs on accelerators — NVIDIA GPUs (CUDA), FPGAs, and tensor engines / TPUs. But every one of them sits behind a **CPU host** that has to feed it, drain it, orchestrate it, and hold the state around it — and in real pipelines that host-side coordination, not the device, is often the limiter. Keeping the accelerator busy is a CPU concurrency problem.

This library is that host side. It does not run on the device and does not try to — it is the dependency-free CPU fabric that surrounds one, and it complements the accelerator toolchains (CUDA/cuDNN/XLA, FPGA HLS, vendor runtimes) rather than competing with them:

- **Staging and hand-off.** `circular_buffer`, `mpmc_queue`, and the `disruptor` are the host-side producer/consumer rings that batch work *toward* a device — H2D copies, kernel and stream enqueues, DMA descriptors — and drain results back. Their batch APIs (`push_n`, `publish_n`) line up exactly with how you feed an accelerator: amortise the transfers, launch in batches. Batch throughput is our strength, and batch is precisely what devices want.
- **Orchestration and lifecycle.** The moveable primitives, `synchronized<T>`, and the thread pools build the host runtime objects that own CUDA streams, device buffers, FPGA DMA channels and handles — and *move cleanly*. A class holding a stream or a device pointer gets the rule of zero back, which is exactly the ownership hygiene a heterogeneous runtime needs.
- **Ingest and routing.** `moveable_signal` and the capture/replay demos are the event fabric that gets data to the device and results to whoever consumes them, deterministically and replayably — the same discipline an HFT feed handler or an ML data loader needs before the tensor cores ever spin up.

So the relationship is complementary: the GPU/FPGA/TPU does the compute; this is the low-overhead, moveable CPU coordination layer that keeps it fed. Where the host is the bottleneck — feeding the beast — a clean, dependency-free fabric is exactly what you want, and it stays out of the way of whatever device toolchain you pair it with.

## Caveats

- The quiescence probe on `moveable_mutex` and `moveable_spin_lock` is a `try_lock`; on a recursive mutex it cannot detect a lock held by the moving thread itself. Moving a mutex you yourself hold is still a logic error.
- A mutex/condition-variable move is safe against *stale* use, not against *concurrent* use: a thread may lock or wait immediately after the probe. Move objects when they are quiescent; the checks exist to make misuse loud.
- `moveable_barrier`'s completion function runs while the barrier's internal lock is held; it must not call back into the barrier (as with `std::barrier`, where that is undefined behaviour).

## Contributing

Pull requests are **more than welcome** — I'm happy to collaborate. Bug reports, new moveable types, portability and compiler fixes, benchmark numbers from your own hardware, sharper tests, or just a good question all move this forward. Open an issue or a PR and let's build it together.
