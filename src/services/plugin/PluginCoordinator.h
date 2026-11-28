// Unified plugin host coordinator across CLAP (7a18247), LV2 in-process (Lv2HostAdapter),
// and Tier S native engines (TierSNativeEngines), enforcing DspBudgetGovernor rules (Pitfall #7)
// and managing MidiFxSlot[0..2] + SidechainRoute swaps for the audio engine.
#pragma once

#include "core/audio/PluginNode.h"
#include "core/model/Track.h"
#include "engine/EngineApi.h"
#include "services/plugin/ClapHost.h"
#include "services/plugin/Lv2HostAdapter.h"
#include "services/plugin/TierSNativeEngines.h"
#include "services/plugin/ZynCatalog.h"
#include "services/plugin/ZynthianPathResolver.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace core
{
class ChangeSet;
struct TrackSwap;
namespace model
{
struct Project;
}
} // namespace core

namespace services::plugin
{
struct UnifiedPluginEntry
{
    std::string id{}; // CLAP id, LV2 URI, or Tier-S slug
    std::string name{};
    std::string vendor{};
    std::string path{};    // CLAP relative path, LV2 bundle/so path, or Tier-S slug
    std::string backend{}; // "clap" | "lv2" | "tier_s"
    std::string cpuTier{"S"};
    bool allowInRack64 = true;
    bool hasCustomScreen = false;
    bool trackCompatible = true;
    bool effectCompatible = false;
    bool midiFxCapable = false;
    bool hasSidechain = false;
};

struct UnifiedKnobReadout
{
    bool active = false;
    bool stepped = false;
    bool bipolar = false;
    std::uint32_t paramId = 0;
    float norm = 0.0f;
    char label[24]{};
    char valueText[24]{};
};

struct PluginCoordinatorConfig
{
    std::string pluginsDir{};
    double sampleRate = 44100.0;
    ZynthianPathResolver pathResolver = ZynthianPathResolver::fromEnvironment();
    std::function<void(const std::string&)> log{};
    std::function<double()> dspLoadPercent{}; // optional live DSP load callback for Pitfall #7
    double dspCeilingPercent = 80.0;
    int maxActivePlugins = 8;
    bool includeUninstalledCatalog = false; // default false: only list installed LV2/CLAP & available Tier-S plugins
};

class PluginCoordinator
{
public:
    PluginCoordinator(engine::EngineBridge& bridge, PluginCoordinatorConfig config);
    ~PluginCoordinator();

    PluginCoordinator(const PluginCoordinator&) = delete;
    PluginCoordinator& operator=(const PluginCoordinator&) = delete;

    ClapHostService& clap() noexcept { return clap_; }
    const ClapHostService& clap() const noexcept { return clap_; }
    Lv2HostService& lv2() noexcept { return lv2_; }
    const Lv2HostService& lv2() const noexcept { return lv2_; }

    const std::string& pluginsDir() const noexcept { return clap_.pluginsDir(); }
    void rescan();
    bool loadZynCatalog(const juce::File& catalogJson, const juce::File& pagesJson = {});
    const std::vector<UnifiedPluginEntry>& catalogue() const noexcept { return unifiedCatalogue_; }

    // Pitfall #7 / INV-LTG-09 pre-flight check before instantiation.
    engine::DspBudgetError validateBudget(const core::model::PluginTrack& spec, bool inRackCell = false,
                                          bool isPolyphonic = true) const noexcept;
    engine::DspBudgetError lastBudgetError() const noexcept { return lastBudgetError_; }
    int activePluginCount() const noexcept;

    // Scene/track/slot operations across all 3 backends.
    bool mount(int scene0, int track0, const core::model::PluginTrack& spec, bool inRackCell = false);
    bool mountEffect(int scene0, int slot, const core::model::PluginTrack& spec);
    bool mountMidiFx(int scene0, int track0, int unit, std::string_view uri);
    void setTrackSidechain(int scene0, int track0, int sourceTrack);
    void setEffectSidechain(int scene0, int slot, int sourceTrack);
    void unmount(int scene0, int track0);
    void unmountEffect(int scene0, int slot);
    void unmountAll();
    void detachFromEngine() noexcept;

    core::audio::PluginAudioNode* mountedNode(int scene0, int track0) const noexcept;
    core::audio::PluginAudioNode* mountedEffectNode(int scene0, int slot) const noexcept;
    core::audio::PluginAudioNode* mountedMidiFxNode(int scene0, int track0, int unit) const noexcept;
    const core::model::PluginTrack& mountedSpec(int scene0, int track0,
                                                std::optional<int> effectSlot = {}) const noexcept;

    std::string loadedBackend(int scene0, int track0, std::optional<int> effectSlot = {}) const noexcept;
    std::string loadedName(int scene0, int track0, std::optional<int> effectSlot = {}) const noexcept;
    std::string loadedVendor(int scene0, int track0, std::optional<int> effectSlot = {}) const noexcept;
    std::string loadedId(int scene0, int track0, std::optional<int> effectSlot = {}) const noexcept;
    std::string loadedPath(int scene0, int track0, std::optional<int> effectSlot = {}) const noexcept;

    bool bypass(int scene0, int track0, std::optional<int> effectSlot = {}) const noexcept;
    void setBypass(int scene0, int track0, bool on, std::optional<int> effectSlot = {});

    int pageCount(int scene0, int track0, std::optional<int> effectSlot = {}) const noexcept;
    int currentPage(int scene0, int track0, std::optional<int> effectSlot = {}) const noexcept;
    void setPage(int scene0, int track0, int page, std::optional<int> effectSlot = {}) noexcept;
    bool readKnobs(int scene0, int track0, std::array<UnifiedKnobReadout, 6>& out, char outTab[24],
                   std::optional<int> effectSlot = {}) const noexcept;
    bool turnKnob(int scene0, int track0, int col0, int detents, bool fine,
                  std::optional<int> effectSlot = {}) noexcept;
    bool pushKnob(int scene0, int track0, int col0, std::optional<int> effectSlot = {}) noexcept;

    std::string saveStateBase64(int scene0, int track0, std::optional<int> effectSlot = {}) const;
    bool recallPreset(int scene0, int track0, std::optional<int> effectSlot, const core::model::PluginTrack& spec);

    bool moveTrackPlugins(const core::TrackSwap& swap);
    void syncFromProject(const core::model::Project& project);
    void syncChanges(const core::ChangeSet& changes, const core::model::Project& project);
    void snapshotStates(core::model::Project& project) const;
    void pollMainThread();

    std::uint32_t changes() const noexcept;
    void bumpChanges() noexcept { ++changes_; }

private:
    struct NativeSlot
    {
        core::audio::PluginAudioNode* node = nullptr;
        core::model::PluginTrack spec{};
    };

    static std::size_t idx(int scene0, int track0) noexcept
    {
        return static_cast<std::size_t>(scene0 & 15) * 16 + static_cast<std::size_t>(track0 & 15);
    }

    void rebuildCatalogue();
    engine::DspBudgetError validateBudgetForSlot(const core::model::PluginTrack& spec, bool inRackCell,
                                                 bool isPolyphonic, bool replacingOccupiedSlot) const noexcept;
    bool mountNative(int scene0, int track0, std::optional<int> effectSlot, const core::model::PluginTrack& spec);
    void clearNative(int scene0, int track0, std::optional<int> effectSlot);
    void syncNativeTrack(const core::model::Project& project, int s, int t, bool fresh);
    void syncNativeEffect(const core::model::Project& project, int s, int slot, bool fresh);
    void syncTrackSlot(const core::model::Project& project, int s, int t, bool fresh);
    void syncEffectSlot(const core::model::Project& project, int s, int slot, bool fresh);
    void postSidechainSwap(engine::SwapSlot slot, int sourceTrack);

    engine::EngineBridge* bridge_;
    PluginCoordinatorConfig config_;
    ClapHostService clap_;
    Lv2HostService lv2_;

    std::array<NativeSlot, 256> nativeTracks_{};
    std::vector<NativeSlot> nativeEffects_ = std::vector<NativeSlot>(16 * engine::kPluginFxSlots);
    std::array<int, 256> trackSidechain_{};
    std::vector<int> fxSidechain_ = std::vector<int>(16 * engine::kPluginFxSlots, -1);

    std::vector<UnifiedPluginEntry> unifiedCatalogue_;
    mutable engine::DspBudgetError lastBudgetError_ = engine::DspBudgetError::Ok;
    std::uint32_t changes_ = 0;
};
} // namespace services::plugin
