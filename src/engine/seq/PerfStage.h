// The sequencer's ratchets in the engine block (SEQ-030; ported from v1 engine/sequencer/perf/PerfStage), between
// step 6 (Sequencer::collect) and the router.
//
//   values        per scene and track: RETRIGGER CNT 1–16 and RETRIGGER SPD 0–5 (seq.retriggerCount / Speed, set
//                 by the engine from the model); a step's RetriggerCount / RetriggerSpeed locks override them.
//                 TRANSPOSE is not here: the router adds it to every Sequencer / Retrigger note (v2).
//   process()     after the sequencer pushed this block's steps into the router, before router.process(): walks the
//                 block's pending events in frame order — a sequencer On / Half step of (rack, track) emits repeats due
//                 before it, then re-arms (rack, track) (count 1 = cancel); an On hit (any source) of a track in a choke
//                 group cancels the same Rack's other members' repeats from its frame on (TRK-020); a Choke event
//                 cancels its (rack, track) — then pushes the rest of the block's repeats. Transport stopped (STOP,
//                 pause) or a start edge: everything pending is dropped; a scene switch (single-rack mode) drops the
//                 old scene's ratchets at the switch frame.
//   gate          (v2) with the sequencer given, a step of a gated track arms its repeats with that gate
//                 (Sequencer::gateFrames): every repeat gets its own noteId and an Off at min(gate, next repeat),
//                 and the step's own Off is moved to the first repeat at the latest (Sequencer::clampOff).
//   afterRouter() a repeat is itself an On hit: one that chokes another track in its own Rack cancels that track's
//                 later repeats (from the next block on).
//
// Real-time: fixed arrays, ≤ one scan of the ≤ 256 pending events per block.
#pragma once

#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/notes/NoteRouter.h"
#include "engine/seq/Retrigger.h"

#include <array>
#include <cstdint>

namespace engine::seq
{
class Sequencer;

class PerfStage
{
public:
    static constexpr int kRacks = base::kRacks;

    RetriggerScheduler retrig;

    PerfStage() noexcept { resetValues(); }

    // ---- message thread (set-up) ----
    void prepare(double sampleRate) noexcept
    {
        sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
        retrig.reset();
        for (auto& r : extraRetrigs_)
            r.reset();
    }
    void setSequencer(Sequencer* s) noexcept { seq_ = s; } // the Off pairing of gated tracks (null = no Offs)

    // ---- audio thread ----
    void setRetrig(int scene, int track, int count, int speedIndex) noexcept;

    void process(const BlockContext& ctx, const BlockBuffers::Timing& timing, notes::NoteRouter& router) noexcept;
    void afterRouter(const notes::NoteRouter& router) noexcept;

    // ---- state (audio thread; tests after the block) ----
    RetrigSpec trackRetrig(int scene, int track) const noexcept
    {
        return tracks_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)];
    }
    RetrigSpec specOf(int scene, const notes::NoteEvent& step) const noexcept; // the track's values, then the locks
    int repeatsThisBlock() const noexcept { return emitted_; }
    int scene() const noexcept { return scene_; }

private:
    static constexpr int kSceneMask = kRacks - 1, kTrackMask = kTracks - 1;

    void resetValues() noexcept
    {
        for (auto& sc : tracks_)
            sc.fill(RetrigSpec {1, kDefaultRetrigSpeed});
    }
    RetriggerScheduler& scheduler(int rack) noexcept
    {
        const int r = rack & kSceneMask;
        return r == 0 ? retrig : extraRetrigs_[static_cast<std::size_t>(r - 1)];
    }
    const RetriggerScheduler& scheduler(int rack) const noexcept
    {
        const int r = rack & kSceneMask;
        return r == 0 ? retrig : extraRetrigs_[static_cast<std::size_t>(r - 1)];
    }
    void cutGroup(const notes::NoteRouter& router, int rack, const notes::NoteEvent& e) noexcept;

    std::array<RetriggerScheduler, kRacks - 1> extraRetrigs_ {};
    std::array<std::array<RetrigSpec, kTracks>, kRacks> tracks_ {};
    std::array<std::array<std::int8_t, kTracks>, kRacks> armedAt_ {}; // frame this block's step re-armed, −1 = not
    Sequencer* seq_ = nullptr;
    double sampleRate_ = base::kEngineRate;
    int scene_ = 0, emitted_ = 0;
};
} // namespace engine::seq
