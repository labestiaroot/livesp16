// In-process Tier S native synth/FX adapters implementing core::audio::PluginAudioNode,
// plus configurable headless SoundFont hooks (FluidSynthProcessor / SfizzProcessor).
//
// Invariants:
//   - Audio thread methods are strictly real-time safe (noexcept, zero alloc, zero lock, zero I/O).
//   - SoundFont hooks enforce preload_size in [16 KiB, 32 KiB], <= 32 voices, and zero
//     libjack / libasound / Tk / X11 runtime dependencies (audio/MIDI drivers disabled).
#pragma once

#include "core/audio/PluginNode.h"
#include "engine/EngineApi.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace services::plugin
{
enum class TierSEngineId : std::uint8_t
{
    Acid303 = 0,
    MacroOsc = 1,
    DrumSynth808909 = 2,
    AirwindowsCoreFx = 3,
    FluidSynth = 4,
    Sfizz = 5
};

struct TierSEngineDescriptor
{
    TierSEngineId id = TierSEngineId::Acid303;
    std::string_view slug;
    std::string_view name;
    bool isEffect = false;
    bool isPolyphonic = false;
    engine::PluginCpuTier cpuTier = engine::PluginCpuTier::S;
    bool allowInRack64 = false;
    int maxVoices = 1;
    double estimatedPeakCpuPercentA9 = 5.0;
};

struct SoundFontProcessorConfig
{
    static constexpr std::size_t kMinPreloadBytes = 16u * 1024u;
    static constexpr std::size_t kMaxPreloadBytes = 32u * 1024u;
    static constexpr std::size_t kDefaultPreloadBytes = 24u * 1024u;
    static constexpr int kMaxVoicesLimit = 32;

    std::string assetPath{};
    std::size_t preloadSizeBytes = kDefaultPreloadBytes; // clamped to [16 KiB, 32 KiB]
    int maxVoices = kMaxVoicesLimit;                     // clamped to [1, 32]
    double sampleRate = 44100.0;
    bool disableAudioDriver = true; // must remain true: zero libjack / libasound
    bool disableMidiDriver = true;  // must remain true: zero ALSA seq / JACK MIDI
    bool headlessNoGui = true;      // must remain true: zero Tk / X11 / Qt / GTK

    SoundFontProcessorConfig sanitized() const noexcept;
    bool isHeadlessSafe() const noexcept
    {
        return disableAudioDriver && disableMidiDriver && headlessNoGui && preloadSizeBytes >= kMinPreloadBytes &&
               preloadSizeBytes <= kMaxPreloadBytes && maxVoices >= 1 && maxVoices <= kMaxVoicesLimit;
    }
};

using SoundFontNodeFactory = std::unique_ptr<core::audio::PluginAudioNode> (*)(const SoundFontProcessorConfig&,
                                                                               std::string& errorOut);

// Optional message-thread registration for FluidSynthProcessor / SfizzProcessor libraries
// when built with SF2/SFZ support (no-op fallback returns nullptr cleanly when unlinked).
void registerFluidSynthHook(SoundFontNodeFactory factory) noexcept;
void registerSfizzHook(SoundFontNodeFactory factory) noexcept;
bool hasFluidSynthHook() noexcept;
bool hasSfizzHook() noexcept;
bool isTierSEngineAvailable(TierSEngineId id) noexcept;

// Returns static metadata catalogue for all Tier S native engines & configurable SoundFont hooks.
const std::vector<TierSEngineDescriptor>& tierSNativeCatalogue();
const TierSEngineDescriptor* findTierSEngine(std::string_view slug) noexcept;

// Message-thread factory for native Tier S synth/FX nodes implementing core::audio::PluginAudioNode.
std::unique_ptr<core::audio::PluginAudioNode> createTierSNativeNode(TierSEngineId id, double sampleRate,
                                                                    std::string_view initialPreset = {});

std::unique_ptr<core::audio::PluginAudioNode> createFluidSynthProcessorNode(const SoundFontProcessorConfig& cfg,
                                                                            std::string& errorOut);

std::unique_ptr<core::audio::PluginAudioNode> createSfizzProcessorNode(const SoundFontProcessorConfig& cfg,
                                                                       std::string& errorOut);

// Static parameter descriptor for Tier S native DSP engines (used by message-thread UI readouts).
struct TierSParamSpec
{
    const char* label = "";
    const char* group = "MAIN";
    float minValue = 0.0f;
    float maxValue = 1.0f;
    float defaultValue = 0.0f;
    bool stepped = false;
    const char* unit = "";
    const char* const* valueNames = nullptr;
    int valueNameCount = 0;
};

// Helper base with lock-free SPSC parameter queue (message thread -> audio thread).
class TierSParamNodeBase : public core::audio::PluginAudioNode
{
public:
    static constexpr std::size_t kParamQueueSize = 128;
    static constexpr int kMaxParams = 16;

    void setParamValue(int index, float value) noexcept;
    void setBypassed(bool bypassed) noexcept { bypassed_.store(bypassed, std::memory_order_release); }
    bool bypassed() const noexcept { return bypassed_.load(std::memory_order_acquire); }

    TierSEngineId engineId() const noexcept { return engineId_; }
    std::string_view engineSlug() const noexcept { return slug_; }
    std::string_view engineName() const noexcept { return displayName_; }

    int paramCount() const noexcept { return paramCount_; }
    int pageCount() const noexcept { return paramCount_ > 0 ? (paramCount_ + 5) / 6 : 1; }
    int currentPage() const noexcept { return page_; }
    void setPage(int page) noexcept;

    const TierSParamSpec* paramSpec(int index) const noexcept;
    float paramValue(int index) const noexcept;
    float paramNorm(int index) const noexcept;
    void formatParamValue(int index, char* out, std::size_t outSize) const noexcept;
    bool turnKnob(int col0, int detents, bool fine) noexcept;
    bool pushKnob(int col0) noexcept;

protected:
    struct ParamEv
    {
        int index = 0;
        float value = 0.0f;
    };

    void initParams(TierSEngineId id, std::string_view slug, std::string_view displayName, const TierSParamSpec* specs,
                    int count) noexcept;

    template <typename Fn> void drainParamQueue(Fn&& applyFn) noexcept
    {
        std::size_t tail = paramTail_.load(std::memory_order_relaxed);
        const std::size_t head = paramHead_.load(std::memory_order_acquire);
        while (tail != head)
        {
            const ParamEv ev = paramQueue_[tail];
            tail = (tail + 1) % kParamQueueSize;
            applyFn(ev.index, ev.value);
        }
        paramTail_.store(tail, std::memory_order_release);
    }

    std::atomic<bool> bypassed_{false};

private:
    TierSEngineId engineId_ = TierSEngineId::Acid303;
    std::string_view slug_{};
    std::string_view displayName_{};
    const TierSParamSpec* paramSpecs_ = nullptr;
    int paramCount_ = 0;
    int page_ = 0;
    std::array<float, kMaxParams> paramValues_{};
    std::array<ParamEv, kParamQueueSize> paramQueue_{};
    std::atomic<std::size_t> paramHead_{0};
    std::atomic<std::size_t> paramTail_{0};
};
} // namespace services::plugin
