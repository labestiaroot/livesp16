// Per-sample-rate tables of the amp envelope (std::exp / std::pow only in
// set-up and on a tempo change, never per block). Built from model::ampenv's time map:
//   frames  segment length in samples for every stage × display index (INFINITY = kInfinite), with sync off and on (the
//           time units at the tempo)
//   rho     per-sample ratio of the CURVE shapes, in double (the envelope keeps its geometric state in double per run,
//           so a 32 s curve does not drift): attack residual reaches −60 dB at the attack time (ρ^N = 1e-3), release
//           reaches −80 dB at the release time (ρ^N = 1e-4), then cut
// A release is never shorter than kDeclickFrames (RELEASE 0 = 0 s in the time map, but a gate release or a hold end
// must not click: NFR-031); an attack that restarts from a level above zero has the same floor.
#pragma once

#include "model/EnvTime.h"

#include <array>
#include <cstdint>

namespace engine::mod
{
class AmpEnvTables
{
public:
    static constexpr std::int32_t kInfinite = -1;
    static constexpr int kDeclickFrames = 32;           // ≈ 0.73 ms at 44.1 kHz
    static constexpr int kKillFrames = 64;              // kill(): 64-frame de-click to 0 (choke, panic)
    static constexpr double kBypassRampSeconds = 0.002; // ENV-009: 2 ms ramps at start and stop
    static constexpr double kAttackResidual = 1.0e-3;   // −60 dB (ENV-004)
    static constexpr double kReleaseResidual = 1.0e-4;  // −80 dB (ENV-004)

    struct Segment
    {
        std::int32_t frames = 0; // kInfinite = never ends
        double rho = 0.0;        // CURVE ratio per sample (attack: of the residual; release: of the level)
    };

    // VELOCITY 0–127 → the envelope's peak (stock 1.60's law, matching the emulator's level measurements): 0 =
    // silence, then straight runs, each steeper than the last, from −50 dB at 1 to unity at 127. Never a boost.
    static float velocityLevel(int index) noexcept;

    // Message thread / before the device starts: computes every table (≈ 400 libm calls).
    void prepare(double sampleRate) noexcept;
    // At most once per block, only when the tempo changed: the sync tables (≈ 260 exp). Returns true when recomputed.
    bool setTempo(double bpm) noexcept;

    double sampleRate() const noexcept { return sampleRate_; }
    double bpm() const noexcept { return bpm_; }
    int bypassRampFrames() const noexcept { return bypassFrames_; }
    const Segment& declickAttack() const noexcept { return declickAttack_; }

    // Lookups (index already clamped by model::ampenv::clampIndex).
    Segment attack(std::uint8_t index, bool sync) const noexcept;
    std::int32_t hold(std::uint8_t index, bool sync) const noexcept;
    Segment decay(std::uint8_t index, bool sync) const noexcept;
    Segment release(std::uint8_t index, bool sync) const noexcept;

private:
    static constexpr int kIndices = model::ampenv::kInfinityIndex + 1;
    struct Table // every stage × index at one tempo (sync off: the free times)
    {
        std::array<Segment, kIndices> attack{}, release{};
        std::array<std::int32_t, kIndices> hold{};
    };
    void build(Table&, bool sync, double bpm) const noexcept;
    const Table& table(bool sync) const noexcept { return sync ? sync_ : free_; }

    double sampleRate_ = 0.0, bpm_ = 0.0;
    int bypassFrames_ = 88;
    Segment declickAttack_{};
    Table free_{}, sync_{};
};
} // namespace engine::mod
