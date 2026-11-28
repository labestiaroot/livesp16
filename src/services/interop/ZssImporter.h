// Read-only Zynthian Oram (.zss) snapshot importer.
// Maps Zynthian chains and zs3 processors into core::model::PluginTrack entries, verifying cpuTier/allowInRack64
// against ZynCatalog and guarding against path traversal (CWE-22) and JSON Type Juggling.
#pragma once

#include "core/model/PluginTrack.h"
#include "core/util/Result.h"
#include "services/plugin/ZynCatalog.h"
#include "services/plugin/ZynthianPathResolver.h"

#include <juce_core/juce_core.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace services::interop
{
struct ZssImportedChain
{
    int chainId = 0;
    int trackIndex = 0;  // 0..15 for tracks, -1 for Main bus (chain 0)
    int midiChannel = 0; // 0..15, -1 = none
    std::string title{};
    core::model::PluginTrack instrument{};
    std::vector<core::model::PluginTrack> effects{};
    std::vector<std::pair<std::string, double>> controllerValues{};
};

struct ZssImportResult
{
    int schemaVersion = 1;
    std::string snapshotName{};
    std::vector<ZssImportedChain> chains{};
    std::vector<std::string> warnings{};
};

class ZssImporter
{
public:
    static constexpr std::size_t kMaxBytes = 4u * 1024u * 1024u; // 4 MiB cap
    static constexpr std::size_t kMaxChains = 64u;

    ZssImporter(const plugin::ZynCatalog* catalog = nullptr,
                const plugin::ZynthianPathResolver* pathResolver = nullptr);

    core::Result<ZssImportResult> importFromFile(const juce::File& file) const;
    core::Result<ZssImportResult> importFromJson(std::string_view jsonText) const;

private:
    const plugin::ZynCatalog* catalog_ = nullptr;
    const plugin::ZynthianPathResolver* resolver_ = nullptr;
};
} // namespace services::interop
