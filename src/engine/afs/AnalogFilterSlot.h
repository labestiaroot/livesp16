// The analog filter slot (AFS-001…012; ported from v1 engine/afs/AnalogFilterSlot without the digital model: the
// filter is the unit's own analog Dave Smith board, or any filter wired to an interface's send / return):
//
// One instance, a member of engine::Engine, at one point of the signal path:
//   Master       after the master (step 11: master fader, limiter, meter): MASTER → ANALOG FILTER → MAIN OUT
//   TrackPreFx   track t: source → AFS → FX1 → FX2 → pan (INSERT ORDER PRE FX)
//   TrackPostFx  track t: source → FX1 → FX2 → AFS → pan (INSERT ORDER POST FX: the return replaces the track's path)
// Track points are reached through a wrapper around the mixer's insert hook of that track (wrapHooks): pre point → the
// FX bank's insert → post point, one virtual call per block. While ACTIVE on a track, the track renders even when its
// source is silent (keepAliveMask: the return of the loop still sounds).
//
// With ACTIVE on: drive gain 1 + 3·(i/1023)² with a 100-sample linear ramp (F107) → OVER detector (the drive output's
// peak above +5.1 dBFS, held 0.5 s) → the loop: the driven signal goes to the FilterSend output port, the slot's output
// is the return (engine inputs kInReturnL/R, one block late like every engine input). On the unit FilterSend is the
// second AK4452's send & return PCM (hw:ak4452audio,1) through the DSF board; on a computer the interface pairs
// AFS SEND / AFS RETURN. Without both ports the slot passes the driven signal through (no filter to send to; no digital model).
// The unit's board has no insert of its own after the MAIN DAC in normal use: MASTER goes round the loop like a track
// (unit-tested 160f075; the select line stays in its send / return position, platform/imx6/audio/AnalogLoop.h). Its
// return arrives phase-inverted (livesp16 RED-01): prepare's invertReturn turns it back.
// ACTIVE off bypasses every stage, except the DRIVE gain, which stays on the master output as on the reference (F107;
// unity at DRIVE 0, so bit-transparent there).
//
// A change of the point, ACTIVE or the loop's presence dips the signal 128 samples down and 128 up (AFS-006, F187),
// at every path the change touches (the old and the new point); the switch happens at the block boundary where the gain
// reached 0. A switch to the loop fades the send in over 128 samples, so its return starts from silence.
//
// Clickless primed crossfade (the unit: AudioTopology::analogLoopLatencyFrames > 0, the loop's measured round-trip lag,
// 804 frames on the Prophet-6 board): an ACTIVE toggle at the same point with the loop present in both states does not
// dip. ACTIVE on: Prime for ceil((lag + 64 + 128) / 64) blocks (16 at 804: the lag, the engine's one-block input
// latency of the return and the send's fade-in; the output stays the dry signal, the FilterSend carries the driven
// signal faded in over 128 samples, so the loop fills with program), then CrossfadeIn over 256 samples
// (out = dry·(1−a) + wet·a, wet = the return, inverted when invertReturn). ACTIVE off: CrossfadeOut over 256 samples
// (out = wet·(1−a) + dry·a) while the send fades to 0 over 128 samples (no DC step into the resonant filter); the send
// stops when both ramps end. Re-toggles mid-transition reverse from the gains reached (ON during CrossfadeOut primes
// again while the wet part fades out; OFF during Prime fades the send out, the output stays dry). On MASTER dry is the
// driven master (one drive per block at the point); on a track point dry is the undriven track, the send carries it
// driven at the block's drive gain, and the master's drive gain blends from DRIVE to unity with the wet weight, so the
// end states match the steady ones exactly. Lag 0 (computers, tests), a point change or the loop coming / going keeps
// the dip. The ramps are computed once per block in beginBlock (fixed buffers, no allocation, no locks).
//
// Minimal-Delay Contract (Decision D2 = Option A, PR-E1D-1):
//   - Return-replaces-path: at the active point (Master / Rack / Track), the external loop return replaces the slot's
//     signal in place; no forced Track-route Plugin Delay Compensation (PDC) delay lines are inserted on sibling tracks
//     or buses, avoiding comb-filtering with Send A/B returns and deterministic N-1 sidechain keys.
//   - Primed crossfade: Prime = ceil((lag + 64 + 128) / 64) blocks (16 blocks at 804-frame Prophet-6 board lag),
//     followed by 256-sample linear CrossfadeIn/CrossfadeOut while FilterSend fades over 128 samples.
//   - AFS-006 dip: route changes, loop attach/detach, or lag == 0 apply a 128-sample down / 128-sample up dip across
//     every touched path (old and new), switching at the zero-gain block boundary.
//   - Keep-alive & culling override: keepAliveMask() / keepAliveRacksMask() stay asserted while looping, crossfading
//     (Prime/In/Out), or dipping, overriding Engine volZeroCulled so the analog return tail and ramps never stall.
//
// Latency (AFS-005): ping() mutes the send for 2176 frames (the loop empties of program), sends a −20 dBFS click (an
// 8-sample Hann burst) and captures 4096 frames of the return; the lag of the cross-correlation maximum (computed in
// 512-lag slices per block) is measuredLatency() in frames (the engine's 64-frame input block included; −1 = failed).
//
// Threads: prepare() on the message thread (allocates nothing); the rest on the audio thread (processAt of a track
// point on the fork-join worker that renders that track), except the atomics read by overLevel(), measuredLatency(),
// pingCount() and loopAvailable().
#pragma once

#include "engine/Block.h"
#include "engine/BlockBuffers.h"
#include "engine/mix/Mixer.h"
#include "model/Enums.h"

#include <array>
#include <atomic>
#include <cstdint>

namespace engine::afs
{
enum class Route : std::uint8_t { Master, TrackPreFx, TrackPostFx, RackPreFx, RackPostFx };

// The slot's settings of the project (model::AfsSettings, resolved: scene/SceneImage.cpp afsConfigOf).
struct AfsConfig
{
    bool active = false;
    std::int8_t track = -1; // -1 = MASTER (or Rack when targetKind == Rack), else the 0-based track
    bool postFx = false;    // INSERT ORDER POST FX (tracks / racks)
    model::AfsTargetKind targetKind = model::AfsTargetKind::Master;
    std::int8_t targetRack = 0; // 0..kRacks-1
    friend bool operator== (const AfsConfig&, const AfsConfig&) = default;
};
using FilterConfig = AfsConfig;

// The drive law (F107): 1 + 3·(i/1023)².
inline float driveGain(int index1023) noexcept
{
    const float x = static_cast<float>(index1023 < 0 ? 0 : (index1023 > 1023 ? 1023 : index1023)) / 1023.0f;
    return 1.0f + 3.0f * (x * x);
}
constexpr float kOverThreshold = 1.7988709f; // +5.1 dBFS on the drive output (AFS-011 [OBS])
constexpr int kDipSamples = 128;             // AFS-006
constexpr int kCrossfadeSamples = 256;       // the primed ACTIVE crossfade (analog loop with a known lag)

// The send / return loop and its latency measurement.
class ExternalLoop
{
public:
    static constexpr int kPingFrames = 4096;
    static constexpr int kFlushFrames = 2048 + 2 * kBlockFrames; // the longest loop the measurement accepts, emptied
    static constexpr int kSendFade = 128;
    static constexpr int kClickLength = 8;
    static constexpr int kLagsPerBlock = 512;

    void prepare() noexcept; // settled: no fade-in
    void reset() noexcept;   // the send fades in from silence; a running measurement fails
    void setInvertReturn(bool invert) noexcept { invertReturn_ = invert; } // RED-01: Prophet-6 return arrives inverted 180 deg
    bool invertReturn() const noexcept { return invertReturn_; }
    // l / r: the driven signal in, the return out (silence when there is no return this block).
    void process(float* l, float* r) noexcept;
    void setReturn(const float* l, const float* r) noexcept // this block's return (null = none); re-arms the tick
    {
        retL_ = l;
        retR_ = r;
        ticked_ = false;
    }
    const float* sendL() const noexcept { return send_.l; }
    const float* sendR() const noexcept { return send_.r; }
    void scaleSend(const float* gain) noexcept; // this block's send *= gain[i] (the slot's crossfade send ramp)
    void startPing() noexcept;
    void failPing() noexcept;
    bool pinging() const noexcept { return ping_ != Ping::Idle; }
    void advance() noexcept; // once per block (process() calls it): the measurement keeps time / captures / analyses
    int measuredLatency() const noexcept { return latency_.load(std::memory_order_acquire); } // −1 failed, 0 none
    std::uint32_t pingCount() const noexcept { return pings_.load(std::memory_order_acquire); }

    // The cross-correlation lag of `click` in `captured` over [fromLag, toLag) into bestValue / bestLag.
    static void correlate(const float* captured, int n, const float* click, int clickLen, int fromLag, int toLag,
                          float& bestValue, int& bestLag) noexcept;
    static const float* click() noexcept;

private:
    enum class Ping : std::uint8_t { Idle, Flush, Capture, Analyse };
    void finishAnalysis() noexcept;
    StereoBlock send_ {};
    const float* retL_ = nullptr;
    const float* retR_ = nullptr;
    Ping ping_ = Ping::Idle;
    int flushed_ = 0, captured_ = 0, nextLag_ = 0, bestLag_ = -1, sendRamp_ = 0;
    float best_ = 0.0f;
    bool clickSent_ = false, ticked_ = false, invertReturn_ = false;
    alignas(16) float capture_[kPingFrames] {};
    std::atomic<int> latency_ {0};
    std::atomic<std::uint32_t> pings_ {0};
};

class AnalogFilterSlot
{
public:
    AnalogFilterSlot() noexcept;

    // ---- message thread ----
    // The configuration settles at once, the drive at its target. invertReturn: the loop's return arrives
    // phase-inverted (the unit's board).
    void prepare(double sampleRate, bool invertReturn = false) noexcept;
    void setInvertReturn(bool invert) noexcept { loop_.setInvertReturn(invert); }
    bool invertReturn() const noexcept { return loop_.invertReturn(); }
    // The loop's round-trip lag in frames (AudioTopology::analogLoopLatencyFrames): > 0 enables the primed crossfade.
    void setLoopLatencyFrames(int frames) noexcept;
    // Lock-free reads (any thread).
    float overLevel() const noexcept { return overLevel_.load(std::memory_order_relaxed); } // the drive out's held peak
    bool over() const noexcept { return overLevel() >= kOverThreshold; }                      // the OVER lamp
    int measuredLatency() const noexcept { return loop_.measuredLatency(); }
    std::uint32_t pingCount() const noexcept { return loop_.pingCount(); }
    bool loopAvailable() const noexcept { return loopSeen_.load(std::memory_order_relaxed); } // send + return present

    // ---- audio thread ----
    void setConfig(const AfsConfig& c) noexcept; // settings (with the AFS-006 dip or 256-sample crossfade on change)
    void setTarget(model::AfsTargetKind kind, int targetRack, int targetTrack, bool active,
                   bool postFx = false) noexcept;
    void setDrive(int index1023) noexcept;       // the DRIVE pot (F107 ramp)
    void ping() noexcept;                        // measure the loop's latency now (fails when the loop does not run)

    // Block, in this order: beginBlock before the tracks (the ports of this block: the FilterSend output present, the
    // return inputs or null); keepAliveMask and wrapHooks after FxSlotBank::fillHooks; processMaster after step 11;
    // routeOutputs after the output stage wrote the ports; endBlock last.
    void beginBlock(bool sendPort, const float* returnL, const float* returnR) noexcept;
    std::uint32_t keepAliveMask() const noexcept;
    std::uint16_t keepAliveMask(int rack) const noexcept;
    std::uint16_t keepAliveRacksMask() const noexcept;
    bool keepAliveMaster() const noexcept;
    void wrapHooks(mix::Hooks& h) noexcept { wrapHooks(h, 0); }
    void wrapHooks(mix::Hooks& h, int rack) noexcept;
    void processAt(Route route, int track, float* l, float* r) noexcept { processAt(route, 0, track, l, r); }
    void processAt(Route, int rack, int track, float* l, float* r) noexcept; // called at the matching point
    void processRack(int rack, bool postFx, float* l, float* r) noexcept
    {
        processAt(postFx ? Route::RackPostFx : Route::RackPreFx, rack, -1, l, r);
    }
    void processMaster(BlockBuffers& b) noexcept { processAt(Route::Master, 0, -1, b.master.l, b.master.r); }
    void routeOutputs(BlockBuffers& b) const noexcept; // the FilterSend port while the loop runs
    void endBlock() noexcept;

    static constexpr int primeBlocksForLatency(int latencyFrames) noexcept
    {
        return (latencyFrames + kBlockFrames + ExternalLoop::kSendFade + kBlockFrames - 1) / kBlockFrames;
    }

    // ---- inspection (tests) ----
    Route route() const noexcept { return cur_.route; }
    model::AfsTargetKind targetKind() const noexcept { return cur_.kind; }
    int targetRack() const noexcept { return cur_.rack; }
    int targetTrack() const noexcept { return cur_.track; }
    int track() const noexcept { return cur_.track; } // -1 on Master / Rack
    bool active() const noexcept { return cur_.active; }
    bool looping() const noexcept { return cur_.active && cur_.loop; } // the loop is in use (else the signal passes)
    bool dipping() const noexcept { return phase_ != Dip::None; }
    bool dipActive() const noexcept { return phase_ != Dip::None || dipBlock_; }
    float dipGain() const noexcept { return static_cast<float>(count_) * (1.0f / kDipSamples); }
    bool crossfading() const noexcept { return xf_ != Xfade::None; } // a primed ACTIVE crossfade is under way
    bool priming() const noexcept { return xf_ == Xfade::Prime; }
    bool needsHook() const noexcept
    {
        return cur_.active || phase_ != Dip::None || dipBlock_ || xf_ != Xfade::None || xfBlock_ || pingPending_;
    }
    bool pingPending() const noexcept { return pingPending_; }
    float wetGain() const noexcept { return static_cast<float>(mix_) * (1.0f / kCrossfadeSamples); }
    int loopLatencyFrames() const noexcept { return loopLatencyFrames_; }
    ExternalLoop& loop() noexcept { return loop_; }

private:
    struct Point
    {
        model::AfsTargetKind kind = model::AfsTargetKind::Master;
        Route route = Route::Master;
        std::int8_t rack = 0;
        std::int8_t track = -1;
        bool active = false;
        bool loop = false; // the loop in use (both ports present), else pass-through
        bool samePoint(const Point& o) const noexcept
        {
            return kind == o.kind && route == o.route && rack == o.rack && track == o.track;
        }
        friend bool operator== (const Point&, const Point&) = default;
    };
    enum class Dip : std::uint8_t { None, Down, Up };
    // The primed ACTIVE crossfade: Prime (wet weight → 0, send → 1, the loop fills), In (wet → 1, send → 1), Out (wet →
    // 0, send → 0). It ends at the block boundary after its ramps reached their ends: then cur_ = target_.
    enum class Xfade : std::uint8_t { None, Prime, In, Out };

    class TrackHook final : public mix::BusInsert
    {
    public:
        void process(float* l, float* r) noexcept override;
        AnalogFilterSlot* slot = nullptr;
        mix::BusInsert* inner = nullptr;
        int rack = 0;
        int track = 0;
    };

    Point wanted() const noexcept; // the point the settings and the ports ask for
    void request() noexcept;       // compare wanted() with the target; start or extend the dip
    void addDipPath(const Point& p) noexcept;
    void clearDipPaths() noexcept;
    void switchPoint() noexcept;
    bool crossfades(const Point& w) const noexcept; // a same-point ACTIVE toggle with a live loop and a known lag
    void steer(bool on) noexcept;                   // start or reverse the primed crossfade toward ACTIVE `on`
    void cancelCrossfade() noexcept;
    void crossfadeCurves() noexcept;                // beginBlock: this block's send and wet ramps
    void crossfade(Route route, float* l, float* r) noexcept; // at the point while xfBlock_
    void driveBlend(float* l, float* r) noexcept;   // master drive gain blended to unity by the wet weight (tracks)
    void run(float* l, float* r) noexcept;   // drive → OVER → loop, at the current point
    void drive(float* l, float* r) noexcept; // the drive gain and its ramp
    void meterOver(const float* l, const float* r) noexcept;
    void applyDip(float* l, float* r) const noexcept;

    ExternalLoop loop_;
    std::array<std::array<TrackHook, kTracks>, base::kRacks> hooks_ {};
    AfsConfig config_ {};
    bool sendPort_ = false, returnPort_ = false;
    std::atomic<bool> loopSeen_ {false};

    Point cur_ {}, target_ {};
    Dip phase_ = Dip::None;
    int count_ = kDipSamples;    // gain = count / 128
    std::array<std::uint16_t, base::kRacks> dipTrackPaths_ {};
    std::uint16_t dipRackPaths_ = 0;
    bool dipMasterPath_ = false;
    alignas(16) float dipGain_[kBlockFrames] {};
    bool dipBlock_ = false; // this block's dip gain is not all 1

    int loopLatencyFrames_ = 0; // 0: ACTIVE toggles dip (AFS-006)
    Xfade xf_ = Xfade::None;
    int primeLeft_ = 0;       // Prime blocks still to run
    int mix_ = 0;             // wet weight = mix / 256
    int sendLevel_ = 0;       // send gain = level / 128
    bool xfBlock_ = false;    // this block runs the crossfade (its curves are valid)
    bool sendFull_ = true;    // this block's send gain is all 1
    bool wetZero_ = true;     // this block's wet weight is all 0
    bool wetFull_ = false;    // this block's wet weight is all 1
    alignas(16) float sendGain_[kBlockFrames] {};
    alignas(16) float mixGain_[kBlockFrames] {};
    StereoBlock dry_ {}; // the dry signal of the crossfade at the point

    float driveCur_ = 1.0f, driveStep_ = 0.0f, driveTarget_ = 1.0f;
    int drive_ = 0, driveLeft_ = 0;
    alignas(16) float driveGain_[kBlockFrames] {};
    float overPeak_ = 0.0f;
    int overHold_ = 0, overHoldSamples_ = 22050;
    std::atomic<float> overLevel_ {0.0f};
    static constexpr int kMaxPingPendingBlocks = 64; // ~93 ms bounded wait for dip/xfade settle
    bool pingPending_ = false;
    int pingPendingBlocks_ = 0;
    bool sent_ = false, visited_ = false, driveRan_ = false, overRan_ = false;
};
} // namespace engine::afs
