// The PRESETS of a plug-in slot (freesp16 PR #16; plan §10.2): what the PRESETS list offers and what its choices do,
// for any slot that holds a live CLAP plug-in — a PLUGIN track's instrument (PluginHost::presetSlot) or an FX slot's
// plug-in (the slot's owner implements PresetSlot).
//
//   entries  the plug-in's user presets (A→Z; plugin/clap/UserPresets under <shared>/Presets/Plugins: one library for
//            every project, track and FX slot, and for every app on the stick), then its bundled presets
//            (preset-discovery, loadable through preset-load), or INIT (parameter defaults) when it has parameters
//            but no bundled preset. The list shows SAVE PRESET… before them (gui/screens/plugin/PluginPresets.h).
//   save     the live state with every host edit still queued in it (Instance::saveSettledState) as a user preset;
//            false = the name exists (case ignored): the caller asks REPLACE PRESET and saves again with replace.
//   mark     the preset the slot names for the screens (model::PresetMark in the project: name, origin, the state's
//            content id as the snapshot): set by a load and a save (and a rename of that preset); the PRESET card shows
//            "*" while the project's state is not the snapshot or the live plug-in changed since
//            (Instance::stateDirty).
//   load     a user preset, a bundled one or INIT, tried first on a fresh inactive instance of the plug-in: a preset
//            that fails leaves the sound as it was, and no edit still queued for the old instance can land after it.
//            The slot's owner then puts that instance in place of the live one and makes the project name the new
//            state and the preset (a bundled one's reference; "" for a user preset and INIT) as one undo step, the
//            state from before recorded first so undo brings it back (PresetSlot::commit).
//
// PresetSource is the generic gui::PresetSource (gui/core/Presets.h) the PRESETS browser and the PRESET card talk to:
// over the library and a function that names the slot the popup is for at the moment it lists (the selected track's
// instrument; an FX slot's plug-in); a list binds the save or load that follows to that slot and plug-in.
//
// Message thread. Saving and loading block it for file I/O, a fresh instance and at most Instance::kSettleWaitMs.
#pragma once

#include "gui/core/Presets.h"
#include "model/Track.h"
#include "plugin/clap/Instance.h"
#include "plugin/clap/Presets.h"
#include "plugin/clap/UserPresets.h"

#include "base/Result.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace app
{
// One plug-in slot the presets act on.
class PresetSlot
{
public:
    virtual ~PresetSlot() = default;
    // The live instance (null: nothing runs there).
    virtual plugin::clap::Instance* instance() = 0;
    // The bundled preset the project says the slot's state came from (clap::presetRef form; "" = none).
    virtual std::string presetRef() const = 0;
    // The preset the project says the slot names (model::PresetMark), and its state's content id ("" = defaults).
    virtual model::PresetMark mark() const = 0;
    virtual std::string stateId() const = 0;
    // The plug-in's name as the project keeps it, and the PRESET card's chip ("" = the track's; SEND, MST).
    virtual std::string pluginName() const = 0;
    virtual std::string chip() const { return {}; }
    // A preset was tried on `fresh` (the same plug-in, inited, not active), whose state is now `after`; `before` is
    // the live state with its queued edits. Record `before` (no undo step), put `fresh` in place of the live
    // instance, and make the project name `after`, `ref` and `mark` (its snapshot: `after`'s content id) as one undo
    // step labelled `label` (a literal).
    virtual base::Result<void> commit(std::vector<std::byte> before, std::unique_ptr<plugin::clap::Instance> fresh,
                                      std::vector<std::byte> after, std::string ref, std::string_view label,
                                      model::PresetMark mark) = 0;
    // The live state `state` was saved as a preset: the project records it (no undo step) and names `mark` (its
    // snapshot: the state's content id) as one undo step `label`.
    virtual base::Result<void> saved(std::vector<std::byte> state, model::PresetMark mark, std::string_view label) = 0;
    // The slot names `mark` now (a rename of its preset): one undo step `label`.
    virtual void rename(model::PresetMark mark, std::string_view label) = 0;
};

class PluginPresets
{
public:
    struct Entry
    {
        enum class Kind : std::uint8_t
        {
            User,
            Factory,
            Init
        };
        Kind kind = Kind::User;
        std::string name;                 // as listed
        std::string ref;                  // Factory: clap::presetRef (what the project records); else ""
        plugin::clap::PresetEntry preset; // Factory: what preset-load gets
    };
    static constexpr std::string_view kInitName = "INIT (parameter defaults)";

    explicit PluginPresets(std::string userRoot) : users_(std::move(userRoot)) {}
    const plugin::clap::UserPresets& users() const noexcept { return users_; }

    std::vector<Entry> entries(PresetSlot& slot) const;
    static std::string nameError(std::string_view name) { return plugin::clap::UserPresets::nameError(name); }
    base::Result<bool> save(PresetSlot& slot, const std::string& name, bool replace) const;
    base::Result<void> load(PresetSlot& slot, const Entry& entry) const;
    // Deletes / renames the plug-in's user preset (false: `to` exists); the slot follows a rename of its preset.
    base::Result<void> remove(PresetSlot& slot, const std::string& name) const;
    base::Result<bool> rename(PresetSlot& slot, const std::string& from, const std::string& to) const;
    // The slot was changed since its preset was loaded or saved.
    static bool modified(PresetSlot& slot);
    // Entry `e` is the preset the slot names.
    static bool current(const PresetSlot& slot, const Entry& e);

private:
    plugin::clap::UserPresets users_;
};

class PresetSource final : public gui::PresetSource
{
public:
    using SlotFn = std::function<std::unique_ptr<PresetSlot>()>; // the slot to list now (null: none)
    PresetSource(const PluginPresets& library, SlotFn slot) : library_(library), slot_(std::move(slot)) {}

    bool info(gui::PresetInfo& out) const override;
    bool list(std::vector<gui::PresetItem>& out, std::uint64_t& token) override;
    std::string validateName(std::string_view utf8) const override { return PluginPresets::nameError(utf8); }
    Saved save(std::uint64_t token, const std::string& name, bool replace, std::string& message) override;
    bool load(std::uint64_t token, std::size_t index, std::string& message) override;
    bool remove(std::uint64_t token, std::size_t index, std::string& message) override;
    Saved rename(std::uint64_t token, std::size_t index, const std::string& to, std::string& message) override;

private:
    PresetSlot* bound(std::uint64_t token, std::string& message); // the listed slot, if it still holds the plug-in

    const PluginPresets& library_;
    SlotFn slot_;
    std::uint64_t token_ = 0;
    std::unique_ptr<PresetSlot> bound_; // what the last list was made for
    std::string pluginId_;
    std::vector<PluginPresets::Entry> entries_;
};
} // namespace app
