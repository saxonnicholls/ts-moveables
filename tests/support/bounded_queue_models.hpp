//
//  bounded_queue_models.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Test models of bounded_queue_like shared by tests/concepts/bounded_queue_test.cpp and
//  tests/interfaces/bounded_queue_test.cpp:
//    - locked_queue: a mutex and a deque, with no vtable and no waiting forms of its own, so the adapter's waiting
//      forms are the ones used;
//    - two that are nearly right, which the trait must refuse;
//    - one with a fault to choose, which the conformance kit must catch.
//

#ifndef ts_moveables_tests_bounded_queue_models_hpp
#define ts_moveables_tests_bounded_queue_models_hpp

#include <cstddef>
#include <deque>
#include <iostream>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "../../TSMoveables/concepts/bounded_queue.hpp"
#include "../../TSMoveables/interfaces/bounded_queue_conformance.hpp"

namespace bounded_queue_tests {

using namespace snicholls;

// What a broken queue gets wrong
enum class fault { none, lifo, one_too_many, moves_on_failure };

template <typename T>
class locked_queue {
public:
    using value_type = T;

    explicit locked_queue(std::size_t capacity, fault f = fault::none) : cap_(capacity), fault_(f) {}
    locked_queue(locked_queue&& o) noexcept : q_(std::move(o.q_)), cap_(o.cap_), fault_(o.fault_) {}

    bool try_push(const T& v) {
        std::lock_guard<std::mutex> lock(m_);
        if (q_.size() >= limit())
            return false;
        q_.push_back(v);
        return true;
    }
    bool try_push(T&& v) {
        std::lock_guard<std::mutex> lock(m_);
        if (q_.size() >= limit()) {
            if (fault_ == fault::moves_on_failure) {
                [[maybe_unused]] T gone(std::move(v));   // the fault: the argument is taken although nothing was pushed
            }
            return false;
        }
        q_.push_back(std::move(v));
        return true;
    }
    bool try_pop(T& out) {
        std::lock_guard<std::mutex> lock(m_);
        if (q_.empty())
            return false;
        if (fault_ == fault::lifo) {
            out = std::move(q_.back());
            q_.pop_back();
        } else {
            out = std::move(q_.front());
            q_.pop_front();
        }
        return true;
    }

    std::size_t capacity() const noexcept { return cap_; }
    std::size_t size() const noexcept {
        std::lock_guard<std::mutex> lock(m_);
        return q_.size();
    }
    queue_roles roles() const noexcept { return mpmc_roles; }

private:
    std::size_t limit() const noexcept { return fault_ == fault::one_too_many ? cap_ + 1 : cap_; }

    mutable std::mutex m_;
    std::deque<T> q_;
    std::size_t cap_;
    fault fault_;
};

// Nearly right: roles() missing
struct no_roles {
    using value_type = int;
    bool try_push(const int&) { return false; }
    bool try_push(int&&) { return false; }
    bool try_pop(int&) { return false; }
    std::size_t capacity() const noexcept { return 0; }
    std::size_t size() const noexcept { return 0; }
};

// Nearly right: size() may throw
struct throwing_size {
    using value_type = int;
    bool try_push(const int&) { return false; }
    bool try_push(int&&) { return false; }
    bool try_pop(int&) { return false; }
    std::size_t capacity() const noexcept { return 0; }
    std::size_t size() const { return 0; }
    queue_roles roles() const noexcept { return spsc_roles; }
};

// A factory for the kit: a locked_queue of the element type it asks for, with the chosen fault
inline auto locked(fault f = fault::none) {
    return [f](auto element, std::size_t capacity) {
        return locked_queue<typename decltype(element)::type>(capacity, f);
    };
}

inline void print(const std::vector<std::string>& failures)
{
    for (const auto& f : failures)
        std::cerr << "  bounded queue conformance: " << f << "\n";
}

inline bool reports(const std::vector<std::string>& failures, const std::string& part)
{
    for (const auto& f : failures)
        if (f.find(part) != std::string::npos)
            return true;
    return false;
}

} // namespace bounded_queue_tests

#endif /* ts_moveables_tests_bounded_queue_models_hpp */
