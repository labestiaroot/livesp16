// The user preset library on disk, for any kind of preset (the generic part of the preset system): one folder per
// family under a root, one file per preset. A family is what a preset applies to: a CLAP plug-in id (sp16plugins SPEC
// 8.3, plugin/clap/UserPresets) or a built-in effect type (domain/FxPresets). Every family uses the same file format,
// the one SPEC 8.3 gives plug-in presets (and freesp16 PR #16 wrote byte for byte: CR LF line ends, two-space indent,
// no newline at the end):
//
//   <root>/<folder of the family>/p-<name>.preset
//
//   {
//     "version": 1,
//     "<id member>": "<the family>",
//     "state": "<the payload: text the family's codec gives>"
//   }
//
// The id member names the family ("pluginId" for plug-ins, "effect" for effects); the folder is the SHA-256 of the
// family in lowercase hex (plug-ins, SPEC 8.3) or the family itself (effects: a plain id). A reader accepts any JSON
// white space and member order and ignores other members.
//
// Names follow the project-name rule (base/Names.h) and have at most kMaxNameBytes bytes; they are matched with ASCII
// letters' case ignored, as FAT matches them: saving a name that exists in another case replaces that file (its name
// keeps its case). A write goes to a temporary file in the folder (not ending in .preset), is synced and renamed over
// the preset's name while the writer holds a lock on the folder (base/os FolderLock; readers need none). A file that
// is not such an object, whose version is not 1, that names another family or has no state is refused.
//
// Main thread (or a file worker); never real-time.
#pragma once

#include "base/Result.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace presets
{
class PresetFiles
{
public:
    static constexpr std::size_t kMaxNameBytes = 220;
    static constexpr std::size_t kMaxFileBytes = std::size_t{96} << 20; // a 64 MiB state in base64, and the rest
    static constexpr std::string_view kPrefix = "p-", kExtension = ".preset";

    enum class Folder : std::uint8_t
    {
        Sha256, // the SHA-256 of the family in lowercase hex (sp16plugins SPEC 8.3)
        Plain   // the family itself (a plain identifier: letters, digits, '-', '_', '.')
    };

    PresetFiles(std::string root, std::string idMember, Folder folder = Folder::Sha256)
        : root_(std::move(root)), idMember_(std::move(idMember)), folder_(folder)
    {
    }
    const std::string& root() const noexcept { return root_; }
    const std::string& idMember() const noexcept { return idMember_; }
    bool usable() const noexcept { return ! root_.empty(); }

    // Why `name` cannot be a preset name ("" = it can).
    static std::string nameError(std::string_view name);
    // Two names are the same preset (ASCII case ignored, FAT's rule).
    static bool sameName(std::string_view a, std::string_view b) noexcept;

    std::string folderOf(const std::string& family) const;
    // The names of the family's presets, sorted (ASCII case ignored, then byte order); files whose name breaks the
    // rule are left out.
    std::vector<std::string> names(const std::string& family) const;
    // The file of `name`: the existing one (same name first, else case ignored), else the one a save would create.
    std::string pathOf(const std::string& family, const std::string& name) const;
    bool exists(const std::string& family, const std::string& name) const;
    // The preset's payload (the "state" member's text).
    base::Result<std::string> read(const std::string& family, const std::string& name) const;
    // Saves `payload` as `name`. False: a preset of that name exists (case ignored) and `replace` is false, nothing
    // was written (the caller asks REPLACE PRESET).
    base::Result<bool> save(const std::string& family, const std::string& name, std::string_view payload,
                            bool replace) const;
    // Deletes preset `name` (a missing one is a failure).
    base::Result<void> remove(const std::string& family, const std::string& name) const;
    // Renames preset `from` to `to` (a change of case only is allowed). False: another preset is named `to`.
    base::Result<bool> rename(const std::string& family, const std::string& from, const std::string& to) const;

    // The file's text for `payload` / the payload in a file's text (refused: not a preset of `family`).
    std::string encode(const std::string& family, std::string_view payload) const;
    base::Result<std::string> decode(std::string_view text, const std::string& family) const;

private:
    std::string root_, idMember_;
    Folder folder_;
};

// RFC 4648 base64 with '=' padding (the form SPEC 8.3 asks for a plug-in's state bytes).
std::string toBase64(std::span<const std::byte> bytes);
// Whole groups of four, '=' only as the padding of the last one; nullopt for anything else.
std::optional<std::vector<std::byte>> fromBase64(std::string_view s);
// Writes `bytes` to `path` crash-safely: a synced temporary next to it, renamed over it, the folder synced.
base::Result<void> writeAtomically(const std::string& path, std::span<const std::byte> bytes);
} // namespace presets
