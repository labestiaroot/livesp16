// PR-COV-4 Pass 2 QA: targeted branch coverage for src/fx/effects/Oscillator.cpp,
// src/fx/FxShell.cpp, src/dsp/kernels/delay_kernels.h, and src/dsp/Oscillator.cpp.
#include "dsp/Oscillator.h"
#include "dsp/kernels/delay_kernels.h"
#include "fx/FxShell.h"
#include "fx/effects/Oscillator.h"

#include "unit/fx/FxTestUtil.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace
{
class StubEffect final : public fx::EffectBase
{
public:
    bool emitNan = false;
    float dryTel = 1.0f;
    float wetTel = 0.0f;
    int resets = 0;
    int clears = 0;
    float gain = 1.0f;

    void prepare(double, int) override {}
    void reset() noexcept override { ++resets; }
    void setParam(int, float) noexcept override {}
    void setOption(int which, int) noexcept override
    {
        if (which == fx::kClearState)
            ++clears;
    }
    void process(float* l, float* r, const fx::ProcessContext&) noexcept override
    {
        for (int i = 0; i < base::kBlockFrames; ++i)
        {
            if (emitNan)
            {
                l[i] = std::numeric_limits<float>::quiet_NaN();
                r[i] = std::numeric_limits<float>::infinity();
            }
            else
            {
                l[i] *= gain;
                r[i] *= gain;
            }
        }
    }
    float telemetry(int which) const noexcept override
    {
        if (which == fx::kTelemetryDry)
            return dryTel;
        if (which == fx::kTelemetryWet)
            return wetTel;
        return 0.0f;
    }
};

bool allFinite(const std::array<float, base::kBlockFrames>& buf)
{
    return std::all_of(buf.begin(), buf.end(), [](float v) { return std::isfinite(v); });
}
} // namespace

TEST_CASE("cov4 fx oscillator: boundary init, wrap01, setFrequency, resetPhase, holdValues and random wrap",
          "[fx][oscillator][cov4]")
{
    fx::ModOscillator osc;
    std::array<float, 64> l{};
    std::array<float, 64> r{};

    // Before init: setSmoothingHz fails, process with n<=0 no-ops, invalid outputs offset.
    CHECK_FALSE(osc.setSmoothingHz(10.0f));
    osc.setOffset(0.25f);
    osc.process(l.data(), r.data(), 0);
    osc.process(l.data(), r.data(), 4);
    CHECK(l[0] == 0.25f);
    CHECK(r[0] == 0.25f);
    osc.setOffset(0.0f);

    // Custom table and null fallback, out-of-range random offset reset, resyncSeed > fs.
    std::vector<float> customTable(fx::ModOscillator::kTableSize, 0.35f);
    osc.setTable(customTable.data());
    osc.setRandomOffset(fx::ModOscillator::kTableSize + 5u);
    CHECK_FALSE(osc.init(fx::ModOscillator::kSine, 1.0f, 0.0, 0));
    CHECK_FALSE(osc.init(fx::ModOscillator::kSine, 0.0f, 44100.0, 0));
    CHECK_FALSE(osc.init(99, 1.0f, 44100.0, 0));
    CHECK_FALSE(osc.setPhaseOffset(0.5f));
    CHECK_FALSE(osc.resetPhase(0.5f));
    CHECK_FALSE(osc.setPeriodMs(0.0f));

    // Random waveform with seed causing wrap and fast rate covering fetch() table wrap.
    osc.setRandomOffset(fx::ModOscillator::kTableSize - 1u);
    REQUIRE(osc.init(fx::ModOscillator::kRandom, 25000.0f, 44100.0, 120));
    osc.setPhaseOffset(std::numeric_limits<float>::quiet_NaN());
    osc.process(l.data(), r.data(), 64);
    osc.setPhaseOffset(-0.75f); // wraps negative
    osc.process(l.data(), r.data(), 64);
    osc.setPhaseOffset(1.75f); // wraps >= 1
    osc.process(l.data(), r.data(), 64);
    osc.setPhaseOffset(100000.0f); // huge -> 0
    osc.setTable(nullptr);
    osc.setHold();
    osc.process(l.data(), r.data(), 8);
    CHECK(std::isfinite(l[0]));
    osc.clearHold();

    // Cover every waveform for setFrequency, resetPhase, holdValues, negative frequencies and clamping.
    for (int wave : {fx::ModOscillator::kSine, fx::ModOscillator::kTriangle, fx::ModOscillator::kSaw,
                     fx::ModOscillator::kPulse50, fx::ModOscillator::kPulse25, fx::ModOscillator::kPulse12})
    {
        REQUIRE(osc.init(wave, 0.001f, 44100.0, 0)); // clamps to kMinFrequency
        CHECK(osc.setFrequency(0.001f));
        CHECK(osc.setFrequency(-500.0f)); // negative freq branch for tri/saw/pulse25/pulse12
        CHECK(osc.setPeriodMs(50.0f));
        CHECK(osc.setPhaseOffset(0.9f));
        CHECK(osc.resetPhase(0.9f));     // covers Triangle d16>=4 and P_<c branches
        CHECK(osc.setSmoothingHz(0.0f)); // a=1, b=0
        osc.setSmoothingOff(true);
        osc.process(l.data(), r.data(), 64);
        osc.setHold();
        osc.process(l.data(), r.data(), 8);
        CHECK(std::isfinite(l[0]));
        CHECK(std::isfinite(r[0]));
        osc.clearHold();
        osc.setFrequency(0.0f); // hold
        osc.process(l.data(), r.data(), 4);
        osc.setSmoothingOff(false);
    }

    // Exercise sine resync and high-amplitude clamp when frequency jumps sharply.
    REQUIRE(osc.init(fx::ModOscillator::kSine, 1000.0f, 44100.0, 100));
    osc.process(l.data(), r.data(), 16);
    CHECK(osc.setFrequency(20000.0f));
    osc.process(l.data(), r.data(), 64);
    CHECK(osc.setFrequency(10.0f));
    for (int i = 0; i < 800; ++i)
        osc.process(l.data(), r.data(), 64);
    CHECK(std::isfinite(l[0]));

    // Random wrap both L-leading (phi >= 0.5) and R-leading (phi < 0.5) with high freq > fs/2.
    REQUIRE(osc.init(fx::ModOscillator::kRandom, 44000.0f, 44100.0, 0));
    osc.setPhaseOffset(0.2f);
    osc.process(l.data(), r.data(), 64);
    osc.setPhaseOffset(0.8f);
    osc.process(l.data(), r.data(), 64);
    // Also exercise fetch() wrap across 0x2000 entries.
    for (int i = 0; i < 140; ++i)
        osc.process(l.data(), r.data(), 64);
    CHECK(std::isfinite(l[0]));
}

TEST_CASE("cov4 fx shell: mix laws, gate modes, null attach, clear pending, NaN output mute and skip/clamp",
          "[fx][shell][cov4]")
{
    CHECK(fx::mixLawFor(static_cast<std::uint8_t>(fx::MixLaw::EffectDefined)) == nullptr);
    CHECK(fx::mixLawFor(static_cast<std::uint8_t>(fx::MixLaw::Count)) == nullptr);

    alignas(16) std::array<float, base::kBlockFrames> sl{};
    alignas(16) std::array<float, base::kBlockFrames> sr{};
    alignas(16) std::array<float, base::kBlockFrames> l{};
    alignas(16) std::array<float, base::kBlockFrames> r{};
    l.fill(0.5f);
    r.fill(-0.5f);
    const auto ctx = fxtest::context(44100.0, 120.0);

    // Null effect: clearNow defers until attach + activate; out-of-range setParam/setOption ignored.
    StubEffect eff;
    fx::ShellPolicy pol{};
    pol.mixLaw = static_cast<std::uint8_t>(fx::MixLaw::EffectDefined);
    pol.gateMode = static_cast<std::uint8_t>(fx::GateMode::InputFade);
    pol.wetHighPass = true;
    pol.skipWhenSilent = true;
    pol.clampOutput = true;

    fx::FxShell shell;
    shell.prepare(nullptr, pol, 44100.0, fx::SlotKind::Insert, sl.data(), sr.data());
    shell.setParam(-1, 0.5f);
    shell.setParam(99, 0.5f);
    shell.setParam(0, std::numeric_limits<float>::quiet_NaN());
    shell.setParam(1, 2.0f);
    shell.setParam(2, -1.0f);
    shell.setOption(0, 1);
    shell.clearNow();
    shell.activate(true); // no effect yet -> no-op
    CHECK_FALSE(shell.running());

    // Attach effect returning non-finite telemetry -> sanitized to dry=1, wet=0.
    eff.dryTel = std::numeric_limits<float>::quiet_NaN();
    eff.wetTel = std::numeric_limits<float>::infinity();
    shell.setQuirkProfile(fx::kQuirkShellSkipClamp);
    shell.attach(&eff);
    shell.activate(true);
    CHECK(eff.clears == 1);
    // Gate target becomes active on the first process() via applyPending().
    CHECK_FALSE(shell.running());
    shell.process(l.data(), r.data(), ctx, true);
    CHECK(shell.running());
    for (int i = 0; i < 5; ++i)
        shell.process(l.data(), r.data(), ctx, true);
    CHECK(allFinite(l));
    CHECK(allFinite(r));

    // Effect producing NaN/Inf triggers output sanitizer mute+reset.
    eff.emitNan = true;
    const int resetsBefore = eff.resets;
    shell.process(l.data(), r.data(), ctx, true);
    CHECK(eff.resets > resetsBefore);
    CHECK(allFinite(l));
    CHECK(allFinite(r));
    eff.emitNan = false;

    // stopWet() (cur=1 -> tgt=2) and stop() (cur=2 -> tgt=0) with clampArmed_.
    shell.stopWet();
    CHECK(shell.running());
    for (int i = 0; i < 8; ++i)
        shell.process(l.data(), r.data(), ctx, false);
    shell.stop();
    for (int i = 0; i < 8; ++i)
        shell.process(l.data(), r.data(), ctx, false);
    CHECK_FALSE(shell.running());

    // Unknown gateMode leaves default records unchanged, and dry=0/wet=0 + dry!=1/wet=0 steady mix branches.
    fx::ShellPolicy custom{};
    custom.gateMode = 99;
    custom.mixLaw = static_cast<std::uint8_t>(fx::MixLaw::EffectDefined);
    eff.dryTel = 0.0f;
    eff.wetTel = 0.0f;
    shell.prepare(eff, custom, 44100.0, fx::SlotKind::Insert, sl.data(), sr.data());
    shell.activate(false);
    for (int i = 0; i < 8; ++i)
        shell.process(l.data(), r.data(), ctx, false);
    CHECK(allFinite(l));
    eff.dryTel = 0.5f;
    eff.wetTel = 0.0f;
    shell.process(l.data(), r.data(), ctx, false);
    CHECK(allFinite(l));
}

TEST_CASE("cov4 delay kernels and dsp oscillator: sat conversions, ring, tape, module D=0 and extreme freqs",
          "[dsp][delay][oscillator][cov4]")
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    CHECK(dsp::delay::truncS32(nan) == 0);
    CHECK(dsp::delay::truncS32(1e12f) == 2147483647);
    CHECK(dsp::delay::truncS32(-1e12f) == std::numeric_limits<std::int32_t>::min());
    CHECK(dsp::delay::truncU32(nan) == 0u);
    CHECK(dsp::delay::truncU32(-1.0f) == 0u);
    CHECK(dsp::delay::truncU32(1e12f) == 4294967295u);
    CHECK(dsp::delay::clampFeedback(nan) == 0.0f);
    CHECK(dsp::delay::clampFeedback(-0.5f) == 0.0f);
    CHECK(dsp::delay::clampFeedback(1.5f) == 0.99f);
    CHECK(dsp::delay::rintIdx(0, 5, 0.5f) == 2);

    // smoothMul n == 0 early return.
    dsp::SmoothFloat sf;
    sf.prepare(44100.0);
    sf.snap(0.5f);
    std::array<float, 64> a{};
    std::array<float, 64> b{};
    dsp::delay::smoothMul<false>(sf, a.data(), b.data(), 0);

    // Ring prepare(0), put/setW/highWater/data.
    dsp::delay::Ring ring;
    ring.prepare(0);
    CHECK(ring.len() == 1);
    ring.put(0, 0.75f);
    ring.setW(0);
    CHECK(ring.highWater() == 1);
    CHECK(ring.data()[0] == 0.75f);

    // TapeColour NaN recovery.
    dsp::delay::TapeColour colour;
    colour.prepare(44100.0);
    colour.reset(true);
    a.fill(nan);
    b.fill(inf);
    colour.process(a.data(), b.data(), 8);
    CHECK(std::isfinite(a[0]));
    CHECK(std::isfinite(b[0]));

    // Module<2>: setDelay(NaN), D=0 transition, tape->reference crossfade, stale ring reset.
    dsp::delay::Module<2> mod2;
    mod2.prepare(44100.0, 200.0f);
    mod2.setDelay(nan);
    mod2.setDelay(0.0f);
    a.fill(0.25f);
    b.fill(-0.25f);
    const float* inPtrs[2] = {a.data(), b.data()};
    float* outPtrs[2] = {a.data(), b.data()};
    mod2.write(inPtrs, 64);
    for (int i = 0; i < 6; ++i)
        mod2.read<false>(outPtrs, 64, false, false);
    mod2.setDelay(10.0f);
    for (int i = 0; i < 6; ++i)
        mod2.read<true>(outPtrs, 64, false, false);
    mod2.reset(true, false, true);
    mod2.setDelay(50.0f);
    mod2.read<false>(outPtrs, 64, false, true);
    mod2.setDelay(80.0f);
    mod2.read<false>(outPtrs, 64, false, false);
    CHECK(std::isfinite(a[0]));

    // SteppedIir1: setStep(0), gliding both directions, zeroState, getters, fc < 5 Hz clamp.
    dsp::delay::SteppedIir1 iir;
    iir.prepare(dsp::delay::SteppedIir1::Kind::LowPass, 44100.0, 16, 2.0, 18000.0);
    iir.setStep(0u);
    CHECK(iir.gliding());
    iir.zeroState();
    a.fill(0.1f);
    b.fill(0.1f);
    iir.process<true>(a.data(), b.data(), 64);
    CHECK(iir.step() >= 0);
    CHECK(iir.targetStep() == 0);
    CHECK(std::isfinite(iir.cutoff()));
    CHECK(std::isfinite(iir.b0()));
    CHECK(std::isfinite(iir.b1()));
    CHECK(std::isfinite(iir.a1()));
    iir.setStep(100u);
    iir.process<false>(a.data(), b.data(), 64);
    CHECK(std::isfinite(a[0]));

    // dsp::Oscillator: extreme cycles > 1e6, invalid fs/phase, all shapes.
    dsp::Oscillator dOsc;
    dOsc.setFrequency(44100.0, 1.0e12);
    dOsc.setPhase(std::numeric_limits<double>::quiet_NaN());
    std::array<float, 16> out{};
    for (auto shape : {dsp::Oscillator::Shape::Sine, dsp::Oscillator::Shape::Triangle, dsp::Oscillator::Shape::SawUp,
                       dsp::Oscillator::Shape::SawDown, dsp::Oscillator::Shape::Square})
    {
        dOsc.setShape(shape);
        dOsc.setBandLimited(true);
        dOsc.setFrequency(44100.0, 440.0);
        dOsc.render(out.data(), 16);
        CHECK(std::isfinite(out[0]));
    }
    CHECK(std::isfinite(dOsc.value()));
}
