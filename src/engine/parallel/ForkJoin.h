// Fork-join for the track render (plan §7.3, ADR-TWL-03): the audio thread (core 1, FIFO 80) hands one part of step 9
// to the `dsp` helper thread (base::threads, role Dsp: core 3, FIFO 79; core 2 is reserved for SP-16 RT I/O), renders
// the other part itself, then joins. The engine never creates threads. Without a helper (dsp_threads = 0, or before it
// started) run() does both parts on the calling thread — the result is identical either way (the parts write disjoint
// state; the caller sums after the join in a fixed order).
//
//   hand-off   job, context and mask are written, then `go_` is incremented (release) and the helper woken (futex,
//              base/os/WaitWord: one syscall, never blocks). The helper runs job(ctx, maskB), stores `done_ = go_`
//              (release) and wakes the caller.
//   join       the caller spins a bounded number of loads on `done_` (the helper usually finishes within the caller's
//              own part), then sleeps on the word until it changes. No std::atomic::wait (GCC's spin-yield), no
//              condition variable (plan §7.2).
//
// Threads: run() on the audio thread only (one caller); workerLoop() on the helper only; stop() from the owner, after
// which workerLoop() returns and the owner joins its thread.
#pragma once

#include <atomic>
#include <cstdint>

namespace engine::parallel
{
class ForkJoin
{
public:
    using Job = void (*)(void* ctx, std::uint32_t mask) noexcept;
    static constexpr int kSpinLoads = 4096; // ≈ a few µs on the A9 before the join sleeps

    ForkJoin() = default;
    ForkJoin(const ForkJoin&) = delete;
    ForkJoin& operator= (const ForkJoin&) = delete;

    // ---- the helper thread ----
    void workerLoop() noexcept;
    // ---- the owner (message thread) ----
    void stop() noexcept;                                      // workerLoop() returns; joins are then local
    bool hasWorker() const noexcept { return worker_.load(std::memory_order_acquire); }

    // ---- audio thread ----
    // job(ctx, maskB) on the helper (or here without one), job(ctx, maskA) here; returns when both are done.
    void run(Job job, void* ctx, std::uint32_t maskA, std::uint32_t maskB) noexcept;
    void recordSkippedWorker() noexcept { skipped_.fetch_add(1, std::memory_order_relaxed); }

    // W1: relaxed atomic telemetry — the audio thread counts, any thread reads; never order-bearing state.
    std::uint64_t forks() const noexcept { return forks_.load(std::memory_order_relaxed); }  // blocks handed to the helper
    std::uint64_t sleeps() const noexcept { return sleeps_.load(std::memory_order_relaxed); } // joins that had to sleep
    std::uint64_t skippedWorkers() const noexcept { return skipped_.load(std::memory_order_relaxed); } // idle/single skips

private:
    alignas(64) std::atomic<std::uint32_t> go_ {0};
    alignas(64) std::atomic<std::uint32_t> done_ {0};
    alignas(64) Job job_ = nullptr;
    void* ctx_ = nullptr;
    std::uint32_t mask_ = 0;
    std::atomic<bool> worker_ {false}, stop_ {false};
    // W1: cross-thread telemetry (audio thread writes, the owner reads): relaxed atomics, TSAN-clean.
    std::atomic<std::uint64_t> forks_ {0}, sleeps_ {0}, skipped_ {0};
};
} // namespace engine::parallel
