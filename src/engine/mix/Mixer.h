// The track mixer, send bus, master and meters (ported from v1 engine/mixer/Mixer; research docs/effects/
// signal-flow.md and the MIT models tools/fx/track_mix.py, bus_mix.py):
//
//   per track (step 9):   source → insert hook → pan (linear balance) → mute ramp (128) → send tap (pre-fader,
//                         GainLaw × 0.5) → fader (GainLaw) → main bus / send bus; ramps 100 samples
//   send (step 10):       send bus → Send FX hook (null = Send FX Off = the return is silence) → return fader
//   master (step 11):     main bus + Send A/B returns → Master FX → + input monitor →
//                         master fader → + aux (preview, metronome) → master soft limiter (optional, default off) →
//                         meter → output trim (MIX-060) → BlockBuffers::master
//
// Threads: the constructor and prepare() off the audio thread; every other member on the audio thread (the engine
// applies the setters at block start, the note router calls applyLocks / hardMute before process()). Performance:
// structure of arrays over a strip's four gains (one 4-lane ramp vector), silent tracks skipped with their ramps kept,
// idle unity strips bit-transparent, no virtual call per sample (the hooks are called once per block).
#pragma once

#include "dsp/BlockOps.h"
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
class FxSlotBank;
class SidechainGraph;
} // namespace engine::fxbank
namespace engine::afs
{
class AnalogFilterSlot;
}

namespace engine::mix
{
using StageAScratch = engine::StageAScratch;
constexpr int kMeters = kTracks + 3; // 16 tracks, send A return, send B return, master
constexpr int kMeterCount = kMeters;
constexpr int kMeterSend = kTracks;
constexpr int kMeterSendB = kTracks + 1;
constexpr int kMeterMaster = kTracks + 2;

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
    std::array<BusInsert*, kTracks> insert{};    // track: source → insert → pan
    std::array<BusInsert*, kRackBuses> rackFx{}; // rack: sum → rackFx → pan
    BusInsert* sendFx = nullptr;                 // Send A: null = Off = return is silence (audio-engine.md)
    BusInsert* sendBFx = nullptr;                // Send B: null = Off = return is silence
    BusInsert* masterFx = nullptr;               // null = pass-through
    BusInsert* xyFx = nullptr; // XY FX hook: Master (targetRack < 0) or Rack 0..15 (ADR-DSP-LIFECYCLE §6.1)
    int xyFxTargetRack = -1;   // -1 = MASTER, 0..kRackBuses-1 = Rack bus
    // SSOT-06: the engine's awake verdict for the XY FX hook (!sleeping || running || engaged; stepMaster sets
    // it). Default true so a Hooks with xyFx set and xyFxAwake untouched (tests, standalone Mixer use) stays
    // awake exactly as before.
    bool xyFxAwake = true;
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
    std::uint8_t sendB = 0;
    // Trailing Pre/Post-Fader tap flags: model::Send defaults false (Post-Fader) and SceneImage propagates it
    // explicitly; RT default stays true so low-level standalone Mixer unit/golden tests constructing StripParams
    // directly stay intact.
    bool preFader = true;
    bool preFaderB = true;

    friend bool operator==(const StripParams&, const StripParams&) = default;
};

struct RackBusParams // per [scene][rack] (Layer 1 RackBus strip)
{
    std::uint8_t volume = 100;
    std::uint8_t send = 0;
    std::int8_t pan = 0;
    bool mute = false;
    bool solo = false;
    std::uint8_t outAssign = 0;
    std::uint8_t sendB = 0;
    // Trailing Pre/Post-Fader tap flags: model::RackBus defaults false (Post-Fader) and SceneImage/EngineSync propagate
    // it.
    bool sendAPreFader = true;
    bool sendBPreFader = true;

    friend bool operator==(const RackBusParams&, const RackBusParams&) = default;
};

// Per block. peak = max |x|, sumSq = Σ x² of the block's 64 frames, per channel; clip bit m = peak of meter m ≥ 1.0.
// Tracks are metered post-fader, the Send A and Send B returns after their faders, the master after the limiter and
// before the trim.
struct MeterBlock
{
    float peak[kMeters][2];
    float sumSq[kMeters][2];
    std::uint32_t clip;
    float rackPeak[kRackBuses][2];
    std::uint16_t rackClip;
};

enum class GlobalParam : std::uint8_t
{
    MasterVolume,      // 0–127, GainLaw (100 = 0 dB)
    SendReturnVolume,  // 0–127, GainLaw (sendTrackVolume, 100 = 0 dB) — Send A
    SendBReturnVolume, // 0–127, GainLaw (sendBReturnVolume, 100 = 0 dB) — Send B
    HeadphoneVolume,   // 0–127, kept for the output router (GainLaw × 0.5)
    SoftLimiter,       // input soft limiter on/off (bSoftLimitter, OQ-13): kept for the sampling input stage
    MasterLimiter,     // master soft limiter on/off (default off)
    OutputTrim         // 0–1023 (MIX-060)
};

// Static soft-knee waveshaper (MIX-021, our design): y = x for |x| ≤ −3 dBFS; above,
// T + (C − T)·tanh((|x| − T)/(C − T)) with T = −3 dBFS and the ceiling C = −0.3 dBFS, from a 257-entry table with
// linear interpolation (no libm per sample). Never exceeds C; continuous with slope 1 at T; per sample, no state.
class SoftLimiter
{
public:
    static constexpr int kTable = 256;    // intervals
    static constexpr float kRange = 8.0f; // tanh argument covered by the table (tanh 8 ≈ 1 − 2e−7)
    SoftLimiter() noexcept;               // builds the table (libm; message thread)
    void process(float* l, float* r, int n) noexcept;
    float threshold() const noexcept { return threshold_; }
    float ceiling() const noexcept { return ceiling_; }
    float shape(float x) const noexcept;                 // one sample (scalar reference of process)
    void processChannel(float* x, int n) const noexcept; // one channel in place (the input stage's per-channel use)

private:
    float threshold_ = 0.0f, ceiling_ = 0.0f, scale_ = 0.0f;
    alignas(16) float table_[kTable + 1]{};
};

// MIX-060 output trim: 0 = mute, 1 = −60 dB, linear in dB to 1023 = 0 dB.
float outputTrimGain(int index1023) noexcept;

class Mixer
{
public:
    Mixer() noexcept;

    void prepare(double sampleRate, int maxBlock); // message thread: settles every ramp at its current target
    void setStrip(int rack, int track, const StripParams&, int frame) noexcept; // ramps start at `frame`
    void setTrackVolume(int rack, int track, std::uint8_t volume, int frame = 0) noexcept;
    void setTrackRackBus(int scene, int track, int rackBus) noexcept; // 1D compat (-1 = direct mainBus)
    int trackRackBus(int scene, int track) const noexcept;
    void setRackBus(int scene, int rack, const RackBusParams&,
                    int frame = 0) noexcept; // maps onto flat rackParams_[rack]
    const RackBusParams& rackBus(int /*scene*/, int rack) const noexcept { return rackBus(rack); }
    const RackBusParams& rackBus(int rack) const noexcept;
    // Per-(rack, track) OutputAssign mirror for BOMB #2 direct-out exclusivity & all-16-rack direct routing.
    static constexpr bool isExclusiveDirectOut(std::uint8_t outAssign) noexcept
    {
        return (outAssign >= 2u && outAssign <= 4u) || (outAssign >= 7u && outAssign <= 12u);
    }
    void setTrackOutput(int rack, int track, std::uint8_t outAssign) noexcept
    {
        if (rack < 0 || rack >= kScenes || track < 0 || track >= kTracks)
            return;
        const auto ri = static_cast<std::size_t>(rack);
        const auto ti = static_cast<std::size_t>(track);
        const std::uint8_t v = outAssign <= 12u ? outAssign : 0u;
        trackOutAssign_[ri][ti] = v;
        if (v != 0u)
        {
            trackOutMask_[ri] = static_cast<std::uint16_t>(trackOutMask_[ri] | (1u << track));
            trackOutRacksMask_ = static_cast<std::uint16_t>(trackOutRacksMask_ | (1u << rack));
        }
        else
        {
            trackOutMask_[ri] = static_cast<std::uint16_t>(trackOutMask_[ri] & ~(1u << track));
            if (trackOutMask_[ri] == 0u)
                trackOutRacksMask_ = static_cast<std::uint16_t>(trackOutRacksMask_ & ~(1u << rack));
        }
    }
    std::uint16_t trackOutRacksMask() const noexcept { return trackOutRacksMask_; }
    std::uint8_t trackOutput(int rack, int track) const noexcept
    {
        return (rack >= 0 && rack < kScenes && track >= 0 && track < kTracks)
                   ? trackOutAssign_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)]
                   : 0u;
    }
    bool isTrackDirectOut(int rack, int track) const noexcept { return isExclusiveDirectOut(trackOutput(rack, track)); }
    // Send A (bus=0) & Send B (bus=1) bus output assignment: 0=Master, 2=Out34, 3=Out56, 4=Out78.
    void setSendOutput(int bus, std::uint8_t outAssign) noexcept
    {
        if (bus < 0 || bus >= 2)
            return;
        const bool ok = outAssign == 0u || (outAssign >= 2u && outAssign <= 4u);
        sendOutAssign_[static_cast<std::size_t>(bus)] = ok ? outAssign : 0u;
    }
    std::uint8_t sendOutput(int bus) const noexcept
    {
        return (bus >= 0 && bus < 2) ? sendOutAssign_[static_cast<std::size_t>(bus)] : 0u;
    }
    void setGlobal(GlobalParam p, float value) noexcept { setGlobal(p, value, 0); }
    void setGlobal(GlobalParam, float value, int frame) noexcept;
    void setPatternMuteSolo(std::uint16_t mute, std::uint16_t solo) noexcept
    {
        setPatternMuteSoloForRack(scene_, mute, solo, 0);
    }
    void setPatternMuteSolo(std::uint16_t mute, std::uint16_t solo, int frame) noexcept
    {
        setPatternMuteSoloForRack(scene_, mute, solo, frame);
    }
    void setPatternMuteSoloForRack(int rack, std::uint16_t mute, std::uint16_t solo, int frame = 0) noexcept;
    void setScene(int scene, int frame) noexcept; // non-destructive focus update for 1D compatibility accessors
    // Volume, pan, send and mute lock slots of a trigger (LockSet = engine::trigger::LockSet): a locked
    // slot overrides the strip's value from `frame`; an unlocked slot reverts to it unless the previous lock said Hold
    // (or Glide: held, not ramped). null = no locks (pads).
    template <class LockSet> void applyLocks(int track, const LockSet* locks, int frame) noexcept
    {
        applyLocks(scene_, track, locks, frame);
    }
    template <class LockSet> void applyLocks(int rack, int track, const LockSet* locks, int frame) noexcept;
    // per-block modulation of a strip value (engine::modulation::ModMatrix track destinations), an offset in
    // the value's index units added to the stored or locked value and clamped to its range (FX-084 law); ramps from
    // frame 0 over MIX-002's lengths. 0 = unmodulated. With `hasOverride`, `override` (index units) replaces the stored
    // or locked value before the offset is added (a touch strip USER item), so it lands on its value on a locked step.
    enum class StripMod : std::uint8_t
    {
        Volume,
        Pan,
        Send,
        SendB
    };
    void setModulation(int track, StripMod which, float offset, bool hasOverride = false,
                       float override = 0.0f) noexcept
    {
        setModulation(scene_, track, which, offset, hasOverride, override);
    }
    void setModulation(int rack, int track, StripMod which, float offset, bool hasOverride = false,
                       float override = 0.0f) noexcept;
    enum class RackMod : std::uint8_t
    {
        Volume,
        Pan,
        SendA,
        SendB
    };
    void setRackModulation(int rack, RackMod which, float offset, bool hasOverride = false,
                           float override = 0.0f) noexcept;
    RackBusParams appliedRackBus(int rack) const noexcept;
    void setSendReturnModulation(int bus, float offset, bool hasOverride = false, float override = 0.0f) noexcept;
    int appliedSendReturn(int bus) const noexcept;
    // Cuts the track at once (tails included, no ramp) for the current block; it fades back in over 128 samples from
    // the next block if it is still audible (audio-engine.md "Hard mute"). For choke / mode changes.
    void hardMute(int track) noexcept { hardMute(scene_, track); }
    void hardMute(int rack, int track) noexcept;

    // The whole mixer for one block: processTracks + processSend + processMaster. Reads b.track[] / b.activeTracks /
    // b.aux, writes b.mainBus, b.sendBus, b.master (and the strips' post-fader signal back into b.track[]). b.sendBus
    // is valid after processTracks only when sendBusUsed() (no track tapped it: not cleared, to save the pass).
    void process(BlockBuffers& b, const Hooks& h) noexcept
    {
        processTracks(b, h);
        processRacks(b, h);
        processSend(b, h);
        processMaster(b, h);
    }
    // Step 9: strips → main / send bus. processTracks = beginTracks, stripTrack for every track, endTracks. The
    // fork-join (plan §7.3) calls the three itself: stripTrack for distinct tracks may run in any order on two threads
    // (each track on one thread; everything it writes is per track), endTracks sums the buses in track order — the
    // result is bit-identical to processTracks whatever the order or the threads.
    void processTracks(BlockBuffers& b, const Hooks& h) noexcept
    {
        beginTracks(b);
        for (int t = 0; t < kTracks; ++t)
            stripTrack(t, b, h);
        endTracks(b);
    }
    void beginTracks(BlockBuffers& b) noexcept;
    // 1D stripTrack (for focused scene / standalone Mixer tests)
    void stripTrack(int track, BlockBuffers& b, const Hooks& h, bool active) noexcept;
    void stripTrack(int track, BlockBuffers& b, const Hooks& h) noexcept
    {
        stripTrack(track, b, h, ((b.activeTracks >> (track & (kTracks - 1))) & 1u) != 0);
    }
    void endTracks(BlockBuffers& b) noexcept;

    // 2D Multi-Rack Stage A entrypoints (disjoint per track in Single-Rack FJ; disjoint per rack in Multi-Rack FJ).
    struct TrackResult
    {
        kernels::StereoMeter meter{};
        bool out = false;       // the post-fader block is valid: summed into the main/rack bus
        bool send = false;      // sendTap holds the track's Send A contribution
        bool sendB = false;     // sendTapB holds the track's Send B contribution
        bool rampsIdle = false; // its 4-lane ramps finished: clear its busyRamps bit
        bool sendBRampIdle = false;
        bool muteSettled = true;
    };
    struct RackTrackSummary
    {
        std::uint16_t renderedTracks = 0;
        std::uint16_t rampsIdleMask = 0;
        std::uint16_t sendBRampsIdleMask = 0;
        std::uint16_t settledMuteMask = 0xFFFFu;
        bool rackHasOut = false;
        bool sendUsed = false;
        bool sendBUsed = false;
        std::uint16_t focusedStripOut = 0;
        std::uint32_t focusedActiveTracks = 0;
    };
    void stripTrackCell(int rack, int track, StereoBlock& blk, StereoBlock& sendTap, StereoBlock* sendTapB,
                        float* gainsScratch, float* muteGainScratch, fxbank::FxSlotBank* fx, afs::AnalogFilterSlot* afs,
                        BusInsert* legacyInsert, bool active, bool ghostKey, TrackResult& res) noexcept;
    void endTracksSingleRack(int rack, BlockBuffers& b) noexcept;
    void recordRackTrackSummary(int rack, const RackTrackSummary& summary, const StereoBlock* rackSendTap,
                                const StereoBlock* rackSendBTap,
                                const std::array<kernels::StereoMeter, kTracks>* focusedMeters) noexcept;
    void endTracksMultiRack(BlockBuffers& b, std::uint16_t workRacksMask) noexcept;
    void setTrackPeak(int rack, int track, float peak) noexcept
    {
        trackPeak_[static_cast<std::size_t>(rack & (kScenes - 1))][static_cast<std::size_t>(track & (kTracks - 1))] =
            peak;
    }
    float trackPeak(int rack, int track) const noexcept
    {
        return (rack >= 0 && rack < kScenes && track >= 0 && track < kTracks)
                   ? trackPeak_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)]
                   : 0.0f;
    }
    std::array<float, kBlockFrames * kernels::kLanes>& trackGainsScratch(int track) noexcept
    {
        return gains_[static_cast<std::size_t>(track & (kTracks - 1))];
    }
    std::array<float, kBlockFrames>& trackMuteScratch(int track) noexcept
    {
        return muteGain_[static_cast<std::size_t>(track & (kTracks - 1))];
    }
    StereoBlock& trackSendTapScratch(int track) noexcept
    {
        return sendTap_[static_cast<std::size_t>(track & (kTracks - 1))];
    }
    StereoBlock& trackSendBTapScratch(int track) noexcept
    {
        return sendBTap_[static_cast<std::size_t>(track & (kTracks - 1))];
    }
    TrackResult& trackResultSlot(int track) noexcept
    {
        return result_[static_cast<std::size_t>(track & (kTracks - 1))];
    }

    void processRacks(BlockBuffers& b, const Hooks& h, parallel::ForkJoin* fj = nullptr) noexcept;
    void processSend(BlockBuffers& b, const Hooks& h) noexcept;   // step 9:  send bus → FX → return
    void processMaster(BlockBuffers& b, const Hooks& h) noexcept; // steps 10–11 (+ trim of step 13)
    void clearRackMeters() noexcept;

    const MeterBlock& meters() const noexcept { return meters_; } // copied into MeterFeed by the engine
    const StripParams& strip(int scene, int track) const noexcept;
    // What the strip plays now: the stored value, the step's lock over it, then the modulation (tests, UI).
    StripParams applied(int track) const noexcept { return effective(scene_, track); }
    StripParams applied(int rack, int track) const noexcept;
    int global(GlobalParam p) const noexcept { return globals_[static_cast<std::size_t>(p)]; }
    // Track t's MUTE MODE is STOP STEPS and it is muted (or not soloed): its sequencer steps do not trigger, its strip
    // sounds.
    bool stepsMuted(int t) const noexcept { return stepsMuted(scene_, t); }
    bool stepsMuted(int rack, int track) const noexcept;
    std::uint16_t audibleMask() const noexcept { return audibleMask(scene_); }
    std::uint16_t audibleMask(int rack) const noexcept;
    std::uint16_t audibleRackMask() const noexcept { return audibleRacks_; }
    std::uint16_t rackOutputMask() const noexcept { return rackOut_; }
    std::uint16_t sceneHasRackBusMask() const noexcept { return sceneHasRackBus_; }
    std::uint16_t unsettledRacksMask() const noexcept { return busyRackTrackMask_; }
    bool hasAnyBusyRampsOrMutes() const noexcept
    {
        return busyRackTrackMask_ != 0u || busyRackRamps_ != 0u || busyRackSendBRamps_ != 0u ||
               unsettledRackMutes_ != 0u || ! returnRamp_.idle() || ! returnBRamp_.idle() || ! masterRamp_.idle() ||
               ! trimRamp_.idle();
    }
    bool rackMuteSettledClosed(int rack) const noexcept
    {
        return rack >= 0 && rack < kRackBuses && ((audibleRacks_ >> rack) & 1u) == 0u &&
               rackMute_[static_cast<std::size_t>(rack)].settled();
    }
    bool rackRampsBusy(int rack) const noexcept
    {
        return rack >= 0 && rack < kRackBuses &&
               (((busyRackRamps_ | busyRackSendBRamps_ | unsettledRackMutes_) >> rack) & 1u) != 0u;
    }
    bool trackRampsBusy(int rack, int track) const noexcept
    {
        if (rack < 0 || rack >= kScenes || track < 0 || track >= kTracks)
            return false;
        const auto ri = static_cast<std::size_t>(rack);
        const auto ti = static_cast<std::size_t>(track);
        return (((busyRamps_[ri] | busySendBRamps_[ri]) >> track) & 1u) != 0u || ((hardCut_[ri] >> track) & 1u) != 0u ||
               ! mute_[ri][ti].settled();
    }
    bool trackVolumeSettledZeroNoSend(int rack, int track) const noexcept
    {
        if (rack < 0 || rack >= kScenes || track < 0 || track >= kTracks)
            return false;
        if (trackRampsBusy(rack, track))
            return false;
        const auto ri = static_cast<std::size_t>(rack);
        const auto ti = static_cast<std::size_t>(track);
        const auto& r = ramps_[ri][ti];
        const auto& fader = r[kernels::Fader];
        if (! fader.idle() || fader.current() != 0.0f || fader.target() != 0.0f)
            return false;
        const auto& sendA = r[kernels::Send];
        const auto& sendB = sendBRamps_[ri][ti];
        if (sendA.current() != 0.0f || sendA.target() != 0.0f || sendB.current() != 0.0f || sendB.target() != 0.0f)
            return false;
        return true;
    }
    // bit t = track t's block in BlockBuffers::track holds its post-fader, post-pan signal this block
    // (the assign feed of the output router; a silent or fully muted track is not set). Valid after processTracks.
    std::uint16_t stripOutputMask() const noexcept { return stripOut_; }
    std::uint32_t gatesRevision() const noexcept { return gatesRevision_; }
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
    const StereoBlock& sendBReturn() const noexcept { return returnB_; }
    bool sendReturnActive() const noexcept { return returnActive_; }
    bool sendBReturnActive() const noexcept { return returnBActive_; }
    bool sendBusUsed() const noexcept { return sendUsed_; }
    bool sendBusBUsed() const noexcept { return sendBUsed_; }
    bool sendASleeping() const noexcept { return sendASleeping_; }
    bool sendBSleeping() const noexcept { return sendBSleeping_; }
    bool masterFxSleeping() const noexcept { return masterFxSleeping_; }
    // SSOT-06: the master carried no audio for the XY FX this block — it slept, or the XY hook was the only
    // reason it stayed awake. The engine feeds this back as the XY FX's bus-sleep signal, so the master's
    // XY-induced awakeness never resets the XY FX's own idle drain.
    bool masterIdleForXy() const noexcept { return masterIdleForXy_; }
    bool rackIdleForXy(int rack) const noexcept
    {
        return rack < 0 || rack >= kRackBuses || ((rackIdleForXyMask_ >> rack) & 1u) != 0u;
    }
    dsp::DspLifecycleState sendALifecycleState(bool hasFx) const noexcept
    {
        if (! hasFx)
            return dsp::DspLifecycleState::Off;
        if (sendASleeping_)
            return dsp::DspLifecycleState::Sleeping;
        if (sendAIdleBlocks_ > 0)
            return dsp::DspLifecycleState::Draining;
        return dsp::DspLifecycleState::Active;
    }
    dsp::DspLifecycleState sendBLifecycleState(bool hasFx) const noexcept
    {
        if (! hasFx)
            return dsp::DspLifecycleState::Off;
        if (sendBSleeping_)
            return dsp::DspLifecycleState::Sleeping;
        if (sendBIdleBlocks_ > 0)
            return dsp::DspLifecycleState::Draining;
        return dsp::DspLifecycleState::Active;
    }
    dsp::DspLifecycleState masterLifecycleState() const noexcept
    {
        if (! masterActive_ || masterFxSleeping_)
            return dsp::DspLifecycleState::Sleeping;
        if (masterFxIdleBlocks_ > 0)
            return dsp::DspLifecycleState::Draining;
        return dsp::DspLifecycleState::Active;
    }

private:
    struct LockState
    {
        std::uint8_t mask = 0, hold = 0; // bits: 0 volume, 1 pan, 2 send, 3 mute
        float volume = 0, pan = 0, send = 0;
        bool mute = false;
    };
    void stripTrackCellImpl(int rack, int track, StereoBlock& blk, StereoBlock& sendTap, StereoBlock* sendTapB,
                            float* gainsScratch, float* muteGainScratch, fxbank::FxSlotBank* fx,
                            afs::AnalogFilterSlot* afs, BusInsert* legacyInsert, bool active, bool ghostKey,
                            bool rackAudible, TrackResult& res) noexcept;
    void applyLockValues(int rack, int track, std::uint8_t mask, std::uint8_t hold, const float* values,
                         int frame) noexcept;
    void retarget(int rack, int track, int frame) noexcept;
    void retargetRack(int rack, int frame) noexcept;
    void updateGates(int rack, int frame) noexcept;
    void updateRackGates(int frame) noexcept;
    void updateBusyRackTrackBit(int rack) noexcept;
    StripParams effective(int rack, int track) const noexcept;
    RackBusParams effectiveRack(int rack) const noexcept;
    int effectiveSendReturn(int bus) const noexcept;
    bool finishLanes(int rack, int track,
                     const float* acc) noexcept; // true = every lane of the track is idle afterwards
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

    std::array<std::array<StripParams, kTracks>, kScenes> params_{};
    std::array<std::array<LockState, kTracks>, kScenes> locks_{};
    std::array<std::array<std::array<float, 4>, kTracks>, kScenes> mod_{};      // StripMod offsets (index units)
    std::array<std::array<std::array<float, 4>, kTracks>, kScenes> override_{}; // StripMod overrides (index units)
    std::array<std::array<std::uint8_t, kTracks>, kScenes> overridden_{};       // bit w = StripMod w has override
    int scene_ = 0;

    // 2D Strip state across [kScenes][kTracks]: compact ramps (~20 KB) + mutes (~5 KB) without 256 KB per-cell scratch.
    std::array<std::array<std::array<GainRamp, kernels::kLanes>, kTracks>, kScenes> ramps_{};
    std::array<std::array<GainRamp, kTracks>, kScenes> sendBRamps_{};
    std::array<std::uint16_t, kScenes> busyRamps_{};
    std::array<std::uint16_t, kScenes> busySendBRamps_{};
    std::array<std::array<MuteRamp, kTracks>, kScenes> mute_{};
    std::array<std::uint16_t, kScenes> audible_{};
    std::array<std::uint16_t, kScenes> patternMute_{};
    std::array<std::uint16_t, kScenes> patternSolo_{};
    std::array<std::uint16_t, kScenes> hardCut_{};
    std::array<std::uint16_t, kScenes> stepMuted_{};
    std::array<std::uint16_t, kScenes> unsettledMutes_{};
    std::uint16_t busyRackTrackMask_ = 0;

    // Flat global RackBus strips (16 project Racks; legacy trackRackBus_ retained only for 1D tests).
    std::array<std::array<std::int8_t, kTracks>, kScenes> trackRackBus_{};
    std::array<std::array<std::uint8_t, kTracks>, kScenes> trackOutAssign_{};
    std::array<std::uint16_t, kScenes> trackOutMask_{};
    std::uint16_t trackOutRacksMask_ = 0;
    std::array<std::uint8_t, 2> sendOutAssign_{};
    std::uint16_t sceneHasRackBus_ = 0;
    std::array<RackBusParams, kRackBuses> rackParams_{};
    std::array<std::array<float, 4>, kRackBuses> rackMod_{};      // RackMod offsets (index units)
    std::array<std::array<float, 4>, kRackBuses> rackOverride_{}; // RackMod overrides (index units)
    std::array<std::uint8_t, kRackBuses> rackOverridden_{};       // bit w = RackMod w has override
    std::array<std::array<GainRamp, kernels::kLanes>, kRackBuses> rackRamps_{};
    std::array<GainRamp, kRackBuses> rackSendBRamps_{};
    std::uint32_t busyRackRamps_ = 0;
    std::uint32_t busyRackSendBRamps_ = 0;
    std::array<MuteRamp, kRackBuses> rackMute_{};
    std::uint16_t audibleRacks_ = 0xFFFF;
    std::uint16_t unsettledRackMutes_ = 0;
    std::uint16_t rackOut_ = 0;
    std::array<TrackResult, kRackBuses> rackResult_{};

    // Buses.
    std::array<int, 7> globals_{100, 100, 100, 100, 0, 0, 1023};
    std::array<float, 2> sendMod_{};      // Send A / Send B return modulation offsets (index units)
    std::array<float, 2> sendOverride_{}; // Send A / Send B return modulation overrides (index units)
    std::uint8_t sendOverridden_ = 0;     // bit b = send return bus b has override
    GainRamp returnRamp_, returnBRamp_, masterRamp_, trimRamp_;
    SoftLimiter limiter_;
    StereoBlock return_{}, returnB_{};
    bool returnActive_ = false;
    bool returnBActive_ = false;
    bool masterActive_ = true;
    bool sendUsed_ = false;  // the Send A bus holds this block's taps (else its content is stale)
    bool sendBUsed_ = false; // the Send B bus holds this block's taps
    int sendAIdleBlocks_ = 0;
    bool sendASleeping_ = false;
    const BusInsert* lastSendAFx_ = nullptr;
    int sendBIdleBlocks_ = 0;
    bool sendBSleeping_ = false;
    const BusInsert* lastSendBFx_ = nullptr;
    int masterFxIdleBlocks_ = 0;
    bool masterFxSleeping_ = false;
    const BusInsert* lastMasterFx_ = nullptr;
    bool masterIdleForXy_ = false;              // SSOT-06: set by processMaster, read by Engine::stepMaster
    std::uint16_t rackIdleForXyMask_ = 0xFFFFu; // SSOT-06: per-rack non-XY idle verdict, set by processRacks
    std::uint16_t stripOut_ = 0;                // tracks whose post-fader block is valid (focused rack)
    const float* monitorL_ = nullptr;           // input monitor (step 11)
    const float* monitorR_ = nullptr;
    fxbank::SidechainGraph* sidechain_ = nullptr;
    bool trimInMaster_ = true; // false = the output stage trims

    MeterBlock meters_{};
    bool metersDirty_ = true;
    bool rackMetersDirty_ = true;
    bool mainBusDirty_ = true;
    const BlockBuffers* lastMainBusBuffers_ = nullptr;
    std::uint32_t gatesRevision_ = 0;
    std::array<TrackResult, kTracks> result_{};
    std::array<std::array<float, kBlockFrames * kernels::kLanes>, kTracks> gains_{}; // L2 compact 1D scratch
    std::array<std::array<float, kBlockFrames>, kTracks> muteGain_{};
    std::array<StereoBlock, kTracks> sendTap_{};  // per track: send A contribution (single-rack FJ)
    std::array<StereoBlock, kTracks> sendBTap_{}; // per track: send B contribution (single-rack FJ)
    std::array<StereoBlock, kRackBuses> rackTrackSendTap_{};
    std::array<StereoBlock, kRackBuses> rackTrackSendBTap_{};
    std::array<RackTrackSummary, kRackBuses> rackTrackSummary_{};
    std::array<std::array<float, kTracks>, kScenes> trackPeak_{};
    alignas(16) float busGain_[kBlockFrames]{};
    alignas(16) float busGain2_[kBlockFrames]{};
    alignas(16) float rackGains_[kRackBuses][kernels::kLanes * kBlockFrames]{};
    alignas(16) float rackMuteGain_[kRackBuses][kBlockFrames]{};
    std::array<StereoBlock, kRackBuses> rackSendTap_{};
    std::array<StereoBlock, kRackBuses> rackSendBTap_{};
};

template <class LockSet> void Mixer::applyLocks(int rack, int track, const LockSet* locks, int frame) noexcept
{
    if (rack < 0 || rack >= kScenes || track < 0 || track >= kTracks)
        return;
    static constexpr int kSlots[4] = {kLockVolume, kLockPan, kLockSend, kLockMute};
    std::uint8_t mask = 0, hold = 0;
    float values[4]{};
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
    applyLockValues(rack, track, mask, hold, values, frame);
}
} // namespace engine::mix
