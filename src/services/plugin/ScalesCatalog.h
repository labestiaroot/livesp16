// Read-only catalog of Zynthian scales (scales.json) and drum keymaps (keymaps.json -> .midnam).
// Ships with built-in base scales and enforces strict validation against JSON Type Juggling and path traversal.
#pragma once

#include "core/util/Result.h"

#include <juce_core/juce_core.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace services::plugin
{
struct ScaleEntry
{
    std::string name{};
    std::vector<std::uint8_t> intervals{}; // semitones in [0..11]
};

class ScalesCatalog
{
public:
    static constexpr std::size_t kMaxBytes = 1024u * 1024u;
    static constexpr std::size_t kMaxScales = 512u;
    static constexpr std::size_t kMaxKeymaps = 1024u;

    ScalesCatalog();

    core::Result<void> loadScalesFile(const juce::File& file);
    core::Result<void> loadScalesJson(std::string_view jsonText);

    core::Result<void> loadKeymapsFile(const juce::File& file);
    core::Result<void> loadKeymapsJson(std::string_view jsonText);

    const std::vector<ScaleEntry>& scales() const noexcept { return scales_; }
    const ScaleEntry* findScale(std::string_view name) const noexcept;

    const std::vector<std::pair<std::string, std::string>>& keymaps() const noexcept { return keymaps_; }
    std::string resolveKeymap(std::string_view bankOrPresetName) const;

private:
    std::vector<ScaleEntry> scales_;
    std::vector<std::pair<std::string, std::string>> keymaps_;
};
} // namespace services::plugin
