// The MASTER TEMPO CPU governor. The FX-051 worst case (32 inserts on Distortion ≈ 448k + Reverb, Send Delay and a
// Master Compressor ≈ 40k) leaves ≈ 210k cycles of the 700k block for voices, mixer and sequencer, so all 16 MASTER
// TEMPO voices cannot run next to it. A track Reverb counts as an active insert (it costs ≈ 1.35 × the Distortion: a
// Reverb on all 16 tracks instead of 16 Distortions adds ≈ 80k). Once per block:
//
//   score   = 8 · reverb + active inserts + 2 · MASTER TEMPO players     (the reference heuristic, FX-864)
//   tier    = 1 ("cheaper") when score ≥ 33, else 0
//   predict = base + inserts · insertCycles + reverb · reverbCycles + players · voiceCycles[tier]
//   hold    = predict + voiceCycles[tier] > deadline   → new MASTER TEMPO notes play as RESAMPLE (caution chip)
//
// Sounding stretched notes are never cut (the hold applies to new notes only), so with every voice already stretching
// the prediction may exceed the deadline — the tier switch (applied at each next note) is what brings it back. The
// cycle constants are A9 estimates from the budget table and the benches (tests/bench/bench_engine.cpp,
// tests/bench/bench_fx.cpp), to be replaced with device-bench numbers.
#pragma once

#include <cstdint>

namespace engine::fxbank
{
class FxSlotBank;
}

namespace engine::voice::stretch
{
struct GovernorInput
{
    int reverb = 0;            // Send FX slot running the Reverb (0/1)
    int activeInserts = 0;     // non-idle insert slots (32 track inserts, plus a non-Reverb Send FX and the Master FX)
    int masterTempoVoices = 0; // voices sounding with a stretcher this block
};

struct GovernorConfig
{
    int lowQualityScore = 33;                   // FX-864
    double deadlineCycles = 1445442.0;          // 64 frames @ 44.1 kHz on 996 MHz Cortex-A9 (64 / 44100 * 996e6)
    double baseCycles = 120000.0;               // 16 plain voices, mixer, sequencer, meters
    double insertCycles = 14000.0;              // the dearest insert (Distortion, FX-051)
    double reverbCycles = 19000.0;              // the FDN Reverb ≈ 1.35 × the Distortion (tests/bench/bench_fx.cpp)
    double voiceCycles[2] = {16000.0, 12000.0}; // per MASTER TEMPO stereo voice: tier 0, tier 1 (target)

    // Calibrated Cortex-A9 hardware profile (budgets from tests/bench/bench_engine.cpp &
    // tests/bench/bench_fx.cpp; there is no bench_stretch binary).
    static constexpr GovernorConfig cortexA9Calibrated() noexcept
    {
        return {33, 1445442.0, 120000.0, 14000.0, 19000.0, {15200.0, 11400.0}};
    }

    // Post-PR-E1C/E1D FX weights (informational; the default ctor stays the spec reference and existing
    // test_stretch_governor.cpp invariants are unchanged): inserts stay at 14k (Distortion FX-051 worst case,
    // Saturator 2x within budget per bench_fx), reverb at 19k (~1.35x insert per bench_fx). Governors that want
    // the calibrated insert/reverb pair without touching the spec defaults can use postE1DCalibrated().
    static constexpr double kPostE1DInsertCycles = 14000.0;
    static constexpr double kPostE1DReverbCycles = 19000.0;
    static constexpr GovernorConfig postE1DCalibrated() noexcept
    {
        return {33, 1445442.0, 120000.0, kPostE1DInsertCycles, kPostE1DReverbCycles, {15200.0, 11400.0}};
    }
};

struct GovernorDecision
{
    int score = 0;
    int tier = 0;
    bool holdNew = false; // new MASTER TEMPO notes play as RESAMPLE
    double predictedCycles = 0.0;
};

GovernorDecision govern(const GovernorInput&, const GovernorConfig& = {}) noexcept;

// The FX part of the input from the slot bank (audio thread, block start; masterTempoVoices left at 0).
GovernorInput governorInput(const fxbank::FxSlotBank&) noexcept;
} // namespace engine::voice::stretch
