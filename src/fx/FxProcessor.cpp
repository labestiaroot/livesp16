// FxProcessor — see FxProcessor.h. Comments name the functions of the MIT model tools/fx/fx_processors.py mirrored.
#include "fx/FxProcessor.h"

#include "dsp/BlockOps.h"
#include "dsp/Vec.h"
#include "fx/effects/Plugin.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>

namespace fx
{
FxProcessor::~FxProcessor()
{
    while (auto* e = takeReleased())
        delete e; // rt-ok: message thread, destruction
}

void FxProcessor::build(SlotKind kind, std::span<const EffectDescriptor* const> types, Instances mode)
{
    kind_ = kind;
    mode_ = mode;
    types_.assign(types.begin(), types.end());
    effects_.clear();
    effects_.reserve(types_.size()); // rt-ok: message thread, build()
    for (const auto* d : types_)
        effects_.push_back(mode == Instances::AllTypes ? d->create() : nullptr); // rt-ok: message thread (FX-005, D7)
    shells_.clear();
    shells_.resize(types_.size()); // rt-ok: message thread, build()
    cur_ = pend_ = keep_ = -1;
    quirkMask_ = kQuirkProfileSixteen;
    referenceStartUp_ = false;
    wakeTail();
    while (auto* e = takeReleased())
        delete e; // rt-ok: message thread, build()
    outboxFullDrops_.store(0, std::memory_order_relaxed);
    trimDeferred_.store(0, std::memory_order_relaxed);
    trim();
}

std::unique_ptr<EffectBase> FxProcessor::makeInstance(int type) const
{
    if (! valid(type))
        return nullptr;
    auto e = types_[static_cast<std::size_t>(type)]->create(); // rt-ok: message thread (D7)
    if (e)
        e->prepare(fs_, maxBlock_);
    return e;
}

EffectBase* FxProcessor::adopt(int type, EffectBase* e) noexcept
{
    if (e == nullptr)
        return nullptr;
    if (! valid(type) || type >= 64 || hasInstance(type))
        return e;
    auto& slot = effects_[static_cast<std::size_t>(type)];
    slot.reset(e); // was null: nothing is destroyed here
    shells_[static_cast<std::size_t>(type)].attach(e);
    keep_ = type;
    idle_ = false; // a waiting type activates at the next block
    wakeTail();
    outboxFullDrops_.store(0, std::memory_order_relaxed);
    trimDeferred_.store(0, std::memory_order_relaxed);
    trim();
    return nullptr;
}

EffectBase* FxProcessor::takeReleased() noexcept
{
    return takeReleasedWithDescriptor().instance;
}

FxProcessor::ReleasedInstance FxProcessor::takeReleasedWithDescriptor() noexcept
{
    if (outCount_ == 0)
        return {};
    auto entry = out_[static_cast<std::size_t>(--outCount_)];
    out_[static_cast<std::size_t>(outCount_)] = {};
    return entry;
}

FxProcessor::ReleasedInstance FxProcessor::peekReleased() const noexcept
{
    if (outCount_ == 0)
        return {};
    return out_[static_cast<std::size_t>(outCount_ - 1)];
}

bool FxProcessor::pushReleased(ReleasedInstance entry) noexcept
{
    if (entry.instance == nullptr)
        return true;
    if (outCount_ >= kOutbox)
    {
        outboxFullDrops_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    out_[static_cast<std::size_t>(outCount_++)] = entry;
    return true;
}

void FxProcessor::trim() noexcept
{
    if (keep_ == cur_ || keep_ == pend_) // the prefetch was used: it is held as current or pending from now on
        keep_ = -1;
    std::uint64_t present = 0;
    for (std::size_t t = 0; t < effects_.size(); ++t)
    {
        auto& e = effects_[t];
        if (! e)
            continue;
        const int i = static_cast<int>(t);
        if (mode_ == Instances::OnDemand && i != cur_ && i != pend_ && i != keep_)
        {
            if (outCount_ < kOutbox)
            {
                shells_[t].attach(nullptr); // not running: a non-current shell has finished its stop fade
                out_[static_cast<std::size_t>(outCount_++)] = {e.release(), types_[t]};
                continue;
            }
            trimDeferred_.fetch_add(1, std::memory_order_relaxed);
        }
        if (t < 64)
            present |= std::uint64_t {1} << t;
    }
    int wait = -1;
    if (valid(pend_) && ! effects_[static_cast<std::size_t>(pend_)])
        wait = pend_;
    else if (valid(cur_) && ! effects_[static_cast<std::size_t>(cur_)])
        wait = cur_;
    present_.store(present, std::memory_order_relaxed);
    missing_.store(wait, std::memory_order_relaxed);
}

bool FxProcessor::prepare(double sampleRate, int maxBlock)
{
    if (maxBlock < base::kBlockFrames)
        return false;
    fs_ = sampleRate;
    maxBlock_ = maxBlock;
    for (std::size_t i = 0; i < effects_.size(); ++i)
    {
        if (! effects_[i] && mode_ == Instances::AllTypes)
            return false;
        if (effects_[i])
            effects_[i]->prepare(sampleRate, maxBlock);
        shells_[i].prepare(effects_[i].get(), types_[i]->shell, sampleRate, kind_, copyL_, copyR_);
        shells_[i].setQuirkProfile(quirkMask_);
    }
    const int nMute = dsp::muteFadeSamples(sampleRate);
    // Send: Sixteen starts muted when Off (FX-048's start-up ramp is a reference quirk); the reference processor starts
    // with the mute open (fx_processors.py SendProcessor: MuteSmoother(n, 0)) — see setReferenceStartUp.
    ms_.prepare(nMute, kind_ == SlotKind::Send);
    kill_.prepare(nMute, false);
    byp_.prepare(nMute, false);
    killPhase_ = 0;
    cur_ = pend_ = keep_ = -1;
    bypass_ = disabled_ = referenceStartUp_ = false;
    inPeak_.store(0.0f, std::memory_order_relaxed);
    outPeak_.store(0.0f, std::memory_order_relaxed);
    wakeTail();
    outboxFullDrops_.store(0, std::memory_order_relaxed);
    trimDeferred_.store(0, std::memory_order_relaxed);
    trim();
    updateIdle();
    return true;
}

void FxProcessor::setReferenceStartUp() noexcept
{
    ms_.prepare(dsp::muteFadeSamples(fs_), false);
    referenceStartUp_ = true;
    idle_ = false;
    wakeTail();
}

const EffectDescriptor* FxProcessor::descriptor(int type) const noexcept
{
    return valid(type) ? types_[static_cast<std::size_t>(type)] : nullptr;
}

EffectBase* FxProcessor::effect(int type) const noexcept
{
    return valid(type) ? effects_[static_cast<std::size_t>(type)].get() : nullptr;
}

FxShell* FxProcessor::shell(int type) noexcept
{
    return valid(type) ? &shells_[static_cast<std::size_t>(type)] : nullptr;
}

const FxShell* FxProcessor::shell(int type) const noexcept
{
    return valid(type) ? &shells_[static_cast<std::size_t>(type)] : nullptr;
}

int FxProcessor::latencySamples() const noexcept
{
    return hasInstance(cur_) ? effects_[static_cast<std::size_t>(cur_)]->latencySamples() : 0;
}

float FxProcessor::telemetry(int which) const noexcept
{
    return hasInstance(cur_) ? effects_[static_cast<std::size_t>(cur_)]->telemetry(which) : 0.0f;
}

void FxProcessor::fillTelemetry(EffectTelemetry& out) const noexcept
{
    if (cur_ >= 0 && hasInstance(cur_) && ! disabled_ && ! bypass_)
        shells_[static_cast<std::size_t>(cur_)].fillTelemetry(out);
}

double FxProcessor::clampTempo(double bpm) noexcept // fx_processors.py clamp_tempo
{
    const float f = static_cast<float>(bpm);
    if (f < 1.0f)
        return 1.0;
    if (f > 999.0f)
        return 999.0;
    return static_cast<double>(f);
}

void FxProcessor::requestType(int n) noexcept // set_fx_type (Master 0x1132e4 = Send 0x11a254 = Insert 0x11735c)
{
    if (! valid(n))
        n = -1;
    if (pend_ == n)
    {
        refreshIdle();
        return;
    }
    idle_ = false;
    wakeTail();
    if (cur_ == -1)
    {
        cur_ = pend_ = n;
        if (mode_ == Instances::OnDemand)
            trim();
        refreshIdle();
        return;
    }
    shells_[static_cast<std::size_t>(cur_)].stop();
    pend_ = n;
    if (mode_ == Instances::OnDemand)
        trim();
    refreshIdle();
}

void FxProcessor::setBypass(bool on) noexcept
{
    if (bypass_ == on)
    {
        refreshIdle();
        return;
    }
    bypass_ = on;
    idle_ = false;
    wakeTail();
    refreshIdle();
}

void FxProcessor::setDisabled(bool on) noexcept // FxProcessorBase 0x112a08
{
    if (disabled_ == on)
    {
        refreshIdle();
        return;
    }
    disabled_ = on;
    idle_ = false;
    wakeTail();
    if (on && valid(cur_))
        shells_[static_cast<std::size_t>(cur_)].stop();
    refreshIdle();
}

void FxProcessor::setParam(int type, int k, float v01) noexcept
{
    if (valid(type))
    {
        shells_[static_cast<std::size_t>(type)].setParam(k, v01);
        wakeTail();
    }
    refreshIdle();
}

void FxProcessor::setOption(int type, int which, int value) noexcept
{
    if (valid(type))
    {
        shells_[static_cast<std::size_t>(type)].setOption(which, value);
        wakeTail();
    }
    refreshIdle();
}

void FxProcessor::setQuirkProfile(std::uint32_t mask) noexcept
{
    quirkMask_ = mask;
    wakeTail();
    for (auto& s : shells_)
        s.setQuirkProfile(mask);
    refreshIdle();
}

void FxProcessor::retrigger() noexcept
{
    wakeTail();
    if (hasInstance(cur_))
        effects_[static_cast<std::size_t>(cur_)]->retrigger();
    if (hasInstance(pend_) && pend_ != cur_)
        effects_[static_cast<std::size_t>(pend_)]->retrigger();
}

void FxProcessor::silenceAndClear() noexcept
{
    wakeTail();
    if (cur_ < 0 && pend_ < 0) // nothing sounds: mark every instance, no fade needed
    {
        for (auto& s : shells_)
            s.clearOnNextActivation();
        refreshIdle();
        return;
    }
    kill_.setMuted(true);
    killPhase_ = 1;
    idle_ = false;
    refreshIdle();
}

bool FxProcessor::isClapSlot(int t) const noexcept
{
    return valid(t) && types_[static_cast<std::size_t>(t)] != nullptr &&
           isPluginEffect(*types_[static_cast<std::size_t>(t)]);
}

void FxProcessor::clearBehindMute() noexcept
{
    for (std::size_t t = 0; t < shells_.size(); ++t)
    {
        auto& s = shells_[t];
        const int ti = static_cast<int>(t);
        if (ti == cur_ && s.running() && hasInstance(ti) && ! isClapSlot(ti))
            s.clearNow();
        else
            s.clearOnNextActivation();
    }
    kill_.prepare(dsp::muteFadeSamples(fs_), false);
    killPhase_ = 0;
    silentBlocks_ = 0;
    tailSleeping_ = valid(cur_) && cur_ == pend_ && hasInstance(cur_) && ! bypass_ && ! disabled_ &&
                    ms_.state() == dsp::MuteSmoother::Open && byp_.state() == dsp::MuteSmoother::Open &&
                    shells_[static_cast<std::size_t>(cur_)].settledRunning();
    updateIdle();
}

void FxProcessor::swap() noexcept // _FxProcessor._swap
{
    const int p = pend_;
    const int old = cur_;
    cur_ = p;
    if (p >= 0 && ! disabled_)
        shells_[static_cast<std::size_t>(p)].activate(kind_ != SlotKind::Send); // no instance: stays silent (D7)
    if (old != p && mode_ == Instances::OnDemand)
        trim();
}

bool FxProcessor::run(float* l, float* r, const ProcessContext& ctx, bool measurePeak) noexcept
{
    if (cur_ < 0)
        return false;
    return shells_[static_cast<std::size_t>(cur_)].process(l, r, ctx, measurePeak);
}

void FxProcessor::killStep() noexcept
{
    if (killPhase_ == 1 && kill_.state() == dsp::MuteSmoother::Closed)
    {
#if ! defined(NDEBUG) || defined(APP_RT_CHECKS)
        assert(kill_.state() == dsp::MuteSmoother::Closed && "clear behind mute before ramp settled");
#endif
        for (std::size_t t = 0; t < shells_.size(); ++t)
        {
            auto& s = shells_[t];
            const int ti = static_cast<int>(t);
            if (ti == cur_ && s.running() && hasInstance(ti) && ! isClapSlot(ti))
                s.clearNow();
            else
                s.clearOnNextActivation();
        }
        kill_.setMuted(false);
        killPhase_ = 2;
    }
    else if (killPhase_ == 2 && kill_.state() == dsp::MuteSmoother::Open)
        killPhase_ = 0;
}

void FxProcessor::updateIdle() noexcept
{
    if (killPhase_ != 0)
    {
        idle_ = false;
        return;
    }
    // D7: a type waiting for its instance is Off (adopt() wakes the slot).
    const bool waiting = cur_ >= 0 && pend_ == cur_ && ! hasInstance(cur_);
    const bool settled =
        cur_ < 0 || waiting || (pend_ == cur_ && ! shells_[static_cast<std::size_t>(cur_)].running() && disabled_);
    switch (kind_)
    {
    case SlotKind::Insert:
        idle_ = settled && ms_.state() == dsp::MuteSmoother::Open;
        break;
    case SlotKind::Master: // settled = the input passes, bypassed or not: only a bypass ramp keeps it busy
        idle_ = settled && byp_.state() != dsp::MuteSmoother::Ramp;
        break;
    case SlotKind::Send:
        // Muted input and nothing left to swap or to ring: Off after its swap, or disabled with the stop done.
        idle_ = ms_.state() == dsp::MuteSmoother::Closed && byp_.state() != dsp::MuteSmoother::Ramp &&
                (cur_ < 0 ? pend_ == -1 : waiting || (disabled_ && ! shells_[static_cast<std::size_t>(cur_)].running()));
        break;
    }
}

int FxProcessor::tailHoldoutBlocks() const noexcept
{
    constexpr int kOpenHoldoutBlocks = 16; // lint-ok: holdout blocks at 44.1 kHz (~23.2 ms)
    const double fs = fs_ > 0.0 ? fs_ : base::kEngineRate;
    if (valid(cur_))
    {
        const auto* desc = types_[static_cast<std::size_t>(cur_)];
        if (desc != nullptr && desc->shell.gateMode == static_cast<std::uint8_t>(GateMode::InputFade))
        {
            const int tailBlocks = static_cast<int>(
                std::ceil(static_cast<double>(desc->tailSeconds) * fs / static_cast<double>(base::kBlockFrames)));
            return std::max(kOpenHoldoutBlocks, tailBlocks);
        }
    }
    const int openBlocks = static_cast<int>(
        std::ceil(static_cast<double>(kOpenHoldoutBlocks) * fs / base::kEngineRate));
    return std::max(kOpenHoldoutBlocks, openBlocks);
}

bool FxProcessor::canMonitorTail(const ProcessContext& ctx) const noexcept
{
    return (quirkMask_ & kQuirkShellSkipClamp) == 0 && ! referenceStartUp_ && valid(cur_) && cur_ == pend_ &&
           hasInstance(cur_) && ! bypass_ && ! disabled_ && killPhase_ == 0 &&
           (kind_ != SlotKind::Insert || ctx.triggerMask == 0) && ms_.state() == dsp::MuteSmoother::Open &&
           byp_.state() == dsp::MuteSmoother::Open && shells_[static_cast<std::size_t>(cur_)].settledRunning();
}

bool FxProcessor::hostedWakePending() const noexcept
{
    // SSOT-07: only a PLUGIN slot hosts a CLAP effect whose queued edits / wake requests / strip-mod events
    // would otherwise starve while the slot sleeps on silence.
    if (! isClapSlot(cur_) || ! hasInstance(cur_))
        return false;
    const auto* plugin = static_cast<const effects::Plugin*>(effects_[static_cast<std::size_t>(cur_)].get());
    const HostedEffect* node = plugin->node();
    return node != nullptr && node->pendingWake();
}

bool FxProcessor::process(float* l, float* r, const ProcessContext& ctx) noexcept
{
    if (idle_)
        return kind_ != SlotKind::Send;
    const bool metered = metered_.load(std::memory_order_relaxed);
    (void)metered;
    const bool tailCandidate = canMonitorTail(ctx);
    const bool needPeaks = metered || tailCandidate;
    float inPk = 0.0f;
    bool haveInputPeak = false;
    if (tailSleeping_)
    {
        // Always scan L/R via finite-safe SIMD silence check while tailSleeping_ (ADR-DSP-LIFECYCLE §4.3):
        // fixes blind spot when !metered && !tailCandidate and prevents std::max(0, NaN) masking.
        const bool inputSilent = dsp::isPairSilentBelow(l, r, base::kBlockFrames, kSilentTailThreshold);
        // SSOT-07: a hosted CLAP effect with work waiting (queued parameter edits, a wake request, strip-mod
        // events) wakes the slot here instead of starving until audio returns; the block below runs it, the
        // plugin takes its edits, and the tail drains back to sleep on silence.
        if (tailCandidate && inputSilent && ! hostedWakePending())
        {
            if (metered)
            {
                inPk = std::max(dsp::vec::peakAbs(l, base::kBlockFrames), dsp::vec::peakAbs(r, base::kBlockFrames));
                inPeak_.store(std::isfinite(inPk) ? inPk : 0.0f, std::memory_order_relaxed);
                outPeak_.store(0.0f, std::memory_order_relaxed);
            }
            if (silentBlocks_ < std::numeric_limits<int>::max())
                ++silentBlocks_;
            return kind_ != SlotKind::Send;
        }
        wakeTail();
    }
    if (kind_ == SlotKind::Send && needPeaks && ! haveInputPeak)
    {
        inPk = std::max(dsp::vec::peakAbs(l, base::kBlockFrames), dsp::vec::peakAbs(r, base::kBlockFrames));
        haveInputPeak = true;
    }
    if (kind_ != SlotKind::Send && needPeaks && ! haveInputPeak &&
        (cur_ < 0 || ! shells_[static_cast<std::size_t>(cur_)].running()))
    {
        inPk = std::max(dsp::vec::peakAbs(l, base::kBlockFrames), dsp::vec::peakAbs(r, base::kBlockFrames));
        haveInputPeak = true;
    }
    ProcessContext c = ctx;
    c.bpm = clampTempo(ctx.bpm);   // FX-049
    if (kind_ != SlotKind::Insert) // FX-050: no triggers on the bus slots
    {
        c.triggerMask = 0;
        c.triggerOffset.fill(-1);
    }
    bool shellProcessed = false;
    const bool captureShellPeak = needPeaks && kind_ != SlotKind::Send && ! haveInputPeak;
    switch (kind_)
    {
    case SlotKind::Insert: // InsertProcessorFull.process_block
    {
        ms_.setMuted(bypass_);
        const bool crossfade = ms_.state() != dsp::MuteSmoother::Open;
        if (crossfade)
        {
            dsp::vec::copy(dryL_, l, base::kBlockFrames);
            dsp::vec::copy(dryR_, r, base::kBlockFrames);
        }
        if (cur_ >= 0 && ! shells_[static_cast<std::size_t>(cur_)].running())
            swap();
        shellProcessed = run(l, r, c, captureShellPeak);
        if (crossfade)
            ms_.crossfade(l, r, dryL_, dryR_, base::kBlockFrames);
        break;
    }
    case SlotKind::Master: // MasterProcessor.process_block (+ the FX-046 bypass: the main bus dry)
    {
        byp_.setMuted(bypass_);
        const bool crossfade = byp_.state() != dsp::MuteSmoother::Open;
        if (crossfade)
        {
            dsp::vec::copy(dryL_, l, base::kBlockFrames);
            dsp::vec::copy(dryR_, r, base::kBlockFrames);
        }
        if (cur_ >= 0 && ! shells_[static_cast<std::size_t>(cur_)].running())
            swap();
        shellProcessed = run(l, r, c, captureShellPeak);
        if (crossfade)
            byp_.crossfade(l, r, dryL_, dryR_, base::kBlockFrames);
        break;
    }
    case SlotKind::Send: // SendProcessor.process_block (+ the FX-046 bypass: the muted-input send bus to the return)
    {
        ms_.setMuted(pend_ == -1 || disabled_ || ! hasInstance(pend_)); // D7: no instance yet = Off
        ms_.process(l, r, base::kBlockFrames);
        byp_.setMuted(bypass_);
        const bool crossfade = byp_.state() != dsp::MuteSmoother::Open;
        if (crossfade)
        {
            dsp::vec::copy(dryL_, l, base::kBlockFrames);
            dsp::vec::copy(dryR_, r, base::kBlockFrames);
        }
        if (cur_ >= 0 && ! disabled_ && ! shells_[static_cast<std::size_t>(cur_)].running())
            swap();
        shellProcessed = run(l, r, c, captureShellPeak);
        if (crossfade)
            byp_.crossfade(l, r, dryL_, dryR_, base::kBlockFrames);
        break;
    }
    }
    if (killPhase_ != 0)
    {
        kill_.process(l, r, base::kBlockFrames);
        killStep();
    }
    if (! haveInputPeak && needPeaks)
    {
        if (shellProcessed)
            inPk = shells_[static_cast<std::size_t>(cur_)].inputPeak();
        else
            inPk = std::max(dsp::vec::peakAbs(l, base::kBlockFrames), dsp::vec::peakAbs(r, base::kBlockFrames));
        haveInputPeak = true;
    }
    if (! haveInputPeak && canMonitorTail(ctx))
    {
        inPk = std::max(dsp::vec::peakAbs(l, base::kBlockFrames), dsp::vec::peakAbs(r, base::kBlockFrames));
    }
    if (metered)
        inPeak_.store(inPk, std::memory_order_relaxed);
    const bool monitorTail = canMonitorTail(ctx);
    const float outPk = (metered || monitorTail)
                            ? std::max(dsp::vec::peakAbs(l, base::kBlockFrames),
                                       dsp::vec::peakAbs(r, base::kBlockFrames))
                            : 0.0f;
    if (metered)
        outPeak_.store(outPk, std::memory_order_relaxed);
    if (monitorTail && dsp::isPairSilentBelow(l, r, base::kBlockFrames, kSilentTailThreshold) &&
        dsp::isSilentBelow(inPk, kSilentTailThreshold) && dsp::isSilentBelow(outPk, kSilentTailThreshold))
    {
#if ! defined(NDEBUG) || defined(APP_RT_CHECKS)
        assert(! tailSleeping_ && "prohibited SLEEPING -> DRAINING edge without wake");
#endif
        if (silentBlocks_ < std::numeric_limits<int>::max())
            ++silentBlocks_;
        if (silentBlocks_ >= tailHoldoutBlocks())
        {
            tailSleeping_ = true;
            if (metered)
                outPeak_.store(0.0f, std::memory_order_relaxed);
            if (valid(cur_))
            {
                auto& s = shells_[static_cast<std::size_t>(cur_)];
                if (hasInstance(cur_) && ! isClapSlot(cur_))
                    s.clearNow();
                else
                    s.clearOnNextActivation();
            }
        }
    }
    else
        wakeTail();
    updateIdle();
    return true;
}
} // namespace fx
