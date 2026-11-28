// Fast (< 200 ms) read-only loader and query index for precomputed zyn-catalog.json and zyn-ui-pages.json.
// Enforces strict schema validation against JSON Type Juggling, NaN/Infinity, prototype pollution keys, and OOM.
#pragma once

#include "core/util/Result.h"

#include <juce_core/juce_core.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace services::plugin
{
struct ZynControlPort
{
    int index = 0;
    std::string symbol{};
    std::string uri{};
    std::string name{};
    std::string shortLabel{};
    std::string group{};
    int displayPriority = 0;
    double defaultValue = 0.0;
    double minValue = 0.0;
    double maxValue = 1.0;
    bool isLog = false;
    bool isInt = false;
    bool isToggle = false;
};

struct ZynEncoderSlot
{
    int slot = 0;
    int index = 0;
    std::string symbol{};
    std::string label{};
    double defaultValue = 0.0;
    double minValue = 0.0;
    double maxValue = 1.0;
    bool isLog = false;
    bool isInt = false;
    bool isToggle = false;
};

struct ZynUiPage
{
    int pageIndex = 0;
    int bank = 0;
    int bar = 1;
    std::string group{};
    std::vector<ZynEncoderSlot> encoders{};
};

struct ZynPluginEntry
{
    std::string uri{};
    std::string name{};
    std::string backend = "lv2";
    std::string category{};
    std::string cpuTier = "S";
    bool allowInRack64 = true;
    bool hasSidechain = false;
    bool midiFxCapable = false;
    std::string midnam{};
    std::vector<ZynControlPort> controlPorts{};
    std::vector<ZynUiPage> pages{};
};

class ZynCatalog
{
public:
    static constexpr std::size_t kMaxJsonBytes = 8u * 1024u * 1024u;
    static constexpr std::size_t kMaxPlugins = 4096u;
    static constexpr int kEncodersPerPage = 6;
    static constexpr int kMaxLabelLength = 8;

    core::Result<void> loadFromFiles(const juce::File& catalogJson, const juce::File& pagesJson = {});
    core::Result<void> loadFromJson(std::string_view catalogJsonText, std::string_view pagesJsonText = {});

    const std::vector<ZynPluginEntry>& plugins() const noexcept { return plugins_; }
    const ZynPluginEntry* findByUri(std::string_view uri) const noexcept;
    const ZynPluginEntry* findByName(std::string_view name) const noexcept;
    double lastLoadMs() const noexcept { return lastLoadMs_; }
    void clear() noexcept;

private:
    std::vector<ZynPluginEntry> plugins_;
    std::unordered_map<std::string, std::size_t> byUri_;
    double lastLoadMs_ = 0.0;
};
} // namespace services::plugin
