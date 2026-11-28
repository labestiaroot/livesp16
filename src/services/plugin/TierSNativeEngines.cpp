#include "services/plugin/TierSNativeEngines.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

// Opaque C++ DSP bridge implemented in src/engine/synth/* and src/engine/fx/airwindows/*
// so services/plugin/ never violates module-layout include boundaries (tools/check-deps.py).
namespace engine::synth
{
class Acid303Engine;
class MacroOscEngine;
class DrumSynth808909Engine;

namespace detail
{
Acid303Engine* createAcid303(double sampleRate);
void destroyAcid303(Acid303Engine*) noexcept;
void resetAcid303(Acid303Engine*) noexcept;
void acid303NoteOn(Acid303Engine*, int frame, int note, float velocity) noexcept;
void acid303NoteOff(Acid303Engine*, int frame, int note) noexcept;
void acid303AllNotesOff(Acid303Engine*, int frame) noexcept;
void acid303SetParam(Acid303Engine*, int index, float value) noexcept;
bool acid303Process(Acid303Engine*, double sampleRate, int frames, float* outL, float* outR) noexcept;
bool acid303Active(const Acid303Engine*) noexcept;

MacroOscEngine* createMacroOsc(double sampleRate);
void destroyMacroOsc(MacroOscEngine*) noexcept;
void resetMacroOsc(MacroOscEngine*) noexcept;
void macroOscNoteOn(MacroOscEngine*, int frame, int note, float velocity) noexcept;
void macroOscNoteOff(MacroOscEngine*, int frame, int note) noexcept;
void macroOscAllNotesOff(MacroOscEngine*, int frame) noexcept;
void macroOscSetParam(MacroOscEngine*, int index, float value) noexcept;
bool macroOscProcess(MacroOscEngine*, double sampleRate, int frames, float* outL, float* outR) noexcept;
bool macroOscActive(const MacroOscEngine*) noexcept;

DrumSynth808909Engine* createDrumSynth(double sampleRate);
void destroyDrumSynth(DrumSynth808909Engine*) noexcept;
void resetDrumSynth(DrumSynth808909Engine*) noexcept;
void drumSynthNoteOn(DrumSynth808909Engine*, int frame, int note, float velocity) noexcept;
void drumSynthNoteOff(DrumSynth808909Engine*, int frame, int note) noexcept;
void drumSynthAllNotesOff(DrumSynth808909Engine*, int frame) noexcept;
void drumSynthSetParam(DrumSynth808909Engine*, int index, float value) noexcept;
bool drumSynthProcess(DrumSynth808909Engine*, double sampleRate, int frames, float* outL, float* outR) noexcept;
bool drumSynthActive(const DrumSynth808909Engine*) noexcept;
} // namespace detail
} // namespace engine::synth

namespace engine::fx::airwindows
{
class AirwindowsCoreFx;

namespace detail
{
AirwindowsCoreFx* createAirwindowsFx(double sampleRate);
void destroyAirwindowsFx(AirwindowsCoreFx*) noexcept;
void resetAirwindowsFx(AirwindowsCoreFx*) noexcept;
void airwindowsSetParam(AirwindowsCoreFx*, int index, float value) noexcept;
void airwindowsProcessEffect(AirwindowsCoreFx*, float* left, float* right, int frames) noexcept;
} // namespace detail
} // namespace engine::fx::airwindows

namespace services::plugin
{
namespace
{
std::atomic<SoundFontNodeFactory> gFluidSynthHook{nullptr};
std::atomic<SoundFontNodeFactory> gSfizzHook{nullptr};

class Acid303Node final : public TierSParamNodeBase
{
public:
    explicit Acid303Node(double sampleRate) : dsp_(engine::synth::detail::createAcid303(sampleRate)) {}
    ~Acid303Node() override { engine::synth::detail::destroyAcid303(dsp_); }

    void noteOn(int frame, int note, float velocity) noexcept override
    {
        engine::synth::detail::acid303NoteOn(dsp_, frame, note, velocity);
    }
    void noteOff(int frame, int note) noexcept override { engine::synth::detail::acid303NoteOff(dsp_, frame, note); }
    void allNotesOff(int frame) noexcept override { engine::synth::detail::acid303AllNotesOff(dsp_, frame); }
    bool process(const core::audio::PluginProcessContext& ctx, float* outL, float* outR) noexcept override
    {
        drainParamQueue([this](int idx, float val) noexcept
                        { engine::synth::detail::acid303SetParam(dsp_, idx, val); });
        if (bypassed())
            return false;
        return engine::synth::detail::acid303Process(dsp_, ctx.sampleRate, ctx.frames, outL, outR);
    }
    bool active() const noexcept override { return ! bypassed() && engine::synth::detail::acid303Active(dsp_); }
    int cpuTierHint() const noexcept override { return 0; }
    bool allowInRack64() const noexcept override { return true; }
    bool isPolyphonic() const noexcept override { return false; }

private:
    engine::synth::Acid303Engine* dsp_ = nullptr;
};

class MacroOscNode final : public TierSParamNodeBase
{
public:
    explicit MacroOscNode(double sampleRate) : dsp_(engine::synth::detail::createMacroOsc(sampleRate)) {}
    ~MacroOscNode() override { engine::synth::detail::destroyMacroOsc(dsp_); }

    void noteOn(int frame, int note, float velocity) noexcept override
    {
        engine::synth::detail::macroOscNoteOn(dsp_, frame, note, velocity);
    }
    void noteOff(int frame, int note) noexcept override { engine::synth::detail::macroOscNoteOff(dsp_, frame, note); }
    void allNotesOff(int frame) noexcept override { engine::synth::detail::macroOscAllNotesOff(dsp_, frame); }
    bool process(const core::audio::PluginProcessContext& ctx, float* outL, float* outR) noexcept override
    {
        drainParamQueue([this](int idx, float val) noexcept
                        { engine::synth::detail::macroOscSetParam(dsp_, idx, val); });
        if (bypassed())
            return false;
        return engine::synth::detail::macroOscProcess(dsp_, ctx.sampleRate, ctx.frames, outL, outR);
    }
    bool active() const noexcept override { return ! bypassed() && engine::synth::detail::macroOscActive(dsp_); }
    int cpuTierHint() const noexcept override { return 0; }
    bool allowInRack64() const noexcept override { return false; }
    bool isPolyphonic() const noexcept override { return true; }

private:
    engine::synth::MacroOscEngine* dsp_ = nullptr;
};

class DrumSynth808909Node final : public TierSParamNodeBase
{
public:
    explicit DrumSynth808909Node(double sampleRate) : dsp_(engine::synth::detail::createDrumSynth(sampleRate)) {}
    ~DrumSynth808909Node() override { engine::synth::detail::destroyDrumSynth(dsp_); }

    void noteOn(int frame, int note, float velocity) noexcept override
    {
        engine::synth::detail::drumSynthNoteOn(dsp_, frame, note, velocity);
    }
    void noteOff(int frame, int note) noexcept override { engine::synth::detail::drumSynthNoteOff(dsp_, frame, note); }
    void allNotesOff(int frame) noexcept override { engine::synth::detail::drumSynthAllNotesOff(dsp_, frame); }
    bool process(const core::audio::PluginProcessContext& ctx, float* outL, float* outR) noexcept override
    {
        drainParamQueue([this](int idx, float val) noexcept
                        { engine::synth::detail::drumSynthSetParam(dsp_, idx, val); });
        if (bypassed())
            return false;
        return engine::synth::detail::drumSynthProcess(dsp_, ctx.sampleRate, ctx.frames, outL, outR);
    }
    bool active() const noexcept override { return ! bypassed() && engine::synth::detail::drumSynthActive(dsp_); }
    int cpuTierHint() const noexcept override { return 0; }
    bool allowInRack64() const noexcept override { return true; }
    bool isPolyphonic() const noexcept override { return true; }

private:
    engine::synth::DrumSynth808909Engine* dsp_ = nullptr;
};

class AirwindowsCoreFxNode final : public TierSParamNodeBase
{
public:
    explicit AirwindowsCoreFxNode(double sampleRate)
        : dsp_(engine::fx::airwindows::detail::createAirwindowsFx(sampleRate))
    {
    }
    ~AirwindowsCoreFxNode() override { engine::fx::airwindows::detail::destroyAirwindowsFx(dsp_); }

    void noteOn(int, int, float) noexcept override {}
    void noteOff(int, int) noexcept override {}
    void allNotesOff(int) noexcept override {}

    bool process(const core::audio::PluginProcessContext&, float*, float*) noexcept override
    {
        return false; // insert / bus effect: audio processed via processEffect()
    }

    void resetEffect() noexcept override { engine::fx::airwindows::detail::resetAirwindowsFx(dsp_); }
    int effectLatency() const noexcept override { return 0; }

    void processEffect(const core::audio::PluginProcessContext& ctx, float* left, float* right) noexcept override
    {
        drainParamQueue([this](int idx, float val) noexcept
                        { engine::fx::airwindows::detail::airwindowsSetParam(dsp_, idx, val); });
        if (bypassed() || left == nullptr || right == nullptr || ctx.frames <= 0)
            return;
        engine::fx::airwindows::detail::airwindowsProcessEffect(dsp_, left, right, ctx.frames);
    }

    bool active() const noexcept override { return ! bypassed(); }
    int cpuTierHint() const noexcept override { return 0; }
    bool allowInRack64() const noexcept override { return true; }
    bool isPolyphonic() const noexcept override { return false; }

private:
    engine::fx::airwindows::AirwindowsCoreFx* dsp_ = nullptr;
};
} // namespace

void TierSParamNodeBase::setParamValue(int index, float value) noexcept
{
    const std::size_t head = paramHead_.load(std::memory_order_relaxed);
    const std::size_t next = (head + 1) % kParamQueueSize;
    if (next == paramTail_.load(std::memory_order_acquire))
        return;
    paramQueue_[head] = {index, value};
    paramHead_.store(next, std::memory_order_release);
}

SoundFontProcessorConfig SoundFontProcessorConfig::sanitized() const noexcept
{
    SoundFontProcessorConfig out = *this;
    out.preloadSizeBytes = std::clamp(preloadSizeBytes, kMinPreloadBytes, kMaxPreloadBytes);
    out.maxVoices = std::clamp(maxVoices, 1, kMaxVoicesLimit);
    out.sampleRate = (sampleRate > 8000.0 && std::isfinite(sampleRate)) ? sampleRate : 44100.0;
    // Enforce zero libjack / libasound / Tk / X11 policy unconditionally.
    out.disableAudioDriver = true;
    out.disableMidiDriver = true;
    out.headlessNoGui = true;
    return out;
}

void registerFluidSynthHook(SoundFontNodeFactory factory) noexcept
{
    gFluidSynthHook.store(factory, std::memory_order_release);
}

void registerSfizzHook(SoundFontNodeFactory factory) noexcept
{
    gSfizzHook.store(factory, std::memory_order_release);
}

bool hasFluidSynthHook() noexcept
{
    return gFluidSynthHook.load(std::memory_order_acquire) != nullptr;
}
bool hasSfizzHook() noexcept
{
    return gSfizzHook.load(std::memory_order_acquire) != nullptr;
}

const std::vector<TierSEngineDescriptor>& tierSNativeCatalogue()
{
    static const std::vector<TierSEngineDescriptor> kCatalogue = {
        {TierSEngineId::Acid303, "native.acid303", "Acid 303 Bass", false, false, engine::PluginCpuTier::S, true, 1,
         4.5},
        {TierSEngineId::MacroOsc, "native.macroosc", "Macro Osc Synth", false, true, engine::PluginCpuTier::S, false, 8,
         9.5},
        {TierSEngineId::DrumSynth808909, "native.drumsynth808909", "Drum Synth 808/909", false, true,
         engine::PluginCpuTier::S, true, 16, 11.0},
        {TierSEngineId::AirwindowsCoreFx, "native.airwindows", "Airwindows Core FX", true, false,
         engine::PluginCpuTier::S, true, 0, 6.0},
        {TierSEngineId::FluidSynth, "native.fluidsynth", "FluidSynth SF2 Hook", false, true, engine::PluginCpuTier::S,
         false, 32, 14.0},
        {TierSEngineId::Sfizz, "native.sfizz", "Sfizz SFZ Hook", false, true, engine::PluginCpuTier::S, false, 32,
         16.0},
    };
    return kCatalogue;
}

const TierSEngineDescriptor* findTierSEngine(std::string_view slug) noexcept
{
    for (const auto& entry : tierSNativeCatalogue())
        if (entry.slug == slug)
            return &entry;
    return nullptr;
}

std::unique_ptr<core::audio::PluginAudioNode> createTierSNativeNode(TierSEngineId id, double sampleRate,
                                                                    std::string_view)
{
    switch (id)
    {
    case TierSEngineId::Acid303:
        return std::make_unique<Acid303Node>(sampleRate);
    case TierSEngineId::MacroOsc:
        return std::make_unique<MacroOscNode>(sampleRate);
    case TierSEngineId::DrumSynth808909:
        return std::make_unique<DrumSynth808909Node>(sampleRate);
    case TierSEngineId::AirwindowsCoreFx:
        return std::make_unique<AirwindowsCoreFxNode>(sampleRate);
    case TierSEngineId::FluidSynth:
    {
        std::string err;
        return createFluidSynthProcessorNode({}, err);
    }
    case TierSEngineId::Sfizz:
    {
        std::string err;
        return createSfizzProcessorNode({}, err);
    }
    }
    return nullptr;
}

std::unique_ptr<core::audio::PluginAudioNode> createFluidSynthProcessorNode(const SoundFontProcessorConfig& cfg,
                                                                            std::string& errorOut)
{
    const auto safeCfg = cfg.sanitized();
    if (! safeCfg.isHeadlessSafe())
    {
        errorOut = "FluidSynthProcessor rejected unsafe audio/GUI driver config";
        return nullptr;
    }
    auto factory = gFluidSynthHook.load(std::memory_order_acquire);
    if (factory == nullptr)
    {
        errorOut = "FluidSynthProcessor hook not registered (built without libfluidsynth)";
        return nullptr;
    }
    return factory(safeCfg, errorOut);
}

std::unique_ptr<core::audio::PluginAudioNode> createSfizzProcessorNode(const SoundFontProcessorConfig& cfg,
                                                                       std::string& errorOut)
{
    const auto safeCfg = cfg.sanitized();
    if (! safeCfg.isHeadlessSafe())
    {
        errorOut = "SfizzProcessor rejected unsafe audio/GUI driver config";
        return nullptr;
    }
    auto factory = gSfizzHook.load(std::memory_order_acquire);
    if (factory == nullptr)
    {
        errorOut = "SfizzProcessor hook not registered (built without libsfizz)";
        return nullptr;
    }
    return factory(safeCfg, errorOut);
}
} // namespace services::plugin
