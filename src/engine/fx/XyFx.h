// XY FX: live X/Y performance effect on Master (pre-masterRamp_ & pre-AFS, ADR-DSP-LIFECYCLE §6.1) or alt output.
//
// Hybrid On-Demand Memory Contract (ADR-DSP-LIFECYCLE §6.2):
//   - Category A (Stateless / Self-Contained): GATE, NOISE SWEEP, SYNTH SWEEP, FILTER, DISTORTION, CHORUS,
//     FLANGER, PHASER, LO-FI, FREQ SHIFTER, RESONATOR, ECHO OUT, PING-PONG -> 0 B history ring, 0 ring writes.
//   - Category B (History XY FX): LOOPER, BEAT REPEAT, TAPE STOP, SPIRAL -> 2.0 s stereo lookback ring
//     (44100 * 2 * 4B * 2ch = 705,600 B ~ 705 KB at 44.1 kHz) allocated off-RT via makeHistoryRing(), installed
//     on RT via installHistoryRing() (0 RT allocs), retired via RetireQueue (>= 2 blocks grace), and PAUSED
//     (0 ring writes) whenever the target bus is in SLEEPING.
#pragma once

#include "base/IntMath.h"
#include "base/Limits.h"
#include "base/XyTracks.h"
#include "base/rt/RetireQueue.h"
#include "dsp/BlockOps.h"
#include "engine/BlockContext.h"
#include "engine/fx/XyOwn.h"
#include "engine/mix/Mixer.h"
#include "fx/FxProcessor.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace fx
{
class EffectRegistry;
}

namespace engine::fxbank
{
struct XyFxEffect
{
    std::string_view id, label;
    std::int8_t kx, ky;
    bool fullWet, looper = false;
    std::string_view second{};
    XyOwn own = XyOwn::None;
};
inline constexpr int kXyKnobs = 2 * base::kKnobs;
inline constexpr int kXyAxisOff = -2;
inline constexpr int kLooperLength = 0, kLooperDirection = 1, kLooperSpeed = 2;

inline constexpr XyFxEffect kXyFxEffects[] = {
    {"filter", "FILTER", 0, 2, true},
    {"delayBus", "DELAY", 0, 1, false},
    {"reverb", "REVERB", 2, 3, false},
    {"flanger", "FLANGER", 3, 4, true},
    {"phaser", "PHASER", 3, 4, true},
    {"lofi", "LO-FI", 1, 2, true},
    {"distortion", "DISTORTION", 0, 2, true},
    {"chorus", "CHORUS", 0, 1, true},
    {"vpitch", "VINTAGE PITCH", 0, 3, true},
    {"looper", "LOOPER", kLooperLength, kLooperDirection, false, true},
    {"filter", "FILTER / REVERB", 0, 11, true, false, "reverb"},
    {"filter", "FILTER / DELAY", 0, 6, true, false, "delayBus"},
    {"noiseSweep", "NOISE SWEEP", 0, 1, false, false, {}, XyOwn::NoiseSweep},
    {"synth", "SYNTH SWEEP", 0, 1, false, false, {}, XyOwn::Synth},
    {"repeat", "BEAT REPEAT", 0, 1, false, false, {}, XyOwn::Repeat},
    {"gate", "GATE", 0, 1, false, false, {}, XyOwn::Gate},
    {"tapeStop", "TAPE STOP", 0, 1, false, false, {}, XyOwn::TapeStop},
    {"echoOut", "ECHO OUT", 0, 1, false, false, {}, XyOwn::EchoOut},
    {"spiral", "SPIRAL", 0, 1, false, false, {}, XyOwn::Spiral},
    {"pingPong", "PING-PONG", 0, 1, false, false, {}, XyOwn::PingPong},
    {"freqshift", "FREQ SHIFTER", 0, 1, true},
    {"resonator", "RESONATOR", 0, 2, true},
};
inline constexpr int kXyFxCount = static_cast<int>(std::size(kXyFxEffects));

inline constexpr int xyIndexOf(std::string_view label) noexcept
{
    for (int i = 0; i < kXyFxCount; ++i)
        if (kXyFxEffects[i].label == label)
            return i;
    return -1;
}

inline constexpr bool xyUsesHistoryRing(int effectIndex) noexcept
{
    if (effectIndex < 0 || effectIndex >= kXyFxCount)
        return false;
    const auto& e = kXyFxEffects[effectIndex];
    return e.looper || e.own == XyOwn::Repeat || e.own == XyOwn::TapeStop || e.own == XyOwn::Spiral;
}

inline constexpr bool xyUsesEchoTank(int effectIndex) noexcept
{
    if (effectIndex < 0 || effectIndex >= kXyFxCount)
        return false;
    const auto own = kXyFxEffects[effectIndex].own;
    return own == XyOwn::EchoOut || own == XyOwn::Spiral || own == XyOwn::PingPong;
}

inline constexpr float kXyReleaseMaxMs = 4000.0f;
inline constexpr float kLooperDefaultLength = 0.4f;
inline constexpr double kLooperBeats[] = {0.125, 0.25, 0.5, 1, 2, 4, 8, 16};
inline constexpr std::string_view kLooperLabels[] = {"1/32", "1/16", "1/8", "1/4", "1/2", "1 BAR", "2 BARS", "4 BARS"};
inline constexpr int kLooperSteps = static_cast<int>(std::size(kLooperBeats));
inline constexpr double kHistorySeconds = 2.0; // 44100 * 2 * 4 * 2 = 705,600 B (~705 KB)

inline constexpr int looperStep(float x) noexcept
{
    if (! (x >= 0.0f))
        return 0;
    if (x >= 1.0f)
        return kLooperSteps - 1;
    const int i = static_cast<int>(x * static_cast<float>(kLooperSteps));
    return i < 0 ? 0 : (i >= kLooperSteps ? kLooperSteps - 1 : i);
}
inline constexpr bool looperReverse(float v) noexcept
{
    return v >= 0.5f;
}
inline constexpr float looperSpeed(float y) noexcept
{
    if (y > 0.47f && y < 0.53f)
        return 1.0f;
    return y < 0.5f ? -2.0f + 3.0f * (y / 0.47f > 1.0f ? 1.0f : y / 0.47f)
                    : 1.0f + ((y - 0.53f) / 0.47f > 1.0f ? 1.0f : (y - 0.53f) / 0.47f);
}

enum class XyField : std::uint8_t
{
    Effect,
    X,
    Y,
    Touch,
    Hold,
    Mix,
    XParam,
    YParam,
    Strip,
    StripTouch,
    Release,
    Option,
    Reverse,
    Output,
    Limiter,
    Tracks,
    Latch,
    Bypass,
    TargetRack,
    Count
};

struct XyHistoryRing
{
    std::vector<float> l; // rt-ok: allocated off-RT
    std::vector<float> r; // rt-ok: allocated off-RT
    std::size_t frames = 0;

    std::size_t bytes() const noexcept { return (l.size() + r.size()) * sizeof(float); }
};

class XyFx final : public mix::BusInsert
{
public:
    static constexpr double kFadeSeconds = 0.010, kNudgeSeconds = 0.6;
    static constexpr int kOptions = 16;

    XyFx() = default;
    ~XyFx() override;
    XyFx(const XyFx&) = delete;
    XyFx& operator=(const XyFx&) = delete;

    // Message thread.
    void build(const ::fx::EffectRegistry& registry, ::fx::Instances instances = ::fx::Instances::AllTypes);
    bool prepare(double sampleRate, int maxBlock);
    std::unique_ptr<XyHistoryRing> makeHistoryRing() const; // 2.0 s stereo ring (705,600 B @ 44.1 kHz)
    std::unique_ptr<XyEchoTank> makeEchoTank() const;       // on-demand echo tank for EchoOut/Spiral/PingPong
    std::size_t collectRetired(std::uint64_t currentBlock); // off-RT RetireQueue reclaim (>= 2 blocks grace)
    void queueHistoryRing(XyHistoryRing* ring) noexcept;
    void queueEchoTank(XyEchoTank* tank) noexcept;

    // Audio thread, block start (0 allocations, lock-free).
    void installHistoryRing(XyHistoryRing* ring, std::uint64_t blockIndex) noexcept;
    void detachHistoryRing(std::uint64_t blockIndex) noexcept { installHistoryRing(nullptr, blockIndex); }
    void installEchoTank(XyEchoTank* tank, std::uint64_t blockIndex) noexcept;
    void detachEchoTank(std::uint64_t blockIndex) noexcept { installEchoTank(nullptr, blockIndex); }
    void drainPendingBuffers(std::uint64_t blockIndex) noexcept;
    void onField(XyField field, float value, int b = 0) noexcept;
    void onStrip(int position, bool contact) noexcept;
    void stop() noexcept;
    void routeOutput(std::uint16_t available, std::uint16_t groupB) noexcept;
    void setBusSleeping(bool sleeping) noexcept;
    void setContext(const ::fx::ProcessContext* ctx) noexcept { ctx_ = ctx; }
    void setBlock(const BlockContext* block) noexcept { block_ = block; }
    void setReverse(bool on) noexcept { reverse_ = on; }
    void setTargetRack(int rack) noexcept;
    void skipOutputBlock() noexcept { frame_ += kBlockFrames; }

    // mix::BusInsert: one 64-frame block in place.
    void process(float* l, float* r) noexcept override;

    // Lifecycle & Hybrid On-Demand inspection (ADR-DSP-LIFECYCLE §6.2, §6.3).
    bool needsHistoryRing() const noexcept
    {
        return xyUsesHistoryRing(effectAtomic_.load(std::memory_order_relaxed)) &&
               ! ringInstalled_.load(std::memory_order_acquire) &&
               pendingRing_.load(std::memory_order_acquire) == nullptr;
    }
    bool needsEchoTank() const noexcept
    {
        return xyUsesEchoTank(effectAtomic_.load(std::memory_order_relaxed)) &&
               ! echoTankInstalled_.load(std::memory_order_acquire) &&
               pendingEchoTank_.load(std::memory_order_acquire) == nullptr;
    }
    bool needsHistoryWrite() const noexcept
    {
        return ring_ != nullptr && xyUsesHistoryRing(effect_) && ! sleeping_ && ! busSleeping_;
    }
    std::size_t historyRingBytes() const noexcept { return ring_ != nullptr ? ring_->bytes() : 0u; }
    std::size_t echoTankBytes() const noexcept { return own_.tankBytes(); }
    std::size_t onDemandBytes() const noexcept { return historyRingBytes() + echoTankBytes(); }
    std::uint64_t historyWritesTotal() const noexcept { return historyWritesTotal_; }
    std::size_t retiredPending() const noexcept { return retireQueue_.pending(); }
    bool sleeping() const noexcept { return sleeping_; }
    bool pairActive() const noexcept { return (running_ || engaged()) && pair(); }
    dsp::DspLifecycleState dspLifecycleState() const noexcept;

    // Inspection (tests / UI).
    int routedTracks() const noexcept { return routedTracks_; }
    int tracks() const noexcept { return tracks_; }
    int xParam() const noexcept { return xParam_; }
    int yParam() const noexcept { return yParam_; }
    int output() const noexcept { return output_; }
    int routedOutput() const noexcept { return routedOutput_; }
    int targetRack() const noexcept { return targetRack_; }
    bool stripEnabled() const noexcept { return strip_; }
    bool reversed() const noexcept { return reverse_; }
    double loopHead() const noexcept { return head_; }
    float inPeak() const noexcept { return inPeak_; }
    float outPeak() const noexcept { return outPeak_; }
    bool engaged() const noexcept;
    float wetGain() const noexcept { return gain_; }
    bool running() const noexcept { return running_; }
    bool hold() const noexcept { return hold_; }
    bool latch() const noexcept { return latch_; }
    bool bypassed() const noexcept { return bypassed_; }
    bool latched() const noexcept { return latched_; }
    float mix() const noexcept { return mix_; }
    int effect() const noexcept { return effect_; }
    int knobX() const noexcept;
    int knobY() const noexcept;
    float x() const noexcept { return x_; }
    float y() const noexcept { return y_; }
    float knobDefault(int effect, int k) const noexcept { return defaults_[static_cast<std::size_t>(effect)].knobs[k]; }
    bool secondRunning() const noexcept { return running_ && pair() && ! procs_[1].disabled(); }
    int option(int effect, int which) const noexcept
    {
        return defaults_[static_cast<std::size_t>(effect)].options[which];
    }
    int optionCount(int effect) const noexcept
    {
        const int e = effect < 0 ? 0 : (effect >= kXyFxCount ? kXyFxCount - 1 : effect);
        return defaults_[static_cast<std::size_t>(e)].optionCount;
    }
    float releaseMs() const noexcept { return releaseMs_; }
    bool limiter() const noexcept { return limiter_; }
    float limiterGain() const noexcept { return limGain_; }
    std::int64_t loopAnchor() const noexcept { return anchor_; }
    int loopFrames() const noexcept { return loopLen_; }
    std::int64_t frame() const noexcept { return frame_; }
    float looperRate() const noexcept { return ::engine::fxbank::looperSpeed(looperAxis(kLooperSpeed, 0.5f)); }

private:
    struct Defaults
    {
        float knobs[kXyKnobs]{0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 1.0f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 1.0f};
        int options[kOptions]{};
        int optionCount = 0;
    };
    void select(int effect) noexcept;
    void pushXY() noexcept;
    void restoreKnob(int k) noexcept;

    ::fx::FxProcessor& proc() noexcept { return procs_[0]; }
    int type() const noexcept { return type_[static_cast<std::size_t>(effect_)]; }
    int type2() const noexcept { return type2_[static_cast<std::size_t>(effect_)]; }
    bool pair() const noexcept { return ! kXyFxEffects[effect_].second.empty() && type2() >= 0; }
    void setKnob(int k, float v) noexcept;
    void setDisabled(bool off) noexcept;
    void setContact(bool& contact, bool on) noexcept;
    bool looper() const noexcept { return kXyFxEffects[effect_].looper; }
    XyOwn own() const noexcept { return kXyFxEffects[effect_].own; }
    bool processorless() const noexcept { return looper() || own() != XyOwn::None; }
    bool playable() const noexcept { return processorless() || type() >= 0; }
    float ownKnob(int k) const noexcept;
    void startOwn() noexcept;
    float limitBlock(float* l, float* r) noexcept;
    void tapeBlock(float* l, float* r) noexcept;
    void startLoop() noexcept;
    bool loopBlock(float* l, float* r, int len, float speed, float decay) noexcept;
    int loopLength(double beats) const noexcept;
    float looperAxis(int knob, float otherwise) const noexcept;
    void writeHistoryBlock(const float* l, const float* r) noexcept;

    ::fx::FxProcessor procs_[2];
    std::array<int, kXyFxCount> type_{};
    std::array<int, kXyFxCount> type2_{};
    std::array<Defaults, kXyFxCount> defaults_{};
    const ::fx::ProcessContext* ctx_ = nullptr;
    double sampleRate_ = base::kEngineRate;
    int effect_ = 0, xParam_ = -1, yParam_ = -1;
    int output_ = 0, routedOutput_ = 0;
    int targetRack_ = -1; // -1 = MASTER, 0..base::kRacks-1 = Rack bus
    int tracks_ = base::xy::kOutput, routedTracks_ = base::xy::kOutput;
    bool changingTracks_ = false;
    int appliedKx_ = -1, appliedKy_ = -1;
    float x_ = 0.5f, y_ = 0.5f, mix_ = 1.0f;
    bool touch_ = false, stripTouch_ = false, hold_ = false, latch_ = false, latched_ = false, strip_ = false;
    bool bypassed_ = false;
    int nudgeFrames_ = 0, nudgeLength_ = 26460;
    float gain_ = 0.0f, gainStep_ = 1.0f / 441.0f;
    float releaseMs_ = 0.0f, releaseStep_ = 1.0f / 441.0f;
    bool running_ = false;
    bool switchBridge_ = false;
    bool hardStopping_ = false;
    bool sleeping_ = true;
    bool busSleeping_ = false;
    int idleBlocks_ = base::kIdleSleepHoldBlocks;
    float inPeak_ = 0.0f, outPeak_ = 0.0f;
    // Hybrid On-Demand HistoryRing (0 B when stateless; ~705 KB off-RT when History mode armed).
    XyHistoryRing* ring_ = nullptr;
    XyEchoTank* echoTankOwned_ = nullptr;
    std::atomic<int> effectAtomic_{0};
    std::atomic<bool> ringInstalled_{false};
    std::atomic<bool> echoTankInstalled_{false};
    std::atomic<XyHistoryRing*> pendingRing_{nullptr};
    std::atomic<XyEchoTank*> pendingEchoTank_{nullptr};
    base::rt::RetireQueue<64> retireQueue_;
    std::uint64_t blockIndex_ = 0;
    std::uint64_t historyWritesTotal_ = 0;
    std::int64_t frame_ = 0, anchor_ = 0;
    std::int64_t historyStart_ = 0;
    base::SteppedRemainder ringPlace_;
    double head_ = 0.0;
    int loopLen_ = 0, preRoll_ = 0;
    float lastWetL_ = 0.0f, lastWetR_ = 0.0f;
    const BlockContext* block_ = nullptr;
    bool wasOn_ = false, reverse_ = false;
    float repeatGain_ = 1.0f;
    float tapeGain_ = 1.0f;
    std::int64_t tapeElapsed_ = 0;
    XyOwnFx own_;
    bool limiter_ = true;
    float limGain_ = 1.0f;
    float limRel_ = 0.9714f;
    alignas(16) float dryL_[kBlockFrames]{};
    alignas(16) float dryR_[kBlockFrames]{};
};
} // namespace engine::fxbank
