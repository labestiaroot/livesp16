// The engine's MIDI stage (plan §9; steps 3, 4 and 8 of the block, Engine.h). A plain member of engine::Engine; audio
// thread only except prepare(). It owns the MidiHub (the wire to the port threads of src/midi) and drives:
//
//   step 3  processIn   (MidiInApply.cpp) drain the ports, schedule at arrival + the fixed latency (InQueue), then
//                       per due event in time order — Appendix A.3:
//                         notes 0–15 (any channel) → SAMPLE track n+1; notes 24–72 (mapped channel) → each SAMPLE
//                         track of the channel at note − 48 (±12 under MASTER TEMPO); Note Off / On vel 0 releases
//                         the notes the same (port, channel, key) started (NoteRouter::midiOff)
//                         CCs of the catalogue's fixed map (params::forMidiCc; 21–23 over the track's sample, 46–51 /
//                         63–68 = FX1 / FX2 knob 1–6 of the current effect) → SAMPLE and THRU tracks of the channel;
//                         CC0 + CC32 scene / pattern select (any channel, 1–16, ≥ 16 → 16, 0 ignored; at the CC32;
//                         not while SAMPLING / EDIT is open; other MIDI ignored while a CC0 waits, ≤ 1 s); CC123 /
//                         CC120 ALL NOTE OFF of the channel's SAMPLE / THRU tracks; pitch bend → the strip (PITCH
//                         mode, SAMPLE tracks); program change, aftertouch, SysEx are not received
//                         F8 (sync port, IN CLOCK) → ClockFollower; FA / FB / FC (IN START/STOP/CONTINUE); F2 (IN SONG
//                         POSITION)
//   step 4  correction  (MidiStage.cpp) the transport's correction hook while following: the follower's tempo and the
//                       phase steered onto its ticks (±5 %, a jump above ½ tick), plus the persistent NUDGE offset
//                       (resetNudge clears it); PRO DJ LINK and the audio input's beat grid arrive through the
//                       same hook (setBeatGrid / setAudioGrid); the audio grid is steered more gently (its beats
//                       are measured, not sent: a few ms of jitter) and jumps only from kAudioJump
//                       (a quarter's 1/16)
//   step 8  processOut  (MidiOutGen.cpp) MIDI and AS-1 tracks — Appendix A.4: per On / Half of the router, the ACTIVE
//                       PB / AT / CC values (EVERY TRIGGER, or ON CHANGE per port / channel / controller) then NOTE and
//                       NOTE2–4 (AS-1: NOTE alone) with the LENGTH gate (locks of the step applied); BANK MSB / LSB /
//                       PROGRAM (AS-1: after the NRPN preamble) on a scene change, the first Start and on request; the
//                       hanging-note guard (stop, type change, port change); clock / S/S/C / SPP out (ClockOut)
//
// Output ports: MIDI tracks and the clock go to every port of setUnitOutPorts (A.2: the ports whose OUT MODE carries
// the unit's output; the merge and thru of the other modes are the port threads' business).
#pragma once

#include "engine/BlockContext.h"
#include "engine/midi_rt/ClockFollower.h"
#include "engine/midi_rt/ClockOut.h"
#include "engine/midi_rt/InQueue.h"
#include "engine/midi_rt/MidiWire.h"
#include "engine/midi_rt/OutScheduler.h"
#include "engine/midi_rt/TxTrack.h"

#include <array>
#include <cstdint>

namespace engine
{
class Engine;
}

namespace engine::midi_rt
{
// A p.13, machine setting; AudioIn (v2): the beat of the monitored input (app/AudioBeatSync).
enum class SyncSource : std::uint8_t
{
    Internal,
    ProDjLink,
    DinMidi,
    UsbMidi,
    AudioIn
};
enum class Enable : std::uint8_t
{
    Clock,
    StartStop,
    NoteCc,
    SongPosition
}; // A.1 IN / OUT enables
enum class CcResend : std::uint8_t
{
    EveryTrigger,
    OnChange
}; // §9.2 (EVERY TRIGGER = manual)
enum class ClockLoss : std::uint8_t
{
    KeepTempo,
    Stop
}; // SYN-013

struct MidiStats
{
    std::uint64_t received = 0, late = 0, notesIn = 0, ccsIn = 0, ticksIn = 0, sent = 0, dropped = 0, ignored = 0,
                  burstTruncations = 0;
};

class MidiStage
{
public:
    static constexpr double kRemoteSelectWaitS = 1.0; // a CC0 waits ≤ 1 s for its CC32 (v2)
    static constexpr double kActivityS = 0.05;        // MidiActivity events at most every 50 ms per port
    static constexpr double kAudioJump = 1.0 / 16.0;  // the audio grid's phase error that jumps (quarters)
    // An armed Start / Continue (FA / FB) with no first tick for this long is abandoned: the clock master died (or
    // was unplugged) before the clock ran, and a late tick must not start the transport afterwards. Same bound as
    // the clock's own loss detection (SYN-013).
    static constexpr double kPendingStartTimeoutS = ClockFollower::kLostSeconds;

    MidiStage() noexcept;
    void attach(Engine* engine) noexcept { engine_ = engine; }
    void prepare(double sampleRate) noexcept;
    MidiHub& hub() noexcept { return hub_; }

    // ---- settings (audio thread: the bridge's drain; tests) ----
    void setEnable(bool output, Enable which, bool on) noexcept;
    bool enabled(bool output, Enable which) const noexcept
    {
        return (output ? out_ : in_)[static_cast<std::size_t>(which)];
    }
    void setInChannel(int track, int channel) noexcept;  // 0 = OFF, 1–16 (Rack 0 legacy mirror)
    void setOutChannel(int track, int channel) noexcept; // 1–16 (Rack 0 legacy mirror)
    int inChannel(int track) const noexcept { return inChannel_[static_cast<std::size_t>(track & (kTracksMask))]; }
    int outChannel(int track) const noexcept { return outChannel_[static_cast<std::size_t>(track & (kTracksMask))]; }
    // Two-layer MIDI channel mapping (0 = ByTrack, 1 = ByRack; ch 0 = OFF, 1..16 = CH 1..16).
    void setMapMode(bool output, std::uint8_t mode) noexcept;
    std::uint8_t mapMode(bool output) const noexcept { return output ? outMapMode_ : inMapMode_; }
    void setInRackChannel(int rack, int channel) noexcept;
    void setOutRackChannel(int rack, int channel) noexcept;
    int inRackChannel(int rack) const noexcept
    {
        return static_cast<int>(inRackChannel_[static_cast<std::size_t>(rack & (base::kRacks - 1))]);
    }
    int outRackChannel(int rack) const noexcept
    {
        return static_cast<int>(outRackChannel_[static_cast<std::size_t>(rack & (base::kRacks - 1))]);
    }
    void setInRackTrackChannel(int rack, int track, int channel) noexcept;
    void setOutRackTrackChannel(int rack, int track, int channel) noexcept;
    int inRackTrackChannel(int rack, int track) const noexcept
    {
        return static_cast<int>(inRackTrackChannel_[static_cast<std::size_t>(rack & (base::kRacks - 1))]
                                                   [static_cast<std::size_t>(track & kTracksMask)]);
    }
    int outRackTrackChannel(int rack, int track) const noexcept
    {
        return static_cast<int>(outRackTrackChannel_[static_cast<std::size_t>(rack & (base::kRacks - 1))]
                                                    [static_cast<std::size_t>(track & kTracksMask)]);
    }
    int effectiveOutChannel(int rack, int track) const noexcept
    {
        const auto ri = static_cast<std::size_t>(rack & (base::kRacks - 1));
        const auto ti = static_cast<std::size_t>(track & kTracksMask);
        return outMapMode_ == 1u ? static_cast<int>(outRackChannel_[ri])
                                 : static_cast<int>(outRackTrackChannel_[ri][ti]);
    }
    void setSyncSource(SyncSource s) noexcept;
    void setSyncPorts(int dinPort, int usbPort) noexcept; // which hub slots are "DIN" and "USB" (§9.2)
    void setUnitOutPorts(std::uint32_t mask) noexcept { unitOut_ = mask; }
    void setClockLoss(ClockLoss l) noexcept { clockLoss_ = l; }
    void setClockWhileStopped(bool on) noexcept { clockWhileStopped_ = on; }
    void setCcResend(CcResend r) noexcept;
    void setOutLatencyMs(int ms) noexcept;
    void resetNudge() noexcept { nudgeOffset_ = 0.0; }          // RESET (A p.72)
    void requestBankProgram() noexcept { bankPending_ = true; } // popup confirm, type change, project load
    void setGatedRacksMask(std::uint16_t mask) noexcept;
    std::uint16_t gatedRacksMask() const noexcept { return gatedRacksMask_; }
    void setBeatGrid(const BeatGrid& g) noexcept { grid_ = g; }       // tests; the listener publishes through the hub
    void setAudioGrid(const BeatGrid& g) noexcept { audioGrid_ = g; } // tests; AudioBeatSync publishes through the hub
    // MIDI / AS-1 track values per [scene][track] (Engine::installScene, ParamApply).
    void setTrack(int scene, int track, const TxTrack& t) noexcept;
    bool setTrackParam(int scene, int track, params::ParamId id, float value) noexcept;
    const TxTrack& track(int scene, int t) const noexcept;

    // ---- audio thread ----
    // Once per device period (Engine::process): the engine frame of the period's first frame, its monotonic time
    // (0 = synthetic), its frames and the frames until it is heard (0 = unknown).
    void beginPeriod(std::int64_t frame, std::int64_t timeNs, int frames, int leadFrames) noexcept;
    void processIn(const BlockContext& ctx) noexcept;  // step 3 (before the transport advances)
    void processOut(const BlockContext& ctx) noexcept; // step 8 (after the router and the modulation)
    // Tests: an event scheduled at an exact engine frame (as if it arrived with the fixed latency applied).
    void injectAt(const MidiInEvent& e, double frame) noexcept { queue_.schedule(e, frame); }

    // ---- reads ----
    bool following() const noexcept { return following_; }
    bool followingGrid() const noexcept { return sync_ == SyncSource::ProDjLink || sync_ == SyncSource::AudioIn; }
    SyncSource syncSource() const noexcept { return sync_; }
    // The followed tempo for the display (0 = INTERNAL, or nothing followed yet) and whether the source is lost now
    // (the clock silent, no PRO DJ LINK master, the audio input's beats not heard).
    float syncTempo() const noexcept { return sync_ == SyncSource::Internal ? 0.0f : shownTempo_; }
    bool syncLost() const noexcept;
    // Only the clock's Start / Continue start the transport (following, IN START/STOP enabled): the unit's PLAY arms
    // and waits (plan §9.3); the bridge drops a UI Play / Continue then.
    bool clockStarts() const noexcept { return following_ && in_[static_cast<std::size_t>(Enable::StartStop)]; }
    bool clockLost() const noexcept { return following_ && follower_.lost(blockStart_); }
    double nudgeOffset() const noexcept { return nudgeOffset_; } // quarters
    float nudgeOffsetMs() const noexcept; // ms relative to active sync tempo (0 if internal/centered)
    const ClockFollower& follower() const noexcept { return follower_; }
    ClockFollower& follower() noexcept { return follower_; }
    const OutScheduler& out() const noexcept { return outSched_; }
    const AudioClock& clock() const noexcept { return clock_; }
    int inputLatency() const noexcept { return InQueue::latencyFor(clock_.periodFrames()); }
    int syncPort() const noexcept { return sync_ == SyncSource::UsbMidi ? usbPort_ : dinPort_; }
    MidiStats stats() const noexcept;

private:
    static constexpr int kTracksMask = base::kTracks - 1;
    static void correction(void* self, double ppq, double& bpm, double& phase) noexcept;
    void correct(double ppq, double& bpm, double& phase) noexcept;
    void updateFollowing() noexcept;
    // MidiInApply.cpp
    void handle(const DueEvent& d) noexcept;
    void realtime(const DueEvent& d) noexcept;
    void channelMessage(const MidiInEvent& e, int frame) noexcept;
    void note(const MidiInEvent& e, int frame) noexcept;
    void controlChange(int ch, int cc, int value, int frame) noexcept;
    void applyCc(int scene, int track, int cc, int value) noexcept;
    void select(int scene, int pattern) noexcept;
    bool trackIs(int scene, int track, bool sampleOnly) const noexcept;
    bool trackIs(int track, bool sampleOnly) const noexcept; // SAMPLE (and THRU unless sampleOnly)
    void event(int kind, int track, int scene, int value, float amount) noexcept;
    // MidiOutGen.cpp
    void trackOut(const BlockContext& ctx, std::uint32_t ports) noexcept;
    void sendBankProgram(int scene, std::uint16_t mask, std::uint32_t ports) noexcept;
    void sendCc(std::uint32_t ports, int ch, int cc, int value, std::int64_t at) noexcept;
    void send(std::uint32_t ports, std::uint8_t b0, std::uint8_t b1, std::uint8_t b2, int size,
              std::int64_t at) noexcept;

    Engine* engine_ = nullptr;
    MidiHub hub_;
    double sampleRate_ = base::kEngineRate;
    AudioClock clock_;
    InQueue queue_;
    ClockFollower follower_;
    OutScheduler outSched_;
    ClockOut clockOut_;

    // Settings (defaults: the model's MidiPortSettings — every enable on, track n ↔ channel n).
    std::array<bool, 4> in_{true, true, true, true}, out_{true, true, true, true};
    std::array<std::int8_t, base::kTracks> inChannel_{}, outChannel_{};
    std::uint8_t inMapMode_ = 0, outMapMode_ = 0; // 0 = ByTrack, 1 = ByRack
    std::array<std::uint8_t, base::kRacks> inRackChannel_{}, outRackChannel_{};
    std::array<std::array<std::uint8_t, base::kTracks>, base::kRacks> inRackTrackChannel_{}, outRackTrackChannel_{};
    SyncSource sync_ = SyncSource::Internal;
    int dinPort_ = 0, usbPort_ = 1;
    std::uint32_t unitOut_ = 0x3;
    ClockLoss clockLoss_ = ClockLoss::KeepTempo;
    bool clockWhileStopped_ = false;
    CcResend ccResend_ = CcResend::EveryTrigger;
    std::array<std::array<TxTrack, base::kTracks>, base::kScenes> tracks_{};

    // Runtime state.
    bool following_ = false, correctionInstalled_ = false;
    int followPort_ = -1;
    enum class Pending : std::uint8_t
    {
        None,
        Start,
        Continue
    } pendingStart_ = Pending::None;
    std::int64_t pendingStartAt_ = 0; // blockStart_ when pendingStart_ was armed (its bounded recovery)
    double startPpq_ = 0.0, resumePpq_ = -1.0;
    bool lostHandled_ = false, bankPending_ = true, startedOnce_ = false;
    double nudgeOffset_ = 0.0;
    BeatGrid grid_{}, audioGrid_{};
    std::uint32_t gridSeq_ = 0, audioGridSeq_ = 0;
    std::int64_t blockStart_ = 0;
    std::array<std::uint16_t, base::kScenes> noteMask_{}; // tracks that were MIDI / AS-1 last block per rack
    std::uint16_t noteMaskAny_ = 0;
    std::uint16_t gatedRacksMask_ = 0;
    std::uint16_t newlyGatedRacks_ = 0;
    std::array<std::uint32_t, kMaxPorts> generation_{};
    int remoteScene_ = -1;
    std::int64_t remoteSceneAt_ = 0;
    float shownTempo_ = 0.0f;
    std::array<int, base::kRacks> lastScene_{};
    std::array<std::int64_t, kMaxPorts> activityAt_{};
    // ON CHANGE cache: the last value sent per port / channel / controller (−1 = unknown; invalidated on a scene
    // change, a Start and a reconnect). PB and AT use controllers 128 and 129.
    std::array<std::array<std::array<std::int16_t, 130>, kChannels>, kMaxPorts> ccCache_{};
    int outLatencyMs_ = 0, outLatencyFrames_ = 0; // midi.outLatency: frames follow the sample rate (prepare)
    std::uint64_t notesIn_ = 0, ccsIn_ = 0, ticksIn_ = 0, ignored_ = 0;
};
} // namespace engine::midi_rt
