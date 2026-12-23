// Message thread only (allocates): the `rt-ok` lines are the builder's own storage.
#include "engine/seq/PatternData.h"

#include "model/Pattern.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace engine::seq
{
namespace
{
// The owner: PatternData first (what the slot points at), then the storage its LockSets point into.
struct PatternObject final : PatternData
{
    std::vector<notes::LockSet> sets; // rt-ok: message-thread builder storage
    std::vector<float> values;        // rt-ok: message-thread builder storage
    std::vector<std::uint8_t> change; // rt-ok: message-thread builder storage
};

constexpr int slot(model::LockSlot s) noexcept
{
    return static_cast<int>(s);
}
} // namespace

std::uint16_t trackMask(std::span<const bool, base::kTracks> flags) noexcept
{
    std::uint16_t m = 0;
    for (int t = 0; t < base::kTracks; ++t)
        if (flags[static_cast<std::size_t>(t)])
            m = static_cast<std::uint16_t>(m | (1u << t));
    return m;
}

const PatternData* buildPattern(const model::Pattern& in)
{
    auto* p = new PatternObject; // rt-ok: message-thread builder (the swap's object)
    PatternData& d = *p;
    d.length = static_cast<std::uint8_t>(std::clamp(in.length, 1, base::kStepsPerPattern));
    d.trackMutes = trackMask(in.trackMutes);
    d.trackSolos = trackMask(in.trackSolos);
    d.ownGridMask = 0;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        d.grids[ti] = model::trackloop::makeGrid(in.trackLoops, t, d.length);
        if (d.grids[ti].isOwn)
            d.ownGridMask = static_cast<std::uint16_t>(d.ownGridMask | (1u << t));

        const std::uint8_t baseProb = std::min<std::uint8_t>(in.stepExtras.trackProb[ti], 100);
        const model::StepCondition baseCond = static_cast<int>(in.stepExtras.trackCond[ti]) < model::kStepConditionCount
                                                  ? in.stepExtras.trackCond[ti]
                                                  : model::StepCondition::Always;
        for (int s = 0; s < base::kStepsPerPattern; ++s)
        {
            d.stepProb[static_cast<std::size_t>(s)][ti] = baseProb;
            d.stepCond[static_cast<std::size_t>(s)][ti] = baseCond;
        }
    }
    for (const auto& ov : in.stepExtras.overrides)
    {
        if (ov.step >= base::kStepsPerPattern || ov.track >= base::kTracks)
            continue;
        d.stepProb[ov.step][ov.track] = std::min<std::uint8_t>(ov.prob, 100);
        d.stepCond[ov.step][ov.track] =
            static_cast<int>(ov.cond) < model::kStepConditionCount ? ov.cond : model::StepCondition::Always;
    }

    // One LockSet per locked (step, track): the model keeps its locks sorted by (step, track, slot).
    std::array<std::array<std::uint16_t, base::kTracks>, base::kStepsPerPattern> index{};
    for (auto& row : index)
        row.fill(kNoLockIndex);
    std::size_t sets = 0;
    for (std::size_t i = 0; i < in.locks.size(); ++i)
    {
        const auto& l = in.locks[i];
        if (l.step >= base::kStepsPerPattern || l.track >= base::kTracks || static_cast<int>(l.slot) >= kLockSlots)
            continue;
        if (index[l.step][l.track] == kNoLockIndex)
            index[l.step][l.track] = static_cast<std::uint16_t>(sets++);
    }
    p->sets.resize(sets);                      // rt-ok: message-thread builder
    p->values.assign(sets * kLockSlots, 0.0f); // rt-ok: message-thread builder
    p->change.assign(sets * kLockSlots, 0);    // rt-ok: message-thread builder
    for (std::size_t i = 0; i < sets; ++i)
        p->sets[i] = notes::LockSet{0, p->values.data() + i * kLockSlots, p->change.data() + i * kLockSlots};
    for (const auto& l : in.locks)
    {
        if (l.step >= base::kStepsPerPattern || l.track >= base::kTracks || static_cast<int>(l.slot) >= kLockSlots)
            continue;
        const auto k = index[l.step][l.track];
        const int s = slot(l.slot);
        auto& set = p->sets[k];
        set.mask |= std::uint64_t{1} << s;
        p->values[k * kLockSlots + static_cast<std::size_t>(s)] = static_cast<float>(l.value);
        p->change[k * kLockSlots + static_cast<std::size_t>(s)] = static_cast<std::uint8_t>(l.change);
    }
    d.locks = std::span<const notes::LockSet>(p->sets.data(), p->sets.size());

    for (int s = 0; s < base::kStepsPerPattern; ++s)
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto& m = in.cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(s)];
            StepCell& c = d.cells[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
            c.lockIndex = index[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
            const notes::LockSet* lk = d.lockOf(c);
            float v = 0.0f;
            if (lk != nullptr && lk->get(slot(model::LockSlot::Offset), v))
            {
                c.offset24 = static_cast<std::int8_t>(std::clamp(static_cast<int>(std::lround(v)), -24, 24));
                c.flags |= StepCell::kOwnOffset;
            }
            else if (m.offset != 0)
            {
                c.offset24 = static_cast<std::int8_t>(std::clamp<int>(m.offset, -24, 24));
                c.flags |= StepCell::kOwnOffset;
            }
            if (lk != nullptr && lk->get(slot(model::LockSlot::RetriggerCount), v))
                c.retrigCount = static_cast<std::uint8_t>(
                    std::clamp(static_cast<int>(std::lround(v)), 1, 16)); // lint-ok: RETRIGGER CNT 1–16
            else if (m.retrig != 0)
                c.retrigCount = m.retrig;
            if (lk != nullptr && lk->get(slot(model::LockSlot::RetriggerSpeed), v))
                c.retrigSpeed = static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 5) + 1);
            if (m.empty())
                continue;
            c.velocity = static_cast<std::uint8_t>(std::clamp<int>(m.velocity, 1, 127));
            c.kind = m.trig == model::Trig::Half    ? notes::NoteKind::Half
                     : m.trig == model::Trig::Param ? notes::NoteKind::LockOnly
                                                    : notes::NoteKind::On;
            d.triggerMask[static_cast<std::size_t>(t)] |= std::uint64_t{1} << s;
        }
    return p;
}

void destroyPattern(const void* object) noexcept
{
    delete static_cast<const PatternObject*>(static_cast<const PatternData*>(object)); // rt-ok: message thread (retire)
}
} // namespace engine::seq
