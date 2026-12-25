#include "engine/mod/ModMatrix.h"

#include "engine/fx/FxSlotBank.h"

#include <bit>

namespace engine::mod
{
namespace
{
float clamp01(float v) noexcept
{
    return ! (v >= 0.0f) ? 0.0f : (v > 1.0f ? 1.0f : v);
}

int trackTickSlotOf(params::ParamId id) noexcept
{
    switch (id)
    {
    case params::ParamId::TrackVolume:
        return static_cast<int>(ModTickSlot::Level);
    case params::ParamId::TrackPan:
        return static_cast<int>(ModTickSlot::Pan);
    case params::ParamId::SendAmount:
        return static_cast<int>(ModTickSlot::SendA);
    case params::ParamId::SendAmountB:
        return static_cast<int>(ModTickSlot::SendB);
    case params::ParamId::PlaybackPitch:
        return static_cast<int>(ModTickSlot::Pitch);
    case params::ParamId::EnvAttack:
        return static_cast<int>(ModTickSlot::AmpAttack);
    case params::ParamId::EnvHold:
        return static_cast<int>(ModTickSlot::AmpHold);
    case params::ParamId::EnvDecay:
        return static_cast<int>(ModTickSlot::AmpDecay);
    case params::ParamId::EnvSustain:
        return static_cast<int>(ModTickSlot::AmpSustain);
    case params::ParamId::EnvRelease:
        return static_cast<int>(ModTickSlot::AmpRelease);
    case params::ParamId::EnvVelocity:
        return static_cast<int>(ModTickSlot::AmpVelocity);
    case params::ParamId::PlaybackStart:
        return static_cast<int>(ModTickSlot::SampleStart);
    case params::ParamId::PlaybackLength:
        return static_cast<int>(ModTickSlot::SampleEnd);
    case params::ParamId::SliceNumber:
        return static_cast<int>(ModTickSlot::Slice);
    case params::ParamId::SeqStepProb:
        return static_cast<int>(ModTickSlot::StepProb);
    case params::ParamId::SeqStepMute:
        return static_cast<int>(ModTickSlot::StepMute);
    default:
        return -1;
    }
}

int rackTickSlotOf(params::ParamId id) noexcept
{
    switch (id)
    {
    case params::ParamId::RackVolume:
        return static_cast<int>(RackModTickSlot::Volume);
    case params::ParamId::RackPan:
        return static_cast<int>(RackModTickSlot::Pan);
    case params::ParamId::RackSendA:
        return static_cast<int>(RackModTickSlot::SendA);
    case params::ParamId::RackSendB:
        return static_cast<int>(RackModTickSlot::SendB);
    default:
        return -1;
    }
}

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
    activeTracksMask_ = static_cast<std::uint16_t>(activeTracksMask_ | (1u << track));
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

void ModMatrix::applyFx(int track, Slot& slot, FxKnob knob, fxbank::FxSlotBank& fx, int rack) noexcept
{
    const bool empty = slot.sources == 0;

    // Rack-explicit track FX uses 2D APIs so background racks don't depend on focusedRack().
    if (rack >= 0 && knob.scope == FxKnobScope::Track)
    {
        const int p = fx.insertSlotForRack(rack, track, knob.unit);
        const int type = p >= 0 ? fx.physicalSlot(p).pending() : -1;
        if (empty)
        {
            if (slot.applied && slot.fxType >= 0)
            {
                if (slot.fxRack >= 0)
                    fx.setTrackModulation(slot.fxRack, track, knob.unit, static_cast<int>(slot.fxType), knob.k, 0.0f);
                else if (slot.fxSlot >= 0)
                    fx.setSlotModulation(static_cast<int>(slot.fxSlot), slot.fxType, knob.k, 0.0f);
            }
            slot.applied = false;
            slot.stale = false;
            slot.fxSlot = -1;
            slot.fxRack = -1;
            return;
        }
        if (slot.applied && slot.fxType >= 0 && slot.fxRack != static_cast<std::int8_t>(rack))
        {
            if (slot.fxRack >= 0)
                fx.setTrackModulation(slot.fxRack, track, knob.unit, static_cast<int>(slot.fxType), knob.k, 0.0f);
            else if (slot.fxSlot >= 0)
                fx.setSlotModulation(static_cast<int>(slot.fxSlot), slot.fxType, knob.k, 0.0f);
            slot.applied = false;
        }
        if (p < 0 || type < 0)
        {
            slot.stale = true;
            slot.dirty = true;
            return;
        }
        slot.stale = false;
        const ModValue v = sum(slot);
        const float eff = fx.effectiveTrack(rack, track, knob.unit, knob.k);
        const float amount = v.hasOverride ? v.override01 - eff + v.offset01 : v.offset01;
        fx.setTrackModulation(rack, track, knob.unit, type, knob.k, amount);
        slot.fxType = static_cast<std::int8_t>(type);
        slot.fxSlot = static_cast<std::int16_t>(p);
        slot.fxRack = static_cast<std::int8_t>(rack);
        slot.applied = true;
        slot.dirty = v.hasOverride;
        return;
    }

    // Rack-explicit non-track FX: resolve rack slot directly (Rack scope) or use global send slots.
    int s = -1;
    if (rack >= 0)
    {
        switch (knob.scope)
        {
        case FxKnobScope::Track:
            s = fxbank::insertSlot(track, knob.unit);
            break; // unreachable due to early return above
        case FxKnobScope::Rack:
            s = fxbank::rackSlot(rack, knob.unit);
            break;
        case FxKnobScope::SendA:
            s = fxbank::sendASlot(knob.unit);
            break;
        case FxKnobScope::SendB:
            s = fxbank::sendBSlot(knob.unit);
            break;
        }
    }
    else
    {
        s = logicalFxSlotOf(track, knob, fx);
    }

    const int type = s >= 0 ? fx.slot(s).pending() : -1;
    if (empty)
    {
        if (slot.applied && slot.fxType >= 0)
        {
            if (slot.fxRack >= 0 && knob.scope == FxKnobScope::Track)
                fx.setTrackModulation(slot.fxRack, track, knob.unit, static_cast<int>(slot.fxType), knob.k, 0.0f);
            else
            {
                const int releaseSlot = slot.fxSlot >= 0 ? static_cast<int>(slot.fxSlot) : s;
                if (releaseSlot >= 0)
                    fx.setSlotModulation(releaseSlot, slot.fxType, knob.k, 0.0f);
            }
        }
        slot.applied = false;
        slot.stale = false;
        slot.fxSlot = -1;
        slot.fxRack = -1;
        return;
    }
    if (slot.applied && slot.fxSlot >= 0 && slot.fxSlot != s && slot.fxType >= 0)
    {
        if (slot.fxRack >= 0 && knob.scope == FxKnobScope::Track)
            fx.setTrackModulation(slot.fxRack, track, knob.unit, static_cast<int>(slot.fxType), knob.k, 0.0f);
        else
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
    slot.fxRack = static_cast<std::int8_t>(rack >= 0 ? rack : -1);
    slot.applied = true;
    slot.dirty = v.hasOverride; // an Override follows the effective value (locks at triggers): every block
}

// Per dirty slot: FX knob → FxSlotBank::setSlotModulation, else the sink. A slot whose sources are all gone is
// released once and freed.
void ModMatrix::applyBlock(fxbank::FxSlotBank& fx, ParamStateSink& sink, int rack) noexcept
{
    if (activeTracksMask_ == 0)
        return;
    for (std::uint16_t tm = activeTracksMask_; tm != 0; tm = static_cast<std::uint16_t>(tm & (tm - 1u)))
    {
        const int track = std::countr_zero(tm);
        auto& t = tracks_[static_cast<std::size_t>(track)];
        for (std::uint32_t used = t.used, i = 0; used != 0; used >>= 1, ++i)
        {
            if ((used & 1u) == 0)
                continue;
            auto& slot = t.slot[i];
            const FxKnob knob = fxKnobOf(slot.dest);
            if (knob.unit >= 0 && slot.applied)
            {
                if (rack >= 0 && knob.scope == FxKnobScope::Track)
                {
                    const int p = fx.insertSlotForRack(rack, track, knob.unit);
                    const int pendingType = p >= 0 ? fx.physicalSlot(p).pending() : -1;
                    if (slot.fxRack != static_cast<std::int8_t>(rack) || slot.fxSlot != static_cast<std::int16_t>(p) ||
                        pendingType != slot.fxType)
                        slot.dirty = true;
                }
                else
                {
                    int s = -1;
                    if (rack >= 0)
                    {
                        switch (knob.scope)
                        {
                        case FxKnobScope::Track:
                            s = fxbank::insertSlot(track, knob.unit);
                            break;
                        case FxKnobScope::Rack:
                            s = fxbank::rackSlot(rack, knob.unit);
                            break;
                        case FxKnobScope::SendA:
                            s = fxbank::sendASlot(knob.unit);
                            break;
                        case FxKnobScope::SendB:
                            s = fxbank::sendBSlot(knob.unit);
                            break;
                        }
                    }
                    else
                    {
                        s = logicalFxSlotOf(track, knob, fx);
                    }
                    if (s != slot.fxSlot || (s >= 0 && fx.slot(s).pending() != slot.fxType))
                        slot.dirty = true; // the slot's effect or focused rack changed: move modulation cleanly
                }
            }
            if (! slot.dirty)
                continue;
            slot.dirty = false;
            const bool empty = slot.sources == 0;
            if (knob.unit >= 0)
                applyFx(track, slot, knob, fx, rack);
            else if (empty)
            {
                if (slot.applied)
                {
                    if (rack >= 0)
                        sink.releaseRack(rack, track, slot.dest);
                    else
                        sink.release(track, slot.dest);
                }
            }
            else
            {
                if (rack >= 0)
                    slot.applied = sink.modulateRack(rack, track, slot.dest, sum(slot)) || slot.applied;
                else
                    slot.applied = sink.modulate(track, slot.dest, sum(slot)) || slot.applied;
            }
            if (empty)
            {
                slot.fxRack = -1;
                t.used = static_cast<std::uint16_t>(t.used & ~(1u << i));
            }
        }
        if (t.used == 0)
            activeTracksMask_ = static_cast<std::uint16_t>(activeTracksMask_ & ~(1u << track));
    }
}

void ModMatrix::fillFocusedSnapshot(int rack, int track, const ParamStateSink& sink, const fxbank::FxSlotBank& fx,
                                    int meteredLogicalSlot, FocusedModFeed& out) const noexcept
{
    out = {};
    const int r = rack & (kScenes - 1);
    const int focusedTrack = track & (kTracks - 1);
    out.rack = static_cast<std::uint8_t>(r);
    out.track = static_cast<std::uint8_t>(focusedTrack);
    out.valid = 1;
    out.fxSlot = (meteredLogicalSlot >= 0 && meteredLogicalSlot < fxbank::kFxSlots)
                     ? static_cast<std::uint16_t>(meteredLogicalSlot)
                     : 0xFFFFu;
    if (activeTracksMask_ == 0)
        return;

    for (std::uint16_t tm = activeTracksMask_; tm != 0; tm = static_cast<std::uint16_t>(tm & (tm - 1u)))
    {
        const int t = std::countr_zero(tm);
        const auto& tr = tracks_[static_cast<std::size_t>(t)];
        for (std::uint16_t sm = tr.used; sm != 0; sm = static_cast<std::uint16_t>(sm & (sm - 1u)))
        {
            const int i = std::countr_zero(sm);
            const auto& slot = tr.slot[static_cast<std::size_t>(i)];
            if (slot.sources == 0)
                continue;

            if (t == focusedTrack)
            {
                if (const int idx = trackTickSlotOf(slot.dest);
                    idx >= 0 && idx < static_cast<int>(out.trackVal01.size()))
                {
                    const ModValue mv = sum(slot);
                    float val01 = 0.0f;
                    if (sink.liveValue01(r, focusedTrack, slot.dest, mv, val01))
                    {
                        out.trackMask |= (std::uint32_t{1} << static_cast<unsigned>(idx));
                        out.trackVal01[static_cast<std::size_t>(idx)] = clamp01(val01);
                    }
                }
            }

            if (const int rIdx = rackTickSlotOf(slot.dest); rIdx >= 0 && rIdx < static_cast<int>(out.rackVal01.size()))
            {
                const ModValue mv = sum(slot);
                float val01 = 0.0f;
                if (sink.liveValue01(r, t, slot.dest, mv, val01))
                {
                    out.rackMask = static_cast<std::uint8_t>(out.rackMask | (1u << static_cast<unsigned>(rIdx)));
                    out.rackVal01[static_cast<std::size_t>(rIdx)] = clamp01(val01);
                }
            }

            if (meteredLogicalSlot >= 0 && meteredLogicalSlot < fxbank::kFxSlots && ! slot.stale)
            {
                const FxKnob knob = fxKnobOf(slot.dest);
                if (knob.unit >= 0 && knob.k >= 0 && knob.k < base::kKnobs)
                {
                    int s = -1;
                    switch (knob.scope)
                    {
                    case FxKnobScope::Track:
                        s = fxbank::insertSlot(t, knob.unit);
                        break;
                    case FxKnobScope::Rack:
                        s = fxbank::rackSlot(r, knob.unit);
                        break;
                    case FxKnobScope::SendA:
                        s = fxbank::sendASlot(knob.unit);
                        break;
                    case FxKnobScope::SendB:
                        s = fxbank::sendBSlot(knob.unit);
                        break;
                    }
                    if (s == meteredLogicalSlot)
                    {
                        const float base01 = fx.effective(meteredLogicalSlot, knob.k);
                        const float live01 = clamp01(sum(slot).apply(base01));
                        out.fxMask = static_cast<std::uint8_t>(out.fxMask | (1u << static_cast<unsigned>(knob.k)));
                        out.fxVal01[static_cast<std::size_t>(knob.k)] = live01;
                    }
                }
            }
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
