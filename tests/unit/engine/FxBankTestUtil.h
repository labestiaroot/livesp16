// Helpers of the FX slot bank tests: the bank built from the built-in registry with the test effects (GainTest, None;
// flag "fx.test"), and v1's string-addressed changes ("fx1.gainTest.gain", "send.type", "fx.mode") turned into the
// bank's typed controls the way the engine's translator does it (type index + 1 for `.type`, the internal index k for
// a knob, the descriptor position for an option).
#pragma once

#include "engine/fx/FxModel.h"
#include "engine/fx/FxSlotBank.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/Knobs.h"

#include <cmath>
#include <string>
#include <string_view>

namespace banktest
{
using engine::fxbank::FxSlotBank;

inline constexpr std::string_view kTestFlags[] = {fx::kTestEffectFlag};

inline void build(FxSlotBank& bank, double fs = 44100.0)
{
    bank.build(fx::EffectRegistry::builtin(), kTestFlags);
    bank.prepare(fs, base::kBlockFrames);
}

inline fx::ProcessContext context(double fs = 44100.0, double bpm = 120.0, bool playing = false,
                                  std::uint16_t midiTrackMask = 0)
{
    fx::ProcessContext c{fs, bpm, playing, 0u, {}, midiTrackMask};
    c.triggerOffset.fill(-1);
    return c;
}

// The slot of a v1 prefix (fx1/fx2 of `track`, send, master), −1 if none.
inline int slotOf(std::string_view prefix, int track) noexcept
{
    if (prefix == "fx1")
        return engine::fxbank::insertSlot(track, 0);
    if (prefix == "fx2")
        return engine::fxbank::insertSlot(track, 1);
    if (prefix == "send")
        return engine::fxbank::kSendSlot;
    if (prefix == "master")
        return engine::fxbank::kMasterSlot;
    return -1;
}

// v1's onParamChange(<id>, value) for `track` (inserts; ignored for the bus slots). False: the id routes nowhere.
inline bool post(FxSlotBank& bank, std::string_view id, float v, int track = 0)
{
    const auto round = [](float x) { return static_cast<int>(std::lround(x)); };
    if (id == "fx.mode")
    {
        bank.setFxMode(fx::fxModeFromValue(round(v)));
        return true;
    }
    const auto a = id.find('.');
    if (a == std::string_view::npos)
        return false;
    const int s = slotOf(id.substr(0, a), track);
    if (s < 0)
        return false;
    const std::string_view rest = id.substr(a + 1);
    if (rest == "type")
    {
        bank.setType(s, round(v) - 1);
        return true;
    }
    if (rest == "bypass")
    {
        bank.setBypass(s, v >= 0.5f);
        return true;
    }
    const auto b = rest.find('.');
    if (b == std::string_view::npos)
        return false;
    const std::string_view effect = rest.substr(0, b), key = rest.substr(b + 1);
    const auto kind = FxSlotBank::kindOf(s);
    const auto types = bank.types(kind);
    const int type = fx::typeIndexOf(types, effect);
    if (type < 0)
        return false;
    const std::uint8_t bit = kind == fx::SlotKind::Insert ? fx::kSlotInsert
                                                          : (kind == fx::SlotKind::Send ? fx::kSlotSend : fx::kSlotMaster);
    const auto* set = fx::effectParams(effect, bit);
    if (set == nullptr)
        return false;
    for (const auto& d : set->params)
        if (d.key == key)
        {
            bank.setKnob(s, type, d.k, v);
            return true;
        }
    const int i = engine::fxbank::optionIndexOf(*types[static_cast<std::size_t>(type)], effect, key);
    if (i < 0)
        return false;
    bank.setOption(s, type, i, round(v));
    return true;
}
} // namespace banktest
