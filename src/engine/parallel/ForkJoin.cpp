#include "engine/parallel/ForkJoin.h"

#include "base/os/Fpu.h"
#include "base/os/WaitWord.h"

#include <cassert>

namespace engine::parallel
{
namespace
{
// `done` has reached `ticket` (a stop() may have moved the helper's sequence one past it).
bool reached(std::uint32_t done, std::uint32_t ticket) noexcept
{
    return static_cast<std::int32_t>(done - ticket) >= 0;
}
} // namespace

void ForkJoin::workerLoop() noexcept
{
    base::os::enableFlushToZero();
#if ! defined(NDEBUG) || defined(APP_RT_CHECKS)
    assert((! base::os::kHasHardwareFlushToZero || base::os::isFlushToZeroEnabled()) &&
           "ForkJoin worker missing FPSCR.FZ|DN / MXCSR.FTZ|DAZ");
#endif
    std::uint32_t seen = go_.load(std::memory_order_acquire);
    done_.store(seen, std::memory_order_release);
    if (! stop_.load(std::memory_order_acquire))
    {
        worker_.store(true, std::memory_order_release);
        while (! stop_.load(std::memory_order_acquire))
        {
            const std::uint32_t g = go_.load(std::memory_order_acquire);
            // stop() sets stop_ = true (release) before incrementing go_ (acq_rel), so re-checking stop_ after
            // acquiring go_ guarantees a wake from stop() never invokes a null or stale job_.
            if (stop_.load(std::memory_order_acquire))
                break;
            if (g == seen)
            {
                base::os::waitWhileEqual(go_, seen);
                continue;
            }
            seen = g;
            if (job_ != nullptr)
                job_(ctx_, mask_);
            done_.store(seen, std::memory_order_release);
            base::os::wakeOne(done_);
        }
        worker_.store(false, std::memory_order_release);
        base::os::wakeOne(done_);
    }
}

void ForkJoin::stop() noexcept
{
    stop_.store(true, std::memory_order_release);
    go_.fetch_add(1, std::memory_order_acq_rel); // a word change wakes the helper's wait
    base::os::wakeAll(go_);
}

void ForkJoin::run(Job job, void* ctx, std::uint32_t maskA, std::uint32_t maskB) noexcept
{
    if (maskB == 0 || ! hasWorker() || stop_.load(std::memory_order_relaxed))
    {
        skipped_.fetch_add(1, std::memory_order_relaxed); // W1: cross-thread telemetry
        job(ctx, maskA | maskB);
        return;
    }
    job_ = job;
    ctx_ = ctx;
    mask_ = maskB;
    const std::uint32_t ticket = go_.load(std::memory_order_relaxed) + 1;
    go_.store(ticket, std::memory_order_release);
    base::os::wakeOne(go_);
    forks_.fetch_add(1, std::memory_order_relaxed); // W1: cross-thread telemetry
    job(ctx, maskA);
    for (int i = 0; i < kSpinLoads; ++i)
    {
        if (reached(done_.load(std::memory_order_acquire), ticket))
            return;
    }
    sleeps_.fetch_add(1, std::memory_order_relaxed); // W1: cross-thread telemetry
    for (std::uint32_t d = done_.load(std::memory_order_acquire); ! reached(d, ticket);
         d = done_.load(std::memory_order_acquire))
    {
        if (! hasWorker()) // the helper stopped before taking the job (or after completing it): re-check done_
        {
            if (reached(done_.load(std::memory_order_acquire), ticket))
                return;
            job(ctx, maskB);
            return;
        }
        base::os::waitWhileEqual(done_, d, 1'000'000); // 1 ms re-check (a stop racing the hand-off)
    }
}
} // namespace engine::parallel
