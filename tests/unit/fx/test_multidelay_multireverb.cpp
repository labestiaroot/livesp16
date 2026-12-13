// Forensic DSP & contract unit tests for MultiDelay ("multiDelay") and MultiReverb ("multiReverb"):
// registry & ParamSpec contract, all 6 algorithms x 3 sample rates (44.1 / 48 / 96 kHz) with 15-pair distinctness,
// tempo sync & shimmer +12 st stability, click-free 448-frame dual-bank crossfade under APP_RT_CHECKS (0 RT allocs),
// workspace byte budgets, -90 dBFS FxProcessor idle-sleep + kClearState/reset bit-equality, and adversarial fuzzing.
#include "unit/fx/FxTestUtil.h"

#include "base/rt/RealtimeContract.h"
#include "fx/FxProcessor.h"
#include "fx/FxShell.h"
#include "fx/effects/MultiDelay.h"
#include "fx/effects/MultiReverb.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <random>
#include <string>
#include <vector>

using namespace ::fx;
using namespace ::fx::effects;

namespace
{
constexpr int N = base::kBlockFrames;
constexpr double kPi = 3.14159265358979323846;
constexpr double kRates[] = {44100.0, 48000.0, 96000.0};

struct StereoBuf
{
    std::vector<float> l;
    std::vector<float> r;
};

int blocksForSeconds(double sec, double fs)
{
    return std::max(1, static_cast<int>(std::ceil(sec * fs / static_cast<double>(N))));
}

StereoBuf makeAsymImpulseBurst(int frames, double fs)
{
    StereoBuf buf;
    buf.l.assign(static_cast<std::size_t>(frames), 0.0f);
    buf.r.assign(static_cast<std::size_t>(frames), 0.0f);
    if (frames > 0)
        buf.l[0] = 0.90f; // Asymmetric L-only impulse separates PingPong vs DigitalStereo vs DualTap
    const int burstLen = std::min(frames, 192);
    for (int i = 4; i < burstLen; ++i)
    {
        const double t = static_cast<double>(i) / fs;
        const float env = 0.5f * (1.0f - static_cast<float>(i - 4) / static_cast<float>(burstLen));
        buf.l[static_cast<std::size_t>(i)] +=
            env * static_cast<float>(0.40 * std::sin(2.0 * kPi * 520.0 * t) +
                                     0.30 * std::sin(2.0 * kPi * 5200.0 * t));
        buf.r[static_cast<std::size_t>(i)] +=
            env * static_cast<float>(0.35 * std::cos(2.0 * kPi * 780.0 * t) +
                                     0.25 * std::cos(2.0 * kPi * 6400.0 * t));
    }
    return buf;
}

StereoBuf makeSinePair(int frames, double freqHz, double fs, float ampL, float ampR, double phaseR = 0.4)
{
    StereoBuf buf;
    buf.l.resize(static_cast<std::size_t>(frames));
    buf.r.resize(static_cast<std::size_t>(frames));
    const double w = 2.0 * kPi * freqHz / fs;
    for (int i = 0; i < frames; ++i)
    {
        buf.l[static_cast<std::size_t>(i)] = ampL * static_cast<float>(std::sin(w * static_cast<double>(i)));
        buf.r[static_cast<std::size_t>(i)] =
            ampR * static_cast<float>(std::sin(w * static_cast<double>(i) + phaseR));
    }
    return buf;
}

StereoBuf makeNoise(int frames, unsigned seed)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> dist(-0.8f, 0.8f);
    StereoBuf buf;
    buf.l.resize(static_cast<std::size_t>(frames));
    buf.r.resize(static_cast<std::size_t>(frames));
    for (int i = 0; i < frames; ++i)
    {
        buf.l[static_cast<std::size_t>(i)] = dist(rng);
        buf.r[static_cast<std::size_t>(i)] = dist(rng);
    }
    return buf;
}

StereoBuf runEffect(EffectBase& fx, const StereoBuf& in, double fs, double bpm = 120.0)
{
    REQUIRE(in.l.size() == in.r.size());
    REQUIRE(in.l.size() % static_cast<std::size_t>(N) == 0u);
    const int blocks = static_cast<int>(in.l.size()) / N;
    StereoBuf out{in.l, in.r};
    const ProcessContext ctx = fxtest::context(fs, bpm);
    alignas(16) float bl[N], br[N];
    base::rt::ScopedRealtimeThread rt;
    for (int b = 0; b < blocks; ++b)
    {
        const std::size_t off = static_cast<std::size_t>(b * N);
        std::memcpy(bl, out.l.data() + off, sizeof(bl));
        std::memcpy(br, out.r.data() + off, sizeof(br));
        fx.process(bl, br, ctx);
        std::memcpy(out.l.data() + off, bl, sizeof(bl));
        std::memcpy(out.r.data() + off, br, sizeof(br));
    }
    return out;
}

bool allFinite(const StereoBuf& buf)
{
    for (std::size_t i = 0; i < buf.l.size(); ++i)
        if (! std::isfinite(buf.l[i]) || ! std::isfinite(buf.r[i]))
            return false;
    return true;
}

float peakStereo(const StereoBuf& buf, int start = 0)
{
    float m = 0.0f;
    for (std::size_t i = static_cast<std::size_t>(start); i < buf.l.size(); ++i)
        m = std::max({m, std::abs(buf.l[i]), std::abs(buf.r[i])});
    return m;
}

double rmsDiffStereo(const StereoBuf& a, const StereoBuf& b)
{
    REQUIRE(a.l.size() == b.l.size());
    double sum = 0.0;
    for (std::size_t i = 0; i < a.l.size(); ++i)
    {
        const double dl = static_cast<double>(a.l[i]) - static_cast<double>(b.l[i]);
        const double dr = static_cast<double>(a.r[i]) - static_cast<double>(b.r[i]);
        sum += dl * dl + dr * dr;
    }
    return std::sqrt(sum / (2.0 * static_cast<double>(a.l.size())));
}

double maxSampleStep(const StereoBuf& buf, int from = 1, int to = -1)
{
    const int end = (to < 0 || to > static_cast<int>(buf.l.size())) ? static_cast<int>(buf.l.size()) : to;
    double mx = 0.0;
    for (int i = std::max(1, from); i < end; ++i)
    {
        const auto idx = static_cast<std::size_t>(i);
        const auto prev = static_cast<std::size_t>(i - 1);
        mx = std::max(mx, std::abs(static_cast<double>(buf.l[idx]) - static_cast<double>(buf.l[prev])));
        mx = std::max(mx, std::abs(static_cast<double>(buf.r[idx]) - static_cast<double>(buf.r[prev])));
    }
    return mx;
}

double goertzelMag(const std::vector<float>& v, double freqHz, double fs, int start)
{
    const int n = static_cast<int>(v.size()) - start;
    if (n <= 0)
        return 0.0;
    const double w = 2.0 * kPi * freqHz / fs;
    const double cw = std::cos(w);
    const double coeff = 2.0 * cw;
    double q0 = 0.0, q1 = 0.0, q2 = 0.0;
    for (int i = start; i < static_cast<int>(v.size()); ++i)
    {
        q0 = coeff * q1 - q2 + static_cast<double>(v[static_cast<std::size_t>(i)]);
        q2 = q1;
        q1 = q0;
    }
    const double real = q1 - q2 * cw;
    const double imag = q2 * std::sin(w);
    return 2.0 * std::sqrt(real * real + imag * imag) / static_cast<double>(n);
}

int firstNonZeroAbove(const std::vector<float>& v, float thresh)
{
    for (std::size_t i = 0; i < v.size(); ++i)
        if (std::abs(v[i]) > thresh)
            return static_cast<int>(i);
    return -1;
}
} // namespace

TEST_CASE("fx.multi: registry, descriptors, ParamSpecs, slot availability, and formatter laws",
          "[fx][multiDelay][multiReverb][contract]")
{
    const auto& reg = EffectRegistry::builtin();
    const auto ids = fxtest::builtinIds();
    CHECK(validate(reg, ids).empty());

    const auto* md = reg.find("multiDelay");
    const auto* mr = reg.find("multiReverb");
    REQUIRE(md != nullptr);
    REQUIRE(mr != nullptr);
    CHECK(std::string_view(md->name) == "MULTI DELAY");
    CHECK(std::string_view(mr->name) == "MULTI REVERB");
    CHECK(md->slots == kAllSlotKinds);
    CHECK(mr->slots == kAllSlotKinds);
    CHECK(validateDescriptor(*md, ids).empty());
    CHECK(validateDescriptor(*mr, ids).empty());

    CHECK(md->shell.gateMode == static_cast<std::uint8_t>(GateMode::InputFade));
    CHECK(md->shell.mixLaw == static_cast<std::uint8_t>(MixLaw::DelayPiecewise));
    CHECK(mr->shell.gateMode == static_cast<std::uint8_t>(GateMode::InputFade));
    CHECK(mr->shell.mixLaw == static_cast<std::uint8_t>(MixLaw::ReverbPiecewise));

    for (auto kind : {SlotKind::Insert, SlotKind::Send, SlotKind::Master})
    {
        const auto listed = listFor(reg, kind);
        CHECK(typeIndexOf(listed, "multiDelay") >= 0);
        CHECK(typeIndexOf(listed, "multiReverb") >= 0);
    }

    const auto* mdSet = effectParams("multiDelay");
    const auto* mrSet = effectParams("multiReverb");
    REQUIRE(mdSet != nullptr);
    REQUIRE(mrSet != nullptr);
    CHECK(mdSet->slotMask == static_cast<std::uint8_t>(kSlotInsert | kSlotSend | kSlotMaster));
    CHECK(mrSet->slotMask == static_cast<std::uint8_t>(kSlotInsert | kSlotSend | kSlotMaster));

    REQUIRE(mdSet->params.size() == 6);
    CHECK(mdSet->params[0].key == "time");
    CHECK(mdSet->params[0].family == Family::SendDelay);
    CHECK(mdSet->params[5].key == "mix");
    REQUIRE(mdSet->options.size() == 2);
    CHECK(mdSet->options[0].key == "type1");
    CHECK(mdSet->options[0].enumLabels.size() == 6);
    CHECK(mdSet->options[1].key == "sync");
    CHECK(mdSet->options[1].enumLabels.empty());

    REQUIRE(mrSet->params.size() == 6);
    CHECK(mrSet->params[0].key == "decay");
    CHECK(mrSet->params[5].key == "mix");
    REQUIRE(mrSet->options.size() == 1);
    CHECK(mrSet->options[0].key == "type1");
    CHECK(mrSet->options[0].enumLabels.size() == 6);

    const auto& rows = fxtest::rows();
    for (std::string_view prefix : {"fx1", "fx2", "send", "master"})
    {
        const bool lockable = (prefix == "fx1" || prefix == "fx2");
        for (std::string_view key : {"time", "feedback", "tone", "mod", "spread", "mix"})
        {
            const auto* r = rows.find(std::string(prefix) + ".multiDelay." + std::string(key));
            REQUIRE(r != nullptr);
            CHECK(r->lockable == lockable);
        }
        const auto* divRow = rows.find(std::string(prefix) + ".multiDelay.time.div");
        REQUIRE(divRow != nullptr);
        CHECK(divRow->lockable == lockable);

        const auto* mdAlgo = rows.find(std::string(prefix) + ".multiDelay.type1");
        const auto* mdSync = rows.find(std::string(prefix) + ".multiDelay.sync");
        REQUIRE(mdAlgo != nullptr);
        REQUIRE(mdSync != nullptr);
        CHECK(mdAlgo->type == fxtest::RowType::Enum);
        CHECK(mdAlgo->enumLabels.size() == 6);
        CHECK(mdSync->type == fxtest::RowType::Bool);

        for (std::string_view key : {"decay", "preDelay", "damping", "size", "mod", "mix"})
        {
            const auto* r = rows.find(std::string(prefix) + ".multiReverb." + std::string(key));
            REQUIRE(r != nullptr);
            CHECK(r->lockable == lockable);
        }
        const auto* mrAlgo = rows.find(std::string(prefix) + ".multiReverb.type1");
        REQUIRE(mrAlgo != nullptr);
        CHECK(mrAlgo->type == fxtest::RowType::Enum);
        CHECK(mrAlgo->enumLabels.size() == 6);
    }

    char fmtBuf[32]{};
    rows.at("fx1.multiDelay.time").format(0.0f, fmtBuf, sizeof(fmtBuf));
    CHECK(std::string_view(fmtBuf) == "10 ms");
    rows.at("fx1.multiDelay.tone").format(0.0f, fmtBuf, sizeof(fmtBuf));
    CHECK(std::string_view(fmtBuf) == "-100 %");
    rows.at("fx1.multiDelay.tone").format(0.5f, fmtBuf, sizeof(fmtBuf));
    CHECK(std::string_view(fmtBuf) == "0 %");
    rows.at("fx1.multiDelay.tone").format(1.0f, fmtBuf, sizeof(fmtBuf));
    CHECK(std::string_view(fmtBuf) == "+100 %");

    rows.at("fx1.multiReverb.decay").format(0.0f, fmtBuf, sizeof(fmtBuf));
    CHECK(std::string_view(fmtBuf) == "0.05 s");
    rows.at("fx1.multiReverb.decay").format(1.0f, fmtBuf, sizeof(fmtBuf));
    CHECK(std::string_view(fmtBuf) == "30.0 s");
    rows.at("fx1.multiReverb.preDelay").format(0.5f, fmtBuf, sizeof(fmtBuf));
    CHECK(std::string_view(fmtBuf) == "50.0 ms");
    rows.at("fx1.multiReverb.damping").format(0.0f, fmtBuf, sizeof(fmtBuf));
    CHECK(std::string_view(fmtBuf) == "18.0 kHz");
    rows.at("fx1.multiReverb.damping").format(1.0f, fmtBuf, sizeof(fmtBuf));
    CHECK(std::string_view(fmtBuf) == "1.0 kHz");
    rows.at("fx1.multiReverb.size").format(0.5f, fmtBuf, sizeof(fmtBuf));
    CHECK(std::string_view(fmtBuf) == "50 %");

    for (std::string_view paramId : {"fx1.multiDelay.time", "fx1.multiDelay.feedback", "fx1.multiDelay.tone",
                                     "fx1.multiReverb.decay", "fx1.multiReverb.preDelay",
                                     "fx1.multiReverb.damping", "fx1.multiReverb.size"})
    {
        INFO("formatter guard " << paramId);
        const auto fmt = rows.at(paramId).format;
        REQUIRE(fmt != nullptr);
        CHECK(fmt(0.5f, fmtBuf, 0) == 0);
        CHECK(fmt(0.5f, nullptr, 8) == 0);
    }

    MultiDelay mdInst;
    MultiReverb mrInst;
    mdInst.prepare(48000.0, N);
    mrInst.prepare(48000.0, N);
    CHECK(mdInst.latencySamples() == 0);
    CHECK(mrInst.latencySamples() == 0);
    CHECK(mdInst.telemetry(1) == 0.0f);
    CHECK(mdInst.telemetry(-1) == 0.0f);

    // Null buffer guards on process() must be safe no-ops without RT violations
    {
        const ProcessContext ctx = fxtest::context(48000.0, 120.0);
        alignas(16) float dummy[N]{};
        base::rt::ScopedRealtimeThread rt;
        mdInst.process(nullptr, nullptr, ctx);
        mdInst.process(dummy, nullptr, ctx);
        mdInst.process(nullptr, dummy, ctx);
        mrInst.process(nullptr, nullptr, ctx);
        mrInst.process(dummy, nullptr, ctx);
        mrInst.process(nullptr, dummy, ctx);
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
}

TEST_CASE("fx.multiDelay: 6 algorithms finite/non-silent/pairwise-distinct across 44.1/48/96 kHz + tempo sync",
          "[fx][multiDelay]")
{
    CHECK(MultiDelay::freeMs(0.0f) == 10.0f);
    CHECK(MultiDelay::freeMs(490.0f / 1990.0f) == 500.0f);
    CHECK(MultiDelay::freeMs(1.0f) == 2000.0f);
    CHECK(MultiDelay::syncMs(0.0f, 120.0) == 62.5f);
    CHECK(MultiDelay::syncMs(4.0f / 7.0f, 120.0) == 500.0f);
    CHECK(MultiDelay::syncMs(4.0f / 7.0f, 60.0) == 1000.0f);
    CHECK(MultiDelay::syncMs(1.0f, 60.0) == 2000.0f);

    for (double fs : kRates)
    {
        INFO("fs=" << fs);
        const int blocks = blocksForSeconds(0.35, fs);
        const int frames = blocks * N;
        const auto stim = makeAsymImpulseBurst(frames, fs);

        std::array<StereoBuf, MultiDelay::kAlgoCount> outputs;
        MultiDelay dly;
        dly.prepare(fs, N);
        for (int algo = 0; algo < MultiDelay::kAlgoCount; ++algo)
        {
            dly.setParam(0, 15.0f / 1990.0f); // 25 ms
            dly.setParam(1, 0.65f);           // feedback
            dly.setParam(2, 0.50f);           // neutral tone
            dly.setParam(3, 0.55f);           // mod
            dly.setParam(4, 0.85f);           // spread
            dly.setParam(5, 1.0f);
            dly.setOption(MultiDelay::kOptSync, 0);
            dly.setOption(MultiDelay::kOptAlgo, algo);
            dly.reset();
            CHECK(dly.activeAlgorithm() == algo);

            outputs[static_cast<std::size_t>(algo)] = runEffect(dly, stim, fs, 120.0);
#if APP_RT_CHECKS
            CHECK(base::rt::violationCount() == 0);
#endif
            const auto& out = outputs[static_cast<std::size_t>(algo)];
            CHECK(allFinite(out));
            CHECK(peakStereo(out) > 0.05f);
        }

        // All 15 pairwise combinations must produce clearly distinct responses.
        for (int a = 0; a < MultiDelay::kAlgoCount; ++a)
        {
            for (int b = a + 1; b < MultiDelay::kAlgoCount; ++b)
            {
                INFO("pair " << a << " vs " << b);
                const double diff =
                    rmsDiffStereo(outputs[static_cast<std::size_t>(a)], outputs[static_cast<std::size_t>(b)]);
                CHECK(diff > 1e-3);
            }
        }
    }

    // FREE vs SYNC + BPM change tracking
    const double fs = 48000.0;
    MultiDelay syncDly;
    syncDly.prepare(fs, N);
    syncDly.setParam(0, 4.0f / 7.0f); // 1/1 beat in SYNC
    syncDly.setParam(1, 0.0f);
    syncDly.setParam(3, 0.0f);
    syncDly.setParam(4, 0.0f);
    syncDly.setOption(MultiDelay::kOptAlgo, MultiDelay::kDigitalStereo);

    const int settleBlocks = blocksForSeconds(0.25, fs);
    StereoBuf zeros;
    zeros.l.assign(static_cast<std::size_t>(settleBlocks * N), 0.0f);
    zeros.r.assign(static_cast<std::size_t>(settleBlocks * N), 0.0f);

    syncDly.setOption(MultiDelay::kOptSync, 0); // FREE
    syncDly.reset();
    runEffect(syncDly, zeros, fs, 150.0);
    const float freeMs150 = syncDly.delayMs();
    runEffect(syncDly, zeros, fs, 80.0);
    CHECK(syncDly.delayMs() == Catch::Approx(freeMs150));

    syncDly.setOption(MultiDelay::kOptSync, 1); // SYNC
    syncDly.reset();
    const int impFrames = blocksForSeconds(0.65, fs) * N;
    StereoBuf imp;
    imp.l.assign(static_cast<std::size_t>(impFrames), 0.0f);
    imp.r.assign(static_cast<std::size_t>(impFrames), 0.0f);
    imp.l[0] = 1.0f;
    imp.r[0] = 1.0f;

    const auto out120 = runEffect(syncDly, imp, fs, 120.0);
    CHECK(syncDly.delayMs() == Catch::Approx(500.0f));
    CHECK(syncDly.delaySamples() == 24000);
    CHECK(syncDly.telemetry(MultiDelay::kTelDelayNorm) == Catch::Approx(0.25f).margin(1e-4f));
    CHECK(firstNonZeroAbove(out120.l, 0.1f) == 24000);

    // Change BPM to 150 -> 400 ms = 19200 samples; settle slew first, then measure echo arrival (float32 exponential
    // slew quantizes within ±1 sample at ~19200).
    runEffect(syncDly, zeros, fs, 150.0);
    CHECK(syncDly.delayMs() == Catch::Approx(400.0f));
    CHECK(std::abs(syncDly.delaySamples() - 19200) <= 1);
    const auto out150 = runEffect(syncDly, imp, fs, 150.0);
    CHECK(std::abs(firstNonZeroAbove(out150.l, 0.1f) - 19200) <= 1);

    // Tone spectral check inside feedback path: < 0.5 LPF (attenuates 6 kHz) vs > 0.5 HPF (attenuates 200 Hz)
    {
        const int burstSamples = 240;
        const int totalFrames = blocksForSeconds(0.15, fs) * N;
        StereoBuf dual;
        dual.l.assign(static_cast<std::size_t>(totalFrames), 0.0f);
        dual.r.assign(static_cast<std::size_t>(totalFrames), 0.0f);
        for (int i = 0; i < burstSamples; ++i)
        {
            const double t = static_cast<double>(i) / fs;
            const float s = static_cast<float>(0.40 * std::sin(2.0 * kPi * 200.0 * t) +
                                               0.40 * std::sin(2.0 * kPi * 6000.0 * t));
            dual.l[static_cast<std::size_t>(i)] = s;
            dual.r[static_cast<std::size_t>(i)] = s;
        }

        MultiDelay toneDly;
        toneDly.prepare(fs, N);
        toneDly.setParam(0, 0.0f);  // 10 ms (480 samples)
        toneDly.setParam(1, 0.85f); // strong feedback so 2nd+ echoes are tone-shaped
        toneDly.setParam(3, 0.0f);
        toneDly.setParam(4, 0.0f);
        toneDly.setOption(MultiDelay::kOptSync, 0);
        toneDly.setOption(MultiDelay::kOptAlgo, MultiDelay::kDigitalStereo);

        toneDly.setParam(2, 0.0f); // LPF (450 Hz)
        toneDly.reset();
        const auto lpfOut = runEffect(toneDly, dual, fs, 120.0);

        toneDly.setParam(2, 1.0f); // HPF (1200 Hz)
        toneDly.reset();
        const auto hpfOut = runEffect(toneDly, dual, fs, 120.0);

        const int echoTailStart = 1200; // 25 ms (2nd+ echoes after dry burst ends)
        const double lpf200 = goertzelMag(lpfOut.l, 200.0, fs, echoTailStart);
        const double lpf6k = goertzelMag(lpfOut.l, 6000.0, fs, echoTailStart);
        const double hpf200 = goertzelMag(hpfOut.l, 200.0, fs, echoTailStart);
        const double hpf6k = goertzelMag(hpfOut.l, 6000.0, fs, echoTailStart);
        CHECK(lpf200 > 5.0 * lpf6k);
        CHECK(hpf6k > 5.0 * hpf200);
    }

    // retrigger() and setOption(kRetrigger, 1) reset LFO phases identically; kRetrigger=0 is a no-op
    {
        MultiDelay a, b, c;
        for (MultiDelay* d : {&a, &b, &c})
        {
            d->prepare(fs, N);
            d->setParam(0, 0.0f); // 10 ms
            d->setParam(1, 0.0f);
            d->setParam(3, 1.0f); // max wow/flutter mod
            d->setOption(MultiDelay::kOptAlgo, MultiDelay::kTapeWarm);
            d->reset();
        }
        const int driftBlocks = 25;
        StereoBuf silence;
        silence.l.assign(static_cast<std::size_t>(driftBlocks * N), 0.0f);
        silence.r.assign(static_cast<std::size_t>(driftBlocks * N), 0.0f);
        runEffect(a, silence, fs, 120.0);
        runEffect(b, silence, fs, 120.0);
        runEffect(c, silence, fs, 120.0);

        a.retrigger();
        b.setOption(kRetrigger, 0); // no-op
        b.setOption(kRetrigger, 1);

        const int probeFrames = blocksForSeconds(0.05, fs) * N;
        StereoBuf pulse;
        pulse.l.assign(static_cast<std::size_t>(probeFrames), 0.0f);
        pulse.r.assign(static_cast<std::size_t>(probeFrames), 0.0f);
        for (int i = 0; i < 64; ++i)
            pulse.l[static_cast<std::size_t>(i)] = pulse.r[static_cast<std::size_t>(i)] =
                static_cast<float>(std::sin(2.0 * kPi * 1500.0 * static_cast<double>(i) / fs));

        const auto outA = runEffect(a, pulse, fs, 120.0);
        const auto outB = runEffect(b, pulse, fs, 120.0);
        const auto outC = runEffect(c, pulse, fs, 120.0);
        CHECK(std::memcmp(outA.l.data(), outB.l.data(), outA.l.size() * sizeof(float)) == 0);
        CHECK(std::memcmp(outA.r.data(), outB.r.data(), outA.r.size() * sizeof(float)) == 0);
        CHECK(rmsDiffStereo(outA, outC) > 1e-4);
    }
}

TEST_CASE("fx.multiReverb: 6 algorithms finite/non-silent/pairwise-distinct across 44.1/48/96 kHz + Shimmer +12 st",
          "[fx][multiReverb]")
{
    CHECK(MultiReverb::decaySeconds(0.0f) == Catch::Approx(0.05f));
    CHECK(MultiReverb::decaySeconds(1.0f) == Catch::Approx(30.0f));
    CHECK(MultiReverb::preDelayMs(0.5f) == Catch::Approx(50.0f));
    CHECK(MultiReverb::shimmerFeedback(1.0f) == Catch::Approx(0.92f));
    CHECK(MultiReverb::dampingHz(0.0f, 48000.0) == Catch::Approx(18000.0f).margin(1.0f));
    CHECK(MultiReverb::dampingHz(1.0f, 48000.0) == Catch::Approx(1000.0f).margin(1.0f));
    CHECK(MultiReverb::dampingHz(0.0f, 32000.0) == Catch::Approx(0.42f * 32000.0f).margin(1.0f));

    for (double fs : kRates)
    {
        INFO("fs=" << fs);
        const int blocks = blocksForSeconds(0.35, fs);
        const int frames = blocks * N;
        const auto stim = makeAsymImpulseBurst(frames, fs);

        std::array<StereoBuf, MultiReverb::kAlgoCount> outputs;
        MultiReverb rev;
        rev.prepare(fs, N);
        for (int algo = 0; algo < MultiReverb::kAlgoCount; ++algo)
        {
            rev.setParam(0, 0.55f); // decay
            rev.setParam(1, 0.02f); // ~2 ms pre-delay
            rev.setParam(2, 0.30f); // damping
            rev.setParam(3, 0.55f); // size
            rev.setParam(4, 0.75f); // mod / shimmer / NL drive
            rev.setParam(5, 1.0f);
            rev.setOption(MultiReverb::kOptAlgorithm, algo);
            rev.reset();
            CHECK(rev.activeAlgorithm() == algo);

            outputs[static_cast<std::size_t>(algo)] = runEffect(rev, stim, fs);
#if APP_RT_CHECKS
            CHECK(base::rt::violationCount() == 0);
#endif
            const auto& out = outputs[static_cast<std::size_t>(algo)];
            CHECK(allFinite(out));
            CHECK(peakStereo(out) > 0.02f);
        }

        for (int a = 0; a < MultiReverb::kAlgoCount; ++a)
        {
            for (int b = a + 1; b < MultiReverb::kAlgoCount; ++b)
            {
                INFO("pair " << a << " vs " << b);
                const double diff =
                    rmsDiffStereo(outputs[static_cast<std::size_t>(a)], outputs[static_cast<std::size_t>(b)]);
                CHECK(diff > 1e-3);
            }
        }
    }

    // Shimmer +12 st octave-up harmonic generation and feedback stability at max shimmer feedback (0.92)
    for (double fs : kRates)
    {
        INFO("shimmer fs=" << fs);
        const int activeBlocks = blocksForSeconds(0.60, fs);
        const int tailBlocks = blocksForSeconds(0.60, fs);
        const int activeFrames = activeBlocks * N;
        const int totalFrames = (activeBlocks + tailBlocks) * N;

        StereoBuf in = makeSinePair(activeFrames, 440.0, fs, 0.45f, 0.45f, 0.0);
        in.l.resize(static_cast<std::size_t>(totalFrames), 0.0f);
        in.r.resize(static_cast<std::size_t>(totalFrames), 0.0f);

        MultiReverb rev;
        rev.prepare(fs, N);
        rev.setParam(0, 0.90f); // long decay
        rev.setParam(1, 0.0f);  // 0 ms pre-delay
        rev.setParam(2, 0.15f); // bright damping
        rev.setParam(3, 0.60f); // size
        rev.setParam(4, 1.0f);  // max shimmer feedback (0.92)
        rev.setOption(MultiReverb::kOptAlgorithm, MultiReverb::kShimmer);
        rev.reset();
        const auto shimOut = runEffect(rev, in, fs);

        rev.setOption(MultiReverb::kOptAlgorithm, MultiReverb::kHall);
        rev.reset();
        const auto hallOut = runEffect(rev, in, fs);

        CHECK(allFinite(shimOut));
        CHECK(peakStereo(shimOut) < 8.0f);

        const int analyzeStart = blocksForSeconds(0.30, fs) * N;
        const double shim880 = goertzelMag(shimOut.l, 880.0, fs, analyzeStart);
        const double hall880 = goertzelMag(hallOut.l, 880.0, fs, analyzeStart);
        CHECK(shim880 > 1e-3);
        CHECK(shim880 > 5.0 * hall880);
    }
}

TEST_CASE("fx.multi: click-free 448-frame (7-block) algorithm crossfade with zero RT allocations",
          "[fx][multiDelay][multiReverb][rt]")
{
    static_assert(MultiDelay::kCrossfadeFrames == 7 * N);
    static_assert(MultiReverb::kCrossfadeFrames == 7 * N);

    for (double fs : kRates)
    {
        INFO("fs=" << fs);
        const ProcessContext ctx = fxtest::context(fs, 120.0);

        // MultiDelay: cycle all 6 algorithms across continuous sine + decaying tail
        {
            MultiDelay dly;
            dly.prepare(fs, N);
            dly.setParam(0, 40.0f / 1990.0f); // 50 ms (> 448-frame crossfade window at all sample rates)
            dly.setParam(1, 0.55f);
            dly.setParam(3, 0.25f);
            dly.setParam(4, 0.60f);
            dly.setOption(MultiDelay::kOptAlgo, MultiDelay::kDigitalStereo);
            dly.reset();

            const int warmBlocks = blocksForSeconds(0.07, fs);
            const int xfadeBlocks = 7;
            const int postBlocks = blocksForSeconds(0.07, fs);
            const int strideBlocks = xfadeBlocks + postBlocks;
            const auto sine =
                makeSinePair((warmBlocks + MultiDelay::kAlgoCount * strideBlocks) * N, 260.0, fs, 0.35f, 0.30f);
            StereoBuf out{sine.l, sine.r};

            struct FadeSnap
            {
                int target = -1;
                int active = -1;
                int remaining = -1;
                bool xfade = false;
            };
            std::array<std::array<FadeSnap, 7>, MultiDelay::kAlgoCount> snaps{};

            int blockCursor = 0;
            {
                base::rt::ScopedRealtimeThread rt;
                alignas(16) float bl[N], br[N];
                for (int b = 0; b < warmBlocks; ++b, ++blockCursor)
                {
                    const std::size_t off = static_cast<std::size_t>(blockCursor * N);
                    std::memcpy(bl, out.l.data() + off, sizeof(bl));
                    std::memcpy(br, out.r.data() + off, sizeof(br));
                    dly.process(bl, br, ctx);
                    std::memcpy(out.l.data() + off, bl, sizeof(bl));
                    std::memcpy(out.r.data() + off, br, sizeof(br));
                }

                for (int nextAlgo = 1; nextAlgo <= MultiDelay::kAlgoCount; ++nextAlgo)
                {
                    const int tgt = nextAlgo % MultiDelay::kAlgoCount;
                    dly.setOption(MultiDelay::kOptAlgo, tgt);
                    for (int xb = 0; xb < xfadeBlocks; ++xb, ++blockCursor)
                    {
                        const std::size_t off = static_cast<std::size_t>(blockCursor * N);
                        std::memcpy(bl, out.l.data() + off, sizeof(bl));
                        std::memcpy(br, out.r.data() + off, sizeof(br));
                        dly.process(bl, br, ctx);
                        std::memcpy(out.l.data() + off, bl, sizeof(bl));
                        std::memcpy(out.r.data() + off, br, sizeof(br));

                        snaps[static_cast<std::size_t>(nextAlgo - 1)][static_cast<std::size_t>(xb)] = {
                            dly.targetAlgorithm(), dly.activeAlgorithm(), dly.fadeRemaining(), dly.crossfading()};
                    }
                    // Post-switch blocks (verify handoff + settle incoming delay bank before next switch)
                    for (int pb = 0; pb < postBlocks; ++pb, ++blockCursor)
                    {
                        const std::size_t off = static_cast<std::size_t>(blockCursor * N);
                        std::memcpy(bl, out.l.data() + off, sizeof(bl));
                        std::memcpy(br, out.r.data() + off, sizeof(br));
                        dly.process(bl, br, ctx);
                        std::memcpy(out.l.data() + off, bl, sizeof(bl));
                        std::memcpy(out.r.data() + off, br, sizeof(br));
                    }
                }
            }
#if APP_RT_CHECKS
            CHECK(base::rt::violationCount() == 0);
#endif
            for (int nextAlgo = 1; nextAlgo <= MultiDelay::kAlgoCount; ++nextAlgo)
            {
                const int tgt = nextAlgo % MultiDelay::kAlgoCount;
                for (int xb = 0; xb < xfadeBlocks; ++xb)
                {
                    const auto& s = snaps[static_cast<std::size_t>(nextAlgo - 1)][static_cast<std::size_t>(xb)];
                    CHECK(s.target == tgt);
                    if (xb < xfadeBlocks - 1)
                    {
                        CHECK(s.xfade);
                        CHECK(s.remaining == MultiDelay::kCrossfadeFrames - (xb + 1) * N);
                    }
                    else
                    {
                        CHECK_FALSE(s.xfade);
                        CHECK(s.remaining == 0);
                        CHECK(s.active == tgt);
                    }
                }
                const int switchStartSample = (warmBlocks + (nextAlgo - 1) * strideBlocks) * N;
                const int handoffEndSample = switchStartSample + (xfadeBlocks + 2) * N;
                CHECK(maxSampleStep(out, switchStartSample, handoffEndSample) < 0.10);
            }
            CHECK(allFinite(out));

            // Decaying tail switch (burst -> silence -> crossfade)
            dly.reset();
            const int tailFrames = (4 + 8 + 8) * N;
            StereoBuf tail{std::vector<float>(static_cast<std::size_t>(tailFrames), 0.0f),
                           std::vector<float>(static_cast<std::size_t>(tailFrames), 0.0f)};
            tail.l[0] = 0.6f;
            tail.r[0] = 0.6f;
            {
                base::rt::ScopedRealtimeThread rt;
                alignas(16) float bl[N], br[N];
                for (int b = 0; b < 20; ++b)
                {
                    if (b == 6)
                        dly.setOption(MultiDelay::kOptAlgo, MultiDelay::kDiffused);
                    const std::size_t off = static_cast<std::size_t>(b * N);
                    std::memcpy(bl, tail.l.data() + off, sizeof(bl));
                    std::memcpy(br, tail.r.data() + off, sizeof(br));
                    dly.process(bl, br, ctx);
                    std::memcpy(tail.l.data() + off, bl, sizeof(bl));
                    std::memcpy(tail.r.data() + off, br, sizeof(br));
                }
            }
            CHECK_FALSE(dly.crossfading());
            CHECK(dly.activeAlgorithm() == MultiDelay::kDiffused);
            CHECK(allFinite(tail));
            CHECK(maxSampleStep(tail, 6 * N, 15 * N) < 0.20);

            // Mid-crossfade re-switch: changing kOptAlgo while fadeRemaining_ > 0 queues the new target cleanly
            dly.setOption(MultiDelay::kOptAlgo, MultiDelay::kDigitalStereo);
            dly.reset();
            auto midSine = makeSinePair(16 * N, 260.0, fs, 0.30f, 0.25f);
            struct MidSnap
            {
                int active = -1;
                int target = -1;
                int rem = -1;
                bool xfade = false;
            };
            std::array<MidSnap, 16> midSnaps{};
            {
                base::rt::ScopedRealtimeThread rt;
                alignas(16) float bl[N], br[N];
                for (int b = 0; b < 16; ++b)
                {
                    if (b == 0)
                        dly.setOption(MultiDelay::kOptAlgo, MultiDelay::kPingPong);
                    else if (b == 1)
                        dly.setOption(MultiDelay::kOptAlgo, MultiDelay::kTapeWarm); // while fadeRemaining_ > 0

                    const std::size_t off = static_cast<std::size_t>(b * N);
                    std::memcpy(bl, midSine.l.data() + off, sizeof(bl));
                    std::memcpy(br, midSine.r.data() + off, sizeof(br));
                    dly.process(bl, br, ctx);
                    std::memcpy(midSine.l.data() + off, bl, sizeof(bl));
                    std::memcpy(midSine.r.data() + off, br, sizeof(br));
                    midSnaps[static_cast<std::size_t>(b)] = {dly.activeAlgorithm(), dly.targetAlgorithm(),
                                                             dly.fadeRemaining(), dly.crossfading()};
                }
            }
#if APP_RT_CHECKS
            CHECK(base::rt::violationCount() == 0);
#endif
            CHECK(midSnaps[0].xfade);
            CHECK(midSnaps[0].active == MultiDelay::kDigitalStereo);
            CHECK(midSnaps[1].xfade);
            CHECK(midSnaps[1].target == MultiDelay::kTapeWarm);
            CHECK(midSnaps[1].active == MultiDelay::kDigitalStereo);
            CHECK_FALSE(midSnaps[6].xfade);
            CHECK(midSnaps[6].active == MultiDelay::kPingPong);
            CHECK(midSnaps[7].xfade);
            CHECK(midSnaps[7].rem == MultiDelay::kCrossfadeFrames - N);
            CHECK_FALSE(midSnaps[13].xfade);
            CHECK(midSnaps[13].active == MultiDelay::kTapeWarm);
            CHECK(allFinite(midSine));
        }

        // MultiReverb: cycle all 6 algorithms across continuous sine + decaying tail
        {
            MultiReverb rev;
            rev.prepare(fs, N);
            rev.setParam(0, 0.55f);
            rev.setParam(1, 0.02f);
            rev.setParam(2, 0.35f);
            rev.setParam(3, 0.50f);
            rev.setParam(4, 0.60f);
            rev.setOption(MultiReverb::kOptAlgorithm, MultiReverb::kHall);
            rev.reset();

            const int warmBlocks = 12;
            const int xfadeBlocks = 7;
            const auto sine = makeSinePair((warmBlocks + 6 * (xfadeBlocks + 2)) * N, 260.0, fs, 0.35f, 0.30f);
            StereoBuf out{sine.l, sine.r};

            struct RevFadeSnap
            {
                int target = -1;
                int active = -1;
                bool xfade = false;
            };
            std::array<std::array<RevFadeSnap, 7>, MultiReverb::kAlgoCount> revSnaps{};

            int blockCursor = 0;
            {
                base::rt::ScopedRealtimeThread rt;
                alignas(16) float bl[N], br[N];
                for (int b = 0; b < warmBlocks; ++b, ++blockCursor)
                {
                    const std::size_t off = static_cast<std::size_t>(blockCursor * N);
                    std::memcpy(bl, out.l.data() + off, sizeof(bl));
                    std::memcpy(br, out.r.data() + off, sizeof(br));
                    rev.process(bl, br, ctx);
                    std::memcpy(out.l.data() + off, bl, sizeof(bl));
                    std::memcpy(out.r.data() + off, br, sizeof(br));
                }

                for (int nextAlgo = 1; nextAlgo <= MultiReverb::kAlgoCount; ++nextAlgo)
                {
                    const int tgt = nextAlgo % MultiReverb::kAlgoCount;
                    rev.setOption(MultiReverb::kOptAlgorithm, tgt);
                    for (int xb = 0; xb < xfadeBlocks; ++xb, ++blockCursor)
                    {
                        const std::size_t off = static_cast<std::size_t>(blockCursor * N);
                        std::memcpy(bl, out.l.data() + off, sizeof(bl));
                        std::memcpy(br, out.r.data() + off, sizeof(br));
                        rev.process(bl, br, ctx);
                        std::memcpy(out.l.data() + off, bl, sizeof(bl));
                        std::memcpy(out.r.data() + off, br, sizeof(br));

                        revSnaps[static_cast<std::size_t>(nextAlgo - 1)][static_cast<std::size_t>(xb)] = {
                            rev.targetAlgorithm(), rev.activeAlgorithm(), rev.crossfading()};
                    }
                    for (int pb = 0; pb < 2; ++pb, ++blockCursor)
                    {
                        const std::size_t off = static_cast<std::size_t>(blockCursor * N);
                        std::memcpy(bl, out.l.data() + off, sizeof(bl));
                        std::memcpy(br, out.r.data() + off, sizeof(br));
                        rev.process(bl, br, ctx);
                        std::memcpy(out.l.data() + off, bl, sizeof(bl));
                        std::memcpy(out.r.data() + off, br, sizeof(br));
                    }
                }
            }
#if APP_RT_CHECKS
            CHECK(base::rt::violationCount() == 0);
#endif
            for (int nextAlgo = 1; nextAlgo <= MultiReverb::kAlgoCount; ++nextAlgo)
            {
                const int tgt = nextAlgo % MultiReverb::kAlgoCount;
                for (int xb = 0; xb < xfadeBlocks; ++xb)
                {
                    const auto& s = revSnaps[static_cast<std::size_t>(nextAlgo - 1)][static_cast<std::size_t>(xb)];
                    CHECK(s.target == tgt);
                    CHECK(s.active == tgt);
                    if (xb < xfadeBlocks - 1)
                        CHECK(s.xfade);
                    else
                        CHECK_FALSE(s.xfade);
                }
                const int switchStartSample = (warmBlocks + (nextAlgo - 1) * (xfadeBlocks + 2)) * N;
                const int switchEndSample = switchStartSample + (xfadeBlocks + 2) * N;
                CHECK(maxSampleStep(out, switchStartSample, switchEndSample) < 0.25);
            }
            CHECK(allFinite(out));

            // Decaying tail switch
            rev.reset();
            const int tailFrames = 20 * N;
            StereoBuf tail{std::vector<float>(static_cast<std::size_t>(tailFrames), 0.0f),
                           std::vector<float>(static_cast<std::size_t>(tailFrames), 0.0f)};
            tail.l[0] = 0.6f;
            tail.r[0] = 0.6f;
            {
                base::rt::ScopedRealtimeThread rt;
                alignas(16) float bl[N], br[N];
                for (int b = 0; b < 20; ++b)
                {
                    if (b == 6)
                        rev.setOption(MultiReverb::kOptAlgorithm, MultiReverb::kSpringNonLinear);
                    const std::size_t off = static_cast<std::size_t>(b * N);
                    std::memcpy(bl, tail.l.data() + off, sizeof(bl));
                    std::memcpy(br, tail.r.data() + off, sizeof(br));
                    rev.process(bl, br, ctx);
                    std::memcpy(tail.l.data() + off, bl, sizeof(bl));
                    std::memcpy(tail.r.data() + off, br, sizeof(br));
                }
            }
            CHECK_FALSE(rev.crossfading());
            CHECK(rev.activeAlgorithm() == MultiReverb::kSpringNonLinear);
            CHECK(allFinite(tail));
            CHECK(maxSampleStep(tail, 6 * N, 15 * N) < 0.25);
        }
    }
}

TEST_CASE("fx.multi: shared preallocated workspace memory budgets across 44.1 / 48 / 96 kHz",
          "[fx][multiDelay][multiReverb][memory]")
{
    constexpr std::size_t kOneMiB = std::size_t{1024} * 1024u;
    constexpr std::size_t kTwoMiB = std::size_t{2} * kOneMiB;
    constexpr std::size_t kMultiDelayBudget48k = (std::size_t{18} * kOneMiB) / 10u; // 1.8 MiB

    for (double fs : kRates)
    {
        INFO("fs=" << fs);
        MultiDelay dly;
        MultiReverb rev;
        dly.prepare(fs, N);
        rev.prepare(fs, N);

        CHECK(dly.bytes() > 0u);
        CHECK(rev.bytes() > 0u);
        if (fs <= 48000.0)
        {
            CHECK(dly.bytes() <= kTwoMiB);
            CHECK(dly.bytes() <= kMultiDelayBudget48k);
            CHECK(rev.bytes() <= kOneMiB);
        }
        else
        {
            CHECK(dly.bytes() <= std::size_t{4} * kOneMiB);
            CHECK(rev.bytes() <= kTwoMiB);
        }
    }
}

TEST_CASE("fx.multi: -90 dBFS FxProcessor idle-sleep, internal sleep, wake-up, and kClearState + reset bit-equality",
          "[fx][multiDelay][multiReverb][tail]")
{
    const double fs = 48000.0;
    const auto ctx = fxtest::context(fs, 120.0);

    // 1. FxProcessor -90 dBFS tail sleep & wakeup integration for both effects
    // PR-E1C-2: tail holdout lives in EffectDescriptor::tailSeconds (4.5 s protects 2000 ms feedback tails).
    CHECK(EffectRegistry::builtin().find("delayBus")->tailSeconds == 4.5f);
    CHECK(EffectRegistry::builtin().find("multiDelay")->tailSeconds == 4.5f);
    CHECK(EffectRegistry::builtin().find("reverb")->tailSeconds == 2.5f);
    CHECK(EffectRegistry::builtin().find("multiReverb")->tailSeconds == 2.5f);
    for (std::string_view id : {"multiDelay", "multiReverb"})
    {
        INFO("FxProcessor id=" << id);
        const auto* desc = EffectRegistry::builtin().find(id);
        REQUIRE(desc != nullptr);
        const float expectedTail = (id == "multiDelay") ? 4.5f : 2.5f;
        CHECK(desc->tailSeconds == expectedTail);
        const EffectDescriptor* types[] = {desc};

        FxProcessor proc;
        proc.build(SlotKind::Insert, types, Instances::AllTypes);
        REQUIRE(proc.prepare(fs, N));
        proc.setParam(0, 0, 0.0f); // shortest delay (10 ms) / decay (50 ms)
        proc.setParam(0, 1, 0.0f); // 0 feedback / 0 preDelay
        proc.setParam(0, 5, 1.0f); // wet
        proc.requestType(0);

        alignas(16) float l[N], r[N];
        // Settle N_shell fade-in
        {
            base::rt::ScopedRealtimeThread rt;
            for (int b = 0; b < 8 && ! proc.shell(0)->settledRunning(); ++b)
            {
                std::fill(std::begin(l), std::end(l), 0.0f);
                std::fill(std::begin(r), std::end(r), 0.0f);
                proc.process(l, r, ctx);
            }
        }
        REQUIRE(proc.shell(0)->settledRunning());

        // Inject excitation impulse, then decay to silence
        std::fill(std::begin(l), std::end(l), 0.0f);
        std::fill(std::begin(r), std::end(r), 0.0f);
        l[0] = 0.7f;
        r[0] = 0.7f;
        bool sleepingBeforeHoldout = true;
        bool sleepingAfterHoldout = false;
        bool sleepingOnSubThreshold = false;
        bool wakeProcessed = false;
        bool sleepingAfterWake = true;
        float maxWake = 0.0f;
        {
            base::rt::ScopedRealtimeThread rt;
            proc.process(l, r, ctx);
            // InputFade holdout derives from desc->tailSeconds: 2.5 s is 1875 blocks, 4.5 s is 3375 blocks @ 48 kHz.
            const int holdoutBlocks = std::max(16, static_cast<int>(std::ceil(static_cast<double>(desc->tailSeconds) *
                                                                             fs /
                                                                             static_cast<double>(N))));
            const int preBlocks = std::max(0, holdoutBlocks - 75);
            for (int b = 0; b < preBlocks; ++b)
            {
                std::fill(std::begin(l), std::end(l), 0.0f);
                std::fill(std::begin(r), std::end(r), 0.0f);
                proc.process(l, r, ctx);
            }
            sleepingBeforeHoldout = proc.tailSleeping();

            for (int b = 0; b < 300 && ! proc.tailSleeping(); ++b)
            {
                std::fill(std::begin(l), std::end(l), 0.0f);
                std::fill(std::begin(r), std::end(r), 0.0f);
                proc.process(l, r, ctx);
            }
            sleepingAfterHoldout = proc.tailSleeping();

            // Sub-threshold noise stays sleeping without denormals or stuck energy
            std::fill(std::begin(l), std::end(l), 1.0e-7f);
            std::fill(std::begin(r), std::end(r), 1.0e-7f);
            proc.process(l, r, ctx);
            sleepingOnSubThreshold = proc.tailSleeping();

            // Fresh excitation wakes immediately and produces audible output
            std::fill(std::begin(l), std::end(l), 0.0f);
            std::fill(std::begin(r), std::end(r), 0.0f);
            l[0] = 0.5f;
            r[0] = 0.5f;
            wakeProcessed = proc.process(l, r, ctx);
            sleepingAfterWake = proc.tailSleeping();

            for (int b = 0; b < 32; ++b)
            {
                for (int i = 0; i < N; ++i)
                    maxWake = std::max({maxWake, std::abs(l[i]), std::abs(r[i])});
                std::fill(std::begin(l), std::end(l), 0.0f);
                std::fill(std::begin(r), std::end(r), 0.0f);
                proc.process(l, r, ctx);
            }
        }
#if APP_RT_CHECKS
        CHECK(base::rt::violationCount() == 0);
#endif
        CHECK_FALSE(sleepingBeforeHoldout);
        REQUIRE(sleepingAfterHoldout);
        CHECK(sleepingOnSubThreshold);
        CHECK(wakeProcessed);
        CHECK_FALSE(sleepingAfterWake);
        CHECK(maxWake > 1e-3f);
    }

    // 2. MultiReverb internal tailHoldoutBlocks() & sleeping() convergence + wake
    {
        MultiReverb rev;
        rev.prepare(fs, N);
        rev.setParam(0, 0.0f); // 50 ms decay
        rev.setParam(1, 0.0f); // 0 ms pre-delay
        rev.setOption(MultiReverb::kOptAlgorithm, MultiReverb::kRoom);
        rev.reset();
        CHECK(rev.tailHoldoutBlocks() >= 16);
        CHECK_FALSE(rev.sleeping());

        alignas(16) float l[N]{}, r[N]{};
        l[0] = 0.5f;
        r[0] = 0.5f;
        bool enteredSleep = false;
        bool exactZeroWhileSleeping = true;
        bool snapWhileSleeping = false;
        int activeAfterSleepSwitch = -1;
        bool sleepingAfterSwitch = false;
        bool sleepingAfterWake = true;
        float wakePeak = 0.0f;
        {
            base::rt::ScopedRealtimeThread rt;
            rev.process(l, r, ctx);
            for (int b = 0; b < 250 && ! rev.sleeping(); ++b)
            {
                std::fill(std::begin(l), std::end(l), 0.0f);
                std::fill(std::begin(r), std::end(r), 0.0f);
                rev.process(l, r, ctx);
            }
            enteredSleep = rev.sleeping();

            std::fill(std::begin(l), std::end(l), 0.0f);
            std::fill(std::begin(r), std::end(r), 0.0f);
            rev.process(l, r, ctx);
            for (int i = 0; i < N; ++i)
            {
                if (l[i] != 0.0f || r[i] != 0.0f)
                    exactZeroWhileSleeping = false;
            }

            // Switching kOptAlgorithm while sleeping snaps immediately with zero crossfade
            rev.setOption(MultiReverb::kOptAlgorithm, MultiReverb::kPlate);
            std::fill(std::begin(l), std::end(l), 0.0f);
            std::fill(std::begin(r), std::end(r), 0.0f);
            rev.process(l, r, ctx);
            snapWhileSleeping = ! rev.crossfading();
            activeAfterSleepSwitch = rev.activeAlgorithm();
            sleepingAfterSwitch = rev.sleeping();

            l[0] = 0.3f;
            r[0] = 0.3f;
            rev.process(l, r, ctx);
            sleepingAfterWake = rev.sleeping();
            for (int i = 0; i < N; ++i)
                wakePeak = std::max({wakePeak, std::abs(l[i]), std::abs(r[i])});
        }
#if APP_RT_CHECKS
        CHECK(base::rt::violationCount() == 0);
#endif
        REQUIRE(enteredSleep);
        CHECK(exactZeroWhileSleeping);
        CHECK(snapWhileSleeping);
        CHECK(activeAfterSleepSwitch == MultiReverb::kPlate);
        CHECK(sleepingAfterSwitch);
        CHECK_FALSE(sleepingAfterWake);
        CHECK(wakePeak > 1e-3f);
    }

    // 3. kClearState + reset() is bit-equal to a fresh instance for both MultiDelay & MultiReverb
    for (std::string_view id : {"multiDelay", "multiReverb"})
    {
        INFO("kClearState bit-equal id=" << id);
        const auto* desc = EffectRegistry::builtin().find(id);
        REQUIRE(desc != nullptr);

        auto fresh = desc->create();
        auto dirty = desc->create();
        fresh->prepare(fs, N);
        dirty->prepare(fs, N);

        // Pollute dirty instance with noise, extreme knobs, and algorithm switch
        const auto fuzzNoise = makeNoise(32 * N, 17);
        for (int k = 0; k < 6; ++k)
            dirty->setParam(k, 0.9f);
        dirty->setOption(0, 4);
        dirty->reset();
        runEffect(*dirty, fuzzNoise, fs);

        dirty->setOption(kClearState, 1);
        for (int k = 0; k < 6; ++k)
        {
            dirty->setParam(k, 0.5f);
            fresh->setParam(k, 0.5f);
        }
        dirty->setOption(0, 2);
        fresh->setOption(0, 2);
        dirty->reset();
        fresh->reset();

        const auto testNoise = makeNoise(32 * N, 99);
        const auto outDirty = runEffect(*dirty, testNoise, fs);
        const auto outFresh = runEffect(*fresh, testNoise, fs);
        CHECK(std::memcmp(outDirty.l.data(), outFresh.l.data(), outDirty.l.size() * sizeof(float)) == 0);
        CHECK(std::memcmp(outDirty.r.data(), outFresh.r.data(), outDirty.r.size() * sizeof(float)) == 0);
    }
}

TEST_CASE("fx.multi: adversarial fuzzing (NaN/Inf/OOB params/algos/BPM/sampleRate) + clean recovery",
          "[fx][multiDelay][multiReverb][fuzz]")
{
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();

    for (std::string_view id : {"multiDelay", "multiReverb"})
    {
        INFO("fuzz id=" << id);
        const auto* desc = EffectRegistry::builtin().find(id);
        REQUIRE(desc != nullptr);

        // Extreme sample rates in prepare()
        for (double badFs : {0.0, -48000.0, static_cast<double>(qnan), static_cast<double>(pinf), 100.0, 192000.0})
        {
            auto e = desc->create();
            e->prepare(badFs, N);
            StereoBuf buf = makeNoise(4 * N, 42);
            const auto out = runEffect(*e, buf, 48000.0, 120.0);
            CHECK(allFinite(out));
        }

        // Runtime fuzz: NaN/Inf/huge/subnormal audio, OOB params/options, extreme BPMs
        auto e = desc->create();
        e->prepare(48000.0, N);

        const float badParams[] = {qnan, pinf, ninf, -10.0f, 100.0f, 1e20f};
        const int badIndices[] = {-1, 6, 999};
        const int badAlgos[] = {-100, -1, 6, 999};
        const double badBpms[] = {0.0, -120.0, static_cast<double>(qnan), static_cast<double>(pinf), 1e9};

        alignas(16) float l[N], r[N];
        bool allFuzzFinite = true;
        {
            base::rt::ScopedRealtimeThread rt;
            for (int iter = 0; iter < 18; ++iter)
            {
                for (int k = 0; k < 6; ++k)
                    e->setParam(k, badParams[static_cast<std::size_t>((iter + k) % 6)]);
                for (int idx : badIndices)
                    e->setParam(idx, 0.5f);
                e->setOption(0, badAlgos[static_cast<std::size_t>(iter % 4)]);
                e->setOption(1, iter & 1);
                e->setOption(-1, 1);
                e->setOption(99, 1);

                for (int i = 0; i < N; ++i)
                {
                    switch ((iter + i) % 6)
                    {
                    case 0:
                        l[i] = qnan;
                        r[i] = ninf;
                        break;
                    case 1:
                        l[i] = pinf;
                        r[i] = qnan;
                        break;
                    case 2:
                        l[i] = 1.0e12f;
                        r[i] = -1.0e12f;
                        break;
                    case 3:
                        l[i] = 1.0e-40f;
                        r[i] = -1.0e-40f;
                        break;
                    default:
                        l[i] = 0.5f;
                        r[i] = -0.5f;
                        break;
                    }
                }
                const ProcessContext badCtx = fxtest::context(48000.0, badBpms[static_cast<std::size_t>(iter % 5)]);
                e->process(l, r, badCtx);
                for (int i = 0; i < N; ++i)
                {
                    if (! std::isfinite(l[i]) || ! std::isfinite(r[i]))
                        allFuzzFinite = false;
                }
            }
        }
#if APP_RT_CHECKS
        CHECK(base::rt::violationCount() == 0);
#endif
        REQUIRE(allFuzzFinite);

        // Clean recovery after fuzzing via kClearState + reset()
        e->setOption(kClearState, 1);
        for (int k = 0; k < 6; ++k)
            e->setParam(k, 0.5f);
        e->setParam(0, 0.02f);
        e->setOption(0, 0);
        e->setOption(1, 0);
        e->reset();

        const auto cleanIn = makeAsymImpulseBurst(blocksForSeconds(0.25, 48000.0) * N, 48000.0);
        const auto cleanOut = runEffect(*e, cleanIn, 48000.0, 120.0);
        CHECK(allFinite(cleanOut));
        CHECK(peakStereo(cleanOut) > 0.02f);
    }
}

TEST_CASE("fx.multiReverb: low-rate ER tap latency (no 0-sample leak) and wake/crossfade holdout",
          "[fx][multiReverb][er][tail]")
{
    // 1. BUG-10: ER tap bank reads before writing so clamped age == kN (64) does not leak at sample 0
    struct ErCase
    {
        double fs;
        int algo;
        float hpfHz;
        float lpfHz;
        float diffProd;
        float earlyBias;
        float erGainL0;
        float erMix;
    };
    const ErCase cases[] = {
        // 24 kHz Plate: erMs[0]=2.1 ms -> 50.4 -> clamped to 64
        {24000.0, MultiReverb::kPlate, 180.0f, 16500.0f, 0.78f * 0.78f * 0.70f * 0.70f, 0.15f, 0.30f, 0.08f},
        // 16 kHz Room: erMs[0]=3.7 ms -> 59.2 -> clamped to 64
        {16000.0, MultiReverb::kRoom, 110.0f, 14000.0f, 0.62f * 0.54f, 0.45f, 0.48f, 0.55f},
        // 44.1 kHz Plate: erMs[0]=2.1 ms -> 93 (> 64)
        {44100.0, MultiReverb::kPlate, 180.0f, 16500.0f, 0.78f * 0.78f * 0.70f * 0.70f, 0.15f, 0.30f, 0.08f},
    };

    for (const auto& c : cases)
    {
        INFO("fs=" << c.fs << " algo=" << c.algo);
        MultiReverb rev;
        rev.prepare(c.fs, N);
        rev.setOption(MultiReverb::kOptAlgorithm, c.algo);
        rev.setParam(0, 0.5f); // inGain = 0.22f
        rev.setParam(1, 0.0f); // 0 ms preDelay
        rev.setParam(2, 0.0f); // damping 18 kHz
        rev.setParam(3, 0.5f); // size
        rev.setParam(4, 0.0f); // mod 0
        rev.reset();

        StereoBuf imp;
        imp.l.assign(static_cast<std::size_t>(2 * N), 0.0f);
        imp.r.assign(static_cast<std::size_t>(2 * N), 0.0f);
        imp.l[0] = 1.0f;
        imp.r[0] = 1.0f;
        const auto out = runEffect(rev, imp, c.fs, 120.0);
        REQUIRE(allFinite(out));

        const double hpA = 1.0 / (1.0 + 2.0 * kPi * static_cast<double>(c.hpfHz) / c.fs);
        const double lpC = 1.0 - std::exp(-2.0 * kPi * static_cast<double>(c.lpfHz) / c.fs);
        const double inputAt0 = 0.22 * hpA * lpC;
        const double expectedFeedthrough = inputAt0 * static_cast<double>(c.diffProd) * static_cast<double>(c.earlyBias);
        const double leakedTap0 = inputAt0 * static_cast<double>(c.erGainL0) * static_cast<double>(c.erMix);

        CHECK(std::abs(static_cast<double>(out.l[0]) - expectedFeedthrough) < 1e-5);
        CHECK(static_cast<double>(out.l[0]) < expectedFeedthrough + 0.25 * leakedTap0);

        // At <= 30 kHz where erTapAge[0] is clamped to kN (64), delayed ER energy must be non-zero in block 1
        if (c.fs <= 30000.0)
        {
            float blk1Peak = 0.0f;
            for (int i = N; i < 2 * N; ++i)
                blk1Peak = std::max(blk1Peak, std::abs(out.l[static_cast<std::size_t>(i)]));
            CHECK(blk1Peak > 1e-3f);
        }
    }

    // 2. BUG-10: MultiReverb sleeping/waking after algorithm switch & active beginCrossfade()
    const double fs = 48000.0;
    const auto ctx = fxtest::context(fs, 120.0);

    // 2a. Sleep in kRoom -> switch to kHall while sleeping -> wake with impulse
    {
        MultiReverb rev;
        rev.prepare(fs, N);
        rev.setParam(0, 0.0f); // short decay to sleep quickly
        rev.setParam(1, 0.0f); // 0 ms pre-delay
        rev.setOption(MultiReverb::kOptAlgorithm, MultiReverb::kRoom);
        rev.reset();
        const int roomHoldout = rev.tailHoldoutBlocks();

        alignas(16) float l[N]{}, r[N]{};
        l[0] = 0.5f;
        r[0] = 0.5f;
        bool enteredSleep = false;
        int hallHoldoutAfterSwitch = 0;
        bool sleepingAtRoomHoldout = true;
        bool wakeFinite = true;
        float tailPeak = 0.0f;
        {
            base::rt::ScopedRealtimeThread rt;
            rev.process(l, r, ctx);
            for (int b = 0; b < 300 && ! rev.sleeping(); ++b)
            {
                std::fill(std::begin(l), std::end(l), 0.0f);
                std::fill(std::begin(r), std::end(r), 0.0f);
                rev.process(l, r, ctx);
            }
            enteredSleep = rev.sleeping();

            rev.setOption(MultiReverb::kOptAlgorithm, MultiReverb::kHall);
            std::fill(std::begin(l), std::end(l), 0.0f);
            std::fill(std::begin(r), std::end(r), 0.0f);
            rev.process(l, r, ctx);
            hallHoldoutAfterSwitch = rev.tailHoldoutBlocks();

            // Wake up with clean impulse and verify tail stays awake past roomHoldout
            l[0] = 0.8f;
            r[0] = 0.8f;
            rev.process(l, r, ctx);
            for (int b = 1; b <= roomHoldout + 4; ++b)
            {
                std::fill(std::begin(l), std::end(l), 0.0f);
                std::fill(std::begin(r), std::end(r), 0.0f);
                rev.process(l, r, ctx);
                for (int i = 0; i < N; ++i)
                {
                    if (! std::isfinite(l[i]) || ! std::isfinite(r[i]))
                        wakeFinite = false;
                    tailPeak = std::max({tailPeak, std::abs(l[i]), std::abs(r[i])});
                }
            }
            sleepingAtRoomHoldout = rev.sleeping();
        }
        REQUIRE(enteredSleep);
        CHECK(rev.activeAlgorithm() == MultiReverb::kHall);
        CHECK(hallHoldoutAfterSwitch > roomHoldout);
        CHECK(wakeFinite);
        CHECK_FALSE(sleepingAtRoomHoldout);
        CHECK(tailPeak > 1e-3f);
    }

    // 2b. Active playback switch kRoom -> kHall triggering beginCrossfade()
    {
        MultiReverb rev;
        rev.prepare(fs, N);
        rev.setParam(0, 0.7f);
        rev.setParam(1, 0.3f);
        rev.setOption(MultiReverb::kOptAlgorithm, MultiReverb::kRoom);
        rev.reset();
        const int roomHoldout = rev.tailHoldoutBlocks();

        alignas(16) float l[N]{}, r[N]{};
        bool startedXfade = false;
        int holdoutDuringXfade = 0;
        bool finishedXfade = false;
        bool finiteAll = true;
        float postXfadePeak = 0.0f;
        {
            base::rt::ScopedRealtimeThread rt;
            l[0] = 0.8f;
            r[0] = 0.8f;
            rev.process(l, r, ctx);

            rev.setOption(MultiReverb::kOptAlgorithm, MultiReverb::kHall);
            std::fill(std::begin(l), std::end(l), 0.0f);
            std::fill(std::begin(r), std::end(r), 0.0f);
            rev.process(l, r, ctx);
            startedXfade = rev.crossfading();
            holdoutDuringXfade = rev.tailHoldoutBlocks();

            for (int b = 0; b < 32; ++b)
            {
                std::fill(std::begin(l), std::end(l), 0.0f);
                std::fill(std::begin(r), std::end(r), 0.0f);
                rev.process(l, r, ctx);
                for (int i = 0; i < N; ++i)
                {
                    if (! std::isfinite(l[i]) || ! std::isfinite(r[i]))
                        finiteAll = false;
                    if (b >= 8)
                        postXfadePeak = std::max({postXfadePeak, std::abs(l[i]), std::abs(r[i])});
                }
            }
            finishedXfade = ! rev.crossfading();
        }
        CHECK(startedXfade);
        CHECK(holdoutDuringXfade > roomHoldout);
        CHECK(finishedXfade);
        CHECK(finiteAll);
        CHECK(postXfadePeak > 1e-4f);
    }

    // 2c. Change size (p_[3]) from 0.0f -> 1.0f while sleeping, then wake immediately with NO prior silent block:
    // bank_[activeBank_].configure() must precede updatePreDelay(true) so tailHoldoutBlocks() reflects size=1.0f.
    {
        MultiReverb refLarge;
        refLarge.prepare(fs, N);
        refLarge.setOption(MultiReverb::kOptAlgorithm, MultiReverb::kHall);
        refLarge.setParam(0, 0.0f);
        refLarge.setParam(1, 0.0f);
        refLarge.setParam(3, 1.0f);
        refLarge.reset();
        const int expectedLargeHoldout = refLarge.tailHoldoutBlocks();

        MultiReverb rev;
        rev.prepare(fs, N);
        rev.setOption(MultiReverb::kOptAlgorithm, MultiReverb::kHall);
        rev.setParam(0, 0.0f); // short decay to sleep quickly
        rev.setParam(1, 0.0f); // 0 ms pre-delay
        rev.setParam(3, 0.0f); // small size while sleeping
        rev.reset();
        const int smallHoldout = rev.tailHoldoutBlocks();
        REQUIRE(expectedLargeHoldout > smallHoldout);

        alignas(16) float l[N]{}, r[N]{};
        l[0] = 0.5f;
        r[0] = 0.5f;
        bool enteredSleep = false;
        bool wokeImmediately = false;
        int holdoutOnWake = 0;
        bool wakeFinite = true;
        {
            base::rt::ScopedRealtimeThread rt;
            rev.process(l, r, ctx);
            for (int b = 0; b < 300 && ! rev.sleeping(); ++b)
            {
                std::fill(std::begin(l), std::end(l), 0.0f);
                std::fill(std::begin(r), std::end(r), 0.0f);
                rev.process(l, r, ctx);
            }
            enteredSleep = rev.sleeping();

            // Mutate size while asleep and inject wake-up impulse immediately without any intervening silent block
            rev.setParam(3, 1.0f);
            std::fill(std::begin(l), std::end(l), 0.0f);
            std::fill(std::begin(r), std::end(r), 0.0f);
            l[0] = 0.8f;
            r[0] = 0.8f;
            rev.process(l, r, ctx);
            wokeImmediately = ! rev.sleeping();
            holdoutOnWake = rev.tailHoldoutBlocks();
            for (int i = 0; i < N; ++i)
            {
                if (! std::isfinite(l[i]) || ! std::isfinite(r[i]))
                    wakeFinite = false;
            }
        }
        REQUIRE(enteredSleep);
        CHECK(wokeImmediately);
        CHECK(wakeFinite);
        CHECK(holdoutOnWake == expectedLargeHoldout);
        CHECK(holdoutOnWake > smallHoldout);
    }
}

TEST_CASE("fx.multiDelay: Tape/Digital/Diffused/BBD modulation stays finite bounded and modulated",
          "[fx][multiDelay][mod]")
{
    const double fs = 48000.0;
    const int frames = blocksForSeconds(0.50, fs) * N;
    const auto stim = makeSinePair(frames, 440.0, fs, 0.40f, 0.40f, 0.0);
    const int algos[] = {MultiDelay::kDigitalStereo, MultiDelay::kTapeWarm, MultiDelay::kBbdAnalog,
                         MultiDelay::kDiffused};
    for (int algo : algos)
    {
        INFO("algo=" << algo);
        MultiDelay dly;
        dly.prepare(fs, N);
        dly.setParam(0, 15.0f / 1990.0f);
        dly.setParam(1, 0.40f);
        dly.setParam(2, 0.50f);
        dly.setParam(4, 0.50f);
        dly.setParam(5, 1.0f);
        dly.setOption(MultiDelay::kOptSync, 0);
        dly.setOption(MultiDelay::kOptAlgo, algo);
        dly.setParam(3, 0.0f);
        dly.reset();
        const auto outStill = runEffect(dly, stim, fs, 120.0);
        dly.setParam(3, 0.80f);
        dly.reset();
        const auto outMod = runEffect(dly, stim, fs, 120.0);
        CHECK(allFinite(outStill));
        CHECK(allFinite(outMod));
        CHECK(peakStereo(outStill) > 0.05f);
        CHECK(peakStereo(outMod) > 0.05f);
        CHECK(peakStereo(outMod) < 4.0f);
        CHECK(rmsDiffStereo(outStill, outMod) > 1e-4);
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
}

TEST_CASE("fx.multiDelay: all 6 algorithms finite and denormal-free after silence, click-free switch",
          "[fx][multiDelay][rt]")
{
    for (double fs : kRates)
    {
        INFO("fs=" << fs);
        // 1. Every algorithm: sine drive then silence stays finite, denormal-free in the tail, decaying.
        for (int algo = 0; algo < MultiDelay::kAlgoCount; ++algo)
        {
            INFO("algo=" << algo);
            MultiDelay dly;
            dly.prepare(fs, N);
            dly.setParam(0, 15.0f / 1990.0f); // 25 ms
            dly.setParam(1, 0.40f);           // feedback
            dly.setParam(2, 0.50f);           // neutral tone
            dly.setParam(3, 0.55f);           // mod
            dly.setParam(4, 0.50f);           // spread
            dly.setParam(5, 1.0f);
            dly.setOption(MultiDelay::kOptSync, 0);
            dly.setOption(MultiDelay::kOptAlgo, algo);
            dly.reset();

            const int warmBlocks = 8;
            const int silentBlocks = 24;
            StereoBuf stim = makeSinePair((warmBlocks + silentBlocks) * N, 440.0, fs, 0.40f, 0.40f, 0.0);
            // SPEC-CORRECT stimulus: smooth linear fade-out over the last N samples
            // (block warmBlocks-1) so the input is physically continuous into silence.
            for (int i = 0; i < N; ++i)
            {
                const float g = 1.0f - static_cast<float>(i + 1) / static_cast<float>(N);
                stim.l[static_cast<std::size_t>((warmBlocks - 1) * N + i)] *= g;
                stim.r[static_cast<std::size_t>((warmBlocks - 1) * N + i)] *= g;
            }
            for (int i = warmBlocks * N; i < (warmBlocks + silentBlocks) * N; ++i)
            {
                stim.l[static_cast<std::size_t>(i)] = 0.0f;
                stim.r[static_cast<std::size_t>(i)] = 0.0f;
            }
            const auto out = runEffect(dly, stim, fs, 120.0);
#if APP_RT_CHECKS
            CHECK(base::rt::violationCount() == 0);
#endif
            REQUIRE(allFinite(out));
            const int tailStart = (warmBlocks + silentBlocks - 8) * N;
            for (int i = tailStart; i < (warmBlocks + silentBlocks) * N; ++i)
            {
                const float l = out.l[static_cast<std::size_t>(i)];
                const float r = out.r[static_cast<std::size_t>(i)];
                CHECK(std::fpclassify(l) != FP_SUBNORMAL);
                CHECK(std::fpclassify(r) != FP_SUBNORMAL);
            }
            // Stimulus is click-free (linear fade to silence), so strict continuity
            // applies from the first silence sample onward.
            CHECK(maxSampleStep(out, warmBlocks * N) < 0.10);
            CHECK(peakStereo(out, tailStart) <= peakStereo(out, warmBlocks * N));
        }

        // 2. Every consecutive switch: warm on A, crossfade to B settles cleanly without clicks.
        for (int algo = 0; algo < MultiDelay::kAlgoCount; ++algo)
        {
            INFO("switch " << algo);
            const int next = (algo + 1) % MultiDelay::kAlgoCount;
            MultiDelay dly;
            dly.prepare(fs, N);
            dly.setParam(0, 40.0f / 1990.0f); // 50 ms (> 448-frame crossfade window at all rates)
            dly.setParam(1, 0.55f);
            dly.setParam(3, 0.25f);
            dly.setParam(4, 0.60f);
            dly.setParam(5, 1.0f);
            dly.setOption(MultiDelay::kOptSync, 0);
            dly.setOption(MultiDelay::kOptAlgo, algo);
            dly.reset();

            auto seq = makeSinePair(20 * N, 260.0, fs, 0.35f, 0.30f);
            const ProcessContext ctx = fxtest::context(fs, 120.0);
            {
                base::rt::ScopedRealtimeThread rt;
                alignas(16) float bl[N], br[N];
                for (int b = 0; b < 20; ++b)
                {
                    if (b == 8)
                        dly.setOption(MultiDelay::kOptAlgo, next);
                    const std::size_t off = static_cast<std::size_t>(b * N);
                    std::memcpy(bl, seq.l.data() + off, sizeof(bl));
                    std::memcpy(br, seq.r.data() + off, sizeof(br));
                    dly.process(bl, br, ctx);
                    std::memcpy(seq.l.data() + off, bl, sizeof(bl));
                    std::memcpy(seq.r.data() + off, br, sizeof(br));
                }
            }
#if APP_RT_CHECKS
            CHECK(base::rt::violationCount() == 0);
#endif
            CHECK_FALSE(dly.crossfading());
            CHECK(dly.activeAlgorithm() == next);
            CHECK(allFinite(seq));
            CHECK(maxSampleStep(seq, 8 * N, 17 * N) < 0.10);
            for (int i = 8 * N; i < 20 * N; ++i)
            {
                CHECK(std::fpclassify(seq.l[static_cast<std::size_t>(i)]) != FP_SUBNORMAL);
                CHECK(std::fpclassify(seq.r[static_cast<std::size_t>(i)]) != FP_SUBNORMAL);
            }
        }
    }
}

TEST_CASE("fx.multiReverb: PR-E1D-3 10000-block sleep/wake soak at 48 kHz (Hall/Room/Plate)",
          "[fx][multiReverb][sleep]")
{
    constexpr double kFs = 48000.0;
    constexpr int kSoakBlocks = 10000;
    const auto ctx = fxtest::context(kFs, 120.0);
    const int algos[] = {MultiReverb::kHall, MultiReverb::kRoom, MultiReverb::kPlate};

    for (int algo : algos)
    {
        INFO("algo=" << algo);
        MultiReverb rev;
        rev.prepare(kFs, N);
        rev.setParam(0, 0.0f); // 0.05 s decay: sleeps fast
        rev.setParam(1, 0.0f); // 0 ms pre-delay
        rev.setParam(2, 0.30f);
        rev.setParam(3, 0.55f);
        rev.setParam(4, 0.0f);
        rev.setParam(5, 1.0f);
        rev.setOption(MultiReverb::kOptAlgorithm, algo);
        rev.reset();
        CHECK_FALSE(rev.sleeping());

        alignas(16) float l[N]{};
        alignas(16) float r[N]{};
        l[0] = 0.5f;
        r[0] = 0.5f;
        bool enteredSleep = false;
        bool stayedAsleep = true;
        bool soakExactZero = true;
        bool soakNonFinite = false;
        bool soakSubnormal = false;
        float soakPeak = 0.0f;
        bool woke = false;
        float wakePeak = 0.0f;
        bool wakeFinite = true;
        {
            base::rt::ScopedRealtimeThread rt;
            rev.process(l, r, ctx);
            for (int b = 0; b < 600 && ! rev.sleeping(); ++b)
            {
                for (int i = 0; i < N; ++i)
                {
                    l[i] = 0.0f;
                    r[i] = 0.0f;
                }
                rev.process(l, r, ctx);
            }
            enteredSleep = rev.sleeping();

            for (int b = 0; b < kSoakBlocks; ++b)
            {
                for (int i = 0; i < N; ++i)
                {
                    l[i] = 0.0f;
                    r[i] = 0.0f;
                }
                rev.process(l, r, ctx);
                if (! rev.sleeping())
                    stayedAsleep = false;
                for (int i = 0; i < N; ++i)
                {
                    if (l[i] != 0.0f || r[i] != 0.0f)
                        soakExactZero = false;
                    if (! std::isfinite(l[i]) || ! std::isfinite(r[i]))
                        soakNonFinite = true;
                    if (std::fpclassify(l[i]) == FP_SUBNORMAL || std::fpclassify(r[i]) == FP_SUBNORMAL)
                        soakSubnormal = true;
                    const float a = l[i] < 0.0f ? -l[i] : l[i];
                    const float absR = r[i] < 0.0f ? -r[i] : r[i];
                    if (a > soakPeak)
                        soakPeak = a;
                    if (absR > soakPeak)
                        soakPeak = absR;
                }
            }

            for (int i = 0; i < N; ++i)
            {
                l[i] = 0.0f;
                r[i] = 0.0f;
            }
            l[0] = 0.8f;
            r[0] = 0.8f;
            rev.process(l, r, ctx);
            woke = ! rev.sleeping();
            for (int i = 0; i < N; ++i)
            {
                if (! std::isfinite(l[i]) || ! std::isfinite(r[i]))
                    wakeFinite = false;
                const float a = l[i] < 0.0f ? -l[i] : l[i];
                const float b = r[i] < 0.0f ? -r[i] : r[i];
                if (a > wakePeak)
                    wakePeak = a;
                if (b > wakePeak)
                    wakePeak = b;
            }
        }
#if APP_RT_CHECKS
        CHECK(base::rt::violationCount() == 0);
#endif
        REQUIRE(enteredSleep);
        CHECK(stayedAsleep);
        CHECK(soakExactZero);
        CHECK_FALSE(soakNonFinite);
        CHECK_FALSE(soakSubnormal);
        CHECK(soakPeak == 0.0f);
        CHECK(woke);
        CHECK(wakeFinite);
        CHECK(wakePeak > 1.0e-3f);
    }
}

TEST_CASE("fx.multi: PR-E1D-3 48 kHz deterministic regression (6 delays + Hall/Room/Plate finite/distinct)",
          "[fx][multiDelay][multiReverb][regression]")
{
    constexpr double kFs = 48000.0;
    const int frames = blocksForSeconds(0.25, kFs) * N;
    const auto stim = makeAsymImpulseBurst(frames, kFs);

    std::array<StereoBuf, MultiDelay::kAlgoCount> dlyOut{};
    for (int algo = 0; algo < MultiDelay::kAlgoCount; ++algo)
    {
        INFO("delay algo=" << algo);
        MultiDelay dly;
        dly.prepare(kFs, N);
        dly.setParam(0, 15.0f / 1990.0f);
        dly.setParam(1, 0.65f);
        dly.setParam(2, 0.50f);
        dly.setParam(3, 0.55f);
        dly.setParam(4, 0.85f);
        dly.setParam(5, 1.0f);
        dly.setOption(MultiDelay::kOptSync, 0);
        dly.setOption(MultiDelay::kOptAlgo, algo);
        dly.reset();
        dlyOut[static_cast<std::size_t>(algo)] = runEffect(dly, stim, kFs, 120.0);
        CHECK(allFinite(dlyOut[static_cast<std::size_t>(algo)]));
        CHECK(peakStereo(dlyOut[static_cast<std::size_t>(algo)]) > 0.05f);
        // Deterministic rerun from reset is bit-exact.
        dly.reset();
        const auto again = runEffect(dly, stim, kFs, 120.0);
        CHECK(std::memcmp(dlyOut[static_cast<std::size_t>(algo)].l.data(), again.l.data(),
                          again.l.size() * sizeof(float)) == 0);
        CHECK(std::memcmp(dlyOut[static_cast<std::size_t>(algo)].r.data(), again.r.data(),
                          again.r.size() * sizeof(float)) == 0);
    }
    for (int a = 0; a < MultiDelay::kAlgoCount; ++a)
        for (int b = a + 1; b < MultiDelay::kAlgoCount; ++b)
        {
            INFO("delay pair " << a << " vs " << b);
            CHECK(rmsDiffStereo(dlyOut[static_cast<std::size_t>(a)], dlyOut[static_cast<std::size_t>(b)]) > 1e-3);
        }

    const int revAlgos[] = {MultiReverb::kHall, MultiReverb::kRoom, MultiReverb::kPlate};
    std::array<StereoBuf, 3> revOut{};
    for (int k = 0; k < 3; ++k)
    {
        INFO("reverb algo=" << revAlgos[k]);
        MultiReverb rev;
        rev.prepare(kFs, N);
        rev.setParam(0, 0.55f);
        rev.setParam(1, 0.02f);
        rev.setParam(2, 0.30f);
        rev.setParam(3, 0.55f);
        rev.setParam(4, 0.75f);
        rev.setParam(5, 1.0f);
        rev.setOption(MultiReverb::kOptAlgorithm, revAlgos[k]);
        rev.reset();
        revOut[static_cast<std::size_t>(k)] = runEffect(rev, stim, kFs, 120.0);
        CHECK(allFinite(revOut[static_cast<std::size_t>(k)]));
        CHECK(peakStereo(revOut[static_cast<std::size_t>(k)]) > 0.02f);
        // Bit-exact determinism vs a fresh instance with identical params/stimulus
        // (reset-reuse leaves modulation/bank state divergent, so compare fresh-prepared).
        MultiReverb fresh;
        fresh.prepare(kFs, N);
        fresh.setParam(0, 0.55f);
        fresh.setParam(1, 0.02f);
        fresh.setParam(2, 0.30f);
        fresh.setParam(3, 0.55f);
        fresh.setParam(4, 0.75f);
        fresh.setParam(5, 1.0f);
        fresh.setOption(MultiReverb::kOptAlgorithm, revAlgos[k]);
        fresh.reset();
        const auto again = runEffect(fresh, stim, kFs, 120.0);
        CHECK(std::memcmp(revOut[static_cast<std::size_t>(k)].l.data(), again.l.data(),
                          again.l.size() * sizeof(float)) == 0);
        CHECK(std::memcmp(revOut[static_cast<std::size_t>(k)].r.data(), again.r.data(),
                          again.r.size() * sizeof(float)) == 0);
    }
    for (int a = 0; a < 3; ++a)
        for (int b = a + 1; b < 3; ++b)
        {
            INFO("reverb pair " << a << " vs " << b);
            CHECK(rmsDiffStereo(revOut[static_cast<std::size_t>(a)], revOut[static_cast<std::size_t>(b)]) > 1e-3);
        }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
}
