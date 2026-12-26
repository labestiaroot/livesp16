// Step 6 of the engine block (plan §5.1, §5.3; ported from v1 engine/trigger/TriggerRouter): every note that reaches
// a track this block — live pads and MIDI notes (pushLive, frame 0: one block of latency), sequencer steps, perf
// ratchets, retrigger and the strip's REPEAT (push) — merged, stably sorted by frame and applied in frame order. The
// rules live here once, whatever the track type:
//
//   note ids      every On carries a noteId (push assigns one when the producer did not); a pad's lift and a MIDI
//                 note off send the Off of the note their press started (pads: per pad; MIDI: a polyphonic map
//                 (port, channel, key) → note), so a late Off never cuts a newer note
//   pad routing   PAD-001: PLAY / TRACK = track n, MUTE = no sound (the surface mutes), SLICE = the
//                 selected track playing the pad's slice (a slice-number lock, voice/SlicePadLocks.h; silent on note
//                 tracks), SCALE = the selected track at the pad's degree (SET SCALE, or SET SCALE (MIDI) on note
//                 tracks, PAD-020). SHIFT + pad (not MUTE mode) pauses that track: its sounding note stops (Choke;
//                 note tracks turn it into note offs) — A p.89. A pad's release goes to the track its press played.
//   trigger mode  GATE: live notes are gated (released by their Off); TOGGLE: the first press starts a gated note,
//                 the next press on that track releases it, lifts do nothing; a step's TRIGGER MODE lock overrides
//                 for its note. Sequencer notes are ONE SHOT unless the producer gated them (SEQ-015).
//   choke         an On stops every other track of its choke group in the current scene with the voice's 2 ms fade
//                 (TRK-020) — except that a muted track never chokes (MUTE MODE STOP SOUND and STOP STEPS, A p.23)
//   mute          MUTE MODE STOP STEPS: a muted track's sequencer steps become lock-only events without locks
//   transpose     seq.transpose adds to the semitones of the track's sequencer and retrigger notes
//   locks         the mixer's volume / pan / send / mute lock slots per note (Mixer::applyLocks, null = revert)
//   ducks         On / Half from any source on an unmuted track (SEQ-027): duckMask() / duckFrame(t)
//   live hits     On from pads, MIDI and REPEAT also go to the LiveHitSink (the sequencer records them, PAD-005);
//                 MIDI notes, SCALE pads and the REPEAT hits of a held SCALE pad are "pitched"
//
// blockEvents() lists the block's applied events; hits(t) counts track t's On / Half for the pad flashes.
// Real-time: fixed arrays, a counting sort, no allocation; one virtual call per applied event (the sinks).
#pragma once

#include "base/Limits.h"
#include "engine/Block.h"
#include "engine/notes/NoteEvent.h"
#include "engine/notes/TrackSettings.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <span>

namespace engine::mix
{
class Mixer;
}
namespace engine::voice
{
class SlicePadLocks;
}

namespace engine::notes
{
// A live note from the surface (pad ≥ 0) or the MIDI-in stage (pad < 0, track already mapped). velocity 0 = release.
// timeNs: when the pad was hit (monotonic; 0 = unknown: when the engine takes it). recordFrames: where a recording
// places it, in frames from the block's start (≤ 0: the frame that was being heard at the hit, Engine::heardOffset;
// the engine fills it as it takes the note).
struct LiveNote
{
    std::int8_t pad = -1;
    std::int8_t rack = -1; // −1 = focusedRack_, 0–15 = explicit Rack
    std::uint8_t track = 0, velocity = 0, key = 60, channel = 0, port = 0;
    std::int32_t recordFrames = 0;
    std::int64_t timeNs = 0;
    NoteKind kind = NoteKind::On;
};

// The tracks' sinks as the router drives them (engine/sources/SourceBank, test rigs).
class TrackSinks
{
public:
    virtual ~TrackSinks() = default;
    virtual void push(const NoteEvent&) noexcept = 0;             // in frame order, after the rules
    virtual void setType(int track, TrackType) noexcept = 0;      // TRK-002: the old source fades out
    virtual void setInput(int track, int inputCode) noexcept = 0; // THRU SOURCE
    virtual void setRackType(int rack, int track, TrackType t) noexcept
    {
        (void)rack;
        setType(track, t);
    }
    virtual void setRackInput(int rack, int track, int code) noexcept
    {
        (void)rack;
        setInput(track, code);
    }
    void setType(int rack, int track, TrackType t) noexcept { setRackType(rack, track, t); }
    void setInput(int rack, int track, int code) noexcept { setRackInput(rack, track, code); }
};

class LiveHitSink
{
public:
    virtual ~LiveHitSink() = default;
    // The sequencer records (PAD-005). `pitched`: a MIDI note, a SCALE pad or a REPEAT hit in SCALE pad mode, whose
    // semitones are the note played.
    virtual void onLiveHit(const NoteEvent&, bool pitched) noexcept = 0;
};

class NoteRouter
{
public:
    static constexpr int kRacks = base::kRacks;
    static constexpr int kMaxEvents = 256;    // per block; further events of a block are refused
    static constexpr int kMaxLiveEvents = 48; // live notes per block; the rest are kept for producers
    static constexpr int kMaxHeldMidi = 64;   // MIDI notes held at once (further note-ons play unpaired: one shot)

    NoteRouter() noexcept;
    NoteRouter(const NoteRouter&) = delete;
    NoteRouter& operator=(const NoteRouter&) = delete;

    // ---- message thread ----
    void prepare();
    void attach(TrackSinks* sinks, mix::Mixer* mixer) noexcept; // either may be null (tests)
    void setLiveHitSink(LiveHitSink* sink) noexcept { liveHits_ = sink; }
    void setSlicePads(voice::SlicePadLocks* pads) noexcept { slicePads_ = pads; } // null: SLICE plays the region

    // ---- audio thread ----
    bool push(const NoteEvent&) noexcept;    // producers; false = this block is full
    bool pushLive(const LiveNote&) noexcept; // false = this block's live share is full (the caller keeps it)
    // MIDI in (engine/midi_rt, plan §9.4): a note On of the MIDI stage at its frame with the semitones it plays
    // (A.3: notes 0–15 → 0, notes 24–72 → note − 48), paired by (port, channel, key) like pushLive's MIDI notes;
    // midiOff releases every track the note plays (several tracks can share a channel, 1.60). False = the block's
    // live share is full (the note is not played).
    bool pushMidi(int track, int frame, std::uint8_t key, std::uint8_t channel, std::uint8_t port,
                  std::uint8_t velocity, int semitones) noexcept;
    bool pushMidi(int rack, int track, int frame, std::uint8_t key, std::uint8_t channel, std::uint8_t port,
                  std::uint8_t velocity, int semitones) noexcept;
    void midiOff(int frame, std::uint8_t key, std::uint8_t channel, std::uint8_t port) noexcept;
    std::int32_t newNoteId() noexcept; // for producers that pair their own On / Off

    void setChoke(int scene, int track, int group) noexcept; // 0 = none, 1–8 (TRK-020)
    // Parameter changes of the [scene][track] settings; type and input changes of the current scene reach the sinks.
    void setTrackParam(int scene, int track, TrackField, float value) noexcept;
    void setPadMode(PadMode) noexcept;
    void setSelected(int track) noexcept
    {
        const auto t = static_cast<std::uint8_t>(track & kTrackMask);
        pads_.selected = t;
        if (focusedTrackMirror_ != nullptr)
            focusedTrackMirror_->store(t, std::memory_order_relaxed);
    }
    void setFocusedTrackMirror(std::atomic<std::uint8_t>* mirror) noexcept { focusedTrackMirror_ = mirror; }
    void setShift(bool held) noexcept { pads_.shift = held; }
    void setScene(int scene) noexcept;
    void setFocusedRack(int rack) noexcept;
    void setAudibleRacks(std::uint16_t mask) noexcept { audibleRacks_ = mask; }
    void setAudibleTracks(int rack, std::uint16_t mask) noexcept
    {
        audible_[static_cast<std::size_t>(rack & kRackMask)] = mask;
    }
    void setStepMutedTracks(int rack, std::uint16_t mask) noexcept
    {
        stepMuted_[static_cast<std::size_t>(rack & kRackMask)] = mask;
    }
    void trackSilent(int track) noexcept
    {
        trackSilent(scene_, track);
    } // the track's sound ended: its TOGGLE latch clears
    void trackSilent(int rack, int track) noexcept;
    void process() noexcept; // sort by frame, apply the rules, drive the sinks
    // Before process: drops the pending events `take(e)` claims (the strip's REPEAT quantising pad presses); the
    // others keep their order. Returns how many were taken.
    template <class Take> int takePending(Take&& take) noexcept
    {
        int kept = 0;
        for (int i = 0; i < numEvents_; ++i)
        {
            const NoteEvent e = events_[static_cast<std::size_t>(i)];
            if (! take(e))
                events_[static_cast<std::size_t>(kept++)] = e;
        }
        const int taken = numEvents_ - kept;
        numEvents_ = kept;
        return taken;
    }

    std::span<const NoteEvent> blockEvents() const noexcept
    {
        return {applied_.data(), static_cast<std::size_t>(numApplied_)};
    }
    std::uint16_t duckMask() const noexcept { return duckMask(scene_); }
    std::uint16_t duckMask(int rack) const noexcept { return duckMask_[static_cast<std::size_t>(rack & kRackMask)]; }
    int duckFrame(int track) const noexcept { return duckFrame(scene_, track); }
    int duckFrame(int rack, int track) const noexcept
    {
        return duckFrame_[static_cast<std::size_t>(rack & kRackMask)][static_cast<std::size_t>(track & kTrackMask)];
    }
    const TrackSettings& settings(int scene, int track) const noexcept
    {
        return settings_[scene & kRackMask][track & kTrackMask];
    }
    const PadState& padState() const noexcept { return pads_; }
    int scene() const noexcept { return scene_; }
    int focusedRack() const noexcept { return focusedRack_; }
    int selectedTrack() const noexcept { return static_cast<int>(pads_.selected); }
    std::uint16_t audibleRacks() const noexcept { return audibleRacks_; }
    std::uint16_t audibleTracks(int rack) const noexcept
    {
        return audible_[static_cast<std::size_t>(rack & kRackMask)];
    }
    std::uint16_t stepMutedTracks(int rack) const noexcept
    {
        return stepMuted_[static_cast<std::size_t>(rack & kRackMask)];
    }
    std::uint16_t midiOutMask(int rack) const noexcept
    {
        return midiOutMask_[static_cast<std::size_t>(rack & kRackMask)];
    }
    std::uint16_t as1Mask(int rack) const noexcept { return as1Mask_[static_cast<std::size_t>(rack & kRackMask)]; }
    std::uint16_t midiOutRacksMask() const noexcept { return midiOutRacksMask_; }
    std::uint16_t chokeMask(int scene, int group) const noexcept
    {
        return group >= 1 && group <= kChokeGroups
                   ? groups_[static_cast<std::size_t>(scene & kRackMask)][static_cast<std::size_t>(group - 1)]
                   : 0;
    }
    std::int32_t latched(int track) const noexcept { return latched(scene_, track); }
    std::int32_t latched(int rack, int track) const noexcept
    {
        return latch_[static_cast<std::size_t>(rack & kRackMask)][static_cast<std::size_t>(track & kTrackMask)];
    }
    int pending() const noexcept { return numEvents_; }
    std::span<const NoteEvent> pendingEvents() const noexcept
    {
        return {events_.data(), static_cast<std::size_t>(numEvents_)};
    }
    std::uint64_t dropped() const noexcept { return dropped_; }
    std::uint64_t evictedOnForOff() const noexcept { return evictedOnForOff_; }
    std::uint16_t hits(int track) const noexcept { return hits(scene_, track); }
    std::uint16_t hits(int rack, int track) const noexcept
    {
        return hits_[static_cast<std::size_t>(rack & kRackMask)][static_cast<std::size_t>(track & kTrackMask)];
    }

private:
    static constexpr int kRackMask = kRacks - 1;
    static constexpr int kTrackMask = kTracks - 1;

    struct HeldMidi
    {
        std::int32_t noteId = kNoNote; // kNoNote = free
        std::uint8_t port = 0, channel = 0, key = 0, track = 0, rack = 0;
        std::int8_t semitones = 0;
    };

    bool pushLiveNote(NoteEvent e, int pad) noexcept; // TOGGLE latching, then push
    void releaseLatch(int rack, int track, int frame) noexcept;
    void clearStepNotes(int rack, int track) noexcept;
    bool muted(int rack, int track) const noexcept;
    void updateTypeMasks(int rack, int track, TrackType type) noexcept;

    TrackSinks* sinks_ = nullptr;
    mix::Mixer* mixer_ = nullptr;
    LiveHitSink* liveHits_ = nullptr;
    voice::SlicePadLocks* slicePads_ = nullptr;
    std::atomic<std::uint8_t>* focusedTrackMirror_ = nullptr;
    int scene_ = 0;
    int focusedRack_ = 0;
    bool focusedRackDiverged_ = false;
    std::int32_t nextId_ = 0;
    TrackSettings settings_[kRacks][kTracks];
    std::array<std::array<std::uint16_t, kChokeGroups>, kRacks> groups_{}; // bit t = track t is in group g+1
    PadState pads_{};
    struct HeldPad
    {
        std::int8_t track = -1; // −1: nothing to release (idle, or a TOGGLE press)
        std::int8_t rack = 0;
        std::int8_t semitones = 0;
        std::int32_t noteId = kNoNote;
    };
    std::array<HeldPad, base::kPads> heldPads_{};
    std::array<HeldMidi, kMaxHeldMidi> heldMidi_{};
    std::array<std::array<std::int32_t, kTracks>, kRacks> latch_{}; // TOGGLE: the latched note per (rack, track)
    // A sequencer note's semitones as its On played them (the PITCH lock on a plug-in track, SEQ TRANSPOSE): its Off
    // gets the same, so a plug-in matching NOTE_OFF by key hears it. Slots by note id; the oldest is overwritten.
    // Sized to 256 (16 racks x 16 tracks) so concurrent multi-rack gated CLAP notes never evict each other.
    struct StepNote
    {
        std::int32_t noteId = kNoNote;
        std::int8_t semitones = 0;
        std::uint8_t rack = 0;
        std::uint8_t track = 0;
    };
    static constexpr int kStepNotes = 256;
    std::array<StepNote, kStepNotes> stepNotes_{};
    int nextStepNote_ = 0;
    std::array<NoteEvent, kMaxEvents> events_, applied_;
    int numEvents_ = 0, numApplied_ = 0;
    std::uint64_t dropped_ = 0;
    std::uint64_t evictedOnForOff_ = 0;
    std::array<std::array<std::uint16_t, kTracks>, kRacks> hits_{};
    std::array<std::array<std::int8_t, kTracks>, kRacks> chokedAt_{},
        startedAt_{}; // this block's choke / On frame per (rack, track) (−1 none)
    std::array<std::array<std::int8_t, kTracks>, kRacks> duckFrame_{};
    std::array<std::uint16_t, kRacks> duckMask_{};
    std::array<std::uint32_t, kRacks> mixerLocked_{}; // bit t = last note of (rack, track) locked a mixer slot
    std::array<std::uint16_t, kRacks> audible_{};
    std::array<std::uint16_t, kRacks> stepMuted_{};
    std::array<std::uint16_t, kRacks> midiOutMask_{};
    std::array<std::uint16_t, kRacks> as1Mask_{};
    std::uint16_t midiOutRacksMask_ = 0;
    std::uint16_t audibleRacks_ = 0xFFFFu;
    bool anyDuckMask_ = false;
};
} // namespace engine::notes
