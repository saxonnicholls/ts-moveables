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
//  Order is only what the data says. Two calls that share no argument may run in either order. Where one must
//  follow another for its side effect, pass the first's eventual<void> to the second: it is waited for and
//  then dropped from the arguments.
//
//  C++17. No dependency on snicholls-core: a result is recognised by its members.
//

#ifndef ts_moveables_eventual_hpp
#define ts_moveables_eventual_hpp

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace snicholls
{
    template <typename T>
    class eventual;
    template <typename T>
    class eventual_source;
    template <typename Executor, typename F>
    class nonblocking_function;

    namespace eventual_detail
    {
        struct unit {};
        template <typename T>
        using stored = std::conditional_t<std::is_void_v<T>, unit, T>;

        // Where a call is: waiting for arguments, handed to its executor, being run, finished
        enum : int { pending, ready, running, done };

        // What every eventual shares with the calls that wait for it
        struct state_base {
            std::mutex mutex;
            std::condition_variable changed;
            std::atomic<int> phase{pending};
            std::atomic<std::size_t> outstanding{1};        // arguments not yet arrived, and one for the call itself
            std::exception_ptr error;                       // written before phase becomes done, read only after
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
            // its executor; or, if an argument failed, it is not made and carries that failure on.
            void arrived()
            {
                if (outstanding.fetch_sub(1, std::memory_order_acq_rel) != 1)
                    return;
                for (const auto& need : needs)
                    if (need->error != nullptr) {
                        work = nullptr;
                        launch = nullptr;
                        fail(need->error);
                        return;
                    }
                auto go = std::move(launch);
                launch = nullptr;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    phase.store(ready, std::memory_order_release);
                }
                changed.notify_all();
                try {
                    go();
                } catch (...) {
                    // The executor refused it. A waiter may have run it already; if not, it fails with this.
                    if (claim()) {
                        work = nullptr;
                        fail(std::current_exception());
                    }
                }
            }

            bool claim() noexcept
            {
                int expected = ready;
                return phase.compare_exchange_strong(expected, running, std::memory_order_acq_rel);
            }
            void run_claimed()
            {
                auto call = std::move(work);
                work = nullptr;
                call();                             // stores the value or the error, and finishes
            }
            // What the executor runs. Nothing, if a waiter ran the call first.
            void run_if_ready()
            {
                if (claim())
                    run_claimed();
            }

            // Returns when this is done. A call that has not started is run here; one still waiting for
            // arguments has those settled first; only a call another thread is running is waited for.
            void settle()
            {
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
                        std::vector<std::shared_ptr<state_base>> mine;
                        {
                            std::lock_guard<std::mutex> lock(mutex);
                            mine = needs;
                        }
                        for (auto& need : mine)
                            need->settle();
                        // The last argument's arrival moves this on, on whichever thread delivered it
                        std::unique_lock<std::mutex> lock(mutex);
                        changed.wait(lock, [&] { return phase.load(std::memory_order_acquire) != pending; });
                        continue;
                    }
                    std::unique_lock<std::mutex> lock(mutex);
                    changed.wait(lock, [&] { return phase.load(std::memory_order_acquire) == done; });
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
            state->work = [self, held]() mutable {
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
    };

    // Wraps a blocking function, once: the wrapper is called as the function is, and returns at once
    template <typename Executor, typename F>
    nonblocking_function<Executor, std::decay_t<F>> nonblocking(Executor& executor, F&& f)
    {
        return nonblocking_function<Executor, std::decay_t<F>>(executor, std::forward<F>(f));
    }

    template <typename T>
    template <typename Executor, typename F>
    auto eventual<T>::then(Executor& executor, F&& f) const
    {
        return nonblocking(executor, std::forward<F>(f))(*this);
    }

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

    // Each call through std::async(std::launch::async). Its calls are waited for when it is destroyed.
    class async_executor {
    public:
        async_executor() = default;
        async_executor(const async_executor&) = delete;
        async_executor& operator=(const async_executor&) = delete;

        template <typename F>
        void submit(F&& f)
        {
            auto running = std::async(std::launch::async, std::forward<F>(f));
            std::lock_guard<std::mutex> lock(mutex_);
            running_.push_back(std::move(running));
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
