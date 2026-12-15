// B1 DSP kernel and stretcher hardening (Wave B1 PR-B1-3): DelayLine null and
// capacity guards, readBlock age-below-n bounds, readLinear and readHermite
// non-finite rejection, filter invalid-rate and hostile-param clamps, ramp NaN
// guards and above-64 chunking, Asrc and Oscillator invalid-input guards,
// StreamRing rate fallback, princarg and sinCos non-finite guards, and the
// Grain and None stretcher unprepared and null guards, at 44.1 and 48 kHz.
#include "base/rt/RealtimeContract.h"
#include "dsp/Asrc.h"
#include "dsp/DelayLine.h"
#include "dsp/Filters.h"
#include "dsp/Oscillator.h"
#include "dsp/Ramps.h"
#include "dsp/StreamRing.h"
#include "dsp/stretch/StretchKernels.h"
#include "dsp/stretch/TimeStretcher.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace
{
constexpr double kRates[] = {44100.0, 48000.0};
constexpr float kBadVals[] = {
    std::numeric_limits<float>::quiet_NaN(),
    std::numeric_limits<float>::infinity(),
    -std::numeric_limits<float>::infinity(),
};
constexpr double kBadRates[] = {
    0.0,
    -44100.0,
    std::numeric_limits<double>::quiet_NaN(),
    std::numeric_limits<double>::infinity(),
    -std::numeric_limits<double>::infinity(),
};

bool allFinite(const float* p, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        if (! std::isfinite(p[i]))
            return false;
    }
    return true;
}

bool allZero(const float* p, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        if (p[i] != 0.0f)
            return false;
    }
    return true;
}

void fillSine(float* p, int n, double hz, double fs) noexcept
{
    for (int i = 0; i < n; ++i)
        p[i] = static_cast<float>(0.5 * std::sin(2.0 * 3.141592653589793 * hz * i / fs));
}
} // namespace

TEST_CASE("b1.delayline: unprepared, null and non-positive inputs are safe no-ops", "[b1][dsp]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    dsp::DelayLine fresh; // never prepared: capacity zero
    std::array<float, 16> l {}, r {};
    l.fill(0.5f);
    r.fill(-0.5f);
    float linL = 1.0f, linR = 1.0f, herL = 1.0f, herR = 1.0f;
    float nanL = 1.0f, nanR = 1.0f, infL = 1.0f, infR = 1.0f, negL = 1.0f, negR = 1.0f;
    float bigL = 1.0f, bigR = 1.0f;
    {
        base::rt::ScopedRealtimeThread rt;
        fresh.writeBlock(nullptr, nullptr, 8);
        fresh.writeBlock(l.data(), r.data(), 0);
        fresh.writeBlock(l.data(), r.data(), -4);
        fresh.readBlock(nullptr, nullptr, 4, 8);
        fresh.readBlock(l.data(), r.data(), 4, 0);
        fresh.readBlock(l.data(), r.data(), 4, -2);
        fresh.readLinear(2.0f, linL, linR);
        fresh.readHermite(2.0f, herL, herR);
        fresh.readLinear(std::numeric_limits<float>::quiet_NaN(), nanL, nanR);
        fresh.readLinear(std::numeric_limits<float>::infinity(), infL, infR);
        fresh.readLinear(-1.0f, negL, negR);
        fresh.readLinear(1.0e9f, bigL, bigR);
    }
    CHECK(l[0] == 0.5f); // n <= 0 leaves the buffers untouched
    CHECK(r[0] == -0.5f);
    CHECK(linL == 0.0f); // nothing written since the last clear reads as zero
    CHECK(linR == 0.0f);
    CHECK(herL == 0.0f);
    CHECK(herR == 0.0f);
    CHECK(nanL == 0.0f); // non-finite delay reads as zero
    CHECK(nanR == 0.0f);
    CHECK(infL == 0.0f);
    CHECK(infR == 0.0f);
    CHECK(negL == 0.0f);
    CHECK(negR == 0.0f);
    CHECK(bigL == 0.0f); // beyond the capacity reads as zero
    CHECK(bigR == 0.0f);
    // An unprepared line zero-fills instead of reading out of bounds.
    std::array<float, 16> zl {}, zr {};
    zl.fill(0.25f);
    zr.fill(0.25f);
    {
        base::rt::ScopedRealtimeThread rt;
        fresh.readBlock(zl.data(), zr.data(), 4, 16);
    }
    CHECK(allZero(zl.data(), 16));
    CHECK(allZero(zr.data(), 16));
    // A zero capacity write is a no-op and keeps the capacity at zero.
    CHECK(fresh.capacity() == 0);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b1.delayline: readBlock with age below n stays in bounds and zero-fills the tail",
          "[b1][dsp]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    dsp::DelayLine dl;
    dl.prepare(64);
    std::array<float, 64> inL {}, inR {};
    for (int i = 0; i < 64; ++i)
    {
        inL[static_cast<std::size_t>(i)] = static_cast<float>(i + 1);
        inR[static_cast<std::size_t>(i)] = -static_cast<float>(i + 1);
    }
    dl.writeBlock(inL.data(), inR.data(), 64);
    std::array<float, 16> outL {}, outR {};
    outL.fill(9.0f);
    outR.fill(9.0f);
    bool tailZero = false;
    bool headMatch = false;
    bool negInfLinZero = false, negInfHerZero = false;
    float linL = 9.0f, linR = 9.0f, herL = 9.0f, herR = 9.0f;
    {
        base::rt::ScopedRealtimeThread rt;
        dl.readBlock(outL.data(), outR.data(), 4, 16);
        tailZero = allZero(outL.data() + 4, 12) && allZero(outR.data() + 4, 12);
        headMatch = true;
        for (int j = 0; j < 4; ++j)
        {
            if (outL[static_cast<std::size_t>(j)] != dl.readL(4 - j) ||
                outR[static_cast<std::size_t>(j)] != dl.readR(4 - j))
                headMatch = false;
        }
        float a = 0.0f, b = 0.0f;
        dl.readLinear(-std::numeric_limits<float>::infinity(), a, b);
        negInfLinZero = (a == 0.0f && b == 0.0f);
        dl.readHermite(std::numeric_limits<float>::infinity(), a, b);
        negInfHerZero = (a == 0.0f && b == 0.0f);
        dl.readLinear(2.5f, linL, linR);
        dl.readHermite(3.5f, herL, herR);
    }
    CHECK(tailZero);
    CHECK(headMatch);
    CHECK(negInfLinZero);
    CHECK(negInfHerZero);
    CHECK(std::isfinite(linL));
    CHECK(std::isfinite(linR));
    CHECK(std::isfinite(herL));
    CHECK(std::isfinite(herR));
    // Age past the last clear zero-fills the head and copies the valid tail.
    dsp::DelayLine young;
    young.prepare(16);
    std::array<float, 2> twoL {7.0f, 8.0f}, twoR {-7.0f, -8.0f};
    young.writeBlock(twoL.data(), twoR.data(), 2);
    std::array<float, 8> headL {}, headR {};
    headL.fill(9.0f);
    headR.fill(9.0f);
    {
        base::rt::ScopedRealtimeThread rt;
        young.readBlock(headL.data(), headR.data(), 8, 8);
    }
    CHECK(allZero(headL.data(), 6));
    CHECK(allZero(headR.data(), 6));
    CHECK(headL[6] == 7.0f);
    CHECK(headL[7] == 8.0f);
    CHECK(headR[6] == -7.0f);
    CHECK(headR[7] == -8.0f);
    // A non-positive age zero-fills the whole block.
    std::array<float, 8> zL {}, zR {};
    zL.fill(3.0f);
    zR.fill(3.0f);
    {
        base::rt::ScopedRealtimeThread rt;
        dl.readBlock(zL.data(), zR.data(), 0, 8);
    }
    CHECK(allZero(zL.data(), 8));
    CHECK(allZero(zR.data(), 8));
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b1.filters: invalid rates and hostile params stay finite at 44.1k and 48k", "[b1][dsp]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    constexpr dsp::BiquadCoefs::Type kTypes[] = {
        dsp::BiquadCoefs::Type::LowPass,  dsp::BiquadCoefs::Type::HighPass,
        dsp::BiquadCoefs::Type::BandPass, dsp::BiquadCoefs::Type::Notch,
        dsp::BiquadCoefs::Type::AllPass,  dsp::BiquadCoefs::Type::Peaking,
        dsp::BiquadCoefs::Type::LowShelf, dsp::BiquadCoefs::Type::HighShelf,
    };
    for (double fs : kRates)
    {
        // Coefficient guards: every hostile combination yields finite coefficients.
        for (double badFs : kBadRates)
        {
            dsp::Hpf1 h;
            h.prepare(badFs);
            for (float badFc : kBadVals)
                h.setCutoff(badFc);
            h.setCutoff(-1.0e30f);
            h.setCutoff(1.0e30f);
            CHECK(std::isfinite(h.b0()));
            CHECK(std::isfinite(h.b1()));
            CHECK(std::isfinite(h.a1()));
            for (auto t : kTypes)
            {
                for (float badQ : kBadVals)
                {
                    const auto c = dsp::BiquadCoefs::design(t, badFs, 1000.0, static_cast<double>(badQ), 6.0);
                    CHECK(std::isfinite(c.b0));
                    CHECK(std::isfinite(c.b1));
                    CHECK(std::isfinite(c.b2));
                    CHECK(std::isfinite(c.a1));
                    CHECK(std::isfinite(c.a2));
                }
                for (float badFc : kBadVals)
                {
                    const auto c = dsp::BiquadCoefs::design(t, fs, static_cast<double>(badFc), 0.7, 6.0);
                    CHECK(std::isfinite(c.b0));
                    CHECK(std::isfinite(c.a2));
                }
                for (float badG : kBadVals)
                {
                    const auto c = dsp::BiquadCoefs::design(t, fs, 1000.0, 0.7, static_cast<double>(badG));
                    CHECK(std::isfinite(c.b0));
                    CHECK(std::isfinite(c.a2));
                }
                const auto hot = dsp::BiquadCoefs::design(t, fs, 1000.0, 0.0, 1.0e30);
                CHECK(std::isfinite(hot.b0));
                const auto cold = dsp::BiquadCoefs::design(t, fs, -100.0, -5.0, -1.0e30);
                CHECK(std::isfinite(cold.b0));
            }
            dsp::OnePole op;
            op.setCutoff(badFs, std::numeric_limits<double>::quiet_NaN());
            dsp::Svf sv;
            sv.setParams(badFs, std::numeric_limits<double>::infinity(), 0.0);
        }
        // Audio guards: hostile-configured filters process finite audio in real time.
        std::array<float, 64> l {}, r {};
        fillSine(l.data(), 64, 440.0, fs);
        fillSine(r.data(), 64, 440.0, fs);
        bool hpfOk = false, biquadOk = false, oneOk = false, svfOk = false;
        {
            base::rt::ScopedRealtimeThread rt;
            dsp::Hpf1 h;
            h.prepare(0.0);
            h.setCutoff(std::numeric_limits<float>::quiet_NaN());
            h.process(l.data(), r.data(), 64);
            hpfOk = allFinite(l.data(), 64) && allFinite(r.data(), 64);
            fillSine(l.data(), 64, 440.0, fs);
            fillSine(r.data(), 64, 440.0, fs);
            dsp::Biquad2 bq;
            bq.setCoefs(dsp::BiquadCoefs::design(dsp::BiquadCoefs::Type::Peaking, -44100.0,
                                                std::numeric_limits<double>::infinity(),
                                                std::numeric_limits<double>::quiet_NaN(),
                                                std::numeric_limits<double>::infinity()));
            bq.process(l.data(), r.data(), 64);
            biquadOk = allFinite(l.data(), 64) && allFinite(r.data(), 64);
            fillSine(l.data(), 64, 440.0, fs);
            fillSine(r.data(), 64, 440.0, fs);
            dsp::OnePole op;
            op.setCutoff(0.0, std::numeric_limits<double>::infinity());
            op.lowPass(l.data(), r.data(), 64);
            op.highPass(l.data(), r.data(), 64);
            oneOk = allFinite(l.data(), 64) && allFinite(r.data(), 64);
            fillSine(l.data(), 64, 440.0, fs);
            fillSine(r.data(), 64, 440.0, fs);
            dsp::Svf sv;
            sv.setParams(std::numeric_limits<double>::quiet_NaN(),
                         std::numeric_limits<double>::quiet_NaN(),
                         std::numeric_limits<double>::infinity());
            sv.process(dsp::Svf::Mode::LowPass, l.data(), r.data(), 64);
            sv.process(dsp::Svf::Mode::BandPass, l.data(), r.data(), 64);
            sv.process(dsp::Svf::Mode::HighPass, l.data(), r.data(), 64);
            sv.process(dsp::Svf::Mode::Notch, l.data(), r.data(), 64);
            svfOk = allFinite(l.data(), 64) && allFinite(r.data(), 64);
        }
        CHECK(hpfOk);
        CHECK(biquadOk);
        CHECK(oneOk);
        CHECK(svfOk);
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b1.ramps: NaN guards and above-64 chunking converge exactly", "[b1][dsp]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    for (double fs : kRates)
    {
        // Invalid prepare rates fall back instead of poisoning the ramp length.
        dsp::SmoothFloat a, ref441;
        a.prepare(0.0);
        ref441.prepare(44100.0);
        CHECK(a.samples() == ref441.samples());
        CHECK(a.samples() >= 1);
        dsp::SmoothFloat c, d;
        c.prepareSamples(std::numeric_limits<double>::quiet_NaN(), 0);
        d.prepareSamples(fs, 0);
        CHECK(c.samples() == d.samples());
        CHECK(c.samples() >= 1);
        // snap(NaN) lands on zero, setTarget(NaN) is ignored, setTime(NaN/Inf) is a no-op.
        dsp::SmoothFloat s;
        s.prepare(fs);
        s.snap(std::numeric_limits<float>::quiet_NaN());
        CHECK(s.current() == 0.0f);
        CHECK(s.target() == 0.0f);
        CHECK(! s.ramping());
        s.snap(0.5f);
        s.setTarget(std::numeric_limits<float>::quiet_NaN());
        CHECK(s.target() == 0.5f);
        CHECK(! s.ramping());
        s.setTarget(std::numeric_limits<float>::infinity());
        CHECK(s.target() == 0.5f);
        const int before = s.samples();
        s.setTime(std::numeric_limits<float>::quiet_NaN());
        s.setTime(std::numeric_limits<float>::infinity());
        s.setTime(-3.0f);
        CHECK(s.samples() == before);
        // apply with n <= 0 is a safe no-op even on null pointers.
        {
            base::rt::ScopedRealtimeThread rt;
            s.apply(nullptr, nullptr, 0);
            s.apply(nullptr, nullptr, -5);
        }
        // A 256-frame apply chunks through the 64-frame scratch and converges exactly.
        dsp::SmoothFloat ramp;
        ramp.prepare(fs);
        ramp.setTarget(0.75f);
        std::array<float, 256> l {}, r {};
        l.fill(1.0f);
        r.fill(1.0f);
        bool finiteOut = false;
        {
            base::rt::ScopedRealtimeThread rt;
            ramp.apply(l.data(), r.data(), 256);
            finiteOut = allFinite(l.data(), 256) && allFinite(r.data(), 256);
        }
        CHECK(finiteOut);
        CHECK(! ramp.ramping());
        CHECK(ramp.current() == 0.75f);
        CHECK(l[255] == 0.75f);
        CHECK(r[255] == 0.75f);
        CHECK(l[0] == 0.0f);
        // The gate chunks the same way and settles closed to exact zeros.
        dsp::SignalGate gate;
        gate.prepare(fs, 32);
        gate.open();
        std::array<float, 256> gl {}, gr {};
        gl.fill(1.0f);
        gr.fill(1.0f);
        bool gateFinite = false;
        {
            base::rt::ScopedRealtimeThread rt;
            gate.apply(gl.data(), gr.data(), 256);
            gateFinite = allFinite(gl.data(), 256) && allFinite(gr.data(), 256);
            gate.apply(nullptr, nullptr, 0);
        }
        CHECK(gateFinite);
        CHECK(gl[255] == 1.0f);
        CHECK(gr[255] == 1.0f);
        CHECK(! gate.settledClosed());
        gate.close();
        // Drain the 32-sample close ramp first; the settled gate then emits exact zeros.
        std::array<float, 64> drainL {}, drainR {};
        drainL.fill(1.0f);
        drainR.fill(1.0f);
        {
            base::rt::ScopedRealtimeThread rt;
            gate.apply(drainL.data(), drainR.data(), 64);
        }
        CHECK(gate.settledClosed());
        std::array<float, 256> zl {}, zr {};
        zl.fill(1.0f);
        zr.fill(1.0f);
        {
            base::rt::ScopedRealtimeThread rt;
            for (int off = 0; off < 256; off += 64)
                gate.apply(zl.data() + off, zr.data() + off, 64);
        }
        CHECK(allZero(zl.data(), 256));
        CHECK(allZero(zr.data(), 256));
        CHECK(gate.settledClosed());
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b1.asrc: invalid cutoff, step and frac plus null guards stay safe", "[b1][dsp]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    CHECK(dsp::AsrcTable::cutoffFor(std::numeric_limits<double>::quiet_NaN()) == 0.45);
    CHECK(dsp::AsrcTable::cutoffFor(std::numeric_limits<double>::infinity()) == 0.45);
    CHECK(dsp::AsrcTable::cutoffFor(0.5) == 0.45);
    for (double badCut : kBadRates)
    {
        for (auto q : {dsp::AsrcQuality::Standard, dsp::AsrcQuality::High})
        {
            dsp::AsrcTable t;
            t.build(q, badCut);
            CHECK(t.taps() > 0);
            CHECK(std::isfinite(t.phase(0)[0]));
        }
        dsp::AsrcTable lo;
        lo.build(dsp::AsrcQuality::LowCpu, badCut);
        CHECK(lo.taps() == 4);
    }
    // A converter without a table answers zero and never dereferences.
    {
        dsp::Asrc bare;
        CHECK(bare.framesNeeded(64, 1.0) == 0);
        CHECK(bare.advance(64, 1.0) == 0);
        CHECK(bare.framesNeeded(0, 1.0) == 0);
        std::array<float, 64> in {}, out {};
        const float* ip[1] = {in.data()};
        float* op[1] = {out.data()};
        CHECK(bare.process(ip, op, 1, 64, 1.0) == 0);
        CHECK(bare.process(nullptr, op, 1, 64, 1.0) == 0);
        CHECK(bare.process(ip, nullptr, 1, 64, 1.0) == 0);
        CHECK(bare.process(ip, op, 0, 64, 1.0) == 0);
        CHECK(bare.process(ip, op, 1, 0, 1.0) == 0);
    }
    for (auto q : {dsp::AsrcQuality::LowCpu, dsp::AsrcQuality::Standard, dsp::AsrcQuality::High})
    {
        dsp::AsrcTable t;
        t.build(q);
        dsp::Asrc a;
        a.prepare(t, 1.0);
        // Non-finite frac resets to zero; non-finite steps clamp into range.
        a.reset(std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN());
        CHECK(a.step() == Catch::Approx(1.0));
        CHECK(a.frac() == Catch::Approx(0.0));
        a.reset(std::numeric_limits<double>::infinity(), 2.5);
        CHECK(a.step() == Catch::Approx(1.0));
        a.reset(1.0e30, 2.5);
        CHECK(a.step() == Catch::Approx(16.0));
        CHECK(a.frac() == Catch::Approx(0.0));
        a.reset(-3.0, -0.5);
        CHECK(a.step() == Catch::Approx(0.0625));
        // Null channel pointers are skipped, null tables never reached here.
        std::vector<float> in(512, 0.25f), out(64, 0.0f);
        const float* ip[1] = {in.data() + 32};
        float* op[1] = {out.data()};
        float* nullOp[1] = {nullptr};
        CHECK(a.framesNeeded(0, 1.0) == 0);
        CHECK(a.advance(-3, 1.0) == 0);
        {
            base::rt::ScopedRealtimeThread rt;
            a.reset(1.0);
            const int adv = a.process(ip, nullOp, 1, 64, 1.0);
            (void) adv;
        }
        // Hostile end steps convert finitely and advance exactly as reported.
        for (double badStep : kBadRates)
        {
            std::fill(out.begin(), out.end(), 0.0f);
            int adv = -1, ret = -1;
            bool finiteOut = false;
            {
                base::rt::ScopedRealtimeThread rt;
                a.reset(1.0);
                adv = a.advance(64, badStep);
                ret = a.process(ip, op, 1, 64, badStep);
                finiteOut = allFinite(out.data(), 64);
            }
            CHECK(ret == adv);
            CHECK(std::isfinite(a.step()));
            CHECK(a.step() >= 0.0625);
            CHECK(a.step() <= 16.0);
            CHECK(finiteOut);
        }
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b1.oscillator: invalid rate, step and phase plus null render stay safe", "[b1][dsp]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    constexpr dsp::Oscillator::Shape kShapes[] = {
        dsp::Oscillator::Shape::Sine,    dsp::Oscillator::Shape::Triangle,
        dsp::Oscillator::Shape::SawUp,   dsp::Oscillator::Shape::SawDown,
        dsp::Oscillator::Shape::Square,
    };
    for (double fs : kRates)
    {
        for (auto shape : kShapes)
        {
            for (bool limited : {false, true})
            {
                dsp::Oscillator o;
                o.setShape(shape);
                o.setBandLimited(limited);
                // Invalid rates and frequencies silence the increment without poisoning state.
                o.setFrequency(0.0, 440.0);
                CHECK(std::isfinite(o.value()));
                o.setFrequency(std::numeric_limits<double>::quiet_NaN(), 440.0);
                CHECK(std::isfinite(o.value()));
                o.setFrequency(fs, std::numeric_limits<double>::quiet_NaN());
                CHECK(std::isfinite(o.value()));
                o.setFrequency(fs, std::numeric_limits<double>::infinity());
                CHECK(std::isfinite(o.value()));
                o.setFrequency(fs, 1.0e12);
                CHECK(std::isfinite(o.value()));
                o.setPhase(std::numeric_limits<double>::quiet_NaN());
                CHECK(o.phase() == 0.0);
                o.setPhase(std::numeric_limits<double>::infinity());
                CHECK(o.phase() == 0.0);
                // Null and non-positive renders are no-ops.
                {
                    base::rt::ScopedRealtimeThread rt;
                    o.render(nullptr, 64);
                    std::array<float, 8> tmp {};
                    o.render(tmp.data(), 0);
                    o.render(tmp.data(), -3);
                }
                // A valid tone renders finite audio inside the real-time gate.
                o.setFrequency(fs, 440.0);
                o.setPhase(0.0);
                std::array<float, 64> out {};
                out.fill(7.0f);
                bool finiteOut = false;
                bool bounded = false;
                {
                    base::rt::ScopedRealtimeThread rt;
                    o.render(out.data(), 64);
                    finiteOut = allFinite(out.data(), 64);
                    bounded = true;
                    for (float v : out)
                    {
                        if (std::fabs(v) > 2.0f)
                            bounded = false;
                    }
                }
                CHECK(finiteOut);
                CHECK(bounded);
            }
        }
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b1.streamring: invalid rate falls back and edge reads stay safe", "[b1][dsp]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    for (double bad : kBadRates)
    {
        dsp::StreamRing sr;
        sr.prepare(44100, 2, bad);
        CHECK(sr.sampleRate() == 44100.0);
    }
    dsp::StreamRing sr;
    sr.prepare(44100, 2, 44100.0);
    std::array<std::int16_t, 64> pl {}, pr {};
    for (int i = 0; i < 64; ++i)
    {
        pl[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(i * 100);
        pr[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(-i * 100);
    }
    sr.writePreRoll(pl.data(), pr.data(), 64);
    std::array<float, 64> l {}, r {};
    int negRet = -1, zeroRet = -1, nullRet = -1, got = -1;
    bool finiteOut = false;
    {
        base::rt::ScopedRealtimeThread rt;
        negRet = sr.readFrames(0, l.data(), r.data(), -1);
        zeroRet = sr.readFrames(0, l.data(), r.data(), 0);
        nullRet = sr.readFrames(0, nullptr, nullptr, 64);
        got = sr.readFrames(0, l.data(), r.data(), 64);
        finiteOut = allFinite(l.data(), 64) && allFinite(r.data(), 64);
    }
    CHECK(negRet == 0);
    CHECK(zeroRet == 0);
    CHECK(nullRet >= 0);
    CHECK(got == 64);
    CHECK(finiteOut);
    CHECK(l[0] == 0.0f);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b1.stretchkernels: princarg and sinCos reject non-finite input", "[b1][dsp]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    namespace k = dsp::stretch::kernels;
    for (float bad : kBadVals)
    {
        CHECK(k::princarg(bad) == 0.0f);
        float s = 9.0f, c = 9.0f;
        {
            base::rt::ScopedRealtimeThread rt;
            k::sinCos(bad, s, c);
        }
        CHECK(s == 0.0f);
        CHECK(c == 1.0f);
    }
    // Finite behavior is unchanged: wrap range and unit accuracy hold.
    for (float th : {-3.14159265f, -1.0f, 0.0f, 1.0f, 3.14159265f})
    {
        const float w = k::princarg(th * 37.0f);
        CHECK(std::fabs(w) <= k::kPi + 1e-5f);
        float s = 0.0f, c = 0.0f;
        k::sinCos(th, s, c);
        CHECK(std::fabs(s - std::sin(th)) < 4e-7f);
        CHECK(std::fabs(c - std::cos(th)) < 4e-7f);
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b1.stretch: unprepared, null, non-positive and hostile-ratio inputs stay safe at 44.1k and 48k",
          "[b1][dsp]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    int backendCount = 0;
    for (const auto& e : dsp::stretch::backends())
    {
        ++backendCount;
        // Unprepared instances answer zero and never touch the buffers.
        {
            auto u = e.create();
            REQUIRE(u != nullptr);
            CHECK(u->framesNeeded(64) == 0);
            CHECK(u->framesNeeded(0) == 0);
            CHECK(u->framesNeeded(-3) == 0);
            std::array<float, 64> l {}, r {};
            const float* in[2] = {l.data(), r.data()};
            float* out[2] = {l.data(), r.data()};
            CHECK(u->process(nullptr, 0, nullptr, 64) == 0);
            CHECK(u->process(in, 0, out, -1) == 0);
            CHECK(u->process(in, 0, out, 0) == 0);
        }
        for (double fs : kRates)
        {
            auto s = e.create();
            REQUIRE(s != nullptr);
            s->prepare(fs, 64, 2);
            // Invalid prepare rates and hostile ratios clamp instead of poisoning.
            s->prepare(std::numeric_limits<double>::quiet_NaN(), 64, 2);
            s->prepare(fs, 64, 2);
            for (double badRatio : {std::numeric_limits<double>::quiet_NaN(),
                                    std::numeric_limits<double>::infinity(),
                                    -std::numeric_limits<double>::infinity(), 0.0, 1.0e30})
            {
                s->setRatios(badRatio, badRatio);
                s->reset();
                CHECK(s->framesNeeded(64) >= 0);
                CHECK(s->framesNeeded(0) == 0);
                CHECK(s->framesNeeded(-4) == 0);
            }
            s->setRatios(1.0, 1.0);
            s->reset();
            // Null and non-positive process calls are safe no-ops with exact counts.
            std::vector<float> in(1 << 14, 0.0f), scratch(1 << 14, 0.0f);
            fillSine(in.data(), static_cast<int>(in.size()), 440.0, fs);
            fillSine(scratch.data(), static_cast<int>(scratch.size()), 440.0, fs);
            const int need = s->framesNeeded(64);
            CHECK(need >= 0);
            CHECK(need <= static_cast<int>(in.size()));
            const float* inPtr[2] = {in.data(), scratch.data()};
            std::array<float, 64> oL {}, oR {};
            float* outPtr[2] = {oL.data(), oR.data()};
            int nullInRet = -1, nullOutRet = -1, zeroRet = -1, negRet = -1, ret = -1;
            bool finiteOut = false;
            {
                base::rt::ScopedRealtimeThread rt;
                nullInRet = s->process(nullptr, need, outPtr, 64);
                nullOutRet = s->process(inPtr, need, nullptr, 64);
                zeroRet = s->process(inPtr, need, outPtr, 0);
                negRet = s->process(inPtr, need, outPtr, -2);
                s->reset();
                const int need2 = s->framesNeeded(64);
                (void) need2;
                ret = s->process(inPtr, need, outPtr, 64);
                finiteOut = allFinite(oL.data(), 64) && allFinite(oR.data(), 64);
            }
            CHECK(nullInRet == 64);
            CHECK(nullOutRet == 64);
            CHECK(zeroRet == 0);
            CHECK(negRet == 0);
            CHECK(ret == 64);
            CHECK(finiteOut);
        }
    }
    CHECK(backendCount >= 3);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}
