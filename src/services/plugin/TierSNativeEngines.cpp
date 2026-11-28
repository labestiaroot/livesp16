#include "services/plugin/TierSNativeEngines.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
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

constexpr const char* kAcidWaves[] = {"SAW", "SQR"};
constexpr TierSParamSpec kAcid303Specs[] = {
    {"WAVE", "ACID 303", 0.0f, 1.0f, 0.0f, true, "", kAcidWaves, 2},
    {"CUTOFF", "ACID 303", 0.0f, 1.0f, 0.35f, false, "%", nullptr, 0},
    {"RESO", "ACID 303", 0.0f, 1.0f, 0.55f, false, "%", nullptr, 0},
    {"ENV MOD", "ACID 303", 0.0f, 1.0f, 0.65f, false, "%", nullptr, 0},
    {"DECAY", "ACID 303", 0.0f, 1.0f, 0.45f, false, "%", nullptr, 0},
    {"ACCENT", "ACID 303", 0.0f, 1.0f, 0.50f, false, "%", nullptr, 0},
    {"SLIDE", "ACID OUT", 0.005f, 0.250f, 0.060f, false, "ms", nullptr, 0},
    {"DRIVE", "ACID OUT", 0.0f, 1.0f, 0.20f, false, "%", nullptr, 0},
    {"LEVEL", "ACID OUT", 0.0f, 1.0f, 0.80f, false, "%", nullptr, 0},
};

constexpr const char* kMacroModels[] = {"VA", "FM 2OP", "FOLD", "CHORD", "PERC"};
constexpr TierSParamSpec kMacroOscSpecs[] = {
    {"MODEL", "MACRO OSC", 0.0f, 4.0f, 0.0f, true, "", kMacroModels, 5},
    {"HARMON", "MACRO OSC", 0.0f, 1.0f, 0.35f, false, "%", nullptr, 0},
    {"TIMBRE", "MACRO OSC", 0.0f, 1.0f, 0.50f, false, "%", nullptr, 0},
    {"MORPH", "MACRO OSC", 0.0f, 1.0f, 0.40f, false, "%", nullptr, 0},
    {"CUTOFF", "MACRO OSC", 0.0f, 1.0f, 0.85f, false, "%", nullptr, 0},
    {"RESO", "MACRO OSC", 0.0f, 1.0f, 0.20f, false, "%", nullptr, 0},
    {"ATTACK", "MACRO ENV", 0.0f, 1.0f, 0.02f, false, "%", nullptr, 0},
    {"DECAY", "MACRO ENV", 0.0f, 1.0f, 0.45f, false, "%", nullptr, 0},
    {"LEVEL", "MACRO ENV", 0.0f, 1.0f, 0.75f, false, "%", nullptr, 0},
};

constexpr TierSParamSpec kDrumSynthSpecs[] = {
    {"KICK TN", "DRUM 808", 0.0f, 1.0f, 0.35f, false, "%", nullptr, 0},
    {"KICK DC", "DRUM 808", 0.0f, 1.0f, 0.45f, false, "%", nullptr, 0},
    {"SNAR TN", "DRUM 808", 0.0f, 1.0f, 0.50f, false, "%", nullptr, 0},
    {"SNAR DC", "DRUM 808", 0.0f, 1.0f, 0.40f, false, "%", nullptr, 0},
    {"HAT DC", "DRUM 808", 0.0f, 1.0f, 0.30f, false, "%", nullptr, 0},
    {"DRIVE", "DRUM 808", 0.0f, 1.0f, 0.15f, false, "%", nullptr, 0},
    {"LEVEL", "DRUM OUT", 0.0f, 1.0f, 0.85f, false, "%", nullptr, 0},
};

constexpr const char* kAirwindowsModes[] = {"TAPE", "COMP", "VERB", "CLIP", "STRIP"};
constexpr TierSParamSpec kAirwindowsSpecs[] = {
    {"MODE", "AIRWIN FX", 0.0f, 4.0f, 4.0f, true, "", kAirwindowsModes, 5},
    {"DRIVE", "AIRWIN FX", 0.0f, 1.0f, 0.25f, false, "%", nullptr, 0},
    {"BUMP", "AIRWIN FX", 0.0f, 1.0f, 0.15f, false, "%", nullptr, 0},
    {"COMP", "AIRWIN FX", 0.0f, 1.0f, 0.30f, false, "%", nullptr, 0},
    {"SPEED", "AIRWIN FX", 0.0f, 1.0f, 0.45f, false, "%", nullptr, 0},
    {"REVERB", "AIRWIN FX", 0.0f, 1.0f, 0.00f, false, "%", nullptr, 0},
    {"SIZE", "AIRWIN SP", 0.0f, 1.0f, 0.55f, false, "%", nullptr, 0},
    {"DAMP", "AIRWIN SP", 0.0f, 1.0f, 0.35f, false, "%", nullptr, 0},
    {"CEIL", "AIRWIN SP", 0.1f, 1.0f, 0.96f, false, "%", nullptr, 0},
    {"TRIM", "AIRWIN SP", 0.0f, 2.0f, 1.00f, false, "x", nullptr, 0},
};

class Acid303Node final : public TierSParamNodeBase
{
public:
    explicit Acid303Node(double sampleRate) : dsp_(engine::synth::detail::createAcid303(sampleRate))
    {
        initParams(TierSEngineId::Acid303, "native.acid303", "Acid 303 Bass", kAcid303Specs,
                   static_cast<int>(std::size(kAcid303Specs)));
    }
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
    explicit MacroOscNode(double sampleRate) : dsp_(engine::synth::detail::createMacroOsc(sampleRate))
    {
        initParams(TierSEngineId::MacroOsc, "native.macroosc", "Macro Osc Synth", kMacroOscSpecs,
                   static_cast<int>(std::size(kMacroOscSpecs)));
    }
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
    explicit DrumSynth808909Node(double sampleRate) : dsp_(engine::synth::detail::createDrumSynth(sampleRate))
    {
        initParams(TierSEngineId::DrumSynth808909, "native.drumsynth808909", "Drum Synth 808/909", kDrumSynthSpecs,
                   static_cast<int>(std::size(kDrumSynthSpecs)));
    }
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
        initParams(TierSEngineId::AirwindowsCoreFx, "native.airwindows", "Airwindows Core FX", kAirwindowsSpecs,
                   static_cast<int>(std::size(kAirwindowsSpecs)));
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

void TierSParamNodeBase::initParams(TierSEngineId id, std::string_view slug, std::string_view displayName,
                                    const TierSParamSpec* specs, int count) noexcept
{
    engineId_ = id;
    slug_ = slug;
    displayName_ = displayName;
    paramSpecs_ = specs;
    paramCount_ = std::clamp(count, 0, kMaxParams);
    page_ = 0;
    paramValues_.fill(0.0f);
    for (int i = 0; i < paramCount_; ++i)
        paramValues_[static_cast<std::size_t>(i)] = specs[i].defaultValue;
}

void TierSParamNodeBase::setPage(int page) noexcept
{
    const int pages = pageCount();
    page_ = std::clamp(page, 0, std::max(0, pages - 1));
}

const TierSParamSpec* TierSParamNodeBase::paramSpec(int index) const noexcept
{
    if (paramSpecs_ == nullptr || index < 0 || index >= paramCount_)
        return nullptr;
    return &paramSpecs_[index];
}

float TierSParamNodeBase::paramValue(int index) const noexcept
{
    if (index < 0 || index >= paramCount_)
        return 0.0f;
    return paramValues_[static_cast<std::size_t>(index)];
}

float TierSParamNodeBase::paramNorm(int index) const noexcept
{
    const auto* sp = paramSpec(index);
    if (sp == nullptr)
        return 0.0f;
    const float span = sp->maxValue - sp->minValue;
    if (! (span > 0.0f))
        return 0.0f;
    return std::clamp((paramValues_[static_cast<std::size_t>(index)] - sp->minValue) / span, 0.0f, 1.0f);
}

void TierSParamNodeBase::formatParamValue(int index, char* out, std::size_t outSize) const noexcept
{
    if (out == nullptr || outSize == 0)
        return;
    out[0] = '\0';
    const auto* sp = paramSpec(index);
    if (sp == nullptr)
        return;
    const float v = paramValues_[static_cast<std::size_t>(index)];
    if (sp->stepped && sp->valueNames != nullptr && sp->valueNameCount > 0)
    {
        const int idx = std::clamp(static_cast<int>(std::lround(v)), 0, sp->valueNameCount - 1);
        std::snprintf(out, outSize, "%s", sp->valueNames[idx]);
        return;
    }
    if (std::strcmp(sp->unit, "%") == 0)
        std::snprintf(out, outSize, "%d%%", static_cast<int>(std::lround(v * 100.0f)));
    else if (std::strcmp(sp->unit, "ms") == 0)
        std::snprintf(out, outSize, "%d ms", static_cast<int>(std::lround(v * 1000.0f)));
    else if (std::strcmp(sp->unit, "x") == 0)
        std::snprintf(out, outSize, "%.2fx", static_cast<double>(v));
    else
        std::snprintf(out, outSize, "%.2f", static_cast<double>(v));
}

bool TierSParamNodeBase::turnKnob(int col0, int detents, bool fine) noexcept
{
    if (col0 < 0 || col0 >= 6 || detents == 0)
        return false;
    const int idx = page_ * 6 + col0;
    const auto* sp = paramSpec(idx);
    if (sp == nullptr)
        return false;
    float next = paramValues_[static_cast<std::size_t>(idx)];
    if (sp->stepped)
    {
        const int step = detents > 0 ? 1 : -1;
        next = std::clamp(std::round(next) + static_cast<float>(step), sp->minValue, sp->maxValue);
    }
    else
    {
        const float span = sp->maxValue - sp->minValue;
        const float delta = static_cast<float>(detents) * (fine ? 0.005f : 0.025f) * span;
        next = std::clamp(next + delta, sp->minValue, sp->maxValue);
    }
    setParamValue(idx, next);
    return true;
}

bool TierSParamNodeBase::pushKnob(int col0) noexcept
{
    if (col0 < 0 || col0 >= 6)
        return false;
    const int idx = page_ * 6 + col0;
    const auto* sp = paramSpec(idx);
    if (sp == nullptr)
        return false;
    if (sp->stepped && sp->maxValue - sp->minValue == 1.0f)
    {
        const float cur = std::round(paramValues_[static_cast<std::size_t>(idx)]);
        setParamValue(idx, cur > sp->minValue ? sp->minValue : sp->maxValue);
    }
    else
    {
        setParamValue(idx, sp->defaultValue);
    }
    return true;
}

void TierSParamNodeBase::setParamValue(int index, float value) noexcept
{
    if (index >= 0 && index < paramCount_)
    {
        const auto* sp = paramSpec(index);
        if (sp != nullptr && std::isfinite(value))
            value = std::clamp(value, sp->minValue, sp->maxValue);
        paramValues_[static_cast<std::size_t>(index)] = value;
    }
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

bool isTierSEngineAvailable(TierSEngineId id) noexcept
{
    switch (id)
    {
    case TierSEngineId::Acid303:
    case TierSEngineId::MacroOsc:
    case TierSEngineId::DrumSynth808909:
    case TierSEngineId::AirwindowsCoreFx:
        return true;
    case TierSEngineId::FluidSynth:
        return hasFluidSynthHook();
    case TierSEngineId::Sfizz:
        return hasSfizzHook();
    }
    return false;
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
