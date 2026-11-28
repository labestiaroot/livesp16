// Hardened read-only .midnam (MIDI Name Document) XML parser:
// - Payload cap <= 1 MiB
// - Zero XXE, zero <!ENTITY> / DTD internal subset expansion, zero external DTD fetch
// - Bounded nesting depth (<= 64) and strict MIDI note range [0..127]
#pragma once

#include "core/util/Result.h"

#include <juce_core/juce_core.h>

#include <array>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>

namespace services::plugin
{
struct MidnamDocument
{
    std::string manufacturer{};
    std::string model{};
    std::array<std::string, 128> noteLabels{};
    std::map<int, std::string> notes{}; // sorted note [0..127] -> padLabel

    std::string_view padLabel(int midiNote) const noexcept
    {
        if (midiNote < 0 || midiNote > 127)
            return {};
        return noteLabels[static_cast<std::size_t>(midiNote)];
    }

    // Returns 16 pad labels starting at `baseNote` (default 36 = C2 / GM Kick), falling back to empty if unmapped.
    std::array<std::string, 16> padBankLabels(int baseNote = 36) const;
};

class MidnamParser
{
public:
    static constexpr std::size_t kMaxBytes = 1024u * 1024u; // 1 MiB cap
    static constexpr int kMaxDepth = 64;

    static core::Result<MidnamDocument> parseFile(const juce::File& file);
    static core::Result<MidnamDocument> parseXml(std::string_view xmlText);
};
} // namespace services::plugin
