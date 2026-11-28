// SPEC-RED-01B: Mixer parallel delay compensation (PDC) ring aligns dry tracks without RT allocation.
#include "core/util/Realtime.h"
#include "engine/mixer/Mixer.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <limits>
#include <vector>

using namespace engine::mixer;

TEST_CASE("mixer: parallel dry-track ring delay aligns TrackPreFx/PostFx without RT alloc", "[mixer][fuzz][red01]")
{
    Mixer mixer;
    mixer.prepare(44100.0, 512);
    REQUIRE(mixer.pdcRingCapacity() >= static_cast<std::size_t>(Mixer::kPdcRingCapacity));

    // Boundary fuzzing for setParallelDelayCompensation
    mixer.setParallelDelayCompensation(-1, 36);
    CHECK(mixer.parallelDelayTrack() == -1);
    CHECK(mixer.parallelDelayCompensation() == 0);

    mixer.setParallelDelayCompensation(99, 36);
    CHECK(mixer.parallelDelayTrack() == -1);
    CHECK(mixer.parallelDelayCompensation() == 0);

    mixer.setParallelDelayCompensation(0, -10);
    CHECK(mixer.parallelDelayTrack() == -1);
    CHECK(mixer.parallelDelayCompensation() == 0);

    mixer.setParallelDelayCompensation(0, 999999);
    CHECK(mixer.parallelDelayTrack() == 0);
    CHECK(mixer.parallelDelayCompensation() == Mixer::kMaxPdcDelayFrames);

    // Phase alignment check: AFS on track 0 with 36-sample delay; dry track 1 must arrive delayed by 36 samples.
    constexpr int kDelay = 36;
    mixer.prepare(44100.0, 512);
    StripParams unity{};
    unity.volume = 100; // unity 0 dB
    unity.pan = 0;
    mixer.setStrip(0, 0, unity, 0);
    mixer.setStrip(0, 1, unity, 0);
    mixer.prepare(44100.0, 512); // settle ramps cleanly

    const std::size_t violBefore = core::rt::violationCount();
    std::array<float, 4 * engine::kBlockFrames> dryMainL{};
    {
        core::rt::ScopedRealtimeThread rt;
        mixer.setParallelDelayCompensation(0, kDelay);

        engine::stages::BlockBuffers b{};
        Hooks h{};
        engine::BlockContext ctx{};
        for (int blk = 0; blk < 4; ++blk)
        {
            b.track[0].clear();
            b.track[1].clear();
            b.mainBus.clear();
            b.sendBus.clear();
            b.master.clear();
            b.activeTracks = 0x3u;
            if (blk == 0)
            {
                // Dry track 1 gets an impulse at sample 0; AFS track 0 gets an already-delayed impulse at kDelay.
                b.track[1].l[0] = 0.5f;
                b.track[1].r[0] = 0.5f;
                b.track[0].l[kDelay] = -0.5f; // inverted reference impulse to verify exact phase-null
                b.track[0].r[kDelay] = -0.5f;
            }
            mixer.process(ctx, b, h);
            for (int i = 0; i < engine::kBlockFrames; ++i)
                dryMainL[static_cast<std::size_t>(blk * engine::kBlockFrames + i)] = b.mainBus.l[i];
        }
    }
    CHECK(core::rt::violationCount() == violBefore);

    // Phase-null check: delayed dry track 1 impulse + track 0 impulse at sample kDelay must cancel to ~0 everywhere.
    float maxResidual = 0.0f;
    for (float s : dryMainL)
        maxResidual = std::max(maxResidual, std::fabs(s));
    CHECK(maxResidual < 1e-5f);

    // Verify dry track alone actually arrived at sample kDelay when track 0 is silent.
    mixer.prepare(44100.0, 512);
    mixer.setParallelDelayCompensation(0, kDelay);
    engine::stages::BlockBuffers b{};
    Hooks h{};
    engine::BlockContext ctx{};
    b.activeTracks = 0x2u;
    b.track[1].l[0] = 0.5f;
    b.track[1].r[0] = 0.5f;
    mixer.process(ctx, b, h);
    CHECK(std::fabs(b.mainBus.l[0]) < 1e-6f);
    CHECK(b.mainBus.l[kDelay] == Catch::Approx(0.5f).margin(1e-5f));
}
