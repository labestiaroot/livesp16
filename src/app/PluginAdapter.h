// Adapter bridging services::plugin::PluginCoordinator (CLAP + LV2 + Tier S) + core::CommandBus
// into the UI / application layer. Message thread only.
// Note: When ui/screens/plugin/PluginSlots.h lands (dev-ui), PluginUiAdapter derives from
// ui::plugin::PluginAccess and binds ui::plugin::environment().access in Document.cpp.
#pragma once

#include "core/commands/CommandBusAccess.h"
#include "core/commands/SetParam.h"
#include "core/commands/fx/FxCommands.h"
#include "core/commands/track/TrackCommands.h"
#include "core/model/Project.h"
#include "services/plugin/ClapHost.h"
#include "services/plugin/Lv2HostAdapter.h"
#include "services/plugin/PluginCoordinator.h"
#include "services/plugin/UserPresets.h"
#include "ui/screens/effects/ModelFxSlots.h"
#include "ui/screens/plugin/PluginSlots.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace app
{
class PluginUiAdapter final : public ui::plugin::PluginAccess
{
public:
    PluginUiAdapter(core::CommandBus& bus, services::plugin::PluginCoordinator& host)
        : bus_(bus), host_(host),
          library_(juce::File(host.pluginsDir()).getSiblingFile("Presets").getChildFile("Plugins"))
    {
    }

    std::vector<ui::plugin::PluginEntry> catalogue() const override
    {
        std::vector<ui::plugin::PluginEntry> out;
        const auto& src = host_.catalogue();
        out.reserve(src.size());
        for (const auto& e : src)
            out.push_back({e.id, e.name, e.vendor, e.path, e.backend, e.cpuTier, e.allowInRack64, e.hasCustomScreen,
                           e.trackCompatible, e.effectCompatible, e.midiFxCapable, e.hasSidechain});
        return out;
    }

    void rescan() override { host_.rescan(); }

    bool hasLoaded(int scene, int track) const noexcept override
    {
        return host_.mountedNode(scene - 1, track - 1) != nullptr;
    }

    std::string loadedName(int scene, int track) const noexcept override
    {
        return host_.loadedName(scene - 1, track - 1);
    }

    std::string loadedVendor(int scene, int track) const noexcept override
    {
        return host_.loadedVendor(scene - 1, track - 1);
    }

    std::string loadedId(int scene, int track) const noexcept override { return host_.loadedId(scene - 1, track - 1); }

    std::string loadedPath(int scene, int track) const noexcept override
    {
        return host_.loadedPath(scene - 1, track - 1);
    }

    std::string loadedBackend(int scene, int track) const noexcept override
    {
        return host_.loadedBackend(scene - 1, track - 1);
    }

    std::string loadedCpuTier(int scene, int track) const noexcept override
    {
        const auto& tier = host_.mountedSpec(scene - 1, track - 1).cpuTier;
        return tier.empty() ? std::string("S") : tier;
    }

    bool selectPlugin(int scene, int track, std::string_view path, std::string_view pluginId) override
    {
        const int s0 = (scene - 1) & 15;
        const int t0 = (track - 1) & 15;
        core::model::PluginTrack spec{};
        spec.path = std::string(path);
        spec.pluginId = std::string(pluginId);
        for (const auto& e : host_.catalogue())
        {
            if ((pluginId.empty() || e.id == pluginId) && (path.empty() || e.path == path))
            {
                spec.name = e.name;
                spec.backend = e.backend;
                spec.cpuTier = e.cpuTier;
                spec.allowInRack64 = e.allowInRack64;
                if (e.backend == "lv2" || e.backend == "tier_s")
                    spec.uri = e.id;
                if (spec.path.empty())
                    spec.path = e.path;
                if (spec.pluginId.empty())
                    spec.pluginId = e.id;
                break;
            }
        }
        if (host_.validateBudget(spec, false, true) != engine::DspBudgetError::Ok)
            return false;
        if (core::commands::hasProject(bus_))
            bus_.execute(core::commands::track::setPlugin(s0, t0, spec));
        else
            host_.mount(s0, t0, spec);
        return host_.mountedNode(s0, t0) != nullptr;
    }

    bool selectMidiFx(int scene, int track, int unit, std::string_view uri) override
    {
        const int s0 = (scene - 1) & 15;
        const int t0 = (track - 1) & 15;
        if (unit < 0 || unit >= engine::kMidiFxSlots)
            return false;
        if (core::commands::hasProject(bus_))
        {
            auto spec = core::commands::project(bus_)
                            .scenes[static_cast<std::size_t>(s0)]
                            .tracks[static_cast<std::size_t>(t0)]
                            .plugin;
            spec.midiFxIds[static_cast<std::size_t>(unit)] = std::string(uri);
            bus_.execute(core::commands::track::setPlugin(s0, t0, std::move(spec)));
            return true;
        }
        return host_.mountMidiFx(s0, t0, unit, uri);
    }

    std::string midiFxId(int scene, int track, int unit) const noexcept override
    {
        const int s0 = (scene - 1) & 15;
        const int t0 = (track - 1) & 15;
        if (unit < 0 || unit >= engine::kMidiFxSlots)
            return {};
        if (core::commands::hasProject(bus_))
            return core::commands::project(bus_)
                .scenes[static_cast<std::size_t>(s0)]
                .tracks[static_cast<std::size_t>(t0)]
                .plugin.midiFxIds[static_cast<std::size_t>(unit)];
        return host_.mountedSpec(s0, t0).midiFxIds[static_cast<std::size_t>(unit)];
    }

    void setSidechainSource(int scene, int track, int sourceTrack) override
    {
        const int s0 = (scene - 1) & 15;
        const int t0 = (track - 1) & 15;
        if (core::commands::hasProject(bus_))
        {
            auto spec = core::commands::project(bus_)
                            .scenes[static_cast<std::size_t>(s0)]
                            .tracks[static_cast<std::size_t>(t0)]
                            .plugin;
            spec.sidechainSourceTrack = sourceTrack;
            bus_.execute(core::commands::track::setPlugin(s0, t0, std::move(spec)));
            return;
        }
        host_.setTrackSidechain(s0, t0, sourceTrack);
    }

    int sidechainSource(int scene, int track) const noexcept override
    {
        const int s0 = (scene - 1) & 15;
        const int t0 = (track - 1) & 15;
        if (core::commands::hasProject(bus_))
            return core::commands::project(bus_)
                .scenes[static_cast<std::size_t>(s0)]
                .tracks[static_cast<std::size_t>(t0)]
                .plugin.sidechainSourceTrack;
        return host_.mountedSpec(s0, t0).sidechainSourceTrack;
    }

    ui::plugin::EffectPluginView effectPlugin(ui::fx::Slot slot, int scene, int track) const override
    {
        if (! core::commands::hasProject(bus_))
            return {};
        const auto at = ui::fx::pathOf(slot, scene, track);
        const auto& fx = core::fxSlotAt(core::commands::project(bus_), at);
        return {fx.plugin.path, fx.plugin.pluginId, fx.plugin.name,
                host_.mountedEffectNode(scene - 1, ui::fx::EngineFxMeters::slotIndex(slot, track)) != nullptr};
    }

    bool selectEffectPlugin(ui::fx::Slot slot, int scene, int track, const ui::plugin::PluginEntry& entry) override
    {
        if (! entry.effectCompatible || ! core::commands::hasProject(bus_))
            return false;
        const auto at = ui::fx::pathOf(slot, scene, track);
        const auto& current = core::fxSlotAt(core::commands::project(bus_), at);
        const bool same = current.type == core::model::EffectType::Plugin && current.plugin.path == entry.path &&
                          current.plugin.pluginId == entry.id;
        core::model::PluginTrack spec{};
        if (same)
            spec = current.plugin;
        else
        {
            spec.path = entry.path;
            spec.pluginId = entry.id;
            spec.name = entry.name;
            spec.backend = entry.backend;
            spec.cpuTier = entry.cpuTier;
            spec.allowInRack64 = entry.allowInRack64;
            if (entry.backend == "lv2" || entry.backend == "tier_s")
                spec.uri = entry.id;
        }
        if (! host_.mountEffect(scene - 1, ui::fx::EngineFxMeters::slotIndex(slot, track), spec))
            return false;
        if (! same)
            bus_.execute(std::make_unique<core::SelectFxType>(at, core::model::EffectType::Plugin, spec));
        return true;
    }

    void clearPlugin(int scene, int track) override
    {
        const int s0 = (scene - 1) & 15;
        const int t0 = (track - 1) & 15;
        if (core::commands::hasProject(bus_))
            bus_.execute(core::commands::track::setPlugin(s0, t0, core::model::PluginTrack{}));
        else
            host_.unmount(s0, t0);
    }

    bool bypass(int scene, int track) const noexcept override { return host_.bypass(scene - 1, track - 1); }

    void setBypass(int scene, int track, bool on) override
    {
        const int s0 = (scene - 1) & 15;
        const int t0 = (track - 1) & 15;
        host_.setBypass(s0, t0, on);
        host_.bumpChanges();
        if (core::commands::hasProject(bus_))
        {
            auto spec = core::commands::project(bus_)
                            .scenes[static_cast<std::size_t>(s0)]
                            .tracks[static_cast<std::size_t>(t0)]
                            .plugin;
            if (spec.bypass != on)
            {
                spec.bypass = on;
                bus_.execute(core::commands::track::setPlugin(s0, t0, std::move(spec)));
            }
        }
    }

    std::vector<ui::plugin::PluginPresetEntry> presets(int scene, int track,
                                                       std::optional<ui::fx::Slot> slot = {}) const override
    {
        std::vector<ui::plugin::PluginPresetEntry> entries;
        const auto fx = effectIndex(slot, track);
        const std::string id = host_.loadedId(scene - 1, track - 1, fx);
        if (id.empty())
            return entries;
        for (auto& name : library_.names(id))
            entries.push_back({name, name, true});
        if (auto* clapNode = clapEditorNode(scene, track, slot))
        {
            const auto& factory = clapNode->bundledPresets();
            for (const auto& preset : factory)
                entries.push_back({preset.key, preset.name, false});
            if (factory.empty() && clapNode->paramCount() > 0)
                entries.push_back({"init", "INIT (parameter defaults)", false});
        }
        else if (lv2EditorNode(scene, track, slot) != nullptr)
            entries.push_back({"init", "INIT (LV2 TTL defaults)", false});
        return entries;
    }

    std::string_view currentPreset(int scene, int track, std::optional<ui::fx::Slot> slot = {}) const noexcept override
    {
        return host_.mountedSpec(scene - 1, track - 1, effectIndex(slot, track)).presetKey;
    }

    std::string presetNameError(const std::string& name) const override { return library_.nameError(name); }

    core::Result<bool> savePreset(int scene, int track, std::optional<ui::fx::Slot> slot, const std::string& name,
                                  bool replace) override
    {
        const auto fx = effectIndex(slot, track);
        const std::string id = host_.loadedId(scene - 1, track - 1, fx);
        if (id.empty())
            return core::Error{"No plugin loaded"};
        std::string state;
        if (auto* clapNode = clapEditorNode(scene, track, slot))
            state = durableClapState(*clapNode, slot.has_value());
        else
            state = host_.saveStateBase64(scene - 1, track - 1, fx);
        return library_.save(id, name, state, replace);
    }

    bool loadPreset(int scene, int track, const ui::plugin::PluginPresetEntry& preset,
                    std::optional<ui::fx::Slot> slot = {}) override
    {
        const int s = scene - 1, t = track - 1;
        const auto fx = effectIndex(slot, track);
        const std::string id = host_.loadedId(s, t, fx);
        if (id.empty())
            return false;
        auto next = host_.mountedSpec(s, t, fx);
        next.presetKey.clear();
        next.stateBase64.clear();
        if (preset.user)
        {
            auto state = library_.read(id, preset.key);
            if (! state)
                return false;
            next.stateBase64 = std::move(state.value());
        }
        else if (preset.key != "init")
            next.presetKey = preset.key;

        const std::string before = host_.saveStateBase64(s, t, fx);
        if (! host_.recallPreset(s, t, fx, next))
            return false;
        if (core::commands::hasProject(bus_))
        {
            auto& project = core::commands::project(bus_);
            const auto& applied = host_.mountedSpec(s, t, fx);
            if (slot)
            {
                const auto at = ui::fx::pathOf(*slot, scene, track);
                core::fxSlotAt(project, at).plugin.stateBase64 = before;
                bus_.execute(std::make_unique<core::SelectFxType>(at, core::model::EffectType::Plugin, applied));
            }
            else
            {
                project.scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)].plugin.stateBase64 =
                    before;
                bus_.execute(core::commands::track::setPlugin(s, t, applied));
            }
        }
        return true;
    }

    bool readKnobs(int scene, int track, ui::plugin::PluginKnobBank& out,
                   std::optional<ui::fx::Slot> slot = {}) const noexcept override
    {
        out = {};
        std::array<services::plugin::UnifiedKnobReadout, 6> raw{};
        char tabBuf[24]{};
        const bool ok = host_.readKnobs(scene - 1, track - 1, raw, tabBuf, effectIndex(slot, track));
        out.tab.set(tabBuf[0] != '\0' ? std::string_view(tabBuf) : std::string_view("PLUGIN"));
        for (std::size_t i = 0; i < 6; ++i)
        {
            auto& dst = out.columns[i];
            dst.active = raw[i].active;
            dst.stepped = raw[i].stepped;
            dst.bipolar = raw[i].bipolar;
            dst.paramId = raw[i].paramId;
            dst.norm = raw[i].norm;
            dst.label.set(raw[i].label);
            dst.valueText.set(raw[i].valueText);
        }
        return ok;
    }

    bool turnKnob(int scene, int track, int col0, int detents, bool fine,
                  std::optional<ui::fx::Slot> slot = {}) noexcept override
    {
        const auto fx = effectIndex(slot, track);
        if (auto* clapNode = clapEditorNode(scene, track, slot); slot && clapNode && core::commands::hasProject(bus_))
        {
            const auto at = ui::fx::pathOf(*slot, scene, track);
            const auto& saved = core::fxSlotAt(core::commands::project(bus_), at).plugin.stateBase64;
            const auto before =
                clapNode->parameterEditPending() && ! saved.empty() ? saved : clapNode->saveStateBase64();
            if (! before.empty())
            {
                prepareClapStateEditor(*clapNode);
                if (stateEditor_ && (mirrorState_ == before || stateEditor_->loadStateBase64(before)))
                {
                    if (! clapNode->turnKnob(col0, detents, fine, stateEditor_.get()))
                        return false;
                    mirrorState_ = stateEditor_->saveStateBase64();
                    commitEffectState(*slot, scene, track, before, mirrorState_);
                    host_.bumpChanges();
                    return true;
                }
            }
        }
        const bool ok = host_.turnKnob(scene - 1, track - 1, col0, detents, fine, fx);
        if (ok)
            host_.bumpChanges();
        return ok;
    }

    bool pushKnob(int scene, int track, int col0, std::optional<ui::fx::Slot> slot = {}) noexcept override
    {
        const bool ok = host_.pushKnob(scene - 1, track - 1, col0, effectIndex(slot, track));
        if (ok)
            host_.bumpChanges();
        return ok;
    }

    int pageCount(int scene, int track, std::optional<ui::fx::Slot> slot = {}) const noexcept override
    {
        return host_.pageCount(scene - 1, track - 1, effectIndex(slot, track));
    }

    int currentPage(int scene, int track, std::optional<ui::fx::Slot> slot = {}) const noexcept override
    {
        return host_.currentPage(scene - 1, track - 1, effectIndex(slot, track));
    }

    void setPage(int scene, int track, int page, std::optional<ui::fx::Slot> slot = {}) noexcept override
    {
        host_.setPage(scene - 1, track - 1, page, effectIndex(slot, track));
        host_.bumpChanges();
    }

    bool hasCustomScreen(int scene, int track, std::optional<ui::fx::Slot> slot = {}) const noexcept override
    {
        const auto* n = clapEditorNode(scene, track, slot);
        return n != nullptr && n->hasCustomScreen();
    }

    ui::plugin::PluginScreenFrame screenRender(int scene, int track, std::uint32_t nowMs,
                                               std::optional<ui::fx::Slot> slot = {}) noexcept override
    {
        auto* n = clapEditorNode(scene, track, slot);
        if (n == nullptr)
            return {};
        const auto bmp = n->renderScreen(nowMs);
        return {bmp.argb, bmp.width, bmp.height, bmp.stride, bmp.serial};
    }

    bool screenTouch(int scene, int track, int phase, int x, int y,
                     std::optional<ui::fx::Slot> slot = {}) noexcept override
    {
        auto* n = clapEditorNode(scene, track, slot);
        if (n == nullptr)
            return false;
        if (slot && phase == SIXTEEN_TOUCH_DOWN)
            gestureStart_ = durableClapState(*n);
        n->beforeScreenInput();
        const bool ok = n->touchScreen(phase, x, y);
        n->afterScreenInput();
        if (slot && phase == SIXTEEN_TOUCH_UP)
        {
            commitEffectState(*slot, scene, track, gestureStart_, durableClapState(*n));
            gestureStart_.clear();
        }
        if (ok)
            host_.bumpChanges();
        return ok;
    }

    bool screenSelectorTurn(int scene, int track, int delta, std::optional<ui::fx::Slot> slot = {}) noexcept override
    {
        auto* n = clapEditorNode(scene, track, slot);
        if (n == nullptr)
            return false;
        const auto before = slot ? durableClapState(*n) : std::string{};
        n->beforeScreenInput();
        const bool ok = n->selectorTurn(delta);
        n->afterScreenInput();
        if (slot && ok)
            commitEffectState(*slot, scene, track, before, durableClapState(*n));
        if (ok)
            host_.bumpChanges();
        return ok;
    }

    bool screenSelectorPush(int scene, int track, std::optional<ui::fx::Slot> slot = {}) noexcept override
    {
        auto* n = clapEditorNode(scene, track, slot);
        if (n == nullptr)
            return false;
        const auto before = slot ? durableClapState(*n) : std::string{};
        n->beforeScreenInput();
        const bool ok = n->selectorPush();
        n->afterScreenInput();
        if (slot && ok)
            commitEffectState(*slot, scene, track, before, durableClapState(*n));
        if (ok)
            host_.bumpChanges();
        return ok;
    }

    std::uint32_t changes() const noexcept override { return host_.changes(); }
    engine::DspBudgetError lastBudgetError() const noexcept override { return host_.lastBudgetError(); }

private:
    static std::optional<int> effectIndex(std::optional<ui::fx::Slot> slot, int track)
    {
        return slot ? std::optional<int>(ui::fx::EngineFxMeters::slotIndex(*slot, track)) : std::nullopt;
    }

    services::plugin::ClapAudioNode* clapEditorNode(int scene, int track,
                                                    std::optional<ui::fx::Slot> slot) const noexcept
    {
        if (slot)
            return host_.clap().mountedEffect(scene - 1, ui::fx::EngineFxMeters::slotIndex(*slot, track));
        return host_.clap().mounted(scene - 1, track - 1);
    }

    services::plugin::Lv2AudioNode* lv2EditorNode(int scene, int track, std::optional<ui::fx::Slot> slot) const noexcept
    {
        if (slot)
            return host_.lv2().mountedEffect(scene - 1, ui::fx::EngineFxMeters::slotIndex(*slot, track));
        return host_.lv2().mounted(scene - 1, track - 1);
    }

    void prepareClapStateEditor(const services::plugin::ClapAudioNode& node, bool effect = true)
    {
        if (stateEditor_ && stateEditor_->id() == node.id() && stateEditor_->absPath() == node.absPath())
            return;
        std::string error;
        stateEditor_.reset(
            services::plugin::ClapAudioNode::create(node.absPath(), node.id(), node.sampleRate(), error, effect, true));
        mirrorState_.clear();
    }

    std::string durableClapState(services::plugin::ClapAudioNode& node, bool effect = true)
    {
        if (! node.parameterEditPending())
            return node.saveStateBase64();
        prepareClapStateEditor(node, effect);
        if (! stateEditor_)
            return {};
        mirrorState_.clear();
        return node.editorState(stateEditor_.get());
    }

    void commitEffectState(ui::fx::Slot slot, int scene, int track, const std::string& before, const std::string& after)
    {
        if (after.empty() || before == after || ! core::commands::hasProject(bus_))
            return;
        const auto at = ui::fx::pathOf(slot, scene, track);
        host_.clap().acknowledgeEffectEdit(scene - 1, ui::fx::EngineFxMeters::slotIndex(slot, track), after);
        bus_.execute(core::makeSetParam<std::string>(
            core::fxSlotPath(at), "PLUGIN EDIT",
            [](core::model::Project& project, const core::model::ParamPath& path) -> std::string&
            { return core::fxSlotAt(project, path).plugin.stateBase64; }, at, after));
    }

    std::unique_ptr<services::plugin::ClapAudioNode> stateEditor_;
    std::string mirrorState_;
    std::string gestureStart_;
    core::CommandBus& bus_;
    services::plugin::PluginCoordinator& host_;
    services::plugin::UserPresets library_;
};
} // namespace app
