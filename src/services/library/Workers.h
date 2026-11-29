// The library's worker threads (decode, hashing, listings, file operations) and the message-thread completion queue
// their results come back through (plan §7.1: role `worker`, OTHER nice 10; ported from v1 services/library/Workers
// onto base::threads::spawn).
//
//   message thread ── run(job, done) ──▶ worker: job() ──▶ completion queue ──▶ message thread: pump() → done()
//
// The owner's frame loop calls pump() once per frame; completionEvent() is signalled whenever a completion is queued,
// so a loop that sleeps in a Poller can wake for it. Tests call drain(). Jobs never run on the audio thread. When no
// thread can be started (a resource limit), run() executes the job on the caller and queues `done` as usual.
// No real-time thread touches this class (it locks).
#pragma once

#include "base/os/Event.h"
#include "base/os/Thread.h"
#include "base/threads/ThreadMap.h"

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <vector>

namespace services::library
{
class Workers
{
public:
    static constexpr int kDefaultThreads = 2;

    // `map` gives the worker role's scheduling (its default: normal priority, inherited cores).
    explicit Workers(const base::threads::ThreadMap& map, int threads = kDefaultThreads);
    explicit Workers(int threads = kDefaultThreads) : Workers(base::threads::ThreadMap {}, threads) {}
    ~Workers(); // lets running jobs finish, drops queued jobs and pending completions
    Workers(const Workers&) = delete;
    Workers& operator= (const Workers&) = delete;

    // Message thread: runs `job` on a worker; `done` (optional) is queued for the message thread when it finishes.
    void run(std::function<void()> job, std::function<void()> done = {});
    // Any thread: queue a callback for the message thread.
    void post(std::function<void()> onMessageThread);

    // Message thread: runs every queued completion; returns how many ran.
    std::size_t pump();
    // Message thread (tests, shutdown): pumps until no job is queued or running and no completion is pending.
    void drain();
    bool idle() const;

    int threads() const noexcept { return static_cast<int>(threads_.size()); }
    base::os::Event& completionEvent() noexcept { return completed_; }

private:
    void loop();

    mutable std::mutex mutex_;
    std::condition_variable wake_, quiet_;
    std::deque<std::function<void()>> jobs_;
    std::deque<std::function<void()>> completions_;
    int running_ = 0;
    bool stopping_ = false;
    base::os::Event completed_;
    std::vector<base::os::Thread> threads_;
};
} // namespace services::library
