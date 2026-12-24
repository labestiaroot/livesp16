#include "engine/Engine.h"

#include "fx/FxMode.h"

#include <cmath>

namespace engine
{
namespace
{
bool validFxSlot(int slot) noexcept
{
    return slot >= 0 && slot < fxbank::kFxSlots;
}
float clamp01(float v) noexcept
{
    if (! std::isfinite(v))
        return 0.0f; // NaN / inf -> 0 (FX-057)
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}
} // namespace

void Engine::setFxType(int s, int slot, int type) noexcept
{
    if (! validFxSlot(slot))
        return;
    s &= kScenes - 1;
    const auto updateMirror = [&](int sceneIdx) noexcept
    {
        auto& st = fxScenes_[static_cast<std::size_t>(sceneIdx)].slot[static_cast<std::size_t>(slot)];
        if (st.type != type)
        {
            st.type = static_cast<std::int8_t>(type < 0 ? -1 : type);
            st.optionMask = 0; // the old type's options do not apply to the new one
            for (auto& v : st.params)
                v = 0.0f;
            if (type >= 0)
            {
                if (slot < fxbank::kRackSlotBase)
                {
                    const int track = slot / fxbank::kInsertUnits;
                    const int unit = slot % fxbank::kInsertUnits;
                    for (int k = 0; k < base::kKnobs; ++k)
                        st.params[k] = fx_.storedTrack(sceneIdx, track, unit, type, k);
                }
                else
                {
                    for (int k = 0; k < base::kKnobs; ++k)
                        st.params[k] = fx_.stored(slot, type, k);
                }
            }
        }
    };
    if (slot < fxbank::kRackSlotBase)
    {
        const int track = slot / fxbank::kInsertUnits;
        const int unit = slot % fxbank::kInsertUnits;
        updateMirror(s);
        if (fx_.setTrackType(s, track, unit, type) && type >= 0)
        {
            const auto& st = fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)];
            if (st.bypass != 0)
                fx_.setTrackBypass(s, track, unit, true);
        }
    }
    else if (slot < fxbank::kSendASlotBase)
    {
        const int rack = (slot - fxbank::kRackSlotBase) / fxbank::kRackUnits;
        updateMirror(s);
        if (rack != s)
            updateMirror(rack);
        fx_.setType(slot, type);
    }
    else
    {
        for (int r = 0; r < kScenes; ++r)
            updateMirror(r);
        fx_.setType(slot, type);
    }
}

void Engine::setFxBypass(int s, int slot, bool on) noexcept
{
    if (! validFxSlot(slot))
        return;
    s &= kScenes - 1;
    const std::uint8_t bp = on ? 1 : 0;
    if (slot < fxbank::kRackSlotBase)
    {
        fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)].bypass = bp;
        fx_.setTrackBypass(s, slot / fxbank::kInsertUnits, slot % fxbank::kInsertUnits, on);
    }
    else if (slot < fxbank::kSendASlotBase)
    {
        const int rack = (slot - fxbank::kRackSlotBase) / fxbank::kRackUnits;
        fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)].bypass = bp;
        if (rack != s)
            fxScenes_[static_cast<std::size_t>(rack)].slot[static_cast<std::size_t>(slot)].bypass = bp;
        fx_.setBypass(slot, on);
    }
    else
    {
        for (auto& sc : fxScenes_)
            sc.slot[static_cast<std::size_t>(slot)].bypass = bp;
        fx_.setBypass(slot, on);
    }
}

void Engine::setFxKnob(int s, int slot, int type, int k, float v01) noexcept
{
    if (! validFxSlot(slot) || k < 0 || k >= base::kKnobs)
        return;
    s &= kScenes - 1;
    const float clamped = clamp01(v01);
    const auto updateMirror = [&](int sceneIdx) noexcept
    {
        auto& st = fxScenes_[static_cast<std::size_t>(sceneIdx)].slot[static_cast<std::size_t>(slot)];
        if (st.type == type)
            st.params[k] = clamped;
    };
    if (slot < fxbank::kRackSlotBase)
    {
        updateMirror(s);
        fx_.setTrackKnob(s, slot / fxbank::kInsertUnits, slot % fxbank::kInsertUnits, type, k, v01);
    }
    else if (slot < fxbank::kSendASlotBase)
    {
        const int rack = (slot - fxbank::kRackSlotBase) / fxbank::kRackUnits;
        updateMirror(s);
        if (rack != s)
            updateMirror(rack);
        fx_.setKnob(slot, type, k, v01);
    }
    else
    {
        for (int r = 0; r < kScenes; ++r)
            updateMirror(r);
        fx_.setKnob(slot, type, k, v01);
    }
}

void Engine::setFxOption(int s, int slot, int type, int which, int v) noexcept
{
    if (! validFxSlot(slot) || which < 0 || which >= fxbank::kSlotOptions)
        return;
    s &= kScenes - 1;
    const auto updateMirror = [&](int sceneIdx) noexcept
    {
        auto& st = fxScenes_[static_cast<std::size_t>(sceneIdx)].slot[static_cast<std::size_t>(slot)];
        if (st.type == type)
        {
            st.options[which] = static_cast<std::int16_t>(v);
            st.optionMask = static_cast<std::uint8_t>(st.optionMask | 1u << which);
        }
    };
    if (slot < fxbank::kRackSlotBase)
    {
        updateMirror(s);
        fx_.setTrackOption(s, slot / fxbank::kInsertUnits, slot % fxbank::kInsertUnits, type, which, v);
    }
    else if (slot < fxbank::kSendASlotBase)
    {
        const int rack = (slot - fxbank::kRackSlotBase) / fxbank::kRackUnits;
        updateMirror(s);
        if (rack != s)
            updateMirror(rack);
        fx_.setOption(slot, type, which, v);
    }
    else
    {
        for (int r = 0; r < kScenes; ++r)
            updateMirror(r);
        fx_.setOption(slot, type, which, v);
    }
}

void Engine::setFxSidechain(int s, int slot, model::SidechainSource src) noexcept
{
    if (! validFxSlot(slot))
        return;
    s &= kScenes - 1;
    const auto clamped = src.clamped();
    if (slot < fxbank::kRackSlotBase)
    {
        fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)].sidechain = clamped;
        fx_.setTrackSidechain(s, slot / fxbank::kInsertUnits, slot % fxbank::kInsertUnits, clamped);
    }
    else if (slot < fxbank::kSendASlotBase)
    {
        const int rack = (slot - fxbank::kRackSlotBase) / fxbank::kRackUnits;
        fxScenes_[static_cast<std::size_t>(s)].slot[static_cast<std::size_t>(slot)].sidechain = clamped;
        if (rack != s)
            fxScenes_[static_cast<std::size_t>(rack)].slot[static_cast<std::size_t>(slot)].sidechain = clamped;
        fx_.setSidechain(slot, clamped);
    }
    else
    {
        for (auto& sc : fxScenes_)
            sc.slot[static_cast<std::size_t>(slot)].sidechain = clamped;
        fx_.setSidechain(slot, clamped);
    }
}

void Engine::setFxMode(int s, int mode) noexcept
{
    (void)s;
    const auto m = static_cast<std::uint8_t>(mode);
    for (auto& sc : fxScenes_)
        sc.fxMode = m;
    fx_.setFxMode(::fx::fxModeFromValue(mode));
}

void Engine::setInstrument(int s, int t, sources::InstrumentSource* inst) noexcept
{
    s &= kScenes - 1;
    t &= kTracks - 1;
    auto& slot = instruments_[static_cast<std::size_t>(s)][static_cast<std::size_t>(t)];
    sources::InstrumentSource* old = slot;
    slot = inst;
    sources_.setInstrument(s, t, inst, false); // the old one is being retired: no fade
    if (old != nullptr && old != inst)
        sources_.forget(old);
}

bool Engine::setFxPlugin(int s, int slot, fxbank::FxPlugin* node) noexcept
{
    if (! validFxSlot(slot))
        return false;
    s &= kScenes - 1;
    auto& mirror = fxPlugins_[static_cast<std::size_t>(s)][static_cast<std::size_t>(slot)];
    auto* prev = mirror;
    if (slot < fxbank::kRackSlotBase)
    {
        const int track = slot / fxbank::kInsertUnits;
        const int unit = slot % fxbank::kInsertUnits;
        if (node != nullptr)
        {
            if (fx_.allocateTrackChain(s, track) < 0)
                return false;
        }
        const int phys = fx_.insertSlotForRack(s, track, unit);
        if (node != nullptr && phys < 0)
            return false;
        if (phys >= 0)
            fx_.setPluginPhysical(phys, node);
        mirror = node;
        return true;
    }
    mirror = node;
    if (node != nullptr || fx_.plugin(slot) == prev)
        fx_.setPlugin(slot, node);
    return true;
}

fxbank::FxPlugin* Engine::fxPlugin(int s, int slot) const noexcept
{
    return validFxSlot(slot) ? fxPlugins_[static_cast<std::size_t>(s & (kScenes - 1))][static_cast<std::size_t>(slot)]
                             : nullptr;
}

void Engine::clearFxPlugins() noexcept
{
    for (auto& scene : fxPlugins_)
        scene.fill(nullptr);
    fx_.clearPlugins();
}

::fx::ProcessContext Engine::fxContext() const noexcept
{
    ::fx::ProcessContext pc{};
    pc.sampleRate = config_.sampleRate;
    pc.bpm = ctx_.bpm;
    pc.transportRunning = ctx_.playing;
    pc.ppqStart = ctx_.ppqStart; // a hosted effect's CLAP transport
    // The Ducker feed (FX-1240…1242): the router's rule — unmuted On / Half hits only, the later one in frame order.
    const int focused = router_.focusedRack();
    pc.triggerMask = router_.duckMask(focused);
    pc.triggerOffset.fill(-1);
    for (std::uint32_t m = pc.triggerMask; m != 0; m &= m - 1)
    {
        const int t = __builtin_ctz(m);
        pc.triggerOffset[static_cast<std::size_t>(t)] = static_cast<std::int16_t>(router_.duckFrame(focused, t));
    }
    pc.midiTrackMask = static_cast<std::uint16_t>(router_.midiOutMask(focused) & ~router_.as1Mask(focused));
    return pc;
}

fxbank::RackBlockMasks Engine::fxRackMasks() const noexcept
{
    fxbank::RackBlockMasks out{};
    for (int r = 0; r < kScenes; ++r)
    {
        const auto ri = static_cast<std::size_t>(r);
        const std::uint16_t dm = router_.duckMask(r);
        out.duckMask[ri] = dm;
        out.triggerOffset[ri].fill(-1);
        for (std::uint32_t m = dm; m != 0; m &= m - 1)
        {
            const int t = __builtin_ctz(m);
            out.triggerOffset[ri][static_cast<std::size_t>(t)] = static_cast<std::int16_t>(router_.duckFrame(r, t));
        }
        out.midiTrackMask[ri] = static_cast<std::uint16_t>(router_.midiOutMask(r) & ~router_.as1Mask(r));
    }
    return out;
}

bool Engine::canFastIdleMultiRack(std::uint16_t keepAliveRacks, bool mixerSettling) const noexcept
{
    const int xyRack = xyFx_.targetRack();
    const bool xyRackNeedsProcess =
        xyRack >= 0 && (! xyFx_.sleeping() || xyFx_.running() || xyFx_.engaged() || xyFx_.needsHistoryWrite()) &&
        ! mixer_.rackMuteSettledClosed(xyRack);
    return ! mixerSettling && sleepingRacks_ == 0xFFFFu && voicePool_.activeScenesMask() == 0 &&
           sources_.voicePool() != nullptr && sources_.pluginRacksMask() == 0 && sources_.thruRacksMask() == 0 &&
           ! mixer_.hasAnyBusyRampsOrMutes() && ! fx_.anyAwake() && ! xyFx_.running() && ! xyFx_.engaged() &&
           ! xyRackNeedsProcess && keepAliveRacks == 0 && sidechainGraph_->ghostKeyRacksMask() == 0 &&
           router_.blockEvents().empty() && ! ribbon_.scratchActive();
}
} // namespace engine
