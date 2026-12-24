// The visual kinds' adapters and the renderer factory (v1 visuals/DefaultAdapters.cpp and the "fxvisual.<kind>"
// widget registrations). Each adapter reads the knob fractions in the page order of the effect that introduced the
// kind (screens/effects.md "The 12 effects") and maps them to plausible units for the drawing.
#include "base/Limits.h"
#include "gui/screens/effects/visuals/VisualModel.h"
#include "gui/theme/Theme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui::screens::fxvis
{
namespace
{
float expMap(float v01, float lo, float hi) noexcept
{
    return lo * std::pow(hi / lo, std::clamp(v01, 0.0f, 1.0f));
}

void common(const VisualInputs& in, VisualModel& m) noexcept
{
    m.colour = in.slotColour;
    m.sync = in.sync;
    m.bus = in.bus;
    m.in = in.in;
    m.out = in.out;
    m.gainReduction = in.telemetry[0]; // Compressor::kTelGainReduction
    m.envelope = in.telemetry[0];      // Ducker::kTelEnvelope
    m.lastTriggerMs = in.lastTriggerMs;
    m.spectrumValid = in.spectrumValid;
    m.spectrum = in.spectrum;
    m.effect = in.effect;
    m.telemetry = in.fxTelemetry;
    m.knob01 = in.knob01;
    m.knobLabels = in.knobLabels;
    m.options = in.options;
    m.selectedBand = in.selectedBand;
    m.activeMacro = in.activeMacro;
    m.sidechainEnabled = in.sidechainEnabled;
    m.mix = 1.0f;
}

// RATE · WIDTH · PHASE · DELAY · (FEEDBACK) · MIX
void lfo(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    const float k = in.knob01[0];
    // free: 0.1…10 Hz over a 4 s window; sync: 16 … 1/16 beats per cycle over 4 bars (16 beats)
    m.cycles = in.sync ? 16.0f / expMap(1 - k, 1.0f / 16, 16) : 4 * expMap(k, 0.1f, 10);
    m.cycles = std::clamp(m.cycles, 0.25f, 48.0f);
    m.depth = in.knob01[1];
    m.phase = in.knob01[2] * 0.5f;
    m.modFeedback = std::clamp(in.effect == "chorus" ? in.knob01[2] : in.knob01[4], 0.0f, 1.0f);
    m.mix = std::clamp(in.knob01[5], 0.0f, 1.0f);
}

// eqCurve: 2 BAND EQ (B1 Q, B1 FREQ, B1 GAIN, B2 Q, B2 FREQ, B2 GAIN; BAND1 TYPE, BAND2 TYPE)
//       or STUDIO EQ (LOW GAIN, LOW FREQ, MID FREQ, MID GAIN, MID Q, HIGH GAIN; CH MODE, LOW CUT)
void eq(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    if (in.effect == "studioEq")
    {
        m.hasBand3 = true;
        m.eqLowCutSlope = static_cast<std::uint8_t>(std::clamp(in.options[1], 0, 2));
        m.band[0] = {0, expMap(in.knob01[1], 30.0f, 500.0f), (in.knob01[0] - 0.5f) * 36.0f, 0.7071f};
        m.band[1] = {2, expMap(in.knob01[2], 150.0f, 8000.0f), (in.knob01[3] - 0.5f) * 36.0f,
                     expMap(in.knob01[4], 0.3f, 10.0f)};
        m.band3 = {1, 4000.0f, (in.knob01[5] - 0.5f) * 36.0f, 0.7071f};
        return;
    }
    m.hasBand3 = false;
    m.eqLowCutSlope = 0;
    for (int b = 0; b < 2; ++b)
    {
        auto& band = m.band[static_cast<std::size_t>(b)];
        const int o = in.options[static_cast<std::size_t>(b)];
        band.type = static_cast<std::uint8_t>(o >= 0 && o <= 4 ? o : 2);
        band.q = expMap(in.knob01[static_cast<std::size_t>(3 * b)], 0.3f, 12);
        band.freqHz = expMap(in.knob01[static_cast<std::size_t>(3 * b + 1)], 20, 20000);
        band.gainDb = (in.knob01[static_cast<std::size_t>(3 * b + 2)] - 0.5f) * 36;
    }
}

// CUT OFF · GAIN · RESONANCE · GLIDE · — · MIX; options TYPE (LPF HPF BPF OFF), SLOPE (12, 24)
void filter(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.cutoffHz = expMap(in.knob01[0], 20, 20000);
    m.filterGainDb = (in.knob01[1] - 0.5f) * 24;
    m.resonance = 0.5f + in.knob01[2] * 9.5f;
    m.filterType = static_cast<std::uint8_t>(in.options[0] >= 0 && in.options[0] <= 3 ? in.options[0] : 0);
    m.slopeDb = in.options[1] == 1 ? 24 : 12;
    m.mix = std::clamp(in.knob01[5], 0.0f, 1.0f);
}

// CUTOFF · RESONANCE · DRIVE · ENV AMT · LFO RATE · MIX; options TOPOLOGY (LP12 HP12 BP12 NOTCH LADDER24), LFO, SYNC
void autoFilter(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.cutoffHz = expMap(in.knob01[0], 20, 20000);
    m.resonance = 0.5f + in.knob01[1] * 9.5f;
    m.filterGainDb = in.knob01[2] * 6.0f;
    m.drive = std::clamp(in.knob01[2], 0.0f, 1.0f);
    m.envAmount = std::clamp(in.knob01[3] * 2.0f - 1.0f, -1.0f, 1.0f);
    static constexpr float kLfoDepths[] = {0.0f, 0.25f, 0.60f, 0.50f, 0.50f};
    const int lfoMode = in.options[1];
    m.lfoDepth = (lfoMode >= 0 && lfoMode <= 4) ? kLfoDepths[lfoMode] : 0.0f;
    static constexpr std::uint8_t kFilterTypes[] = {0, 1, 2, 4, 0};
    const int topo = in.options[0];
    m.filterType = (topo >= 0 && topo <= 4) ? kFilterTypes[topo] : 0;
    m.slopeDb = (topo == 4) ? 24 : 12;
    m.mix = std::clamp(in.knob01[5], 0.0f, 1.0f);
}

// TIME · FEEDBACK · HI CUT / TONE · (LO CUT / MOD) · (SPREAD) · MIX
void delay(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.beatLines = in.sync ? 16 : 0;
    m.tapFraction = in.sync ? std::max(1.0f / 32, in.knob01[0] * 0.5f) : std::max(0.005f, in.knob01[0] * 0.5f);
    m.feedback = in.knob01[1];
    m.delayTone01 = std::clamp(in.knob01[2], 0.0f, 1.0f);
    m.spread = in.knob01[4];
    m.mix = std::clamp(in.knob01[5], 0.0f, 1.0f);
}

// PRE DELAY · ROOM SIZE · TIME · DAMPING · SPREAD · MIX
void decay(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.preDelayFraction = in.knob01[0] * 0.2f;
    m.lengthFraction = 0.1f + 0.9f * in.knob01[2];
    m.damping = in.knob01[3];
    m.spread = in.knob01[4];
    m.mix = std::clamp(in.knob01[5], 0.0f, 1.0f);
}

// DECAY · PRE DELAY · DAMPING · SIZE · MOD / SHIM · MIX RATIO
void multiDecay(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.preDelayFraction = in.knob01[1] * 0.2f;
    m.lengthFraction = 0.1f + 0.9f * in.knob01[0];
    m.damping = in.knob01[2];
    m.mix = std::clamp(in.knob01[5], 0.0f, 1.0f);
}

// meters: COMPRESSOR (RATIO, ATTACK, RELEASE, THRESHOLD, GAIN, MIX; LOOK AHEAD, PEAK|RMS, SOFT KNEE)
//      or STUDIO COMP (THRESHOLD, RATIO, ATTACK, RELEASE, MAKEUP, MIX; MODE, SC FILTER, LOOK AHEAD)
//      or MASTER LIMITER (GAIN, CEILING, RELEASE, SOFT CLIP, LINK, AUTO REL; MODE)
void meters(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    if (in.effect == "studioComp")
    {
        m.threshold = in.knob01[0];
        m.ratio = 1.0f + 19.0f * in.knob01[1];
        m.softKnee = true;
        m.mix = std::clamp(in.knob01[5], 0.0f, 1.0f);
        return;
    }
    if (in.effect == "masterLimiter")
    {
        const float gainDb = 24.0f * std::clamp(in.knob01[0], 0.0f, 1.0f);
        const float ceilDb = -12.0f + 12.0f * std::clamp(in.knob01[1], 0.0f, 1.0f);
        const float effectiveThrDb = std::clamp(ceilDb - gainDb, -48.0f, 0.0f);
        m.threshold = std::clamp((effectiveThrDb + 48.0f) / 48.0f, 0.0f, 1.0f);
        m.ratio = 100.0f;
        m.softKnee = (in.options[0] == 2) || (in.knob01[3] > 0.05f);
        return;
    }
    m.ratio = 1 + 19 * in.knob01[0];
    m.threshold = in.knob01[3];
    m.softKnee = in.options[2] == 1;
    m.mix = std::clamp(in.knob01[5], 0.0f, 1.0f);
}

// ATTACK · CURVE · RELEASE · CURVE · — · DEPTH; options SYNC, SOURCE (track 1–16 → 0–15)
void duck(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.attackFraction = 0.2f * in.knob01[0];
    m.attackCurve = 2 * in.knob01[1] - 1;
    m.releaseFraction = 0.05f + 0.6f * in.knob01[2];
    m.releaseCurve = 2 * in.knob01[3] - 1;
    m.duckDepth = in.knob01[5];
    m.sidechainKind = in.sidechainKind;
    m.sidechainIndex = in.sidechainIndex;
    m.sidechainRack = in.sidechainRack;
    m.sidechainTap = in.sidechainTap;
    m.sourceRack = std::clamp(in.activeRack, 1, base::kRacks);
    if (in.sidechainEnabled && in.sidechainKind != 0)
    {
        switch (in.sidechainKind)
        {
        case 1:
        {
            const int r =
                std::clamp(in.sidechainRack >= 0 ? in.sidechainRack : (m.sourceRack - 1), 0, base::kRacks - 1) + 1;
            const int t = std::clamp(in.sidechainIndex, 0, base::kTracks - 1) + 1;
            m.sourceTrack = t;
            m.sourceColour = theme::trackColour(t);
            std::snprintf(m.sourceLabel.data(), m.sourceLabel.size(), "SC R%02d>T%02d", r, t);
            break;
        }
        case 2:
        {
            const int r = std::clamp(in.sidechainIndex, 0, base::kRacks - 1) + 1;
            m.sourceTrack = r;
            m.sourceColour = theme::trackColour(r);
            std::snprintf(m.sourceLabel.data(), m.sourceLabel.size(), "SC R%02d", r);
            break;
        }
        case 3:
            m.sourceTrack = 0;
            m.sourceColour = 0;
            std::snprintf(m.sourceLabel.data(), m.sourceLabel.size(), "SC SND %c",
                          (in.sidechainIndex & 1) == 0 ? 'A' : 'B');
            break;
        case 4:
            m.sourceTrack = 0;
            m.sourceColour = 0;
            std::snprintf(m.sourceLabel.data(), m.sourceLabel.size(), "SC MST");
            break;
        default:
            m.sourceTrack = 0;
            m.sourceColour = 0;
            std::snprintf(m.sourceLabel.data(), m.sourceLabel.size(), "SC EXT");
            break;
        }
    }
    else
    {
        m.sourceTrack = std::clamp(in.options[1] >= 0 ? in.options[1] + 1 : 1, 1, base::kTracks);
        m.sourceColour = theme::trackColour(m.sourceTrack);
        std::snprintf(m.sourceLabel.data(), m.sourceLabel.size(), "SRC R%02d T%02d", m.sourceRack, m.sourceTrack);
    }
}

// PITCH · FINE · DELAY · FEEDBACK · AGE · MIX (VINTAGE PITCH; the grids of fx/effects/VintagePitch)
void pitch(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.pitchSemis = static_cast<int>(std::lround(in.knob01[0] * 24)) - 12;
    m.pitchCents = static_cast<int>(std::lround(in.knob01[1] * 100)) - 50;
    m.pitchRatio = std::clamp(std::exp2(static_cast<float>(100 * m.pitchSemis + m.pitchCents) / 1200.0f), 0.5f, 2.0f);
    m.pitchDelayMs = static_cast<float>(std::lround(in.knob01[2] * 120));
    m.pitchFeedback = static_cast<float>(std::lround(in.knob01[3] * 200) - 100) / 100.0f;
    m.pitchAge = static_cast<float>(std::lround(in.knob01[4] * 100)) / 100.0f;
    m.limit = in.telemetry[0]; // VintagePitch::kTelLimit
    m.mix = std::clamp(in.knob01[5], 0.0f, 1.0f);
}

// distortion: DRIVE · LO FREQ · HI FREQ · DYNAMICS · TONE · MIX
// saturator:  DRIVE · TONE · OUT TRIM · BIAS · LOW CUT · MIX
void distortion(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.drive = std::clamp(in.knob01[0], 0.0f, 1.0f);
    if (in.effect == "saturator")
    {
        m.tone = std::clamp(in.knob01[1], 0.0f, 1.0f);
        m.bias = std::clamp(in.knob01[3], 0.0f, 1.0f);
        m.lowCut = std::clamp(in.knob01[4], 0.0f, 1.0f);
    }
    else
    {
        m.lowCut = std::clamp(in.knob01[1], 0.0f, 1.0f);
        m.tone = std::clamp(in.knob01[4], 0.0f, 1.0f);
        m.bias = 0.5f;
    }
    m.mix = std::clamp(in.knob01[5], 0.0f, 1.0f);
}

// lofi: PREAMP · REDUCTION · BIT DEPTH · CUT OFF · RESONANCE · MIX
void lofi(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.drive = std::clamp(in.knob01[0], 0.0f, 1.0f);
    m.sampleRateRed = std::clamp(in.knob01[1], 0.0f, 1.0f);
    m.bitDepth = std::clamp(in.knob01[2], 0.0f, 1.0f);
    m.lofiCutoff = std::clamp(in.knob01[3], 0.0f, 1.0f);
    m.lofiRes = std::clamp(in.knob01[4], 0.0f, 1.0f);
    m.mix = std::clamp(in.knob01[5], 0.0f, 1.0f);
}

// utility: GAIN · WIDTH · BASS MONO · BALANCE · DC FILTER · OUT TRIM
void utility(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.utilGain01 = std::clamp(in.knob01[0], 0.0f, 1.0f);
    m.utilWidth01 = std::clamp(in.knob01[1], 0.0f, 1.0f);
    m.utilPan01 = std::clamp(in.knob01[3], 0.0f, 1.0f);
}

// plugin: six macro columns + stereo IN/OUT metering
void plugin(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
}

// gainTest: diagnostic gain + IN/OUT stereo metering
void gainTest(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.utilGain01 = std::clamp(in.knob01[0], 0.0f, 1.0f);
}
} // namespace

std::string_view resolveVisualKind(std::string_view effect, std::string_view descriptorVisual) noexcept
{
    if (effect.empty() || effect == "none")
        return {};
    if (effect == "distortion" || effect == "saturator")
        return "distortion";
    if (effect == "lofi")
        return "lofi";
    if (effect == "utility")
        return "utility";
    if (effect == "plugin")
        return "plugin";
    if (effect == "gainTest")
        return "gainTest";
    if (effect == "compressor" || effect == "studioComp" || effect == "masterLimiter")
        return "meters";
    if (effect == "ducker")
        return "duckEnvelope";
    return descriptorVisual;
}

VisualAdapter visualAdapter(std::string_view kind) noexcept
{
    if (kind == "lfoCurve")
        return &lfo;
    if (kind == "eqCurve")
        return &eq;
    if (kind == "filterCurve")
        return &filter;
    if (kind == "autoFilterCurve")
        return &autoFilter;
    if (kind == "delayTaps")
        return &delay;
    if (kind == "decayCurve")
        return &decay;
    if (kind == "multiDecayCurve")
        return &multiDecay;
    if (kind == "meters")
        return &meters;
    if (kind == "duckEnvelope")
        return &duck;
    if (kind == "pitchSplice")
        return &pitch;
    if (kind == "distortion")
        return &distortion;
    if (kind == "lofi")
        return &lofi;
    if (kind == "utility")
        return &utility;
    if (kind == "plugin")
        return &plugin;
    if (kind == "gainTest")
        return &gainTest;
    return &common;
}

std::unique_ptr<FxVisual> makeFxVisual(std::string_view kind, RectF zone)
{
    if (kind == "lfoCurve")
        return makeLfoCurve(zone);
    if (kind == "eqCurve")
        return makeEqCurve(zone);
    if (kind == "filterCurve" || kind == "autoFilterCurve")
        return makeFilterCurve(zone);
    if (kind == "delayTaps")
        return makeDelayTaps(zone);
    if (kind == "decayCurve" || kind == "multiDecayCurve")
        return makeDecayCurve(zone);
    if (kind == "meters")
        return makeMeters(zone);
    if (kind == "duckEnvelope")
        return makeDuckEnvelope(zone);
    if (kind == "pitchSplice")
        return makePitchSplice(zone);
    if (kind == "distortion")
        return makeDistortionVisual(zone);
    if (kind == "lofi")
        return makeLofiVisual(zone);
    if (kind == "utility")
        return makeUtilityVisual(zone);
    if (kind == "plugin")
        return makePluginVisual(zone);
    if (kind == "gainTest")
        return makeGainTestVisual(zone);
    return nullptr;
}
} // namespace gui::screens::fxvis
