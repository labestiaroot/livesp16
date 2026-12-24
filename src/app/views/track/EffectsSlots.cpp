// EffectsPart slot lists, slot view filling, presets, select popup and chain address resolution.
#include "app/views/track/EffectsInternal.h"

#include "engine/fx/FxModel.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/effects/Plugin.h"
#include "gui/widgets/EffectIcon.h"

#include <algorithm>
#include <cmath>

namespace app::track
{
using gui::screens::FxOptionView;
using gui::screens::FxSlotView;

int EffectsPart::kindOfTarget(domain::ChainTarget t) noexcept
{
    switch (t)
    {
    case domain::ChainTarget::Track:
    case domain::ChainTarget::Rack:
        return 0;
    case domain::ChainTarget::Send:
        return 1;
    case domain::ChainTarget::Master:
        return 2;
    }
    return 0;
}

fx::SlotKind EffectsPart::slotKind(int kind) noexcept
{
    return kind == 0 ? fx::SlotKind::Insert : (kind == 1 ? fx::SlotKind::Send : fx::SlotKind::Master);
}

void EffectsPart::buildLists()
{
    static_assert(static_cast<std::uint8_t>(fx::EffectGroup::Stock) ==
                  static_cast<std::uint8_t>(gui::popups::FxGroup::Stock));
    static_assert(static_cast<std::uint8_t>(fx::EffectGroup::Studio) ==
                  static_cast<std::uint8_t>(gui::popups::FxGroup::Studio));
    static_assert(static_cast<std::uint8_t>(fx::EffectGroup::Plugin) ==
                  static_cast<std::uint8_t>(gui::popups::FxGroup::Plugin));

    const auto& reg = fx::EffectRegistry::builtin();
    std::array<std::array<int, 3>, 3> groupCounts{};
    for (int k = 0; k < 3; ++k)
    {
        auto& l = lists[static_cast<std::size_t>(k)];
        auto& c = choices[static_cast<std::size_t>(k)];
        auto& counts = groupCounts[static_cast<std::size_t>(k)];
        l.clear();
        c.clear();
        l.push_back(nullptr); // NONE
        c.push_back({"NONE", "none", false});
        const auto order = fx::referenceOrder(slotKind(k));
        for (const auto* d : fx::listFor(reg, slotKind(k)))
        {
            if (d == nullptr || d->id == "none" || engine::fxbank::effectTypeOf(d->id) == model::EffectType::Off)
                continue; // the model cannot keep an effect without a model type (yet)
            l.push_back(d);
            const bool reference = std::find(order.begin(), order.end(), d->id) != order.end();
            const bool plugin = fx::isPluginEffect(*d);
            const auto grp =
                plugin ? gui::popups::FxGroup::Plugin : static_cast<gui::popups::FxGroup>(fx::effectGroupOf(d->id));
            c.push_back({d->name, gui::iconIdFor(d->id), ! reference, plugin, grp});
            const auto gIdx = static_cast<std::size_t>(grp);
            if (gIdx < counts.size())
                ++counts[gIdx];
        }
    }
    select.insert = choices[0];
    select.send = choices[1];
    select.master = choices[2];
    select.insertGroupCounts = groupCounts[0];
    select.sendGroupCounts = groupCounts[1];
    select.masterGroupCounts = groupCounts[2];
}

const fx::EffectDescriptor* EffectsPart::descriptorOf(const model::EffectSlot& s) const noexcept
{
    const auto id = engine::fxbank::effectIdOf(s.type);
    return id.empty() ? nullptr : fx::EffectRegistry::builtin().find(id);
}

void EffectsPart::fillSlot(FxSlotView& v, int slot, int scene, int track)
{
    v = {};
    const auto& s = domain::fxSlotOf(sh.project(), slot, scene, track);
    v.bypass = s.bypass;
    v.sync = s.sync;
    const auto* d = descriptorOf(s);
    if (d == nullptr)
        return;
    v.effect = d->id;
    v.name = d->name;
    v.icon = gui::iconIdFor(d->id);
    v.visual = d->visual;
    for (int n = 0; n < base::kKnobs; ++n)
        v.columns[static_cast<std::size_t>(n)] = keys.knobKey(slot, *d, d->params[static_cast<std::size_t>(n)], s.sync);
    if (fx::isPluginEffect(*d)) // the plug-in's page on the knobs (MIX on knob 6 unless its EDITOR is open)
        plugins.columns(slot, v.columns[base::kKnobs - 1], v.columns);
    const int count = std::min<int>(static_cast<int>(d->options.size()), base::kKnobs);
    for (int i = 0; i < count; ++i)
    {
        auto& o = v.options[static_cast<std::size_t>(i)];
        o.key = keys.optionKey(slot, d->options[static_cast<std::size_t>(i)]);
        const auto* spec = keys.spec(o.key);
        if (spec == nullptr)
            continue;
        o.cell = i;
        o.control = spec->kind == gui::ColumnSpec::Kind::Bool ? FxOptionView::Control::Toggle
                    : spec->maxValue <= 3                     ? FxOptionView::Control::Segmented
                                                              : FxOptionView::Control::Selector;
    }
    // UID-837: knob 6 (MIX) defaults to 0 and is 0 now.
    if (const auto* mix = keys.spec(v.columns[base::kKnobs - 1]))
    {
        const float now = keys.get(v.columns[base::kKnobs - 1], sh.ctx.state() ? sh.ctx.state()->trackScope() : 0);
        v.mixHint = keys.defaultOf(v.columns[base::kKnobs - 1]) == 0.0f && now == 0.0f && mix != nullptr;
    }
}

void EffectsPart::fillChainSlotView(FxSlotView& v, const domain::ChainAddress& addr, int scene)
{
    v = {};
    const auto& s = domain::chainSlotOf(sh.project(), scene, addr);
    v.bypass = s.bypass;
    v.sync = s.sync;
    const auto* d = descriptorOf(s);
    if (d == nullptr)
        return;
    v.effect = d->id;
    v.name = d->name;
    v.icon = gui::iconIdFor(d->id);
    v.visual = d->visual;
    for (int n = 0; n < base::kKnobs; ++n)
        v.columns[static_cast<std::size_t>(n)] = keys.knobKey(addr, *d, d->params[static_cast<std::size_t>(n)], s.sync);
    if (fx::isPluginEffect(*d))
        plugins.chainColumns(addr, scene, v.columns[base::kKnobs - 1], v.columns);
    const int count = std::min<int>(static_cast<int>(d->options.size()), base::kKnobs);
    for (int i = 0; i < count; ++i)
    {
        auto& o = v.options[static_cast<std::size_t>(i)];
        o.key = keys.optionKey(addr, d->options[static_cast<std::size_t>(i)]);
        const auto* spec = keys.spec(o.key);
        if (spec == nullptr)
            continue;
        o.cell = i;
        o.control = spec->kind == gui::ColumnSpec::Kind::Bool ? FxOptionView::Control::Toggle
                    : spec->maxValue <= 3                     ? FxOptionView::Control::Segmented
                                                              : FxOptionView::Control::Selector;
    }
    if (const auto* mix = keys.spec(v.columns[base::kKnobs - 1]))
    {
        const int tr = addr.target == domain::ChainTarget::Track ? static_cast<int>(addr.busIndex) : 0;
        const std::uint16_t scope = gui::UiState::packTrackScope(scene, tr);
        const float now = keys.get(v.columns[base::kKnobs - 1], scope);
        v.mixHint = keys.defaultOf(v.columns[base::kKnobs - 1]) == 0.0f && now == 0.0f && mix != nullptr;
    }
}

const gui::screens::FxSlotsView* EffectsPart::fillSlots()
{
    const int scene = sh.scene(), track = sh.track();
    std::uint32_t h = 2166136261u;
    for (int s = 0; s < kSlots; ++s)
    {
        fillSlot(slots.slots[static_cast<std::size_t>(s)], s, scene, track);
        const auto& m = domain::fxSlotOf(sh.project(), s, scene, track);
        h = (h ^ (static_cast<std::uint32_t>(m.type) << 1 | (m.sync ? 1u : 0u))) * 16777619u;
        h = (h ^ static_cast<std::uint32_t>(std::lround(m.params[5] * 1000.0))) * 16777619u;
        if (m.type == model::EffectType::Plugin)
            h = (h ^ plugins.changes(s)) * 16777619u;
    }
    const domain::ChainAddress sendBAddr{domain::ChainTarget::Send, 1, 0};
    fillChainSlotView(slots.sendB, sendBAddr, scene);
    const auto& sb = domain::chainSlotOf(sh.project(), scene, sendBAddr);
    h = (h ^ (static_cast<std::uint32_t>(sb.type) << 2 | (sb.bypass ? 2u : 0u) | (sb.sync ? 1u : 0u))) * 16777619u;
    h = (h ^ static_cast<std::uint32_t>(std::lround(sb.params[5] * 1000.0))) * 16777619u;
    if (sb.type == model::EffectType::Plugin)
        h = (h ^ plugins.chainChanges(sendBAddr, scene)) * 16777619u;
    h = (h ^ static_cast<std::uint32_t>(scene << 4 | track)) * 16777619u;
    slots.busPage = busPageIdx;
    slots.changes = h;
    slots.mode = static_cast<gui::screens::FxMode>(sh.project().routing.fxMode);
    return &slots;
}

const gui::screens::FxPresetsView* EffectsPart::fillPresets()
{
    for (int s = 0; s < kSlots; ++s)
    {
        auto& src = presetSources[static_cast<std::size_t>(s)];
        if (src == nullptr)
            src = std::make_unique<FxPresetSource>(
                sh.bus(), sh.ctx.fxPresetsFolder, s,
                [this](int& scene, int& track)
                {
                    scene = sh.scene();
                    track = sh.track();
                },
                plugins.presets(s));
        presetsView.slots[static_cast<std::size_t>(s)] = src.get();
    }
    presetsView.device = plugins.devicePresets();
    return &presetsView;
}

const gui::popups::FxSelectView* EffectsPart::fillSelect()
{
    if (choices[0].empty())
        buildLists();
    const int scene = sh.scene(), track = sh.track();
    for (int s = 0; s < kSlots; ++s)
    {
        const auto& l = lists[static_cast<std::size_t>(kindOf(s))];
        const auto* d = descriptorOf(domain::fxSlotOf(sh.project(), s, scene, track));
        const auto it = std::find(l.begin(), l.end(), d);
        select.current[static_cast<std::size_t>(s)] = it == l.end() ? -1 : static_cast<int>(it - l.begin());
    }
    select.busPage = busPage;
    return &select;
}

bool EffectsPart::choose(const gui::UiCommand& c)
{
    if (choices[0].empty())
        buildLists();
    const int slot = c.a & 3, scene = (c.b >> 4) & (base::kScenes - 1), track = c.b & (base::kTracks - 1);
    const auto& l = lists[static_cast<std::size_t>(kindOf(slot))];
    if (c.c < 0 || c.c >= static_cast<int>(l.size()))
        return false;
    const auto type = l[static_cast<std::size_t>(c.c)] == nullptr
                          ? model::EffectType::Off
                          : engine::fxbank::effectTypeOf(l[static_cast<std::size_t>(c.c)]->id);
    std::string err;
    if (! domain::selectFxType(sh.bus(), slot, scene, track, type, &err))
    {
        if (! err.empty())
        {
            toastError(err);
            return false;
        }
    }
    return true;
}

bool EffectsPart::setType(const gui::UiCommand& c)
{
    const auto& all = fx::EffectRegistry::builtin().all(); // registration order: the catalog's effect indices
    if (c.c < 0 || static_cast<std::size_t>(c.c) >= all.size())
        return false;
    // a = slot (FxSlot), b = packed scene/track (UiState::trackScope), c = the registry index — so any registered
    // descriptor is reachable without the SELECT FX list order (tools/media/capture-media.cpp's `effect` verb).
    const int slot = c.a & 3, scene = (c.b >> 4) & (base::kScenes - 1), track = c.b & (base::kTracks - 1);
    const auto type = engine::fxbank::effectTypeOf(all[static_cast<std::size_t>(c.c)].id);
    std::string err;
    if (! domain::selectFxType(sh.bus(), slot, scene, track, type, &err))
    {
        if (! err.empty())
        {
            toastError(err);
            return false;
        }
    }
    return true;
}

bool EffectsPart::resolveDeviceAddress(int scopeVal, int unitIndex, int scene, int track,
                                       domain::ChainAddress& out) noexcept
{
    if (scopeVal < 0 || scopeVal > 4 || unitIndex < 0)
        return false;
    switch (static_cast<gui::screens::DeviceScope>(scopeVal))
    {
    case gui::screens::DeviceScope::Master:
        if (unitIndex >= base::kMasterChainMax)
            return false;
        out = {domain::ChainTarget::Master, 0, static_cast<std::uint8_t>(unitIndex)};
        return true;
    case gui::screens::DeviceScope::Scene:
        if (unitIndex >= base::kRackChainMax)
            return false;
        out = {domain::ChainTarget::Rack, static_cast<std::uint8_t>(scene & (base::kScenes - 1)),
               static_cast<std::uint8_t>(unitIndex)};
        return true;
    case gui::screens::DeviceScope::Track:
        if (unitIndex >= base::kTrackChainMax)
            return false;
        out = {domain::ChainTarget::Track, static_cast<std::uint8_t>(track & (base::kTracks - 1)),
               static_cast<std::uint8_t>(unitIndex)};
        return true;
    case gui::screens::DeviceScope::SendA:
        if (unitIndex >= base::kSendChainMax)
            return false;
        out = {domain::ChainTarget::Send, 0, static_cast<std::uint8_t>(unitIndex)};
        return true;
    case gui::screens::DeviceScope::SendB:
        if (unitIndex >= base::kSendChainMax)
            return false;
        out = {domain::ChainTarget::Send, 1, static_cast<std::uint8_t>(unitIndex)};
        return true;
    }
    return false;
}
} // namespace app::track
