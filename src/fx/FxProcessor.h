// FxProcessor — one FX slot (spec effect-shell.md "Processor requirements" FX-040…051; research
// docs/effects/fx-processors.md, CC BY 4.0). Operation for operation equal to the MIT models tools/fx/fx_processors.py
// (MasterProcessor, SendProcessor, InsertProcessorFull, MuteSmoother) and effectbase.py (InsertProcessor), so the
// processor goldens (tests/golden/fx_shell, subject fx.processor) match them within 1e-6 with the exact swap block.
//
// One instance of every type the slot supports, built and prepared on the message thread (FX-005/040), each wrapped in
// its own FxShell; a type change only switches the index (never allocates):
//
//   requestType(t)   FX-041/042: from Off, t is current at once and activates at the next block; otherwise the current
//                    effect stops (N_shell fade), the processor polls it at each block start and swaps at the first
//                    finished block (3 blocks later at 64 frames), then activates t (reset + fade-in). A later request
//                    re-arms the stop and replaces the pending type. t = −1 is Off.
//   process(L, R)    Insert: dry copy → bypass MuteSmoother → poll/swap → effect → bypass crossfade (FX-044)
//                    Send:   input mute (Off, disabled) → dry copy → poll/swap unless disabled → effect → bypass
//                            crossfade (FX-043/046/047)
//                    Master: dry copy → poll/swap → effect → bypass crossfade (a disabled Master swaps without
//                            activating, FX-046/047)
//                    The tempo is clamped to 1…999 BPM for the effect (FX-049); Send and Master see no triggers
//                    (FX-050: triggerMask 0, offsets −1).
//   setDisabled(b)   FX-047 (FX mode, MIDI tracks): stop fade; re-enable = full re-activation (+ N_mute unmute on
//   Send). idle()           Off (or disabled and settled) with no ramp: process() returns at once — the idle
//   slot.
//
// Plus the Sixteen additions: silenceAndClear() (FX-036 second STOP: output fade over N_mute, kClearState, fade back
// in), retrigger() (FX-089), per-type parameter and option state kept across type changes (FX-006), peak meters.
//
// Instances (plan D7). AllTypes (v1, the goldens and the benches): build() creates one instance of every type.
// OnDemand (the engine on the unit): build() creates none; the slot holds at most the current (live or fading), the
// pending and one prefetched instance, and an instance of any other type is released (≤ 2 in use, ≤ 3 while a
// prefetch for a queued type waits). The message thread makes instances (makeInstance) and the audio thread adopts
// them (adopt): a requested type without an instance plays as Off until its instance arrives, then activates as a
// type change does (reset + fade-in, the stored parameters FX-056). missing() tells the message thread which type
// the slot waits for; presentMask() which types it holds. Released instances wait in a small outbox for the caller
// to take (takeReleased) and free off the audio thread. With the instance there before the type change the output
// equals AllTypes bit for bit; a type used again starts from a fresh instance, as at its first use (what an effect's
// reset() keeps across activations — the Filter's cutoff glide, ring contents a reset leaves — does not carry over
// from its previous use; our choice, the price of D7).
//
// Threads: build()/prepare()/makeInstance() on the message thread (allocate); missing()/presentMask() on any thread;
// everything else on the audio thread (noexcept).
#pragma once

#include "dsp/BlockOps.h"
#include "dsp/Ramps.h"
#include "fx/EffectBase.h"
#include "fx/FxShell.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace fx
{
enum class Instances : std::uint8_t
{
    AllTypes, // one instance of every type, built up front (v1)
    OnDemand  // D7: the live, the fading/pending and one prefetched instance
};

class FxProcessor
{
public:
    static constexpr int kOutbox = 8;
    static constexpr float kSilentTailThreshold = base::kIdleSleepThreshold; // -90 dBFS SSOT

    FxProcessor() = default;
    ~FxProcessor(); // message thread: frees the instances still waiting in the outbox
    FxProcessor(const FxProcessor&) = delete;
    FxProcessor& operator=(const FxProcessor&) = delete;

    // Message thread: one instance per type (types in slot order, e.g. listFor(registry, kind)). Re-building drops
    // the previous instances.
    void build(SlotKind kind, std::span<const EffectDescriptor* const> types, Instances mode = Instances::AllTypes);
    // Message thread: prepares every instance (allocates their buffers) and every shell. H073/H078: rebuild only on a
    // sample-rate change (stop, prepare, re-activate). Returns false if maxBlock < 64.
    bool prepare(double sampleRate, int maxBlock);
    // After prepare(): a Send slot starts with its input mute open, as the reference processor does, so a slot that
    // starts Off passes one N_mute decaying ramp of the bus (FX-048, reference quirk profile and goldens only).
    void setReferenceStartUp() noexcept;

    void requestType(int type) noexcept; // −1 = Off; out of range = Off
    void setBypass(bool on) noexcept;    // N_mute crossfade to the dry copy (Insert FX-044, Send/Master FX-046)
    void setDisabled(bool on) noexcept;  // FX-047
    void setParam(int type, int k, float v01) noexcept; // per-type state (FX-006), applied now (block start)
    void setOption(int type, int which, int value) noexcept;
    void setQuirkProfile(std::uint32_t mask) noexcept; // every instance, at its next activation (FX-053)
    void retrigger() noexcept;                         // FX-089: current and pending instance
    void silenceAndClear() noexcept;                   // FX-036
    void clearBehindMute() noexcept;                   // ADR-TWL-05: immediate clear behind settled closed rack mute

    // Exactly 64 frames, in place. Returns false when the output is silence the caller may skip (Send only: Off or
    // disabled and settled; the buffer is then left as it was); true otherwise.
    bool process(float* left, float* right, const ProcessContext& ctx) noexcept;
    bool idle() const noexcept { return idle_; }
    void refreshIdle() noexcept { updateIdle(); }
    bool tailSleeping() const noexcept { return tailSleeping_; }
    int silentBlocks() const noexcept { return silentBlocks_; }
    int tailHoldoutBlocks() const noexcept;
    dsp::DspLifecycleState dspLifecycleState() const noexcept
    {
        if (disabled_ || cur_ < 0 || ! hasInstance(cur_))
            return dsp::DspLifecycleState::Off;
        if (bypass_ || killPhase_ != 0)
            return dsp::DspLifecycleState::MutedBypassed;
        if (tailSleeping_ || idle_)
            return dsp::DspLifecycleState::Sleeping;
        if (silentBlocks_ > 0)
            return dsp::DspLifecycleState::Draining;
        return dsp::DspLifecycleState::Active;
    }

    SlotKind kind() const noexcept { return kind_; }
    int typeCount() const noexcept { return static_cast<int>(effects_.size()); }
    const EffectDescriptor* descriptor(int type) const noexcept;
    int current() const noexcept { return cur_; }
    int pending() const noexcept { return pend_; }
    bool disabled() const noexcept { return disabled_; }
    bool bypassed() const noexcept { return bypass_; }
    int latencySamples() const noexcept;
    EffectBase* effect(int type) const noexcept;
    FxShell* shell(int type) noexcept;
    const FxShell* shell(int type) const noexcept;
    float telemetry(int which) const noexcept; // the current effect's (0 when Off)
    void fillTelemetry(EffectTelemetry& out) const noexcept;
    double sampleRate() const noexcept { return fs_; }

    // Peak meters of the last block (only computed while enabled: one panel shows them at a time).
    void setMetered(bool on) noexcept { metered_.store(on, std::memory_order_relaxed); }
    float inPeak() const noexcept { return inPeak_.load(std::memory_order_relaxed); }
    float outPeak() const noexcept { return outPeak_.load(std::memory_order_relaxed); }

    static double clampTempo(double bpm) noexcept; // f32(bpm) clamped to [1, 999] (FX-049; NaN passes)

    // ---- D7 instances ----
    Instances instances() const noexcept { return mode_; }
    // Message thread (after prepare): a new instance of `type`, prepared at the slot's rate (null for a bad type).
    std::unique_ptr<EffectBase> makeInstance(int type) const;
    // Audio thread: takes a prepared instance of `type`. Returns null when taken, else `e` itself (a bad type, an
    // instance already held, or the outbox full) for the caller to free off the audio thread.
    EffectBase* adopt(int type, EffectBase* e) noexcept;
    // Audio thread: one released instance (null when none), to be freed off the audio thread.
    struct ReleasedInstance
    {
        EffectBase* instance = nullptr;
        const EffectDescriptor* descriptor = nullptr;
    };
    EffectBase* takeReleased() noexcept;
    ReleasedInstance takeReleasedWithDescriptor() noexcept;
    ReleasedInstance peekReleased() const noexcept;
    bool pushReleased(ReleasedInstance entry) noexcept;
    bool hasReleased() const noexcept { return outCount_ != 0; }
    int outboxCount() const noexcept { return outCount_; }
    std::uint64_t outboxFullDrops() const noexcept { return outboxFullDrops_.load(std::memory_order_relaxed); }
    std::uint64_t trimDeferredCount() const noexcept { return trimDeferred_.load(std::memory_order_relaxed); }
    // Any thread: the type the slot waits for an instance of (−1 = none); the types it holds (bit = type, < 64).
    int missing() const noexcept { return missing_.load(std::memory_order_relaxed); }
    std::uint64_t presentMask() const noexcept { return present_.load(std::memory_order_relaxed); }
    int instanceCount() const noexcept { return __builtin_popcountll(presentMask()); }
    bool hasInstance(int type) const noexcept { return valid(type) && effects_[static_cast<std::size_t>(type)]; }

private:
    bool valid(int t) const noexcept { return t >= 0 && t < static_cast<int>(effects_.size()); }
    bool isClapSlot(int t) const noexcept;
    void swap() noexcept;
    bool run(float* l, float* r, const ProcessContext& ctx, bool measurePeak) noexcept;
    void updateIdle() noexcept;
    void killStep() noexcept;
    void trim() noexcept; // OnDemand: release what is neither current, pending nor prefetched; publish missing/present
    bool canMonitorTail(const ProcessContext& ctx) const noexcept;
    // SSOT-07: true when the current PLUGIN slot's hosted effect has work waiting (queued edits, a wake
    // request, strip-mod events) — the tailSleeping_ path wakes the slot for it.
    bool hostedWakePending() const noexcept;
    void wakeTail() noexcept
    {
        silentBlocks_ = 0;
        tailSleeping_ = false;
    }

    SlotKind kind_ = SlotKind::Insert;
    std::vector<const EffectDescriptor*> types_;
    std::vector<std::unique_ptr<EffectBase>> effects_;
    std::vector<FxShell> shells_;
    double fs_ = 44100.0;
    int cur_ = -1, pend_ = -1;
    std::uint32_t quirkMask_ = kQuirkProfileSixteen;
    bool bypass_ = false, disabled_ = false, idle_ = true;
    std::atomic<bool> metered_{false};
    bool referenceStartUp_ = false, tailSleeping_ = false;
    int silentBlocks_ = 0;
    dsp::MuteSmoother ms_{};     // Insert: bypass crossfade; Send: input mute
    dsp::MuteSmoother kill_{};   // FX-036 output fade
    dsp::MuteSmoother byp_{};    // Send/Master: bypass crossfade (FX-046; the effect keeps running behind it)
    std::uint8_t killPhase_ = 0; // 0 none, 1 fading out, 2 fading in
    Instances mode_ = Instances::AllTypes;
    int maxBlock_ = base::kBlockFrames;
    int keep_ = -1; // OnDemand: the last adopted type (a prefetch), kept while neither current nor pending
    std::array<ReleasedInstance, kOutbox> out_{};
    int outCount_ = 0;
    std::atomic<std::uint64_t> outboxFullDrops_{0};
    std::atomic<std::uint64_t> trimDeferred_{0};
    std::atomic<int> missing_{-1};
    std::atomic<std::uint64_t> present_{0};
    std::atomic<float> inPeak_{0.0f}, outPeak_{0.0f};
    alignas(16) float copyL_[base::kBlockFrames]{};
    alignas(16) float copyR_[base::kBlockFrames]{};
    alignas(16) float dryL_[base::kBlockFrames]{};
    alignas(16) float dryR_[base::kBlockFrames]{};
};
} // namespace fx
