# Changelog

All notable changes to ts-moveables are recorded here.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and
this project follows [Semantic Versioning](https://semver.org/spec/v2.0.0.html).
The version is written in `TSMoveables/version.hpp`, `CMakeLists.txt` and the
git tag, and `make check-version` fails if those three ever disagree.

## [Unreleased]

## [1.20.1] — 2026-12-16

ts-moveables can be taken with vcpkg, and an installed ts-moveables works. Also suffix arrays benchmarked
against libsais and divsufsort, and real DNA in a demo.

### Fixed

- **An installed ts-moveables could not be used.** `cmake --install` copied one core header, `constexpr_for.hpp`,
  into its own tree, but the library includes 22 of them, so a consumer of the installed package failed on
  `#include <ts_moveables.hpp>` (`snicholls/core/concepts/random_source.hpp` not found). The package config now
  finds the installed snicholls-core (`find_dependency(snicholls_core 0.36.0)`). It takes core's include directory,
  and on MSVC its `/utf-8 /Zc:preprocessor`, but not its C++20 requirement, so a consumer stays C++17. No core
  header is copied. Tested against an installed core in C++17 and C++20.

### Added

- **The vcpkg port**, `vcpkg/ports/ts-moveables`, depends on `snicholls-core` from the family registry
  (`saxonnicholls/vcpkg-registry`).
- **`check.vcpkg`** (tooling v0.4.1): vcpkg installs ts-moveables from the working tree, with core from the
  registry, and builds `vcpkg/consumer` in C++17. It runs when `TS_MOVEABLES_VCPKG_CHECK` is on (the default).
- **`TS_MOVEABLES_USE_INSTALLED_CORE`** (off): builds against an installed snicholls-core instead of
  `third_party/core`. The port uses it, because a release archive has no submodules. The family's own builds keep
  their pinned submodule.
- **`benchmarks/suffix_array_bench.cpp`** (`make bench-suffix-array`): suffix array builds on DNA, prose-like,
  random and highly repetitive texts, every result checked equal to libsais's: the demos' parallel prefix doubling
  against libsais v2.12.3 (Ilya Grebnov, Apache-2.0) and divsufsort 2.0.1 (Yuta Mori, MIT), now benchmark-only
  submodules; `SA_OPENMP=1` adds libsais on its OpenMP threads, and `--pages` its runs over 4 KB and 2 MB pages.
  The baseline the parallel driver on snicholls-core's `sa_is` is to beat: at 256 MB, libsais builds 13-21 MB/s
  on one thread and 43-70 MB/s on 32, and prefix doubling on 32 workers is a tenth of one libsais thread.
- **`make demo-genome`**: real DNA. Human chromosome 21 (GRCh38/hg38, 46.7M bases, from UCSC; fetched once and
  checked against a pinned SHA-256) indexed by `persistent_index_demo`'s new `--fasta`, which keeps the
  reference's coordinates and reports the soft-masked repeats, the N runs, GC and CpG depletion, then searched for
  EcoRI's site, the TATA box, the telomere repeat, the Alu consensus and a CpG run. In query mode the demo now checks
  every count against a naive scan, shows both times, and searches DNA on the reverse strand too.

### Changed

- `third_party/tooling` v0.3.2 -> v0.4.1.
- **`benchmarks/support/page_allocator.hpp`**: the 2 MB page allocator, out of `queue_bench.cpp`, so both
  benchmarks share one. Its 4 KB control now opts out of transparent huge pages on Linux (`MADV_NOHUGEPAGE`),
  without which a system set to "always" gave the control huge pages too.

## [1.20.0] — 2026-12-16

Queues chosen by use case, faster where it was measured, with good ideas from Erik Rigtorp's SPSCQueue and MPMCQueue
(MIT): taken where they measured faster, left where they did not.

### Added

- **`concepts/bounded_queue.hpp` and `interfaces/bounded_queue.hpp`**: the bounded queue's concept
  (`bounded_queue_like`, `waiting_queue`, the C++17 traits) and its virtual twin `bounded_queue<T>`, with
  `queue_roles`, `queue_capability`, `bounded_queue_adapter` (concept to interface, owning or as a view, with an
  optional default capacity), `any_bounded_queue` (interface to concept), and free `push_wait`/`pop_wait` that use a
  queue's own waiting forms or retry its try forms. No common base class: the queues stay concrete.
- **`interfaces/bounded_queue_conformance.hpp`**: the one kit, for either form: FIFO across wraps, exact capacity, a
  failed push changes nothing and does not move from its argument, lifetimes, a throwing copy leaves the queue as it
  was, the waiting forms, and exactly-once in each producer's order under the queue's roles.
- **`concurrent/queue_twins.hpp`** (C++20; needs snicholls-core 0.36): the queues as named twins of
  `bounded_queue<T>`, each saying what it is good for. `selected_queue_t<T, queue_request{...}>` chooses the type at
  compile time, `twin_select` and `queue_twins<T>::make(name)` at run time.
- **`mpmc_queue` waiting forms**, `emplace_wait`, `push_wait`, `pop_wait` (after Rigtorp): a ticket taken with
  `fetch_add`, then a wait on its cell. 1.7 to 3 times the try forms under contention, and at or above Rigtorp's
  blocking forms. Not lock-free, which the header says. A waiter yields every 1024 spins (`utils::spin_pause`), so
  waiters that outnumber the cores do not convoy: spinning alone, the test's seven threads on a 3-core macOS CI
  runner under TSan took hours, and on 2 or 3 pinned Linux cores did not finish in 4 minutes where the yielding
  form finishes in under 100 seconds. Also `try_push`, `try_emplace` (P0260's names; `push` is unchanged) and
  `roles()`.
- **`utils::spin_pause`** (`utils/cpu_relax.hpp`): the spin wait that cannot convoy, `cpu_relax()` on every spin and
  a yield every 1024. The `mpmc_queue` waiting forms and `moveable_spin_lock` use it; the lock's loop was the same,
  written inline.
- **`spsc_layout`** for `circular_buffer<T, N, Layout, Allocator>`: `compact`, the default and the layout up to 1.19,
  and `low_latency` (after Rigtorp: 128-byte spacing, and a private copy of the consumer's own index), whose round
  trip is 20-30% shorter. Also `try_consume(f)`, `front()`/`pop()`, an `Allocator` parameter, a constexpr mask for a
  compile-time capacity with its slots off the mask's line, and `roles()`.
- **`benchmarks/queue_bench.cpp`** (`make bench-queue`): SPSC throughput and round trip, in-place consumption, page
  sizes, and MPMC at 1x1 to 4x4, against rigtorp/SPSCQueue v2.0.1 and rigtorp/MPMCQueue v1.0, now benchmark-only
  submodules. Every CI leg runs it and prints the tables, ARM64 (Linux and Apple Silicon) included.

### Fixed

- **`mpmc_queue` stalled for ever when T's constructor threw.** The ticket was taken before the element was built,
  and a ticket taken and never published blocks every thread after it. A construction that can throw (copying a
  `std::function`, which the event loop queues, or a `std::string`) now runs into a temporary before the ticket is
  taken, and a move assignment that can throw runs after the cell is freed. T must be nothrow-move-constructible and
  nothrow-destructible, checked at compile time; every element type in the library is. `noexcept` now follows T.

### Changed

- snicholls-core is pinned at v0.37.1 (was v0.35.0); `snicholls_core_require` is 0.36.0, for the named twins.

## [1.19.3] — 2026-12-15

### Changed

- snicholls-core is pinned at v0.35.0 (was v0.33.0). Nothing here uses what is new in it; `snicholls_core_require`
  stays at 0.33.0.

## [1.19.2] — 2026-12-14

### Fixed

- **`async_executor` could lose a call submitted while it was being destroyed** (`concurrent/eventual.hpp`). It
  had no destructor of its own: its futures were destroyed without its lock, so a call still running that
  submitted another (the next stage of an `eventual`) wrote into the vector being destroyed, a data race, and that
  call's thread was not waited for. ThreadSanitizer saw it once in twenty stress runs. It now waits as
  `thread_executor` does: it takes what was submitted under its lock, waits for it, and repeats until nothing is
  left. `join()` does the same before it is destroyed.

## [1.19.1] — 2026-12-14

### Fixed

- **A `std::optional` column was lost by every reader of a tree's JSON** (`concurrent/tree_stream.hpp`). The schema
  typed each column by the value a default-constructed row holds, so an optional column, empty there, was typed
  `"null"`, and `read_json_record` skips columns of that type: the upsert carried the value and the mirror's row
  stayed empty. A column is now typed by its C++ type: an optional column has its value's type and
  `"nullable":true` in the schema, and its cell is `null` or a value of that type. A value of another type is
  refused, as for any column.
- **`tree_view`: a node that `open_all()` or `open_to(depth)` opened could not be shut** (`concurrent/tree_view.hpp`).
  `close(id)` and `toggle` changed only what `open(id)` had said, and the depth still held the node open. What is
  said of one node now wins over what is said of them all: `close(id)` shuts it, `toggle` goes by what the line
  shows, and `is_open(id)` answers for both. `open_all()` and `open_to(depth)` forget what was shut; `close_all()`
  forgets everything.

## [1.19.0] — 2026-12-14

### Added

- **A tree in pure JSON, for a browser** (`concurrent/tree_stream.hpp`): `write_tree_json` (a snapshot: a schema
  first, an upsert for every node, a count), `publish_tree_json` (every change as an upsert), `read_json_record`
  (into a `mirror_of<Tree>`), `tree_json_schema`. One JSON text a record, written by snicholls-core's `json_writer`.
  A root's parent is `null`; integers beyond 2^53, NaN and the infinities, and bytes are strings, and the schema's
  header says so.
- `concurrent_tree::ordinal(id)`: a node's place among its parent's children of its kind, in the order they were
  added; it never changes.
- `tree_kind_name<Kind>`: the name of a kind for anything that shows or sends one; `table_column_semantics<Row>`: a
  hint for each column for a front end.
- `finance/instrument_tree.hpp`: the instrument rows have column names (`table_column_names`) and the kinds short
  names (`equity`, `option_on_equity`, `option_on_future_on_commodity`).

### Changed

- snicholls-core is pinned at v0.33.0 (was v0.31.0), for its JSON writer and value.

### Fixed

- A test of the message transports declared a counter after the receiver whose thread adds to it, so the counter
  could be destroyed first: AddressSanitizer caught it once on Linux. The library was not at fault.

## [1.18.0] — 2026-12-13

### Added

- **`concurrent/concurrent_tree.hpp`** (C++20, with snicholls-core; not in the single header):
  `concurrent_tree<Schema, Rules>`, a tree whose shape is a list of types, with a `concurrent_table` for each
  kind of node. Any thread updates any node and none waits.
  - **The shape** is snicholls-core's `meta/type_tree.hpp`: `tree_chain<A, B, C>`, `tree_of<Root, node<Kind,
    Children...>...>`, or relation by relation as `tree_schema<child_of<Child, Parent>...>`. A root is its own parent. What can be added under
    what, `parent()` and `path()` are checked and typed at compile time.
  - **No pointers between nodes:** a node is a `node_id<Kind>`, the number of its row; parents and children are
    numbers.
  - **Rules found at compile time:** `down` (a child takes from its parent), `derive`, `up` (a parent is moved by
    its child's difference), `clear`. A change goes down and up by itself, and only as far as it changes anything.
  - **Sums any thread adds to:** with `sums()` in the rules, a writer that finds a parent held adds its
    differences to what is waiting there and goes; the holder puts the lot in the row at once.
  - **`options::deferred` and `settle()`:** a change stops at its parent's waiting sums, and `settle()` brings
    every level up to date when the totals are wanted. 17.7 million ticks a second on one thread and 35.6 million
    on eight, against 6 to 7 million carried to the root with every change.
  - **Events by type:** `process_event(id, event)` and `process_event(event)`, the change found from the event's
    type in the rules (`on(Kind&, const Event&)`). The same on `concurrent_table`, with `on_event(Row&, const
    Event&)` beside the row's type.
  - **Traces:** `trace(id)` (the rows from a node to the root), `trace_ids(id)` (the nodes themselves, typed),
    `trace_t`, `path_tuple_t`, `trace_tuple_t`.
  - **Walks** with an `overloaded` visitor (`walk`, `walk_children_first`, `for_each_node`, `for_each_leaf`,
    `for_each_ancestor`, `for_each_child`), counts, `update_each`, `update_subtree`, `update_all`; the shape as
    core `type_list`s and constants (`kinds`, `children_t`, `leaf_kinds`, `path_t`, `depth`, `height`, ...).
  - **As a table:** `path`, `flat`, `for_each_path`, and each level as its `concurrent_table`.
  - **`clone()`**: a tree of its own with the same ids, taken while writers run, whole in itself.
- **`concurrent/tree_query.hpp`** (C++20; not in the single header): what a tree's rules do not keep. `ancestor`
  and `is_under` (typed hops, checked at compile time), `for_each_descendant<Kind>` (only the kinds between the
  two are walked), `select`, `fold`, and `map_reduce` on any executor, which returns an `eventual`. Any callable
  is the visitor, a chain of core's pipeline stages included.
- **`concurrent/tree_stream.hpp`** (C++20; not in the single header): a tree as records, through any value codec
  of snicholls-core's contract. `write_tree` (the whole tree), `publish_tree` (every change as it is published),
  `read_record`, `save_tree` and `load_tree` (a stream), `mirror_of<Tree>` (the tree that follows). One sort of
  record, by key, so a stream is joined late and a lost record is made good by the next.
- **`concurrent/tree_view.hpp`** (C++20; not in the single header): `tree_view`, what a window shows of a tree
  (open, shut, hidden, the lines to draw, a window on them, the row of a line to an `overloaded` set), and
  `table_view` (filter, order, window) for a `concurrent_table`. Beside the tree, at no cost to it; for any front
  end, and includes none.
- **`finance/instrument_tree.hpp`** (C++20; not in the single header): `instruments::portfolio_tree`, the
  `concurrent_tree` of snicholls-core's instrument kinds and rules (`finance/instruments.hpp`): a portfolio, its
  security currencies and 34 kinds of position.
- `concurrent_table::reserve()`: takes a place and leaves it empty, for a copy that must keep another table's
  handles. `concurrent_table::try_update()`: a row update only if no thread holds the row. `concurrent_table::key()`:
  the key of a handle.
- `make demo-portfolio-tree` (a fund of 751 nodes in four currencies), `make demo-telemetry-tree` (a launch
  vehicle's avionics, six levels deep), `make demo-disaster-response` (a mass-casualty response twelve levels
  deep, twelve kinds of device), `make bench-tree`.

### Changed

- snicholls-core is pinned at v0.31.0 (was v0.30.0), for `meta/type_tree.hpp` and `finance/instruments.hpp`.
- `concurrent_table`: a row update that finds nothing left on its gate reads the gate and does not write it.
- **The Xcode project is generated from `CMakeLists.txt`** by `make xcode`, into `build-xcode/`, with every CMake
  target and the headers in their folders. The project that was kept in the repository listed the headers where
  they were before they were sorted into folders, had no path to snicholls-core, and asked for a signing
  certificate; it is removed.

## [1.17.3] — 2026-12-12

### Fixed

- **`latest_board::publish` could leave a key's last value undelivered.** It set the key's changed bit only when
  it read the bit as clear. A writer that read it as set, an instant before `drain()` cleared it, set nothing, and
  on ARM64 that drain could still read the slot's older value: the newest one then waited for a later publish to
  the same key, or for ever. The bit is now always written. `read()` was never affected. Found by the board's
  own test on Linux ARM64, on the run for the 1.17.2 tag, which was therefore never released.

## [1.17.2] — 2026-12-12

### Fixed

- The retry of 1.17.1 gives up the rest of its time slice after sixteen tries at once: on a machine with fewer
  cores than sending threads the thread holding the socket may not be running, and trying at once only spun.
  1.17.1 was never tagged; its own test showed this on the macOS runners.

## [1.17.1] — 2026-12-11

### Fixed

- **A UDP send from two threads on one socket was refused on macOS.** There the kernel answers a send that meets
  another thread in the same socket with EAGAIN (measured: one thread sending flat out is never refused, three are
  refused most of the time). `udp_socket::send` and `send_to` now try such a send again at once, a bounded number
  of times, and still never wait. It showed as a `udp_sender` with a heartbeat thread whose `ping()` or
  `broadcast()` returned false now and then; 1.17.0 was tagged but never released for this reason.
- A thread name longer than the kernel's limit is cut without the copy GCC warns about.

## [1.17.0] — 2026-12-11

### Added

- **Message transports on snicholls-core's `message_transport` contract** (C++20, POSIX; not in the single header):
  a sender and a receiver of whole messages, the same interface over every carrier, as a concept and behind core's
  pure virtual twin. Every one passes core's conformance kit.
  - **`net/udp_messages.hpp`**: `udp_sender`, `udp_receiver`, one datagram a message, to a multicast group or a
    host. Sends lock nothing and never wait; the receiver's thread is placed by its options and can spin.
  - **`net/tcp_messages.hpp`**: `tcp_sender` (a publisher its subscribers connect to), `tcp_receiver`. A broadcast
    is written from the calling thread; a subscriber that falls behind misses messages, counted, and delays nobody.
  - **`http/ws_messages.hpp`**: `ws_sender`, `ws_receiver` over the HTTP server and the WebSocket client.
  - **A handler given at construction** is called directly, with messages and (if it takes them) events;
    `connect(slot)` adds listeners at run time. Typed values through core's typed layer and any value codec.
  - **Heartbeats:** `ping()`, answered by every peer; `peers()` on both sides has when each was last seen and the
    round trip. `heartbeat` and `lost_after` report and close a subscriber that stops answering; `silent_after`
    reports a feed that has gone quiet.
  - **Statistics:** connections, messages, bytes, dropped, last message, last heard; events and megabytes a second
    over any interval.
  - **In a few lines:** `net::udp_publish` / `udp_subscribe`, `net::tcp_publish` / `tcp_subscribe`,
    `http::ws_publish` / `ws_subscribe`.
- **`net/packed_messages.hpp`**: `packed_sender`, `packed_receiver` and `unpacked(handler)`: many small messages in
  one datagram or one write. Measured on Linux: 8.5 million quotes a second over UDP and 13.6 million over TCP,
  against 0.5 and 0.2 million one to a system call.
- **`net/buffered_messages.hpp`**: `buffered_sender` and `buffered_receiver`, a queue on either side of any
  transport, with what happens when it is full as a policy: refuse, drop the oldest, or keep the latest by key.
- **`net/transport.hpp`**: `net::sender<Carrier, Buffering, Packing>` and `net::receiver<...>`, one type over
  every carrier (`udp`, `tcp`, `websocket`, `memory`), with a queue (`buffered`) and packing (`packed_together`)
  chosen at compile time and everything else in `transport_options`. `make_receiver<Carrier>(options, handler)`.
- **`net/lanes.hpp`**: `lanes_sender` and `lanes_receiver`, several connections side by side as one transport, set
  by `transport_options::lanes` (0: one for every two cores). Order is in turn, by key, or strict (a 64-bit number
  on each message). Measured on Linux, sixteen cores: 4.8 GB/s on one lane, 24.9 GB/s on eight with 64 KiB
  messages, 26.8 GB/s with 1 MiB messages.
- **A queue's limit in bytes** as well as in messages (`buffer_options::max_bytes`, 1 GiB by default), with its
  depth in both in `buffered()` and `statistics()`. The policy and the statistics are core's.
- **`concurrent/latest_board.hpp`** (C++17, in the single header): the freshest value for each key, a seqlock a
  slot: `publish`, `read`, and `drain` for what changed. For quotes: a stale one is overwritten, never delivered.
- **`net/udp.hpp`** (C++17, in the single header): `udp_socket`, IPv4 and IPv6, multicast by group, by source and
  by interface name or address; sends that never wait; `send_many` and `receive_many`, one system call for a batch
  on Linux; receives that do not wait, for a thread that spins; kernel arrival times; `udp_channel` on the event
  loop.
- **`net/endpoint.hpp`** (C++17, in the single header): an address and port resolved once, parsed from
  `"239.1.1.7:31337"`, and forced to IPv4 or IPv6 with `ip_version`. `tcp_stream::connect` takes a family.
- **`concurrent/thread_placement.hpp`** (C++20, on snicholls-core): a thread's name, cores and priority, with a
  report of what the operating system did; `placed_thread`.
- `websocket_client::on_ping`: told when the peer pings (the answer is still sent for you).
- `make demo-transports` and `make demo-browser-clock` (in CI): a quote feed over every carrier, and a React clock
  in a browser fed over WebSocket (`scripts/browser_clock.sh` starts the server and opens the page).
- `make bench-transport`, `make bench-transport-scaling`, and `benchmarks/transport_link.cpp`: a two-ended tool that
  measures the round trip between two machines on your own network.

### Changed

- snicholls-core is pinned at v0.30.0 (was v0.29.2), for its `message_transport` contract.

## [1.16.0] — 2026-12-11

### Added

- **`concurrent_table<Row, Key, Params>`** (`concurrent/concurrent_table.hpp`, C++20 with snicholls-core; not in the
  single header): a table any thread may update, read and listen to, where nobody waits.
  - **Row updates:** a writer takes the row with one compare-exchange; one that finds it held leaves its change for
    the holder and returns, and changes that meet are derived and published together.
  - **Column updates:** what every row depends on is the table's parameters; changing them derives every row again
    through each row's own gate. `update_each` changes a column row by row.
  - **Readers** copy a row and check a sequence number, and write nothing.
  - **Listeners:** `on_change` gives each change before and after, cell by cell, in order for each row; `link` makes
    a table listen to a table; `snapshot` and `for_each` give the whole state; `mark` and `merge` take a fetched
    table without undoing what arrived meanwhile.
  - **Rows:** a struct, a tuple, an array, a vector, an object of another library, or a row shaped at run time,
    through the new row contract: `concepts/table_row.hpp` and its interface twin `interfaces/table_row.hpp`, with
    `table_row_adapter`, `any_table_row` and one conformance kit. Cells are reached at compile time (`row_cell<I>`),
    at run time as values (`row_get`, `row_set`, which refuses what a column cannot hold exactly) and as the typed
    cell itself with an overloaded set (`row_visit`).
  - **Cost** (`make demo-portfolio-table`, a row of 18 columns): a quote by handle 49 ns, by key 70 ns, a read 6 ns;
    a column update 150 ns a row with two listening tables.
  - **Against tables with locks** (`make bench-table`): 52 million quotes a second from 8 threads against 2 to 4
    million for a mutex and a map, a `shared_mutex` and a map, and a mutex for each row; 146 million reads a second
    beside 28 million quotes. A single mutex is faster with one thread (44 against 19) and with eight threads on
    one row (13 against 6), and a column update alone costs 45 ns a row against 5; under load the table keeps
    taking 14 million quotes a second through a column update, where the locked tables make a quote wait 2 to 4.5
    milliseconds.
  - 14 tests; `make demo-portfolio-table` in CI. Not done: removing rows, a conflating feed for slow listeners, a
    moveable form, MSVC (snicholls-core's struct reflection does not compile there).

### Fixed

- **`eventual_scope`: a call could be made after its scope was stopped.** Stopping a scope gives up the calls it
  finds waiting. A call that became ready at that moment, because the call it waited for saw the stop and returned,
  could be started instead of failing with `eventual_cancelled` or `eventual_timed_out`. A scope that has been
  stopped now starts nothing more. Found by `make demo-try-catch-finally` on a slow CI runner; the new test fails
  on 1.15.0 every time.

## [1.15.0] — 2026-12-11

### Added

- **`on_error`, `finally` and `attempt`: try, catch and finally for calls that have not happened yet**
  (`concurrent/eventual.hpp`). A `try` block is left before a wrapped call runs, and a destructor runs when the
  scope is left, not when the chain settles; these are attached now and run later.
  - **`eventual<T>::on_error(executor, handlers...)`:** the handlers are tried in order, as `catch` clauses are,
    by the type each takes (one type and what derives from it; nothing or a `std::exception_ptr` for anything). A
    handler returns the value to carry on with, throws something else, or passes the original on with a bare
    `throw;`. A result holding an error is handled the same way, by a handler that takes its error. A value passes
    through without a call on the executor.
  - **`eventual<T>::finally(executor, f)`:** `f` runs exactly once when the eventual has settled, with a value, a
    failure, or given up by a cancelled scope or a deadline, and may take the settled eventual to see which. What
    it throws replaces what was there.
  - **`attempt(executor, body).on_error(...).finally(...)`:** the three as one wrapped function, each part held by
    its own type.
  - **`nonblocking_overloaded(executor, f, g, h)`:** `nonblocking(executor, overloaded{f, g, h})` spelled once;
    where snicholls-core is on the include path, as C++20.
  - 6 tests (and one more as C++20); `make demo-try-catch-finally` (in CI): every kind of failure and the handler
    it reaches, a three-step transfer cleaned up from any state, nesting, a deadline caught, results, and 3,000
    calls each cleaned up once; and an eighth section in `make demo-eventual`.
- **`eventual<T>` and `nonblocking(executor, f)`** (`concurrent/eventual.hpp`, C++17, in the single header): write
  blocking functions and call them without blocking. A wrapped function takes plain values or eventuals and returns
  an `eventual` at once; the call goes to the executor only when its eventual arguments have arrived, by
  continuation, so no thread waits for an argument, and calls that share no argument run side by side. `get()`, or
  converting an `eventual<T>` to a `T`, is the only blocking point.
  - **Executors:** anything with `submit`: every pool here, `task_pool&`, and the new `thread_executor`,
    `async_executor` and `inline_executor`.
  - **Waiting cannot deadlock a pool:** a waiter runs the call it waits for if nobody has started it, so a pool of
    one thread can wait on its own work.
  - **Errors:** an exception stops the chain and is rethrown by `get()`; a `result<V, E>` given to a function that
    takes a `V` is opened for it, and an error skips the call and is passed on. Results are recognised by their
    members, so the header does not include snicholls-core and works with its `result`.
  - **Also:** `eventual<void>` to order two calls that share no value; `eventual_source<T>` for a value that comes
    from elsewhere; `eventual_from` for a `std::future`; values that cannot be copied are moved through.
  - **Cost** (`make bench-eventual`): about 2 microseconds a call, slightly less than a `std::future` on the same
    pool (525 against 507 thousand calls a second on four workers) and nine times `std::async`.
  - 16 tests in the main suite; `make demo-eventual` in CI.
- **`nonblocking`: every kind of callable, and snicholls-core's functional programming, shown and tested.** Nothing
  in the header changed: a wrapped function has always been called through `std::invoke`. A test and the demo now
  cover a lambda (generic, capturing, `mutable`), a function, a function pointer, a struct, an overload set,
  `std::function`, `std::bind`, a member function and a member; and, as C++20, core's `overloaded`, `first_match`,
  `compose`, `pipe`, `partial`, `bind` and `juxt` as the function that is wrapped, and the wrappers themselves
  through `pipe`, `compose` and `then`. The README sets out what `eventual` adds over the pools, `task_group`,
  `task_graph`, the event loop and `std::future`: blocking code made asynchronous with no change to its logic.
  `make demo-eventual` is now built as C++20, for its last part.
- **`make demo-lz-tree`**: one Lempel-Ziv (LZ78) tree built by up to 16 threads at once. The function that parses
  a fragment is an ordinary loop, and `nonblocking` runs it on every fragment and merges the parts in pairs.
  Readers take no lock; threads met on 0.0003% to 0.004% of the branches they added, and one fragment on one
  thread builds exactly the plain tree at the plain tree's speed. The demo checks the tree and the meetings.
- **`scripts/run_demo.sh` and `scripts/run_test.sh`**: a demo or a test suite by name (`run_demo.sh eventual`,
  `run_test.sh fs`), several, or `--all` with a summary; `--list`, `--help`, `--timeout`, `--keep-going`, and for
  tests `--asan`, `--tsan`, `--debug`, `--stress`. The names are read from the Makefile, and each runs under a time
  limit, so a demo that hangs fails with a message.
- **`eventual_scope`: cancelling, and deadlines** (`concurrent/eventual.hpp`). `eventual_scope scope(pool, 2s)`
  gives everything made through `scope.nonblocking(f)` two seconds; `scope.cancel()` stops it by hand.
  - A call that has not started is given up at once and never made; its eventual, and what depends on it, fails
    with `eventual_cancelled` or `eventual_timed_out`, and a waiter in `get()` is released. A call that is running
    cannot be stopped from outside: it finishes, or returns early if it takes an `eventual_stop_token` (or a
    `std::stop_token`, as C++20) and looks at it.
  - A deadline is measured on a `loop_clock`: real time, or a `manual_clock` or `scaled_clock` of yours. One thread
    for the process fires deadlines, so no event loop is needed; `expire()` is public, so a loop or a `time_master`
    can keep the deadline instead.
  - `wait_for` and `wait_until` on an eventual: the caller stops waiting and the work carries on.
  - A waiter now sleeps on the call it asked about, helping its arguments along without blocking in them, so
    giving that call up always wakes it.
  - 6 more tests; the demo gains a deadline.
- **`wait`, `notify_one` and `notify_all` on `moveable_atomic_shared_ptr`**, completing the interface of C++20's
  `std::atomic<std::shared_ptr<T>>`. The pointer stays one word: waiters are kept in a table shared by all atomic
  smart pointers, keyed by the pointer's address, and a notify with nobody waiting costs one load. One test body
  runs against this and against the standard's where the standard library has it and is not libstdc++, whose
  `wait` fails the test on a machine with two cores (see Fixed).
- **Concept twins for `protocol_delegate`, `connection_host`, `ws_extension` and `loop_clock`**, each with
  adapters both ways and a conformance kit, as `transport_delegate` and the hazard reclamation already had:
  - `concepts/protocol_delegate.hpp`: `protocol_delegate_like` and `connection_host_like` (and the C++17 traits),
    `protocol_adapter`, `delegate_protocol`, `connection_host_adapter`, `connection_host_ref`,
    `make_protocol_factory`; `interfaces/protocol_delegate_conformance.hpp`: `check_protocol_delegate`,
    `check_protocol_refuses`, `check_connection_host`.
  - `concepts/ws_extension.hpp`: `ws_extension_like`, `ws_extension_adapter`, `delegate_ws_extension`,
    `make_ws_extension_factory`; `interfaces/ws_extension_conformance.hpp`: `check_ws_extension`. permessage-deflate
    runs through it in the Autobahn echo server, the one binary that links zlib.
  - `concepts/loop_clock.hpp`: `loop_clock_like`, `loop_clock_adapter`, `any_loop_clock`;
    `interfaces/loop_clock_conformance.hpp`: `check_loop_clock`. `loop_clock` itself moved from `event/clock.hpp`
    to `interfaces/loop_clock.hpp`; `event/clock.hpp` includes it, so nothing that included the old header changes.
  - Members the interface defaults are optional in the concept. 14 tests, all in the main suite.
- **`make bench-hazard-docker`** (`benchmarks/hazard_bench_docker.sh`, `docker/hazard-bench/Dockerfile`): the hazard
  pointer benchmark on Linux beside Folly (`hazptr`, `UMPMCQueue`, `ConcurrentHashMap`, `ConcurrentSkipList`) and
  libcds (`MSQueue`, `TreiberStack`, `SplitListMap`, `SkipListMap`, on its hazard pointers), in an image derived
  from tooling's Ubuntu 24.04 image. Benchmark only: the library depends on neither.

### Changed

- **A protected read is about three times faster on Linux and Windows.** The first comparison with Folly showed its
  hazard pointer read at 998 million a second against 311 million here. The cause was that the reader asked at run
  time, twice per read, which barrier the process had. That is now a compile-time constant on Windows, x86 Linux
  and macOS (`TS_MOVEABLES_HAZARD_ASYMMETRIC` in `concurrent/hazard_barrier.hpp`), and a read went from 2.8 ns to
  0.8 ns: 781 million a second through a `hazard_pointer`, against Folly's 775 million.
  - On x86 Linux a kernel or sandbox that refuses `membarrier` no longer makes readers pay: the reclaimer falls back
    to an `mprotect` call that interrupts every core, as Folly and the .NET runtime do.
    `TS_MOVEABLES_HAZARD_NO_MEMBARRIER` takes that path on any kernel, for testing it.
  - ARM64 Linux still decides once at first use, because that method proves nothing there.
  - `hazard_asymmetric()` is `constexpr` where the choice is fixed.
- **`work_stealing_task_pool`'s task node** erases its callable with one function pointer where it had a vtable. It
  is a private detail of the pool and never was an interface, so it now has no pure virtual function to twin. A
  task that throws no longer leaks its node.

### Fixed

- **The unit tests no longer stop or fail on Linux machines with two cores.** The wait and notify test ran on
  libstdc++'s `std::atomic<std::shared_ptr>` as the comparison, and on two cores that half fails (libstdc++ 13,
  with GCC and with clang; never on sixteen cores): its `wait` returns while the pointer is unchanged (5 runs of
  12 at `-O0`), and a 2,000-round handover stops (6 runs of 6). `moveable_atomic_shared_ptr` passes both. CI's
  Linux runners have few cores, so every Linux job since the test was added ran until its six-hour limit. Wait
  and notify are now compared with the standard's only where the standard library is not libstdc++.
- **`demo-eventual` no longer judges by the clock** whether three lookups ran side by side: it counts how many are
  inside their functions at once and requires three. A slow CI runner failed the timing bound.
- **`eventual`: a pool thread could enter an executor that had just been destroyed.** A waiter can run a call
  itself; when it did so before the thread handing that call to the executor had got there, the caller could have
  the answer, and destroy the executor, with that thread still on its way in. A call is now handed to its executor
  before any waiter can run it. Found by the ThreadSanitizer stress job on macOS ARM64, in the commit that added
  `eventual`; a test now destroys a pool the moment its last answer is in, 400 times, and another makes 20,000
  chains of calls that nobody waits for, which only the pool can run.
- **The protocol and loop-clock twin tests did not compile on Windows,** where the HTTP server and the event loop
  do not exist. They are guarded as the other HTTP tests are.
- **`tests/net/tests_collective.cpp`, the killed-peer test,** could fail on a fast machine: the rank that was to
  be killed 20 ms into a 50-million-float `allreduce_sum` sometimes finished it first, and then nothing failed. One
  surviving rank now joins only once the killed rank is dead, so the collective cannot finish (the way the elastic
  test beside it already worked). It sank the first macOS ARM64 build of the v1.12.0 tag.

## [1.14.0] — 2026-12-09

### Added

- **`harris_michael_list<T, Compare>`** (`concurrent/harris_michael_list.hpp`) and
  **`lock_free_hash_map<Key, T, Hash, KeyEqual>`** (`concurrent/lock_free_hash_map.hpp`), both C++17, in the single
  header, on hazard pointers, moveable under the rule of zero, with the domain and its reclamation a template
  argument as for the stack and the queue.
  - **The list** is a lock-free ordered set (Harris's marked links, as Michael adapted them to hazard pointers):
    `insert`, `emplace`, `erase`, `contains`, `find`, `visit`, and `for_each` in order.
  - **The map** is a split-ordered list (Shalev and Shavit): it doubles without moving an element, without a lock
    and without stopping anybody. The bucket markers are the bucket array itself, so a lookup has one cache miss
    fewer than the paper's layout; a bucket another thread is still setting up is entered from the one it split
    off, so nobody waits; `insert_or_assign` replaces a value in one compare-and-swap, so a reader never finds the
    key absent.
  - **Throughput** (`make bench-hazard`, 100,000 keys, 90% lookups, macOS): 11.4 million operations a second on one
    thread and 156.5 million on eight. `boost::concurrent_flat_map` is faster on one thread (30.1 million) and
    slower at eight (85.4 million); a `std::unordered_map` under a mutex manages 3.2 million at eight.
  - **Tests:** 23 more in the main suite. Per-key accounting under six threads; keys that must never be missed
    while neighbours churn, while the table doubles, and while their value is replaced; colliding hashes;
    linearizability of 400 recorded histories each against a sequential map. Clean under ThreadSanitizer and ASan
    with UBSan on Linux, GCC 13 and Clang 18.
  - `make demo-hazard` gains a session table that grows under load and one side of an order book.

- **`lock_free_skip_list<Key, T, Compare>`** (`concurrent/lock_free_skip_list.hpp`, C++17, in the single header): a
  lock-free ordered map on hazard pointers, moveable under the rule of zero. The hash map's interface in
  O(log n), plus `visit_first`, `visit_at_least`, and `for_each` and `for_each_from` in key order.
  - **Three hazard slots per thread whatever the height:** a search holds two nodes at a time, and an insert links
    its tower one level at a time.
  - **A removed node is freed by exactly one thread, once it is out of every level:** the node records whether its
    inserter or its remover finishes last, and that one sweeps and retires it.
  - **Throughput** (same benchmark, 90% lookups): 2.5 million operations a second on one thread and 19.0 million
    on eight; a `std::map` under a mutex 3.3 million and 0.5 million.
  - **Tests:** 12 in the main suite, among them six threads inserting, erasing and replacing the same eight keys,
    and linearizability of 400 recorded histories.
  - `make demo-hazard` gains a timer queue.

- **`moveable_atomic_unique_ptr<T, D>`** and **`moveable_atomic_shared_ptr<T>`** (`moveable/atomic_smart_ptr.hpp`,
  C++17, in the single header): atomic owning pointers on hazard pointers, one pointer wide, moveable under the
  rule of zero (a move takes the pointer and leaves the source null).
  - **The unique pointer** has no standard equivalent. `load()` returns a `protected_ptr<T>` that keeps the object
    alive while it lives; `store`, `emplace`, `reset`, `compare_exchange` and `update` (read, copy, replace)
    retire the old object, which is destroyed once no reader holds it.
  - **The shared pointer** has the interface of C++20's `std::atomic<std::shared_ptr<T>>` (without `wait` and
    `notify`), lock-free, and adds `protect()`, which reads the object without touching its reference count.
  - **Throughput** (`make bench-hazard`, macOS, 1 and 8 readers, millions a second): `load` on the unique pointer
    and `protect` on the shared one 79 and 601; `moveable_atomic_shared_ptr::load` 44 and 22;
    `std::atomic_load` of a `shared_ptr` 31 and 13.
  - **Tests:** 11 in the main suite, one of them the standard's contract as a body that also runs against
    `std::atomic<std::shared_ptr>` where the standard library has it.
  - `make demo-hazard` gains settings read through both while they are replaced.

### Fixed

- **`moveable_atomic<T*>` arithmetic** did not compile: `fetch_add`, `fetch_sub`, `+=` and `-=` took a `T` where
  `std::atomic<T*>` takes a distance. They now take `difference_type`, which is `std::ptrdiff_t` for a pointer and
  `T` otherwise, so nothing changes for the arithmetic types.

## [1.13.0] — 2026-12-09

### Added

- **`os_random_source`** (`TSMoveables/random/os_random_source.hpp`, C++17, in the single header): the kernel's
  secure random bytes, as snicholls-core's `random_source` (`std::errc fill(std::byte*, std::size_t) noexcept`).
  It uses `getrandom` on Linux, `getentropy` in 256-byte pieces on macOS and the BSDs, and `BCryptGenRandom` on
  Windows. Nothing is buffered, so it is fork-safe and shared freely across threads. It fails closed, with no
  fallback.
  - Graded by core's conformance kit in every form (itself, `random_source_adapter`, `any_random_source`).
  - Further tests: the edge cases, 4 MiB checked for uniform byte counts, 16 threads on one source, and a forked
    child whose bytes differ from its parent's. They are in the main suite, so MSVC's job covers the Windows path.
  - `make demo-random` draws a key and core's UUID v4s from it. `make bench-random` compares it with OpenSSL's
    `RAND_bytes` and `arc4random_buf`.

- **Hazard pointers** (`TSMoveables/concurrent/hazard_pointer.hpp`, C++17, in the single header): safe memory
  reclamation for lock-free structures.
  - **The C++26 interface, member for member:** `hazard_pointer_obj_base<T, D>`, `hazard_pointer`,
    `make_hazard_pointer`, in namespace `snicholls`. One test body is written to the standard alone and runs against
    this and, where the standard library has `<hazard_pointer>`, against that.
  - **More than the standard:** typed domains that are values. `hazard_domain<T, Slots, Reclaim, Reclamation>` is
    moveable (a class that holds one keeps the rule of zero); `static_hazard_domain` is one per node type for the
    life of the process. A handle (`basic_hazard_pointer<Domain>`, or the immovable `hazard_guard`) owns its slot
    outright, so it can be made on one thread and moved to, used on and destroyed on another.
  - **The reader's barrier:** a plain store where the operating system can impose the barrier from outside
    (`membarrier` on Linux, `FlushProcessWriteBuffers` on Windows), a seq_cst store elsewhere (macOS, the BSDs, a
    kernel that refuses). `hazard_asymmetric()` says which (`concurrent/hazard_barrier.hpp`). On Linux the plain
    store makes a protected read about three times faster (340 to 440 million a second per thread, against 127 to
    133 million with the seq_cst store).
  - **When and where reclamation runs is a contract** in both forms, with adapters both ways and a conformance kit:
    `concepts/hazard_reclamation.hpp`, `interfaces/hazard_reclamation.hpp`,
    `interfaces/hazard_reclamation_conformance.hpp`. Implementations: `scan_on_retire` (the default; it scans sixteen
    times less often where a scan makes the process-wide barrier call), `scan_every<N>`, and `hand_over_batches<N>` with `hazard_reclaimer`, a dedicated thread, so workers never scan.
    `any_hazard_reclamation` chooses at run time.
  - Handles: a hazard pointer destroyed late in its thread's exit still returns its slot; a `Reclaim` may itself
    retire to its own domain.
  - `node_cache<T>` and `hazard_recycle`: nodes are reused through a per-thread free list with a shared depot
    behind it, so a producer and a consumer on different threads trade batches of 128, not single allocations.
- **`treiber_stack<T>`** (`concurrent/treiber_stack.hpp`) and **`michael_scott_queue<T>`**
  (`concurrent/michael_scott_queue.hpp`): unbounded lock-free MPMC LIFO and FIFO on hazard pointers. Both are
  moveable with no special members of their own, and take the domain (`hazard_owned<>`, `hazard_static<>`) and its
  reclamation as a template argument.
  - Tests (35, in the main suite): every node accounted for across scans, thread exit, domain destruction and
    moves; handles across threads; each element exactly once under contention; and 400 recorded histories per
    structure checked for linearizability. Clean under ThreadSanitizer and ASan on Linux, GCC and Clang.
  - `make demo-hazard` replaces a routing table under its readers, runs a pipeline of two queues and a buffer pool,
    and compares where reclamation runs. `make bench-hazard` measures throughput against Boost.Lockfree,
    moodycamel, Folly, `shared_ptr` and mutexes.

## [1.12.2] — 2026-12-01

### Changed

- `third_party/core` is pinned at snicholls-core **`v0.29.2`**, the family's one version. `third_party/tooling`
  stays at `v0.3.2`. No API change here, and no source change was needed.

## [1.12.1] — 2026-11-27

### Changed

- `third_party/core` is pinned at snicholls-core **`v0.28.0`** and `third_party/tooling` at **`v0.3.2`**, the
  family's one version of each. No API change here, and no source change was needed.

## [1.12.0] — 2026-11-26

### Added

- **`transport_delegate`'s concept twin** (`TSMoveables/concepts/transport_delegate.hpp`): the trait
  `is_transport_like_v` (C++17), the concept `transport_like` (C++20) and the `TS_MOVEABLES_TRANSPORT` macro. The
  adapters go both ways: `transport_adapter<Impl>` turns a model into a `transport_delegate`, held by value or as a
  view, and `delegate_transport` turns a `transport_delegate` into a model. `make_transport_factory<Impl>` builds
  a `net::transport_factory` from a model. Static asserts check the interface against its own concept.
- **The transport conformance kit** (`TSMoveables/interfaces/transport_delegate_conformance.hpp`), the one test
  every transport passes, in either form:
  - `check_transport_pair(client, server, {alpn})` wires the pair back to back in memory. It checks the
    handshake, both sides agreeing on ALPN, payloads from 1 byte to 1 MiB both ways, a zero-byte write, and
    shutdown.
  - `check_rejects_garbage` is the extra check for anything that encrypts.
  - Both return a list of failures instead of asserting, so any test framework can report them.
  - `plain_transport` passes it, a no-vtable model passes it through every adapter, and a transport that drops
    bytes fails it. So do both TLS backends in `make test-tls`, with h2 agreed by ALPN.
  - A TLS backend written outside this repository is graded by the same call.
- `TSMoveables/concepts/detect.hpp`: the C++20 concepts detection the twins share, moved out of
  `concepts/task_pool.hpp`.
- Twin tests use tooling's `check_interfaces` layout, `tests/concepts/<x>_test.cpp` and
  `tests/interfaces/<x>_test.cpp`. The Makefile, CMake and `check_test_registry.py` include them.

### Changed

- `third_party/core` is pinned at snicholls-core **`v0.24.1`** and `third_party/tooling` at **`v0.3.1`**, one
  version each across the libraries built together. No API change here.
- **The single include is generated, never committed.** `ts_moveables.hpp` and `ts_http_server.hpp` are now written
  by snicholls-tooling's `single_include.py` (`third_party/tooling`, pinned at `v0.2.3`, build-time only; settings in
  `tooling.conf`, with the opt-in list and its reasons), and the committed copies in `single_include/` are deleted, so
  they cannot be stale. Download them from the GitHub release instead: every release tag generates them from the
  tagged commit, compiles them alone as C++17 with warnings as errors, and attaches them. Every CMake build generates
  and compiles them too (`ts_moveables_single_include`), the CTest `check.single_include` and CI fail while a header
  is in no single include and not opted out, and `make check-amalgamate` still builds and runs
  `tests/amalgamation/drop_in.cpp` against them alone, now in CI as both C++17 and C++20. The output is the same code
  as before, without the `// begin` / `// end` markers and the leading `#pragma once` (every header keeps its guard).
- `make single-include` writes them locally (git-ignored); `make amalgamate` is kept as its alias; `make check` runs
  every static check.

### Removed

- `scripts/amalgamate.py` and `scripts/check_amalgamation.py`, replaced by tooling's `single_include.py` and its
  `--check`.

## [1.11.2] — 2026-11-24

### Changed

- `third_party/core` pinned to snicholls-core `v0.22.0`, the family's one core version (no API change here).

## [1.11.1] — 2026-11-23

### Changed

- `third_party/core` pinned to snicholls-core `v0.21.0`, the family's one core version (no API change here).

## [1.11.0] — 2026-11-20

### Added

- **`atomic_file_writer`** (`fs/file.hpp`): `write_file_atomically`, streamed, for contents too large to build in
  memory. `create(path, options)` makes the temporary beside the target by the same rules (a fresh name,
  `O_EXCL | O_NOFOLLOW`, the mode asked for or the replaced file's, `create_directories`), `append()` takes byte spans
  (`std::uint8_t`, `std::byte` or a `std::string_view`; small ones gathered into 64 KiB writes), `reserve(n)`
  preallocates so a full disk fails before the data is produced, and `commit()` syncs the file, renames it over the
  target and syncs the directory (`durable`, the default). Destroyed or `abandon()`ed before `commit()`, it removes
  its temporary and the target is untouched. The first error removes the temporary at once and is returned by every
  later call. `write_file_atomically` is now `create`, one `append`, `commit`. Tests: 48 MiB in chunks from 1 byte to
  1 MiB, the target unchanged until `commit()`, abandoned and moved writers, six writers racing to one target under a
  reader, and a write that fails (`EFBIG` under `RLIMIT_FSIZE`).
- **`mapped_region::open_read_only(path)`** (`mmap/mapped_region.hpp`): `O_RDONLY`, `PROT_READ`, `MAP_SHARED`, so a
  file the process may read but not write (a read-only cache, another user's file) maps without a copy, and others'
  writes to it show through. `grow()` and `grow_or_move()` answer the new `mapped_errc::read_only`; `writable()` says
  which kind a region is and `const_bytes()` is the read-only view. `open()` and every read-write call are unchanged.

### Changed

- **TLS builds warning-free against OpenSSL 4** (`tls/openssl.hpp`), which deprecates `SSL_set1_host`. With
  `OPENSSL_VERSION_MAJOR >= 4` the client sets the name it checks with `SSL_set1_ipaddr` for an IP literal and
  `SSL_set1_dnsname` otherwise (classified by OpenSSL's own `a2i_IPADDRESS`), which is what `SSL_set1_host` did;
  OpenSSL 3 keeps `SSL_set1_host`. Verification is as strict as the OpenSSL linked: OpenSSL 4.1 no longer reads the
  subject CN, so a certificate must name its host in a DNS subjectAltName there (OpenSSL 3 and 4.0 still fall back to
  the CN). The TLS tests' certificates carry a subjectAltName, and new tests check an IP literal against an IP
  subjectAltName and pin the CN behaviour of each version. CI builds the TLS suite against OpenSSL 4 on the macOS
  jobs (Homebrew's `openssl@4`), and the TLS step now builds with `-Werror`.

### Known limits, stated plainly

- `http/client.hpp` still holds a response body whole; streaming bodies in chunks remains open.

## [1.10.0] — 2026-11-19

### Added

- **`collective::all_to_all_v`**, the all-to-all with a count for every pair (MPI's Alltoallv), for expert
  parallelism's dispatch and combine: this rank's segment `[send_offsets[q], + send_counts[q])` goes to rank `q`, and
  rank `q`'s segment for this rank lands at `[recv_offsets[q], + recv_counts[q])`. Over `float`, bfloat16 bits
  (`std::uint16_t`) or any element size (`const void*`, `element_size`). With `recv_offsets` the prefix sums of
  `recv_counts` every rank receives the segments for it in source order, which is snicholls-core's
  `ml::moe_all_to_all` bit for bit. Each pair's header carries the count for its receiver, which checks it against
  the count it expects before any element lands: counts that disagree, another element type or size, or another
  collective are a `mismatched_call` naming the peer. Segments go straight between the caller's buffers both ways at
  once (no staging, no deadlock), with the stall deadline, progress notices, abort notices and elastic epochs of the
  other collectives. `exchange_counts(send_counts, recv_counts)` tells each rank what the others will send it, and an
  overload taking `std::vector`s exchanges the counts first and packs what arrives in source order.
- **`collective::allreduce_sum_bf16(std::uint16_t*, n)`**: the all-reduce over bfloat16 bits. Every rank ends with
  `bf16(((f(x_0) + f(x_1)) + ...) + f(x_{N-1}))`: exact decoding, a float sum in rank order, one rounding to
  nearest even at the chunk's owner (snicholls-core's `ml::ordered_sum_bf16` and `ml::to_bfloat16`). It moves exactly
  half the bytes of `allreduce_sum`, because bfloat16 travels both ways. A float call against a bfloat16 call is a
  `mismatched_call`.
- **Elastic membership** (`collective_config::elastic`). `reform()` forms a new collective among the survivors of a
  failure: the lowest live slot coordinates, the epoch goes up by one, and ranks are renumbered densely in slot
  order. `join()` lets a restarted rank find the group's rendezvous. `admit()` lets joiners in at a round boundary.
  `poll()` sees a failure between collectives and takes joiners' requests. New accessors `slot()`, `epoch()`,
  `members()` and `failure()`; a new error code `excluded`; new deadlines `probe_timeout`, `gather_window`,
  `reform_timeout` and `join_timeout`; and `min_members`.

### Changed

- **Progress notices**: a rank moving bytes in a collective tells every other rank so on the control connection, at
  most every `io_timeout / 4`, and the stall deadline restarts for a peer that is heard from. Before this, a healthy
  run over a slow, buffering link (an ssh tunnel at 0.1 Mbit/s) failed with `timed_out`: a rank that had finished a
  collective waited in the next one while its peer was still receiving.
- **Handshake version 2** (56 bytes: the epoch and a digest of the members) and a 40-byte op header (with the
  epoch). Ranks of 1.9.0 and of 1.10.0 do not mesh together: upgrade every rank of a job at once. `sequence()`
  counts the collectives of the current epoch.
- **An abort notice names its collective** (the low byte of its sequence number). A rank can be one collective
  ahead of another: it finished collective s, whose last bytes are still on their way to a slower rank, and then
  failed in s + 1. The slower rank used to fail s too on that notice, though every byte of s was sent, so its result
  was lost and the ranks disagreed about how far the group got (seen as flaky elastic tests under load: the survivors
  of a departure reformed from different collectives). Now a notice about the next collective is held: s completes,
  and the next call (or `poll()`) fails with the notice's blame; a failure of s itself takes that blame too.
- **Pins snicholls-core v0.16.0** (`third_party/core`, was v0.9.0; through v0.15.0), so a build that carries this
  library beside core 0.16.0 reaches one core version (core's diamond rule). No API change follows from it;
  `snicholls_core_require` stays at 0.8.0.

## [1.9.0] — 2026-11-19

### Changed

- **HPACK, the HTTP/2 frame layout and the field rules moved to `http/h2_wire.hpp`**, so the server and the
  client share one copy. The server's behaviour is unchanged: h2spec still passes 147 of 147.
- **On first contact with an `https://` destination, `http::client` waits for the first connection's handshake**
  before opening more, so a server that picks h2 gets one multiplexed connection. One that picks HTTP/1.1 gets
  the usual pool once that handshake ends.
- **`websocket_client` runs on `net::outbound_connection`**, the connection `http::client` uses: resolution, each
  address in turn, the TLS pump and buffered writes are written once. Behaviour is unchanged (no connect timeout,
  Close then FIN on a deliberate close, the same backoff and bound); `Host` now brackets an IPv6 literal.
  `outbound_connection::shutdown_write()` is new, for that Close-then-FIN.

### Added

- **Collectives over TCP for data-parallel training** (`net/collective.hpp`, C++20 and POSIX, opt-in: not in the
  single header). `collective::connect` builds a full mesh from every rank's `host:port`, with retries while peers
  start and a handshake that refuses another job's world size, run id or byte order. `allreduce_sum(float*, n)`
  leaves on every rank, per element, the sequential rank-order float sum `((x_0 + x_1) + ...) + x_{N-1}`, bit for
  bit: chunk c is reduced by rank c from direct sends and gathered back, so each rank moves 2(N-1)/N of the buffer,
  streamed in segments through one `poll()` loop in bounded memory. Also `broadcast` (the root sends the buffer
  once) and `barrier`. Every failure is a `result<..., collective_error>` naming the rank at fault: a stall past
  `io_timeout`, a closed peer, a mismatched call; a failing rank tells the others on a control connection, so all
  blame the same one. 16 tests in `make test-collective` (and `asan-collective`, `tsan-collective`), a
  multi-process demo (`make demo-collective`) and a loopback benchmark (`make bench-collective`); CI runs the tests,
  ASan, the demo, and TSan on Linux.
- **HTTP/2 in `http::client`** (`http/h2_client.hpp`). Over TLS, ALPN decides; in plaintext,
  `client_config::http2_prior_knowledge` speaks h2c. All requests to a destination share one connection as
  streams, up to the server's concurrency limit. Trailers land in `response::trailers`. A timeout cancels only its
  own stream. `REFUSED_STREAM`, and streams above a `GOAWAY`'s last, are retried whatever the method. Also new:
  `client_errc::stream_reset`, and `client_stats::http2_connections`.
  `h2_client_session` is the protocol with no I/O, public so it can be driven directly. 11 new tests in
  `make test-client`, and h2 by ALPN on both TLS backends in `make test-tls`.
- **`make h2-client-interop`**: the client graded against Go's standard-library HTTP/2 server (h2c, and h2 over
  TLS, with trailers and an aborted stream) and nghttpd. Six checks pass. In CI it runs on one job, with Go and
  nghttpd as graders.
- **An HTTPS test for `http::client`** in `make test-tls`: a GET and a 512 KiB POST on one verified TLS session,
  an untrusted certificate refused as `tls_failed`, and `https://` without a transport refused as
  `tls_unavailable`.

## [1.8.0] — 2026-11-18

### Added

- **`read_file`, `read_file_bytes` and `write_file_atomically`** (`TSMoveables/fs/file.hpp`, C++20 and POSIX, opt-in:
  not in the single header), each built from a comparison of about twenty copies in use. Reads return
  `result<..., std::error_code>`, so a missing file, a directory and a permission error are told apart, and a FIFO
  or `/proc` file is read whole. The atomic write uses an exclusive temporary with a name unique across threads and
  processes, keeps the replaced file's mode, and by default syncs the file before the rename and the directory after
  it. `make test-fs` and `make asan-fs`; CI runs both.
- **`full_sync(fd)`** (`fs/sync.hpp`): `F_FULLFSYNC` on macOS, falling back to `fsync` where a filesystem refuses
  it, and `fsync` elsewhere. `mapped_region::full_sync` now uses it, so it gains that fallback.
- **`global<T>`, process-wide initialisers** (`TSMoveables/process/global.hpp`, C++17, in the single header), ported
  from an earlier application framework: constructed once from any thread, a throwing
  constructor retried, dependencies shut down in reverse order of completion by `shutdown_globals()` or a
  `global_scope`, a one-thread cycle reported as `global_init_error`, restart only for a `reinitialisable` type.
  `set_global_observer` replaces its debug log lines. Seven tests in the main suite; the single-header drop-in
  uses it.
- **Process lifecycle** (`TSMoveables/process/`, C++20 and POSIX, opt-in), each chosen by comparing
  the implementations in use across several codebases:
  - `signals.hpp`: the `signal_watcher` (self-pipe; a second SIGINT/SIGTERM exits with 128+n; previous handlers
    restored; crash handlers on an alternate stack that re-raise), plus delivery as tasks on an `event_loop`,
    `scoped_ignore_sigpipe` and `set_crash_hook`.
  - `exit_code.hpp`: sysexits-style exit statuses.
  - `dotenv.hpp` and `config.hpp`: a strict `.env` parser and layered config on core's `secret<T>`, plus
    `${NAME:?message}`, `require` (every missing key in one error), `missing`, `try_get` (a result) and maps.
    Binding into reflected objects is not carried over: it needs a reflection layer this library does not have.
  - `environment.hpp`: local, staging or production, read through the config, an error on
    an unknown value, and the caller's fallback when unset.
  - `health.hpp` and `http_health.hpp`: a health registry, systemd notifier and health file (now written by
    `write_file_atomically`), and `/healthz` and `/readyz` on `http::server` holding the registry by `shared_ptr`.
    New: `boot_gate` (hard and soft checks; `enforce` returns an error in staging and production and never exits),
    `clock_check`, and `boot_monitor`, which re-runs the gate on an event-loop timer and reports regressions and
    recoveries.
  - 60 tests in `make test-process` (and `asan-process`), most ported through a small GoogleTest-compatible shim
    (`tests/process/mini_gtest.hpp`, death tests by fork), plus 12 for what is new; CI runs both.
- **`http::client`, an HTTP/1.1 client on the event loop** (`http/client.hpp`, C++20, opt-in): keep-alive pools per
  destination with a per-host connection limit and a queue, one retry on a fresh connection when a pooled one
  turns out dead (idempotent methods only), per-request and idle timeouts, a body limit, https through a
  `transport_factory`, and `fetch()` for one blocking call. Results are `result<response, client_error>`. Nine
  tests in `make test-client` (and `asan-client`) against `http::server` and a scripted misbehaving server.
- **`response_parser`.** The request parser is now `basic_parser<Message>`: `request_parser` is
  `basic_parser<request>`, unchanged for the server, and `response_parser` is `basic_parser<response>`, sharing its
  header, chunked and trailer code, adding the status line, the response framing rules (no body for HEAD, 1xx, 204,
  304; close-delimited bodies through `finish_eof()`) and keeping trailers in `response::trailers`. `response`
  gains `reason`, `http_major`/`http_minor`, `keep_alive`, `trailers` and `clear()`.
- **`net::url` and `net::outbound_connection`** (in the single header): URL parsing and one outbound connection
  (every resolved address tried in turn, a TLS transport pumped both ways, a connect timeout), shared by both
  clients; `parse_ws_url` now uses `net::parse_url`, which also refuses credentials in the URL.

### Changed

- **The bundled snicholls-core is v0.9.0** (the minimum stays 0.8.0: nothing here needs 0.9.0's additions).
- The tokenizer demos and the C++ baseline harness read their data with `read_file` instead of private copies.
- **A request's trailer fields are now checked** like header fields (a malformed one is a 400) before being dropped.
  The parser's comment always said they were validated; no code did it.

### Fixed

- **A task on the event loop's thread that posted into a full queue spun for ever**, because only that thread drains
  the queue. Its posts now go to a loop-only overflow deque when the queue is full, and keep going there until it
  drains, so they run in the order they were posted; posts from other threads still wait for room. The loop does
  not sleep while the overflow holds work. A test posts 2,000 times past a 4-slot queue from inside tasks and a
  timer; the coalesced-wakes test is back on the default capacity, and hangs without the fix.

## [1.7.0] — 2026-11-16

### Added

- **Memory-mapped storage** (`TSMoveables/mmap/`, C++20 and POSIX, opt-in: not in the single header).
  `mapped_region` reserves address space once and grows a file inside it without moving, preallocating the blocks
  first so a full disk is ENOSPC rather than SIGBUS. `mapped_vector<T>` is a growable array in a file behind core's
  checksummed header: it reopens in an `mmap` and a header check, refuses a file of another type or a torn header,
  and makes its size durable at `flush()`. `mapped_pool<T>` is core's `index_pool` in a file. `mapped_memory_resource`
  is a bump `std::pmr::memory_resource` over a region, for `object_pool` and pmr containers. `make test-mmap`,
  `make asan-mmap`, `make bench-mmap`; the README's new section covers the benefits, the costs and when to use each.
- **`persistent_index_demo`** (`demos/text_index/`, `make demo-text-index`): a full-text suffix-array index in three
  `mapped_vector`s. The build is parallel and checkpointed every round, so it resumes after a kill; later runs
  reopen it in about 0.3 ms and search it in microseconds. The suffix-array code moved to
  `demos/text_index/suffix_array.hpp`, which `bwt_dna_demo` now shares.

### Changed

- **snicholls-core 0.8.0 is the minimum** (`snicholls_core_require`), for the mapped header, `index_pool`,
  `offset_ptr` and `object_pool` on a `memory_resource` that `mmap/` builds on. The bundled submodule moves from
  core v0.6.0 to v0.8.0.

### Fixed

- **The remote demo's self-test no longer races the client's resume window.** The silent fake worker now stays
  silent until the client has given up, with a 15-second backstop, instead of for a fixed time that a slow
  runner could outlast; a failed check prints the job's error.
- **ThreadSanitizer no longer reports the `std::exception_ptr` release in libsupc++**, which TSan cannot see
  synchronise because the runtime is uninstrumented. It is suppressed in `tests/tsan.supp`, which `make tsan-remote`
  now uses.

## [1.6.0] — 2026-11-11

### Added

- **`task_pool_like`, the concept twin of the `task_pool` interface** (`concepts/task_pool.hpp`, a new
  `concepts/` directory mirroring `interfaces/`). The interface stays, and stays the way to hold a pool chosen at
  run time by pointer or reference; the concept sits beside it, with `task_pool_adapter<Impl>` (the interface
  implemented by forwarding to any `task_pool_like` model, by value or as a view) and a `static_assert` that the
  interface satisfies its own twin. Under C++17 the same constraint is the `is_task_pool_like_v` trait, through the
  `TS_MOVEABLES_TASK_POOL` macro; `TS_MOVEABLES_HAS_CONCEPTS` says which.
- **`submit(F&&)` on `work_stealing_task_pool` and `inline_task_pool`**, constrained by a second concept,
  `pool_task`, beside their `submit(task)` override. Called on the concrete pool, the callable goes in as it is:
  the work-stealing pool allocates one node holding it (it was a node holding a `std::function`, two allocations
  once a capture outgrew the small buffer) and the inline pool just calls it. Move-only callables are accepted.
  Calls through `task_pool&` are unchanged.
- **`make bench-pool-dispatch`** (`benchmarks/pool_dispatch.cpp`): each pool called as itself and as `task_pool&`,
  interleaved rep by rep. On an 8-core Intel iMac the virtual call is within a few percent everywhere; with a
  48-byte capture the template path is 1.7x faster on the work-stealing pool and 8x on the inline pool.

### Changed

- **`parallel_for`, `parallel_for_each`, `parallel_reduce(_each)`, the scans, the sorts and `async` are templates
  over any `task_pool_like` pool** instead of taking `task_pool&`. Every existing call compiles unchanged: passing
  a `task_pool&` deduces the interface (virtual calls, as before), passing a concrete pool deduces it (direct
  calls). Code that took the address of one of these functions, or named its template arguments past the leading
  `Unroll`, needs updating.
- **`event_loop::post` writes the wake byte only when no wake is already pending**, so a burst of N posts from
  other threads costs one `write()` instead of N. The loop drains the pipe *before* clearing the flag, which is the
  whole argument for why no post can be lost; it is written out beside `enqueue_task`, and a new test drives 20,000
  ping-pong rounds (every post landing as the loop goes back to sleep) plus nested bursts.
- **Emitting a `moveable_signal` with no slots connected returns at once**, with no lock and no `shared_ptr` copy:
  an atomic slot count, written under the lock whenever the list is replaced, is checked first. The event loop
  emits its dispatch tap on every task, timer and fd event, usually with nobody listening; `make bench-dispatch`
  shows the loop's cost over raw kqueue falling from about 114 ns to about 88 ns per event.

### Tokenizer demo (not library API)

- **About 2x faster on one thread and on 8**, still token for token tiktoken's on every document of both
  vocabularies. An ASCII fast path for the split, classifying each byte once and measuring runs 16 bytes at a time
  with SSE2, handing anything non-ASCII to the original code, which stays as the reference
  (`make bench-tokenizer` now runs `split_check` first: every position of the corpus and of 300,000 adversarial
  texts must agree); a per-thread memo of pieces of up to 15 bytes; tables for one- and two-byte pieces built from
  the vocabulary; a 32,768-entry two-way merge cache; the split and the memo path forced inline. The benchmark
  reports a cold first pass beside the best-of-N, for us and for every library compared. The encoder is a template
  over the pool, and `tokenizer_bench --dispatch` times it both ways. See the README's BPE tokenizer section for
  the comparison with toktok, splintr, quicktok, HF tokenizers and the rest.

## [1.5.1] — 2026-11-11

### Fixed

- **CI on v1.4.0 and v1.5.0 could never pass**, though the library in both is unaffected: `webhook_ws_hub_demo`
  hung. Its fan-out scenario counted the first scenario's subscriber as still registered after it closed, but the
  close-semantics erratum in 1.4.0 made the hub drop a closed subscriber promptly, so the count it waited for never
  came - and the wait had no deadline, so every CI job sat at "Demos (self-verifying)" until GitHub killed it. Each
  scenario now waits for the earlier subscribers to leave and then for exactly its own, and every wait in the demo
  fails after 10 s instead of spinning. Neither tag was published as a GitHub release; take 1.5.1.

### Changed

- **`seqlock<T>` moves fail loudly where they can**, as `circular_buffer`'s do: a move samples the sequence number
  and throws `std::runtime_error`, leaving both sides untouched, if a write to the source - or, for move
  assignment, to the target - is in flight. Nothing on the read or write path pays; the cost is only at a move. The
  moves are therefore no longer `noexcept`. A reader in flight still cannot be detected without slowing every read,
  and the documentation says so. `quiescent()` exposes the check. `seqlock<int>` joins the moveability registry in
  `tests_moveability.cpp`.

## [1.5.0] — 2026-11-10

### Changed

- snicholls-core v0.5.1 (`third_party/core` at `bf529db`), a fix release with no API changes; the minimum stays
  0.5.0. `constexpr_for.hpp` is still C++17-clean, and core's CI checks that.

### Added

- **`seqlock<T>`** (`concurrent/seqlock.hpp`): one writer publishes a value, any number of readers take consistent
  copies, nobody waits. `write`, `read` (retries while a write overlaps), `try_read` (one attempt), `read_versioned`
  and `version` (change detection without comparing values). The value is held as atomic 64-bit words with
  release/acquire orderings - no fences, no data race on the payload - so ThreadSanitizer checks the whole protocol.
  `T` is trivially copyable and default constructible; one writer at a time. Moveable while quiescent. Five tests
  (in the concurrency suite, so the TSan stress repeats them); `make bench` gains a latest-value table against
  `synchronized<T>` and `std::shared_mutex`: at 8 readers with a paced writer, 2,762 M reads/s against 11.7 M
  (mutex) and 24.5 M (`shared_mutex`) on Linux, and the writer holds its rate where `shared_mutex` starves it.
- **Remote execution demo** (`demos/remote_compute`, `make demo-remote`): remote `std::async`, `std::invoke` and
  long jobs on named machines, over `net::tcp_stream` / `tcp_listener` and `mutex_task_pool`. Kernels are dispatched
  by a compile-time perfect hash; arguments travel field by field, little-endian, and a call whose signature hash
  differs between the two builds is refused. Mutual HMAC-SHA256 authentication, progress and cancel, health pings,
  sessions that survive a reconnect, UDP multicast discovery. The self-test runs the client and every worker in one
  process over 127.0.0.1, so CI exercises the whole protocol on one runner (Linux and macOS, plus ThreadSanitizer on
  Linux); CMake adds it as the `remote_compute_selftest` CTest. C++20 and POSIX, so not on MSVC; the library itself
  stays C++17. Aggregate reflection and callable traits come from snicholls-core (`reflect/struct_tuple.hpp`,
  `meta/callable_traits.hpp`). A demo, not library API: authenticated, not encrypted.

## [1.4.0] — 2026-11-10

### Changed

- **snicholls-core is a dependency** (header-only, standard library only): submodule `third_party/core` at v0.5.0,
  minimum 0.5.0. Clone with `--recurse-submodules`, or run `git submodule update --init`; the Makefile says so
  if the submodule is missing, and CI checks it out.
- `constexpr_for`, `constexpr_nest` and `unrolled_for` come from snicholls-core
  (`<snicholls/core/constexpr_for.hpp>`). Both libraries used to define
  `snicholls::constexpr_for`, so including both was a redefinition error; `utils/constexpr_for.hpp` now forwards to
  core's header and is deprecated. The code is identical; C++17 still works, because core keeps that header
  C++17-clean. The single-header builds inline core's header, so they still need nothing else. CMake takes core's
  include directory, reusing a copy of core the consumer added first, and as the top-level project it asserts one
  core version per build (`snicholls_core_assert_single_version`). An installed ts-moveables carries the one core
  header in its own tree (`include/ts_moveables/core`), so `find_package(ts_moveables)` needs no separate core
  install and never overwrites one. constexpr_for was the only definition the two libraries shared.
- The minimum standard is unchanged: C++17. CI builds and tests C++17 and C++20.

Five findings from an independent errata review by a downstream consumer
pinned at v1.3.1, worked in its priority order. Each was measured or
worked around downstream; the workarounds can go when a pin includes this.

### Added

- **`inline_task_pool`** — runs every task on the submitting thread,
  immediately, in submission order. A pool that does not pool, for
  **reproducibility**: analytics run in parallel inside a backtest complete in
  whatever order the scheduler chose, so anything depending on completion order
  — first result wins, the accumulation order of a floating-point sum — gives a
  different answer on a different run, and a backtest whose number moves when
  nothing changed is not evidence of anything. It needed no "deterministic
  mode" anywhere else, because `worker_count() == 1` is a signal every
  algorithm already respects: `parallel_for`, `reduce`, `scan` and `sort` take
  their serial path, `task_group` runs each unit as it is handed over, and
  `task_graph` walks its levels in order and each level in node order. A float
  sum on it matches the serial one **bit for bit**. Three tests.

- **`websocket_client` write-side backpressure** — `backlog()`, a
  `max_queue_bytes` bound (default 8 MB, 0 disables), and `rejected` in the
  stats. The server handle has had `backlog()` from the start; the client
  queued every send with no bound and no signal, so a producer could only
  discover it was outrunning the upstream by running out of memory.

### Fixed

- **Both send bounds were soft, and both refused oversized messages forever.**
  Found by writing the tests for the bound above, and the same two defects were
  in `tcp_connection::send()`.

  *Soft:* the bound was checked against bytes the loop had **appended**, but
  `send()` posts a task and returns — so a fast producer could post far past
  the cap before the loop caught up, and the bound was a suggestion. Both now
  count **in-flight** bytes (accepted, not yet appended) as well, reserving
  before checking so two threads racing for the last of the headroom cannot
  both get it, and releasing *after* the append so a byte is briefly counted
  twice rather than ever not at all. A test parks the loop so every accepted
  send stays in flight, then asserts the cap holds exactly.

  *Oversized:* `0 + size > bound` refused a single message larger than the
  bound even on an **empty** queue — so the bound doubled as an undocumented
  cap on message size, and a 10 MB message under an 8 MB bound was unsendable
  forever, the only symptom a `false` that retrying could never turn `true`.
  Both now refuse only when something is already waiting, the same rule the
  hub's replay ring follows for a chunk larger than its whole budget.

  *And one more, in `tcp_connection`:* `compact()` returned early when nothing
  had been sent — which is precisely the backed-up case, socket full and the
  queue just grown — so the backlog was never published and `send()` never
  refused. It had been masked by `send()` bumping the counter itself; once the
  loop became the only publisher, the existing backpressure test caught it.
  All three graded by negative control.

- **`event/clock.hpp` — the loop's sense of time is replaceable.** Timers were
  nailed to `steady_clock::now()`, which serves exactly one case and no other.
  The consumer that reported this needs the same strategy timers to run live,
  in replay at 0.01x–100x, paused and single-stepped — so with the clock
  hard-wired it carries its own `event_clock`, its own timer heap *and* its own
  pacer in parallel with the loop's. Three pieces of duplicated machinery to
  avoid one `now()`. A test pays the same tax in smaller currency: "does this
  fire after an hour" costs an hour, so it gets written as milliseconds and
  tests something subtly different, or does not get written.

  `loop.set_clock(...)` takes `manual_clock` (`advance`, `advance_to` — time
  moves on command), `scaled_clock` (`set_speed`, `pause`, `resume`) or
  `steady_clock_source` (the default, stated explicitly). `time_master`
  inherits it with no change, because it schedules through the loop's timers
  and had no clock calls of its own. Ties still break on the loop's sequence
  number, so same-deadline timers keep creation order whatever the clock.

  **A clock needs two methods, not one.** The obvious design is a `now()`
  callback and it is broken: the loop must also decide how long to block the
  **poller**, and that is a different number as soon as the timelines diverge.
  At 100x a virtual second is 10 real milliseconds, and a manual clock must not
  be waited on at all, since only an `advance()` will ever make its deadline
  arrive. Hence `block_for()` beside `now()` — without it a virtual clock
  either spins hot or sleeps through its own timers.

  **Speed changes re-anchor.** `set_speed(10.0)` an hour into a 1x run must not
  retroactively rewrite that hour, or the run jumps ten hours forward, which is
  not what anybody means by "speed up". Both ends re-anchor first.

  **The default costs nothing.** The loop holds a null clock pointer and calls
  `steady_clock::now()` directly — one predictable branch, no virtual call —
  and a test asserts the unchanged real-time behaviour. Six tests, including an
  hour-long timer that fires in no wall time, and a negative control: making
  the loop ignore the clock fails it.

### Fixed

- **`event_loop::stop()` could be lost during start-up, hanging the loop
  forever.** `run()` published `running == true` through `run_guard` and only
  *then* reset `stop_flag` — so the documented start-up pattern (start `run()`
  on a thread, spin until `running()`, then `stop()`) could land its stop in
  between. The flag was wiped, its `wake()` consumed by the first `iterate`,
  and the next `iterate(-1)` blocked with nothing left to wake it. **The
  consumer's CI hung for 8–9 hours** on both macOS and Ubuntu; rare in
  isolation, reliable under load.

  `stop_flag` is now cleared when a run *ends*, never when it begins, so
  nothing touches it while `running == true` is observable. The clear happens
  before `run_guard` lowers `running`, or a second `run()` could race it.
  One deliberate consequence: a `stop()` issued *before* `run()` is now
  honoured and `run()` returns immediately, where the entry clear used to
  discard it — refusing to start after a stop was requested is the more
  defensible of the two. Regression test runs the exact pattern 2000 times and
  is bounded, so a reappearance fails in seconds instead of reproducing the
  original multi-hour hang.

- **An abrupt peer loss never fired `on_close`.** `~websocket_protocol` marked
  the handle disconnected but announced nothing, so a handler only ever ran for
  a peer polite enough to send a Close frame — and the common case in
  production is the opposite: a crashed tab, a killed process, a pulled cable.
  A hub that unsubscribes on close therefore kept fanning out to a peer that
  had gone, and kept counting it, until the idle timeout; the consumer measured
  `subscribers() == 1` five seconds after the peer left, against milliseconds
  for a comparable server. `on_close` now fires with **1006** (`ws_abnormal_closure`,
  which RFC 6455 reserves for exactly this and forbids on the wire), using the
  same `open.exchange(false)` guard `send_close` uses so exactly one side
  announces.

- **`websocket_client::close()` sent no Close frame**, so RFC 6455 §7.1.2 was
  not met and the peer saw a bare EOF — reporting 1006 and making every
  *deliberate* close indistinguishable from a crash. It now sends Close(1000),
  flushes, and half-closes so the FIN follows the frame rather than racing it.
  Written directly rather than through `queue_out`, whose failure path would
  have fired `on_close` twice for one close.

### Added

- **`websocket_client::send_binary()`** — the client could always carry binary
  (`queue_out` has taken an opcode from the start); only the public door was
  missing, so callers with arbitrary bytes had to encode them as text. The
  consumer was hex-encoding at 2× the bytes and CPU, and had moved its object
  sender to the server side to avoid the asymmetry. Mirrors
  `websocket::send_binary`.

- **`ws_broadcast_hub::mount_ws()` and `set_poster()`.** `mount()` was the only
  way to obtain the poster `publish()` needs from a foreign thread, and it
  always registered an ingest route as well — a write endpoint the application
  never asked for, and a reachable one, since no-Origin callers are allowed by
  design. `mount_ws()` registers the read side alone, `set_poster()` gives the
  poster with no routes at all, and an empty `ingest_path` to `mount()` now
  means "do not register".

- **`net/tcp.hpp` — `tcp_stream` and `tcp_listener`**, a plain TCP byte stream
  with deadlines. The library had a reactor, an HTTP server and a WebSocket
  client, and no way to just move bytes; the consumer shipped ~250 lines of
  POSIX as a documented stopgap.

  Blocking **with deadlines**, deliberately: the deadline is computed once and
  respected across `EINTR` and partial transfers rather than being restarted by
  each retry, which is the usual way a one-second timeout quietly becomes
  unbounded. A timeout reports `ETIMEDOUT` so it is distinguishable from EOF,
  which reads as 0.

  `shutdown()` is the one call safe to make while another thread is parked in
  `read()` or `write_all()`, and the distinction from `close()` is load-bearing:
  closing an fd another thread is about to use is a use-after-free with extra
  steps, since the number is immediately reusable and the racing read can end up
  pointed at somebody else's socket. A `transport_delegate` plugs in, so TLS is
  `s.set_transport(ctx.connect(host))` — verified to compile and run, not just
  asserted. Ten tests.

- **`tcp_connection` and `tcp_acceptor`** — the reactor-driven half of the same
  header: many connections on one loop thread, nobody blocking. `on_data` hands
  the handler the connection's **own** read buffer, so whatever it does not
  consume stays for the next readable event and a length-prefixed frame
  arriving in pieces costs nothing to handle. `send()` is **bounded**: above
  `write_high_water` it returns false and queues nothing, rather than accepting
  everything and growing until the process dies — which is the unbounded
  client-side queue the errata asked to be able to see coming — and `on_drain`
  says when to resume, so nobody polls `backlog()`.

  An open connection **owns itself**, which is the difference between an API
  people can use and a trap. The natural spelling —
  `acc.on_accept([](auto c) { c.on_data(...); })` — used to do nothing at all:
  `c` is a handle, it dies when the handler returns, and the watch deliberately
  holds only a weak reference, so the socket closed and the peer saw a
  connection accepted and then hung up on. Caught by the tests before it
  shipped, and confirmed by a negative control. Self-ownership is released in
  `teardown()`, which every path reaches, and the acceptor tracks what it
  accepted so closing it closes them. Four tests.


## [1.3.1] — 2026-09-29

### Fixed

- **A data race on the exception object thrown out of `parallel_for`,
  `parallel_reduce`, `parallel_scan`, `parallel_sort`, `task_graph::run` and
  `task_group::wait`** — found by the 20x TSan stress added in 1.3.0, on run
  **16 of 20**. A single TSan run never saw it, which is the entire argument
  for having added repetition.

  The shared chunk state is held by `shared_ptr` and deliberately outlives the
  call: a pool task that starts late finds the cursor exhausted and retires
  without doing anything. The comment said such a task "touches nothing but the
  gate", and that was wrong — dropping the last reference destroys the state,
  and with it the `exception_ptr` the error slot was still holding. So a worker
  thread could run `~runtime_error` and free the message buffer while the
  caller was inside its `catch` block reading `what()`. TSan caught exactly
  that: `operator delete` on a pool thread against `strlen` on main.

  The fix removes the possibility rather than narrowing the window.
  `error_slot::take()` **moves** the exception out under the lock, so the
  caller's local is the sole owner before the rethrow and no other thread has a
  reference left to drop. The rethrow-in-place counterpart is gone rather than
  fixed, so it cannot be reintroduced by accident. `task_group`'s destructor
  also releases any unreported exception on the owning thread instead of
  leaving it to whichever pool task drops the last reference.

- **`tests_moveability.cpp` could not build on Windows**, breaking both MSVC
  jobs while all six POSIX ones stayed green. It asserted on `event_loop`,
  `time_master` and the HTTP and WebSocket types unconditionally, but those are
  POSIX-only and compile to nothing on Windows — so the assertions were not a
  stricter test, they were a test that could not compile. Each is now guarded on
  the same macro the component itself uses, including `websocket_client`'s own
  rather than its parent's.


## [1.3.0] — 2026-09-29

The parallel-algorithms release, plus a hardened CI. Additive throughout —
nothing that worked in 1.2.1 behaves differently.

### Added

- **`task_graph`** (`concurrent/task_graph.hpp`) — a dependency graph run level
  by level on a pool, with `precede()` spelled as `stl-topological-sorting`
  spells it. It answers a different question from a topological sort: a
  sequential sort returns one linearisation, this returns the **levels** —
  antichains whose members can all run at once. The order is the by-product;
  the concurrency is the product.

  `depth()` and `width()` are public because they are the graph's own ceiling
  and no amount of hardware moves them: width is the most parallelism that
  exists, depth is the critical path and a hard serial floor. A chain has depth
  *n* and width 1 and runs at serial speed on any number of cores; every level
  also pays a join, so a deep narrow graph can finish slower than one thread.
  Cycles throw `task_graph_cycle` with a count of the stuck nodes. Not a graph
  library — no traversal, no paths, no components.

  The shared-frontier parallel Kahn was considered and declined: it removes the
  per-level join and pays for it with every worker contending on the one
  counter each finishing node must touch. Level-synchronous is simpler and
  usually faster on a multicore box. Computing the levels is O(V+E) and
  sequential on purpose — it is bookkeeping over the edges, not over the work.

- **A Burrows-Wheeler demo over DNA** (`demos/bwt_dna_demo.cpp`, `make
  demo-bwt`) — a demo rather than a component, because a compression transform
  has no business inside a concurrency library, but an unusually good way to
  show the parallel algorithms composing into something real. The suffix array
  is built by prefix doubling, where each round is literally a `parallel_sort`
  followed by a prefix scan: a flag per adjacent pair saying "these differ",
  and the **inclusive scan of those flags is the new rank** — the renumbering
  step *is* a scan rather than merely using one. Dependency-free, including of
  the author's own `base-encode-decode`, whose 2-bit ACGT packing inspired the
  alphabet but is not linked.

  Measured on 400k bases: **3.72x** over the same code path with one worker,
  which tracks `parallel_sort`'s ceiling rather than `parallel_reduce`'s
  because each of the log2(n) rounds synchronises. It makes no claim against
  `libdivsufsort`, which would win; the point is composition. The inverse
  transform is deliberately left serial — it is a pointer chase through the LF
  mapping where each step depends on the last, and its character counts are
  4-256 entries, far under the ~128-element crossover the benchmark measured
  for a parallel call to be worth making.

- **`task_group`** (`concurrent/task_group.hpp`) — fork/join over any
  `task_pool`. `run()` to fire work, `wait()` to join and rethrow the first
  exception any task threw. Three decisions: exceptions are collected rather
  than lost, the destructor waits (a forgotten `wait()` should stall visibly,
  not let tasks write to a dead frame), and **the waiting thread runs tasks
  too** — which is what makes a group safe to nest. A group waited on from
  inside a pool task occupies a worker; if every worker did that with none
  left to run what they wait for, the program stops. `run()` therefore keeps
  the closure in the group as well as offering it to the pool, and exactly one
  of the two executes it. Nested groups degrade to serial instead of
  deadlocking, which is verified by a test on a deliberately two-worker pool.

- **`parallel_reduce` / `parallel_reduce_each`** — map-reduce. `map(i)` is the
  map, `reduce(a,b)` the fold; there is no separate `parallel_map_reduce`
  because that is what this already is.

  **The result is deterministic**, and that is the design decision worth the
  note. Each chunk folds its own elements locally, then the per-chunk results
  are folded **in chunk order, never completion order** — so the answer does
  not depend on how the scheduler interleaved the work and a floating-point sum
  is reproducible run to run. Completion-ordered reduction is the obvious
  implementation and what TBB's `parallel_reduce` does by default; it is also
  how a total that will not reconcile gets into a support ticket. Verified
  bit-identical across 50 runs. A consequence worth having: `reduce` must be
  associative but need **not** be commutative, so string concatenation and
  matrix products are safe here — tested with a 26-way concatenation that comes
  back in alphabetical order.

- **`parallel_inclusive_scan` / `parallel_exclusive_scan`** — prefix fold,
  returning the grand total. Three passes: per-chunk totals, a serial prefix
  over those (there are only a handful), then each chunk re-walked from its own
  offset. Deterministic for the same reason reduce is. The cost that buys is
  stated rather than hidden: the data is traversed **twice**, so a parallel scan
  moves about twice the memory a serial one does and only wins once there are
  enough cores to pay that back.

- **`parallel_sort` / `parallel_stable_sort`** — sort *k* runs in parallel, then
  merge pairwise in log2(*k*) rounds with the merges of each round running in
  parallel. Uses `std::sort`/`std::stable_sort` and `std::inplace_merge`,
  because those are tuned and a worse quicksort here would add nothing; what
  this contributes is the scheduling. Two caveats stated up front:
  `std::inplace_merge` allocates when it can, and each merge round halves the
  available parallelism, so the ceiling is well under the core count.

  Measured (`make bench-parallel`, 32 threads, 8M elements): reduce **15.7×**,
  inclusive_scan **4.6×**, sort **4.7×** — the last two exactly as the two-pass
  and merge-round arguments predict.

- **A compile-time moveability gate** (`tests/tests_moveability.cpp`). The
  library's pitch is that immovability is imposed by the standard, spreads
  virally, and is cured here — so a component that is *accidentally* immovable
  falsifies it, and that is easy to do by accident (one raw `std::mutex`
  member, or a user-declared copy constructor, which silently suppresses the
  implicit move). The claim is now a `static_assert` over every shipped type
  rather than a paragraph, with the three deliberate exceptions asserted as
  immovable and each given its reason.

- **What an HTTP engine behind someone else's interface needs**, found by
  building one: the TSMoveables engine behind an application's
  `HttpServerInterface`, measured against its httplib engine.
  - `response_stream::abort()` ends a streamed body as a failure. `end()` sends
    the terminal chunk, which makes a broken SSE feed look finished. On
    HTTP/1.1 `abort()` closes the connection, because nothing else can signal
    the failure. On HTTP/2 it resets only that stream, through a new
    `protocol_delegate::abort_stream()` hook. The hook defaults to "cannot",
    and when a protocol cannot, the session closes the connection instead.
  - `server::stop_accepting()` closes the listener and keeps open connections.
    It's the first half of a graceful stop: take no new work, let the work in
    hand finish, then `shutdown()`.
  - `request::peer` holds the client's numeric address. Before this there was
    no way to read it from a handler.
  - `synchronized_waitable::update_one()` mutates the value and wakes one
    waiter, for changes only one waiter can use.

### Fixed

- **`mutex_task_pool` woke every idle worker for each task.** `submit()` went
  through `synchronized_waitable::update()`, which calls `notify_all`, so a
  large pool ran a thundering herd on every hand-off. The measured p95 grew
  with pool size: loopback HTTP hand-off, x86-64 macOS, 32 threads.

  | Pool size | p95 with `notify_all` | p95 with `notify_one` |
  |---|---|---|
  | 4 workers | 103 µs | 81 µs |
  | 56 workers | 458 µs | 87 µs |

  `submit()` now uses `update_one()`. Shutdown still wakes every worker. The
  HTTP engine benchmark found this: sequential keep-alive `GET /health` went
  from p95 534 µs, five times httplib, to 111 µs, level with httplib.
- **Stream handles now read a published closed flag.**
  `response_stream::write()` and `open()`, and `responder::connected()`, used
  to judge "connection gone" by the session object expiring. Any task still
  posted to the loop holds that object alive. They now read a flag the loop
  sets when the connection closes, so a producer on a worker learns of a
  disconnect deterministically. This is hardening, not a fix for an observed
  failure: in testing, the lifetime signal also arrived promptly, and a
  negative control could not make it fail.

- **`work_stealing_deque` was immovable by accident rather than by decision.**
  Its deleted copy constructor suppressed the implicit move and nothing
  recorded that this was intended. It is the one type here that should *not*
  get the library's usual treatment: everything else is moveable because
  immovability was imposed by a member and spread virally, whereas this one's
  address is part of its contract — thieves hold a pointer and steal
  concurrently, so a live deque that moved would strand them, the same reason
  a `std::mutex` cannot move. The move is now deleted explicitly with the
  reasoning recorded, which turns a future `= default` into an argument rather
  than an accident and makes `std::vector<work_stealing_deque<T>>` — which
  would reallocate and break live thieves silently — a compile error.

- **The amalgamation gate now checks what is in the single header, not just
  that it compiles.** The old `check-amalgamate` built a one-line HTTP/1.1
  server, so it proved the committed file was fresh and compiled and said
  nothing about its contents. That is how `http2.hpp` went a whole release
  missing from the drop-in while h2spec graded it 147/147. The gate now makes
  two checks from opposite sides.
  `scripts/check_amalgamation.py` requires every header in the tree to be in
  `single_include/ts_moveables.hpp`, unless it is on an explicit opt-in list
  (TLS and `websocket_deflate.hpp`, which link a third party). It also fails
  if an opt-in header leaks in, if two headers share a basename (the
  amalgamator would silently keep only one), or if `single_include/` holds a
  file nothing regenerates. `tests/amalgamation/drop_in.cpp` then compiles against
  `single_include/` alone and uses every shipped component. Negative control:
  removing `http2.hpp` from the umbrella again fails both checks.
- **`single_include/ts_server.hpp` is removed.** No target had regenerated it
  since the file was renamed to `ts_http_server.hpp`, so it still reported
  version 1.1 and the drift check could not see it. Copy
  `ts_http_server.hpp` or `ts_moveables.hpp` instead.
- **The banner of `ts_http_server.hpp` named it `ts_server.hpp`.** The
  amalgamator now takes the banner name from the output file.

## [1.2.1] — 2026-09-24

### Fixed

- **A 1.2.0 test asserted a property of the machine rather than of the code**,
  and failed CI on Windows MSVC, CMake Windows and CMake macOS. The library
  itself was never wrong — `parallel_for` behaved correctly on every platform,
  and only the bundled test failed — but a release that does not pass its own
  CI is not a release, hence this patch.

  The test put 256 expensive elements at the front of a 4096 range and asserted
  no single thread did all of them. Default grain is `ceil(n / (workers × 4))`,
  so on a two-core runner it is 512 and the whole expensive prefix sits in
  chunk 0: one thread does all 256, *correctly*, because the range was never
  divided anywhere near them. On a 32-thread machine grain is 32, the prefix
  spans 8 chunks, and it spread — so the test encoded "big machine" as an
  assumption, passed locally, and failed on every small runner. Not flaky;
  arithmetic.

  Grain is now explicit, so the prefix spans 16 chunks at any core count, and a
  gate parks the first thread entering the body until a second arrives — a lone
  thread draining the range while workers are still starting is also correct
  behaviour, and was the other half of the coin flip. The gate opening is now
  the assertion: a fixed-slice implementation would hand the whole prefix to one
  worker, which would wait out its deadline and **fail** rather than skip.
  Confirmed by negative control, plus 30 consecutive runs and 16 concurrent
  instances under full CPU saturation. The companion "spread across threads"
  test had the same latent flaw and the same fix; both now use an explicit
  two-worker pool so CI and a workstation run the same thing.

### Added

- `make bench-parallel` runs in CI as an informational step on all six build
  platforms, with `--quick` to fit a runner's memory and time budget and
  `--markdown` to render in the job summary.


## [1.2.0] — 2026-09-24

The data-parallel release. Additive throughout - nothing that worked in
1.1.3 behaves differently.

### Added

- **`parallel_for` and `parallel_for_each`** (`concurrent/parallel_for.hpp`) —
  data-parallel loops over any `task_pool`, so the same call runs on the
  shared-queue, sharded, MPMC or work-stealing pool and a benchmark can swap
  between them without touching the loop. Both block until every element is
  done and rethrow the first exception a body threw once the rest have settled.

  Two decisions carry it. **Chunks are claimed from a shared cursor, not handed
  out as fixed slices** — one slice per worker is only correct when every
  element costs the same, which is exactly the assumption that fails; claiming
  makes an imbalance cost one chunk instead of one slice. And **the calling
  thread runs chunks too**, which is what makes the call safe to nest: a
  `parallel_for` inside a pool task occupies a worker while it waits, so if it
  waited passively and every worker did the same there would be no thread left
  to run the work they were all waiting on. Because the caller drains the same
  cursor it can finish the range alone, and nesting degrades to serial rather
  than deadlocking. Verified by negative control — with caller participation
  removed, the nested test hangs.

  Measured with `make bench-parallel` on a 32-thread machine: a compute-bound
  body reaches **17.1x**, a memory-bound one plateaus at **5.7x (~79 GB/s)**
  because cores do not add memory bandwidth. The parallel call pays for itself
  from roughly **128 elements** of a non-trivial body and loses below that. The
  default grain (~4 chunks per worker) lands within 5% of the best hand-picked
  value, while grain 1 is 10x worse.

- **`constexpr_for`, `constexpr_nest` and `unrolled_for`** (`utils/constexpr_for.hpp`)
  — compile-time loop unrolling. `constexpr_for<Start, End, Inc>` supports a
  step including a negative one, forwards trailing arguments to every
  iteration, and hands the body `std::integral_constant` rather than a bare
  value **so the index is usable as a template argument** — a function
  parameter is never a constant expression, which is usually the whole reason
  to unroll by hand. `constexpr_nest<E0, E1, ...>` does the same for nested
  loops to any depth (`<2,3>`, `<2,3,4>`, `<2,2,2,2>`), every index constant.
  `unrolled_for<N>` covers a run-time range with a tail.

  Implemented by folding an `index_sequence` rather than recursing: the
  recursive spelling instantiates one template per iteration, so template depth
  grows with the count and meets the compiler's instantiation limit a few
  hundred iterations in. The fold is depth 1 at any count. C++17 throughout,
  which is the library's declared floor.

  The benchmark also prints hand-unrolling against not, and the honest result is
  that **it is a wash** — 3.4% spread across factors 1 to 16 on a streaming
  body, i.e. noise, because the compiler already unrolled it. `constexpr_for`
  earns its place where a compiler unroll cannot help at all: bodies that must
  be instantiated per index.


## [1.1.3] — 2026-09-11

### Added

- **The `/ws` envelope carries an `epoch`** — a per-hub-lifetime id, constant
  for every frame one hub sends and different for the hub that replaces it:
  `{"epoch":…,"seq":…,"ts_ms":…,"topic":…,"payload":…}`. `seq` restarts at 1
  when the hub does, and the natural consumer — remember the last `seq`, ignore
  anything not above it — is correct within a lifetime and **silently wrong
  across one**: after a restart every frame looks older than what the consumer
  already has, so it discards all of them, forever, with the socket up and
  frames arriving. No error, no gap, nothing to notice. That is not a
  hypothetical: it cost a downstream consumer (super-log) **11 hours of journal
  and 5 hours of an uplink** on a single restart, found only because somebody
  read a dashboard. The rule for a consumer is now: compare `epoch` first, and
  if it changed, drop the watermark and resynchronise rather than filter
  against it.

  The value is deliberately **random-looking rather than a timestamp**.
  Distinctness is the entire requirement — `ts_ms` already carries time on every
  frame — and a clock-derived id answers the distinctness question wrongly in
  exactly the cases that matter: an NTP step backwards, a VM restored from
  snapshot, a container with a coarse clock restarting fast, any of which hand
  two different lifetimes the same id or make it go backwards. It mixes
  wall-clock ms, a process-local counter and the object address through a
  splitmix64 finalizer, so it does not leak a readable clock that a consumer
  might start treating as ordered. `0` is reserved for "unset". Also on
  `hub.epoch()` and `stats::epoch`, so a health endpoint can serve the same
  value the wire carries. Three tests, including 256 hubs constructed inside one
  millisecond all getting distinct epochs — the case a clock-derived id fails —
  and a restart test confirmed to fail when the epoch is made constant.

- **`config::max_topics` caps distinct topic cardinality** (default 4096; 0
  disables). Nothing bounded this before: a topic is whatever a publisher named,
  a ring is created the first time one is seen, and both the count bound and the
  byte bound are *per topic*, so cardinality multiplied them rather than being
  capped by them. Measured at **20,000 topics → ~140MB RSS** holding almost no
  history, because the cost is the ring and the map entry, not the frames. A
  publisher deriving a topic from a request id, a user id or a filename arrives
  there by accident; anyone with reach to an ingest endpoint arrives on purpose.

  Over the cap the **least recently published** topic's history is dropped —
  not the newest, which would let whoever got there first squat the map.
  **Delivery is never affected**: subscribers of any topic, capped or not,
  receive every message; only replay depth is at stake, and only for topics
  nobody has published to lately. Subscribing no longer creates a ring either
  (`ring_find` rather than `ring_for` on the replay path), so `/ws` is not its
  own cardinality vector. `stats` gains `topics` and `topics_evicted` — a
  climbing `topics_evicted` against a flat `published` is the signature of
  unbounded topic naming. Four tests; the eviction-order one was **rewritten
  after a negative control showed the first version passed even when eviction
  took the newest topic** — it now asserts the cold topic's history is gone as
  well as the hot one's surviving, and fails under that control.

- **`origin_policy::allows(const request&)` and
  `ws_broadcast_hub::origin_allowed(const request&)`** — the 1.1.2 `Origin`
  check as one call from inside a handler. It guards the handlers `mount()`
  registers and nothing else, which reads more broadly than it is: routes match
  in registration order and first match wins, so a consumer's own route on the
  same path registered *before* `mount()` shadows the hub's guarded one; and
  `publish()` takes a topic and bytes, with no request to read an `Origin` from,
  so it cannot check one. Both are by design, and together they mean a
  hand-written ingest route is guarded by its author, not by the hub. Found the
  way these things are: a downstream consumer (super-log) took 1.1.2, confirmed
  `/ws` was refusing foreign origins, and found its own `/ingest` route still
  publishing them — the check was working and the request was never reaching it.
  Documented on `mount()`, in the header comment and in the README, because the
  fix is one line and the failure is silent. No behaviour change.

## [1.1.2] — 2026-09-11

A security release. The one fix that names it is the `Origin` check below —
everything else had been sitting in `[Unreleased]` and ships alongside it.

### Security

- **A WebSocket upgrade accepted any `Origin`, so any web page could read a
  loopback server's streams.** This is the one asymmetry that catches nearly
  everyone: browsers do *not* apply the same-origin policy to WebSockets. A
  `fetch()` to `http://127.0.0.1:7333/` is stopped before it leaves the page; a
  WebSocket to `ws://127.0.0.1:7333/` is not. So any page the developer happened
  to visit could open `ws://127.0.0.1:<port>/ws?topic=*` against a
  loopback-bound `ws_broadcast_hub`, and read every stream on it — with
  `replay_on_connect`, the backlog too. Binding to loopback reads like a
  boundary and is not one: the browser is already on the loopback side, and the
  browser is what is asking. Found by an independent security review of a
  downstream consumer (super-log), which completed a raw RFC 6455 handshake
  carrying a foreign `Origin` against a loopback hub and got `101` plus live
  frames; the exposure there was OS logs, ssh auth failures, git, DNS and
  outbound connections, on a fixed and documented port.

  The handshake is the only place that can refuse this, and the only evidence it
  has is the `Origin` header — worth exactly as much as the fact that a browser
  attaches it to every cross-origin socket and will not let script take it off.
  New `http::origin_policy` (`http/config.hpp`), carried on `ws_config::origin`
  and `ws_broadcast_hub::config::origin`, checked in `websocket_route` **before
  the 101** and in the hub's ingest handler before the publish:

  - no `Origin` header at all → **allow**. curl, a native client, a webhook
    sender: no browser, so no drive-by, and none of them send one.
  - loopback `Origin` (`localhost`, all of `127.0.0.0/8`, `::1`) → **allow**.
    A page served from localhost is the tool's own console, which is the common
    shape for a local server and the case a blanket reject breaks.
  - listed in `origin.allow` → **allow**. The deployed browser app's real
    origin, matched as one exact serialised origin, case-blind, no wildcards.
  - anything else → **403, no upgrade**. `null` is not loopback and not
    special: it names nobody, so it faces the allowlist like any other value.

  Lookalikes are refused by construction, because this is the check that always
  gets caught by them: the host is parsed out and matched whole, never by
  substring or suffix, and a value carrying a path, userinfo, query or fragment
  is not an origin at all and is refused rather than read generously — so
  `http://localhost.evil.example`, `http://127.0.0.1.evil.example` and
  `http://evil.example/@localhost` are all rejected.

  **The same policy closes the write side**, which the review raised separately
  as CSRF into `/ingest`. A cross-origin `no-cors` POST with a `text/plain` body
  is a "simple request": it crosses with no preflight to refuse, and the page
  never needs to read the response to have injected a forged event. Answering
  with CORS headers was never the protection. But the browser attaches `Origin`
  to that POST too, so checking it is sufficient — and sufficient *without the
  endpoint speaking CORS at all*, which means a publisher using `no-cors`
  deliberately keeps working from an allowed origin, unchanged.

  What this does **not** claim: no-Origin is allowed, so it is not a defence
  against a non-browser process already on the loopback side. That process has
  local code execution, which is a boundary this check was never at.

  **This changes a default and can refuse connections that previously
  succeeded** — deliberately, since the old default was the vulnerability. A
  browser app on a real domain adds that origin to `origin.allow`; a server that
  genuinely wants any origin says so once with `origin_policy::any()` rather
  than being talked out of the default one exception at a time. Five tests,
  including the review's own repro and its control: the same foreign `Origin`
  that is refused `403` by default gets `101` under `any()`, so the tests grade
  the check rather than observing a broken connection.

### Added

- **`wss://` on `websocket_client`**, via a `transport_factory` on the config —
  the same two-axis split the server uses, so the client header still does not
  know what TLS is. `openssl_client_context` is the OpenSSL half:
  `TLS_client_method`, TLS 1.2 floor, SNI, optional ALPN.
  **Peer verification is on by default** and must be disabled by name
  (`insecure_skip_verify`). Both required checks are made — the chain must be
  trusted *and* the certificate must match the host dialled, the second being
  the one usually forgotten and exactly what an interception proxy exploits.
  A `wss://` URL with no transport is refused rather than downgraded to
  plaintext. Four tests, and the two refusal tests were confirmed to fail when
  verification is switched off, so they test the check rather than observing a
  broken connection.
- `make bench-wss` — ws against wss on the same path, swept by payload size,
  and in CI. The ratio is **0.58–0.88**, best at small payloads and worst at
  large ones, which falsifies the obvious prediction: the fixed per-record cost
  is not what dominates, per-byte encryption is.
- `transport_delegate::start()` — the outbound case. A server transport is
  driven by bytes that arrive; a client must send the ClientHello before there
  is anything to react to. Default no-op.

### Fixed

- **`ws_broadcast_hub`'s replay ring was unbounded in bytes.** `ring_capacity`
  bounded the ring by chunk *count* while the subscriber queues beside it were
  bounded by count and bytes - and a chunk is whatever one producer batched,
  up to `max_message_bytes`, so the worst case was `ring_capacity` x 1MB per
  topic. Not theoretical: a 20-minute soak feeding one topic at ~290 frames/s
  (super-log against 250 Binance streams) held 66MB of live reachable heap in
  a single ring and climbed ~3MB/min, with `leaks` reporting zero - every
  byte was still referenced, which is exactly why no leak tool would ever
  have caught it. The ring now carries a byte budget, `config::ring_bytes`
  (default 8MB, mirroring `max_queue_bytes`; 0 restores count-only), evicting
  oldest-first until under budget but never the frame just pushed, so a chunk
  larger than the whole budget still replays itself. Quiet topics keep their
  full count-depth replay; only oversized history is trimmed. `stats` gains
  `ring_bytes` - the number that would have shown this growth on any
  dashboard - and the new unit test proves the bound holds, the survivors are
  the newest, and the surviving run is gapless.

- **`websocket_client` memmoved its whole read buffer once per frame.** The
  inbound path consumed frames with `in.erase(0, n)`, which shifts everything
  behind the frame just consumed - so draining a window full of small frames
  cost O(bytes x frames), quadratic in the batch. It now consumes with an
  offset and compacts only when the consumed prefix is worth a single memmove,
  the same idiom `h2_stream::out_buf` and the hub's queues already used.
  Measured on the ws/wss benchmark: **+42% at 1 KB, +61% at 4 KB, +87% at
  16 KB**, taking peak throughput from 838 MB/s to **1,571 MB/s**.
- **`websocket_client` gave up on the first resolved address.** A non-blocking
  `connect()` to a dead address returns `EINPROGRESS` exactly like a live one -
  the refusal only surfaces later through `SO_ERROR` - so taking the first
  address that did not fail immediately silently commits to the wrong one. A
  host with both AAAA and A records where only one is listening therefore
  failed every time; `localhost` resolving to `::1` ahead of `127.0.0.1` is the
  everyday version, and it is how this was found. The client now keeps the full
  candidate list and falls through to the next address on refusal.

## [1.1.1] — 2026-08-16

### Fixed

- **CI hardening found while shipping this release.** Autobahn was being graded
  *twice* — its `if:` matched both x86-64 Linux jobs while the comment above it
  said once was enough — and the step is now bounded (`timeout-minutes: 20`)
  after four runs where it hung and took the whole runner down with it, losing
  every other result on that machine. The step also now distinguishes "the
  grader could not run" from "the grader found failures", which
  `run_autobahn.sh` has always reported separately but the workflow collapsed
  together. The hang itself is undiagnosed and recorded in FUTURE_DIRECTIONS §11,
  along with two other gaps in the gates: the amalgamation check compiles only a
  one-line HTTP/1.1 program (which is why it never noticed the missing HTTP/2),
  and a local Autobahn run reaches 404 of the 517 cases CI grades, so passing
  locally is not evidence about that suite.

- **`http/http2.hpp` was missing from the umbrella header**, so HTTP/2 — graded
  147/147 by h2spec and headlined in the README — was unreachable both from
  `#include "ts_moveables.hpp"` and from the amalgamated `single_include/`
  drop-in that the README tells people to copy. Nothing was wrong with the
  HTTP/2 code; it simply was not wired into the two entry points most users
  consume, and no comment anywhere claimed the omission was deliberate. Caught
  by auditing the release assets rather than by a test, which is why
  `check-amalgamate` now has company: the drop-in smoke test compiled a
  one-line HTTP/1.1 program and so could never have noticed.

## [1.1.0] — 2026-08-14

### Added

- `websocket_client` (`http/websocket_client.hpp`) — the **outbound** half of
  WebSocket, which is what makes the broadcast hub a *relay*: N upstream feeds
  in, one fan-out core, M browsers out, on one reactor. Auto-reconnect is the
  default, with exponential backoff and **full jitter** (undithered backoff
  resynchronises a fleet of relays into a thundering herd when a feed restarts),
  and the backoff counter is forgiven only by a session that outlives
  `session_grace` — connecting is not the same as working, and a server that
  accepts then drops must not reset the delay every attempt. `close()` is final,
  so shutdown never races the retry timer. RFC 6455 at this end: client frames
  are masked with a fresh key per frame (§5.3), a masked *inbound* frame fails
  the connection (§5.1), and `Sec-WebSocket-Accept` is verified rather than
  assumed — a plain `200 OK` is not an upgrade, and there is a test that says so.
  Survivability is tested by killing the upstream and requiring the client to
  come back on its own.

- `intern_pool<T, Hash, Eq>` (`concurrent/intern_pool.hpp`) — content-addressed
  interning ("hash-consing"): identical values collapse to a single shared,
  immutable instance, so equal data is stored once and compared by pointer.
  Self-cleaning via weak references (memory bounded by the live working set, not
  history), collision-safe (the hash selects a bucket, an exact `Eq` compare is
  the authority — distinct values never alias), and thread-safe. `find()` probes
  without allocating; `snapshot()` reports interned / hits / live.
- `ws_broadcast_hub::ingest_handler(topic)` — a fixed-topic ingest handler, so
  several independent webhook endpoints can run on one server
  (`srv.post("/hook1", hub.ingest_handler("hook1"))`, `"/hook2"`, …), each
  feeding its own topic and the wildcard firehose.
- `websocket::send_text_shared(shared_ptr<const std::string>)` — fan a single
  immutable payload out to many sockets without copying it into each send.

### Changed

- **`ws_broadcast_hub` fan-out no longer copies the frame per subscriber.** Each
  subscriber queue and the replay ring now hold a `shared_ptr<const std::string>`
  to one framed message instead of a private copy, and the pump uses
  `send_text_shared`. Publish cost stops scaling with payload × subscribers:
  in an isolated fan-out benchmark, ~6× faster at small frames and up to ~87×
  faster at 8 KB × 1000 subscribers (where it previously spent ~2 ms per publish
  purely copying). Behaviour is unchanged; only the copies are gone.
- **`intern_pool` is now moveable.** It shipped non-movable on the reasoning that
  "identity is the point" — which holds for *copy*, since two pools would fork
  the identity domain and `a == b` would stop implying `ptr_a == ptr_b`, but not
  for *move*, which relocates the one pool while every `shared_ptr<const T>`
  already handed out stays valid and canonical. A component of this library that
  could not be a member of a moveable object was arguing against the library's
  own thesis. It now holds a `moveable_mutex`, so the move is checked rather
  than trusted: moving a pool out from under a thread inside `intern()` throws
  instead of being undefined.
- The helpers shared out of the logger and the hub live in **`snicholls::utils`**,
  not `snicholls::detail`. The latter collided: any translation unit with both
  `using namespace snicholls;` and `using namespace snicholls::http;` — which
  every benchmark and demo here has — then saw two `detail` namespaces and every
  mention of one became ambiguous.

### Fixed

- `tests/tests_intern_pool.cpp` was missing from `CMakeLists.txt`, so the three
  CMake CI jobs would have failed at **link** time on the missing
  `run_intern_pool_tests()` symbol while `make test` (which globs) stayed green.
  Added, plus `scripts/check_test_registry.py` — run by `make check-tests` and on
  every CI job — so the list and the directory cannot drift apart again. It
  checks both directions: a file listed but deleted breaks `cmake` configure for
  everyone who clones.

## [1.0.0] — 2026-07-29

First tagged release. The library has been in development since 2010; this is
the point at which the API is committed to, not the point at which it began.

`find_package(ts_moveables)` is exported with `SameMajorVersion` compatibility,
so from here a breaking change to any public interface means 2.0.0.

### The one rule

Every synchronisation primitive in the C++ standard library is immovable, which
means any class holding one loses the rule of zero. This library makes them
moveable under a single contract — **move only when quiescent** — so a class
with a mutex, a condition variable or a lock-free ring inside it can go back to
being an ordinary value type.

### Moveable primitives

`moveable_atomic`, `moveable_mutex` (plain, recursive, timed, shared, shared
timed), `moveable_spin_lock`, `moveable_condition_variable(_any)`,
`moveable_once_flag` with `snicholls::call_once`, `moveable_semaphore`,
`moveable_latch`, `moveable_barrier`. Misuse is loud: moving a locked mutex or a
ring with a push in flight throws rather than corrupting silently.

### Concurrent containers and pools

- `synchronized<T, M>` / `synchronized_waitable<T, M>`, and the heterogeneous
  family (`synchronized_variant`, `synchronized_tuple`, `synchronized_any`,
  `synchronized_type_map`, `synchronized_bag`)
- `circular_buffer<T>` — bounded SPSC ring, runtime or compile-time capacity,
  with batch `push_n` / `pop_n`
- `mpmc_queue<T>` — bounded lock-free Vyukov MPMC ring
- `work_stealing_deque<T>` — bounded Chase-Lev
- `disruptor<T, WaitStrategy>` and `multi_producer_disruptor<T>` — the LMAX
  pattern with dependency graphs, batch consumption and publication, and three
  wait strategies. The producer discipline is a compile-time choice so the
  single-producer path pays nothing for the multi-producer bookkeeping.
- `task_pool` interface with five implementations: `mutex_`, `sharded_`,
  `dispatch_`, `mpmc_` and `work_stealing_task_pool`

### Signals

`moveable_signal<Args...>` with `connection` / `scoped_connection`. Emission
takes an immutable snapshot rather than holding a lock across user code, so
slots may connect, disconnect or re-emit freely. Weak-pointer target tracking
auto-disconnects. Connections survive the signal being moved.

### Event loop

`event_loop` with `fd_watch` and `timer` handles — epoll on Linux, kqueue on
macOS/BSD, `poll()` fallback. The loop handle itself moves while running.
`time_master` builds named, cancellable, repeating timers on top. POSIX only:
on Windows the header self-disables rather than shipping a pretend port, since
IOCP is a proactor and bridging the two models badly is how loops get baroque.

### HTTP server

A non-blocking reactor built on two runtime-chosen axes — transport delegate
(how bytes arrive) and protocol delegate (what they mean):

- **HTTP/1.1** — strict incremental parser (request-smuggling vectors rejected
  rather than tolerated), routing, keep-alive, chunked bodies,
  `Expect: 100-continue`, async responders, response streaming with
  backpressure, timeouts, `EMFILE` guard
- **HTTP/2** — framing, HPACK with compile-time Huffman tables, stream state
  machine, bidirectional flow control, multiplexing, ALPN, and the abuse limits
  designed in rather than added after an incident. **h2spec 2.6.0: 147/147.**
- **WebSocket** — RFC 6455 with `permessage-deflate` (RFC 7692).
  **Autobahn 25.10.1: 517/517**, compression groups included.
- **TLS** — two backends, OpenSSL and mbedTLS 3.x, both driven through memory
  BIOs so the engine never touches a socket. `wss://` required no code: it is
  WebSocket over the TLS transport, and the two never meet.

### Logging and telemetry

`logging/logger.hpp` — log from any thread with no locks and no logger threaded
through the call graph. `LOG()` stamps a record and returns; independent
**lanes** each own a queue and drain thread, so a slow sink cannot stall a fast
one. Per-lane overflow policy with drops counted rather than hidden, a total-order
sequence stamp (timestamps alone cannot order concurrent logging), an optional
reordering window, a persistent sequence that survives restart, and a
journal/replayer pair. Telemetry rides the same pipeline.

### Packaging

Header-only. `#include "ts_moveables.hpp"`, or copy one amalgamated file from
`single_include/` — `ts_moveables.hpp` for the whole library, `ts_http_server.hpp`
for the server. CMake `add_subdirectory`, `FetchContent` and
`find_package(ts_moveables)` all supported.

### Verified

141 unit tests at both C++17 and C++20, across Linux (x86-64 and ARM64, GCC and
Clang), macOS (Apple Silicon and Intel) and Windows (MSVC), with ThreadSanitizer
on every POSIX platform and Address + UB Sanitizers on Linux. Both TLS backends
built and run on every POSIX job. External graders: h2spec 147/147, Autobahn
517/517, and the RFC 7541 Appendix C HPACK vectors including the eviction series.

Every third-party version is pinned — mbedTLS by version *and* SHA-256, the
graders and benchmark peers by tag — so a result is reproducible and an upstream
change cannot silently move a published number.

### Known limits, stated plainly

- POSIX only for the event loop and HTTP server; `SNICHOLLS_HAS_EVENT_LOOP` and
  `SNICHOLLS_HAS_HTTP_SERVER` are 0 on Windows. The primitives and containers
  are portable and build everywhere.
- No HTTP/3. Planned as a *wrapper* around a QUIC library, never a QUIC
  implementation of our own.
- HTTP/2 does not implement `Upgrade: h2c` (removed by RFC 9113), server push
  (`ENABLE_PUSH=0` is advertised), CONNECT, or PRIORITY beyond parse-and-ignore.
- A whole-body `respond()` is bounded by what the application chose to allocate.
  Streamed responses are bounded by `h2_config::max_outbound_buffer`.
- The moodycamel queues are faster per single operation; use this library's
  batch APIs, or moodycamel, when that is the bottleneck. The gap and the reason
  for it are documented rather than hidden.

[1.11.0]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.11.0
[1.10.0]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.10.0
[1.9.0]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.9.0
[1.8.0]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.8.0
[1.7.0]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.7.0
[1.6.0]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.6.0
[1.5.1]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.5.1
[1.5.0]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.5.0
[1.4.0]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.4.0
[1.3.1]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.3.1
[1.3.0]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.3.0
[1.2.1]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.2.1
[1.2.0]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.2.0
[1.1.3]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.1.3
[1.1.2]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.1.2
[1.1.1]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.1.1
[1.1.0]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.1.0
[1.0.0]: https://github.com/saxonnicholls/ts-moveables/releases/tag/v1.0.0
