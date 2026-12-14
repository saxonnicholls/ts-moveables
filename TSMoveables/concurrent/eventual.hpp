//
//  eventual.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - write blocking functions; call them without blocking.
//
//      int         fast();
//      std::string slow();                              // blocks for a while
//      void        use(int, std::string);
//
//      auto fast_ = nonblocking(pool, fast);            // wrap each function, once
//      auto slow_ = nonblocking(pool, slow);
//      auto use_  = nonblocking(pool, use);
//
//      auto a = fast_();                                // eventual<int>: returns at once
//      auto b = slow_();                                // eventual<std::string>: returns at once
//      auto done = use_(a, b);                          // returns at once: b is not ready, and nobody waits for it
//      done.get();                                      // the one place anything blocks
//
//  An eventual<T> is a value that will exist. A wrapped function takes plain values or eventuals, and returns an
//  eventual at once. The call is handed to the executor only when every eventual argument has arrived, by
//  continuation: no thread waits for an argument, and which call waits on which is simply how the results were
//  passed. Two calls that share no argument run side by side. get(), or converting an eventual<T> to a T, is the
//  only blocking operation, and belongs to the code that finally needs the answer.
//
//  std::future cannot be composed this way: it has no continuation, so passing one result to the next call costs
//  a thread blocked in get().
//
//  What it does not do: a function that sleeps or reads a socket still holds a thread while it does. This makes
//  blocking code concurrent and composable; it does not make it cheap. Ten blocking calls at once need ten
//  threads. For I/O that holds no thread, use the event loop.
//
//  The executor is anything with submit(callable): every pool here (and task_pool& where the choice is made at
//  run time), a thread per call (thread_executor), std::async (async_executor), or the calling thread
//  (inline_executor).
//
//  Waiting never deadlocks a pool. A thread that waits on an eventual whose call has not started runs that call
//  itself, and helps the calls it depends on first; it blocks only on a call that another thread is running at
//  that moment. So a pool of one thread can wait on its own work.
//
//  Errors travel with the values, two ways:
//    - An exception thrown by a wrapped function is kept in its eventual. A call that takes that eventual is not
//      made: its own eventual gets the same exception, and so on down the chain. get() rethrows it.
//    - A result (snicholls-core's result<V, E>, or any type with its members) is a value like any other. But when
//      a function takes a V and is given a result<V, E>, the result is opened for it: on an error the function
//      is not called and the error is passed on, in a result of what the function would have returned. Chains
//      of functions that know nothing about results short-circuit as SNICHOLLS_TRY would.
//
//  Catching and cleaning up, for calls that have not happened yet. A try block has been left long before a call
//  runs, and a destructor runs when the scope is left, not when the chain has settled; so:
//
//      auto report = format_(find_(id))
//                        .on_error(pool, [](const not_found&) { return std::string("nobody"); },   // catch
//                                        [](const std::exception&) -> std::string { throw; })      // rethrow
//                        .finally(pool, [&] { connection.close(); });                              // always, once
//
//  or the three as one wrapped function: attempt(pool, body).on_error(...).finally(...).
//
//  Order is only what the data says. Two calls that share no argument may run in either order. Where one must
//  follow another for its side effect, pass the first's eventual<void> to the second: it is waited for and
//  then dropped from the arguments.
//
//  C++17. No dependency on snicholls-core: a result is recognised by its members. (nonblocking_overloaded is the
//  exception: it is there only where core's overloaded.hpp can be included, as C++20.)
//

#ifndef ts_moveables_eventual_hpp
#define ts_moveables_eventual_hpp

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(__has_include)
#if __has_include(<version>)
#include <version>
#endif
#endif
#if defined(__cpp_lib_jthread)
#include <stop_token>
#endif

#include "../event/clock.hpp"

#if __cplusplus >= 202002L && defined(__has_include)
#if __has_include(<snicholls/core/overloaded.hpp>)
#include <snicholls/core/overloaded.hpp>
#define TS_MOVEABLES_EVENTUAL_HAS_OVERLOADED 1
#endif
#endif

namespace snicholls
{
    template <typename T>
    class eventual;
    template <typename T>
    class eventual_source;
    template <typename Executor, typename F>
    class nonblocking_function;
    template <typename Executor>
    class eventual_scope;
    template <typename Executor, typename Body, typename Handlers, typename Finally>
    class attempt_function;

    namespace eventual_detail
    {
        struct unit {};
        template <typename T>
        using stored = std::conditional_t<std::is_void_v<T>, unit, T>;

        // Where a call is: waiting for arguments, being handed to its executor, handed over, being run, finished.
        //
        // `launching` is there for the executor's sake. A waiter may run a call that is `ready`, and when it
        // has, the caller has the answer and may destroy the executor. So the executor is entered while the
        // call is `launching`, which no waiter can claim: nothing of ours touches an executor after a call
        // made through it can be seen to have finished.
        enum : int { pending, launching, ready, running, done };

        // What every eventual shares with the calls that wait for it
        struct state_base {
            std::mutex mutex;
            std::condition_variable changed;
            std::atomic<int> phase{pending};
            std::atomic<std::size_t> outstanding{1};        // arguments not yet arrived, and one for the call itself
            std::exception_ptr error;                       // written before phase becomes done, read only after
            bool takes_failures = false;                    // on_error and finally: made even if what it takes failed
            std::function<void()> work;                     // the call: taken by whoever claims it
            std::function<void()> launch;                   // hands the call to its executor
            std::vector<std::shared_ptr<state_base>> needs; // the eventuals it takes: emptied when it finishes
            std::vector<std::function<void()>> then;        // what to do when it finishes

            bool is_done() const noexcept { return phase.load(std::memory_order_acquire) == done; }

            // Runs f once this is done: now, if it already is. Nobody blocks.
            void on_done(std::function<void()> f)
            {
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (phase.load(std::memory_order_relaxed) != done) {
                        then.push_back(std::move(f));
                        return;
                    }
                }
                f();
            }

            // The value or the error is in place: tell everyone
            void finish()
            {
                std::vector<std::function<void()>> run;
                std::vector<std::shared_ptr<state_base>> released;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    phase.store(done, std::memory_order_release);
                    run.swap(then);
                    released.swap(needs);
                }
                changed.notify_all();
                for (auto& f : run)
                    f();
            }
            void fail(std::exception_ptr e)
            {
                error = std::move(e);
                finish();
            }

            // One argument has arrived, or the call has been set up. After the last of these the call goes to
            // its executor; or, if an argument failed, it is not made and carries that failure on. If the call
            // was abandoned meanwhile (a scope was cancelled), there is nothing left to do.
            void arrived()
            {
                if (outstanding.fetch_sub(1, std::memory_order_acq_rel) != 1)
                    return;
                std::exception_ptr failed;
                std::function<void()> go, dropped;
                {
                    // Under the lock: a scope may be giving this call up at this moment, which empties `needs`
                    std::lock_guard<std::mutex> lock(mutex);
                    if (!takes_failures)
                        for (const auto& need : needs)
                            if (need->error != nullptr) {
                                failed = need->error;
                                break;
                            }
                    int expected = pending;
                    if (!phase.compare_exchange_strong(expected, failed != nullptr ? running : launching,
                                                       std::memory_order_acq_rel))
                        return;                     // given up meanwhile
                    go.swap(launch);
                    if (failed != nullptr)
                        dropped.swap(work);
                }
                if (failed != nullptr) {
                    fail(failed);                   // an argument failed: the call is not made
                    return;
                }
                try {
                    go();                           // into the executor, before any waiter can run the call
                } catch (...) {
                    // The executor refused it: it fails with this
                    int expected = launching;
                    if (phase.compare_exchange_strong(expected, running, std::memory_order_acq_rel)) {
                        {
                            std::lock_guard<std::mutex> lock(mutex);
                            work = nullptr;
                        }
                        fail(std::current_exception());
                    }
                    return;
                }
                {
                    // Now a waiter may run it too. If the executor already has, this changes nothing.
                    std::lock_guard<std::mutex> lock(mutex);
                    int expected = launching;
                    phase.compare_exchange_strong(expected, ready, std::memory_order_acq_rel);
                }
                changed.notify_all();
            }

            // Gives up a call that has not started: it fails with e, now, and is never made. False if it is
            // running or finished, which nothing can undo.
            bool abandon(const std::exception_ptr& e)
            {
                bool mine = false;
                for (int from : {pending, launching, ready}) {
                    int expected = from;
                    if (phase.compare_exchange_strong(expected, running, std::memory_order_acq_rel)) {
                        mine = true;
                        break;
                    }
                }
                if (!mine)
                    return false;
                std::function<void()> dropped_work, dropped_launch;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    dropped_work.swap(work);
                    dropped_launch.swap(launch);
                }
                fail(e);
                return true;
            }

            bool claim() noexcept
            {
                int expected = ready;
                return phase.compare_exchange_strong(expected, running, std::memory_order_acq_rel);
            }
            void run_claimed()
            {
                std::function<void()> call;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    call.swap(work);
                }
                call();                             // stores the value or the error, and finishes
            }

            // Waits, and only waits: a timed wait must be able to return on time, so it runs nothing itself
            template <typename Clock, typename Duration>
            bool wait_until(const std::chrono::time_point<Clock, Duration>& when)
            {
                std::unique_lock<std::mutex> lock(mutex);
                return changed.wait_until(lock, when, [&] { return phase.load(std::memory_order_acquire) == done; });
            }
            // What the executor runs. Nothing, if a waiter ran the call first, or it was given up. The executor
            // may get here before the thread that handed the call over has marked it ready.
            void run_if_ready()
            {
                // One look, then the exchange from what was seen: two separate attempts, `ready` and then
                // `launching`, would both miss a call that went from the second to the first between them, and
                // the call would never be made
                int now = phase.load(std::memory_order_acquire);
                while (now == launching || now == ready)
                    if (phase.compare_exchange_weak(now, running, std::memory_order_acq_rel)) {
                        run_claimed();
                        return;
                    }
            }

            // Runs, on this thread, whatever this call still needs that can be run now: the call itself if it has
            // not started, else the same for each thing it is waiting for. Waits for nothing. True if it ran
            // anything, in which case there may now be more that can be run.
            bool help()
            {
                const int now = phase.load(std::memory_order_acquire);
                if (now == ready) {
                    if (!claim())
                        return false;
                    run_claimed();
                    return true;
                }
                bool ran = false;
                if (now == pending) {
                    std::vector<std::shared_ptr<state_base>> mine;
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        mine = needs;
                    }
                    for (auto& need : mine)
                        ran = need->help() || ran;
                    // If that delivered this call's last argument, it is runnable now: run it on the way back
                    // up, so that one pass down a chain runs the whole chain
                    if (ran && claim())
                        run_claimed();
                }
                return ran;
            }

            // Returns when this is done. A call that has not started is run here, and what it waits for is
            // helped along first; only a call another thread is running, or a value that must come from
            // elsewhere, is waited for.
            //
            // The waiter sleeps on this call and no other, so that giving this call up wakes it, whatever its
            // arguments are doing. While this call waits for arguments it looks again, a few times at once and then
            // every millisecond, in case one of them has become runnable and this thread could run it (it may be
            // the only one that can: the pool's own).
            void settle()
            {
                unsigned idle = 0;                  // looks that found nothing to run, in a row
                for (;;) {
                    const int now = phase.load(std::memory_order_acquire);
                    if (now == done)
                        return;
                    if (now == ready) {
                        if (claim())
                            run_claimed();
                        continue;
                    }
                    if (now == pending) {
                        if (help()) {
                            idle = 0;
                            continue;               // something ran: what it fed may be runnable now
                        }
                        // An argument is running on another thread, or comes from elsewhere. It is often
                        // moments away, and then this thread can run the next call itself: look a few more
                        // times before going to sleep.
                        if (++idle < 64) {
                            std::this_thread::yield();
                            continue;
                        }
                        std::unique_lock<std::mutex> lock(mutex);
                        changed.wait_for(lock, std::chrono::milliseconds(1),
                                         [&] { return phase.load(std::memory_order_acquire) != pending; });
                        continue;
                    }
                    if (now == launching) {
                        std::this_thread::yield();  // a moment: it is on its way into the executor
                        continue;
                    }
                    std::unique_lock<std::mutex> lock(mutex);
                    changed.wait(lock, [&] { return phase.load(std::memory_order_acquire) == done; });
                }
            }
        };

        // What the calls made through one eventual_scope share: whether they have been told to stop, and why
        struct scope_state {
            enum : int { running_, cancelled_, timed_out_ };
            std::atomic<int> stop{running_};
            std::mutex mutex;
            std::vector<std::weak_ptr<state_base>> calls;   // those that may still be given up
            std::size_t prune_at = 64;
#if defined(__cpp_lib_jthread)
            std::stop_source standard;                      // for functions written to std::stop_token
#endif
            static std::exception_ptr reason(int why);

            // A call made through the scope: remembered, so a stop can give it up; or given up at once
            void adopt(const std::shared_ptr<state_base>& call)
            {
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    const int why = stop.load(std::memory_order_acquire);
                    if (why == running_) {
                        if (calls.size() >= prune_at) {
                            std::size_t kept = 0;
                            for (auto& c : calls)
                                if (auto live = c.lock(); live != nullptr && !live->is_done())
                                    calls[kept++] = std::move(c);
                            calls.resize(kept);
                            prune_at = kept * 2 > 64 ? kept * 2 : 64;
                        }
                        calls.push_back(call);
                        return;
                    }
                }
                call->abandon(reason(stop.load(std::memory_order_acquire)));
            }

            // Every call not yet started fails with the reason, now; later ones fail as they are made. A call
            // already running is not interrupted: it can look at its token. The first request wins.
            bool request(int why)
            {
                std::vector<std::weak_ptr<state_base>> mine;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    int expected = running_;
                    if (!stop.compare_exchange_strong(expected, why, std::memory_order_acq_rel))
                        return false;
                    mine.swap(calls);
                }
#if defined(__cpp_lib_jthread)
                standard.request_stop();
#endif
                const std::exception_ptr e = reason(why);
                for (auto& c : mine)
                    if (auto live = c.lock())
                        live->abandon(e);
                return true;
            }
        };

        // Fires deadlines: one thread for the process, started by the first scope that has one, asleep until
        // the nearest. Each deadline is on a loop_clock, which says how long to sleep for it and wakes this
        // thread when its time is moved by hand.
        class timekeeper {
        public:
            static timekeeper& instance()
            {
                static timekeeper* const one = new timekeeper();        // never destroyed: its thread outlives main
                return *one;
            }

            void add(std::shared_ptr<loop_clock> clock, loop_clock::time_point when, std::weak_ptr<scope_state> scope,
                     bool wake_from_clock)
            {
                if (wake_from_clock)
                    clock->set_waker([this] { poke(); });
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    entries_.push_back(entry{std::move(clock), when, std::move(scope)});
                    ++changes_;
                }
                wake_.notify_all();
            }

            void poke()
            {
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    ++changes_;
                }
                wake_.notify_all();
            }

        private:
            struct entry {
                std::shared_ptr<loop_clock> clock;
                loop_clock::time_point when;
                std::weak_ptr<scope_state> scope;
            };
            std::mutex mutex_;
            std::condition_variable wake_;
            std::vector<entry> entries_;
            std::size_t changes_ = 0;

            timekeeper() { std::thread([this] { run(); }).detach(); }

            void run()
            {
                std::unique_lock<std::mutex> lock(mutex_);
                for (;;) {
                    // Fire what is due, drop what is over, and find how long the rest can wait
                    long long sleep_ms = -1;
                    std::vector<std::shared_ptr<scope_state>> due;
                    std::size_t kept = 0;
                    for (auto& e : entries_) {
                        auto scope = e.scope.lock();
                        if (scope == nullptr || scope->stop.load(std::memory_order_acquire) != scope_state::running_)
                            continue;
                        if (e.clock->now() >= e.when) {
                            due.push_back(std::move(scope));
                            continue;
                        }
                        long long ms = e.clock->block_for(e.when);
                        if (ms == 0)
                            ms = 20;                // a clock moved by hand: it wakes us, and this is the backstop
                        if (ms > 0 && (sleep_ms < 0 || ms < sleep_ms))
                            sleep_ms = ms;
                        entries_[kept++] = std::move(e);
                    }
                    entries_.resize(kept);
                    if (!due.empty()) {
                        lock.unlock();
                        for (auto& scope : due)
                            scope->request(scope_state::timed_out_);
                        due.clear();
                        lock.lock();
                        continue;
                    }
                    const std::size_t seen = changes_;
                    if (sleep_ms < 0)
                        wake_.wait(lock, [&] { return changes_ != seen; });
                    else
                        wake_.wait_for(lock, std::chrono::milliseconds(sleep_ms), [&] { return changes_ != seen; });
                }
            }
        };

        template <typename T>
        struct shared_state : state_base {
            std::optional<stored<T>> value;
        };

        // ---- a result, recognised by its members ------------------------------------------------------------

        template <typename T, typename = void>
        struct is_result_like : std::false_type {};
        template <typename T>
        struct is_result_like<T, std::void_t<typename T::value_type, typename T::error_type,
                                             decltype(std::declval<const T&>().is_ok()),
                                             decltype(std::declval<const T&>().unwrap_unchecked())>>
            : std::bool_constant<!std::is_void_v<typename T::value_type>> {};
        template <typename T>
        inline constexpr bool is_result_like_v = is_result_like<std::decay_t<T>>::value;

        // Never called: it stands for "what the function would have returned" when a result carries an error on
        template <typename U>
        struct never {
            template <typename... X>
            U operator()(X&&...) const
            {
                std::abort();
            }
        };

        template <typename A, bool = is_result_like_v<A>>
        struct opened {
            using type = A&&;
        };
        template <typename A>
        struct opened<A, true> {
            using type = const typename std::decay_t<A>::value_type&;
        };
        template <typename A>
        using opened_t = typename opened<A>::type;

        template <typename A>
        opened_t<A> open(A&& a)
        {
            if constexpr (is_result_like_v<A>) {
                const std::decay_t<A>& r = a;
                return r.unwrap_unchecked();
            } else {
                return std::forward<A>(a);
            }
        }

        template <typename... A>
        struct first_result;
        template <typename A, typename... Rest>
        struct first_result<A, Rest...>
            : std::conditional_t<is_result_like_v<A>, std::decay<A>, first_result<Rest...>> {};
        template <>
        struct first_result<> {
            using type = void;
        };

        template <typename A, typename... Rest>
        decltype(auto) carrier(const A& a, const Rest&... rest)
        {
            if constexpr (is_result_like_v<A>)
                return (a);
            else
                return carrier(rest...);
        }

        // What f(args...) returns once any results among the arguments have been opened for it: f's own result
        // if it returns one, else a result of what it returns, with the arguments' error type
        template <typename F, typename... A>
        struct opened_call {
            using plain = std::invoke_result_t<F&, opened_t<A>...>;
            using carrier_type = typename first_result<A...>::type;
            using type = std::conditional_t<
                is_result_like_v<plain>, std::decay_t<plain>,
                std::decay_t<decltype(std::declval<const carrier_type&>().map(std::declval<never<plain>>()))>>;
        };

        template <typename Out, typename Plain, typename A>
        void carry_error(std::optional<Out>& out, const A& a)
        {
            if constexpr (is_result_like_v<A>) {
                if (!out && !a.is_ok()) {
                    if constexpr (is_result_like_v<Plain>)
                        out.emplace(a.and_then(never<Plain>{}));
                    else
                        out.emplace(a.map(never<Plain>{}));
                }
            } else {
                (void)out;
                (void)a;
            }
        }

        // Calls f with the arguments as they are if it takes them; otherwise opens the results among them
        template <typename F>
        struct invoker {
            F& f;

            template <typename... A>
            decltype(auto) operator()(A&&... a) const
            {
                if constexpr (std::is_invocable_v<F&, A...>) {
                    return std::invoke(f, std::forward<A>(a)...);
                } else {
                    static_assert((is_result_like_v<A> || ...),
                                  "snicholls::nonblocking: the function cannot be called with these arguments");
                    static_assert(std::is_invocable_v<F&, opened_t<A>...>,
                                  "snicholls::nonblocking: the function cannot be called with these arguments, "
                                  "nor with the values of the results among them");
                    using call = opened_call<F, A...>;
                    using plain = typename call::plain;
                    using out_type = typename call::type;
                    std::optional<out_type> failed;
                    (carry_error<out_type, plain>(failed, a), ...);
                    if (failed)
                        return out_type(std::move(*failed));
                    const auto& first = carrier(a...);
                    auto all_ok = [&](const auto&) -> plain { return std::invoke(f, open(std::forward<A>(a))...); };
                    if constexpr (is_result_like_v<plain>)
                        return out_type(first.and_then(all_ok));
                    else
                        return out_type(first.map(all_ok));
                }
            }
        };

        // ---- how each argument is kept until the call, and what it gives the function ------------------------

        template <typename A>
        struct value_slot {                         // a plain value: kept, then moved into the call
            A value;
            std::tuple<A&&> refs() { return std::tuple<A&&>(std::move(value)); }
            std::shared_ptr<state_base> need() const { return nullptr; }
        };
        template <typename T>
        struct shared_slot {                        // an eventual: read where it is
            std::shared_ptr<shared_state<T>> state;
            std::tuple<const T&> refs() { return std::tuple<const T&>(*state->value); }
            std::shared_ptr<state_base> need() const { return state; }
        };
        template <typename T>
        struct moved_slot {                         // an eventual given up with std::move: its value is taken
            std::shared_ptr<shared_state<T>> state;
            std::tuple<T&&> refs() { return std::tuple<T&&>(std::move(*state->value)); }
            std::shared_ptr<state_base> need() const { return state; }
        };
        struct after_slot {                         // an eventual<void>: waited for, and not passed
            std::shared_ptr<state_base> state;
            std::tuple<> refs() { return {}; }
            std::shared_ptr<state_base> need() const { return state; }
        };

        template <typename A>
        struct slot_for {
            using type = value_slot<std::decay_t<A>>;
            template <typename X>
            static type make(X&& x) { return type{std::forward<X>(x)}; }
        };
        template <typename T>
        struct slot_for<eventual<T>&> {
            using type = shared_slot<T>;
            static type make(const eventual<T>& e) { return type{e.state_}; }
        };
        template <typename T>
        struct slot_for<const eventual<T>&> : slot_for<eventual<T>&> {};
        template <typename T>
        struct slot_for<const eventual<T>> : slot_for<eventual<T>&> {};
        template <typename T>
        struct slot_for<eventual<T>> {
            using type = moved_slot<T>;
            static type make(eventual<T>&& e) { return type{std::move(e.state_)}; }
        };
        template <>
        struct slot_for<eventual<void>&> {
            using type = after_slot;
            static type make(const eventual<void>& e);
        };
        template <>
        struct slot_for<const eventual<void>&> : slot_for<eventual<void>&> {};
        template <>
        struct slot_for<const eventual<void>> : slot_for<eventual<void>&> {};
        template <>
        struct slot_for<eventual<void>> : slot_for<eventual<void>&> {};

        inline void add_need(std::vector<std::shared_ptr<state_base>>& needs, std::shared_ptr<state_base> need)
        {
            if (need != nullptr)
                needs.push_back(std::move(need));
        }

        template <typename F, typename... Slots>
        using call_result_t =
            decltype(std::apply(std::declval<invoker<F>>(), std::tuple_cat(std::declval<Slots&>().refs()...)));
    } // namespace eventual_detail

    // What get() throws for a call that was given up: its scope was cancelled before the call started
    class eventual_cancelled : public std::runtime_error {
    public:
        eventual_cancelled() : std::runtime_error("snicholls::eventual: cancelled before it ran") {}
        explicit eventual_cancelled(const char* what) : std::runtime_error(what) {}
    };
    // ... or its scope's deadline passed. A timeout is a cancellation, so catching eventual_cancelled catches both.
    class eventual_timed_out : public eventual_cancelled {
    public:
        eventual_timed_out() : eventual_cancelled("snicholls::eventual: its deadline passed before it ran") {}
    };

    namespace eventual_detail
    {
        inline std::exception_ptr scope_state::reason(int why)
        {
            return why == timed_out_ ? std::make_exception_ptr(eventual_timed_out())
                                     : std::make_exception_ptr(eventual_cancelled());
        }
    } // namespace eventual_detail

    // What a function running inside an eventual_scope can ask: has the scope been told to stop? A function
    // that takes one as its first parameter is given it, and can return early; one that does not is left to
    // finish. Converts to std::stop_token where the standard library has it, so a function written to that
    // works unchanged.
    class eventual_stop_token {
    public:
        eventual_stop_token() noexcept = default;

        // Whether the scope was cancelled, or its deadline has passed. False for a token from no scope.
        bool stop_requested() const noexcept
        {
            return scope_ != nullptr &&
                   scope_->stop.load(std::memory_order_acquire) != eventual_detail::scope_state::running_;
        }
        // Whether it was the deadline
        bool timed_out() const noexcept
        {
            return scope_ != nullptr &&
                   scope_->stop.load(std::memory_order_acquire) == eventual_detail::scope_state::timed_out_;
        }
#if defined(__cpp_lib_jthread)
        operator std::stop_token() const { return scope_ != nullptr ? scope_->standard.get_token() : std::stop_token(); }
#endif

    private:
        template <typename>
        friend class eventual_scope;
        explicit eventual_stop_token(std::shared_ptr<eventual_detail::scope_state> scope) noexcept : scope_(std::move(scope)) {}
        std::shared_ptr<eventual_detail::scope_state> scope_;
    };

    namespace eventual_detail
    {
        // A function as a scope calls it: with the scope's token first, if the function takes one
        template <typename F>
        struct with_token {
            F f;
            eventual_stop_token token;

            template <typename... A, std::enable_if_t<std::is_invocable_v<F&, eventual_stop_token, A...>, int> = 0>
            decltype(auto) operator()(A&&... a)
            {
                return std::invoke(f, token, std::forward<A>(a)...);
            }
            template <typename... A, std::enable_if_t<!std::is_invocable_v<F&, eventual_stop_token, A...> &&
                                                          std::is_invocable_v<F&, A...>,
                                                      int> = 0>
            decltype(auto) operator()(A&&... a)
            {
                return std::invoke(f, std::forward<A>(a)...);
            }
        };
    } // namespace eventual_detail

    namespace eventual_detail
    {
        // ---- handlers, as on_error tries them -----------------------------------------------------------------

        // The type a handler catches: the one parameter of a function, or of a class's one operator(). void
        // for anything else (an overload set, a generic lambda), which cannot be asked.
        template <typename M>
        struct member_catches {
            using type = void;
        };
        template <typename C, typename R, typename P>
        struct member_catches<R (C::*)(P)> {
            using type = std::decay_t<P>;
        };
        template <typename C, typename R, typename P>
        struct member_catches<R (C::*)(P) const> {
            using type = std::decay_t<P>;
        };
        template <typename C, typename R, typename P>
        struct member_catches<R (C::*)(P) noexcept> {
            using type = std::decay_t<P>;
        };
        template <typename C, typename R, typename P>
        struct member_catches<R (C::*)(P) const noexcept> {
            using type = std::decay_t<P>;
        };
        template <typename H, typename = void>
        struct catches {
            using type = void;
        };
        template <typename R, typename P>
        struct catches<R (*)(P), void> {
            using type = std::decay_t<P>;
        };
        template <typename R, typename P>
        struct catches<R (*)(P) noexcept, void> {
            using type = std::decay_t<P>;
        };
        template <typename H>
        struct catches<H, std::void_t<decltype(&H::operator())>> : member_catches<decltype(&H::operator())> {};

        // What a handler does about an exception: takes any (given nothing, or the exception_ptr), takes one
        // type and what derives from it, or takes none (it is there for a result's error)
        enum class handles { anything, anything_given, one_type, no_exception };
        template <typename H>
        inline constexpr handles handles_v =
            std::is_invocable_v<H&> ? handles::anything
            : std::is_invocable_v<H&, const std::exception_ptr&> ? handles::anything_given
            : !std::is_void_v<typename catches<H>::type> ? handles::one_type
            : handles::no_exception;

        // Calls the handler, and what it returns is the value to carry on with
        template <typename T, typename H, typename... A>
        void recover(std::optional<stored<T>>& out, H& h, A&&... a)
        {
            if constexpr (std::is_void_v<T>) {
                std::invoke(h, std::forward<A>(a)...);
                out.emplace();
            } else {
                static_assert(std::is_convertible_v<std::invoke_result_t<H&, A...>, T>,
                              "an on_error handler returns the value to carry on with (or throws): its return "
                              "type must convert to the eventual's");
                out.emplace(std::invoke(h, std::forward<A>(a)...));
            }
        }

        // Tries the handlers in order, as catch clauses are tried. True if one took it: `out` then has its
        // value. A handler is called inside the catch, so a bare `throw;` in it passes the original on, and
        // whatever it throws leaves here.
        template <typename T>
        bool caught(std::optional<stored<T>>&, const std::exception_ptr&)
        {
            return false;
        }
        template <typename T, typename H, typename... Rest>
        bool caught(std::optional<stored<T>>& out, const std::exception_ptr& e, H& h, Rest&... rest)
        {
            if constexpr (handles_v<H> == handles::anything) {
                try {
                    std::rethrow_exception(e);
                } catch (...) {
                    recover<T>(out, h);
                }
                return true;
            } else if constexpr (handles_v<H> == handles::anything_given) {
                try {
                    std::rethrow_exception(e);
                } catch (...) {
                    recover<T>(out, h, e);
                }
                return true;
            } else if constexpr (handles_v<H> == handles::one_type) {
                bool mine = false;
                try {
                    std::rethrow_exception(e);
                } catch (typename catches<H>::type& x) {
                    recover<T>(out, h, x);
                    mine = true;
                } catch (...) {
                    // not this handler's
                }
                return mine || caught<T>(out, e, rest...);
            } else {
                return caught<T>(out, e, rest...);
            }
        }

        // The same for a result that holds an error: the first handler that takes its error, or takes nothing
        template <typename T, typename = void>
        struct has_error : std::false_type {};
        template <typename T>
        struct has_error<T, std::void_t<decltype(std::declval<const T&>().unwrap_err_unchecked())>>
            : std::bool_constant<is_result_like_v<T>> {};

        template <typename T>
        bool holds_error(const stored<T>& value)
        {
            if constexpr (has_error<stored<T>>::value)
                return !value.is_ok();
            else
                return (void)value, false;
        }
        template <typename T>
        bool mended(std::optional<stored<T>>&, const stored<T>&)
        {
            return false;
        }
        template <typename T, typename H, typename... Rest>
        bool mended(std::optional<stored<T>>& out, const stored<T>& r, H& h, Rest&... rest)
        {
            if constexpr (std::is_invocable_v<H&, decltype(r.unwrap_err_unchecked())>) {
                recover<T>(out, h, r.unwrap_err_unchecked());
                return true;
            } else if constexpr (std::is_invocable_v<H&>) {
                recover<T>(out, h);
                return true;
            } else {
                return mended<T>(out, r, rest...);
            }
        }
    } // namespace eventual_detail

    // A value that will exist: what a nonblocking function returns.
    //
    // A handle: copies share the one value, as copies of a shared_ptr do, and it moves and copies freely between
    // threads. get(), wait() and the conversion to T are the only operations that can block, and they block
    // only when the call that makes the value is running on another thread at that moment: otherwise they run
    // it, here.
    //
    // eventual<void> is a call that will have happened: pass it to another call to make that one wait for it.
    template <typename T>
    class eventual {
    public:
        using value_type = T;

        // Not yet attached to any call: ready() is false and get() must not be called. Assign one to it.
        eventual() noexcept = default;

        // Already there: for an argument that happens to be known
        template <typename U = T, std::enable_if_t<!std::is_void_v<U>, int> = 0>
        static eventual made(U value)
        {
            eventual e;
            e.state_ = std::make_shared<eventual_detail::shared_state<T>>();
            e.state_->value.emplace(std::move(value));
            e.state_->finish();
            return e;
        }

        bool valid() const noexcept { return state_ != nullptr; }
        // Whether the value, or the failure, is there now. Never blocks.
        bool ready() const noexcept { return state_ != nullptr && state_->is_done(); }
        // Whether it finished with an exception. Never blocks; false while not ready.
        bool failed() const noexcept { return ready() && state_->error != nullptr; }

        // Returns when the value or the failure is there
        void wait() const { state_->settle(); }

        // Waits no longer than that. True if the value or the failure is there. The work is not affected: it
        // carries on, and a later get() still gets it (to stop the work, use an eventual_scope). Unlike wait(),
        // a timed wait runs nothing itself, since it could not then promise to come back on time.
        template <typename Rep, typename Period>
        bool wait_for(const std::chrono::duration<Rep, Period>& within) const
        {
            return state_->wait_until(std::chrono::steady_clock::now() + within);
        }
        template <typename Clock, typename Duration>
        bool wait_until(const std::chrono::time_point<Clock, Duration>& when) const
        {
            return state_->wait_until(when);
        }

        // The value. Rethrows what the call threw, or what a call it depended on threw.
        template <typename U = T, std::enable_if_t<!std::is_void_v<U>, int> = 0>
        const U& get() const&
        {
            settled();
            return *state_->value;
        }
        // From an eventual given up with std::move: the value itself, moved out. For a result that cannot be
        // copied; every other copy of the handle then sees a moved-from value.
        template <typename U = T, std::enable_if_t<!std::is_void_v<U>, int> = 0>
        U get() &&
        {
            settled();
            return std::move(*state_->value);
        }
        template <typename U = T, std::enable_if_t<std::is_void_v<U>, int> = 0>
        void get() const&
        {
            settled();
        }

        // The value if it is there, else null. Never blocks, never throws: null for a failure too.
        template <typename U = T, std::enable_if_t<!std::is_void_v<U>, int> = 0>
        const U* try_get() const noexcept
        {
            return ready() && state_->error == nullptr ? &*state_->value : nullptr;
        }

        // An eventual<T> is used where a T is wanted: this is the blocking point. (For eventual<void> there is
        // nothing to convert to; use get() or wait().)
        operator const eventual_detail::stored<T>&() const&
        {
            settled();
            return *state_->value;
        }

        // f(value) on the executor once the value is there: nonblocking(executor, f)(*this)
        template <typename Executor, typename F>
        auto then(Executor& executor, F&& f) const;

        // catch, for a call that has not happened yet. Gives an eventual of the same type:
        //   - the value, untouched, if there was no failure: no handler is called and nothing goes to the executor;
        //   - what a handler returned, if this failed with an exception and a handler takes it. Handlers are
        //     tried in order, as catch clauses are. One that takes an exception type is called for that type and
        //     what derives from it; one that takes nothing, or a std::exception_ptr, is called for anything. The
        //     handler runs on the executor;
        //   - the same failure, if no handler takes it;
        //   - whatever a handler threw. A bare `throw;` in a handler passes the original on.
        // For an eventual of a result holding an error, the first handler that takes the error (an overloaded of
        // them, typically) or takes nothing is called with it, and returns the result to carry on with.
        // A cancelled or timed-out call fails with eventual_cancelled: catch that to handle it, or do not.
        template <typename Executor, typename... Handlers>
        eventual on_error(Executor& executor, Handlers&&... handlers) const;

        // finally, for a call that has not happened yet. f runs on the executor, exactly once, when this has
        // settled: with a value, with a failure, given up by a cancelled scope or by a deadline. f takes
        // nothing, or this eventual (settled: ready() is true; failed(), try_get() and get() say how it ended).
        // Then the same value or failure carries on; if f throws, that replaces it.
        template <typename Executor, typename F>
        eventual finally(Executor& executor, F&& f) const;

    private:
        template <typename>
        friend class eventual_source;
        template <typename, typename>
        friend class nonblocking_function;
        template <typename>
        friend struct eventual_detail::slot_for;

        std::shared_ptr<eventual_detail::shared_state<T>> state_;

        void settled() const
        {
            state_->settle();
            if (state_->error != nullptr)
                std::rethrow_exception(state_->error);
        }
    };

    namespace eventual_detail
    {
        inline after_slot slot_for<eventual<void>&>::make(const eventual<void>& e) { return after_slot{e.state_}; }
    } // namespace eventual_detail

    // The writing end, for a value that comes from somewhere other than a wrapped function: a callback from the
    // event loop, a message, another library's completion. Set it once, from any thread.
    template <typename T>
    class eventual_source {
    public:
        eventual_source() : state_(std::make_shared<eventual_detail::shared_state<T>>()) {}

        snicholls::eventual<T> eventual() const
        {
            snicholls::eventual<T> e;
            e.state_ = state_;
            return e;
        }

        template <typename U = T, std::enable_if_t<!std::is_void_v<U>, int> = 0>
        void set_value(U value) const
        {
            state_->value.emplace(std::move(value));
            state_->finish();
        }
        template <typename U = T, std::enable_if_t<std::is_void_v<U>, int> = 0>
        void set_value() const
        {
            state_->value.emplace();
            state_->finish();
        }
        void set_exception(std::exception_ptr e) const { state_->fail(std::move(e)); }

    private:
        std::shared_ptr<eventual_detail::shared_state<T>> state_;
    };

    // A blocking function, wrapped: calling it returns an eventual at once. Made by nonblocking(executor, f).
    //
    // Arguments are plain values (kept until the call, then moved into it), eventuals (read where they are; or,
    // given up with std::move, their value moved into the call), or eventual<void>s (waited for and not passed).
    // A reference to something that will outlive the call goes in std::ref.
    //
    // The executor must outlive every call made through it. Copyable and moveable as F is.
    template <typename Executor, typename F>
    class nonblocking_function {
    public:
        nonblocking_function(Executor& executor, F f) : executor_(&executor), f_(std::move(f)) {}
        // As made by an eventual_scope: its calls can be given up by the scope
        nonblocking_function(Executor& executor, F f, std::shared_ptr<eventual_detail::scope_state> scope)
            : executor_(&executor), f_(std::move(f)), scope_(std::move(scope))
        {
        }

        template <typename... Args>
        auto operator()(Args&&... args) const
        {
            namespace d = eventual_detail;
            using result_type = std::decay_t<d::call_result_t<F, typename d::slot_for<Args>::type...>>;

            struct payload {
                F f;
                std::tuple<typename d::slot_for<Args>::type...> slots;
            };
            auto held = std::make_shared<payload>(
                payload{f_, std::tuple<typename d::slot_for<Args>::type...>{
                                d::slot_for<Args>::make(std::forward<Args>(args))...}});

            auto state = std::make_shared<d::shared_state<result_type>>();
            std::apply([&](auto&... slot) { (d::add_need(state->needs, slot.need()), ...); }, held->slots);

            d::shared_state<result_type>* self = state.get();
            state->work = [self, held, scope = scope_]() mutable {
                // A scope that has been stopped starts nothing more. Stopping gives up the calls it finds waiting,
                // but a call can become ready at that very moment (the call it waited for saw the stop and
                // returned): it is caught here, and fails as the others do.
                if (scope != nullptr) {
                    const int why = scope->stop.load(std::memory_order_acquire);
                    if (why != d::scope_state::running_) {
                        held.reset();
                        self->error = d::scope_state::reason(why);
                        self->finish();
                        return;
                    }
                }
                try {
                    auto call = [&](auto&... slot) -> decltype(auto) {
                        return std::apply(d::invoker<F>{held->f}, std::tuple_cat(slot.refs()...));
                    };
                    if constexpr (std::is_void_v<result_type>) {
                        std::apply(call, held->slots);
                        self->value.emplace();
                    } else {
                        self->value.emplace(std::apply(call, held->slots));
                    }
                } catch (...) {
                    self->error = std::current_exception();
                }
                held.reset();                       // the arguments go before anyone is told
                self->finish();
            };
            Executor* executor = executor_;
            state->launch = [executor, state] { executor->submit([state] { state->run_if_ready(); }); };

            // Set up in full before anything else can reach it; then each argument reports in
            const auto needs = state->needs;
            state->outstanding.store(needs.size() + 1, std::memory_order_release);
            if (scope_ != nullptr)
                scope_->adopt(state);               // remembered; or, if the scope has stopped, given up here
            for (const auto& need : needs)
                need->on_done([state] { state->arrived(); });
            state->arrived();

            eventual<result_type> out;
            out.state_ = std::move(state);
            return out;
        }

    private:
        Executor* executor_;
        F f_;
        std::shared_ptr<eventual_detail::scope_state> scope_;
    };

    // Wraps a blocking function, once: the wrapper is called as the function is, and returns at once
    template <typename Executor, typename F>
    nonblocking_function<Executor, std::decay_t<F>> nonblocking(Executor& executor, F&& f)
    {
        return nonblocking_function<Executor, std::decay_t<F>>(executor, std::forward<F>(f));
    }

    // A group of calls that can be stopped together, by hand or by a deadline.
    //
    //   eventual_scope scope(pool, 2s);                  // everything made through it has 2 seconds
    //   auto find_   = scope.nonblocking(find_customer);
    //   auto format_ = scope.nonblocking(format_report);
    //   auto report  = format_(find_(id));
    //   report.get();                                    // the report, or eventual_timed_out
    //
    // What stopping means. A blocking function that is already running cannot be stopped from outside: nothing
    // in C++ can do that safely. So when a scope is cancelled, or its deadline passes:
    //   - every call that has not started is given up. It is never made, and its eventual fails at once with
    //     eventual_cancelled or eventual_timed_out, as does everything that depends on it;
    //   - every call made through the scope afterwards fails the same way, at once;
    //   - a call that is running finishes, and its result stands. It can stop early if it wants to: a function
    //     whose first parameter is an eventual_stop_token (or, as C++20, a std::stop_token) is given the
    //     scope's, and can look at it between steps.
    // So a waiter is released on time, and no new work starts; what was already inside a blocking call is the
    // one thing left to finish on its own.
    //
    // The deadline is measured on a loop_clock: real time unless you give one. A manual_clock makes a deadline
    // pass when a test says so; a scaled_clock makes it pass at the speed of a replay. Deadlines are fired by one
    // small thread shared by every scope in the process. A clock has one waker, which that thread takes: do not
    // give a scope the clock a running event_loop is using. From a loop or a time_master, drive the scope
    // instead: expire() is what a deadline calls, and any timer can call it.
    //
    //   tm.add_once(2s, [scope] { scope.expire(); });    // a time_master keeps the deadline
    //
    // A handle: copies stop the same calls. Destroying it stops nothing; the calls are values that outlive it.
    // The executor must outlive the calls.
    template <typename Executor>
    class eventual_scope {
    public:
        // No deadline: stopped only by cancel() or expire()
        explicit eventual_scope(Executor& executor)
            : executor_(&executor), state_(std::make_shared<eventual_detail::scope_state>())
        {
        }
        // Real time: `within` from now
        template <typename Rep, typename Period>
        eventual_scope(Executor& executor, const std::chrono::duration<Rep, Period>& within) : eventual_scope(executor)
        {
            auto clock = std::make_shared<steady_clock_source>();
            const auto when = clock->now() + std::chrono::duration_cast<loop_clock::duration>(within);
            eventual_detail::timekeeper::instance().add(std::move(clock), when, state_, false);
        }
        // `within` from now, as that clock tells the time
        template <typename Rep, typename Period>
        eventual_scope(Executor& executor, const std::chrono::duration<Rep, Period>& within,
                       std::shared_ptr<loop_clock> clock)
            : eventual_scope(executor)
        {
            const auto when = clock->now() + std::chrono::duration_cast<loop_clock::duration>(within);
            eventual_detail::timekeeper::instance().add(std::move(clock), when, state_, true);
        }

        // Wraps a blocking function as nonblocking(executor, f) does, in this scope
        template <typename F>
        auto nonblocking(F&& f) const
        {
            using wrapped = eventual_detail::with_token<std::decay_t<F>>;
            return nonblocking_function<Executor, wrapped>(*executor_, wrapped{std::forward<F>(f), token()}, state_);
        }

        // Stops the scope: see above. False if it had stopped already. From any thread.
        bool cancel() const { return state_->request(eventual_detail::scope_state::cancelled_); }
        // The same, as a deadline: what was given up fails with eventual_timed_out
        bool expire() const { return state_->request(eventual_detail::scope_state::timed_out_); }

        bool stop_requested() const noexcept { return token().stop_requested(); }
        bool timed_out() const noexcept { return token().timed_out(); }
        eventual_stop_token token() const noexcept { return eventual_stop_token(state_); }

    private:
        Executor* executor_;
        std::shared_ptr<eventual_detail::scope_state> state_;
    };

    template <typename T>
    template <typename Executor, typename F>
    auto eventual<T>::then(Executor& executor, F&& f) const
    {
        return nonblocking(executor, std::forward<F>(f))(*this);
    }

    template <typename T>
    template <typename Executor, typename... Handlers>
    eventual<T> eventual<T>::on_error(Executor& executor, Handlers&&... handlers) const
    {
        namespace d = eventual_detail;
        static_assert(sizeof...(Handlers) > 0, "on_error needs at least one handler");
        static_assert(std::is_copy_constructible_v<d::stored<T>>,
                      "on_error passes the value on, so the value must be copyable");
        static_assert(((d::handles_v<std::decay_t<Handlers>> != d::handles::no_exception ||
                        d::has_error<d::stored<T>>::value) && ...),
                      "an on_error handler must take nothing, a std::exception_ptr, or one type of exception; an "
                      "overload set can only handle a result's error");

        auto in = state_;
        auto held = std::make_shared<std::tuple<std::decay_t<Handlers>...>>(std::forward<Handlers>(handlers)...);
        auto state = std::make_shared<d::shared_state<T>>();
        state->takes_failures = true;
        state->needs.push_back(in);

        d::shared_state<T>* self = state.get();
        state->work = [self, in, held]() mutable {
            try {
                if (in->error != nullptr) {
                    const bool mine = std::apply(
                        [&](auto&... h) { return d::caught<T>(self->value, in->error, h...); }, *held);
                    if (!mine)
                        self->error = in->error;
                } else {
                    bool mine = false;
                    if constexpr (d::has_error<d::stored<T>>::value)
                        if (d::holds_error<T>(*in->value))
                            mine = std::apply(
                                [&](auto&... h) { return d::mended<T>(self->value, *in->value, h...); }, *held);
                    if (!mine)
                        self->value.emplace(*in->value);
                }
            } catch (...) {
                self->value.reset();
                self->error = std::current_exception();
            }
            held.reset();                           // the handlers, and what they captured, go before anyone is told
            in.reset();
            self->finish();
        };
        Executor* target = &executor;
        state->launch = [target, state, in] {
            if (in->error != nullptr || d::holds_error<T>(*in->value))
                target->submit([state] { state->run_if_ready(); });
            else
                state->run_if_ready();              // a value passes through where it arrived
        };

        state->outstanding.store(2, std::memory_order_release);
        in->on_done([state] { state->arrived(); });
        state->arrived();

        eventual out;
        out.state_ = std::move(state);
        return out;
    }

    template <typename T>
    template <typename Executor, typename F>
    eventual<T> eventual<T>::finally(Executor& executor, F&& f) const
    {
        namespace d = eventual_detail;
        using function = std::decay_t<F>;
        static_assert(std::is_invocable_v<function&, const eventual&> || std::is_invocable_v<function&>,
                      "finally's function takes nothing, or the settled eventual");
        static_assert(std::is_copy_constructible_v<d::stored<T>>,
                      "finally passes the value on, so the value must be copyable");

        auto held = std::make_shared<function>(std::forward<F>(f));
        auto state = std::make_shared<d::shared_state<T>>();
        state->takes_failures = true;
        state->needs.push_back(state_);

        d::shared_state<T>* self = state.get();
        state->work = [self, settled = *this, held]() mutable {
            try {
                if constexpr (std::is_invocable_v<function&, const eventual&>)
                    std::invoke(*held, std::as_const(settled));
                else
                    std::invoke(*held);
                if (settled.state_->error != nullptr)
                    self->error = settled.state_->error;
                else
                    self->value.emplace(*settled.state_->value);
            } catch (...) {
                self->value.reset();
                self->error = std::current_exception();
            }
            held.reset();
            settled = eventual();
            self->finish();
        };
        Executor* target = &executor;
        state->launch = [target, state] { target->submit([state] { state->run_if_ready(); }); };

        state->outstanding.store(2, std::memory_order_release);
        state_->on_done([state] { state->arrived(); });
        state->arrived();

        eventual out;
        out.state_ = std::move(state);
        return out;
    }

    // try, catch and finally as one wrapped function: attempt(executor, body).on_error(handlers...).finally(f).
    //
    //   auto fetch_ = attempt(pool, fetch_page)
    //                     .on_error([](const timed_out&) { return page::empty(); },
    //                               [](const std::exception&) -> page { throw; })
    //                     .finally([&] { --in_flight; });
    //   auto page = fetch_(url);                         // an eventual<page>, at once
    //
    // Called as a nonblocking function is, with plain values or eventuals. The body runs; if it, or anything it
    // was given, failed, the handlers are tried as eventual::on_error tries them; then the finally function runs,
    // whatever happened, as eventual::finally runs it. on_error may be given more than once (the handlers add
    // up, in order); the handlers always come before the finally function. Each function is held by its own
    // type: nothing is type-erased, and what is not given costs nothing.
    template <typename Executor, typename Body, typename Handlers = std::tuple<>, typename Finally = eventual_detail::unit>
    class attempt_function {
    public:
        attempt_function(Executor& executor, Body body, Handlers handlers = Handlers(), Finally last = Finally())
            : executor_(&executor), body_(std::move(body)), handlers_(std::move(handlers)), finally_(std::move(last))
        {
        }

        template <typename... H>
        auto on_error(H&&... h) const
        {
            auto all = std::tuple_cat(handlers_, std::tuple<std::decay_t<H>...>(std::forward<H>(h)...));
            return attempt_function<Executor, Body, decltype(all), Finally>(*executor_, body_, std::move(all), finally_);
        }

        template <typename F>
        auto finally(F&& f) const
        {
            static_assert(std::is_same_v<Finally, eventual_detail::unit>, "an attempt has one finally function");
            return attempt_function<Executor, Body, Handlers, std::decay_t<F>>(*executor_, body_, handlers_,
                                                                              std::forward<F>(f));
        }

        template <typename... Args>
        auto operator()(Args&&... args) const
        {
            auto made = nonblocking(*executor_, body_)(std::forward<Args>(args)...);
            if constexpr (std::tuple_size_v<Handlers> != 0)
                made = std::apply([&](const auto&... h) { return made.on_error(*executor_, h...); }, handlers_);
            if constexpr (!std::is_same_v<Finally, eventual_detail::unit>)
                made = made.finally(*executor_, finally_);
            return made;
        }

    private:
        Executor* executor_;
        Body body_;
        Handlers handlers_;
        Finally finally_;
    };

    template <typename Executor, typename Body>
    attempt_function<Executor, std::decay_t<Body>> attempt(Executor& executor, Body&& body)
    {
        return attempt_function<Executor, std::decay_t<Body>>(executor, std::forward<Body>(body));
    }

#if defined(TS_MOVEABLES_EVENTUAL_HAS_OVERLOADED)
    // Several functions as one wrapped function, chosen by the arguments' types when it is called:
    // nonblocking(executor, overloaded{f, g, h}), spelled once. Where snicholls-core is on the include path, as
    // C++20.
    template <typename Executor, typename... F>
    auto nonblocking_overloaded(Executor& executor, F&&... f)
    {
        return nonblocking(executor, overloaded{std::forward<F>(f)...});
    }
#endif

    // A std::future as an eventual. A future cannot say when it is ready, so this costs the executor one
    // blocked call until it is: use it at the edge, to bring another library's future in.
    template <typename Executor, typename T>
    eventual<T> eventual_from(Executor& executor, std::future<T> future)
    {
        auto held = std::make_shared<std::future<T>>(std::move(future));
        return nonblocking(executor, [held]() -> T { return held->get(); })();
    }

    // ---- executors, beside the pools ---------------------------------------------------------------------------

    // Each call on a std::thread of its own. For a handful of calls that block for long: there is no limit on
    // the threads it starts. Its threads are joined when it is destroyed, or at join().
    class thread_executor {
    public:
        thread_executor() = default;
        thread_executor(const thread_executor&) = delete;
        thread_executor& operator=(const thread_executor&) = delete;
        ~thread_executor() { join(); }

        template <typename F>
        void submit(F&& f)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            threads_.emplace_back(std::forward<F>(f));
        }

        // Waits for every call submitted so far
        void join()
        {
            for (;;) {
                std::vector<std::thread> mine;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    mine.swap(threads_);
                }
                if (mine.empty())
                    return;
                for (auto& t : mine)
                    t.join();
            }
        }

    private:
        std::mutex mutex_;
        std::vector<std::thread> threads_;
    };

    // Each call through std::async(std::launch::async). Its calls are waited for when it is destroyed, or at
    // join(), including calls that a call submits while it is being waited for.
    class async_executor {
    public:
        async_executor() = default;
        async_executor(const async_executor&) = delete;
        async_executor& operator=(const async_executor&) = delete;
        ~async_executor() { join(); }

        template <typename F>
        void submit(F&& f)
        {
            auto running = std::async(std::launch::async, std::forward<F>(f));
            std::lock_guard<std::mutex> lock(mutex_);
            running_.push_back(std::move(running));
        }

        // Waits for every call submitted so far, and for what those submit
        void join()
        {
            for (;;) {
                std::vector<std::future<void>> mine;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    mine.swap(running_);
                }
                if (mine.empty())
                    return;
                for (auto& f : mine)
                    f.wait();
            }
        }

    private:
        std::mutex mutex_;
        std::vector<std::future<void>> running_;
    };

    // Each call on the thread that made it ready: the caller's, or the one that delivered its last argument.
    // Nothing is concurrent. For tests, and for code that must stay on one thread.
    struct inline_executor {
        template <typename F>
        void submit(F&& f)
        {
            std::forward<F>(f)();
        }
    };

} // namespace snicholls

#endif // ts_moveables_eventual_hpp
