#include "engine/mod/ModMatrix.h"

#include "engine/fx/FxSlotBank.h"

namespace engine::mod
{
namespace
{
int logicalFxSlotOf(int track, FxKnob knob, const fxbank::FxSlotBank& fx) noexcept
{
    switch (knob.scope)
    {
    case FxKnobScope::Track:
        return fxbank::insertSlot(track, knob.unit);
    case FxKnobScope::Rack:
        return fxbank::rackSlot(fx.focusedRack(), knob.unit);
    case FxKnobScope::SendA:
        return fxbank::sendASlot(knob.unit);
    case FxKnobScope::SendB:
        return fxbank::sendBSlot(knob.unit);
    }
    return -1;
}
} // namespace

ModMatrix::Slot* ModMatrix::find(int track, params::ParamId dest) noexcept
{
    auto& t = tracks_[static_cast<std::size_t>(track)];
    for (int i = 0; i < kModDestsPerTrack; ++i)
        if (((t.used >> i) & 1u) != 0 && t.slot[static_cast<std::size_t>(i)].dest == dest)
            return &t.slot[static_cast<std::size_t>(i)];
    return nullptr;
}

const ModMatrix::Slot* ModMatrix::find(int track, params::ParamId dest) const noexcept
{
    return const_cast<ModMatrix*>(this)->find(track, dest);
}

bool ModMatrix::set(int track, params::ParamId dest, ModSource src, ModKind kind, float value01) noexcept
{
    const int s = static_cast<int>(src);
    if (! validTrack(track) || dest >= kNoDest || s < 0 || s >= kModSources)
        return false;
    if (! (value01 == value01)) // NaN never reaches a destination
        value01 = 0.0f;
    Slot* slot = find(track, dest);
    if (slot == nullptr)
    {
        auto& t = tracks_[static_cast<std::size_t>(track)];
        for (int i = 0; i < kModDestsPerTrack && slot == nullptr; ++i)
            if (((t.used >> i) & 1u) == 0)
            {
                slot = &t.slot[static_cast<std::size_t>(i)];
                *slot = Slot{};
                slot->dest = dest;
                t.used = static_cast<std::uint16_t>(t.used | (1u << i));
            }
        if (slot == nullptr)
            return false;
    }
    const auto bit = static_cast<std::uint8_t>(1u << s);
    const auto overrides = kind == ModKind::Override ? static_cast<std::uint8_t>(slot->overrides | bit)
                                                     : static_cast<std::uint8_t>(slot->overrides & ~bit);
    if ((slot->sources & bit) == 0 || slot->value[s] != value01 || slot->overrides != overrides)
        slot->dirty = true;
    slot->sources = static_cast<std::uint8_t>(slot->sources | bit);
    slot->overrides = overrides;
    slot->value[s] = value01;
    return true;
}

void ModMatrix::clear(int track, ModSource src) noexcept
{
    const int s = static_cast<int>(src);
    if (! validTrack(track) || s < 0 || s >= kModSources)
        return;
    auto& t = tracks_[static_cast<std::size_t>(track)];
    const auto bit = static_cast<std::uint8_t>(1u << s);
    for (int i = 0; i < kModDestsPerTrack; ++i)
    {
        auto& slot = t.slot[static_cast<std::size_t>(i)];
        if (((t.used >> i) & 1u) != 0 && (slot.sources & bit) != 0)
        {
            slot.sources = static_cast<std::uint8_t>(slot.sources & ~bit);
            slot.overrides = static_cast<std::uint8_t>(slot.overrides & ~bit);
            slot.value[s] = 0.0f;
            slot.dirty = true;
        }
    }
}

void ModMatrix::clear(int track, params::ParamId dest, ModSource src) noexcept
{
    const int s = static_cast<int>(src);
    if (! validTrack(track) || s < 0 || s >= kModSources)
        return;
    if (Slot* slot = find(track, dest); slot != nullptr && (slot->sources & (1u << s)) != 0)
    {
        slot->sources = static_cast<std::uint8_t>(slot->sources & ~(1u << s));
        slot->overrides = static_cast<std::uint8_t>(slot->overrides & ~(1u << s));
        slot->value[s] = 0.0f;
        slot->dirty = true;
    }
}

void ModMatrix::clearAll(ModSource src) noexcept
{
    for (int t = 0; t < kTracks; ++t)
        clear(t, src);
}

void ModMatrix::touch(int track) noexcept
{
    if (! validTrack(track))
        return;
    auto& t = tracks_[static_cast<std::size_t>(track)];
    for (int i = 0; i < kModDestsPerTrack; ++i)
        if (((t.used >> i) & 1u) != 0)
            t.slot[static_cast<std::size_t>(i)].dirty = true;
}

void ModMatrix::touchAll() noexcept
{
    for (int t = 0; t < kTracks; ++t)
        touch(t);
}

ModValue ModMatrix::sum(const Slot& slot) noexcept
{
    ModValue v;
    for (int s = 0; s < kModSources; ++s)
    {
        if (((slot.sources >> s) & 1u) == 0)
            continue;
        if (((slot.overrides >> s) & 1u) != 0)
        {
            v.override01 = slot.value[s]; // the highest source wins
            v.hasOverride = true;
        }
        else
            v.offset01 += slot.value[s];
    }
    return v;
}

void ModMatrix::applyFx(int track, Slot& slot, FxKnob knob, fxbank::FxSlotBank& fx) noexcept
{
    const int s = logicalFxSlotOf(track, knob, fx);
    const int type = s >= 0 ? fx.slot(s).pending() : -1;
    const bool empty = slot.sources == 0;
    if (empty)
    {
        if (slot.applied && slot.fxType >= 0)
        {
            const int releaseSlot = slot.fxSlot >= 0 ? static_cast<int>(slot.fxSlot) : s;
            if (releaseSlot >= 0)
                fx.setSlotModulation(releaseSlot, slot.fxType, knob.k, 0.0f);
        }
        slot.applied = false;
        slot.stale = false;
        slot.fxSlot = -1;
        return;
    }
    if (slot.applied && slot.fxSlot >= 0 && slot.fxSlot != s && slot.fxType >= 0)
    {
        fx.setSlotModulation(static_cast<int>(slot.fxSlot), slot.fxType, knob.k, 0.0f);
        slot.applied = false;
        slot.fxSlot = -1;
    }
    if (s < 0 || type < 0)
    {
        slot.stale = true;
        slot.dirty = true; // re-checked every block until an effect is there (then applied at once)
        return;
    }
    slot.stale = false;
    const ModValue v = sum(slot);
    // Override: the amount moves the effective value to the override (the bank clamps the sum).
    const float amount = v.hasOverride ? v.override01 - fx.effective(s, knob.k) + v.offset01 : v.offset01;
    fx.setSlotModulation(s, type, knob.k, amount);
    slot.fxType = static_cast<std::int8_t>(type);
    slot.fxSlot = static_cast<std::int16_t>(s);
    slot.applied = true;
    slot.dirty = v.hasOverride; // an Override follows the effective value (locks at triggers): every block
}

// Per dirty slot: FX knob → FxSlotBank::setSlotModulation, else the sink. A slot whose sources are all gone is
// released once and freed.
void ModMatrix::applyBlock(fxbank::FxSlotBank& fx, ParamStateSink& sink) noexcept
{
    for (int track = 0; track < kTracks; ++track)
    {
        auto& t = tracks_[static_cast<std::size_t>(track)];
        for (std::uint32_t used = t.used, i = 0; used != 0; used >>= 1, ++i)
        {
            if ((used & 1u) == 0)
                continue;
            auto& slot = t.slot[i];
            const FxKnob knob = fxKnobOf(slot.dest);
            if (knob.unit >= 0 && slot.applied)
            {
                const int s = logicalFxSlotOf(track, knob, fx);
                if (s != slot.fxSlot || (s >= 0 && fx.slot(s).pending() != slot.fxType))
                    slot.dirty = true; // the slot's effect or focused rack changed: move modulation cleanly
            }
            if (! slot.dirty)
                continue;
            slot.dirty = false;
            const bool empty = slot.sources == 0;
            if (knob.unit >= 0)
                applyFx(track, slot, knob, fx);
            else if (empty)
            {
                if (slot.applied)
                    sink.release(track, slot.dest);
            }
            else
                slot.applied = sink.modulate(track, slot.dest, sum(slot)) || slot.applied;
            if (empty)
                t.used = static_cast<std::uint16_t>(t.used & ~(1u << i));
        }
    }
}

ModValue ModMatrix::value(int track, params::ParamId dest) const noexcept
{
    if (! validTrack(track))
        return {};
    const Slot* slot = find(track, dest);
    return slot != nullptr ? sum(*slot) : ModValue{};
}

float ModMatrix::contribution(int track, params::ParamId dest, ModSource src) const noexcept
{
    const int s = static_cast<int>(src);
    if (! validTrack(track) || s < 0 || s >= kModSources)
        return 0.0f;
    const Slot* slot = find(track, dest);
    return slot != nullptr && ((slot->sources >> s) & 1u) != 0 ? slot->value[s] : 0.0f;
}

bool ModMatrix::modulated(int track, params::ParamId dest) const noexcept
{
    if (! validTrack(track))
        return false;
    const Slot* slot = find(track, dest);
    return slot != nullptr && slot->sources != 0;
}

int ModMatrix::activeDestinations(int track) const noexcept
{
    if (! validTrack(track))
        return 0;
    const auto& t = tracks_[static_cast<std::size_t>(track)];
    int n = 0;
    for (int i = 0; i < kModDestsPerTrack; ++i)
        if (((t.used >> i) & 1u) != 0 && t.slot[static_cast<std::size_t>(i)].sources != 0)
            ++n;
    return n;
}

bool ModMatrix::stale(int track, params::ParamId dest) const noexcept
{
    if (! validTrack(track))
        return false;
    const Slot* slot = find(track, dest);
    return slot != nullptr && slot->stale;
}
} // namespace engine::mod
