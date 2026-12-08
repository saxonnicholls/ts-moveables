//
//  linearizability.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - a linearizability check for small recorded histories (after Wing and Gong, "Testing and
//  Verifying Concurrent Objects", 1993). Threads record each operation with a stamp taken before the call and one
//  after it; the history is linearizable when the operations can be put in one order that respects every
//  "A returned before B was called" and that a sequential model of the structure accepts.
//
//  The search is exhaustive, so histories stay small (a dozen operations); the evidence comes from running many.
//

#ifndef ts_moveables_test_linearizability_hpp
#define ts_moveables_test_linearizability_hpp

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace linearizability {

struct operation {
    bool is_push = false;
    int value = 0;              // pushed, or popped when found
    bool found = false;         // a pop that returned an element
    std::uint64_t called = 0;
    std::uint64_t returned = 0;
};

inline std::atomic<std::uint64_t>& stamp()
{
    static std::atomic<std::uint64_t> s{0};
    return s;
}

// Runs one operation on a structure and records it
template <typename Structure>
operation record_push(Structure& s, int v)
{
    operation op;
    op.is_push = true;
    op.value = v;
    op.called = stamp().fetch_add(1);
    s.push(v);
    op.returned = stamp().fetch_add(1);
    return op;
}
template <typename Structure>
operation record_pop(Structure& s)
{
    operation op;
    op.called = stamp().fetch_add(1);
    op.found = s.try_pop(op.value);
    op.returned = stamp().fetch_add(1);
    return op;
}

// The sequential models: what a correct stack and queue do with one operation
struct stack_model {
    std::vector<int> items;
    bool apply(const operation& op)
    {
        if (op.is_push) {
            items.push_back(op.value);
            return true;
        }
        if (items.empty())
            return !op.found;
        if (!op.found || op.value != items.back())
            return false;
        items.pop_back();
        return true;
    }
};
struct queue_model {
    std::deque<int> items;
    bool apply(const operation& op)
    {
        if (op.is_push) {
            items.push_back(op.value);
            return true;
        }
        if (items.empty())
            return !op.found;
        if (!op.found || op.value != items.front())
            return false;
        items.pop_front();
        return true;
    }
};

// An operation on a map (a set is a map whose values are ignored), and what it answered
struct map_operation {
    enum class kind { insert, assign, erase, find };
    kind what = kind::find;
    int key = 0;
    int value = 0;              // given to insert and assign; answered by a find that found
    bool ok = false;            // insert: was new. assign: was new. erase: was there. find: was there
    std::uint64_t called = 0;
    std::uint64_t returned = 0;
};

// Runs one operation and records it; `call` returns what the structure answered
template <typename Call>
map_operation record(map_operation op, Call&& call)
{
    op.called = stamp().fetch_add(1);
    call(op);
    op.returned = stamp().fetch_add(1);
    return op;
}

// The sequential model: what a correct map does with one operation. Eight keys at most.
struct map_model {
    int value[8] = {};
    bool present[8] = {};
    bool apply(const map_operation& op)
    {
        const auto k = static_cast<std::size_t>(op.key);
        switch (op.what) {
        case map_operation::kind::insert:
            if (present[k])
                return !op.ok;
            if (!op.ok)
                return false;
            present[k] = true;
            value[k] = op.value;
            return true;
        case map_operation::kind::assign:
            if (op.ok == present[k])
                return false;
            present[k] = true;
            value[k] = op.value;
            return true;
        case map_operation::kind::erase:
            if (op.ok != present[k])
                return false;
            present[k] = false;
            return true;
        case map_operation::kind::find:
            if (op.ok != present[k])
                return false;
            return !op.ok || op.value == value[k];
        }
        return false;
    }
};

template <typename Model, typename Op>
bool search(const std::vector<Op>& history, std::vector<bool>& done, std::size_t remaining, const Model& model)
{
    if (remaining == 0)
        return true;
    // An operation may come next only if no other pending operation returned before it was called
    std::uint64_t first_return = UINT64_MAX;
    for (std::size_t i = 0; i < history.size(); ++i)
        if (!done[i] && history[i].returned < first_return)
            first_return = history[i].returned;
    for (std::size_t i = 0; i < history.size(); ++i) {
        if (done[i] || history[i].called > first_return)
            continue;
        Model next = model;
        if (!next.apply(history[i]))
            continue;
        done[i] = true;
        if (search(history, done, remaining - 1, next))
            return true;
        done[i] = false;
    }
    return false;
}

template <typename Model, typename Op>
bool linearizable(const std::vector<Op>& history)
{
    std::vector<bool> done(history.size(), false);
    return search(history, done, history.size(), Model{});
}

} // namespace linearizability

#endif // ts_moveables_test_linearizability_hpp
