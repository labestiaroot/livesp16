// Scenes, patterns and queued switching on the audio thread (ported from v1 engine/scene; SCN-001…027, plan §5.1
// step 5).
//
// Resident scenes (SCN-001/002/010): every engine stage keeps per-scene parameter blocks and every scene's samples are
// resident, so a switch is an index change — nothing is copied. Step 5 of the block (after the transport, before the
// sequencer) runs process():
//
//   request(s, p) / cancel()   ← the domain's queue message (applyQueue: value = s × kPatterns + p; see kQueue*)
//   process(ctx, timing, …)    → BlockBuffers::timing {scene, pattern, patternStartPpq, boundary, sceneChanged}
//                              → Mixer::setScene / setPatternMuteSolo at the boundary frame (SCN-012)
//                              → Transport SetTempo with the new scene's BPM (SCN-004, policy APPLY)
//                              → EngineEvent SwitchDone (value = s × kPatterns + p) for the message thread
//   state() / stepAt()         → the playhead feed {scene, pattern, step, pendingScene, pendingPattern} (SCN-022)
//
// Boundary contract (read by the sequencer for its split):
//   - A pattern "pass" is [patternStartPpq, patternStartPpq + length × 0.25). timing.patternStartPpq is the start of
//   the
//     pass that contains the block start p0 (wraps without a switch are not boundaries: step s of the pass sits at
//     patternStartPpq + s × 0.25, the sequencer wraps at `length`).
//   - Next boundary B ≥ p0 (all relative to the current pass, never absolute PPQ), by PATTERN QUANTIZE
//     (model::QuantizeUnit): OFF = p0 (the next block start), STEP = next multiple of 0.25, BEAT = of 1.0, BAR = of
//     4.0, each at most the pass end, PATTERN = the pass end (= patternStartPpq when p0 is exactly the start of a
//     pass). A queued switch lands in this block when p0 ≤ B < p1 (half-open, like the
//     sequencer's events); timing.boundary = {true, frameAt(B), B}.
//   - With a boundary, timing.scene / pattern / patternStartPpq already describe the NEW pattern (valid from
//     boundary.frame on); frames [0, boundary.frame) keep the previous block's values (the sequencer's own memory, or
//     previous()). RESTART (default, SCN-025): the new pass starts at B (its step 1 on boundary.frame). CONTINUE: the
//     step position is kept modulo the new length (patternStartPpq = B − (position mod new length)).
//   - Frame of a PPQ t in the block: frameAt(t, p0, ppqPerFrame) = ⌊(t − p0) / ppqPerFrame + 1e-6⌋ (the epsilon only
//     absorbs double rounding of an exact frame; the sequencer should use the same helper).
//   - Stopped or in the pre-count (nothing plays a pattern): a switch is immediate (SCN-024), at the next block start,
//     with boundary.has = false. Play from the top (start edge with p0 ≤ 0, incl. the pre-count's negative PPQ)
//     anchors the pass at PPQ 0; Continue keeps the pass phase; a locate backwards steps back whole passes.
//
// Our assumptions: the scene BPM is sent as SetTempo when the switch happens, so it governs from
// the next block start (≤ 64 frames, 1.45 ms after the boundary); a scene without a BPM keeps the running tempo; with
// setSwitchable(false) new requests are ignored and a queued switch waits until switching is allowed again.
//
// Real-time: everything here is noexcept, allocation-free, O(1) per block (a few compares and one boundary
// computation).
#pragma once

#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/EngineEvent.h"
#include "model/Enums.h"
#include "model/MusicTime.h"

#include <array>
#include <cmath>
#include <cstdint>

namespace engine::seq
{
using SwitchUnit = model::QuantizeUnit; // PATTERN QUANTIZE (project.patternQuantize), default Pattern (SCN-020)
struct SwitchState
{
    std::uint8_t scene, pattern;
    std::int8_t pendingScene, pendingPattern;
    double patternStartPpq;
};

constexpr int kPatterns = base::kPatterns, kMaxSteps = base::kStepsPerPattern;
constexpr int kDefaultLength = 16; // lint-ok: the model's default pattern length (model::Pattern::length)
constexpr double kQuartersPerStep = model::musictime::kQuartersPerStep; // 4/4 only (SEQ-002)
constexpr double kQuartersPerBeat = 1.0, kQuartersPerBar = model::musictime::kQuartersPerBar;

// Queue values (applyQueue). A request s × kPatterns + p may add kQueueApplyBpm: "apply the new scene's BPM at this
// switch" whatever the policy (the ASK popup answered yes, SCN-005).
constexpr int kQueueCancel = -1, kQueueBlock = -2, kQueueUnblock = -3, kQueueApplyBpm = 256;
static_assert(kScenes * kPatterns <= kQueueApplyBpm);

// The grid of a PATTERN QUANTIZE unit in quarters (`lenQ` = the pass length). OFF switches at the next block start; its
// grid here is a step (the pass-start tolerance of the boundary arithmetic only).
constexpr double unitQuarters(SwitchUnit u, double lenQ) noexcept
{
    switch (u)
    {
    case SwitchUnit::Off:
    case SwitchUnit::Step:
        return kQuartersPerStep;
    case SwitchUnit::Beat:
        return kQuartersPerBeat;
    case SwitchUnit::Bar:
        return kQuartersPerBar;
    case SwitchUnit::Pattern:
        break;
    }
    return lenQ;
}

// Frame of PPQ `t` inside a block that starts at `p0` (see the boundary contract above), clamped to the block.
constexpr int frameAt(double t, double p0, double ppqPerFrame) noexcept
{
    if (! (ppqPerFrame > 0.0) || ! std::isfinite(ppqPerFrame))
        return 0;
    const double f = (t - p0) / ppqPerFrame + 1e-6;
    if (! std::isfinite(f))
        return f < 0.0 ? 0 : kBlockFrames - 1;
    if (f < 0.0)
        return 0;
    if (f > static_cast<double>(kBlockFrames))
        return kBlockFrames - 1;
    const int i = static_cast<int>(f);
    return i > kBlockFrames - 1 ? kBlockFrames - 1 : i;
}

// What one block's process() changed (for the side effects and for tests).
struct SwitchResult
{
    bool switched = false;     // a switch happened this block (at `frame`)
    bool sceneChanged = false; // … and it changed the scene
    bool masksChanged = false; // the pattern mute/solo masks to send to the mixer (at `frame`)
    int frame = 0;
    float tempo = 0.0f;                  // > 0: SetTempo to send (scene BPM, SCN-004)
    std::uint16_t switchedRacksMask = 0; // bit r = rack/scene r switched this block
    bool muteLatchCommitted = false;
    std::uint16_t committedRackMuteMask = 0;
    std::array<std::uint16_t, base::kRacks> committedTrackMuteMask{};
};

class ScenePatternSwitcher
{
public:
    using Result = SwitchResult;
    ScenePatternSwitcher() noexcept { reset(); }
    void reset() noexcept; // scene 1 pattern 1, nothing pending, defaults (kDefaultLength, no masks, PATTERN, RESTART,
                           // APPLY)

    // ---- from the FIFO drain (audio thread, step 1) ----
    void request(int scene, int pattern) noexcept { request(scene, pattern, false); }
    void request(int scene, int pattern, bool applyBpm) noexcept; // the current pattern again = cancel (SCN-021)
    // The chain's / the arranger's request: it lands on the current pass end whatever PATTERN QUANTIZE is (OFF would
    // land on the next block start, before the pass end the requester found in this block).
    void requestAtPassEnd(int scene, int pattern) noexcept;
    void cancel() noexcept; // SCN-021
    void installScenePatterns(int scene, std::uint8_t scenePattern,
                              const std::array<std::uint8_t, kTracks>& trackPatterns) noexcept;
    void requestForScope(model::PatternScope scope, int scene, int track, int pattern) noexcept;
    void cancelScoped(model::PatternScope scope, int scene, int track) noexcept;
    void setPlayingRacksMask(std::uint16_t mask) noexcept { playingRacksMask_ = mask; }
    void applyQueue(float value) noexcept; // a scene.queue value (kQueue*)
    void setSwitchable(bool) noexcept;     // SCN-023: false while SAMPLING/EDIT is open
    void setUnit(SwitchUnit) noexcept;
    void setContinue(bool) noexcept;                                   // SCN-025: false = RESTART (default)
    void setSceneBpm(int scene, float bpmOrZero) noexcept;             // SCN-004: 0 = the scene has no BPM
    void setFollowSceneBpm(bool) noexcept;                             // policy APPLY (ASK / IGNORE: false)
    void setPatternLength(int scene, int pattern, int steps) noexcept; // 1–64 (the UI enforces 4–64)
    void setPatternMuteSolo(int scene, int pattern, std::uint16_t mute, std::uint16_t solo) noexcept; // SCN-011/012
    void setArmedMutes(std::uint16_t rackMask, const std::array<std::uint16_t, base::kRacks>& trackMask) noexcept;

    // ---- step 5 ----
    // Advances the switch state over the block [ctx.ppqStart, ctx.ppqEnd) and fills `timing` (scene, pattern,
    // patternStartPpq, boundary, sceneChanged; preCount is read — the transport fills it in step 3).
    SwitchResult advance(const BlockContext& ctx, BlockBuffers::Timing& timing) noexcept;

    // advance() plus its side effects: the mixer's scene and pattern masks at the switch frame, SetTempo, SwitchDone.
    // Transport: command(const TransportCmd&); Mixer: setScene(int, int), setPatternMuteSolo(u16, u16, int);
    // Events: pushEvent(const EngineEvent&) (an EventSink). Templates so tests can pass fakes.
    template <class Transport, class Mixer, class Events>
    SwitchResult process(const BlockContext& ctx, BlockBuffers::Timing& timing, Transport& transport, Mixer& mixer,
                         Events& events) noexcept
    {
        const SwitchResult r = advance(ctx, timing);
        if (r.sceneChanged)
            mixer.setScene(state_.scene, r.frame);
        if (r.masksChanged)
            mixer.setPatternMuteSolo(mute_[state_.scene][state_.pattern], solo_[state_.scene][state_.pattern], r.frame);
        if (r.tempo > 0.0f)
            transport.command(TransportCmd{TransportCmd::SetTempo, static_cast<double>(r.tempo)});
        if (r.switched)
        {
            EngineEvent e{};
            e.kind = EngineEvent::Kind::SwitchDone;
            e.step = static_cast<std::uint8_t>(r.frame);
            e.value = static_cast<std::int16_t>(state_.scene * kPatterns + state_.pattern);
            events.pushEvent(e);
        }
        return r;
    }

    // ---- reads (audio thread; the playhead feed is published by step 14) ----
    const SwitchState& state() const noexcept { return state_; }
    const SwitchState& previous() const noexcept { return previous_; } // before this block's switch (the split)
    std::uint8_t activePatternFor(int scene, int track) const noexcept;
    std::int8_t queuedPatternFor(int scene, int track) const noexcept;
    std::uint8_t lastSwitchFrame() const noexcept { return lastSwitchFrame_; }
    std::uint16_t playingRacksMask() const noexcept { return playingRacksMask_; }
    std::uint32_t patternVersion() const noexcept { return patternVersion_; }
    std::uint32_t mapGeneration() const noexcept { return mapGeneration_; }
    int patternLength(int scene, int pattern) const noexcept
    {
        return length_[scene & kSceneMask][pattern & kPatternMask];
    }
    int currentLength() const noexcept { return length_[state_.scene][state_.pattern]; }
    std::uint16_t patternMute(int scene, int pattern) const noexcept
    {
        return mute_[scene & kSceneMask][pattern & kPatternMask];
    }
    std::uint16_t patternSolo(int scene, int pattern) const noexcept
    {
        return solo_[scene & kSceneMask][pattern & kPatternMask];
    }
    float sceneBpm(int scene) const noexcept { return sceneBpm_[static_cast<std::size_t>(scene & kSceneMask)]; }
    bool continues() const noexcept { return continue_; }
    bool followsSceneBpm() const noexcept { return followBpm_; }
    SwitchUnit unit() const noexcept { return unit_; }
    bool switchable() const noexcept { return switchable_; }
    // The step (0-based, within the current pattern) at transport position `ppq`; 0 before the pass starts.
    int stepAt(double ppq) const noexcept;

private:
    static constexpr int kSceneMask = kScenes - 1, kPatternMask = kPatterns - 1;
    static_assert((kScenes & kSceneMask) == 0 && (kPatterns & kPatternMask) == 0);
    double nextBoundary(double p0) const noexcept;
    void switchTo(double at, int frame, SwitchResult& r) noexcept;
    bool hasScopedPending() const noexcept { return scopedPendingScenesMask_ != 0; }
    bool hasArmedMutes() const noexcept;
    std::uint16_t applyScopedQueue() noexcept;
    double lengthQuarters(int scene, int pattern) const noexcept
    {
        return static_cast<double>(length_[scene][pattern]) * kQuartersPerStep;
    }

    SwitchState state_{}, previous_{};
    bool applyBpm_ = false;  // the pending request carries kQueueApplyBpm
    bool atPassEnd_ = false; // the pending request lands on the pass end (requestAtPassEnd)
    bool switchable_ = true, continue_ = false, followBpm_ = true;
    bool masksDirty_ = true; // the current pattern's masks changed (or never sent): send at the next block
    SwitchUnit unit_ = SwitchUnit::Pattern;
    std::array<float, kScenes> sceneBpm_{};
    std::uint8_t length_[kScenes][kPatterns]{};
    std::uint16_t mute_[kScenes][kPatterns]{}, solo_[kScenes][kPatterns]{};
    std::array<std::array<std::uint8_t, kTracks>, kScenes> activeTrackPattern_{};
    std::array<std::array<std::int8_t, kTracks>, kScenes> queuedTrackPattern_{};
    std::array<std::uint16_t, kScenes> scopedPendingTrackMask_{};
    std::uint16_t scopedPendingScenesMask_ = 0;
    std::uint16_t playingRacksMask_ = 0xFFFFu;
    std::uint32_t patternVersion_ = 1;
    std::uint32_t mapGeneration_ = 1;
    std::uint8_t lastSwitchFrame_ = 0;
    std::uint16_t armedRackMuteMask_ = 0;
    std::array<std::uint16_t, base::kRacks> armedTrackMuteMask_{};
    double lastWrapPpq_ = -1.0;
};
} // namespace engine::seq
