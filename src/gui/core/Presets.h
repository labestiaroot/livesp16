// The GUI side of the preset system (the generic part every slot with presets shares): what a slot's presets look
// like to the screens, the PRESET card in the context bar and the PRESETS browser (gui/widgets/PresetBrowser.h).
// A slot is anything that holds a sound a preset can name: a built-in effect in an FX slot (app/FxPresetSource over
// domain/FxPresets), a CLAP plug-in in an FX slot or on a PLUGIN track (app/PluginPresets). The app implements a
// PresetSource per slot; a screen body that shows such a slot implements PresetOwner (gui/core/Owners.h) and hands it
// out, and the shell draws the card in the context bar's slot E and opens the browser from it — every slot the same
// way, in the same place.
//
//   info      what the slot's card shows: the slot's kind (the caption, "DELAY", "SH-1 TEMPLATE"), the preset the slot
//             names (the project keeps it: model::PresetMark), where it came from and whether the slot was changed
//             since it was loaded or saved ("*").
//   list      the slot's presets in browser order: USER (A→Z, the presets on the data drive, shared by every project),
//             then FACTORY (the bundled ones, in their order), then INIT. The token names the slot and the sound the
//             list was made for: a later call with it is refused when the slot changed behind the popup.
//   save      the slot's sound as a user preset (Exists: the name is taken and `replace` is false: the caller asks
//             REPLACE PRESET). The slot then names that preset.
//   load      a listed preset into the slot (one undo step, "LOAD PRESET").
//   remove    deletes a listed user preset from the drive (the slot keeps its sound; a slot that named it keeps the
//             name, which no longer has a file: SAVE writes it again).
//   rename    renames a listed user preset (a slot that named it follows).
//
// Message thread.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace gui
{
enum class PresetKind : std::uint8_t
{
    User,
    Factory,
    Init
};

struct PresetItem
{
    using Kind = PresetKind;
    std::string name;
    PresetKind kind = PresetKind::User;
    bool current = false; // the preset the slot names
};

struct PresetInfo
{
    std::string target;                   // the slot's kind, upper case ("DELAY", "SH-1 TEMPLATE")
    std::string name;                     // the preset the slot names ("" = none: the card shows "No preset")
    PresetKind origin = PresetKind::User; // where `name` came from
    bool modified = false;                // changed since loaded or saved: the card shows "name *"
    std::string chip;                     // the card's chip: "" = the selected track's; else this text (SEND, MST)
};

class PresetSource
{
public:
    virtual ~PresetSource() = default;

    // What the slot's card shows; false = the slot holds nothing with presets (no card).
    virtual bool info(PresetInfo& out) const = 0;
    // The slot's presets now, in browser order, and the token of this list; false = nothing with presets.
    virtual bool list(std::vector<PresetItem>& out, std::uint64_t& token) = 0;
    // Why `utf8` cannot name a preset ("" = it can).
    virtual std::string validateName(std::string_view utf8) const = 0;

    enum class Saved : std::uint8_t
    {
        Done,
        Exists,
        Failed
    };
    // The slot's sound as user preset `name`; `message`: why not.
    virtual Saved save(std::uint64_t token, const std::string& name, bool replace, std::string& message) = 0;
    // Loads item `index` of the list `token` names; `message`: why not.
    virtual bool load(std::uint64_t token, std::size_t index, std::string& message) = 0;
    // Deletes user preset `index` of the list `token` names.
    virtual bool remove(std::uint64_t token, std::size_t index, std::string& message)
    {
        (void)token, (void)index;
        message = "Presets cannot be deleted here";
        return false;
    }
    // Renames user preset `index` to `to` (Exists: another preset has that name).
    virtual Saved rename(std::uint64_t token, std::size_t index, const std::string& to, std::string& message)
    {
        (void)token, (void)index, (void)to;
        message = "Presets cannot be renamed here";
        return Saved::Failed;
    }
    // The line under the SAVE PRESET name field.
    virtual std::string_view saveHint() const { return "Available in all projects on this drive"; }
};

// The card's caption for `target` ("PRESET \xC2\xB7 DELAY") and the name it shows ("Dub Echo *", "No preset").
std::string presetCaption(const PresetInfo&);
std::string presetDisplayName(const PresetInfo&);
} // namespace gui
