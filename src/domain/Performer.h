// The engine-facing actions of the physical UI (plan §3, §12.3): what a pad, a transport key, a mode key or a
// performance chord does to the engine and the document, independent of the device that produced it. The surface
// (src/surface: input router, pad modes, key chords) decides *which* action an event is; this class performs it:
//
//   pads        padPress / padRelease → EngineBridge::postNote (a LiveNote with the pad; the engine's NoteRouter routes
//               it by the pad state below, PAD-001), the velocity through the PAD CURVE (domain/VelocityCurve); with
//               direct pads the panel's fast path (domain/PadTriggers) posted the note and these only report it
//   pad state   setPadMode / setSelected / setShift → the engine's ControlIds (the router needs them for its routing)
//   transport   PLAY: Stopped → Play (with the PRE-COUNT bars while REC is armed, SEQ-044), Playing → Pause, Paused →
//               Continue, pre-count → Stop; STOP: running → Stop (step 1), Stopped → HardStop (tails cut too).
//               REC toggles the record arm (ControlId::RecordArm). TAP → the project tempo through the bus (SYN-003);
//               NUDGE −1 / +1 while held (ControlId::Nudge); ERASE held for a track (SEQ-046)
//   strip       MODE cycles PITCH → REPEAT → USER1 → USER2 and cancels HOLD (RIB-001/005), HOLD toggles, the strip's
//               touch / move / release → the engine's ribbon (ControlId::Ribbon*); STRIP ACTS ON (ribbon.applyTo);
//               the LED mask the lamps show (model::ribbon::ledMask, RIB-006). MAIN VOLUME → ControlId::MainKnob
//   follow      observe(feed) once per frame: a start / stop by someone else (MIDI, project open) is adopted once the
//               engine had time to report the last command (kSettleBlocks); the requested scene / pattern is pending
//               until the engine reports it current
//   edits       mutes / solos (the MIXER's track.mute / track.solo, undoable), SHIFT + pad in MUTE mode (mute the
//               others / unmute all, one undo step, A p.89), PATTERN + pad (clear that track's triggers, A p.23), the
//               pattern length (SHIFT + PATTERN, SCN-011), step entry (a step key on the selected track, SEQ-040),
//               undo / redo, SHIFT + REC (undo the last recording pass, A p.23 / p.89)
//   scenes      requestPattern(scene, pattern) → the switcher's request (queued to PATTERN QUANTIZE; the current one
//               again cancels, SCN-020/021)
//   queries     what the lamps and the pad modes need of the model (colours, mutes, content), so the surface never
//               includes the model
//
// Without an engine (bridge null: no audio device, tests) the document edits still work and nothing is posted.
// Message thread only.
#pragma once

#include "domain/VelocityCurve.h"
#include "model/Enums.h"
#include "model/Scene.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

namespace edit
{
class CommandBus;
}
namespace engine::bridge
{
class EngineBridge;
}
namespace model::musictime
{
class TapTempo;
}

namespace domain
{
// = engine::notes::PadMode (checked in Performer.cpp). PLAY = no mode key lit.
enum class PadMode : std::uint8_t
{
    Play,
    Track,
    Mute,
    Slice,
    Scale
};

enum class TransportState : std::uint8_t
{
    Stopped,
    Playing,
    Paused,
    PreCount
};

// What a pad lamp shows of a track (the lamp ladder, surface/LampRules).
inline bool effectiveTrackMuted(bool mute, bool solo, bool anySolo) noexcept
{
    return mute || (anySolo && ! solo);
}

// Next step-lock mode in the UI cycle: Revert -> Hold -> (Ring when allowed, else Revert) -> Revert.
constexpr model::LockChange nextLockChange(model::LockChange current, bool allowRing) noexcept
{
    switch (current)
    {
    case model::LockChange::Revert:
        return model::LockChange::Hold;
    case model::LockChange::Hold:
    case model::LockChange::Glide:
        return allowRing ? model::LockChange::Ring : model::LockChange::Revert;
    case model::LockChange::Ring:
        return model::LockChange::Revert;
    }
    return model::LockChange::Revert;
}

struct TrackLook
{
    int colour = 0; // the track colour 0-15
    bool muted = false, soloed = false;
    bool effectiveMuted = false; // effective visibility (mute || (anySolo && !solo))
    bool hasContent = false;     // a sample, or a track type that needs none (THRU, MIDI, AS-1, PLUGIN)
    bool noteTrack = false;      // MIDI / AS-1 / PLUGIN: no SLICE mode (manual p.49)
};

class Performer
{
public:
    // Blocks the engine needs to report a command in its feed before observe() trusts the feed again (≈ 46 ms).
    static constexpr std::uint64_t kSettleBlocks = 32;

    Performer(edit::CommandBus& bus, engine::bridge::EngineBridge* bridge);
    ~Performer();
    Performer(const Performer&) = delete;
    Performer& operator=(const Performer&) = delete;

    edit::CommandBus& bus() noexcept { return bus_; }

    // ---- pads ----
    void setFeel(const PadFeel& feel) noexcept { feel_ = feel; }
    const PadFeel& feel() const noexcept { return feel_; }
    // The velocity posted (0 = nothing: no hit, or the queue was full). With direct pads the velocity the fast path
    // posted, nothing is posted here.
    int padPress(int pad, int rawVelocity) noexcept;
    // Global View (focusedScene < 0): play pad `pad` on explicit Rack `rack` (rack = pad) without touching
    // focusedRack_. Focused View (focused >= 0) keeps 1:1 on editScene tracks via padPress(). RT-safe, no alloc.
    int padPressForRack(int rack, int pad, float velocity) noexcept;
    void padRelease(int pad) noexcept;
    void padPressure(int pad, int pressure) noexcept;
    void setPadMode(PadMode m) noexcept;
    void setSelected(int track) noexcept;
    void setShift(bool held) noexcept;
    PadMode padMode() const noexcept { return mode_; }
    // The pads' fast path (domain/PadTriggers) played this pad already: padPress / padRelease post nothing.
    void setDirectPads(bool on) noexcept { direct_ = on; }
    bool directPads() const noexcept { return direct_; }
    // The engine's pads silent whatever the mode (its pad mode MUTE; padMode() keeps the surface's): where the surface
    // uses a pad otherwise (PATTERN + pad, a screen that takes the pads) the fast path's note must not sound.
    void setPadsSilent(bool silent) noexcept;
    bool padsSilent() const noexcept { return silent_; }
    int selected() const noexcept { return selected_; }

    // ---- transport ----
    void play();
    void stop();
    void toggleRecArm();
    void setPreCountBars(int bars) noexcept { preCount_ = bars < 0 ? 0 : (bars > 2 ? 2 : bars); }
    TransportState transport() const noexcept { return state_; }
    bool playing() const noexcept { return state_ == TransportState::Playing; }
    bool recArmed() const noexcept { return recArmed_; }
    // TAP (SYN-003): from the second tap the project tempo follows. Returns the BPM set, if any.
    std::optional<double> tap(double nowMs);
    void nudge(int direction, bool held) noexcept;
    void resetNudge() noexcept;
    int nudging() const noexcept { return nudge_; }
    void erase(int track, bool held) noexcept;

    // Once per UI frame with the engine's feed (blocks = 0: no engine block yet, nothing is adopted).
    void observe(bool playing, int scene, int pattern, std::uint64_t blocks, std::uint64_t transportSeq = 0) noexcept;
    // The switch the engine has queued (feed.pendingScene / pendingPattern, -1 none), after observe(): adopted once
    // settled, so a switch queued elsewhere (SCENE MANAGER, MIDI, the arranger) flashes the lamps too.
    void observeQueued(int scene, int pattern) noexcept;

    // ---- touch strip, MAIN VOLUME ----
    void nextStripMode() noexcept;
    void toggleScratchMode() noexcept;
    void toggleStripHold() noexcept;
    void strip(int position, bool contact) noexcept; // position 0…127 (bottom → top)
    void resetStripState() noexcept;
    void setXyFxStripActive(bool on) noexcept { xyFxStripActive_ = on; }
    void setStripApplyTo(int applyTo) noexcept;           // model::ribbon::ApplyTo; posted when it changes
    void setStripRepeatZones(int zones) noexcept;         // model::ribbon::RepeatZones; posted when it changes
    void setStripRepeatPriority(int priority) noexcept;   // model::ribbon::RepeatPriority; posted when it changes
    void setStripScratchDirect(bool direct) noexcept;     // SCRATCH law: Velocity (false) / Direct (true)
    void setMainVolume(int value) noexcept;               // 0–1023: PHONES + OUT 3–8 level, the MAIN gate
    int stripMode() const noexcept { return stripMode_; } // model::ribbon::Mode: 0 PITCH … 4 SCRATCH
    bool stripScratch() const noexcept;
    bool stripHold() const noexcept { return stripHold_; }
    bool stripTouched() const noexcept { return stripContact_; }
    int stripPosition() const noexcept; // the position shown: touched, or latched under HOLD; −1 = none
    std::uint8_t stripLeds() const noexcept;

    // ---- scenes and patterns ----
    void requestPattern(int scene, int pattern);
    void requestScopedPattern(model::PatternScope scope, int scene, int track, int pattern);
    int activePatternFor(int scene, int track) const noexcept;
    int queuedPatternFor(int scene, int track) const noexcept;
    int currentScene() const noexcept;
    int currentPattern() const noexcept;
    int pendingScene() const noexcept { return pendingScene_; }     // −1 = none
    int pendingPattern() const noexcept { return pendingPattern_; } // −1 = none

    // ---- rack buses ----
    const model::RackBus& rackBus(int scene, int rack) const noexcept;
    bool toggleRackMute(int scene, int rack);
    bool toggleRackSolo(int scene, int rack);
    bool muteOtherRacks(int keepRack);
    bool setRackVolume(int scene, int rack, int volume);

    // ---- mute latch (2-layer 16x16) ----
    bool toggleArmRackMute(int rack);
    bool toggleArmTrackMute(int rack, int track);
    void clearArmedMutes();
    std::uint16_t armedRackMuteMask() const noexcept { return armedRackMuteMask_; }
    std::uint16_t armedTrackMuteMask(int rack) const noexcept;
    const std::array<std::uint16_t, base::kRacks>& armedTrackMuteMasks() const noexcept { return armedTrackMuteMask_; }
    bool applyCommittedMuteLatch(std::uint16_t committedRackMask,
                                 const std::array<std::uint16_t, base::kRacks>& committedTrackMask);

    // ---- edits (true = the document changed) ----
    bool toggleMute(int scene, int track);
    bool toggleSolo(int scene, int track);
    bool muteOthers(int scene, int track); // every other track muted already: unmute all
    bool clearTriggers(int scene, int pattern, int track);
    bool setPatternLength(int scene, int pattern, int steps);
    // A step key's trigger (SEQ-040): `on` gives a step without a FULL / HALF trigger one of type `entry` (1 full,
    // 2 half, 3 param; an empty cell at velocity 127); off clears a FULL / HALF trigger and keeps the step's locks (a
    // PARAM step stays one). False: nothing changed.
    bool setStepTrigger(int scene, int pattern, int track, int step, bool on, int entry = 1);
    bool toggleSliceStep(int scene, int pattern, int track, int step, int slice, int entry = 1);
    int randomizeSlices(int scene, int pattern, int track);
    bool setTrackLoop(int scene, int pattern, int track, int start, int length);
    bool setTrackRate(int scene, int pattern, int track, model::TrackRate rate);
    bool setPhaseReset(int scene, int pattern, model::PhaseReset reset);
    bool setStepCondition(int scene, int pattern, int track, int step, model::StepCondition cond);
    bool setTrackCondition(int scene, int pattern, int track, model::StepCondition cond);
    bool setStepProbability(int scene, int pattern, int track, int step, std::uint8_t prob);
    bool setTrackProbability(int scene, int pattern, int track, std::uint8_t prob);
    bool cycleLockMode(int scene, int pattern, int track, std::uint64_t stepMask, model::LockSlot slot, bool allowRing,
                       model::LockChange* outMode = nullptr);
    bool undo();
    bool redo();
    bool undoRecordingPass();
    std::string_view undoLabel() const noexcept;
    std::string_view redoLabel() const noexcept;

    // ---- queries ----
    TrackLook track(int scene, int track) const noexcept;
    bool anySolo(int scene) const noexcept;
    std::uint16_t patternContent(int scene) const noexcept; // bit p = pattern p has a trigger
    bool sceneHasContent(int scene) const noexcept;
    int patternLength(int scene, int pattern) const noexcept;
    int stepTrig(int scene, int pattern, int track, int step) const noexcept;    // 0 off, 1 full, 2 half, 3 param
    std::uint64_t lockedSteps(int scene, int pattern, int track) const noexcept; // bit s = step s holds locks
    model::LockChange lockMode(int scene, int pattern, int track, int step, model::LockSlot slot) const noexcept;
    int sceneColour(int scene) const noexcept; // the scene colour 0–15
    bool scaleRoot(int scene, int track,
                   int pad) const noexcept; // SCALE pads: pad plays a root note of the track's scale
    int sliceCount(int scene, int track) const noexcept;
    bool canRandomizeSlices(int scene, int pattern, int track) const noexcept;
    int sliceForPad(int scene, int track, int pad) const noexcept;
    int sliceColour(int scene, int track, int slice) const noexcept;
    int stepSlice(int scene, int pattern, int track, int step) const noexcept;
    // The pad a trigger of `track` on `step` sounds on in pad mode `mode` (the lamps' sequencer flash): PLAY / TRACK /
    // MUTE the track's own pad; SCALE the pad of the step's note (its PITCH / NOTE lock, else the root); SLICE the pad
    // of its SLICE lock. −1: no trigger there, or no pad plays it.
    int stepPad(int scene, int pattern, int track, int step, PadMode mode) const noexcept;
    model::TrackLoops trackLoops(int scene, int pattern) const noexcept;
    model::trackloop::LoopSpan trackLoop(int scene, int pattern, int track) const noexcept;
    model::TrackRate trackRate(int scene, int pattern, int track) const noexcept;
    model::PhaseReset phaseReset(int scene, int pattern) const noexcept;
    model::StepCondition stepCondition(int scene, int pattern, int track, int step) const noexcept;
    std::uint8_t stepProbability(int scene, int pattern, int track, int step) const noexcept;
    model::StepCondition trackCondition(int scene, int pattern, int track) const noexcept;
    std::uint8_t trackProbability(int scene, int pattern, int track) const noexcept;

private:
    void transportCmd(int kind, double value) noexcept;
    bool commitRackBus(int scene, int rack, const model::RackBus& next, bool coalesce);
    int postPadNote(int rackOrNeg1, int pad, int rawVelocity) noexcept;

    edit::CommandBus& bus_;
    engine::bridge::EngineBridge* bridge_;
    PadFeel feel_{};
    PadMode mode_ = PadMode::Play;
    bool direct_ = false, silent_ = false;
    int selected_ = 0;
    bool shift_ = false;
    TransportState state_ = TransportState::Stopped;
    bool recArmed_ = false;
    int preCount_ = 0, nudge_ = 0;
    std::uint64_t feedBlocks_ = 0, postedAt_ = 0, postedScopeSeq_ = 0;
    std::uint64_t feedTransportSeq_ = 0, postedTransportSeq_ = 0;
    bool transportCmdPending_ = false, sceneCmdPending_ = false;
    int feedScene_ = -1, feedPattern_ = -1;
    int pendingScene_ = -1, pendingPattern_ = -1;
    std::array<std::array<std::int8_t, base::kTracks>, base::kScenes> pendingScoped_{};
    std::unique_ptr<model::musictime::TapTempo> tap_;
    int stripMode_ = 0, modeBeforeScratch_ = 0, stripPos_ = 0, stripLatched_ = -1, stripApplyTo_ = -1, mainVolume_ = -1;
    int stripRepeatZones_ = 0, stripRepeatPriority_ = 0, stripScratchDirect_ = -1;
    bool stripHold_ = false, stripContact_ = false, feedPlaying_ = false, xyFxStripActive_ = false;
    std::uint16_t armedRackMuteMask_ = 0;
    std::array<std::uint16_t, base::kRacks> armedTrackMuteMask_{};
    std::uint32_t sliceRngCounter_ = 0;
};
} // namespace domain
