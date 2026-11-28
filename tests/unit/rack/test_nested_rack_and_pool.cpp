// SPEC-RACK-01, SPEC-RACK-02 & SPEC-RACK-03:
//   - NestedRack 64 cells over 48-voice pool (Idle-Sleep <= -90 dBFS at 0% DSP cost)
//   - Deterministic ERR_CELL_MACHINE_EXCEEDS_DSP_BUDGET guard & KickSub voice-steal protection
//   - Polyrhythmic 7/11/13-step cell lanes, Output Override (Out34/FilterSend), and strict PFL Cue vs MAIN isolation
#include "core/model/NestedRack.h"
#include "core/util/Realtime.h"
#include "engine/rack/NestedRackEngine.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>

using namespace engine::rack;
namespace cm = core::model;

TEST_CASE("rack: 64 cells over 48-voice pool enter Idle-Sleep <= -90 dBFS and protect KickSub on voice stealing",
          "[rack][fuzz][rack01][rack02]")
{
    CHECK(kCells == 64);
    CHECK(kPoolVoices == 48);

    // Pure model validation & DSP budget guard (SPEC-RACK-02)
    CHECK(cm::validateCellTrackMachine(cm::TrackMode::Sample) == cm::CellValidationError::None);
    CHECK(cm::validateCellTrackMachine(cm::TrackMode::Midi) == cm::CellValidationError::None);
    CHECK(cm::validateCellTrackMachine(cm::TrackMode::NestedRack) == cm::CellValidationError::ExceedsDspBudget);
    CHECK(cm::validateCellTrackMachine(cm::TrackMode::WarpedStem) == cm::CellValidationError::ExceedsDspBudget);
    CHECK(cm::validateCellTrackMachine(cm::TrackMode::LiveLooper) == cm::CellValidationError::ExceedsDspBudget);
    CHECK(cm::validateCellTrackMachine(cm::TrackMode::Plugin, true) == cm::CellValidationError::ExceedsDspBudget);
    CHECK(cm::validateCellTrackMachine(cm::TrackMode::Plugin, false) == cm::CellValidationError::None);
    CHECK(cm::cellValidationMessage(cm::CellValidationError::ExceedsDspBudget)
              .find("ERR_CELL_MACHINE_EXCEEDS_DSP_BUDGET") != std::string_view::npos);

    // Boundary fuzzing on RackCell
    {
        cm::RackCell bad{};
        bad.perCellStepCount = 0;
        CHECK(cm::validateRackCell(bad) == cm::CellValidationError::InvalidStepCount);
        bad.perCellStepCount = 129;
        CHECK(cm::validateRackCell(bad) == cm::CellValidationError::InvalidStepCount);
        bad.perCellStepCount = 16;
        bad.cellMidiChannel = 17;
        CHECK(cm::validateRackCell(bad) == cm::CellValidationError::InvalidMidiChannel);
        bad.cellMidiChannel = 1;
        bad.cellMidiNote = 128;
        CHECK(cm::validateRackCell(bad) == cm::CellValidationError::InvalidMidiNote);
        bad.cellMidiNote = 60;
        bad.volume = 128;
        CHECK(cm::validateRackCell(bad) == cm::CellValidationError::InvalidGain);
        bad.volume = 100;
        bad.pan = -65;
        CHECK(cm::validateRackCell(bad) == cm::CellValidationError::InvalidPan);
    }

    NestedRackEngine rack;
    rack.prepare(44100.0);

    // Engine-level guard rejects heavy machines (#0, #3, #4, #5-poly, Tier B/C)
    CHECK(rack.setCellMachine(0, engine::TrackMachine::NestedRack) ==
          engine::DspBudgetError::CellMachineExceedsDspBudget);
    CHECK(rack.setCellMachine(0, engine::TrackMachine::WarpedStem) ==
          engine::DspBudgetError::CellMachineExceedsDspBudget);
    CHECK(rack.setCellMachine(0, engine::TrackMachine::LiveLooper) ==
          engine::DspBudgetError::CellMachineExceedsDspBudget);
    CHECK(rack.setCellMachine(0, engine::TrackMachine::SynthPlugin, true) ==
          engine::DspBudgetError::CellMachineExceedsDspBudget);
    CHECK(rack.setCellMachine(0, engine::TrackMachine::SynthPlugin, false, engine::PluginCpuTier::B, false) ==
          engine::DspBudgetError::CellMachineExceedsDspBudget);
    CHECK(rack.setCellMachine(0, engine::TrackMachine::Sampler) == engine::DspBudgetError::Ok);

    // Idle-Sleep transition <= -90 dBFS (0% DSP cost when silent)
    NestedCellConfig kickCfg{};
    kickCfg.kind = CellEngineKind::CellDrumSynth;
    kickCfg.synth = SynthKind::Kick808;
    kickCfg.priority = VoicePriority::KickSub;
    kickCfg.releaseMs = 5.0f;
    rack.setCellConfig(0, kickCfg);

    RackRenderOutputs out{};
    const std::size_t violBefore = core::rt::violationCount();
    {
        core::rt::ScopedRealtimeThread rt;
        rack.triggerCell(0, 120);
        REQUIRE(rack.activeVoices() == 1);
        for (int b = 0; b < 400 && rack.activeVoices() > 0; ++b)
            rack.render(out, engine::kBlockFrames);
    }
    CHECK(core::rt::violationCount() == violBefore);
    CHECK(rack.activeVoices() == 0);
    CHECK(rack.voicePool().idleSleepTransitions() >= 1);

    // Priority stealing: fill pool with 16 KickSub + 32 CymbalTail, then trigger another KickSub -> steals CymbalTail
    VoicePool48 pool;
    pool.prepare(44100.0);
    for (int i = 0; i < 16; ++i)
    {
        VoiceTrigger t{};
        t.cell = static_cast<std::uint8_t>(i);
        t.synth = SynthKind::Kick808;
        t.priority = VoicePriority::KickSub;
        t.releaseMs = 2000.0f;
        REQUIRE(pool.trigger(t) >= 0);
    }
    for (int i = 16; i < 48; ++i)
    {
        VoiceTrigger t{};
        t.cell = static_cast<std::uint8_t>(i);
        t.synth = SynthKind::Hat;
        t.priority = VoicePriority::CymbalTail;
        t.releaseMs = 2000.0f;
        REQUIRE(pool.trigger(t) >= 0);
    }
    CHECK(pool.activeCount() == 48);

    VoiceTrigger extraKick{};
    extraKick.cell = 60;
    extraKick.synth = SynthKind::Kick909;
    extraKick.priority = VoicePriority::KickSub;
    extraKick.releaseMs = 2000.0f;
    const int stolenIdx = pool.trigger(extraKick);
    REQUIRE(stolenIdx >= 0);
    CHECK(pool.stealCount() == 1);
    int kickCount = 0;
    for (int i = 0; i < kPoolVoices; ++i)
        if (pool.voice(i).active() && pool.voice(i).priority() == VoicePriority::KickSub)
            ++kickCount;
    CHECK(kickCount == 17);

    // If all 48 voices are KickSub, a lower-priority Perc voice cannot steal KickSub (-1 refused)
    pool.reset();
    for (int i = 0; i < 48; ++i)
    {
        VoiceTrigger t{};
        t.cell = static_cast<std::uint8_t>(i);
        t.synth = SynthKind::Kick808;
        t.priority = VoicePriority::KickSub;
        t.releaseMs = 2000.0f;
        REQUIRE(pool.trigger(t) >= 0);
    }
    VoiceTrigger lowPerc{};
    lowPerc.cell = 63;
    lowPerc.synth = SynthKind::Snare;
    lowPerc.priority = VoicePriority::Perc;
    CHECK(pool.trigger(lowPerc) == -1);
}

TEST_CASE("rack: polyrhythmic 7/11/13-step cell lanes and strict PFL Cue vs MAIN isolation", "[rack][rack03]")
{
    NestedRackEngine rack;
    rack.prepare(44100.0);

    // Cell 0: 7-step lane -> Out34
    NestedCellConfig c0{};
    c0.kind = CellEngineKind::CellDrumSynth;
    c0.synth = SynthKind::Kick808;
    c0.outputOverride = CellOutputTarget::Out34;
    c0.stepLength = 7;
    c0.stepVelocity[0] = 120;
    rack.setCellConfig(0, c0);

    // Cell 1: 11-step lane -> FilterSend
    NestedCellConfig c1{};
    c1.kind = CellEngineKind::CellDrumSynth;
    c1.synth = SynthKind::Snare;
    c1.outputOverride = CellOutputTarget::FilterSend;
    c1.stepLength = 11;
    c1.stepVelocity[0] = 110;
    rack.setCellConfig(1, c1);

    // Cell 2: 13-step lane -> PFL Cue ONLY (INV-LTG-05: 0 leakage into main / rackSubMix)
    NestedCellConfig c2{};
    c2.kind = CellEngineKind::CellDrumSynth;
    c2.synth = SynthKind::Hat;
    c2.outputOverride = CellOutputTarget::Main;
    c2.pflCue = true;
    c2.stepLength = 13;
    c2.stepVelocity[0] = 127;
    rack.setCellConfig(2, c2);

    RackRenderOutputs out{};
    float mainEnergy = 0.0f;
    float subMixEnergy = 0.0f;
    float out34Energy = 0.0f;
    float filterEnergy = 0.0f;
    float pflEnergy = 0.0f;

    // Advance 8 sixteenth steps (0..7) -> cell 0 (len 7) wraps to step 0, cells 1 & 2 (len 11, 13) reach step 7
    rack.advanceSequencer(0.0, 2.0, true);
    for (int b = 0; b < 4; ++b)
    {
        rack.render(out, engine::kBlockFrames);
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            mainEnergy += std::fabs(out.main.l[i]) + std::fabs(out.main.r[i]);
            subMixEnergy += std::fabs(out.rackSubMix.l[i]) + std::fabs(out.rackSubMix.r[i]);
            out34Energy += std::fabs(out.out34.l[i]) + std::fabs(out.out34.r[i]);
            filterEnergy += std::fabs(out.filterSend.l[i]) + std::fabs(out.filterSend.r[i]);
            pflEnergy += std::fabs(out.pflCue.l[i]) + std::fabs(out.pflCue.r[i]);
        }
    }
    CHECK(rack.currentStep(0) == 0);
    CHECK(rack.currentStep(1) == 7);
    CHECK(rack.currentStep(2) == 7);
    CHECK(out34Energy > 0.1f);
    CHECK(filterEnergy > 0.1f);
    CHECK(pflEnergy > 0.1f);
    CHECK(mainEnergy == 0.0f);
    CHECK(subMixEnergy == 0.0f);
}
