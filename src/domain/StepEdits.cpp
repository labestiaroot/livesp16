#include "domain/StepEdits.h"

#include "domain/ModelSlots.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "model/Project.h"

#include <algorithm>
#include <array>
#include <bit>
#include <vector>

namespace domain
{
namespace
{
constexpr int kBarSteps = base::kStepsPerPattern / 4; // the 16 step keys show a quarter of the longest pattern

const model::Pattern& patternOf(const model::Project& p, TrackPattern at) noexcept
{
    return p.scenes[static_cast<std::size_t>(at.scene & (base::kScenes - 1))]
        .patterns[static_cast<std::size_t>(at.pattern & (base::kPatterns - 1))];
}

bool inRange(int step, StepRange r) noexcept
{
    return step >= r.first && step < r.first + r.count;
}

void commit(edit::CommandBus& bus, TrackPattern at, model::Pattern next, std::string_view label, edit::Coalesce c)
{
    bus.execute(edit::makeSetValue(label, patternValue(at.scene, at.pattern), std::move(next), c));
}
} // namespace

StepRange shiftRange(int length, int bar) noexcept
{
    const int len = std::clamp(length, 1, base::kStepsPerPattern);
    if (bar < 0)
        return {0, len};
    const int first = std::min(bar, 3) * kBarSteps;
    return first >= len ? StepRange {first, 0} : StepRange {first, std::min(len - first, kBarSteps)};
}

std::uint64_t barSteps(int bar, std::uint32_t mask) noexcept
{
    const int b = std::clamp(bar, 0, 3);
    return static_cast<std::uint64_t>(mask & 0xFFFFu) << (b * kBarSteps);
}

int countTriggers(const model::Pattern& p, int track, std::uint64_t steps) noexcept
{
    const auto& cells = p.cells[static_cast<std::size_t>(track & (base::kTracks - 1))];
    int n = 0;
    for (std::uint64_t m = steps; m != 0; m &= m - 1)
        n += cells[static_cast<std::size_t>(std::countr_zero(m))].empty() ? 0 : 1;
    return n;
}

void rotateTrack(model::Pattern& p, int track, StepRange r, int detents) noexcept
{
    if (r.count < 2)
        return;
    const int d = ((detents % r.count) + r.count) % r.count;
    if (d == 0)
        return;
    const auto t = static_cast<std::size_t>(track & (base::kTracks - 1));
    auto& cells = p.cells[t];
    std::array<model::StepCell, base::kStepsPerPattern> column {};
    for (int i = 0; i < r.count; ++i)
        column[static_cast<std::size_t>(i)] = cells[static_cast<std::size_t>(r.first + i)];
    for (int i = 0; i < r.count; ++i)
        cells[static_cast<std::size_t>(r.first + (i + d) % r.count)] = column[static_cast<std::size_t>(i)];
    // The locks travel with their cells: re-key the track's locks inside the range, then restore the order.
    bool moved = false;
    for (auto& l : p.locks)
        if (l.track == t && inRange(l.step, r))
        {
            l.step = static_cast<std::uint8_t>(r.first + (l.step - r.first + d) % r.count);
            moved = true;
        }
    if (moved)
        std::sort(p.locks.begin(), p.locks.end(), model::StepLock::before);
}

int clearSteps(model::Pattern& p, int track, std::uint64_t steps)
{
    const auto t = static_cast<std::size_t>(track & (base::kTracks - 1));
    int n = 0;
    for (std::uint64_t m = steps; m != 0; m &= m - 1)
    {
        auto& c = p.cells[t][static_cast<std::size_t>(std::countr_zero(m))];
        n += c.empty() ? 0 : 1;
        c = model::StepCell {};
    }
    std::erase_if(p.locks, [&](const model::StepLock& l) { return l.track == t && (steps >> l.step & 1u) != 0; });
    return n;
}

int zeroOffsets(model::Pattern& p, int track, std::uint64_t steps)
{
    const auto t = static_cast<std::size_t>(track & (base::kTracks - 1));
    int n = 0;
    for (std::uint64_t m = steps; m != 0; m &= m - 1)
    {
        const int s = std::countr_zero(m);
        auto& c = p.cells[t][static_cast<std::size_t>(s)];
        const bool locked = p.clearLock(s, static_cast<int>(t), model::LockSlot::Offset);
        if (c.offset != 0 || locked)
            ++n;
        c.offset = 0;
    }
    return n;
}

bool shiftSteps(edit::CommandBus& bus, TrackPattern at, int bar, int detents)
{
    const auto& now = patternOf(bus.project(), at);
    const auto r = shiftRange(now.length, bar);
    if (r.count < 2 || detents % r.count == 0)
        return false;
    model::Pattern next = now;
    rotateTrack(next, at.track, r, detents);
    if (next == now) // an empty range of cells and locks: nothing to undo
        return false;
    commit(bus, at, std::move(next), "SHIFT", edit::Coalesce::Yes);
    return true;
}

int clearTriggers(edit::CommandBus& bus, TrackPattern at, std::uint64_t steps)
{
    const auto& now = patternOf(bus.project(), at);
    model::Pattern next = now;
    const int n = clearSteps(next, at.track, steps);
    if (next == now)
        return 0;
    commit(bus, at, std::move(next), "CLEAR TRIGGERS", edit::Coalesce::No);
    return n;
}

int quantizeOffsets(edit::CommandBus& bus, TrackPattern at, std::uint64_t steps)
{
    const auto& now = patternOf(bus.project(), at);
    model::Pattern next = now;
    const int n = zeroOffsets(next, at.track, steps);
    if (n == 0)
        return 0;
    commit(bus, at, std::move(next), "QUANTIZE", edit::Coalesce::No);
    return n;
}

int clearLocks(edit::CommandBus& bus, TrackPattern at, int slot, int step)
{
    const auto& now = patternOf(bus.project(), at);
    model::Pattern next = now;
    const auto t = static_cast<unsigned>(at.track & (base::kTracks - 1));
    const auto n = std::erase_if(next.locks, [&](const model::StepLock& l) {
        return l.track == t && static_cast<int>(l.slot) == slot && (step < 0 || l.step == step);
    });
    if (n == 0)
        return 0;
    commit(bus, at, std::move(next), "CLEAR MOTION", edit::Coalesce::No);
    return static_cast<int>(n);
}

int clearAllLocks(edit::CommandBus& bus, TrackPattern at)
{
    const auto& now = patternOf(bus.project(), at);
    model::Pattern next = now;
    const auto t = static_cast<unsigned>(at.track & (base::kTracks - 1));
    const auto n = std::erase_if(next.locks, [&](const model::StepLock& l) { return l.track == t; });
    if (n == 0)
        return 0;
    commit(bus, at, std::move(next), "CLEAR MOTION", edit::Coalesce::No);
    return static_cast<int>(n);
}

std::uint64_t lockedSlots(const model::Pattern& p, int track, std::uint64_t* steps) noexcept
{
    const auto t = static_cast<unsigned>(track & (base::kTracks - 1));
    std::uint64_t slots = 0, at = 0;
    for (const auto& l : p.locks)
        if (l.track == t && l.step < p.length)
        {
            slots |= std::uint64_t {1} << static_cast<int>(l.slot);
            at |= std::uint64_t {1} << l.step;
        }
    if (steps != nullptr)
        *steps = at;
    return slots;
}

bool toggleStep(edit::CommandBus& bus, TrackPattern at, int step, model::Trig entry)
{
    if (step < 0 || step >= base::kStepsPerPattern)
        return false;
    const auto& now = patternOf(bus.project(), at);
    model::Pattern next = now;
    const auto t = static_cast<std::size_t>(at.track & (base::kTracks - 1));
    auto& c = next.cells[t][static_cast<std::size_t>(step)];
    const bool set = c.empty();
    if (set)
    {
        c = model::StepCell {};
        c.trig = entry == model::Trig::Off ? model::Trig::Full : entry;
    }
    else
        clearSteps(next, at.track, std::uint64_t {1} << step);
    commit(bus, at, std::move(next), "STEP", edit::Coalesce::No);
    return set;
}
} // namespace domain
