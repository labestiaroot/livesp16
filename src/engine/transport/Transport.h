// The transport clock (ported from v1 engine/transport; spec SYN-001/002/005,
// SEQ-003/006/044, plan §5.2 step 3). Audio thread only; no allocation, no locks.
//
// Drift-free, sample-accurate PPQ (SEQ-003): the position is anchor + framesSinceAnchor × ppqPerFrame, where the
// anchor is re-based only when the rate changes — tempo, nudge — or the position jumps. A re-base keeps the anchor as
// hi + lo: hi = the PPQ the last block reported as its end, lo = the rounding remainder (two-sum), so consecutive
// blocks satisfy p0' = p1 exactly and no error accumulates over hours, even with a tempo change every block. Doubles
// are used per block, never per sample.
//
// Commands (engine::TransportCmd; applied by the bridge drain, i.e. at the next block start):
//   Play(bars)  Stopped/Paused → from PPQ 0; bars 1–2 (clamped) first run a pre-count from −4·bars to 0 (PreCount:
//               ctx.playing false, BlockBuffers::timing.preCount true, the metronome clicks); playing / pre-count:
//               no-op
//   Continue    Stopped/Paused → Playing from the current position (a pause or a Locate); otherwise no-op
//   Stop(0)     pause: Playing → Paused, the position is kept; PreCount → Stopped at 0; otherwise no-op   (= Pause)
//   Stop(1)     Playing/Paused/PreCount → Stopped, back to step 1, looping voices fade; when already Stopped it is the
//               spec's second STOP and acts as Stop(2) (SYN-001; the FX-036 rule)
//   Stop(2)     hard stop: Stopped at 0 and hardStop for one block (voices fade, FX tails are cut)       (= HardStop)
//   SetTempo    40.0–300.0 BPM on the 0.1 grid (project.tempo); takes effect at the block start, the position is kept
//   Locate(ppq) jumps to ppq ≥ 0 in any state but PreCount (ignored there)
//   startAt     (not a command: the MIDI stage under external sync, plan §9.3) Playing from `ppq` on frame `frame` of
//               the next block at the followed tempo — a MIDI Start (0) / Continue (the master's position) on the
//               frame of the clock tick that follows it. Started while playing it is a restart: the block is a start
//               edge (ctx.startedThisBlock) and restartedThisBlock() (MIDI clock out sends Stop, then Start)
//
// Per block (advance): ctx.ppqStart/ppqEnd = [p0, p1) of this block (equal while stopped or paused), ctx.bpm = the
// effective tempo (nudge applied), ctx.playing, ctx.startedThisBlock / stoppedThisBlock (Playing entered / left),
// ctx.hardStopThisBlock (= hardStopThisBlock()).
// The block in which a pre-count reaches 0 is a Playing block with ppqStart < 0 < ppqEnd: playback starts on frame
// startFrame() = frameOf(0, p0, ppqPerFrame) (176,400 frames after a 2-bar pre-count at 120 BPM, 44.1 kHz).
#pragma once

#include "engine/BlockContext.h"

#include <cstdint>

namespace engine::transport
{
enum class StopAction : std::uint8_t
{
    None,
    Loops,
    All
};

enum class State : std::uint8_t
{
    Stopped,
    Playing,
    Paused,
    PreCount
};

// External tempo/phase correction (SYN-012): called once per block before the position advances; it may change
// the effective BPM (`bpm`, in and out) and request a phase jump in quarters (`phase`, 0 = none). Null = internal clock.
using CorrectionFn = void (*)(void* user, double ppq, double& bpm, double& phase) noexcept;

class Transport
{
public:
    static constexpr int kMaxPreCountBars = 2;

    void prepare(double sampleRate) noexcept;              // Stopped at 0; tempo, nudge and the hook are kept
    void command(const TransportCmd&, bool bumpSeq = true) noexcept; // from the bridge drain
    void setTempo(double bpm) noexcept;                    // = SetTempo (ParamChange transport.tempo)
    void setNudge(int direction, float amount) noexcept;   // SYN-005: tempo × (1 + direction · amount) while ≠ 0
    void setCorrection(CorrectionFn fn, void* user) noexcept
    {
        correction_ = fn;
        correctionUser_ = user;
        rebase();
        syncBpm_ = 0.0;
        updateRate();
    }
    void startAt(double ppq, double frame, double bpm) noexcept; // above; bpm ≤ 0 keeps the rate
    void advance(BlockContext&) noexcept;                  // fills ctx (ppqStart, ppqEnd, bpm, playing, edges)

    State state() const noexcept { return state_; }
    double ppq() const noexcept { return position(0); }     // the next block's p0
    double bpm() const noexcept { return bpm_; }            // the stored tempo (the display)
    double effectiveBpm() const noexcept
    {
        if (syncBpm_ > 0.0)
            return syncBpm_;
        return bpm_ * (1.0 + nudgeDir_ * static_cast<double>(nudgeAmount_));
    }
    double ppqPerFrame() const noexcept { return ppf_; }    // effective, quarters per frame
     std::uint32_t transportSeq() const noexcept { return transportSeq_; } // monotonic counter, bumped on bridge commands
     void bumpTransportSeq() noexcept { ++transportSeq_; }
    double sampleRate() const noexcept { return sampleRate_; }
    int nudge() const noexcept { return nudgeDir_; }
    float nudgeAmount() const noexcept { return nudgeAmount_; }

    // Edges of the last advance() (one block each).
    StopAction stopAction() const noexcept { return stopEdge_; }
    bool hardStopThisBlock() const noexcept { return stopEdge_ == StopAction::All; }
    bool locatedThisBlock() const noexcept { return locatedEdge_; } // the position jumped (Locate, Stop to 0, Play)
    bool preCountThisBlock() const noexcept { return preCountBlock_; } // the block was (entirely) pre-count
    int startFrame() const noexcept { return startFrame_; }          // frame of the start edge (0 unless pre-count)
    double startPpq() const noexcept { return startPpq_; }           // the position on startFrame() (0, or startAt's)
    bool restartedThisBlock() const noexcept { return restartedEdge_; } // started again while it was playing

private:
    double position(std::int64_t extraFrames) const noexcept; // anchor + frames · ppqPerFrame (Transport.cpp)
    void rebase() noexcept;                   // fold the frames into the anchor (before a rate change)
    void locate(double ppq) noexcept;         // anchor = ppq exactly
    void updateRate() noexcept;               // ppf_ from bpm_, nudge, sample rate (after rebase)
    void stopAtZero() noexcept;

    double sampleRate_ = base::kEngineRate;
    double bpm_ = 120.0;
    double syncBpm_ = 0.0; // the correction hook's tempo, 0 = the stored tempo
    int nudgeDir_ = 0;
    float nudgeAmount_ = 0.03f;
    double ppf_ = 120.0 / (60.0 * base::kEngineRate);
    double anchorHi_ = 0.0, anchorLo_ = 0.0;   // anchor PPQ as an unevaluated sum hi + lo
    std::int64_t frames_ = 0;                  // frames advanced since the anchor
    State state_ = State::Stopped;
    bool wasPlaying_ = false;                  // state_ was Playing at the end of the previous block
    StopAction stopPending_ = StopAction::None, stopEdge_ = StopAction::None;
    bool locatedPending_ = false, locatedEdge_ = false, preCountBlock_ = false;
    int startFrame_ = 0;
    double startTarget_ = 0.0, startPpq_ = 0.0; // where a PreCount / startAt begins playing; the last start's position
    bool restartPending_ = false, restartedEdge_ = false, armed_ = false;
    CorrectionFn correction_ = nullptr;
    void* correctionUser_ = nullptr;
     std::uint32_t transportSeq_ = 0;
};
} // namespace engine::transport
