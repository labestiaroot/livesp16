// SPEC-MC707-03: LiveLooperEngine (<= 64 MiB ceiling, QREC, 8-layer undo, auto-slice) &
//               ScatterEngine (<= 1.75 MiB ring, phase-locked return).
#include "core/util/Realtime.h"
#include "engine/looper/LiveLooperEngine.h"
#include "engine/scatter/ScatterEngine.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <vector>

using namespace engine::looper;
using namespace engine::scatter;

TEST_CASE("looper: LiveLooperEngine enforces <= 64 MiB arena, QREC bar boundary, 8-layer undo & limit stop",
          "[looper][soak][mc707]")
{
    LiveLooperEngine looper;
    looper.prepare(44100.0, kMaxBufferBytes * 2); // request 128 MiB -> clamped strictly <= 64 MiB
    REQUIRE(looper.allocatedBytes() <= kMaxBufferBytes);
    CHECK(looper.capacityFrames() <= kMaxTotalFrames);

    // Compact arena test to hit capacity limit cleanly
    looper.prepare(44100.0, 4096u * 2u * sizeof(float));
    REQUIRE(looper.capacityFrames() == 4096);

    looper.setQrec(QrecQuantize::Bar);
    looper.triggerRec(1.5); // mid-bar -> arms QREC
    CHECK(looper.state() == LooperState::ArmedQrec);

    std::array<float, engine::kBlockFrames> inL{}, inR{}, outL{}, outR{};
    inL.fill(0.4f);
    inR.fill(-0.4f);

    LooperState stAfterFirst = LooperState::Stopped;
    LooperState stAfterBar = LooperState::Stopped;
    LooperState stPlaying = LooperState::Stopped;
    std::int64_t framesAfterRec = 0;
    int undoAfterRec = 0;
    LooperState stOverdub = LooperState::Stopped;
    int undoAfterOverdub = 0;
    bool undoOk = false;
    int undoAfterUndo = 0;
    int redoAfterUndo = 0;
    bool redoOk = false;
    int undoAfterRedo = 0;
    int foundSlices = 0;
    bool limitHit = false;

    const std::size_t violBefore = core::rt::violationCount();
    {
        core::rt::ScopedRealtimeThread rt;
        // Still before bar 1 (PPQ 4.0) -> stays ArmedQrec
        looper.process(inL.data(), inR.data(), outL.data(), outR.data(), engine::kBlockFrames, 1.5, 1.75, 120.0);
        stAfterFirst = looper.state();

        // Crosses bar boundary PPQ 4.0 -> transitions to Recording
        looper.process(inL.data(), inR.data(), outL.data(), outR.data(), engine::kBlockFrames, 3.8, 4.05, 120.0);
        stAfterBar = looper.state();

        for (int b = 0; b < 8; ++b)
            looper.process(inL.data(), inR.data(), outL.data(), outR.data(), engine::kBlockFrames, 4.1 + b * 0.1,
                           4.2 + b * 0.1, 120.0);

        looper.stopRecording();
        stPlaying = looper.state();
        framesAfterRec = looper.loopFrames();
        undoAfterRec = looper.undoCount();

        // Overdub layer 2 + Undo/Redo
        looper.triggerRec(5.0);
        stOverdub = looper.state();
        looper.process(inL.data(), inR.data(), outL.data(), outR.data(), engine::kBlockFrames, 5.0, 5.1, 120.0);
        looper.stopRecording();
        undoAfterOverdub = looper.undoCount();
        undoOk = looper.undo();
        undoAfterUndo = looper.undoCount();
        redoAfterUndo = looper.redoCount();
        redoOk = looper.redo();
        undoAfterRedo = looper.undoCount();

        // Auto-slice detection (no RT alloc)
        std::array<std::int64_t, 16> slices{};
        foundSlices = looper.exportAutoSlices(slices.data(), 16, 0.08f);

        // Exhaust arena during continuous recording -> limitReached() protects 64 MiB / capacity ceiling cleanly
        looper.reset();
        looper.setQrec(QrecQuantize::Free);
        looper.triggerRec(6.0);
        for (int b = 0; b < 100 && ! looper.limitReached(); ++b)
            looper.process(inL.data(), inR.data(), outL.data(), outR.data(), engine::kBlockFrames, 6.0 + b * 0.1,
                           6.1 + b * 0.1, 120.0);
        limitHit = looper.limitReached();
    }
    CHECK(core::rt::violationCount() == violBefore);
    CHECK(stAfterFirst == LooperState::ArmedQrec);
    CHECK(stAfterBar == LooperState::Recording);
    CHECK(stPlaying == LooperState::Playing);
    CHECK(framesAfterRec > 0);
    CHECK(undoAfterRec == 0);
    CHECK(stOverdub == LooperState::Overdubbing);
    CHECK(undoAfterOverdub == 1);
    CHECK(undoOk);
    CHECK(undoAfterUndo == 0);
    CHECK(redoAfterUndo == 1);
    CHECK(redoOk);
    CHECK(undoAfterRedo == 1);
    CHECK(foundSlices >= 1);
    CHECK(limitHit);
}

TEST_CASE("looper: ScatterEngine allocates <= 1.75 MiB ring and preserves exact phase on release", "[looper][mc707]")
{
    ScatterEngine scatter;
    scatter.prepare(44100.0, engine::kBlockFrames);
    REQUIRE(scatter.ringBytes() <= ScatterEngine::kMaxRingBytes);

    std::array<float, engine::kBlockFrames> l{}, r{};
    bool engagedMid = false;
    bool engagedEnd = true;
    const std::size_t violBefore = core::rt::violationCount();
    {
        core::rt::ScopedRealtimeThread rt;
        for (int b = 0; b < 16; ++b)
        {
            l.fill(0.25f);
            r.fill(0.25f);
            scatter.process(l.data(), r.data(), engine::kBlockFrames, 120.0, true);
        }
        scatter.setPattern(ScatterPattern::Stutter16th);
        scatter.setPad(1, true, false);
        engagedMid = scatter.engaged();
        for (int b = 0; b < 16; ++b)
        {
            l.fill(0.5f);
            r.fill(0.5f);
            scatter.process(l.data(), r.data(), engine::kBlockFrames, 120.0, true);
        }
        scatter.setPad(1, false, false);
        engagedEnd = scatter.engaged();
        for (int b = 0; b < 16; ++b)
        {
            l.fill(0.125f);
            r.fill(0.125f);
            scatter.process(l.data(), r.data(), engine::kBlockFrames, 120.0, true);
        }
    }
    CHECK(core::rt::violationCount() == violBefore);
    CHECK(engagedMid);
    CHECK_FALSE(engagedEnd);
    CHECK(scatter.absoluteFrame() == static_cast<std::uint64_t>(48 * engine::kBlockFrames));
}
