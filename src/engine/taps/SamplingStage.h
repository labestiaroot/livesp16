// Sampling and live sampling in the engine block (SMP-001…010, SMP-020…027; ported from v1
// engine/sampling/SamplingStage, plan §5.1 step 13 "sampling taps, recorder ring"). One member of the engine; three
// calls per block:
//
//   input(b)        after the input drain: InputStage (soft limiter, clip, meter); BlockBuffers::inputL/R become the
//                   monitored input (the SOURCE's channels, LINE IN while it resamples) for the input monitor, the
//                   meters and the BPM detection
//   schedule(…)     before the PerfStage and the router: live sampling boundaries (start, the loop-after-rec On) and
//                   the REC QUANTIZE boundary of a waiting take
//   capture(…)      step 13: the SOURCE block — a model/InputCodes.h input (post-limiter) or RESAMPLE (the master after
//                   its fader, OutputRouter's tap) — into the capture ring; the REC THRESHOLD / LENGTH state machine;
//                   the status for the services
//
// The capture ring lives in the base::capture::CaptureHub the services install (install()). Without a hub nothing is
// captured: a REC waits in standby (the services post the hub and the REC together, so both can arrive in the same
// drain); a replaced hub cancels the running take. The ring is written every block from its installation on (live
// sampling and PRE-ROLL need the past), whatever the state.
//
// Sampling state machine (SMP-002/005):
//   rec(true)    Idle / Done → Standby (takeSeq + 1; SOURCE, THRESHOLD, LENGTH, QUANTIZE are fixed from here)
//   Standby      QUANTIZE n beats → Recording at the next multiple of n beats of the pattern pass (gridFrame, capped
//                      at the pass end), latency compensated; stopped → waits for PLAY
//                OFF   → Recording at frame 0 of this block's capture
//                dB    → Recording at the first frame whose |x| exceeds the threshold, minus PRE-ROLL
//                PLAY  → Recording at the sequencer start edge, latency compensated
//   Recording    REC LENGTH n bars (1–8): end = start + n × 4 × 60 / BPM × fs exactly (BPM at the start) → Done
//                REC LENGTH OFF: rec(false) ends it, at the latest kOffSeconds (32 s) after the start (A p.83)
//                any take ends at kMaxTakeSeconds (64 s)
//   rec(false)   Standby → Cancelled; Recording → Done (end = now)
//   drop(s, t)   (ours) Standby or Recording of that take → Cancelled: the take is thrown away
// Latency (SMP-027): an input lags the transport by the engine's input block (kBlockFrames) + the device's input
// latency (setInputLatency); synced starts (PLAY, QUANTIZE, live boundaries) add it, RESAMPLE has none.
//
// Threads: audio thread only. No allocation, no lock, no I/O. Budget ≤ 2.5 k A9 cycles per block.
#pragma once

#include "base/rt/CaptureHub.h"
#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/taps/InputStage.h"
#include "engine/taps/LiveSampler.h"
#include "engine/taps/Threshold.h"
#include "model/InputCodes.h"

#include <array>
#include <cstdint>

namespace engine::seq
{
class ScenePatternSwitcher;
}

namespace engine::taps
{
using base::capture::CaptureHub;
using base::capture::RecState;

// SOURCE: a model/InputCodes.h code; kCodeSpecial = RESAMPLE.
using Source = std::uint8_t;
inline constexpr Source kSourceLineIn = model::input::kCodeLine;
inline constexpr Source kSourceResample = model::input::kCodeSpecial;
constexpr bool isResample(Source s) noexcept { return s == kSourceResample; }
constexpr bool isMonoSource(Source s) noexcept { return ! isResample(s) && model::input::decode(s).mono; }
// REC QUANTIZE: the wait of each index in beats (quarter notes); 0 = OFF.
inline constexpr std::array<int, 6> kQuantizeBeats {0, 1, 2, 4, 8, 16}; // lint-ok: beat values
inline constexpr int kMaxRecBars = 8;          // REC LENGTH 1–8 bars (A p.83)
inline constexpr double kOffSeconds = 32.0;    // REC LENGTH OFF
inline constexpr double kMaxTakeSeconds = 64.0;
inline constexpr int kMaxPreRollMs = 100;
inline constexpr int kMaxInputLatency = 8192;

class SamplingStage
{
public:
    void prepare(double sampleRate) noexcept;

    // ---- audio thread: settings (the bridge's typed setters) ----
    void setSource(int code) noexcept;   // locked while a take records (SMP-001)
    void setThreshold(int index) noexcept { threshold_ = clampi(index, kThresholdOff, kThresholdPlay); }
    void setLengthBars(int bars) noexcept { lengthBars_ = clampi(bars, 0, kMaxRecBars); }
    void setPreRollMs(int ms) noexcept { preRollMs_ = clampi(ms, 0, kMaxPreRollMs); }
    void setQuantize(int index) noexcept { quantize_ = clampi(index, 0, static_cast<int>(kQuantizeBeats.size()) - 1); }
    void setInputLatency(int frames) noexcept { inputLatency_ = clampi(frames, 0, kMaxInputLatency); }
    void setScreenOpen(bool open) noexcept { screenOpen_ = open; } // SMP-008 (the MIDI stage reads it)
    void setLimiter(bool on) noexcept { input_.setLimiter(on); }
    void rec(bool on, int scene, int track) noexcept;
    void drop(int scene, int track) noexcept;
    // The hub the services installed (null = none); a new hub resets the state machines. Block start.
    void install(CaptureHub* hub) noexcept;

    // ---- audio thread: per block ----
    void input(BlockBuffers& b) noexcept;
    void schedule(const BlockContext& ctx, const BlockBuffers::Timing& timing, const seq::ScenePatternSwitcher& switcher,
                  notes::NoteRouter* router) noexcept;
    // startFrame = the transport's start-edge frame (PLAY threshold); tapL/R = the resample tap (null = silent).
    void capture(const BlockContext& ctx, const BlockBuffers& b, const float* tapL, const float* tapR,
                 int startFrame) noexcept;

    // ---- inspection (tests, diagnostics) ----
    RecState state() const noexcept { return state_; }
    std::int64_t takeStart() const noexcept { return start_; }
    std::int64_t takeEnd() const noexcept { return end_; }
    std::uint32_t takeSeq() const noexcept { return seq_; }
    Source source() const noexcept { return source_; }
    int latency() const noexcept { return latencyFor(source_); }
    bool screenOpen() const noexcept { return screenOpen_; }
    const InputStage& inputStage() const noexcept { return input_; }
    LiveSampler& live() noexcept { return live_; }
    const LiveSampler& live() const noexcept { return live_; }
    CaptureHub* hub() const noexcept { return hub_; }

private:
    static constexpr int clampi(int v, int lo, int hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }
    int latencyFor(Source s) const noexcept { return isResample(s) ? 0 : kBlockFrames + inputLatency_; }
    bool busy() const noexcept { return state_ == RecState::Standby || state_ == RecState::Recording; }
    void publishTake() noexcept;

    InputStage input_;
    LiveSampler live_;
    CaptureHub* hub_ = nullptr; // the swapped object the audio thread writes into (ring + status), by design
    double sampleRate_ = base::kEngineRate;

    Source source_ = kSourceLineIn;
    int threshold_ = kThresholdOff;
    int lengthBars_ = 0; // 0 OFF
    int preRollMs_ = 0;
    int quantize_ = 0;
    int inputLatency_ = 0;
    int monitorL_ = model::input::kInLineL, monitorR_ = model::input::kInLineR;
    bool screenOpen_ = false;
    Source ringSource_ = kSourceLineIn; // fixed while a take (sampling or live) records

    // The take (fixed at REC).
    RecState state_ = RecState::Idle;
    Source takeSource_ = kSourceLineIn;
    int takeThreshold_ = 0, takeBars_ = 0, takeScene_ = 0, takeTrack_ = 0;
    int takeBeats_ = 0;  // REC QUANTIZE in beats (0 = OFF)
    int gridFrame_ = -1; // schedule(): this block's REC QUANTIZE boundary frame (−1 = none)
    std::int64_t start_ = -1, end_ = -1, cap_ = -1; // cap_: the OFF / maximum end
    std::uint32_t seq_ = 0;
    bool stopRequested_ = false;
    bool statusDirty_ = false;

    alignas(16) std::array<float, kBlockFrames> zeros_ {};
};
} // namespace engine::taps
