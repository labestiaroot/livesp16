// Live sampling while the sequencer plays (SMP-020…027; ported from v1 engine/sampling/LiveSampler). Audio thread
// only, O(1) per block, no allocation.
//
//   arm(scene, track)          Armed: the take starts at the next PATTERN QUANTIZE boundary (boundaryFrame(), the
//                              switcher's unit: OFF = this block, STEP / BEAT / BAR, PATTERN = the pass end; a queued
//                              switch landing in the block is one too).
//   schedule(…)                before the PerfStage and the router: Armed + a boundary → Recording with the ring window
//                              start = head + frame + latency (SMP-027: LINE IN arrives `latency` frames after the
//                              transport frame it belongs to; 0 for RESAMPLE), end = start + length exactly (length =
//                              beats × 60 / BPM × fs, rounded once). RETRO (v2: the ring-buffer mode of v1 kept as an
//                              option) takes the window that ENDS at the boundary instead: the take is complete at once.
//                              LoopPending + a boundary → one On of the track at that frame with the locks START = LOOP
//                              START = margin + nudge, LENGTH = the take, LOOP on, PITCH 0, STRETCH off, REVERSE off
//                              (the take buffer starts one beat — `margin` — before the window) → Looping.
//   afterWrite(head)           after the ring write: Recording and head ≥ end → Done (the window is complete; the
//                              services build the take buffer on a worker).
//   takeReady(track, seq)      the take buffer of take `seq` is installed in the track's sample slot (posted before
//                              this call, FIFO order) → LoopPending when LOOP AFTER REC is on (SMP-023). A buffer that
//                              is late simply waits for the next boundary — never mid-step.
//   setNudge(frames)           SMP-024: ±1 frame … ±1 beat (clamped to the margin), moves the window only (no copy);
//                              while Looping the loop restarts with the new window at the next boundary.
//
// REC LENGTH (A p.14–15, v2): 1/4, 1/2, 1, 2, 4, 8, 16 beats, or MANUAL — the take runs until disarm(), at most
// kMaxLiveSeconds (64 s; RETRO has no MANUAL: it takes 16 beats).
#pragma once

#include "base/rt/CaptureHub.h"
#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/notes/NoteEvent.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "model/Enums.h"

#include <array>
#include <cstdint>

namespace engine::notes
{
class NoteRouter;
}

namespace engine::taps
{
using base::capture::CaptureStatus;
using base::capture::LiveState;

// The frame (0 … kBlockFrames − 1) of the first PATTERN QUANTIZE boundary in this block, −1 when none (stopped,
// pre-count). OFF = frame 0 (now); a queued pattern switch landing in the block is the boundary.
int boundaryFrame(const BlockContext& ctx, const BlockBuffers::Timing& timing, seq::SwitchUnit unit,
                  int patternSteps) noexcept;
// REC QUANTIZE (SAMPLING/EDIT): the frame of the first multiple of `beats` quarter notes from the pass start in this
// block, capped at the pass end, −1 when none. A queued pattern switch landing here is one too. beatsLeft = quarter
// notes from this block's start to that boundary (0 … beats), −1 when stopped or in the pre-count.
int gridFrame(const BlockContext& ctx, const BlockBuffers::Timing& timing, double beats, int patternSteps,
              double& beatsLeft) noexcept;

// REC LENGTH of live sampling in beats (quarter notes); index kLiveManual = MANUAL.
inline constexpr std::array<double, 7> kLiveBeats {0.25, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0}; // lint-ok: beat values
inline constexpr int kLiveManual = static_cast<int>(kLiveBeats.size());
inline constexpr int kDefaultLiveLength = 4; // 4 beats = 1 bar
inline constexpr double kMaxLiveSeconds = 64.0;
inline constexpr int kMinLoopCrossfadeFrames = 64;
inline constexpr int kMaxLoopCrossfadeFrames = 256;
inline constexpr double kLoopCrossfadeSeconds = 0.003; // 3.0 ms (~132 frames at 44.1 kHz)
// Frames of `beats` quarter notes at `bpm` (rounded to the nearest frame).
std::int64_t beatsToFrames(double beats, double bpm, double sampleRate) noexcept;
// Deterministic, zero-alloc loop seam crossfade length in frames: clamp(round(sampleRate * 0.003), 64, 256).
int computeLoopCrossfadeFrames(double sampleRate) noexcept;
// Zero-alloc layer sum with smooth cosine boundary crossfade across [0..fade) & [frames-fade..frames) + soft-clip.
void blendOverdubLayer(const float* base, const float* overdub, float* dst, std::int64_t frames,
                       int fadeFrames) noexcept;

struct LiveTake
{
    std::int64_t start = -1, length = 0; // ring window [start, start + length)
    std::int32_t nudge = 0;
    bool loopAfterRec = false;
    std::uint8_t rack = 0;
    std::uint8_t track = 0;
};

class LiveSampler
{
public:
    void prepare(double sampleRate) noexcept;
    void reset() noexcept; // Idle (a new hub)

    // ---- audio thread (the bridge's typed setters) ----
    void setMode(bool on) noexcept; // SMP-020; off disarms an armed track (a running take completes)
    bool mode() const noexcept { return mode_; }
    void setLengthIndex(int index) noexcept; // 0 … kLiveManual
    int lengthIndex() const noexcept { return lengthIndex_; }
    void setLoopAfterRec(bool on) noexcept { loopAfterRec_ = on; }
    void setRetro(bool on) noexcept;
    bool retro() const noexcept { return retro_; }
    void arm(int scene, int track) noexcept;
    void overdub(bool on, int scene, int track) noexcept;
    bool overdubArmed() const noexcept { return overdubArmed_; }
    bool capturing() const noexcept { return state_ == LiveState::Recording || state_ == LiveState::Overdub; }
    void disarm() noexcept;       // Armed → Idle; Recording → stops at once (a shorter take; MANUAL's end)
    void stopPlayback() noexcept; // restart a playing take on the next boundary
    void setNudge(std::int32_t frames) noexcept;
    void takeReady(int track, std::uint32_t seq) noexcept;
    void unload(int track) noexcept; // the take's track was unloaded / replaced: no more loop triggers

    // ---- before the PerfStage and the router ----
    // frame = boundaryFrame() of this block (−1 none); head = ring head at the block start; latency = frames the source
    // lags the transport (SMP-027). router null = no loop trigger (tests).
    void schedule(const BlockContext& ctx, int frame, std::int64_t head, int latency, notes::NoteRouter* router,
                  CaptureStatus* status) noexcept;
    // ---- after the ring write ----
    void afterWrite(std::int64_t head, CaptureStatus* status) noexcept;

    LiveState state() const noexcept { return state_; }
    const LiveTake& take() const noexcept { return take_; }
    std::uint32_t seq() const noexcept { return seq_; }
    std::int32_t margin() const noexcept { return margin_; }
    std::int64_t lastLoopFrame() const noexcept { return loopFrame_; }
    int scene() const noexcept { return scene_; }

private:
    void publish(CaptureStatus* s) const noexcept;

    double sampleRate_ = 44100.0;
    bool mode_ = false, loopAfterRec_ = false, retro_ = false;
    int lengthIndex_ = kDefaultLiveLength;
    LiveState state_ = LiveState::Idle;
    LiveTake take_ {};
    int scene_ = 0;
    std::int32_t margin_ = 0;       // one beat at the take's tempo
    std::int32_t pendingNudge_ = 0; // the last setNudge (applies to the next or running take)
    double bpm_ = 120.0;
    float bars_ = 1.0f;
    std::uint32_t seq_ = 0;
    std::int64_t loopFrame_ = -1;
    std::int64_t maxFrames_ = 0;
    bool manual_ = false;
    bool overdubArmed_ = false;
    bool lastTakeWasOverdub_ = false;
    bool hasActiveTake_ = false;
    LiveState preOverdubState_ = LiveState::Idle;
    bool statusDirty_ = true;
    // The loop note's locks (valid while the router uses them: this block).
    notes::LockSet locks_ {};
    std::array<float, model::kLockSlotCount> lockValues_ {};
    std::array<std::uint8_t, model::kLockSlotCount> lockChange_ {};
};
} // namespace engine::taps
