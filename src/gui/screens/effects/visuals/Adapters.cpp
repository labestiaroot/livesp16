// The visual kinds' adapters and the renderer factory (v1 visuals/DefaultAdapters.cpp and the "fxvisual.<kind>"
// widget registrations). Each adapter reads the knob fractions in the page order of the effect that introduced the
// kind (screens/effects.md "The 12 effects") and maps them to plausible units for the drawing.
#include "gui/screens/effects/visuals/VisualModel.h"
#include "gui/theme/Theme.h"

#include <algorithm>
#include <cmath>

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
}

// CUTOFF · RESONANCE · DRIVE · ENV AMT · LFO RATE · MIX; options TOPOLOGY (LP12 HP12 BP12 NOTCH LADDER24), LFO, SYNC
void autoFilter(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.cutoffHz = expMap(in.knob01[0], 20, 20000);
    m.resonance = 0.5f + in.knob01[1] * 9.5f;
    m.filterGainDb = in.knob01[2] * 6.0f;
    static constexpr std::uint8_t kFilterTypes[] = {0, 1, 2, 4, 0};
    const int topo = in.options[0];
    m.filterType = (topo >= 0 && topo <= 4) ? kFilterTypes[topo] : 0;
    m.slopeDb = (topo == 4) ? 24 : 12;
}

// TIME · FEEDBACK · HI CUT · (LO CUT) · (SPREAD) · MIX
void delay(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.beatLines = in.sync ? 16 : 0;
    m.tapFraction = in.sync ? std::max(1.0f / 32, in.knob01[0] * 0.5f) : std::max(0.005f, in.knob01[0] * 0.5f);
    m.feedback = in.knob01[1];
    m.spread = in.knob01[4];
}

// PRE DELAY · ROOM SIZE · TIME · DAMPING · SPREAD · MIX
void decay(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.preDelayFraction = in.knob01[0] * 0.2f;
    m.lengthFraction = 0.1f + 0.9f * in.knob01[2];
    m.damping = in.knob01[3];
}

// DECAY · PRE DELAY · DAMPING · SIZE · MOD / SHIM · MIX RATIO
void multiDecay(const VisualInputs& in, VisualModel& m) noexcept
{
    common(in, m);
    m.preDelayFraction = in.knob01[1] * 0.2f;
    m.lengthFraction = 0.1f + 0.9f * in.knob01[0];
    m.damping = in.knob01[2];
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
    m.sourceTrack = in.options[1] >= 0 ? in.options[1] + 1 : 1;
    m.sourceColour = theme::trackColour(m.sourceTrack);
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
}
} // namespace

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
    return nullptr; // "none" (DISTORTION, LO-FI), or a kind without a renderer
}
} // namespace gui::screens::fxvis
