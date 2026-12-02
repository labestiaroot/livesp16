// Presets of a PLUGIN track (plan §10.2): the plug-in's own (bundled) presets found through its preset-discovery
// factory, and the host's user presets and project state files (StateFiles.h). Main thread.
//
// BundledPresets::index runs every preset-discovery provider of the binary: PLUGIN locations are asked for their
// presets directly, FILE locations are walked for the file types the provider declared and each file is asked for
// its presets. Only presets that name the plug-in are kept, and those that name none when the binary holds this one
// plug-in alone (sp16plugins 8.1). Loading goes through Instance::loadPreset.
#pragma once

#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/Instance.h"

#include <cstdint>
#include <string>
#include <string_view>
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
    bool inPlugin() const noexcept; // kind PLUGIN (else FILE)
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
    // The preset whose presetRef() is `ref` (null: none).
    const PresetEntry* findRef(std::string_view ref) const;

private:
    std::vector<PresetEntry> presets_;
    std::vector<PresetLocation> locations_;
};

// A bundled preset as a project names it (PluginRef::presetRef, model PluginInstrument::preset): "plugin:<load key>"
// for one inside the plug-in (kind PLUGIN), "file:<location>#<load key>" for one in a file (kind FILE; the key part is
// empty when the file holds one preset). '%' and '#' in the parts are written %25 and %23.
std::string presetRef(const PresetEntry& preset);
std::string presetRef(std::uint32_t kind, const std::string& location, const std::string& loadKey);
// The kind, location and load key a reference names; false when `ref` is not one.
bool parsePresetRef(std::string_view ref, std::uint32_t& kind, std::string& location, std::string& loadKey);
} // namespace plugin::clap
