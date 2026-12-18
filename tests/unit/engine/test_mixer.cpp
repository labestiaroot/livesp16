// engine::mix::Mixer (ported from v1 tests/unit/mixer) (spec audio-engine.md "Track strip", "Buses"; mixer-and-routing.md MIX-001…MIX-060).
// The research-model parity of the strip and bus chain is the golden `mixer` (tests/golden/mixer); these tests pin the
// acceptance criteria directly: laws, ramp lengths, bit transparency, the solo rule, the send tap and return, the
// limiter, the trim, hard mute, locks, meters, silent tracks and the real-time contract.
#include "unit/engine/MixerTestUtil.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/GainLaw.h"
#include "engine/Engine.h"
#include "engine/scene/SceneImage.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

using engine::mix::GlobalParam;
using mixertest::kN;
using mixertest::strip;

namespace
{
struct Scale final : engine::mix::BusInsert
{
    float g = 1.0f;
    explicit Scale(float gain) : g(gain) {}
    void process(float* l, float* r) noexcept override
    {
        for (int i = 0; i < kN; ++i)
        {
            l[i] *= g;
            r[i] *= g;
        }
    }
};
} // namespace

TEST_CASE("mixer.laws: linear balance pan, fader and send gain law", "[mixer]")
{
    struct Case
    {
        int pan;
        float l, r;
    };
    for (const Case c : {Case {-64, 1.0f, 0.0f}, Case {-32, 1.0f, 0.5f}, Case {0, 1.0f, 1.0f}, Case {32, 0.5f, 1.0f},
                         Case {64, 0.0f, 1.0f}, Case {-1, 1.0f, 63.0f / 64.0f}})
    {
        INFO("pan " << c.pan);
        mixertest::Rig rig;
        rig.m().setStrip(0, 0, strip(100, c.pan), 0);
        rig.m().prepare(44100.0, kN); // settled: no start-up ramp
        rig.dc(1u);
        CHECK(rig.b->mainBus.l[0] == c.l);
        CHECK(rig.b->mainBus.r[kN - 1] == c.r);
    }
    for (int v : {0, 1, 9, 10, 50, 100, 127})
    {
        INFO("volume / send " << v);
        mixertest::Rig rig;
        rig.m().setStrip(0, 0, strip(v, 0, v), 0);
        rig.m().prepare(44100.0, kN);
        rig.dc(1u);
        CHECK(rig.b->mainBus.l[5] == dsp::GainLaw::gain(v));
        CHECK(rig.b->sendBus.l[5] == dsp::GainLaw::gain(v) * 0.5f); // send: the fader law × 0.5
    }
    CHECK(dsp::GainLaw::gain(127) * 0.5f == Catch::Approx(1.0f).margin(1e-6)); // send 127 = unity
}

TEST_CASE("mixer.transparency: volume 100, pan 0, no FX, default master is bit-transparent (NFR-030)", "[mixer]")
{
    mixertest::Rig rig;
    mixertest::Noise noise;
    for (int blk = 0; blk < 8; ++blk)
    {
        std::vector<float> in(kN);
        for (auto& x : in)
            x = noise.next(0.99f);
        rig.block(1u, [&](int, int i) { return in[static_cast<std::size_t>(i)]; });
        CHECK(std::memcmp(rig.b->master.l, in.data(), sizeof(float) * kN) == 0);
        CHECK(std::memcmp(rig.b->master.r, in.data(), sizeof(float) * kN) == 0);
    }
    CHECK_FALSE(rig.m().sendReturnActive());
}

TEST_CASE("mixer.ramps: fader, pan and send ramp exactly 100 samples from their frame; mute exactly 128", "[mixer]")
{
    SECTION("fader 100 -> 0 at frame 10 crosses the block boundary and lands at frame 110")
    {
        mixertest::Rig rig;
        std::vector<float> l;
        rig.m().setStrip(0, 0, strip(0), 10);
        for (int blk = 0; blk < 3; ++blk)
        {
            rig.dc(1u);
            l.insert(l.end(), rig.b->mainBus.l, rig.b->mainBus.l + kN);
        }
        for (int i = 0; i <= 10; ++i)
            CHECK(l[static_cast<std::size_t>(i)] == 1.0f); // held until the change's frame (the value before its step)
        CHECK(l[11] < 1.0f);
        CHECK(l[109] > 0.0f);
        CHECK(l[109] < 0.011f);
        CHECK(l[110] == 0.0f); // exactly 100 samples
    }
    SECTION("pan 0 -> 64 and send 0 -> 127 at frame 0")
    {
        mixertest::Rig rig;
        std::vector<float> l, s;
        rig.m().setStrip(0, 0, strip(100, 64, 127), 0);
        for (int blk = 0; blk < 2; ++blk)
        {
            rig.dc(1u);
            l.insert(l.end(), rig.b->mainBus.l, rig.b->mainBus.l + kN);
            s.insert(s.end(), rig.b->sendBus.r, rig.b->sendBus.r + kN);
        }
        CHECK(l[99] > 0.0f);
        CHECK(l[100] == 0.0f);
        CHECK(s[99] < dsp::GainLaw::gain(127) * 0.5f);
        CHECK(s[100] == dsp::GainLaw::gain(127) * 0.5f);
    }
    SECTION("mute at frame 30: 128-sample fade from frame 30; unmute turns round mid-fade")
    {
        mixertest::Rig rig;
        std::vector<float> l;
        rig.m().setStrip(0, 0, strip(100, 0, 0, true), 30);
        for (int blk = 0; blk < 4; ++blk)
        {
            rig.dc(1u);
            l.insert(l.end(), rig.b->mainBus.l, rig.b->mainBus.l + kN);
        }
        CHECK(l[29] == 1.0f);
        CHECK(l[30] == 1.0f);
        CHECK(l[31] < 1.0f);
        CHECK(l[30 + 127] > 0.0f);
        CHECK(l[30 + 128] == 0.0f); // exactly 128 samples
        CHECK(l[255] == 0.0f);

        rig.m().setStrip(0, 0, strip(100, 0, 0, true), 0);
        rig.m().setStrip(0, 0, strip(100, 0, 0, false), 0);
        rig.dc(1u);
        CHECK(rig.b->mainBus.l[0] == 0.0f);
        CHECK(rig.b->mainBus.l[63] == Catch::Approx(63.0 / 128.0).margin(1e-5));
        rig.m().setStrip(0, 0, strip(100, 0, 0, true), 0); // turn round: back down from 0.5 over the 64 samples done
        rig.dc(1u);
        CHECK(rig.b->mainBus.l[0] == Catch::Approx(64.0 / 128.0).margin(1e-5));
        CHECK(rig.b->mainBus.l[63] > 0.0f);
        rig.dc(1u);
        CHECK(rig.b->mainBus.l[0] == 0.0f);
    }
}

TEST_CASE("mixer.solo: truth table of the MIX-003 / SCN-012 rule (OQ-11: either level solos, mute wins)", "[mixer]")
{
    // Track 0's own track/pattern mute and solo, and whether another track (1) is soloed at track or pattern level.
    for (int bits = 0; bits < 64; ++bits)
    {
        const bool tMute = bits & 1, pMute = bits & 2, tSolo = bits & 4, pSolo = bits & 8, oTSolo = bits & 16,
                   oPSolo = bits & 32;
        mixertest::Rig rig;
        rig.m().setStrip(0, 0, strip(100, 0, 0, tMute, tSolo), 0);
        rig.m().setStrip(0, 1, strip(100, 0, 0, false, oTSolo), 0);
        rig.m().setPatternMuteSolo(static_cast<std::uint16_t>(pMute ? 1u : 0u),
                                   static_cast<std::uint16_t>((pSolo ? 1u : 0u) | (oPSolo ? 2u : 0u)));
        const bool anySolo = tSolo || pSolo || oTSolo || oPSolo;
        const bool expected = ! tMute && ! pMute && (! anySolo || tSolo || pSolo);
        INFO("mute t/p " << tMute << pMute << " solo t/p " << tSolo << pSolo << " other solo t/p " << oTSolo << oPSolo);
        CHECK(((rig.m().audibleMask() & 1u) != 0) == expected);
        // the audio follows through the mute ramp
        rig.m().prepare(44100.0, kN);
        rig.block(1u, [](int, int) { return 1.0f; });
        CHECK((rig.b->mainBus.l[10] == 1.0f) == expected);
        CHECK((rig.b->mainBus.l[10] == 0.0f) == ! expected);
    }
}

TEST_CASE("mixer.send: pre-fader, post-mute tap; Send FX Off returns silence; Pre-Master return summing enters masterFx",
          "[mixer]")
{
    mixertest::Rig rig;
    rig.m().setStrip(0, 0, strip(0, -32, 127), 0);
    rig.m().prepare(44100.0, kN);
    rig.dc(1u);
    CHECK(rig.b->mainBus.l[3] == 0.0f);                                  // fader 0
    CHECK(rig.b->sendBus.l[3] == dsp::GainLaw::gain(127) * 0.5f);       // pre-fader
    CHECK(rig.b->sendBus.r[3] == 0.5f * (dsp::GainLaw::gain(127) * 0.5f)); // post-pan
    CHECK(rig.b->master.l[3] == 0.0f);                                   // Send FX Off: no return
    CHECK_FALSE(rig.m().sendReturnActive());

    // Pre-Master Return Summing (PR-MR-05): Send A + Send B returns sum into mainBus BEFORE masterFx.
    Scale sendFx {0.5f}, masterKill {0.0f}, masterHalf {0.5f};
    rig.hooks.sendFx = &sendFx;
    rig.hooks.masterFx = &masterKill; // kills mainBus AFTER Send return is summed -> master is silent
    rig.m().setStrip(0, 0, strip(100, 0, 127), 0);
    rig.m().prepare(44100.0, kN);
    rig.dc(1u);
    const float ret = dsp::GainLaw::gain(127) * 0.5f * 0.5f;
    CHECK(rig.m().meters().peak[engine::mix::kMeterSend][0] == ret);
    CHECK(rig.b->master.l[7] == 0.0f);

    // Silence dry strip (volume=0) with pre-fader send=127, masterFx=0.5: Master FX processes the wet Send return!
    rig.hooks.masterFx = &masterHalf;
    rig.m().setStrip(0, 0, strip(0, 0, 127), 0);
    rig.m().prepare(44100.0, kN);
    rig.dc(1u);
    CHECK(rig.b->master.l[7] == Catch::Approx(ret * 0.5f).margin(1e-6f));

    rig.m().setStrip(0, 0, strip(100, 0, 127, true), 0); // muted: feeds neither bus
    rig.m().prepare(44100.0, kN);
    rig.dc(1u);
    CHECK(rig.b->sendBus.l[7] == 0.0f);
    CHECK(rig.b->master.l[7] == 0.0f);
}

TEST_CASE("mixer.sendReturnOrder: Send A return summed into mainBus BEFORE Master FX (PR-MR-05)", "[mixer]")
{
    mixertest::Rig rig;
    Scale sendFx {1.0f};
    Scale masterFx {2.0f};
    rig.hooks.sendFx = &sendFx;
    rig.hooks.masterFx = &masterFx;
    rig.m().setStrip(0, 0, strip(0, 0, 127), 0);
    rig.m().prepare(44100.0, kN);
    rig.dc(1u);
    const float ret = dsp::GainLaw::gain(127) * 0.5f;
    CHECK(rig.m().sendReturnActive());
    CHECK(rig.b->master.l[7] == Catch::Approx(ret * 2.0f).margin(1e-6f));
    CHECK(rig.b->master.l[7] != Catch::Approx(ret).margin(1e-4f));
}

TEST_CASE("mixer.master: master fader, return level, aux after the master fader, output trim", "[mixer]")
{
    mixertest::Rig rig;
    rig.m().setGlobal(GlobalParam::MasterVolume, 50.0f);
    rig.m().setGlobal(GlobalParam::OutputTrim, 512.0f);
    rig.m().prepare(44100.0, kN);
    rig.b->auxActive = true;
    for (int i = 0; i < kN; ++i)
        rig.b->aux.l[i] = rig.b->aux.r[i] = 0.25f;
    rig.dc(1u);
    const float master = dsp::GainLaw::gain(50) + 0.25f; // aux is not scaled by the master fader
    CHECK(rig.m().meters().peak[engine::mix::kMeterMaster][0] == master); // metered before the trim
    CHECK(rig.b->master.l[9] == master * engine::mix::outputTrimGain(512));
    CHECK(rig.m().global(GlobalParam::MasterVolume) == 50);
    rig.m().setGlobal(GlobalParam::SendReturnVolume, 300.0f);
    CHECK(rig.m().global(GlobalParam::SendReturnVolume) == 127); // clamped
}

TEST_CASE("mixer.limiter: transparent at -3.1 dBFS, never above -0.3 dBFS, monotonic, block path == shape()", "[mixer]")
{
    engine::mix::SoftLimiter lim;
    const double ceiling = std::pow(10.0, -0.3 / 20.0);
    CHECK(static_cast<double>(lim.ceiling()) <= ceiling);
    CHECK(lim.threshold() == Catch::Approx(std::pow(10.0, -3.0 / 20.0)).epsilon(1e-6));

    // a -3.1 dBFS sine is untouched bit for bit
    alignas(16) float l[kN], r[kN], ref[kN];
    const float a31 = static_cast<float>(std::pow(10.0, -3.1 / 20.0));
    for (int i = 0; i < kN; ++i)
        l[i] = r[i] = ref[i] = a31 * static_cast<float>(std::sin(0.3 * i));
    lim.process(l, r, kN);
    CHECK(std::memcmp(l, ref, sizeof l) == 0);

    // a ramp from 0 to +20 dBFS (±): never above the ceiling, monotonic, the block path equals shape()
    float prev = 0.0f;
    double maxOut = 0.0;
    for (int blk = 0; blk < 200; ++blk)
    {
        for (int i = 0; i < kN; ++i)
        {
            const float x = 10.0f * static_cast<float>(blk * kN + i) / (200.0f * kN);
            l[i] = x;
            r[i] = -x;
        }
        std::memcpy(ref, l, sizeof ref);
        lim.process(l, r, kN);
        for (int i = 0; i < kN; ++i)
        {
            CHECK(l[i] == lim.shape(ref[i]));
            CHECK(r[i] == -l[i]);
            CHECK(l[i] >= prev);
            prev = l[i];
            maxOut = std::max(maxOut, static_cast<double>(std::fabs(l[i])));
        }
    }
    CHECK(maxOut <= ceiling);
    CHECK(maxOut > 0.96); // it approaches the ceiling
    CHECK(lim.shape(lim.threshold()) == lim.threshold());
    CHECK(lim.shape(1e9f) <= lim.ceiling());

    // in the mixer: off by default, on with mixer.masterLimiter
    mixertest::Rig rig;
    rig.dc(1u, 2.0f);
    CHECK(rig.b->master.l[0] == 2.0f);
    CHECK((rig.m().meters().clip >> engine::mix::kMeterMaster & 1u) == 1u);
    rig.m().setGlobal(GlobalParam::MasterLimiter, 1.0f);
    rig.dc(1u, 2.0f);
    CHECK(static_cast<double>(rig.b->master.l[0]) <= ceiling);
    CHECK((rig.m().meters().clip >> engine::mix::kMeterMaster & 1u) == 0u); // track 1 itself still clips (pre-limiter)
}

TEST_CASE("mixer.trim: MIX-060 output trim 0 = mute, 1 = -60.0 dB, linear in dB to 1023 = 0 dB", "[mixer]")
{
    using engine::mix::outputTrimGain;
    const auto db = [](int i) { return 20.0 * std::log10(static_cast<double>(outputTrimGain(i))); };
    CHECK(outputTrimGain(0) == 0.0f);
    CHECK(db(1) == Catch::Approx(-60.0).margin(1e-4));
    CHECK(outputTrimGain(1023) == 1.0f);
    CHECK(db(512) == Catch::Approx(-60.0 + 511.0 * 60.0 / 1022.0).margin(1e-4));
    for (int i = 2; i < 1024; ++i)
        CHECK(db(i) - db(i - 1) == Catch::Approx(60.0 / 1022.0).margin(1e-4));
    CHECK(outputTrimGain(5000) == 1.0f);
    CHECK(outputTrimGain(-3) == 0.0f);
}

TEST_CASE("mixer.hardMute: cuts at once (no ramp, tails included), fades back in from the next block", "[mixer]")
{
    mixertest::Rig rig;
    rig.dc(1u);
    rig.m().hardMute(0);
    rig.dc(1u);
    CHECK(rig.b->mainBus.l[0] == 0.0f);
    CHECK(rig.b->mainBus.l[63] == 0.0f);
    CHECK(rig.m().meters().peak[0][0] == 0.0f);
    rig.dc(1u);
    CHECK(rig.b->mainBus.l[0] == 0.0f);
    CHECK(rig.b->mainBus.l[63] == Catch::Approx(63.0 / 128.0).margin(1e-5));
    rig.dc(1u);
    rig.dc(1u);
    CHECK(rig.b->mainBus.l[0] == 1.0f);
    // a muted track stays closed after a hard mute
    rig.m().setStrip(0, 0, strip(100, 0, 0, true), 0);
    rig.m().hardMute(0);
    for (int i = 0; i < 4; ++i)
        rig.dc(1u);
    CHECK(rig.b->mainBus.l[30] == 0.0f);
}

TEST_CASE("mixer.locks: volume/pan/send/mute locks apply from their frame, revert, or hold", "[mixer]")
{
    mixertest::Rig rig;
    float values[35] {};
    std::uint8_t change[35] {};
    mixertest::FakeLockSet locks;
    locks.values = values;
    locks.change = change;
    locks.mask = 1u << engine::mix::kLockVolume | 1u << engine::mix::kLockPan;
    values[engine::mix::kLockVolume] = 0.0f;
    values[engine::mix::kLockPan] = 64.0f;
    change[engine::mix::kLockPan] = 1; // Hold
    rig.m().applyLocks(0, &locks, 20);
    for (int i = 0; i < 3; ++i)
        rig.dc(1u);
    CHECK(rig.b->mainBus.l[0] == 0.0f);
    CHECK(rig.m().strip(0, 0).volume == 100); // the strip's own value is unchanged
    // next trigger without locks: volume reverts, the held pan stays
    rig.m().applyLocks(0, static_cast<const mixertest::FakeLockSet*>(nullptr), 0);
    for (int i = 0; i < 3; ++i)
        rig.dc(1u);
    CHECK(rig.b->mainBus.r[0] == 1.0f);
    CHECK(rig.b->mainBus.l[0] == 0.0f); // pan 64: L silent
    // a mute lock goes through the mute ramp; send lock
    locks.mask = 1u << engine::mix::kLockMute | 1u << engine::mix::kLockSend | 1u << engine::mix::kLockPan;
    values[engine::mix::kLockMute] = 1.0f;
    values[engine::mix::kLockSend] = 127.0f;
    values[engine::mix::kLockPan] = 0.0f;
    change[engine::mix::kLockPan] = 0;
    rig.m().applyLocks(0, &locks, 0);
    CHECK((rig.m().audibleMask() & 1u) == 0u);
    for (int i = 0; i < 3; ++i)
        rig.dc(1u);
    CHECK(rig.b->mainBus.l[0] == 0.0f);
    CHECK(rig.b->sendBus.l[0] == 0.0f); // muted: no send either
    rig.m().applyLocks(0, static_cast<const mixertest::FakeLockSet*>(nullptr), 0);
    CHECK((rig.m().audibleMask() & 1u) == 1u);
}

TEST_CASE("mixer.meters: post-fader track peaks and sums, send return, master and clip bits", "[mixer]")
{
    mixertest::Rig rig;
    rig.m().setStrip(0, 3, strip(50, 64), 0);
    rig.m().prepare(44100.0, kN);
    rig.block(1u << 3 | 1u, [](int t, int i) { return t == 0 ? (i == 7 ? -1.5f : 0.1f) : 0.5f; });
    const auto& m = rig.m().meters();
    CHECK(m.peak[0][0] == 1.5f);
    CHECK(m.sumSq[0][0] == Catch::Approx(1.5 * 1.5 + 63 * 0.01).epsilon(1e-5));
    CHECK(m.peak[3][0] == 0.0f); // pan 64: L silent
    CHECK(m.peak[3][1] == 0.5f * dsp::GainLaw::gain(50));
    CHECK(m.peak[5][0] == 0.0f); // silent track
    CHECK(m.peak[engine::mix::kMeterMaster][0] == 1.5f);
    CHECK(m.clip == (1u | 1u << engine::mix::kMeterMaster));
}

TEST_CASE("mixer.silent: a silent track skips the strip but keeps its ramps exact", "[mixer]")
{
    mixertest::Rig a, b;
    for (auto* r : {&a, &b})
        r->m().setStrip(0, 0, strip(30, -20, 90), 17);
    a.dc(1u);
    b.dc(0u); // track 0 silent for one block: the ramps still advance
    CHECK(b.m().meters().peak[0][0] == 0.0f);
    a.dc(1u);
    b.dc(1u);
    CHECK(std::memcmp(a.b->mainBus.l, b.b->mainBus.l, sizeof(float) * kN) == 0);
    CHECK(std::memcmp(a.b->sendBus.r, b.b->sendBus.r, sizeof(float) * kN) == 0);
}

TEST_CASE("mixer.realtime: 16 strips with ramps, hooks, limiter and meters never allocate", "[mixer][realtime]")
{
    mixertest::Rig rig;
    Scale fx {0.7f};
    rig.hooks.sendFx = &fx;
    rig.hooks.masterFx = &fx;
    rig.m().setGlobal(GlobalParam::MasterLimiter, 1.0f);
    mixertest::Noise noise;
    {
        base::rt::ScopedRealtimeThread rt;
        for (int blk = 0; blk < 64; ++blk)
        {
            for (int t = 0; t < engine::kTracks; ++t)
                rig.m().setStrip(0, t, strip((blk * 7 + t) % 128, (blk % 3) * 30 - 30, blk % 2 ? 127 : 0, blk % 4 == 0),
                                 blk % 64);
            rig.m().hardMute(blk % 16);
            rig.block(0xFFFFu, [&](int, int) { return noise.next(); });
        }
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
    for (int i = 0; i < kN; ++i)
        CHECK(std::isfinite(rig.b->master.l[i]));
}

TEST_CASE("mixer.hasActiveAudio: false on idle master chain, true on active audio or master/trim ramps", "[mixer]")
{
    mixertest::Rig rig;
    // Pre-dirty b.master to prove an idle master pass explicitly zeroes it.
    std::fill(std::begin(rig.b->master.l), std::end(rig.b->master.l), 0.75f);
    std::fill(std::begin(rig.b->master.r), std::end(rig.b->master.r), -0.75f);
    rig.dc(0u);
    CHECK_FALSE(rig.m().hasActiveAudio());
    for (int i = 0; i < kN; ++i)
    {
        CHECK(rig.b->master.l[i] == 0.0f);
        CHECK(rig.b->master.r[i] == 0.0f);
    }

    // Active track audio -> true; returning to silence -> false again.
    rig.dc(1u, 0.25f);
    CHECK(rig.m().hasActiveAudio());
    rig.dc(0u);
    CHECK_FALSE(rig.m().hasActiveAudio());

    // Aux active -> true; cleared -> false.
    rig.b->auxActive = true;
    rig.dc(0u);
    CHECK(rig.m().hasActiveAudio());
    rig.b->auxActive = false;
    rig.dc(0u);
    CHECK_FALSE(rig.m().hasActiveAudio());

    // Monitor input -> true; cleared -> false.
    alignas(16) float monL[kN] {};
    alignas(16) float monR[kN] {};
    rig.m().setMonitorInput(monL, monR);
    rig.dc(0u);
    CHECK(rig.m().hasActiveAudio());
    rig.m().setMonitorInput(nullptr, nullptr);
    rig.dc(0u);
    CHECK_FALSE(rig.m().hasActiveAudio());

    // MasterVolume ramp running with silent tracks -> true until settled, then false.
    rig.m().setGlobal(GlobalParam::MasterVolume, 50.0f);
    rig.dc(0u);
    CHECK(rig.m().hasActiveAudio());
    for (int b = 0; b < 4; ++b)
        rig.dc(0u);
    CHECK_FALSE(rig.m().hasActiveAudio());

    // OutputTrim ramp running with silent tracks -> true until settled, then false.
    rig.m().setGlobal(GlobalParam::OutputTrim, 512.0f);
    rig.dc(0u);
    CHECK(rig.m().hasActiveAudio());
    for (int b = 0; b < 4; ++b)
        rig.dc(0u);
    CHECK_FALSE(rig.m().hasActiveAudio());
}

TEST_CASE("mixer.two_layer.rack_routing: legacy -1 unity, Tracks->RackBus->Send+Main at -inf/0dB/+6dB, and OOB guards",
          "[mixer][twl]")
{
    // Legacy rackBus == -1 stays bit-transparent unity with zero RackBus overhead.
    {
        mixertest::Rig rig;
        mixertest::Noise noise;
        CHECK(rig.m().trackRackBus(0, 0) == -1);
        std::vector<float> in(kN);
        for (auto& x : in)
            x = noise.next(0.95f);
        rig.block(1u, [&](int, int i) { return in[static_cast<std::size_t>(i)]; });
        CHECK(rig.b->activeRacksMask == 0u);
        CHECK(rig.m().rackOutputMask() == 0u);
        CHECK(std::memcmp(rig.b->master.l, in.data(), sizeof(float) * kN) == 0);
        CHECK(std::memcmp(rig.b->master.r, in.data(), sizeof(float) * kN) == 0);
    }

    // OOB guards on trackRackBus / setTrackRackBus / setRackBus.
    {
        mixertest::Rig rig;
        rig.m().setTrackRackBus(0, 0, 3);
        rig.m().setTrackRackBus(-1, 0, 1);
        rig.m().setTrackRackBus(base::kScenes, 0, 1);
        rig.m().setTrackRackBus(0, -1, 1);
        rig.m().setTrackRackBus(0, base::kTracks, 1);
        rig.m().setTrackRackBus(0, 0, -2);
        rig.m().setTrackRackBus(0, 0, base::kRackBuses);
        CHECK(rig.m().trackRackBus(0, 0) == 3);
        CHECK(rig.m().trackRackBus(-1, 0) == -1);
        CHECK(rig.m().trackRackBus(0, base::kTracks) == -1);
    }

    // Tracks -> RackBus[r] -> Send + Main: unity (100, pan=0), -inf (vol=0), +6 dB (vol=127, pan=-32).
    {
        mixertest::Rig rig;
        Scale sendFx {0.5f};
        rig.hooks.sendFx = &sendFx;

        // Track 0 (0.25) + Track 1 (0.50) -> RackBus 2; Track 2 (0.125) -> RackBus 5; Track 3 (0.10) -> direct (-1).
        rig.m().setTrackRackBus(0, 0, 2);
        rig.m().setTrackRackBus(0, 1, 2);
        rig.m().setTrackRackBus(0, 2, 5);
        rig.m().setTrackRackBus(0, 3, -1);

        // Unity on RackBus 2 & RackBus 5.
        rig.m().setRackBus(0, 2, engine::mix::RackBusParams {100, 0, 0, false, false, 0}, 0);
        rig.m().setRackBus(0, 5, engine::mix::RackBusParams {100, 0, 0, false, false, 0}, 0);
        rig.m().prepare(44100.0, kN);

        rig.block(0b1111u, [](int t, int) {
            if (t == 0)
                return 0.25f;
            if (t == 1)
                return 0.50f;
            if (t == 2)
                return 0.125f;
            return 0.10f;
        });
        CHECK(rig.b->activeRacksMask == ((1u << 2) | (1u << 5)));
        CHECK(rig.m().rackOutputMask() == ((1u << 2) | (1u << 5)));
        CHECK(rig.b->mainBus.l[0] == Catch::Approx(0.25f + 0.50f + 0.125f + 0.10f).margin(1e-6f));
        CHECK(rig.b->mainBus.r[0] == Catch::Approx(0.25f + 0.50f + 0.125f + 0.10f).margin(1e-6f));

        // RackBus 2 at -inf (volume=0) with pre-fader send=127: rack contribution 0, send tap active!
        // Under Pre-Master Return Summing, return_ sums into mainBus before masterFx, so mainBus == master == return_.
        rig.m().setRackBus(0, 2, engine::mix::RackBusParams {0, 127, 0, false, false, 0}, 0);
        rig.m().prepare(44100.0, kN);
        rig.block(0b0011u, [](int t, int) { return t == 0 ? 0.25f : 0.50f; });
        CHECK(rig.b->rackBus[2].l[0] == 0.0f);
        CHECK(rig.b->rackBus[2].r[0] == 0.0f);
        const float expectedSend = 0.75f * dsp::GainLaw::gain(127) * 0.5f;
        // Scale{0.5f} sendFx processes sendBus in place before writing return_ into mainBus pre-master.
        CHECK(rig.b->sendBus.l[0] == Catch::Approx(expectedSend * 0.5f).margin(1e-5f));
        CHECK(rig.b->mainBus.l[0] == Catch::Approx(expectedSend * 0.5f).margin(1e-5f));
        CHECK(rig.b->master.l[0] == Catch::Approx(expectedSend * 0.5f).margin(1e-5f));

        // RackBus 2 at +6 dB (volume=127, pan=-32, send=0).
        rig.m().setRackBus(0, 2, engine::mix::RackBusParams {127, 0, -32, false, false, 0}, 0);
        rig.m().prepare(44100.0, kN);
        rig.block(0b0011u, [](int t, int) { return t == 0 ? 0.25f : 0.50f; });
        const float gain127 = dsp::GainLaw::gain(127);
        CHECK(gain127 == Catch::Approx(2.0f).margin(0.05f));
        CHECK(rig.b->mainBus.l[0] == Catch::Approx(0.75f * gain127).margin(1e-5f));
        CHECK(rig.b->mainBus.r[0] == Catch::Approx(0.75f * gain127 * 0.5f).margin(1e-5f));
    }
}

TEST_CASE("mixer.two_layer.mute_solo: Layer-1 Rack Mute/Solo vs Layer-2 Track Mute/Solo, stopSteps, and Send isolation",
          "[mixer][twl]")
{
    mixertest::Rig rig;
    Scale sendFx {1.0f};
    rig.hooks.sendFx = &sendFx;

    rig.m().setTrackRackBus(0, 0, 0);
    rig.m().setTrackRackBus(0, 1, 0);
    rig.m().setTrackRackBus(0, 2, 1);
    rig.m().setTrackRackBus(0, 3, -1);

    // 1. Rack Mute blocks BOTH Rack Main output AND Rack pre-fader Send tap.
    rig.m().setRackBus(0, 0, engine::mix::RackBusParams {100, 127, 0, true, false, 0}, 0);
    rig.m().setRackBus(0, 1, engine::mix::RackBusParams {100, 0, 0, false, false, 0}, 0);
    rig.m().prepare(44100.0, kN);
    CHECK((rig.m().audibleRackMask() & 1u) == 0u);
    CHECK((rig.m().audibleRackMask() & 2u) == 2u);
    rig.block(0b1101u, [](int t, int) { return t == 0 ? 0.5f : (t == 2 ? 0.25f : 0.1f); });
    CHECK(rig.b->sendBus.l[0] == 0.0f);
    CHECK(rig.b->mainBus.l[0] == Catch::Approx(0.35f).margin(1e-6f)); // Rack 1 (0.25) + direct Track 3 (0.10)

    // 2. Independent Layer-1 Rack Solo vs Layer-2 Track Solo:
    // Both Track 0 (in Rack 0) and Track 2 (in Rack 1) have Track Solo, while only Rack 1 has Rack Solo.
    rig.m().setStrip(0, 0, strip(100, 0, 0, false, true), 0);
    rig.m().setStrip(0, 2, strip(100, 0, 0, false, true), 0);
    rig.m().setRackBus(0, 0, engine::mix::RackBusParams {100, 127, 0, false, false, 0}, 0);
    rig.m().setRackBus(0, 1, engine::mix::RackBusParams {100, 0, 0, false, true, 0}, 0);
    rig.m().prepare(44100.0, kN);
    CHECK((rig.m().audibleMask() & ((1u << 0) | (1u << 2))) == ((1u << 0) | (1u << 2)));
    CHECK(rig.m().audibleRackMask() == (1u << 1));
    rig.block(0b0101u, [](int t, int) { return t == 0 ? 0.5f : 0.25f; });
    CHECK(rig.b->mainBus.l[0] == Catch::Approx(0.25f).margin(1e-6f)); // Rack 0 silenced by Layer-1 Solo
    CHECK(rig.b->sendBus.l[0] == 0.0f);

    // 3. Layer-1 Rack 0 Solo combined with Layer-2 Track 1 Mute inside Rack 0:
    // Track 1 silenced by Layer-2 Mute; Track 2 silenced by Layer-1 Rack Solo; only Track 0 sounds.
    auto trk0 = strip(100, 0, 0, false, false);
    auto trk1 = strip(100, 0, 0, true, false);
    auto trk2 = strip(100, 0, 0, false, false);
    rig.m().setStrip(0, 0, trk0, 0);
    rig.m().setStrip(0, 1, trk1, 0);
    rig.m().setStrip(0, 2, trk2, 0);
    rig.m().setRackBus(0, 0, engine::mix::RackBusParams {100, 0, 0, false, true, 0}, 0);
    rig.m().setRackBus(0, 1, engine::mix::RackBusParams {100, 0, 0, false, false, 0}, 0);
    rig.m().prepare(44100.0, kN);
    rig.block(0b0111u, [](int t, int) { return t == 0 ? 0.4f : (t == 1 ? 0.2f : 0.1f); });
    CHECK(rig.b->mainBus.l[0] == Catch::Approx(0.4f).margin(1e-6f));

    // 4. stopSteps vs stopSound inside RackBus 0:
    // Track 0 has stopSteps=true & mute=true -> stepsMuted(0)==true, strip remains audible!
    // Track 1 has stopSteps=false & mute=true -> stepsMuted(1)==false, strip is silenced!
    trk0.stopSteps = true;
    trk0.mute = true;
    trk1.stopSteps = false;
    trk1.mute = true;
    rig.m().setStrip(0, 0, trk0, 0);
    rig.m().setStrip(0, 1, trk1, 0);
    rig.m().prepare(44100.0, kN);
    CHECK(rig.m().stepsMuted(0));
    CHECK_FALSE(rig.m().stepsMuted(1));
    CHECK((rig.m().audibleMask() & 1u) != 0u);
    CHECK((rig.m().audibleMask() & 2u) == 0u);
    rig.block(0b0011u, [](int t, int) { return t == 0 ? 0.3f : 0.6f; });
    CHECK(rig.b->mainBus.l[0] == Catch::Approx(0.3f).margin(1e-6f));
}

TEST_CASE("mixer.two_layer.scene_image_wiring: SceneImage wires rackBuses from Scene::bus, scenePattern, and trackPatterns",
          "[mixer][twl]")
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig {});

    model::Project proj {};
    auto& bus3 = proj.scenes[3].bus;
    bus3.volume = 80;
    bus3.pan = -32;
    bus3.sendA = 64;
    bus3.mute = false;
    bus3.solo = false;
    bus3.output = model::OutputAssign::Out34;
    auto& sc2 = proj.scenes[2];
    sc2.scenePattern = 5;
    sc2.trackPatterns.fill(5);
    sc2.trackPatterns[0] = 9;
    sc2.trackPatterns[1] = 12;

    const auto im = engine::scene::buildSceneImage(proj, 2, e->fx());
    REQUIRE(im->scene == 2);
    CHECK(im->rackBuses[3].volume == 80);
    CHECK(im->rackBuses[3].pan == -32);
    CHECK(im->rackBuses[3].send == 64);
    CHECK(im->rackBuses[3].outAssign == static_cast<std::uint8_t>(model::OutputAssign::Out34));
    CHECK(im->scenePattern == 5);
    CHECK(im->trackPatterns[0] == 9);
    CHECK(im->trackPatterns[1] == 12);

    e->installScene(*im);
    CHECK(e->mixer().trackRackBus(2, 0) == 2);
    CHECK(e->mixer().trackRackBus(2, 1) == 2);
    CHECK(e->mixer().trackRackBus(2, 2) == 2);
    CHECK(e->mixer().rackBus(2, 3) == im->rackBuses[3]);
    CHECK(e->switcher().activePatternFor(2, 0) == 9);
    CHECK(e->switcher().activePatternFor(2, 1) == 12);
    CHECK(e->switcher().activePatternFor(2, 4) == 5);
}

TEST_CASE("mixer.two_layer.nan_containment: NaN and Inf injected in a Track keep Main Bus and Master finite",
          "[mixer][twl]")
{
    mixertest::Rig rig;
    Scale sendFx {0.5f};
    rig.hooks.sendFx = &sendFx;
    rig.m().setGlobal(GlobalParam::MasterLimiter, 1.0f);

    rig.m().setTrackRackBus(0, 0, 0);
    rig.m().setTrackRackBus(0, 1, -1);
    rig.m().setTrackRackBus(0, 2, 0);
    rig.m().setStrip(0, 0, strip(100, 0, 127), 0);
    rig.m().setStrip(0, 1, strip(100, 0, 64), 0);
    rig.m().setStrip(0, 2, strip(100, 0, 0), 0);
    rig.m().setRackBus(0, 0, engine::mix::RackBusParams {100, 100, 0, false, false, 0}, 0);
    rig.m().prepare(44100.0, kN);

    rig.block(0b0111u, [](int t, int i) {
        if (t == 0)
        {
            if (i % 4 == 0)
                return std::numeric_limits<float>::quiet_NaN();
            if (i % 4 == 1)
                return std::numeric_limits<float>::infinity();
            if (i % 4 == 2)
                return -std::numeric_limits<float>::infinity();
            return 0.1f;
        }
        if (t == 1)
            return 0.25f;
        return 0.125f;
    });

    for (int i = 0; i < kN; ++i)
    {
        CHECK(std::isfinite(rig.b->mainBus.l[i]));
        CHECK(std::isfinite(rig.b->mainBus.r[i]));
        CHECK(std::isfinite(rig.b->sendBus.l[i]));
        CHECK(std::isfinite(rig.b->sendBus.r[i]));
        CHECK(std::isfinite(rig.b->master.l[i]));
        CHECK(std::isfinite(rig.b->master.r[i]));
    }
    // Clean tracks (Track 1 = 0.25 + Track 2 = 0.125) + finite Send A return summed pre-master into mainBus.
    CHECK(rig.b->mainBus.l[0] == Catch::Approx(0.375f + rig.b->sendBus.l[0]).margin(1e-5f));
}

TEST_CASE("BUG2: Engine routes track in Rack s through scenes[s].bus",
          "[mixer][twl][bug2]")
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig {});

    auto renderLinePeak = [&](int blocks) {
        std::array<float, kN> inL {}, inR {};
        inL.fill(0.25f);
        inR.fill(0.25f);
        std::array<const float*, 2> in {inL.data(), inR.data()};
        std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(kN));
        std::array<float*, engine::Engine::kOutputs> out {};
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        float lastPeak = 0.0f;
        for (int b = 0; b < blocks; ++b)
        {
            engine::AudioIO io;
            io.in = in.data();
            io.numIn = 2;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = kN;
            base::rt::ScopedRealtimeThread rt;
            e->process(io);
            lastPeak = 0.0f;
            for (float v : bufs[0])
                lastPeak = std::max(lastPeak, std::abs(v));
        }
        return lastPeak;
    };

    model::Project proj {};
    auto& sc2 = proj.scenes[2];
    sc2.tracks[0].type = model::TrackType::Thru;
    sc2.tracks[0].inputSource = model::input::kCodeLine;
    sc2.bus.volume = 100;
    sc2.bus.mute = false;

    auto installScene2 = [&]() {
        const auto im = engine::scene::buildSceneImage(proj, 2, e->fx());
        base::rt::ScopedRealtimeThread rt;
        e->installScene(*im);
    };

    installScene2();
    e->switcher().request(2, 0);
    const float audiblePeak = renderLinePeak(6);
    REQUIRE(e->currentScene() == 2);
    CHECK(e->mixer().trackRackBus(2, 0) == 2);
    CHECK(audiblePeak > 0.1f);

    // Muting scenes[2].bus silences the track in Rack 2.
    sc2.bus.mute = true;
    installScene2();
    CHECK(renderLinePeak(6) == 0.0f);

    // Unmuting and setting scenes[2].bus.volume = 0 also silences the track in Rack 2.
    sc2.bus.mute = false;
    sc2.bus.volume = 0;
    installScene2();
    CHECK(renderLinePeak(6) == 0.0f);

    // Restoring scenes[2].bus.volume = 100 brings audio back.
    sc2.bus.volume = 100;
    installScene2();
    CHECK(renderLinePeak(6) > 0.1f);
}

TEST_CASE("M-MR-10: Dual Global Send A/B, independent return volumes, Pre-Master nonlinear transform & -90 dBFS Send B idle-sleep",
          "[mixer][multirack][m-mr-10]")
{
    struct NonlinearShaper final : engine::mix::BusInsert
    {
        int calls = 0;
        void process(float* l, float* r) noexcept override
        {
            ++calls;
            for (int i = 0; i < kN; ++i)
            {
                l[i] = l[i] * 0.5f + 0.25f * l[i] * l[i];
                r[i] = r[i] * 0.5f + 0.25f * r[i] * r[i];
            }
        }
    };

    mixertest::Rig rig;
    Scale sendAFx {0.5f}, sendBFx {0.25f};
    NonlinearShaper masterShaper;
    rig.hooks.sendFx = &sendAFx;
    rig.hooks.sendBFx = &sendBFx;
    rig.hooks.masterFx = &masterShaper;

    // Track 0 (volume=0, sendA=127) -> Send A; Track 1 (volume=0, sendB=127) -> Send B;
    // Track 2 (volume=100) -> RackBus 3 (volume=0, sendA=127, sendB=127).
    auto s0 = strip(0, 0, 127);
    auto s1 = strip(0, 0, 0);
    s1.sendB = 127;
    auto s2 = strip(100, 0, 0);
    rig.m().setStrip(0, 0, s0, 0);
    rig.m().setStrip(0, 1, s1, 0);
    rig.m().setStrip(0, 2, s2, 0);
    rig.m().setTrackRackBus(0, 2, 3);
    engine::mix::RackBusParams rb3 {0, 127, 0, false, false, 0, 127};
    rig.m().setRackBus(0, 3, rb3, 0);

    // Independent Send A vs Send B return faders (GlobalParam::SendReturnVolume vs SendBReturnVolume).
    rig.m().setGlobal(GlobalParam::SendReturnVolume, 100.0f);  // unity (1.0f)
    rig.m().setGlobal(GlobalParam::SendBReturnVolume, 127.0f); // +6 dB (~1.995f)
    rig.m().prepare(44100.0, kN);

    rig.block(0b0111u, [](int t, int) {
        if (t == 0)
            return 0.4f;
        if (t == 1)
            return 0.2f;
        return 0.2f;
    });

    const float gSend127 = dsp::GainLaw::gain(127) * 0.5f;
    const float gRetA = dsp::GainLaw::gain(100);
    const float gRetB = dsp::GainLaw::gain(127);
    // Send A input = (0.4 + 0.2) * gSend127; wet * 0.5 * gRetA.
    const float expRetA = (0.4f + 0.2f) * gSend127 * 0.5f * gRetA;
    // Send B input = (0.2 + 0.2) * gSend127; wet * 0.25 * gRetB.
    const float expRetB = (0.2f + 0.2f) * gSend127 * 0.25f * gRetB;
    const float sumPreMaster = expRetA + expRetB;
    const float expectedMaster = sumPreMaster * 0.5f + 0.25f * sumPreMaster * sumPreMaster;

    CHECK(rig.m().sendReturnActive());
    CHECK(rig.m().sendBReturnActive());
    CHECK(rig.b->sendActive);
    CHECK(rig.b->sendBActive);
    CHECK(rig.b->master.l[0] == Catch::Approx(expectedMaster).margin(1e-5f));
    // Prove it differs strictly from post-master summing (where nonlinear shaper wouldn't see wet tails).
    CHECK(rig.b->master.l[0] != Catch::Approx(sumPreMaster).margin(1e-4f));

    // Verify SendBReturnVolume clamping and getter.
    rig.m().setGlobal(GlobalParam::SendBReturnVolume, 300.0f);
    CHECK(rig.m().global(GlobalParam::SendBReturnVolume) == 127);

    // -90 dBFS idle-sleep skip on Send B: silence all Send B feeds and verify Send B enters idle-sleep after holdout.
    s1.sendB = 0;
    rb3.sendB = 0;
    rig.m().setStrip(0, 1, s1, 0);
    rig.m().setRackBus(0, 3, rb3, 0);
    rig.m().prepare(44100.0, kN);

    struct CountingSendB final : engine::mix::BusInsert
    {
        int calls = 0;
        void process(float*, float*) noexcept override { ++calls; }
    } silentSendB;
    rig.hooks.sendBFx = &silentSendB;

    for (int b = 0; b < base::kIdleSleepHoldBlocks; ++b)
        rig.block(0u, [](int, int) { return 0.0f; });
    CHECK_FALSE(rig.m().sendBReturnActive());
    CHECK_FALSE(rig.b->sendBActive);
    const int callsAtSleep = silentSendB.calls;
    rig.block(0u, [](int, int) { return 0.0f; });
    CHECK(silentSendB.calls == callsAtSleep); // skipped cleanly while sleeping!

    // Re-exciting Send B wakes it up immediately.
    s1.sendB = 127;
    rig.m().setStrip(0, 1, s1, 0);
    rig.m().prepare(44100.0, kN);
    rig.block(0b0010u, [](int, int) { return 0.25f; });
    CHECK(rig.m().sendBReturnActive());
    CHECK(rig.b->sendBActive);
    CHECK(silentSendB.calls == callsAtSleep + 1);
}

TEST_CASE("mixer.sendB.meter: kMeterSendB records peak when Send B active and clears on idle/off without disturbing Send A/Master",
          "[mixer][sendb][meter]")
{
    mixertest::Rig rig;
    Scale sendAFx {0.5f};
    Scale sendBFx {0.5f};
    rig.hooks.sendFx = &sendAFx;
    rig.hooks.sendBFx = &sendBFx;

    auto s0 = strip(0, 0, 127); // vol=0, pan=0, sendA=127 (pre-fader tap)
    s0.sendB = 127;
    rig.m().setStrip(0, 0, s0, 0);
    rig.m().setGlobal(GlobalParam::SendReturnVolume, 100.0f);
    rig.m().setGlobal(GlobalParam::SendBReturnVolume, 100.0f);
    rig.m().prepare(44100.0, kN);

    rig.dc(1u, 0.5f); // track 0 active source feeds both sends pre-fader
    const auto& mOn = rig.m().meters();
    CHECK(mOn.peak[engine::mix::kMeterSend][0] > 0.0f);
    CHECK(mOn.peak[engine::mix::kMeterSendB][0] > 0.0f);
    CHECK(mOn.peak[engine::mix::kMeterMaster][0] > 0.0f);
    CHECK(rig.m().sendReturnActive());
    CHECK(rig.m().sendBReturnActive());

    // Turn Send B off (keep Send A active). After idle-sleep holdout, Send B meter/return clears.
    s0.sendB = 0;
    rig.m().setStrip(0, 0, s0, 0);
    rig.m().prepare(44100.0, kN);
    for (int b = 0; b < base::kIdleSleepHoldBlocks; ++b)
        rig.dc(1u, 0.5f);
    rig.dc(1u, 0.5f); // one extra block to observe the slept/cleared meter state

    const auto& mOff = rig.m().meters();
    CHECK_FALSE(rig.m().sendBReturnActive());
    CHECK_FALSE(rig.b->sendBActive);
    CHECK(mOff.peak[engine::mix::kMeterSendB][0] == 0.0f);
    CHECK(mOff.peak[engine::mix::kMeterSendB][1] == 0.0f);
    // Send A and Master remain active/undisturbed.
    CHECK(rig.m().sendReturnActive());
    CHECK(mOff.peak[engine::mix::kMeterSend][0] > 0.0f);
    CHECK(mOff.peak[engine::mix::kMeterMaster][0] > 0.0f);
}

TEST_CASE("mixer.xyFx: xyFxAwake gates hook invocation and master idle-sleep (SSOT-06)", "[mixer][xyfx][idle]")
{
    struct CountingInsert final : engine::mix::BusInsert
    {
        int calls = 0;
        void process(float*, float*) noexcept override { ++calls; }
    };

    SECTION("xyFxAwake=true: silent master input still invokes xyFx hook")
    {
        mixertest::Rig rig;
        CountingInsert xy;
        rig.hooks.xyFx = &xy;
        rig.hooks.xyFxAwake = true;
        rig.m().prepare(44100.0, kN);

        rig.block(0u, [](int, int) { return 0.0f; }); // silent master input

        CHECK(xy.calls == 1);
        CHECK(rig.m().hasActiveAudio());
    }

    SECTION("xyFxAwake=false: silent master input takes idle-sleep path and skips xyFx hook")
    {
        mixertest::Rig rig;
        CountingInsert xy;
        rig.hooks.xyFx = &xy;
        rig.hooks.xyFxAwake = false;
        rig.m().prepare(44100.0, kN);

        rig.block(0u, [](int, int) { return 0.0f; }); // silent master input

        CHECK(xy.calls == 0);
        CHECK_FALSE(rig.m().hasActiveAudio());
    }
}
