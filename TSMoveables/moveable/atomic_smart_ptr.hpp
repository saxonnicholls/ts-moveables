//
//  atomic_smart_ptr.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - atomic owning pointers, moveable.
//
//  moveable_atomic<T> wraps std::atomic<T>, which takes only trivially copyable
//  types: it cannot hold an owner. The standard's answers are partial.
//  std::atomic<std::shared_ptr<T>> is C++20, is not in every standard library,
//  and where it exists a load takes a lock or spins on a bit of the pointer.
//  std::atomic<std::unique_ptr<T>> does not exist, because there is nothing a
//  load could safely return: the moment after it, another thread may store, and
//  the object is gone.
//
//  Hazard pointers (concurrent/hazard_pointer.hpp) are what was missing. A
//  reader publishes the object it is about to use; a writer that replaces the
//  object retires it, and it is destroyed once no reader holds it. So:
//
//    moveable_atomic_unique_ptr<T>   one owner, many readers. load() returns a
//                                    protected_ptr: the object, safe to use for
//                                    as long as the protected_ptr lives.
//    moveable_atomic_shared_ptr<T>   std::atomic<std::shared_ptr<T>>'s interface
//                                    on C++17 (wait and notify included), with a
//                                    lock-free load; and
//                                    protect(), which reads the object without
//                                    touching its reference count at all.
//
//  Both are moveable: a move takes the pointer and leaves the source null, as a
//  move of the smart pointer itself does. Neither declares a copy, a move or a
//  destructor (the rule of zero).
//

#ifndef ts_moveables_atomic_smart_ptr_hpp
#define ts_moveables_atomic_smart_ptr_hpp

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <type_traits>
#include <utility>

#include "../concurrent/hazard_pointer.hpp"

namespace snicholls
{
    template <typename T, typename D = std::default_delete<T>, typename Reclamation = scan_every<16>>
    class moveable_atomic_unique_ptr;
    template <typename T, typename Reclamation = scan_every<16>>
    class moveable_atomic_shared_ptr;

    namespace hazard_detail
    {
        // One domain for every atomic smart pointer with the same Reclamation, whatever it points to
        struct atomic_ptr_tag {};
        template <typename Reclamation>
        using atomic_ptr_domain = static_hazard_domain<erased_object, 1, erased_reclaim, Reclamation, atomic_ptr_tag>;

        // What the atomic holds: a record that owns the object, and knows how to destroy itself
        template <typename T>
        struct owned_record : erased_object {
            T* ptr = nullptr;
        };
        template <typename T, typename D>
        struct adopted_record : owned_record<T> {
            explicit adopted_record(T* p) noexcept
            {
                this->ptr = p;
                this->reclaim_ = [](erased_object* self) noexcept {
                    auto* r = static_cast<adopted_record*>(self);
                    D()(r->ptr);
                    node_cache<adopted_record>::destroy(r);
                };
            }
        };
        template <typename T>
        struct inline_record : owned_record<T> {
            T value;                                // beside the record: a reader takes no second cache miss
            template <typename... Args>
            explicit inline_record(Args&&... args) : value(std::forward<Args>(args)...)
            {
                this->ptr = &value;
                this->reclaim_ = [](erased_object* self) noexcept {
                    node_cache<inline_record>::destroy(static_cast<inline_record*>(self));
                };
            }
        };
        template <typename T>
        struct shared_record : erased_object {
            std::shared_ptr<T> held;
            explicit shared_record(std::shared_ptr<T> p) noexcept : held(std::move(p))
            {
                this->reclaim_ = [](erased_object* self) noexcept {
                    node_cache<shared_record>::destroy(static_cast<shared_record*>(self));
                };
            }
        };

        // The atomic record pointer, and what moving and destroying it means, once
        template <typename Record, typename Reclamation>
        struct record_cell {
            using domain_type = atomic_ptr_domain<Reclamation>;

            std::atomic<Record*> held{nullptr};

            constexpr record_cell() noexcept = default;
            explicit record_cell(Record* r) noexcept : held(r) {}
            record_cell(record_cell&& other) noexcept : held(other.held.exchange(nullptr)) {}
            record_cell& operator=(record_cell&& other) noexcept
            {
                if (this != &other)
                    replace(other.held.exchange(nullptr));
                return *this;
            }
            ~record_cell() { replace(nullptr); }

            void replace(Record* r) noexcept { retire(held.exchange(r)); }
            static void retire(Record* old) noexcept
            {
                if (old != nullptr)
                    domain_type::retire(old);
            }
        };

        // Where threads wait for an atomic smart pointer to change. The pointer itself stays one word: waiters
        // are kept here, by the pointer's address, in a table shared by all of them. Two pointers may share a
        // place, so a notify wakes everyone waiting there and each looks again; a wait never returns for a value
        // that has not changed.
        struct wait_place {
            std::mutex mutex;
            std::condition_variable changed;
            std::atomic<std::size_t> waiting{0};
        };
        inline wait_place& wait_place_for(const void* address) noexcept
        {
            static wait_place places[64];
            auto a = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(address));
            a ^= a >> 33;
            a *= 0xff51afd7ed558ccdull;
            a ^= a >> 33;
            return places[a & 63u];
        }
        // Blocks while still_same() holds. A thread that stores and then notifies cannot be missed: the waiter
        // counts itself before it looks, and the notifier looks at the count after it has stored.
        template <typename Same>
        void wait_while(const void* address, Same&& still_same)
        {
            wait_place& place = wait_place_for(address);
            std::unique_lock<std::mutex> lock(place.mutex);
            place.waiting.fetch_add(1);
            while (still_same())
                place.changed.wait(lock);
            place.waiting.fetch_sub(1);
        }
        inline void wake(const void* address) noexcept
        {
            wait_place& place = wait_place_for(address);
            if (place.waiting.load() == 0)
                return;                             // nobody waits: a notify costs one load
            {
                std::lock_guard<std::mutex> lock(place.mutex);     // so a waiter is either looking or asleep
            }
            place.changed.notify_all();
        }

        // A pointer that owns nothing and is null after a move: what lets protected_ptr keep the rule of zero
        struct no_delete {
            template <typename U>
            void operator()(U*) const noexcept {}
        };
        template <typename U>
        using borrowed = std::unique_ptr<U, no_delete>;
    } // namespace hazard_detail

    // What a load of an atomic smart pointer returns: the object, which cannot be destroyed while this lives,
    // whatever is stored meanwhile. Moveable, to another thread too; not copyable. Holding one delays the
    // destruction of that one object and nothing else, so keep it for as long as the object is in use and no
    // longer.
    template <typename T, typename Reclamation = scan_every<16>>
    class protected_ptr {
    public:
        using element_type = T;

        protected_ptr() noexcept = default;

        T* get() const noexcept { return ptr_.get(); }
        T& operator*() const noexcept { return *ptr_; }
        T* operator->() const noexcept { return ptr_.get(); }
        explicit operator bool() const noexcept { return ptr_ != nullptr; }

        // Lets go of the object now
        void reset() noexcept
        {
            ptr_.reset();
            record_.reset();
            hold_ = hold_type();
        }

    private:
        template <typename, typename, typename>
        friend class moveable_atomic_unique_ptr;
        template <typename, typename>
        friend class moveable_atomic_shared_ptr;

        using hold_type = basic_hazard_pointer<hazard_detail::atomic_ptr_domain<Reclamation>>;

        hold_type hold_;
        hazard_detail::borrowed<hazard_detail::erased_object> record_;     // which record: the identity a compare uses
        hazard_detail::borrowed<T> ptr_;
    };

    template <typename T, typename R>
    bool operator==(const protected_ptr<T, R>& p, std::nullptr_t) noexcept
    {
        return p.get() == nullptr;
    }
    template <typename T, typename R>
    bool operator!=(const protected_ptr<T, R>& p, std::nullptr_t) noexcept
    {
        return p.get() != nullptr;
    }

    // An atomic unique_ptr: one owner, replaced atomically, read by any number of threads without a lock.
    //
    //   moveable_atomic_unique_ptr<config> current(std::make_unique<config>(...));
    //   auto c = current.load();                 // protected_ptr<config>: safe until c goes
    //   current.store(std::make_unique<config>(...));     // the old one is destroyed when no reader holds it
    //   current.update([](const config* old) { return std::make_unique<config>(*old, change); });
    //
    // There is no exchange() that hands the old object back as a unique_ptr, and no release(): a reader may
    // still be using it, so nobody can be given sole ownership of it. The old object is destroyed by the
    // domain, on a thread that stores, once no protected_ptr holds it: at the latest when that thread has
    // retired 16 more (Reclamation, a hazard_reclamation_like, sets the bound), or at collect().
    //
    // emplace() and make() build the object beside the pointer's own record, which saves a reader one cache
    // miss over an adopted unique_ptr.
    //
    // D must be stateless (an empty class), as default_delete is: it is constructed where it is called.
    //
    // A move takes the pointer and leaves the source null. It is unchecked: move only when no other thread is
    // storing to either. Readers may hold protected_ptrs across a move, and past the pointer's destruction.
    template <typename T, typename D, typename Reclamation>
    class moveable_atomic_unique_ptr {
        static_assert(std::is_empty_v<D> && std::is_default_constructible_v<D>,
                      "snicholls::moveable_atomic_unique_ptr: the deleter must be stateless");

        using record = hazard_detail::owned_record<T>;
        using cell = hazard_detail::record_cell<record, Reclamation>;

    public:
        using element_type = T;
        using pointer = T*;
        using deleter_type = D;
        using protected_type = protected_ptr<T, Reclamation>;
        using domain_type = typename cell::domain_type;

        static constexpr bool is_always_lock_free = true;
        bool is_lock_free() const noexcept { return true; }

        constexpr moveable_atomic_unique_ptr() noexcept = default;
        constexpr moveable_atomic_unique_ptr(std::nullptr_t) noexcept {}
        moveable_atomic_unique_ptr(std::unique_ptr<T, D> p) : cell_(adopt(p)) {}

        // An atomic pointer to a T built from args, in one allocation
        template <typename... Args>
        static moveable_atomic_unique_ptr make(Args&&... args)
        {
            moveable_atomic_unique_ptr out;
            out.cell_.held.store(build(std::forward<Args>(args)...), std::memory_order_relaxed);
            return out;
        }

        // The object now held, protected for as long as the result lives. Lock-free.
        protected_type load() const
        {
            protected_type out;
            out.hold_ = typename protected_type::hold_type(domain_type());
            if (record* r = out.hold_.protect(cell_.held)) {
                out.record_.reset(r);
                out.ptr_.reset(r->ptr);
            }
            return out;
        }

        // Replaces the object. The old one is destroyed once no reader holds it.
        void store(std::unique_ptr<T, D> p) { cell_.replace(adopt(p)); }
        template <typename... Args>
        void emplace(Args&&... args)
        {
            cell_.replace(build(std::forward<Args>(args)...));
        }
        void reset() noexcept { cell_.replace(nullptr); }
        moveable_atomic_unique_ptr& operator=(std::unique_ptr<T, D> p)
        {
            store(std::move(p));
            return *this;
        }

        // Stores desired if the object held is still the one `expected` protects (or still none, if expected
        // is empty). On success desired is taken and left null; on failure it is untouched.
        bool compare_exchange(const protected_type& expected, std::unique_ptr<T, D>& desired)
        {
            record* was = static_cast<record*>(expected.record_.get());
            record* next = adopt(desired);
            if (cell_.held.compare_exchange_strong(was, next)) {
                cell::retire(static_cast<record*>(expected.record_.get()));
                return true;
            }
            if (next != nullptr) {
                desired.reset(next->ptr);           // hand the object back, and free only the record
                using adopted = hazard_detail::adopted_record<T, D>;
                node_cache<adopted>::destroy(static_cast<adopted*>(next));
            }
            return false;
        }

        // Read, copy, update: replaces the object with f(current), where f takes const T* (null if there is
        // none) and returns a unique_ptr. f runs again if another thread stored meanwhile, so it must not
        // have effects of its own.
        template <typename F>
        void update(F&& f)
        {
            for (;;) {
                const protected_type current = load();
                std::unique_ptr<T, D> next = f(static_cast<const T*>(current.get()));
                if (compare_exchange(current, next))
                    return;
            }
        }

        // A snapshot: whether an object was held at some instant during the call
        explicit operator bool() const noexcept { return cell_.held.load(std::memory_order_acquire) != nullptr; }

        // Destroys, now, every replaced object that no reader holds. Returns how many still wait on this thread.
        static std::size_t collect() { return domain_type::collect(); }

    private:
        cell cell_;

        static record* adopt(std::unique_ptr<T, D>& p)
        {
            if (p == nullptr)
                return nullptr;
            record* r = node_cache<hazard_detail::adopted_record<T, D>>::make(p.get());
            (void)p.release();                      // only once the record exists: make may throw
            return r;
        }
        template <typename... Args>
        static record* build(Args&&... args)
        {
            return node_cache<hazard_detail::inline_record<T>>::make(std::forward<Args>(args)...);
        }
    };

    // An atomic shared_ptr: the interface of C++20's std::atomic<std::shared_ptr<T>>, on C++17, lock-free.
    //
    //   moveable_atomic_shared_ptr<config> current(std::make_shared<config>(...));
    //   std::shared_ptr<config> c = current.load();       // a reference of your own
    //   current.store(std::make_shared<config>(...));
    //   auto view = current.protect();                    // protected_ptr<config>: no reference count touched
    //
    // More than the standard has: protect(). A load copies the shared_ptr, which writes the reference count,
    // one cache line shared by every reader. protect() publishes a hazard slot instead and writes nothing
    // shared, so readers scale with their number. Use load() to keep the object, protect() to look at it.
    //
    // wait, notify_one and notify_all are the standard's. The pointer stays one word: waiters are kept in a
    // table shared by all atomic smart pointers, and a notify with nobody waiting costs one load. The
    // memory_order arguments are accepted and every operation is sequentially consistent.
    //
    // A replaced shared_ptr is released (its count dropped) once no reader is in the middle of loading or
    // protecting it: at the latest when the storing thread has replaced 16 more (Reclamation sets the bound),
    // or at collect(). If you need the old object's last reference dropped now, take it with exchange().
    //
    // A move takes the pointer and leaves the source null; a copy shares it, as copying a shared_ptr does.
    // Both are unchecked: move or assign only when no other thread is storing to the target.
    template <typename T, typename Reclamation>
    class moveable_atomic_shared_ptr {
        using record = hazard_detail::shared_record<T>;

        // The cell, with what copying it means
        struct cell : hazard_detail::record_cell<record, Reclamation> {
            using base = hazard_detail::record_cell<record, Reclamation>;
            using base::base;
            constexpr cell() noexcept = default;
            cell(cell&&) noexcept = default;
            cell& operator=(cell&&) noexcept = default;
            cell(const cell& other) : base(make(read(other.held))) {}
            cell& operator=(const cell& other)
            {
                if (this != &other)
                    this->replace(make(read(other.held)));
                return *this;
            }
        };

    public:
        using value_type = std::shared_ptr<T>;
        using element_type = T;
        using protected_type = protected_ptr<T, Reclamation>;
        using domain_type = hazard_detail::atomic_ptr_domain<Reclamation>;

        static constexpr bool is_always_lock_free = true;
        bool is_lock_free() const noexcept { return true; }

        constexpr moveable_atomic_shared_ptr() noexcept = default;
        constexpr moveable_atomic_shared_ptr(std::nullptr_t) noexcept {}
        moveable_atomic_shared_ptr(std::shared_ptr<T> desired) : cell_(make(std::move(desired))) {}

        std::shared_ptr<T> load(std::memory_order = std::memory_order_seq_cst) const { return read(cell_.held); }
        operator std::shared_ptr<T>() const { return load(); }

        void store(std::shared_ptr<T> desired, std::memory_order = std::memory_order_seq_cst)
        {
            cell_.replace(make(std::move(desired)));
        }
        void operator=(std::shared_ptr<T> desired) { store(std::move(desired)); }

        std::shared_ptr<T> exchange(std::shared_ptr<T> desired, std::memory_order = std::memory_order_seq_cst)
        {
            record* old = cell_.held.exchange(make(std::move(desired)));
            // A copy, not a move: a reader that protected `old` before the exchange may be copying it too
            std::shared_ptr<T> out = old != nullptr ? old->held : std::shared_ptr<T>();
            cell::retire(old);
            return out;
        }

        // Stores desired if the shared_ptr held is expected (the same object and the same ownership);
        // otherwise expected becomes what is held. The weak form is the strong one.
        bool compare_exchange_strong(std::shared_ptr<T>& expected, std::shared_ptr<T> desired,
                                     std::memory_order = std::memory_order_seq_cst,
                                     std::memory_order = std::memory_order_seq_cst)
        {
            hold_type hold{domain_type()};
            record* next = nullptr;
            bool made = false;
            for (;;) {
                record* current = hold.protect(cell_.held);
                const std::shared_ptr<T> none;
                const std::shared_ptr<T>& now = current != nullptr ? current->held : none;
                if (!same(now, expected)) {
                    expected = now;
                    if (next != nullptr)
                        node_cache<record>::destroy(next);
                    return false;
                }
                if (!made) {
                    next = make(std::move(desired));
                    made = true;
                }
                // `current` is protected, so its address cannot have been freed and used again: equal means same
                if (cell_.held.compare_exchange_strong(current, next)) {
                    hold.reset_protection();
                    cell::retire(current);
                    return true;
                }
            }
        }
        bool compare_exchange_weak(std::shared_ptr<T>& expected, std::shared_ptr<T> desired,
                                   std::memory_order = std::memory_order_seq_cst,
                                   std::memory_order = std::memory_order_seq_cst)
        {
            return compare_exchange_strong(expected, std::move(desired));
        }

        // Blocks until the shared_ptr held is not `old` (another object, or the same one under other
        // ownership), as a notify_one or notify_all reports. Returns at once if it already differs. A store
        // does not notify by itself, as the standard's does not.
        void wait(const std::shared_ptr<T>& old, std::memory_order = std::memory_order_seq_cst) const
        {
            hazard_detail::wait_while(this, [&] {
                hold_type hold{domain_type()};
                record* current = hold.protect(cell_.held);
                const std::shared_ptr<T> none;
                return same(current != nullptr ? current->held : none, old);
            });
        }
        // Wakes threads blocked in wait() on this pointer. notify_one wakes at least one of them; because
        // waiters on different pointers can share a place, it may wake more, and each looks again.
        void notify_one() const noexcept { hazard_detail::wake(this); }
        void notify_all() const noexcept { hazard_detail::wake(this); }

        // The object now held, protected for as long as the result lives, with no reference taken. Lock-free,
        // and writes nothing other threads read.
        protected_type protect() const
        {
            protected_type out;
            out.hold_ = hold_type(domain_type());
            if (record* r = out.hold_.protect(cell_.held)) {
                out.record_.reset(r);
                out.ptr_.reset(r->held.get());
            }
            return out;
        }

        // Releases, now, every replaced shared_ptr that no reader holds. Returns how many still wait on this
        // thread.
        static std::size_t collect() { return domain_type::collect(); }

    private:
        using hold_type = basic_hazard_pointer<domain_type>;

        cell cell_;

        static record* make(std::shared_ptr<T> p)
        {
            return p != nullptr ? node_cache<record>::make(std::move(p)) : nullptr;
        }
        static std::shared_ptr<T> read(const std::atomic<record*>& held)
        {
            hold_type hold{domain_type()};
            record* r = hold.protect(held);
            return r != nullptr ? r->held : std::shared_ptr<T>();
        }
        static bool same(const std::shared_ptr<T>& a, const std::shared_ptr<T>& b) noexcept
        {
            return a.get() == b.get() && !a.owner_before(b) && !b.owner_before(a);
        }
    };

} // namespace snicholls

#endif // ts_moveables_atomic_smart_ptr_hpp
