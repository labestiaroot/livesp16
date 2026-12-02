// The presets of one effect slot (FX1, FX2, SEND, MASTER of the selection) for the PRESETS browser and the PRESET card
// (gui/core/Presets.h): a built-in effect's (domain/FxPresets) or, in a PLUGIN slot, the plug-in's (app/PluginPresets,
// handed in as `plugin`). One source per slot kind; it names the slot of the selected track in the current scene at the
// moment it lists, and a later load or save acts on that slot only while it still holds the same effect.
//
//   USER     the effect's presets on the data drive: presets::PresetFiles under <shared>/Presets/FX/<family>/ (id
//   member
//            "effect"; the insert and bus DELAY share "delay"), A→Z; the same library in every project.
//   FACTORY  the effect's bundled presets (domain::fxFactoryPresets), then INIT (the slot kind's defaults).
//   mark     the slot's EffectSettings::preset (model::PresetMark: name, origin, the payload it had); the card shows
//   "*"
//            while the slot's settings differ from it (domain::fxPresetModified).
//
// Message thread.
#pragma once

#include "gui/core/Presets.h"
#include "presets/PresetFiles.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace edit
{
class CommandBus;
}

namespace app
{
class FxPresetSource final : public gui::PresetSource
{
public:
    using WhereFn = std::function<void(int& scene, int& track)>; // the selection now (0-based)
    // `plugin`: the slot's plug-in presets (null: none); `slot`: FxSlot order (FX1, FX2, SEND, MASTER).
    FxPresetSource(edit::CommandBus& bus, std::string folder, int slot, WhereFn where,
                   gui::PresetSource* plugin = nullptr);

    bool info(gui::PresetInfo& out) const override;
    bool list(std::vector<gui::PresetItem>& out, std::uint64_t& token) override;
    std::string validateName(std::string_view utf8) const override;
    Saved save(std::uint64_t token, const std::string& name, bool replace, std::string& message) override;
    bool load(std::uint64_t token, std::size_t index, std::string& message) override;
    bool remove(std::uint64_t token, std::size_t index, std::string& message) override;
    Saved rename(std::uint64_t token, std::size_t index, const std::string& to, std::string& message) override;

    const presets::PresetFiles& files() const noexcept { return files_; }

private:
    struct Entry
    {
        gui::PresetKind kind = gui::PresetKind::User;
        std::string name, payload; // payload: factory (its keys) and INIT ("")
    };
    gui::PresetSource* plugin() const;                           // the plug-in's source while the slot is PLUGIN
    bool bound(std::uint64_t token, std::string& message) const; // the listed slot still holds the listed effect

    edit::CommandBus& bus_;
    presets::PresetFiles files_;
    int slot_;
    WhereFn where_;
    gui::PresetSource* plugin_;
    bool pluginList_ = false; // the last list was the plug-in's
    std::uint64_t token_ = 0;
    int scene_ = 0, track_ = 0;
    std::string family_;
    std::vector<Entry> entries_;
};
} // namespace app
