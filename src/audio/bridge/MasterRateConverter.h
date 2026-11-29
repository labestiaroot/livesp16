// The fixed-ratio master converter (plan §8.6, §13.2): a desktop master that cannot run at 44.1 kHz (a 48 kHz-only
// hw: PCM, a JACK server at 48/88.2/96 kHz) still runs the 44.1 kHz engine. It sits between the device and the
// engine's callback as a hal::AudioCallback decorator:
//
//   device inputs  (device rate) → input FIFO → Asrc (step fs_dev / 44.1k)  → engine inputs  ┐
//                                                                                          engine (k frames)
//   device outputs (device rate) ← Asrc (step 44.1k / fs_dev) ← output FIFO ← engine outputs ┘
//
// Same clock on both sides, so the steps are constants (no controller): 147/160 for 48 kHz, exactly 1/2 for 88.2.
// Each device period the output converter says how many engine frames it needs; the engine runs for exactly that many
// (a varying k: the engine's block adapter absorbs it), and the input converter makes the same k frames out of the
// device's inputs, which are primed by a few frames so it never runs dry. Long device periods are cut into chunks.
//
// Quality High (32 taps × 128 phases, ≤ −94 dB THD+N) by default; LowCpu / Standard as the QUALITY setting asks.
//
// Threads: prepare() on the message thread (allocates; called by the device before it starts), process() on the
// device's period thread (real-time: no allocation, no locks). The inner callback sees the engine format.
#pragma once

#include "base/Limits.h"
#include "dsp/Asrc.h"
#include "hal/Audio.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace audio
{
class MasterRateConverter final : public hal::AudioCallback
{
public:
    struct Options
    {
        double engineRate = base::kEngineRate;
        dsp::AsrcQuality quality = dsp::AsrcQuality::High;
        int maxChunkFrames = 1024; // device frames converted per step; longer periods are cut
    };

    static constexpr int kMaxChannels = 64;

    // True when a device at `deviceRate` needs the converter in front of an engine at `engineRate`.
    static bool needed(double deviceRate, double engineRate = base::kEngineRate) noexcept
    {
        return deviceRate > 0.0 && (deviceRate - engineRate > 0.5 || engineRate - deviceRate > 0.5);
    }

    // `inner` (the engine's callback) must outlive the converter.
    explicit MasterRateConverter(hal::AudioCallback& inner) : MasterRateConverter(inner, Options {}) {}
    MasterRateConverter(hal::AudioCallback& inner, Options options);

    // The format the inner callback was prepared with: engine rate, the longest engine period a chunk can ask for,
    // the device's channel counts.
    const hal::AudioFormat& engineFormat() const noexcept { return engine_; }
    double outputStep() const noexcept { return stepOut_; } // engine frames per device frame
    double inputStep() const noexcept { return stepIn_; }   // device frames per engine frame
    // Delay the converters add, in device frames (filter centre + FIFO priming), for the latency readout.
    int addedOutputLatency() const noexcept { return latencyOut_; }
    int addedInputLatency() const noexcept { return latencyIn_; }
    // Input FIFO ran dry (zeros were used) or overflowed (frames dropped); both stay 0 in a healthy stream.
    std::uint64_t inputUnderruns() const noexcept { return underruns_.load(std::memory_order_relaxed); }
    std::uint64_t inputOverruns() const noexcept { return overruns_.load(std::memory_order_relaxed); }
    std::uint64_t engineFrames() const noexcept { return engineFrames_.load(std::memory_order_relaxed); }

    // hal::AudioCallback
    void prepare(const hal::AudioFormat& device) override;
    void process(const hal::AudioIO& io) noexcept override;
    void stopped() noexcept override { inner_.stopped(); }

private:
    void chunk(const hal::AudioIO& io, int offset, int n) noexcept;

    hal::AudioCallback& inner_;
    Options options_;
    hal::AudioFormat device_ {}, engine_ {};
    double stepOut_ = 1.0, stepIn_ = 1.0;
    dsp::AsrcTable tableOut_, tableIn_;
    dsp::Asrc asrcOut_, asrcIn_;
    int outCh_ = 0, inCh_ = 0;
    int histOut_ = 0, histIn_ = 0, primeIn_ = 0;
    int capOut_ = 0, capIn_ = 0, maxEngine_ = 0;
    int fillOut_ = 0, fillIn_ = 0; // frames held, history included
    int latencyOut_ = 0, latencyIn_ = 0;
    std::vector<float> fifoOut_, fifoIn_, engineIn_; // channel-major, capOut_ / capIn_ / maxEngine_ frames each
    std::array<float*, kMaxChannels> outReadPtr_ {}, outWritePtr_ {}, devOutPtr_ {}, inEnginePtr_ {};
    std::array<const float*, kMaxChannels> inReadPtr_ {}, inEngineConst_ {};
    std::uint64_t innerPeriods_ = 0;
    std::atomic<std::uint64_t> underruns_ {0}, overruns_ {0}, engineFrames_ {0};
};
} // namespace audio
