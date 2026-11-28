// SPEC-MC707-01, SPEC-MC707-02 & SPEC-MC707-03:
//   - Split 8+8 concurrent clips, ClipSoundSource 2-10 ms crossfade, 128-step TR-REC, TrigCond, Ratchets, 8x Motion
//   - PadVcaFilter ADC normalisation, hold latch & 10 ms anti-zipper slew
//   - AudioInputBpmDetector -45 dBFS threshold & [40..220] BPM lock
#include "core/model/ClipSlot.h"
#include "core/model/MotionLane.h"
#include "core/util/Realtime.h"
#include "engine/modulation/PadVcaFilter.h"
#include "engine/sequencer/ClipSoundSource.h"
#include "engine/sequencer/Sequencer128.h"
#include "engine/transport/AudioInputBpmDetector.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <limits>
#include <vector>

using namespace engine::sequencer;

TEST_CASE("seq: Split 8+8 concurrent clips, ClipSoundSource crossfade, 128-step, 8x Motion & boundary fuzz",
          "[sequencer][fuzz][mc707]")
{
    Sequencer128 seq;
    seq.prepare(44100.0);

    // Boundary fuzzing (INV-LTG-03)
    CHECK_FALSE(seq.setTrackLength(-1, 16));
    CHECK_FALSE(seq.setTrackLength(0, 0));
    CHECK_FALSE(seq.setTrackLength(0, 129));
    CHECK_FALSE(seq.setClockScale(0, std::numeric_limits<float>::quiet_NaN()));
    CHECK_FALSE(seq.setClockScale(0, -1.0f));
    CHECK_FALSE(seq.setClockScale(0, 100.0f));
    CHECK_FALSE(seq.setStep(0, -1, Step128{}));
    CHECK_FALSE(seq.setStep(0, 128, Step128{}));
    CHECK_FALSE(seq.setMotionLane(0, 8, MotionLane128{}));

    // Split 8+8 clip matrix: Group A (slots 0..7) + Group B (slots 8..15) run concurrently!
    auto& mat = seq.matrix();
    mat.setMode(MatrixMode::Split8x8);
    ClipSlotState slotA{};
    slotA.populated = true;
    slotA.group = 0;
    slotA.quantize = LaunchQuantize::Free;
    ClipSlotState slotB{};
    slotB.populated = true;
    slotB.group = 1;
    slotB.quantize = LaunchQuantize::Free;
    mat.configureClip(0, 0, slotA);
    mat.configureClip(0, 8, slotB);
    REQUIRE(mat.launchClip(0, 0, 0.0));
    REQUIRE(mat.launchClip(0, 8, 0.0));
    CHECK(mat.isPlaying(0, 0));
    CHECK(mat.isPlaying(0, 8));
    CHECK(mat.activeCount(0) == 2);

    // 128-step length, step 127 trigger + ratchet + CycleAofB + 8x Motion lanes
    REQUIRE(seq.setTrackLength(0, 128));
    Step128 s0{};
    s0.velocity = 110;
    s0.ratchetCount = 4;
    s0.condition = TrigCondition::Always;
    REQUIRE(seq.setStep(0, 0, s0));

    Step128 s127{};
    s127.velocity = 95;
    s127.condition = TrigCondition::CycleAofB;
    s127.cycleA = 1;
    s127.cycleB = 2;
    REQUIRE(seq.setStep(0, 127, s127));

    for (int lane = 0; lane < kMotionLanes; ++lane)
    {
        MotionLane128 ml{};
        ml.enabled = true;
        ml.targetParam = core::ParamId{static_cast<std::uint16_t>(10 + lane)};
        ml.active[0] = true;
        ml.values[0] = 0.1f * static_cast<float>(lane + 1);
        REQUIRE(seq.setMotionLane(0, lane, ml));
    }

    const std::size_t violBefore = core::rt::violationCount();
    {
        core::rt::ScopedRealtimeThread rt;
        seq.process(0.0, 0.25, 120.0, true);
    }
    CHECK(core::rt::violationCount() == violBefore);
    CHECK(seq.eventCount() >= 4); // 4 ratchets on step 0
    CHECK(seq.motionCount() == kMotionLanes);

    // ClipSoundSource 2..10 ms crossfade handover clamp & continuity
    ClipSoundSource src;
    src.prepare(44100.0, 5.0f);
    src.setCrossfadeMs(0.5f);
    CHECK(src.crossfadeMs() == Catch::Approx(ClipSoundSource::kMinCrossfadeMs));
    src.setCrossfadeMs(25.0f);
    CHECK(src.crossfadeMs() == Catch::Approx(ClipSoundSource::kMaxCrossfadeMs));
    src.setCrossfadeMs(5.0f);

    ClipSoundConfig cfg1{};
    cfg1.mode = SoundSourceMode::ClipOverride;
    cfg1.presetIndex = 3;
    src.switchClip(1, cfg1);
    CHECK(src.crossfading());
    std::array<float, engine::kBlockFrames> outL{}, outR{}, inL{}, inR{}, dstL{}, dstR{};
    outL.fill(1.0f);
    outR.fill(1.0f);
    inL.fill(-1.0f);
    inR.fill(-1.0f);
    src.mixHandover(outL.data(), outR.data(), inL.data(), inR.data(), dstL.data(), dstR.data(), engine::kBlockFrames);
    // Smooth fade from +1 toward -1 without hard discontinuity on frame 0
    CHECK(dstL[0] > dstL[engine::kBlockFrames - 1]);
}

TEST_CASE("seq: PadVcaFilter ADC normalise, hold latch & AudioInputBpmDetector -45 dBFS gate", "[sequencer][mc707]")
{
    using namespace engine::modulation;
    CHECK(PadVcaFilter::normaliseAdcPressure(100) == 0.0f);
    CHECK(PadVcaFilter::normaliseAdcPressure(900) == 1.0f);
    CHECK(PadVcaFilter::normaliseAdcPressure(523) > 0.45f);

    PadVcaFilter padMod;
    padMod.prepare(44100.0);
    PadModConfig cfg{};
    cfg.mode = PadModMode::Vca;
    padMod.setConfig(0, cfg);
    padMod.setPressure(0, 0.5f);
    padMod.setHold(0, true);
    std::array<float, engine::kBlockFrames> l{}, r{};
    l.fill(1.0f);
    r.fill(1.0f);
    padMod.processTrack(0, l.data(), r.data(), engine::kBlockFrames); // latches 0.5f while held
    padMod.setPressure(0, 0.0f);                                      // release pressure -> held at latched 0.5f
    for (int b = 0; b < 30; ++b)
    {
        l.fill(1.0f);
        r.fill(1.0f);
        padMod.processTrack(0, l.data(), r.data(), engine::kBlockFrames);
    }
    CHECK(padMod.currentLevel(0) == Catch::Approx(0.5f).margin(0.05f));

    // AudioInputBpmDetector: -60 dBFS noise stays NO SIGNAL; 120 BPM impulses lock
    engine::transport::AudioInputBpmDetector det;
    det.prepare(44100.0);
    std::array<float, engine::kBlockFrames> lowL{}, lowR{};
    lowL.fill(0.001f); // -60 dBFS < -45 dBFS
    lowR.fill(0.001f);
    for (int b = 0; b < 20; ++b)
        det.process(lowL.data(), lowR.data(), engine::kBlockFrames);
    CHECK_FALSE(det.signalPresent());

    det.reset();
    // 120 BPM = 22050 samples per beat
    constexpr int kTotalSamples = 44100 * 4;
    for (int pos = 0; pos < kTotalSamples; pos += engine::kBlockFrames)
    {
        std::array<float, engine::kBlockFrames> blkL{}, blkR{};
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            const int s = pos + i;
            if ((s % 22050) < 128)
                blkL[static_cast<std::size_t>(i)] = blkR[static_cast<std::size_t>(i)] = 0.8f;
        }
        det.process(blkL.data(), blkR.data(), engine::kBlockFrames);
    }
    CHECK(det.signalPresent());
    CHECK(det.bpm() >= 115.0f);
    CHECK(det.bpm() <= 125.0f);
}
