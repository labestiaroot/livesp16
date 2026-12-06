#include "engine/seq/Retrigger.h"

namespace engine::seq
{
std::int64_t RetriggerScheduler::onStep(const notes::NoteEvent& step, RetrigSpec spec, double stepSamples,
                                        std::int64_t gateFrames) noexcept
{
    const int t = step.track & kTrackMask;
    cancel(t); // the next own step cancels the previous step's repeats
    const int count = spec.count > kMaxRetrigCount ? kMaxRetrigCount : spec.count;
    if (count < 2 || (step.kind != notes::NoteKind::On && step.kind != notes::NoteKind::Half))
        return -1;
    const double divisor = retrigDivisor(spec.speedIndex);
    double len = stepSamples;
    if (! (len >= divisor))
        len = divisor; // at most one repeat per frame (only reachable far beyond 300 BPM)

    Pending& p = pending_[static_cast<std::size_t>(t)];
    p.origin = blockStart_ + (step.frame > kBlockFrames - 1 ? kBlockFrames - 1 : step.frame);
    p.step = len;
    p.divisor = divisor;
    p.next = 1;
    p.count = static_cast<std::uint8_t>(count);
    p.rack = static_cast<std::uint8_t>(step.rack & (base::kRacks - 1));
    p.velocity = step.velocity;
    p.semitones = step.semitones;
    p.key = step.key;
    p.kind = step.kind;
    p.gate = gateFrames > 0 ? gateFrames : 0;
    p.nextAt = p.origin + offsetOf(p, 1);

    // The step's locks, copied (its LockSet lives in a pattern object that may be retired before the last repeat).
    p.hasLocks = false;
    if (step.locks != nullptr && step.locks->values != nullptr && step.locks->mask != 0)
    {
        Locks& l = locks_[static_cast<std::size_t>(t)];
        const std::uint64_t mask = kRetrigLockSlots >= 64 ? step.locks->mask
                                                          : step.locks->mask & ((std::uint64_t {1} << kRetrigLockSlots) - 1);
        for (std::uint64_t m = mask; m != 0; m &= m - 1)
        {
            const int s = __builtin_ctzll(m);
            l.values[static_cast<std::size_t>(s)] = step.locks->values[s];
            l.change[static_cast<std::size_t>(s)] = step.locks->change != nullptr ? step.locks->change[s] : 0;
        }
        l.set = notes::LockSet {mask, l.values.data(), l.change.data()};
        p.hasLocks = true;
    }
    active_ = static_cast<std::uint16_t>(active_ | (1u << t));
    return p.nextAt;
}
} // namespace engine::seq
