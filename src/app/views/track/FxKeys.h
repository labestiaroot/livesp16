// The effects' knob and option keys as a parameter layer (app/UiRouter.h addValues): "<slot>.<effect>.<key>" with
// slot fx1, fx2, send, master (v1 fx::registerEffect's ids), the knobs' SYNC forms "<…>.div" (UID-830: the same
// knob on the sync grid), the options by their knob-set key. Columns are made from the knob sets (fx/Knobs.h:
// grids, SHIFT law FX-064, formatters FX-068); values come from the model's slot while it holds that effect (else the
// slot kind's default), edits go through domain/FxEdits; insert knobs lock through Fx1P1 … Fx2P6 on the current
// pattern. Scope = UiState::trackScope (scene << 4 | track). Message thread only.
#pragma once

#include "base/Limits.h"
#include "domain/ModelSlots.h"
#include "gui/core/ScreenHost.h"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace fx
{
struct EffectDescriptor;
struct EffectParamDef;
struct EffectOptionDef;
} // namespace fx

namespace app::track
{
struct Shared;

class FxKeys final : public gui::ParamSource
{
public:
    explicit FxKeys(Shared& shared);

    const gui::ColumnSpec* spec(std::string_view key) const override;
    float get(std::string_view key, std::uint16_t scope) const override;
    void set(std::string_view key, std::uint16_t scope, float value) override;
    bool lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const override;
    void setLock(std::string_view key, std::uint16_t scope, int step, float value) override;

    // The key slot `slot` (FxSlot order) binds for a descriptor knob "fx.<effect>.<key>" (its .div form while SYNC
    // is on); "" when there is none. Views into this layer's table (stable).
    std::string_view knobKey(int slot, const fx::EffectDescriptor&, std::string_view param, bool sync) const;
    std::string_view optionKey(int slot, std::string_view option) const;
    std::string_view knobKey(const domain::ChainAddress& addr, const fx::EffectDescriptor&, std::string_view param,
                             bool sync) const;
    std::string_view optionKey(const domain::ChainAddress& addr, std::string_view option) const;
    float defaultOf(std::string_view key) const;
    // The knob key of internal index k (FX-060) of `effect` in slot `slot` (its .div form while SYNC); "" = none.
    std::string_view keyOfKnob(int slot, std::string_view effect, int k, bool sync) const;
    // The knob key of internal index k for any chain slot (Track unit 0..5, Rack 0..3, Send A/B 0..3, Master 0..5).
    std::string_view keyOfChainKnob(domain::ChainTarget target, int busIndex, int unitIndex, std::string_view effect,
                                    int k, bool sync) const;
    // The knob's internal index (FX-060) and the effect of a key; −1 / "" when not a knob key.
    int knobOf(std::string_view key) const;
    std::string_view effectOf(std::string_view key) const;
    int slotOf(std::string_view key) const;
    int trackUnitOf(std::string_view key) const;
    void fillSlotPages(domain::ChainTarget target, int unitIndex, const fx::EffectDescriptor& d, bool sync,
                       std::array<std::string_view, base::kKnobs>& p1, std::array<std::string_view, base::kKnobs>& p2,
                       int& pageCount) const;
    void fillSlotPages(domain::ChainTarget target, int busIndex, int unitIndex, const fx::EffectDescriptor& d,
                       bool sync, std::array<std::string_view, base::kKnobs>& p1,
                       std::array<std::string_view, base::kKnobs>& p2, int& pageCount) const;

    struct Entry
    {
        gui::ColumnSpec spec;
        int slot = -1;
        domain::ChainTarget target = domain::ChainTarget::Track;
        int busIndex = 0;
        int unitIndex = 0;
        std::uint8_t bit = 0;
        std::string_view effect;
        const fx::EffectParamDef* def = nullptr;  // a knob
        const fx::EffectOptionDef* opt = nullptr; // an option
        bool div = false;
        float defaultValue = 0;
    };

private:
    const Entry* find(std::string_view key) const;
    Shared& shared_;
    std::map<std::string, Entry, std::less<>> entries_;
};
} // namespace app::track
