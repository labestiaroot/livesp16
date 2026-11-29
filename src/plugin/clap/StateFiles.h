// The host's files for plug-in state (plan §10.2), written crash-safely (write + sync a temporary, atomic rename,
// sync the folder; base/os):
//   StateStore   project state blobs named by their content (sha256 hex + ".clapstate"): the project keeps only the
//                content id, identical states are stored once, and a blob is verified against its id on read.
//   UserPresets  named user presets of one plug-in: a small header (magic, version, plug-in id) and the plug-in's
//                state; a preset of another plug-in is refused on load.
// Main thread (or a file worker); never real-time.
#pragma once

#include "plugin/clap/Instance.h"

#include "base/Result.h"

#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace plugin::clap
{
base::Result<void> writeFileAtomically(const std::string& path, std::span<const std::byte> bytes);

class StateStore
{
public:
    explicit StateStore(std::string dir) : dir_(std::move(dir)) {}
    // Stores `state` (if not stored yet); its content id ("sha256:<hex>").
    base::Result<std::string> put(std::span<const std::byte> state) const;
    base::Result<std::vector<std::byte>> get(const std::string& contentId) const;
    std::string pathOf(const std::string& contentId) const; // empty for a malformed id
    // Saves the instance's state / restores it from a content id.
    base::Result<std::string> save(Instance& instance) const;
    base::Result<void> restore(Instance& instance, const std::string& contentId) const;

private:
    std::string dir_;
};

class UserPresets
{
public:
    static constexpr const char* kExtension = ".sp16preset";
    static constexpr std::size_t kMaxName = 64;

    UserPresets(std::string dir, std::string pluginId) : dir_(std::move(dir)), pluginId_(std::move(pluginId)) {}
    // `name` is shown as typed; the file name is a safe form of it. Overwrites a preset of the same name.
    base::Result<std::string> save(Instance& instance, const std::string& name) const;
    base::Result<void> load(Instance& instance, const std::string& name) const;
    base::Result<void> remove(const std::string& name) const;
    std::vector<std::string> list() const; // the names, sorted
    std::string pathOf(const std::string& name) const;

private:
    std::string dir_, pluginId_;
};
} // namespace plugin::clap
