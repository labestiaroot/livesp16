// The display-only visual kinds of the EffectPanel's visual zone (screens/effects.md "Visual kinds", UID-834/835; v1
// ui/screens/effects/VisualModel.h): lfoCurve, eqCurve, filterCurve, delayTaps, decayCurve, meters, duckEnvelope,
// pitchSplice. Each kind is a renderer (makeFxVisual) drawn from a VisualModel in engineering units; the kind's
// VisualAdapter maps the six knob fractions (the descriptor's page order) to those units. Renderers recompute curves
// only when the model changes and append cached rectangles afterwards; live parts (meters, the duck dot) are cheap.
#pragma once

#include "gui/core/Layout.h"
#include "gui/core/Widget.h"
#include "viewmodel/FeedsView.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>

namespace gui::screens::fxvis
{
struct VisualModel
{
    std::uint32_t colour = 0; // ink: the track colour (insert) or accent (bus); 0 = accent
    float opacity = 1;        // 0.4 while the insert is bypassed (screens/effects.md "States")
    bool sync = false, bus = false, playing = false;

    // lfoCurve: cycles across the zone (free: 4 s window, sync: 4 bars), WIDTH as amplitude 0–1, R's PHASE offset 0–1
    float cycles = 4, depth = 0.8f, phase = 0.25f;
    double lfoStartMs = 0; // animation origin while playing

    // eqCurve: two or three bands; type = the FX-069 internal value
    // (LowShelving 0, HighShelving 1, Peaking 2, LowPass 3, HighPass 4)
    struct EqBand
    {
        std::uint8_t type = 2;
        float freqHz = 1000, gainDb = 0, q = 0.7f;
    };
    std::array<EqBand, 2> band{{{0, 120, -4.5f, 0.7f}, {1, 5000, 6, 0.7f}}};
    EqBand band3{};
    bool hasBand3 = false;
    std::uint8_t eqLowCutSlope = 0; // 0=off, 1=12 dB/oct, 2=24 dB/oct @ 80 Hz (StudioEq)

    // filterCurve: type 0 LPF, 1 HPF, 2 BPF, 3 OFF, 4 NOTCH (FX-069 UI values + AutoFilter NOTCH); slope 12 or 24
    // dB/Oct
    std::uint8_t filterType = 0, slopeDb = 12;
    float cutoffHz = 1000, filterGainDb = 0, resonance = 0.7f;

    // delayTaps: tap spacing as a fraction of the window (free 2 s, sync 1 bar), feedback 0–1, beat lines in the
    // window (sixteenths of a bar while synced, 0 = none), SPREAD 0–1 (bus: L/R taps alternate up/down)
    float tapFraction = 0.125f, feedback = 0.45f, spread = 0;
    int beatLines = 0;

    // decayCurve: PRE DELAY and TIME as fractions of the zone, DAMPING 0–1 (dims the tail)
    float preDelayFraction = 0.02f, lengthFraction = 0.75f, damping = 0.3f;

    // meters: TRANSFER (threshold 0–1 of the 128 lpx graph, ratio ≥ 1, soft knee), IN/OUT (stereo) and GR levels 0–1
    float threshold = 0.66f, ratio = 4;
    bool softKnee = false;
    std::array<float, 2> in{}, out{};
    float gainReduction = 0;

    // duckEnvelope: ATTACK/RELEASE as fractions of the graph width, curves −1…+1, DEPTH 0–1, the source track (1–16),
    // the live envelope 0–1 (dot position) and the last source trigger (chip flash)
    float attackFraction = 0.02f, releaseFraction = 0.2f, attackCurve = 0, releaseCurve = 0, duckDepth = 1;
    int sourceTrack = 1;
    float envelope = 0;
    double lastTriggerMs = -1e9;
    std::uint32_t sourceColour = 0;     // the source track's colour (0 = the slot ink)
    int sidechainKind = 0;              // model::BusKind (0=None, 1=Track, 2=Rack, 3=Send, 4=Master)
    int sidechainIndex = 0;             // 0..15
    int sidechainRack = -1;             // -1=host rack, 0..15=cross-rack
    std::uint8_t sidechainTap = 0;      // model::SidechainTap (0=PostFader, 1=PreFader, 2=PostInsert)
    int sourceRack = 1;                 // 1..16 (host rack for legacy SOURCE)
    std::array<char, 24> sourceLabel{}; // formatted universal SC or legacy Rxx Tyy label

    // pitchSplice (VINTAGE PITCH): the read clock's ratio (0.5 … 2) and its knob values, the added read delay, the
    // feedback −1 … +1 (negative = inverted phase), AGE 0 … 1, and live: the A/D LIMIT activity 0 … 1
    float pitchRatio = 1.4983071f, pitchDelayMs = 0, pitchFeedback = 0, pitchAge = 0.35f, limit = 0;
    int pitchSemis = 7, pitchCents = 0;

    // Live FFT spectrum overlay for eqCurve (32 log-spaced bins normalized 0..1).
    static constexpr int kSpectrumBins = 32;
    bool spectrumValid = false;
    std::array<float, kSpectrumBins> spectrum{};

    // Unified per-frame effect identity, non-owning telemetry snapshot, knob/option mirror and effect-specific state.
    std::string_view effect{};
    const viewmodel::FxTelemetrySnapshot* telemetry = nullptr;
    std::array<float, 6> knob01{};                // lint-ok: the six knob columns (base::kKnobs)
    std::array<std::string_view, 6> knobLabels{}; // lint-ok: the six knob columns (base::kKnobs)
    std::array<int, 4> options{-1, -1, -1, -1};
    int selectedBand = -1;
    int activeMacro = -1;
    bool sidechainEnabled = false;
    float mix = 1.0f;

    // AutoFilter modulation, Delay tone, Modulation feedback/spread.
    float envAmount = 0.0f;
    float lfoDepth = 0.0f;
    float delayTone01 = 0.7f;
    float modFeedback = 0.0f;

    // Distortion / Saturator.
    float drive = 0.0f, tone = 0.5f, bias = 0.5f, lowCut = 0.0f;

    // LoFi.
    float sampleRateRed = 0.0f, bitDepth = 1.0f, lofiCutoff = 1.0f, lofiRes = 0.0f;

    // Utility.
    float utilGain01 = 0.5f, utilWidth01 = 0.5f, utilPan01 = 0.5f;
};

// What a VisualAdapter gets (v1 EffectVisualInputs): the six knob positions (normalised 0–1 of the bound column, the
// step lock while a step is held; 0 for an empty column), up to four option values (descriptor option order, as the
// enum index; −1 = not registered), SYNC, the tempo, the live telemetry and the slot ink.
struct VisualInputs
{
    std::string_view effect{};
    std::array<float, 6> knob01{}; // lint-ok: the six knob columns (base::kKnobs)
    std::array<int, 4> options{-1, -1, -1, -1};
    bool sync = false, bus = false;
    double bpm = 120;
    std::uint32_t slotColour = 0;
    // Live (FxLiveView; all 0 when the slot is not metered).
    std::array<float, 2> in{}, out{}, telemetry{};
    double lastTriggerMs = -1e9;
    static constexpr int kSpectrumBins = VisualModel::kSpectrumBins;
    bool spectrumValid = false;
    std::array<float, kSpectrumBins> spectrum{};

    const viewmodel::FxTelemetrySnapshot* fxTelemetry = nullptr;
    std::array<std::string_view, 6> knobLabels{}; // lint-ok: the six knob columns (base::kKnobs)
    bool sidechainEnabled = false;
    int sidechainKind = 0;
    int sidechainIndex = 0;
    int sidechainRack = -1;
    std::uint8_t sidechainTap = 0;
    int activeRack = 1; // 1..16
    int selectedBand = -1;
    int activeMacro = -1;
};
using VisualAdapter = void (*)(const VisualInputs&, VisualModel& out) noexcept; // 0–1 → units, per kind

// A visual renderer: a widget whose model the EffectPanel sets before each build.
class FxVisual : public Widget
{
public:
    explicit FxVisual(RectF zone) noexcept : zone_(zone) {}
    RectF bounds() const noexcept override { return zone_; }
    // Applies a new model; returns true when the cached geometry was rebuilt (parameter change).
    virtual bool setModel(const VisualModel& m) = 0;
    const VisualModel& model() const noexcept { return model_; }
    virtual std::string_view kind() const noexcept = 0;

protected:
    RectF zone_;
    VisualModel model_{};
};

// Visual zone geometry (screens/effects.md "EffectPanel geometry": 1216 × 152 at x 32), centred between the option
// row's bottom (y 320) and the knob row's top (kKnobTop: the knobs sit 60 above the content bottom, r 36): y 352.
inline constexpr float kKnobY = layout::contentBottom - 60, kKnobR = 36, kKnobTop = kKnobY - kKnobR;
inline constexpr RectF kZone{32, (320 + kKnobTop - 152) / 2, 1216, 152};

// The renderer of a visual kind ("lfoCurve" …), null for "none", an empty kind or one without a renderer.
std::string_view resolveVisualKind(std::string_view effect, std::string_view descriptorVisual) noexcept;
std::unique_ptr<FxVisual> makeFxVisual(std::string_view kind, RectF zone = kZone);
// The kind's adapter (the reference effects' page order); never null.
VisualAdapter visualAdapter(std::string_view kind) noexcept;

// Per-kind factories (one file each, as v1's visuals/).
std::unique_ptr<FxVisual> makeLfoCurve(RectF);
std::unique_ptr<FxVisual> makeEqCurve(RectF);
std::unique_ptr<FxVisual> makeFilterCurve(RectF);
std::unique_ptr<FxVisual> makeDelayTaps(RectF);
std::unique_ptr<FxVisual> makeDecayCurve(RectF);
std::unique_ptr<FxVisual> makeMeters(RectF);
std::unique_ptr<FxVisual> makeDuckEnvelope(RectF);
std::unique_ptr<FxVisual> makePitchSplice(RectF);
std::unique_ptr<FxVisual> makeDistortionVisual(RectF);
std::unique_ptr<FxVisual> makeLofiVisual(RectF);
std::unique_ptr<FxVisual> makeUtilityVisual(RectF);
std::unique_ptr<FxVisual> makePluginVisual(RectF);
std::unique_ptr<FxVisual> makeGainTestVisual(RectF);
} // namespace gui::screens::fxvis
