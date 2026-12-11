//
//  concurrent/thread_placement.hpp
//  TSMoveables
//
//  Copyright 2010-2026 Saxon Herschel Nicholls
//
//  Thread Safe Moveables - where a thread runs: its name, its cores, its priority
//
//      snicholls::placed_thread feed({"quote-feed", {3}, snicholls::thread_priority::high}, [&] { run_feed(); });
//
//      // or, on a thread that already exists (the one about to call loop.run(), say):
//      const auto report = snicholls::this_thread::place({"event-loop", {2}});
//      if (!report.cores_applied()) std::cout << report.detail << "\n";
//
//  A thread the scheduler moves between cores arrives with a cold cache, and a thread that shares its core is
//  sometimes not running when the datagram arrives. Neither shows in the median: both are the tail. Pinning the
//  thread that reads the feed, and naming every thread so a profiler says which is which, is the cheapest latency
//  work there is.
//
//  ------------------------------------------------------- the operating systems differ, and this says so
//
//  Every call returns a placement_outcome, because "pin this thread" does not mean the same thing everywhere:
//
//      applied       the operating system did exactly what was asked
//      hint          it took the request as advice (macOS affinity on Intel; realtime on macOS)
//      unsupported   this operating system has no such thing (macOS affinity on Apple silicon)
//      refused       it exists and the operating system said no (a core outside the allowed set, or a priority
//                    that needs a privilege the process does not have)
//
//                    name                 cores                          priority
//      Linux         15 characters        sched_setaffinity: hard        nice; realtime is SCHED_FIFO
//      macOS         63 characters        an affinity tag: a hint        quality-of-service classes
//      Windows       no limit             an affinity mask (64 cores)    SetThreadPriority
//
//  On Apple silicon the quality-of-service class is what decides between performance and efficiency cores, so
//  there thread_priority::high is the nearest thing to pinning.
//
//  A name longer than the operating system allows is cut, not refused. Raising priority above normal on Linux
//  needs CAP_SYS_NICE (or a nice limit); without it the outcome is `refused` and the thread is left as it was.
//
//  C++20, on snicholls-core (enum_name for the outcomes).
//
//  Everything here acts on the calling thread. That is deliberate: a thread that places itself cannot be placed
//  before it exists or after it has gone, and macOS can name no thread but the caller.
//

#ifndef ts_moveables_thread_placement_hpp
#define ts_moveables_thread_placement_hpp

#include <snicholls/core/meta/enums.hpp>

#include <condition_variable>
#include <cstddef>
#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <cerrno>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <cerrno>
#include <mach/mach.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <pthread/qos.h>
#endif

namespace snicholls {

// What the operating system did with one request. Its name as text is core's enum_name(outcome): "applied",
// "hint", "unsupported", "refused"; the same for thread_priority.
enum class placement_outcome { applied, hint, unsupported, refused };

// realtime runs ahead of every normal thread for as long as it wants the core: a realtime thread that spins
// takes its core away from everything else, so give it a core nothing else needs
enum class thread_priority { background, low, normal, high, realtime };

// What to ask for. Anything left at its default is not asked for at all.
struct thread_placement {
    std::string name;        // empty: leave the name
    std::vector<int> cores;  // empty: leave the affinity; one core pins, several confine
    thread_priority priority = thread_priority::normal;
    bool set_priority = false;

    thread_placement() = default;
    thread_placement(std::string name_, std::vector<int> cores_ = {})
        : name(std::move(name_)), cores(std::move(cores_)) {}
    thread_placement(std::string name_, std::vector<int> cores_, thread_priority priority_)
        : name(std::move(name_)), cores(std::move(cores_)), priority(priority_), set_priority(true) {}
};

// What happened to each part of a thread_placement. A part that was not asked for reads as applied.
struct placement_report {
    placement_outcome name = placement_outcome::applied;
    placement_outcome cores = placement_outcome::applied;
    placement_outcome priority = placement_outcome::applied;
    std::string detail;      // one line for each part that was not applied; empty when all were

    bool name_applied() const noexcept { return name == placement_outcome::applied; }
    bool cores_applied() const noexcept { return cores == placement_outcome::applied; }
    bool priority_applied() const noexcept { return priority == placement_outcome::applied; }
    bool all_applied() const noexcept { return name_applied() && cores_applied() && priority_applied(); }
};

// The cores this machine has, never 0
inline unsigned core_count() noexcept
{
    const unsigned n = std::thread::hardware_concurrency();
    return n != 0 ? n : 1;
}

namespace this_thread {

// Name the calling thread, as debuggers, profilers and `top -H` show it
inline placement_outcome set_name(const std::string& name) noexcept
{
#if defined(_WIN32)
    wchar_t wide[256];
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, name.c_str(), -1, wide, 256);
    if (n <= 0)
        return placement_outcome::refused;
    return SUCCEEDED(::SetThreadDescription(::GetCurrentThread(), wide)) ? placement_outcome::applied
                                                                         : placement_outcome::refused;
#elif defined(__linux__)
    char cut[16];                                    // the kernel's limit, with the terminator
    const std::size_t kept = std::min(std::strlen(name.c_str()), sizeof cut - 1);
    std::memcpy(cut, name.c_str(), kept);
    cut[kept] = '\0';
    return ::pthread_setname_np(::pthread_self(), cut) == 0 ? placement_outcome::applied : placement_outcome::refused;
#elif defined(__APPLE__)
    char cut[64];
    std::strncpy(cut, name.c_str(), sizeof cut - 1);
    cut[sizeof cut - 1] = '\0';
    return ::pthread_setname_np(cut) == 0 ? placement_outcome::applied : placement_outcome::refused;
#else
    (void)name;
    return placement_outcome::unsupported;
#endif
}

// The calling thread's name; empty if it has none or the operating system cannot say
inline std::string name()
{
#if defined(_WIN32)
    PWSTR wide = nullptr;
    if (FAILED(::GetThreadDescription(::GetCurrentThread(), &wide)) || wide == nullptr)
        return {};
    char narrow[256];
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, narrow, sizeof narrow, nullptr, nullptr);
    ::LocalFree(wide);
    return n > 0 ? std::string(narrow) : std::string();
#elif defined(__linux__) || defined(__APPLE__)
    char buf[64] = {0};
    if (::pthread_getname_np(::pthread_self(), buf, sizeof buf) != 0)
        return {};
    return buf;
#else
    return {};
#endif
}

// Confine the calling thread to these cores (numbered from 0). One core pins it.
inline placement_outcome pin(const std::vector<int>& cores) noexcept
{
    if (cores.empty())
        return placement_outcome::refused;
#if defined(_WIN32)
    DWORD_PTR mask = 0;
    for (const int c : cores) {
        if (c < 0 || c >= int(sizeof(DWORD_PTR) * 8))
            return placement_outcome::refused;
        mask |= DWORD_PTR(1) << c;
    }
    return ::SetThreadAffinityMask(::GetCurrentThread(), mask) != 0 ? placement_outcome::applied
                                                                    : placement_outcome::refused;
#elif defined(__linux__)
    cpu_set_t set;
    CPU_ZERO(&set);
    for (const int c : cores) {
        if (c < 0 || c >= CPU_SETSIZE)
            return placement_outcome::refused;
        CPU_SET(c, &set);
    }
    return ::sched_setaffinity(0, sizeof set, &set) == 0 ? placement_outcome::applied : placement_outcome::refused;
#elif defined(__APPLE__)
    // No hard affinity on macOS. Threads with the same tag are scheduled to share a cache, which is the most
    // there is; on Apple silicon not even that.
    for (const int c : cores)
        if (c < 0)
            return placement_outcome::refused;
    thread_affinity_policy_data_t policy = {cores.front() + 1};       // 0 means "no tag"
    const kern_return_t rc = ::thread_policy_set(::pthread_mach_thread_np(::pthread_self()), THREAD_AFFINITY_POLICY,
                                                 reinterpret_cast<thread_policy_t>(&policy),
                                                 THREAD_AFFINITY_POLICY_COUNT);
    return rc == KERN_SUCCESS ? placement_outcome::hint : placement_outcome::unsupported;
#else
    return placement_outcome::unsupported;
#endif
}

inline placement_outcome pin(int core) noexcept
{
    if (core < 0)
        return placement_outcome::refused;
#if defined(__linux__)
    if (core >= CPU_SETSIZE)
        return placement_outcome::refused;
    cpu_set_t set;                       // no allocation: this is the form a thread calls as it starts
    CPU_ZERO(&set);
    CPU_SET(core, &set);
    return ::sched_setaffinity(0, sizeof set, &set) == 0 ? placement_outcome::applied : placement_outcome::refused;
#else
    try {
        return pin(std::vector<int>{core});
    } catch (...) {
        return placement_outcome::refused;
    }
#endif
}

// The cores the calling thread may run on; empty where the operating system cannot say (macOS, Windows)
inline std::vector<int> affinity()
{
    std::vector<int> out;
#if defined(__linux__)
    cpu_set_t set;
    CPU_ZERO(&set);
    if (::sched_getaffinity(0, sizeof set, &set) == 0)
        for (int c = 0; c < CPU_SETSIZE; ++c)
            if (CPU_ISSET(c, &set))
                out.push_back(c);
#endif
    return out;
}

// The core the calling thread is on at this instant; -1 where the operating system cannot say
inline int current_core() noexcept
{
#if defined(_WIN32)
    return int(::GetCurrentProcessorNumber());
#elif defined(__linux__)
    return ::sched_getcpu();
#else
    return -1;
#endif
}

inline placement_outcome set_priority(thread_priority p) noexcept
{
#if defined(_WIN32)
    int value = THREAD_PRIORITY_NORMAL;
    switch (p) {
    case thread_priority::background: value = THREAD_PRIORITY_LOWEST; break;
    case thread_priority::low: value = THREAD_PRIORITY_BELOW_NORMAL; break;
    case thread_priority::normal: value = THREAD_PRIORITY_NORMAL; break;
    case thread_priority::high: value = THREAD_PRIORITY_HIGHEST; break;
    case thread_priority::realtime: value = THREAD_PRIORITY_TIME_CRITICAL; break;
    }
    return ::SetThreadPriority(::GetCurrentThread(), value) != 0 ? placement_outcome::applied
                                                                 : placement_outcome::refused;
#elif defined(__linux__)
    if (p == thread_priority::realtime) {
        sched_param param{};
        param.sched_priority = ::sched_get_priority_min(SCHED_FIFO);
        return ::pthread_setschedparam(::pthread_self(), SCHED_FIFO, &param) == 0 ? placement_outcome::applied
                                                                                  : placement_outcome::refused;
    }
    // Back from realtime first, if that is where the thread was: nice means nothing under SCHED_FIFO
    sched_param other{};
    int policy = SCHED_OTHER;
    if (::pthread_getschedparam(::pthread_self(), &policy, &other) == 0 && policy != SCHED_OTHER) {
        other.sched_priority = 0;
        ::pthread_setschedparam(::pthread_self(), SCHED_OTHER, &other);
    }
    int nice = 0;
    switch (p) {
    case thread_priority::background: nice = 19; break;
    case thread_priority::low: nice = 10; break;
    case thread_priority::high: nice = -10; break;
    default: nice = 0; break;
    }
    // On Linux a nice value belongs to a thread, and the thread is named by its kernel id
    const auto tid = static_cast<id_t>(::syscall(SYS_gettid));
    return ::setpriority(PRIO_PROCESS, tid, nice) == 0 ? placement_outcome::applied : placement_outcome::refused;
#elif defined(__APPLE__)
    qos_class_t qos = QOS_CLASS_DEFAULT;
    switch (p) {
    case thread_priority::background: qos = QOS_CLASS_BACKGROUND; break;
    case thread_priority::low: qos = QOS_CLASS_UTILITY; break;
    case thread_priority::normal: qos = QOS_CLASS_DEFAULT; break;
    case thread_priority::high: qos = QOS_CLASS_USER_INITIATED; break;
    case thread_priority::realtime: qos = QOS_CLASS_USER_INTERACTIVE; break;
    }
    if (::pthread_set_qos_class_self_np(qos, 0) != 0)
        return placement_outcome::refused;
    // The highest class is still a time-sharing class: it is the nearest thing, and not realtime
    return p == thread_priority::realtime ? placement_outcome::hint : placement_outcome::applied;
#else
    (void)p;
    return placement_outcome::unsupported;
#endif
}

// Apply every part of a placement that was asked for, and say what happened to each
inline placement_report place(const thread_placement& want)
{
    placement_report report;
    const auto note = [&report](const char* what, placement_outcome o) {
        if (o == placement_outcome::applied)
            return;
        if (!report.detail.empty())
            report.detail += "; ";
        report.detail += what;
        report.detail += ": ";
        report.detail += enum_name(o);
    };
    if (!want.name.empty()) {
        report.name = set_name(want.name);
        note("name", report.name);
    }
    // Priority before cores: macOS refuses a quality-of-service class to a thread that already has an affinity tag
    if (want.set_priority) {
        report.priority = set_priority(want.priority);
        note("priority", report.priority);
    }
    if (!want.cores.empty()) {
        report.cores = pin(want.cores);
        note("cores", report.cores);
    }
    return report;
}

} // namespace this_thread

// A thread that places itself before it runs the function, and joins when it is destroyed.
//
//      placed_thread t({"quote-feed", {3}, thread_priority::high}, run_feed, std::ref(feed));
//      t.report();     // what the operating system did; waits until the thread has placed itself
//
// Moveable, and a class that holds one needs no destructor of its own. Without a placement it is a std::thread
// that joins.
class placed_thread
{
public:
    placed_thread() noexcept = default;

    template <class F, class... Args,
              class = std::enable_if_t<!std::is_same<std::decay_t<F>, placed_thread>::value &&
                                       !std::is_same<std::decay_t<F>, thread_placement>::value>>
    explicit placed_thread(F&& f, Args&&... args) : thread_(std::forward<F>(f), std::forward<Args>(args)...) {}

    template <class F, class... Args>
    placed_thread(thread_placement placement, F&& f, Args&&... args) : shared_(std::make_shared<shared>())
    {
        thread_ = std::thread(
            [state = shared_, placement = std::move(placement)](std::decay_t<F> fn, std::decay_t<Args>... a) {
                placement_report r = this_thread::place(placement);
                {
                    std::lock_guard<std::mutex> lock(state->m);
                    state->report = std::move(r);
                    state->placed = true;
                }
                state->cv.notify_all();
                invoke(std::move(fn), std::move(a)...);
            },
            std::forward<F>(f), std::forward<Args>(args)...);
    }

    placed_thread(placed_thread&&) noexcept = default;
    placed_thread& operator=(placed_thread&& other) noexcept
    {
        if (this != &other) {
            if (thread_.joinable())
                thread_.join();
            thread_ = std::move(other.thread_);
            shared_ = std::move(other.shared_);
        }
        return *this;
    }
    placed_thread(const placed_thread&) = delete;
    placed_thread& operator=(const placed_thread&) = delete;

    ~placed_thread()
    {
        if (thread_.joinable())
            thread_.join();
    }

    // What the operating system did with the placement. Waits until the thread has placed itself, which is
    // before it runs the function. A thread started without a placement reports everything applied.
    placement_report report() const
    {
        if (!shared_)
            return {};
        std::unique_lock<std::mutex> lock(shared_->m);
        shared_->cv.wait(lock, [this] { return shared_->placed; });
        return shared_->report;
    }

    bool joinable() const noexcept { return thread_.joinable(); }
    void join() { thread_.join(); }
    void detach() { thread_.detach(); }
    std::thread::id get_id() const noexcept { return thread_.get_id(); }
    std::thread::native_handle_type native_handle() { return thread_.native_handle(); }
    void swap(placed_thread& other) noexcept
    {
        thread_.swap(other.thread_);
        shared_.swap(other.shared_);
    }
    static unsigned hardware_concurrency() noexcept { return std::thread::hardware_concurrency(); }

private:
    struct shared {
        std::mutex m;
        std::condition_variable cv;
        bool placed = false;
        placement_report report;
    };

    // Member pointers and reference wrappers work as they do for std::thread
    template <class Fn, class... A>
    static void invoke(Fn&& fn, A&&... a)
    {
        std::invoke(std::forward<Fn>(fn), std::forward<A>(a)...);
    }

    std::thread thread_;
    std::shared_ptr<shared> shared_;
};

} // namespace snicholls

#endif /* ts_moveables_thread_placement_hpp */
