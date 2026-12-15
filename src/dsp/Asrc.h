// Asynchronous sample-rate converter (plan §8.4): reads a planar input stream at a fractional, slowly varying step
// (source frames per output frame) — the bridge between the master clock and a secondary device's clock, and the
// fixed-ratio converter on a desktop master that cannot run at 44.1 kHz.
//
//   Standard  polyphase windowed sinc, 16 taps × 128 phases (Kaiser β 10, cutoff 0.45 of the lower rate),
//             coefficients linearly interpolated between neighbouring phases once per output frame, then one
//             16-tap dot product per channel. ≤ −94 dB THD+N up to 15 kHz at a ratio near 1 (tests/unit/dsp).
//   High      the same with 32 taps × 128 phases (the fixed 48 → 44.1 kHz master path, the HQ setting).
//   LowCpu    4-point Hermite (the LOW CPU option): cheap, −46 dB at 5 kHz.
//
// (The plan's first sketch said 64 phases and β 8; that measures −84 dB at 15 kHz, exactly on the gate. 128 phases and
// β 10 cost 8 KB of table and 0.3 dB of extra droop at 15 kHz and give 10 dB of margin.)
//
// Position: 32.32 fixed point relative to the caller's base frame. One process() call makes n output frames while the
// step slews linearly from the previous call's step to the new one (no zipper at a controller update), and returns how
// many whole input frames it advanced: the caller moves its base by that much. Input pointers point at the base frame;
// history() frames before it and framesNeeded() frames from it must be readable (the mirrored rings of audio/bridge
// give contiguous windows). No allocation, no division, no double in the per-sample loop.
#pragma once

#include <cmath>
#include <cstdint>
#include <vector>

namespace dsp
{
enum class AsrcQuality : std::uint8_t
{
    LowCpu,
    Standard,
    High,
};

// The coefficient table of one quality and cutoff. Built on the message thread; read-only afterwards (shareable).
class AsrcTable
{
public:
    // `cutoff`: passband edge as a fraction of the INPUT rate (0.45 × min(1, fsOut / fsIn) for a 0.45 · fs_out design).
    void build(AsrcQuality quality, double cutoff = 0.45);
    // The usual cutoff for a nominal step (input frames per output frame).
    static double cutoffFor(double nominalStep) noexcept
    {
        return (std::isfinite(nominalStep) && nominalStep > 1.0) ? 0.45 / nominalStep : 0.45;
    }

    AsrcQuality quality() const noexcept { return quality_; }
    int taps() const noexcept { return taps_; }
    int phaseBits() const noexcept { return phaseBits_; }
    const float* phase(int p) const noexcept { return coeffs_.data() + static_cast<std::size_t>(p) * taps_; }
    // Frames needed before / after (and including) the integer position.
    int history() const noexcept { return quality_ == AsrcQuality::LowCpu ? 1 : taps_ / 2 - 1; }
    int lookahead() const noexcept { return quality_ == AsrcQuality::LowCpu ? 3 : taps_ / 2 + 1; }

private:
    AsrcQuality quality_ = AsrcQuality::LowCpu;
    int taps_ = 4, phaseBits_ = 0;
    std::vector<float> coeffs_; // (phases + 1) × taps, phase-major; the last row = phase 0 shifted by one tap
};

class Asrc
{
public:
    static constexpr int kMaxTaps = 32;
    static constexpr int kMaxChannels = 64;

    // Message thread: binds the table (which must outlive the converter) and resets the position.
    void prepare(const AsrcTable& table, double step = 1.0) noexcept;
    // Audio thread: position back to frac (0 … 1) of the base frame, step as given.
    void reset(double step, double frac = 0.0) noexcept;

    const AsrcTable* table() const noexcept { return table_; }
    int history() const noexcept { return table_->history(); }
    double step() const noexcept { return static_cast<double>(step_) * (1.0 / 4294967296.0); }
    double frac() const noexcept { return static_cast<double>(static_cast<std::uint32_t>(pos_)) * (1.0 / 4294967296.0); }

    // Frames from the base frame (inclusive) that the next process(n, stepEnd) reads.
    int framesNeeded(int n, double stepEnd) const noexcept;
    // Whole input frames process(n, stepEnd) will advance the base by.
    int advance(int n, double stepEnd) const noexcept;

    // n output frames for each of `channels` channels; in[c] points at the base frame of channel c. Returns the
    // input frames advanced. A null out[c] skips that channel (its input is still consumed).
    int process(const float* const* in, float* const* out, int channels, int n, double stepEnd) noexcept;

private:
    static std::uint64_t toFixed(double step) noexcept;
    struct Walk
    {
        std::uint64_t last;  // position of the last output frame
        std::uint64_t next;  // position after the call
    };
    Walk walk(int n, std::uint64_t stepEnd) const noexcept;

    const AsrcTable* table_ = nullptr;
    std::uint64_t pos_ = 0;  // 32.32, relative to the base frame (the integer part is 0 between calls)
    std::uint64_t step_ = std::uint64_t {1} << 32;
};
} // namespace dsp
