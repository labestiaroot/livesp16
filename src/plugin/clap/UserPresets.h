// The user presets of plug-ins, in the shared standard (folders named after no app; the same files in every app that
// hosts the plug-in, v1 PR #16's shared preset format):
//
//   <root>/<sha256 hex of the plug-in id>/p-<name>.preset      root = <shared>/Presets/Plugins
//
// A preset is a JSON object, written byte for byte as PR #16 (JUCE's JSON::toString of the object: CR LF line ends,
// two-space indent, no newline at the end) and read as PR #16 read it, so a preset saved by either host loads in the
// other:
//
//   {
//     "version": 1,
//     "pluginId": "<the plug-in id>",
//     "state": "<the clap.state bytes in base64, or the params-v1 text (ParamsState.h) as is>"
//   }
//
// The files themselves are presets::PresetFiles' (the preset system's generic library, also used by the built-in
// effects' presets); this class adds the plug-in's side: the folder per plug-in id and the state's two forms.
//
// Names follow the project-name rule (base/Names.h) and have at most kMaxNameBytes bytes (room on a FAT stick for the
// prefix, the extension and the temporary file's suffix); they are matched with ASCII letters' case ignored, as FAT
// matches them: saving a name that exists in another case replaces that file (its name keeps its case). A save writes
// a temporary file, syncs it and renames it over the old one (StateFiles writeFileAtomically) while it holds a lock
// on the plug-in's folder (base/os FolderLock: no lock file). A file that is not such an object, whose version is not
// 1, that names another plug-in or has no state is refused. Main thread (or a file worker); never real-time.
#pragma once

#include "presets/PresetFiles.h"

#include "base/Result.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace plugin::clap
{
class UserPresets
{
public:
    static constexpr std::size_t kMaxNameBytes = presets::PresetFiles::kMaxNameBytes;
    static constexpr std::size_t kMaxFileBytes = presets::PresetFiles::kMaxFileBytes;
    static constexpr std::string_view kPrefix = presets::PresetFiles::kPrefix,
                                      kExtension = presets::PresetFiles::kExtension;
    static constexpr std::string_view kIdMember = "pluginId";

    explicit UserPresets(std::string root) : files_(std::move(root), std::string(kIdMember)) {}
    const std::string& root() const noexcept { return files_.root(); }
    const presets::PresetFiles& files() const noexcept { return files_; }

    // Why `name` cannot be a preset name ("" = it can).
    static std::string nameError(std::string_view name) { return presets::PresetFiles::nameError(name); }
    // The plug-in's folder: <root>/<sha256 hex of the id>.
    std::string folderOf(const std::string& pluginId) const { return files_.folderOf(pluginId); }
    // The names of the plug-in's presets, sorted; files whose name breaks the rule are left out.
    std::vector<std::string> names(const std::string& pluginId) const { return files_.names(pluginId); }
    // The file of `name`: the existing one (same name first, else case ignored), else the one a save would create.
    std::string pathOf(const std::string& pluginId, const std::string& name) const
    {
        return files_.pathOf(pluginId, name);
    }
    bool exists(const std::string& pluginId, const std::string& name) const { return files_.exists(pluginId, name); }
    // The preset's state bytes (as Instance::loadState takes them).
    base::Result<std::vector<std::byte>> read(const std::string& pluginId, const std::string& name) const;
    // Saves `state` (Instance::saveState's bytes) as `name`. False: a preset of that name exists (case ignored) and
    // `replace` is false, nothing was written (the caller asks REPLACE PRESET).
    base::Result<bool> save(const std::string& pluginId, const std::string& name, std::span<const std::byte> state,
                            bool replace) const;
    base::Result<void> remove(const std::string& pluginId, const std::string& name) const
    {
        return files_.remove(pluginId, name);
    }
    base::Result<bool> rename(const std::string& pluginId, const std::string& from, const std::string& to) const
    {
        return files_.rename(pluginId, from, to);
    }

    // The file's text for `state` / the state in a file's text (refused: not a preset of `pluginId`).
    static std::string encode(const std::string& pluginId, std::span<const std::byte> state);
    static base::Result<std::vector<std::byte>> decode(std::string_view text, const std::string& pluginId);
    // The "state" member's text for `state` (base64, or the params-v1 text as is) and back.
    static std::string payloadOf(std::span<const std::byte> state);
    static base::Result<std::vector<std::byte>> stateOf(std::string_view payload);

private:
    presets::PresetFiles files_;
};
} // namespace plugin::clap
