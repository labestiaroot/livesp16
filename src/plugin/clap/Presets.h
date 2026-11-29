// Presets of a PLUGIN track (plan §10.2): the plug-in's own (bundled) presets found through its preset-discovery
// factory, and the host's user presets and project state files (StateFiles.h). Main thread.
//
// BundledPresets::index runs every preset-discovery provider of the binary: PLUGIN locations are asked for their
// presets directly, FILE locations are walked for the file types the provider declared and each file is asked for
// its presets. Only presets that name the plug-in (or name none) are kept. Loading goes through Instance::loadPreset.
#pragma once

#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/Instance.h"

#include <cstdint>
#include <string>
#include <vector>

namespace plugin::clap
{
struct PresetLocation
{
    std::string name, location; // location: a file or folder (kind FILE), empty for kind PLUGIN
    std::uint32_t kind = 0, flags = 0;
};

struct PresetEntry
{
    std::string name, loadKey, location, description, provider;
    std::uint32_t kind = 0, flags = 0;
    std::vector<std::string> creators, features;
};

class BundledPresets
{
public:
    static constexpr std::size_t kMaxFiles = 4096; // a FILE location's walk stops here

    static base::Result<BundledPresets> index(DsoRegistry& registry, const std::string& path,
                                              const std::string& pluginId);
    const std::vector<PresetEntry>& presets() const noexcept { return presets_; }
    const std::vector<PresetLocation>& locations() const noexcept { return locations_; }
    const PresetEntry* find(const std::string& name) const;
    std::vector<std::string> errors; // providers' on_error messages (log)

    static base::Result<void> load(Instance& instance, const PresetEntry& preset)
    {
        return instance.loadPreset(preset.kind, preset.location, preset.loadKey);
    }

private:
    std::vector<PresetEntry> presets_;
    std::vector<PresetLocation> locations_;
};
} // namespace plugin::clap
