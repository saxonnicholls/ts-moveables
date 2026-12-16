//
//  concepts/bounded_queue.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  The concept twin of interfaces/bounded_queue.hpp: a queue of fixed capacity between threads, as a compile-time
//  constraint instead of a vtable. Most calls have the concrete queue in hand (circular_buffer, mpmc_queue), so an
//  algorithm written over the concept calls it directly and inlines; given a bounded_queue<T>& it goes through the
//  vtable, and the same algorithm serves both.
//
//  The pieces:
//
//    bounded_queue_like<Q>        the try forms, capacity, size and roles as a concept, with their exact types and
//                                 noexcept. The interface satisfies it (asserted at the bottom).
//    is_bounded_queue_like_v<Q>   the same test as a C++17 trait.
//    is_waiting_queue_v<Q>        whether Q has waiting forms of its own (push_wait, pop_wait); a queue without
//                                 them has them from the adapter, which retries the try forms with a pause.
//    bounded_queue_adapter<Impl>  concept to interface: bounded_queue<T> by forwarding to a model, held by value or,
//                                 when Impl is a reference, bound to one (a view).
//    any_bounded_queue<T>         interface to concept: a value owning a bounded_queue<T>, for templates written over
//                                 bounded_queue_like that are handed one chosen at run time.
//    TS_MOVEABLES_BOUNDED_QUEUE   `template <TS_MOVEABLES_BOUNDED_QUEUE Q>`: the concept under C++20, typename under
//                                 C++17 (check is_bounded_queue_like_v in a static_assert there).
//
//  Names follow the standard library's concurrent-queue proposal (P0260): try_ never waits, the waiting forms wait.
//
//  The concept is syntactic only. The semantics - FIFO, exactly once, capacity, a throw changes nothing, and the
//  roles - are the interface's contract, and interfaces/bounded_queue_conformance.hpp is the one kit that checks
//  them, for either form.
//
//  C++17 like the interface; the concept itself needs C++20 concepts.
//

#ifndef concepts_bounded_queue_hpp
#define concepts_bounded_queue_hpp

#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

#include "../interfaces/bounded_queue.hpp"
#include "../utils/cpu_relax.hpp"

#include "detect.hpp"

namespace snicholls
{
    namespace detail
    {
        template <typename Q, typename = void>
        struct is_bounded_queue_like : std::false_type {};

        template <typename Q>
        struct is_bounded_queue_like<Q, std::void_t<
            typename Q::value_type,
            decltype(std::declval<Q&>().try_push(std::declval<const typename Q::value_type&>())),
            decltype(std::declval<Q&>().try_push(std::declval<typename Q::value_type&&>())),
            decltype(std::declval<Q&>().try_pop(std::declval<typename Q::value_type&>())),
            decltype(std::declval<const Q&>().capacity()),
            decltype(std::declval<const Q&>().size()),
            decltype(std::declval<const Q&>().roles())>>
            : std::bool_constant<
                  std::is_same_v<decltype(std::declval<Q&>().try_push(
                                     std::declval<const typename Q::value_type&>())), bool> &&
                  std::is_same_v<decltype(std::declval<Q&>().try_push(
                                     std::declval<typename Q::value_type&&>())), bool> &&
                  std::is_same_v<decltype(std::declval<Q&>().try_pop(
                                     std::declval<typename Q::value_type&>())), bool> &&
                  std::is_same_v<decltype(std::declval<const Q&>().capacity()), std::size_t> &&
                  std::is_same_v<decltype(std::declval<const Q&>().size()), std::size_t> &&
                  std::is_same_v<decltype(std::declval<const Q&>().roles()), queue_roles> &&
                  noexcept(std::declval<const Q&>().capacity()) && noexcept(std::declval<const Q&>().size()) &&
                  noexcept(std::declval<const Q&>().roles())> {};

        template <typename Q, typename = void>
        struct is_waiting_queue : std::false_type {};

        template <typename Q>
        struct is_waiting_queue<Q, std::void_t<
            decltype(std::declval<Q&>().push_wait(std::declval<const typename Q::value_type&>())),
            decltype(std::declval<Q&>().push_wait(std::declval<typename Q::value_type&&>())),
            decltype(std::declval<Q&>().pop_wait(std::declval<typename Q::value_type&>()))>> : std::true_type {};
    } // namespace detail

    // Whether Q has bounded_queue's members: the C++17 spelling of bounded_queue_like
    template <typename Q>
    inline constexpr bool is_bounded_queue_like_v = detail::is_bounded_queue_like<std::remove_cv_t<Q>>::value;

    // Whether Q has waiting forms of its own
    template <typename Q>
    inline constexpr bool is_waiting_queue_v =
        is_bounded_queue_like_v<Q> && detail::is_waiting_queue<std::remove_cv_t<Q>>::value;

#if TS_MOVEABLES_HAS_CONCEPTS
    template <typename Q>
    concept bounded_queue_like =
        requires { typename Q::value_type; } &&
        requires(Q& q, const typename Q::value_type& c, typename Q::value_type&& m, typename Q::value_type& out) {
            { q.try_push(c) } -> std::same_as<bool>;
            { q.try_push(std::move(m)) } -> std::same_as<bool>;
            { q.try_pop(out) } -> std::same_as<bool>;
        } &&
        requires(const Q& q) {
            { q.capacity() } noexcept -> std::same_as<std::size_t>;
            { q.size() } noexcept -> std::same_as<std::size_t>;
            { q.roles() } noexcept -> std::same_as<queue_roles>;
        };

    template <typename Q>
    concept waiting_queue = bounded_queue_like<Q> && is_waiting_queue_v<Q>;

#define TS_MOVEABLES_BOUNDED_QUEUE ::snicholls::bounded_queue_like
#else
#define TS_MOVEABLES_BOUNDED_QUEUE typename
#endif

    // Waits for a model that has no waiting forms of its own: the try form again, with a pause between
    template <typename Q, typename V>
    void push_wait(Q& q, V&& v) {
        if constexpr (is_waiting_queue_v<Q>) {
            q.push_wait(std::forward<V>(v));
        } else if constexpr (std::is_rvalue_reference_v<V&&>) {
            // try_push(T&&) moves only when it succeeds, so the same value is offered again
            while (!q.try_push(std::move(v))) {
                utils::cpu_relax();
            }
        } else {
            while (!q.try_push(v)) {
                utils::cpu_relax();
            }
        }
    }

    template <typename Q>
    void pop_wait(Q& q, typename Q::value_type& out) {
        if constexpr (is_waiting_queue_v<Q>) {
            q.pop_wait(out);
        } else {
            while (!q.try_pop(out)) {
                utils::cpu_relax();
            }
        }
    }

    // bounded_queue<T> by forwarding to a bounded_queue_like model. Impl is the model, held by value, or a reference
    // to one (a view that binds to it). With a DefaultCapacity the adapter is default-constructible, making an Impl of
    // that capacity: what a named twin's bindings make (concurrent/queue_twins.hpp).
    template <typename Impl, std::size_t DefaultCapacity = 0>
    class bounded_queue_adapter final : public bounded_queue<typename std::remove_reference_t<Impl>::value_type>
    {
        static_assert(is_bounded_queue_like_v<std::remove_reference_t<Impl>>,
                      "snicholls::bounded_queue_adapter: Impl does not have bounded_queue's members (try_push, "
                      "try_pop, capacity() const noexcept, size() const noexcept, roles() const noexcept)");

    public:
        using implementation_type = std::remove_reference_t<Impl>;
        using value_type = typename implementation_type::value_type;

        template <typename... Args,
                  std::enable_if_t<std::is_constructible_v<Impl, Args...> &&
                                       (sizeof...(Args) > 0 || DefaultCapacity == 0), int> = 0>
        explicit bounded_queue_adapter(Args&&... args) noexcept(std::is_nothrow_constructible_v<Impl, Args...>)
            : impl_(std::forward<Args>(args)...)
        {
        }

        template <std::size_t C = DefaultCapacity, std::enable_if_t<(C > 0), int> = 0>
        bounded_queue_adapter() : impl_(C)
        {
        }

        implementation_type& implementation() noexcept { return impl_; }
        const implementation_type& implementation() const noexcept { return impl_; }

        bool try_push(const value_type& v) override { return impl_.try_push(v); }
        bool try_push(value_type&& v) override { return impl_.try_push(std::move(v)); }
        bool try_pop(value_type& out) override { return impl_.try_pop(out); }

        void push_wait(const value_type& v) override { snicholls::push_wait(impl_, v); }
        void push_wait(value_type&& v) override { snicholls::push_wait(impl_, std::move(v)); }
        void pop_wait(value_type& out) override { snicholls::pop_wait(impl_, out); }

        std::size_t capacity() const noexcept override { return impl_.capacity(); }
        std::size_t size() const noexcept override { return impl_.size(); }
        queue_roles roles() const noexcept override { return impl_.roles(); }

    private:
        Impl impl_;
    };

    // A value owning a bounded_queue<T>, which models bounded_queue_like: for a template written over the concept
    // that is handed a queue chosen at run time
    template <typename T>
    class any_bounded_queue
    {
    public:
        using value_type = T;

        explicit any_bounded_queue(std::unique_ptr<bounded_queue<T>> q) noexcept : q_(std::move(q)) {}

        // Adapts and owns any model
        template <typename Impl>
        static any_bounded_queue of(Impl impl)
        {
            return any_bounded_queue(std::make_unique<bounded_queue_adapter<Impl>>(std::move(impl)));
        }

        bounded_queue<T>& queue() noexcept { return *q_; }

        bool try_push(const T& v) { return q_->try_push(v); }
        bool try_push(T&& v) { return q_->try_push(std::move(v)); }
        bool try_pop(T& out) { return q_->try_pop(out); }
        void push_wait(const T& v) { q_->push_wait(v); }
        void push_wait(T&& v) { q_->push_wait(std::move(v)); }
        void pop_wait(T& out) { q_->pop_wait(out); }
        std::size_t capacity() const noexcept { return q_->capacity(); }
        std::size_t size() const noexcept { return q_->size(); }
        queue_roles roles() const noexcept { return q_->roles(); }

    private:
        std::unique_ptr<bounded_queue<T>> q_;
    };

} // namespace snicholls

// The interface satisfies its own concept: a member changed on one side only fails here
static_assert(snicholls::is_bounded_queue_like_v<snicholls::bounded_queue<int>>,
              "snicholls::bounded_queue no longer matches is_bounded_queue_like_v in concepts/bounded_queue.hpp");
static_assert(snicholls::is_waiting_queue_v<snicholls::bounded_queue<int>>);
static_assert(snicholls::is_bounded_queue_like_v<snicholls::any_bounded_queue<int>>);
#if TS_MOVEABLES_HAS_CONCEPTS
static_assert(snicholls::bounded_queue_like<snicholls::bounded_queue<int>>,
              "snicholls::bounded_queue no longer matches bounded_queue_like in concepts/bounded_queue.hpp");
static_assert(snicholls::waiting_queue<snicholls::any_bounded_queue<int>>);
#endif

#endif /* concepts_bounded_queue_hpp */
