// The track mixer, send bus, master and meters (ported from v1 engine/mixer/Mixer; research docs/effects/
// signal-flow.md and the MIT models tools/fx/track_mix.py, bus_mix.py):
//
//   per track (step 9):   source → insert hook → pan (linear balance) → mute ramp (128) → send tap (pre-fader,
//                         GainLaw × 0.5) → fader (GainLaw) → main bus / send bus; ramps 100 samples
//   send (step 10):       send bus → Send FX hook (null = Send FX Off = the return is silence) → return fader
//   master (step 11):     main bus → Master FX hook → + send return (after the master FX) → + input monitor →
//                         master fader → + aux (preview, metronome) → master soft limiter (optional, default off) →
//                         meter → output trim (MIX-060) → BlockBuffers::master
//
// Threads: the constructor and prepare() off the audio thread; every other member on the audio thread (the engine
// applies the setters at block start, the note router calls applyLocks / hardMute before process()). Performance:
// structure of arrays over a strip's four gains (one 4-lane ramp vector), silent tracks skipped with their ramps kept,
// idle unity strips bit-transparent, no virtual call per sample (the hooks are called once per block).
#pragma once

#include "engine/BlockBuffers.h"
#include "engine/mix/Ramps.h"
#include "engine/mix/StripKernels.h"

#include <array>
#include <cstdint>

namespace engine::parallel
{
class ForkJoin;
}
namespace engine::fxbank
{
class SidechainGraph;
}

namespace engine::mix
{
constexpr int kMeters = kTracks + 2; // 16 tracks, send return, master
constexpr int kMeterSend = kTracks;
constexpr int kMeterMaster = kTracks + 1;

// Lock slots of the mixer's parameters (core::ParamIndex, sequencer.md "Lockable parameters").
constexpr int kLockVolume = 0, kLockPan = 5, kLockSend = 6, kLockMute = 10;

class BusInsert
{
public:
    virtual ~BusInsert() = default;
    virtual void process(float* l, float* r) noexcept = 0; // one 64-frame block in place
};

struct Hooks // null = no FX; the FX slot bank installs them (virtual per block only)
{
    std::array<BusInsert*, kTracks> insert {};        // track: source → insert → pan
    std::array<BusInsert*, kRackBuses> rackFx {};     // rack: sum → rackFx → pan
    BusInsert* sendFx = nullptr;                      // null = Send FX Off = the return is silence (audio-engine.md)
    BusInsert* masterFx = nullptr;                    // null = pass-through
};

struct StripParams // per [scene][track]
{
    std::uint8_t volume = 100, send = 0;
    std::int8_t pan = 0;
    bool mute = false, solo = false;
    std::uint8_t sendChannel = 0; // MIX-011: 1 = analog-filter send; the mixer feeds the send bus either way
    // track.muteMode (our addition): false = STOP SOUND (mute / solo gate the strip), true = STOP STEPS (the strip
    // sounds; the sequencer's steps of the track are skipped while mute / solo would silence it, TriggerRouter)
    bool stopSteps = false;

    friend bool operator== (const StripParams&, const StripParams&) = default;
};

struct RackBusParams // per [scene][rack] (Layer 1 RackBus strip)
{
    std::uint8_t volume = 100;
    std::uint8_t send = 0;
    std::int8_t pan = 0;
    bool mute = false;
    bool solo = false;
    std::uint8_t outAssign = 0;

    friend bool operator== (const RackBusParams&, const RackBusParams&) = default;
};

// Per block. peak = max |x|, sumSq = Σ x² of the block's 64 frames, per channel; clip bit m = peak of meter m ≥ 1.0.
// Tracks are metered post-fader, the send return after its fader, the master after the limiter and before the trim.
struct MeterBlock
{
    float peak[kMeters][2];
    float sumSq[kMeters][2];
    std::uint32_t clip;
};

enum class GlobalParam : std::uint8_t
{
    MasterVolume,     // 0–127, GainLaw (100 = 0 dB)
    SendReturnVolume, // 0–127, GainLaw (sendTrackVolume, 100 = 0 dB)
    HeadphoneVolume,  // 0–127, kept for the output router (GainLaw × 0.5)
    SoftLimiter,      // input soft limiter on/off (bSoftLimitter, OQ-13): kept for the sampling input stage
    MasterLimiter,    // master soft limiter on/off (default off)
    OutputTrim        // 0–1023 (MIX-060)
};

// Static soft-knee waveshaper (MIX-021, our design): y = x for |x| ≤ −3 dBFS; above,
// T + (C − T)·tanh((|x| − T)/(C − T)) with T = −3 dBFS and the ceiling C = −0.3 dBFS, from a 257-entry table with
// linear interpolation (no libm per sample). Never exceeds C; continuous with slope 1 at T; per sample, no state.
class SoftLimiter
{
public:
    static constexpr int kTable = 256;   // intervals
    static constexpr float kRange = 8.0f; // tanh argument covered by the table (tanh 8 ≈ 1 − 2e−7)
    SoftLimiter() noexcept;               // builds the table (libm; message thread)
    void process(float* l, float* r, int n) noexcept;
    float threshold() const noexcept { return threshold_; }
    float ceiling() const noexcept { return ceiling_; }
    float shape(float x) const noexcept; // one sample (scalar reference of process)
    void processChannel(float* x, int n) const noexcept; // one channel in place (the input stage's per-channel use)

private:
    float threshold_ = 0.0f, ceiling_ = 0.0f, scale_ = 0.0f;
    alignas(16) float table_[kTable + 1] {};
};

// MIX-060 output trim: 0 = mute, 1 = −60 dB, linear in dB to 1023 = 0 dB.
float outputTrimGain(int index1023) noexcept;

class Mixer
{
public:
    Mixer() noexcept;

    void prepare(double sampleRate, int maxBlock); // message thread: settles every ramp at its current target
    void setStrip(int scene, int track, const StripParams&, int frame) noexcept; // ramps start at `frame`
    void setTrackRackBus(int scene, int track, int rackBus) noexcept;            // -1 = direct mainBus, 0..kRackBuses-1
    int trackRackBus(int scene, int track) const noexcept;
    void setRackBus(int scene, int rack, const RackBusParams&, int frame = 0) noexcept;
    const RackBusParams& rackBus(int scene, int rack) const noexcept;
    void setGlobal(GlobalParam p, float value) noexcept { setGlobal(p, value, 0); }
    void setGlobal(GlobalParam, float value, int frame) noexcept;
    void setPatternMuteSolo(std::uint16_t mute, std::uint16_t solo) noexcept { setPatternMuteSolo(mute, solo, 0); }
    void setPatternMuteSolo(std::uint16_t mute, std::uint16_t solo, int frame) noexcept; // SCN-012
    void setScene(int scene, int frame) noexcept; // the strips follow the scene's parameters
    // Volume, pan, send and mute lock slots of a trigger (LockSet = engine::trigger::LockSet): a locked
    // slot overrides the strip's value from `frame`; an unlocked slot reverts to it unless the previous lock said Hold
    // (or Glide: held, not ramped). null = no locks (pads).
    template <class LockSet> void applyLocks(int track, const LockSet* locks, int frame) noexcept;
    // per-block modulation of a strip value (engine::modulation::ModMatrix track destinations), an offset in
    // the value's index units added to the stored or locked value and clamped to its range (FX-084 law); ramps from
    // frame 0 over MIX-002's lengths. 0 = unmodulated. With `hasOverride`, `override` (index units) replaces the stored
    // or locked value before the offset is added (a touch strip USER item), so it lands on its value on a locked step.
    enum class StripMod : std::uint8_t { Volume, Pan, Send };
    void setModulation(int track, StripMod which, float offset, bool hasOverride = false, float override = 0.0f) noexcept;
    // Cuts the track at once (tails included, no ramp) for the current block; it fades back in over 128 samples from
    // the next block if it is still audible (audio-engine.md "Hard mute"). For choke / mode changes.
    void hardMute(int track) noexcept;

    // The whole mixer for one block: processTracks + processSend + processMaster. Reads b.track[] / b.activeTracks /
    // b.aux, writes b.mainBus, b.sendBus, b.master (and the strips' post-fader signal back into b.track[]). b.sendBus is
    // valid after processTracks only when sendBusUsed() (no track tapped it: not cleared, to save the pass).
    void process(BlockBuffers& b, const Hooks& h) noexcept
    {
        processTracks(b, h);
        processRacks(b, h);
        processSend(b, h);
        processMaster(b, h);
    }
    // Step 9: strips → main / send bus. processTracks = beginTracks, stripTrack for every track, endTracks. The fork-join
    // (plan §7.3) calls the three itself: stripTrack for distinct tracks may run in any order on two threads (each track
    // on one thread; everything it writes is per track), endTracks sums the buses in track order — the result is
    // bit-identical to processTracks whatever the order or the threads.
    void processTracks(BlockBuffers& b, const Hooks& h) noexcept
    {
        beginTracks(b);
        for (int t = 0; t < kTracks; ++t)
            stripTrack(t, b, h);
        endTracks(b);
    }
    void beginTracks(BlockBuffers& b) noexcept;
    // insert → pan → mute → send tap → fader. `active` = the track's block holds audio this block (the fork-join passes
    // it per track; the other overload reads b.activeTracks, which nothing writes during the parallel part then).
    void stripTrack(int track, BlockBuffers& b, const Hooks& h, bool active) noexcept;
    void stripTrack(int track, BlockBuffers& b, const Hooks& h) noexcept
    {
        stripTrack(track, b, h, ((b.activeTracks >> (track & (kTracks - 1))) & 1u) != 0);
    }
    void endTracks(BlockBuffers& b) noexcept;
    void processRacks(BlockBuffers& b, const Hooks& h, parallel::ForkJoin* fj = nullptr) noexcept;
    void processSend(BlockBuffers& b, const Hooks& h) noexcept;   // step 9:  send bus → FX → return
    void processMaster(BlockBuffers& b, const Hooks& h) noexcept; // steps 10–11 (+ trim of step 13)

    const MeterBlock& meters() const noexcept { return meters_; } // copied into MeterFeed by the engine
    const StripParams& strip(int scene, int track) const noexcept;
    // What the strip plays now: the stored value, the step's lock over it, then the modulation (tests, UI).
    StripParams applied(int track) const noexcept { return effective(track); }
    int global(GlobalParam p) const noexcept { return globals_[static_cast<std::size_t>(p)]; }
    // Track t's MUTE MODE is STOP STEPS and it is muted (or not soloed): its sequencer steps do not trigger, its strip
    // sounds.
    bool stepsMuted(int t) const noexcept { return t >= 0 && t < kTracks && ((stepMuted_ >> t) & 1u) != 0; }
    std::uint16_t audibleMask() const noexcept { return audible_; } // MIX-003 rule result (tests, UI)
    std::uint16_t audibleRackMask() const noexcept { return audibleRacks_; }
    std::uint16_t rackOutputMask() const noexcept { return rackOut_; }
    std::uint16_t sceneHasRackBusMask() const noexcept { return sceneHasRackBus_; }
    // bit t = track t's block in BlockBuffers::track holds its post-fader, post-pan signal this block
    // (the assign feed of the output router; a silent or fully muted track is not set). Valid after processTracks.
    std::uint16_t stripOutputMask() const noexcept { return stripOut_; }
    bool hasActiveAudio() const noexcept { return masterActive_; }
    // The input monitor, added to the master after the send return and before the master fader
    // (audio-engine.md step 11); null = none. Set once per block before processMaster; the pointers must stay valid
    // until it returns.
    void setMonitorInput(const float* l, const float* r) noexcept
    {
        monitorL_ = l;
        monitorR_ = r;
    }
    // false = processMaster leaves the output trim to the output stage (step 13 trims every logical
    // output, MIX-023); true (default) = the master is trimmed here (the mixer on its own: tests).
    void setTrimInMaster(bool on) noexcept { trimInMaster_ = on; }
    void setSidechainGraph(fxbank::SidechainGraph* g) noexcept { sidechain_ = g; }
    const StereoBlock& sendReturn() const noexcept { return return_; }
    bool sendReturnActive() const noexcept { return returnActive_; }
    bool sendBusUsed() const noexcept { return sendUsed_; }

private:
    struct LockState
    {
        std::uint8_t mask = 0, hold = 0; // bits: 0 volume, 1 pan, 2 send, 3 mute
        float volume = 0, pan = 0, send = 0;
        bool mute = false;
    };
    void applyLockValues(int track, std::uint8_t mask, std::uint8_t hold, const float* values, int frame) noexcept;
    void retarget(int track, int frame) noexcept;
    void retargetRack(int rack, int frame) noexcept;
    void updateGates(int frame) noexcept;
    void updateRackGates(int frame) noexcept;
    StripParams effective(int track) const noexcept;
    bool finishLanes(int track, const float* acc) noexcept; // true = every lane of the track is idle afterwards
    bool finishRackLanes(int rack, const float* acc) noexcept;
    void stripRack(int rack, BlockBuffers& b, const Hooks& h, bool active) noexcept;
    void endRacks(BlockBuffers& b, std::uint32_t workMask) noexcept;
    static void rackJob(void* ctx, std::uint32_t mask) noexcept;

    struct RackJobCtx
    {
        Mixer* mixer = nullptr;
        BlockBuffers* b = nullptr;
        const Hooks* h = nullptr;
        std::uint32_t activeMask = 0;
    };

    // What stripTrack leaves for endTracks (per track: no shared write during the parallel part).
    struct TrackResult
    {
        kernels::StereoMeter meter {};
        bool out = false;       // the post-fader block is valid: summed into the main bus
        bool send = false;      // sendTap_ holds the track's send contribution
        bool rampsIdle = false; // its ramps finished: clear its busyRamps_ bit
    };

    std::array<std::array<StripParams, kTracks>, kScenes> params_ {};
    std::array<LockState, kTracks> locks_ {};
    std::array<std::array<float, 3>, kTracks> mod_ {}; // StripMod offsets (index units)
    std::array<std::array<float, 3>, kTracks> override_ {}; // StripMod overrides (index units), when overridden_
    std::array<std::uint8_t, kTracks> overridden_ {};        // bit w = StripMod w has an override
    int scene_ = 0;

    // Strip state, structure of arrays: lane k of track t = ramps_[t][k] (PanL, PanR, Send, Fader).
    std::array<std::array<GainRamp, kernels::kLanes>, kTracks> ramps_ {};
    std::uint32_t busyRamps_ = 0; // bit t = a lane of track t is ramping or waiting for its frame
    std::array<MuteRamp, kTracks> mute_ {};
    std::uint16_t audible_ = 0xFFFF, patternMute_ = 0, patternSolo_ = 0, hardCut_ = 0;

    // Layer-1 RackBus routing & strips (hot control state; large cold scratch arrays sit at the end).
    std::array<std::array<std::int8_t, kTracks>, kScenes> trackRackBus_ {};
    std::uint16_t sceneHasRackBus_ = 0;
    std::array<std::array<RackBusParams, kRackBuses>, kScenes> rackParams_ {};
    std::array<std::array<GainRamp, kernels::kLanes>, kRackBuses> rackRamps_ {};
    std::uint32_t busyRackRamps_ = 0;
    std::array<MuteRamp, kRackBuses> rackMute_ {};
    std::uint16_t audibleRacks_ = 0xFFFF;
    std::uint16_t unsettledRackMutes_ = 0;
    std::uint16_t rackOut_ = 0;
    std::array<TrackResult, kRackBuses> rackResult_ {};

    // Buses.
    std::array<int, 6> globals_ {100, 100, 100, 0, 0, 1023};
    std::uint16_t stepMuted_ = 0; // STOP STEPS tracks that mute / solo would silence: their steps are skipped
    GainRamp returnRamp_, masterRamp_, trimRamp_;
    SoftLimiter limiter_;
    StereoBlock return_ {};
    bool returnActive_ = false;
    bool masterActive_ = true;
    bool sendUsed_ = false; // the send bus holds this block's taps (else its content is stale)
    std::uint16_t stripOut_ = 0;             // tracks whose post-fader block is valid
    const float* monitorL_ = nullptr;        // input monitor (step 11)
    const float* monitorR_ = nullptr;
    fxbank::SidechainGraph* sidechain_ = nullptr;
    bool trimInMaster_ = true;               // false = the output stage trims

    MeterBlock meters_ {};
    std::array<TrackResult, kTracks> result_ {};
    alignas(16) float gains_[kTracks][kernels::kLanes * kBlockFrames] {}; // planar per lane, per track (fork-join)
    alignas(16) float muteGain_[kTracks][kBlockFrames] {};
    std::array<StereoBlock, kTracks> sendTap_ {}; // per track: the send contribution (−0 + x·send: exact)
    alignas(16) float busGain_[kBlockFrames] {};
    alignas(16) float busGain2_[kBlockFrames] {};
    alignas(16) float rackGains_[kRackBuses][kernels::kLanes * kBlockFrames] {};
    alignas(16) float rackMuteGain_[kRackBuses][kBlockFrames] {};
    std::array<StereoBlock, kRackBuses> rackSendTap_ {};
};

template <class LockSet> void Mixer::applyLocks(int track, const LockSet* locks, int frame) noexcept
{
    if (track < 0 || track >= kTracks)
        return;
    static constexpr int kSlots[4] = {kLockVolume, kLockPan, kLockSend, kLockMute};
    std::uint8_t mask = 0, hold = 0;
    float values[4] {};
    if (locks != nullptr)
        for (int k = 0; k < 4; ++k)
        {
            float v = 0.0f;
            if (locks->get(kSlots[k], v))
            {
                mask = static_cast<std::uint8_t>(mask | 1u << k);
                values[k] = v;
                if (locks->change != nullptr && locks->change[kSlots[k]] != 0) // 1 Hold, 2 Glide
                    hold = static_cast<std::uint8_t>(hold | 1u << k);
            }
        }
    applyLockValues(track, mask, hold, values, frame);
}
} // namespace engine::mix
