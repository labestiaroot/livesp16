#include "engine/fx/XyFx.h"

#include "base/NearMath.h"
#include "base/simd/F32x4.h"
#include "dsp/BlockOps.h"
#include "dsp/Interp.h"
#include "dsp/kernels/xy_limiter_kernels.h"
#include "engine/fx/FxModel.h"
#include "engine/mix/OutputRouter.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/Knobs.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace engine::fxbank
{
namespace
{
constexpr int kWrapFrames = 256;

float stereoPeak(const float* l, const float* r) noexcept
{
    using base::simd::F32x4;
    static_assert(kBlockFrames % 4 == 0);
    const auto maxFin = F32x4::splat(std::numeric_limits<float>::max());
    auto peak = F32x4::zero();
    auto finiteMask = lessEqual(peak, maxFin);
    for (int n = 0; n < kBlockFrames; n += 4)
    {
        const auto al = abs(F32x4::load(l + n));
        const auto ar = abs(F32x4::load(r + n));
        finiteMask = finiteMask & lessEqual(al, maxFin) & lessEqual(ar, maxFin);
        peak = max(peak, max(al, ar));
    }
    if (! all(finiteMask)) [[unlikely]]
        return std::numeric_limits<float>::infinity();
    return horizontalMax(peak);
}

struct StereoRing
{
    const float* l;
    const float* r;
    std::size_t size;
    double start;

    void read(double pos, bool cubic, float& left, float& right) const noexcept
    {
        if (size == 0 || ! std::isfinite(pos))
        {
            left = right = 0.0f;
            return;
        }
        const double dsize = static_cast<double>(size);
        pos = base::fmodNear(pos, dsize);
        if (pos < 0.0)
            pos += dsize;
        if (pos >= dsize)
            pos = 0.0;
        const auto i = static_cast<std::size_t>(pos);
        const float f = static_cast<float>(pos - static_cast<double>(i));
        const auto a = i >= size ? i - size : i;
        if (f == 0.0f)
        {
            left = l[a];
            right = r[a];
            return;
        }
        const auto b = a + 1 == size ? 0 : a + 1;
        if (cubic)
        {
            const auto prev = a == 0 ? size - 1 : a - 1;
            const auto next = b + 1 == size ? 0 : b + 1;
            const float u = 1.0f - f, v = 0.5f * f * u;
            const float w0 = -u * v, w3 = -f * v;
            const float w1 = (u + w3) - 2.0f * w0, w2 = (f + w0) - 2.0f * w3;
            const auto interpolate = [&](const float* x)
            { return (x[prev] * w0 + x[a] * w1) + (x[b] * w2 + x[next] * w3); };
            left = interpolate(l);
            right = interpolate(r);
        }
        else
        {
            left = dsp::interp::linear(l[a], l[b], f);
            right = dsp::interp::linear(r[a], r[b], f);
        }
    }
};

float clamp01(float v) noexcept
{
    return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
}
int roundInt(float v) noexcept
{
    if (! std::isfinite(v))
        return 0;
    return static_cast<int>(std::lround(std::clamp(v, -1.0e9f, 1.0e9f)));
}
} // namespace

XyFx::~XyFx()
{
    if (XyHistoryRing* pending = pendingRing_.exchange(nullptr, std::memory_order_acq_rel); pending != nullptr)
        delete pending; // rt-ok: message thread destruction
    if (XyEchoTank* pending = pendingEchoTank_.exchange(nullptr, std::memory_order_acq_rel); pending != nullptr)
        delete pending; // rt-ok: message thread destruction
    if (ring_ != nullptr)
    {
        delete ring_; // rt-ok: message thread destruction
        ring_ = nullptr;
    }
    if (echoTankOwned_ != nullptr)
    {
        own_.setEchoTank(nullptr);
        delete echoTankOwned_; // rt-ok: message thread destruction
        echoTankOwned_ = nullptr;
    }
    retireQueue_.collect(std::numeric_limits<std::uint64_t>::max(), 0);
}

void XyFx::build(const ::fx::EffectRegistry& registry, ::fx::Instances instances)
{
    const auto all = ::fx::engineTypes(registry, ::fx::SlotKind::Master); // rt-ok: message thread, build()
    std::vector<const ::fx::EffectDescriptor*> types[2];                  // rt-ok: message thread, build()
    const auto add = [&](int kind, std::string_view id)
    {
        if (const int t = ::fx::typeIndexOf(all, id); t >= 0 && ::fx::typeIndexOf(types[kind], id) < 0)
            types[kind].push_back(all[static_cast<std::size_t>(t)]); // rt-ok: message thread, build()
    };
    for (const auto& e : kXyFxEffects)
        if (! e.looper && e.own == XyOwn::None)
        {
            add(0, e.id);
            if (! e.second.empty())
                add(1, e.second);
        }
    for (int kind = 0; kind < 2; ++kind)
        procs_[kind].build(::fx::SlotKind::Master, types[kind], instances);
    const auto defaults = [&](int kind, std::string_view id, Defaults& d, int base, int optBase)
    {
        const int t = ::fx::typeIndexOf(types[kind], id);
        const auto* set = ::fx::effectParams(id, ::fx::kSlotMaster);
        if (set == nullptr || t < 0)
            return t;
        for (const auto& p : set->params)
            if (p.k >= 0 && p.k < base::kKnobs)
                d.knobs[base + p.k] = ::fx::defaultFor(p, ::fx::kSlotMaster);
        const auto* desc = types[kind][static_cast<std::size_t>(t)];
        for (const auto& o : set->options)
        {
            const int which = optionIndexOf(*desc, id, o.key);
            if (which < 0 || which >= kOptions / 2)
                continue;
            d.options[optBase + which] = static_cast<int>(std::lround(o.defMaster));
            d.optionCount = std::max(d.optionCount, optBase + which + 1);
        }
        return t;
    };
    for (int i = 0; i < kXyFxCount; ++i)
    {
        const auto& x = kXyFxEffects[i];
        auto& d = defaults_[static_cast<std::size_t>(i)];
        d = {};
        type_[static_cast<std::size_t>(i)] = type2_[static_cast<std::size_t>(i)] = -1;
        if (x.looper)
            continue;
        if (const auto* spec = ownSpec(x.own))
        {
            for (int k = 0; k < 3; ++k)
                d.knobs[k] = spec->defaults[static_cast<std::size_t>(k)];
            for (int o = 0; o < spec->optionCount; ++o)
                d.options[o] = spec->options[static_cast<std::size_t>(o)].def;
            d.optionCount = spec->optionCount;
            continue;
        }
        type_[static_cast<std::size_t>(i)] = defaults(0, x.id, d, 0, 0);
        if (! x.second.empty())
            type2_[static_cast<std::size_t>(i)] = defaults(1, x.second, d, base::kKnobs, kOptions / 2);
        if (x.fullWet)
            d.knobs[5] = 1.0f;
    }
}

bool XyFx::prepare(double sampleRate, int maxBlock)
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    gainStep_ = static_cast<float>(1.0 / (kFadeSeconds * sampleRate_));
    nudgeLength_ = static_cast<int>(kNudgeSeconds * sampleRate_);
    limRel_ = static_cast<float>(
        std::exp(-static_cast<double>(kBlockFrames) / (dsp::xy_limiter::kReleaseSeconds * sampleRate_)));
    limGain_ = 1.0f;
    bool ok = true;
    for (auto& p : procs_)
    {
        ok = p.prepare(sampleRate_, maxBlock) && ok;
        p.setDisabled(true);
    }
    // Hybrid On-Demand contract (ADR-DSP-LIFECYCLE §6.2): 0 B eagerly allocated in prepare().
    if (XyHistoryRing* pending = pendingRing_.exchange(nullptr, std::memory_order_acq_rel); pending != nullptr)
        delete pending; // rt-ok: message thread prepare()
    if (XyEchoTank* pending = pendingEchoTank_.exchange(nullptr, std::memory_order_acq_rel); pending != nullptr)
        delete pending; // rt-ok: message thread prepare()
    if (ring_ != nullptr)
    {
        delete ring_; // rt-ok: message thread prepare()
        ring_ = nullptr;
    }
    if (echoTankOwned_ != nullptr)
    {
        own_.setEchoTank(nullptr);
        delete echoTankOwned_; // rt-ok: message thread prepare()
        echoTankOwned_ = nullptr;
    }
    ringInstalled_.store(false, std::memory_order_release);
    echoTankInstalled_.store(false, std::memory_order_release);
    own_.prepare(sampleRate_);
    frame_ = anchor_ = historyStart_ = 0;
    blockIndex_ = 0;
    historyWritesTotal_ = 0;
    ringPlace_.reset();
    routedOutput_ = 0;
    routedTracks_ = base::xy::kOutput;
    changingTracks_ = false;
    running_ = hardStopping_ = false;
    switchBridge_ = false;
    sleeping_ = true;
    busSleeping_ = false;
    idleBlocks_ = base::kIdleSleepHoldBlocks;
    gain_ = 0.0f;
    onField(XyField::Release, releaseMs_);
    select(effect_);
    effectAtomic_.store(effect_, std::memory_order_relaxed);
    return ok;
}

std::unique_ptr<XyHistoryRing> XyFx::makeHistoryRing() const
{
    auto r = std::make_unique<XyHistoryRing>(); // rt-ok: message thread on-demand allocation
    const auto frames = static_cast<std::size_t>(std::lround(kHistorySeconds * sampleRate_));
    r->frames = std::max<std::size_t>(frames, static_cast<std::size_t>(kWrapFrames + kBlockFrames * 2));
    r->l.assign(r->frames, 0.0f);
    r->r.assign(r->frames, 0.0f);
    return r;
}

std::unique_ptr<XyEchoTank> XyFx::makeEchoTank() const
{
    auto t = std::make_unique<XyEchoTank>(); // rt-ok: message thread on-demand allocation
    const auto frames = XyOwnFx::echoTankFrames(sampleRate_);
    t->delayL.assign(frames, 0.0f);
    t->delayR.assign(frames, 0.0f);
    return t;
}

std::size_t XyFx::collectRetired(std::uint64_t currentBlock)
{
    return retireQueue_.collect(currentBlock);
}

void XyFx::queueHistoryRing(XyHistoryRing* ring) noexcept
{
    if (XyHistoryRing* prev = pendingRing_.exchange(ring, std::memory_order_acq_rel); prev != nullptr)
        delete prev; // rt-ok: message thread replaces unconsumed pending ring
}

void XyFx::queueEchoTank(XyEchoTank* tank) noexcept
{
    if (XyEchoTank* prev = pendingEchoTank_.exchange(tank, std::memory_order_acq_rel); prev != nullptr)
        delete prev; // rt-ok: message thread replaces unconsumed pending tank
}

void XyFx::drainPendingBuffers(std::uint64_t blockIndex) noexcept
{
    if (XyHistoryRing* ring = pendingRing_.exchange(nullptr, std::memory_order_acq_rel); ring != nullptr)
    {
        if (xyUsesHistoryRing(effect_))
            installHistoryRing(ring, blockIndex);
        else
            (void)retireQueue_.retireObject(ring, blockIndex);
    }
    if (XyEchoTank* tank = pendingEchoTank_.exchange(nullptr, std::memory_order_acq_rel); tank != nullptr)
    {
        if (xyUsesEchoTank(effect_))
            installEchoTank(tank, blockIndex);
        else
            (void)retireQueue_.retireObject(tank, blockIndex);
    }
}

void XyFx::installHistoryRing(XyHistoryRing* ring, std::uint64_t blockIndex) noexcept
{
    if (ring == ring_)
        return;
    XyHistoryRing* old = ring_;
    ring_ = ring;
    ringInstalled_.store(ring_ != nullptr, std::memory_order_release);
    historyStart_ = frame_;
    ringPlace_.reset();
    if (old != nullptr)
        (void)retireQueue_.retireObject(old, blockIndex);
}

void XyFx::installEchoTank(XyEchoTank* tank, std::uint64_t blockIndex) noexcept
{
    if (tank == echoTankOwned_)
        return;
    XyEchoTank* old = echoTankOwned_;
    echoTankOwned_ = tank;
    own_.setEchoTank(tank);
    echoTankInstalled_.store(own_.echoTank() != nullptr, std::memory_order_release);
    if (old != nullptr)
        (void)retireQueue_.retireObject(old, blockIndex);
}

void XyFx::setBusSleeping(bool sleeping) noexcept
{
    busSleeping_ = sleeping;
    if (sleeping && ! running_ && ! engaged())
    {
        sleeping_ = true;
        idleBlocks_ = base::kIdleSleepHoldBlocks;
    }
    else if (! sleeping)
    {
        sleeping_ = false;
        idleBlocks_ = 0;
    }
}

dsp::DspLifecycleState XyFx::dspLifecycleState() const noexcept
{
    if (! playable() || routedTracks_ == 0 || routedOutput_ < 0)
        return dsp::DspLifecycleState::Off;
    if (hardStopping_)
        return dsp::DspLifecycleState::MutedBypassed;
    if (running_ || engaged())
        return dsp::DspLifecycleState::Active;
    if (sleeping_ || busSleeping_)
        return dsp::DspLifecycleState::Sleeping;
    if (idleBlocks_ > 0)
        return dsp::DspLifecycleState::Draining;
    return dsp::DspLifecycleState::Active;
}

int XyFx::knobX() const noexcept
{
    return xParam_ == -1 ? kXyFxEffects[effect_].kx : xParam_;
}
int XyFx::knobY() const noexcept
{
    return yParam_ == -1 ? kXyFxEffects[effect_].ky : yParam_;
}

void XyFx::setKnob(int k, float v) noexcept
{
    if (k >= 0 && k < base::kKnobs && type() >= 0)
        procs_[0].setParam(type(), k, v);
    else if (k >= base::kKnobs && k < kXyKnobs && pair())
        procs_[1].setParam(type2(), k - base::kKnobs, v);
}

void XyFx::setDisabled(bool off) noexcept
{
    const auto disable = [](::fx::FxProcessor& p, bool disabled) noexcept
    {
        if (! disabled && p.disabled())
        {
            if (auto* shell = p.shell(p.current()); shell != nullptr && shell->running())
            {
                if (p.current() == p.pending())
                    shell->activate();
                else
                    shell->clearNow();
            }
        }
        p.setDisabled(disabled);
    };
    disable(procs_[0], off);
    disable(procs_[1], off || ! pair());
}

bool XyFx::engaged() const noexcept
{
    return ! bypassed_ && routedTracks_ != 0 && ! hardStopping_ &&
           (touch_ || stripTouch_ || nudgeFrames_ > 0 || ((hold_ || latch_) && latched_));
}

void XyFx::stop() noexcept
{
    latched_ = false;
    nudgeFrames_ = 0;
    hardStopping_ = running_ || touch_ || stripTouch_;
}

void XyFx::routeOutput(std::uint16_t available, std::uint16_t groupB) noexcept
{
    const int next = (available & (1u << output_)) != 0 ? output_ : -1;
    const int tracks = base::xy::resolve(tracks_, groupB);
    if (tracks == 0)
        nudgeFrames_ = 0;
    changingTracks_ = next == routedOutput_ && tracks != routedTracks_ && running_;
    if (next == routedOutput_)
    {
        if (! changingTracks_ && tracks != routedTracks_)
        {
            historyStart_ = frame_;
            routedTracks_ = tracks;
        }
        return;
    }
    stop();
    if (running_ && routedOutput_ >= 0 && (available & (1u << routedOutput_)) != 0)
        return;
    if (running_ && ! processorless())
        setDisabled(true);
    running_ = wasOn_ = false;
    switchBridge_ = false;
    hardStopping_ = touch_ || stripTouch_;
    gain_ = 0.0f;
    historyStart_ = frame_;
    routedOutput_ = next;
    routedTracks_ = tracks;
}

void XyFx::setContact(bool& contact, bool on) noexcept
{
    if (on)
    {
        latched_ = false;
        sleeping_ = false;
        idleBlocks_ = 0;
    }
    else if (contact && (hold_ || latch_) && ! hardStopping_)
        latched_ = true;
    contact = on;
    if (! running_ && ! touch_ && ! stripTouch_)
        hardStopping_ = false;
}

void XyFx::select(int effect) noexcept
{
    const int next = std::clamp(effect, 0, kXyFxCount - 1);
    const auto& a = kXyFxEffects[effect_];
    const auto& b = kXyFxEffects[next];
    const bool aOwn = a.looper || a.own != XyOwn::None, bOwn = b.looper || b.own != XyOwn::None;
    if (running_ && (aOwn != bOwn || a.looper != b.looper || a.own != b.own || a.second.empty() != b.second.empty()))
    {
        if (! aOwn)
            setDisabled(true);
        running_ = false;
        switchBridge_ = gain_ > 0.0f;
    }
    effect_ = next;
    effectAtomic_.store(effect_, std::memory_order_relaxed);
    // Hybrid On-Demand retirement: deselecting a History / Echo mode retires its buffer off-RT.
    if (! xyUsesHistoryRing(effect_) && ring_ != nullptr)
        detachHistoryRing(blockIndex_);
    if (! xyUsesEchoTank(effect_) && echoTankOwned_ != nullptr)
        detachEchoTank(blockIndex_);
    if (bOwn)
    {
        procs_[0].requestType(-1);
        procs_[1].requestType(-1);
        return;
    }
    const int t = this->type();
    procs_[0].requestType(t);
    procs_[1].requestType(b.second.empty() ? -1 : type2());
    if (running_)
        procs_[1].setDisabled(! pair());
    if (t < 0)
        return;
    const auto& d = defaults_[static_cast<std::size_t>(effect_)];
    for (int k = 0; k < kXyKnobs; ++k)
        setKnob(k, d.knobs[k]);
    for (int i = 0; i < kOptions / 2; ++i)
    {
        if (i < d.optionCount)
            procs_[0].setOption(t, i, d.options[i]);
        if (pair() && kOptions / 2 + i < d.optionCount)
            procs_[1].setOption(type2(), i, d.options[kOptions / 2 + i]);
    }
    appliedKx_ = appliedKy_ = -1;
    pushXY();
}

void XyFx::restoreKnob(int k) noexcept
{
    if (k >= 0 && k < kXyKnobs)
        setKnob(k, defaults_[static_cast<std::size_t>(effect_)].knobs[k]);
}

void XyFx::pushXY() noexcept
{
    if (type() < 0)
        return;
    const int kx = knobX(), ky = knobY();
    if (appliedKx_ >= 0 && appliedKx_ != kx && appliedKx_ != ky)
        restoreKnob(appliedKx_);
    if (appliedKy_ >= 0 && appliedKy_ != kx && appliedKy_ != ky)
        restoreKnob(appliedKy_);
    if (kx >= 0)
        setKnob(kx, x_);
    if (ky >= 0)
        setKnob(ky, ky == kx ? x_ : y_);
    appliedKx_ = kx;
    appliedKy_ = ky;
}

void XyFx::setTargetRack(int rack) noexcept
{
    targetRack_ = rack < 0 ? -1 : std::min(rack, base::kRacks - 1);
}

void XyFx::onField(XyField field, float value, int b) noexcept
{
    const bool on = value >= 0.5f;
    switch (field)
    {
    case XyField::Effect:
        if (roundInt(value) != effect_)
            select(roundInt(value));
        break;
    case XyField::X:
    case XyField::Y:
        (field == XyField::X ? x_ : y_) = clamp01(value);
        if (b == 0 && ! touch_ && ! stripTouch_ && ! hardStopping_)
        {
            nudgeFrames_ = nudgeLength_;
            sleeping_ = false;
            idleBlocks_ = 0;
        }
        pushXY();
        break;
    case XyField::Touch:
        nudgeFrames_ = 0;
        setContact(touch_, on);
        break;
    case XyField::Hold:
        hold_ = on;
        if (! on && ! latch_)
            latched_ = false;
        break;
    case XyField::Mix:
        mix_ = clamp01(value / 100.0f);
        break;
    case XyField::XParam:
    case XyField::YParam:
        (field == XyField::XParam ? xParam_ : yParam_) = std::clamp(roundInt(value), kXyAxisOff, kXyKnobs - 1);
        pushXY();
        break;
    case XyField::Strip:
        if (! on && stripTouch_)
        {
            stripTouch_ = false;
            if (! running_ && ! touch_)
                hardStopping_ = false;
        }
        strip_ = on;
        break;
    case XyField::StripTouch:
        if (std::isfinite(value))
            onStrip(roundInt(value), on);
        break;
    case XyField::Release:
        releaseMs_ = std::clamp(std::isfinite(value) ? value : 0.0f, 0.0f, kXyReleaseMaxMs);
        releaseStep_ =
            std::min(gainStep_, static_cast<float>(1000.0 / (static_cast<double>(releaseMs_) * sampleRate_ + 1.0)));
        break;
    case XyField::Option:
    {
        if (b < 0)
            break;
        const int e = b / kOptions, which = b % kOptions;
        if (e >= kXyFxCount)
            break;
        auto& d = defaults_[static_cast<std::size_t>(e)];
        d.options[which] = roundInt(value);
        d.optionCount = std::max(d.optionCount, which + 1);
        if (e == effect_ && which < kOptions / 2 && type() >= 0)
            procs_[0].setOption(type(), which, d.options[which]);
        else if (e == effect_ && which >= kOptions / 2 && pair())
            procs_[1].setOption(type2(), which - kOptions / 2, d.options[which]);
        break;
    }
    case XyField::Reverse:
        reverse_ = value >= 0.5f;
        break;
    case XyField::Output:
        output_ = std::clamp(roundInt(value), 0, mix::kOutAssigns - 1);
        break;
    case XyField::Tracks:
        tracks_ = std::clamp(roundInt(value), base::xy::kGroupB, base::xy::kAllTracks);
        break;
    case XyField::Limiter:
        limiter_ = on;
        if (! on)
            limGain_ = 1.0f;
        break;
    case XyField::Latch:
        latch_ = on;
        if (! latch_ && ! hold_ && ! touch_ && ! stripTouch_)
            latched_ = false;
        break;
    case XyField::Bypass:
        bypassed_ = on;
        if (bypassed_)
        {
            nudgeFrames_ = 0;
            if (! touch_ && ! stripTouch_)
                latched_ = false;
        }
        break;
    case XyField::TargetRack:
        setTargetRack(roundInt(value));
        break;
    case XyField::Count:
        break;
    }
}

void XyFx::onStrip(int position, bool contact) noexcept
{
    if (contact)
    {
        x_ = y_ = clamp01(static_cast<float>(position) / 127.0f);
        pushXY();
    }
    setContact(stripTouch_, contact);
}

float XyFx::looperAxis(int knob, float otherwise) const noexcept
{
    if (knobX() == knob)
        return x_;
    if (knobY() == knob)
        return y_;
    return otherwise;
}

float XyFx::ownKnob(int k) const noexcept
{
    return looperAxis(k, defaults_[static_cast<std::size_t>(effect_)].knobs[k]);
}

void XyFx::startOwn() noexcept
{
    switch (own())
    {
    case XyOwn::Repeat:
        startLoop();
        break;
    case XyOwn::TapeStop:
        anchor_ = frame_;
        head_ = 0.0;
        tapeElapsed_ = 0;
        tapeGain_ = 1.0f;
        break;
    default:
        if (looper())
            startLoop();
        else
            own_.start(own());
        break;
    }
}

void XyFx::tapeBlock(float* l, float* r) noexcept
{
    if (ring_ == nullptr || ring_->frames == 0)
        return;
    const double total = static_cast<double>(tapeStopSeconds(ownKnob(0))) * sampleRate_;
    const double power = 1.0 + 2.0 * static_cast<double>(ownKnob(1));
    double elapsed = base::toDouble(tapeElapsed_);
    tapeElapsed_ += kBlockFrames;
    if (elapsed >= total && tapeGain_ == 0.0f)
    {
        std::fill_n(l, kBlockFrames, 0.0f);
        std::fill_n(r, kBlockFrames, 0.0f);
        return;
    }
    const double span = std::clamp(total - elapsed, 1.0, static_cast<double>(kBlockFrames));
    const auto speed = [total, power](double t) noexcept
    { return t >= total ? 0.0 : std::pow(1.0 - t / total, power); };
    double rate = speed(elapsed);
    const double mid = speed(elapsed + 0.5 * span), end = speed(elapsed + span);
    const double bend = 2.0 * (rate + end - 2.0 * mid);
    const double curvature = bend / (span * span);
    double delta = (end - rate - bend) / span + curvature;
    const double fade = 0.004 * sampleRate_;
    const float step = static_cast<float>(1.0 / fade);
    const bool taper = tapeGain_ < 1.0f || elapsed + kBlockFrames >= total - fade;
    const auto size = static_cast<std::int64_t>(ring_->frames);
    const StereoRing ring{ring_->l.data(), ring_->r.data(), ring_->frames,
                          base::toDouble(ringPlace_.wrap(anchor_, size))};
    for (int n = 0; n < kBlockFrames; ++n, ++elapsed)
    {
        ring.read(ring.start + head_, head_ >= 1.0 && head_ + 2.0 <= elapsed, l[n], r[n]);
        if (taper)
        {
            tapeGain_ = elapsed >= total - fade ? std::max(0.0f, tapeGain_ - step) : std::min(1.0f, tapeGain_ + step);
            l[n] *= tapeGain_;
            r[n] *= tapeGain_;
        }
        if (elapsed < total)
            head_ += std::max(0.0, rate);
        rate += delta;
        delta += 2.0 * curvature;
    }
}

int XyFx::loopLength(double beats) const noexcept
{
    if (ring_ == nullptr || ring_->frames <= static_cast<std::size_t>(kWrapFrames + kBlockFrames))
        return kBlockFrames;
    const double bpm = (block_ != nullptr && std::isfinite(block_->bpm) && block_->bpm > 0.0)
                           ? block_->bpm
                           : 120.0; // lint-ok: stopped tempo
    double len = beats * 60.0 / bpm * sampleRate_;
    const double room = static_cast<double>(ring_->frames) - kWrapFrames - kBlockFrames;
    if (! std::isfinite(len) || len <= 1.0 || ! std::isfinite(room) || room <= 1.0)
        return kBlockFrames;
    while (len > room && len > 1.0)
        len *= 0.5;
    const double maxInt = static_cast<double>(std::numeric_limits<int>::max());
    return std::max(1, static_cast<int>(std::clamp(len, 1.0, maxInt)));
}

void XyFx::startLoop() noexcept
{
    anchor_ = frame_;
    head_ = 0.0;
    repeatGain_ = 1.0f;
    loopLen_ = 0;
    if (ring_ != nullptr && ring_->frames > static_cast<std::size_t>(kWrapFrames + kBlockFrames) && block_ != nullptr &&
        block_->playing && std::isfinite(block_->ppqStart) && std::isfinite(block_->ppqEnd) &&
        block_->ppqEnd > block_->ppqStart)
    {
        const double ppqPerFrame = (block_->ppqEnd - block_->ppqStart) / kBlockFrames;
        const auto history = static_cast<std::int64_t>(ring_->frames) - kWrapFrames - kBlockFrames;
        if (std::isfinite(ppqPerFrame) && ppqPerFrame > 0.0)
        {
            const double nearest = std::round(block_->ppqStart);
            const double rawOffset = (nearest - block_->ppqStart) / ppqPerFrame;
            if (std::isfinite(rawOffset))
            {
                constexpr double kMaxI64 = 9223372036854774784.0; // largest double < 2^63
                const double maxForward =
                    frame_ > 0
                        ? std::min(kMaxI64, static_cast<double>(std::numeric_limits<std::int64_t>::max() - frame_))
                        : kMaxI64;
                const double clampedOffset = std::clamp(rawOffset, -static_cast<double>(history), maxForward);
                const auto offset = static_cast<std::int64_t>(std::llround(clampedOffset));
                const std::int64_t safeOffset = std::max(offset, -history);
                if (safeOffset > 0 && frame_ > std::numeric_limits<std::int64_t>::max() - safeOffset)
                    anchor_ = std::numeric_limits<std::int64_t>::max();
                else if (safeOffset < 0 && frame_ < std::numeric_limits<std::int64_t>::min() - safeOffset)
                    anchor_ = historyStart_;
                else
                    anchor_ = std::max(historyStart_, frame_ + safeOffset);
            }
        }
    }
    preRoll_ = static_cast<int>(std::min<std::int64_t>(kWrapFrames, anchor_ - historyStart_));
}

bool XyFx::loopBlock(float* l, float* r, int length, float speed, float decay) noexcept
{
    if (ring_ == nullptr || ring_->frames == 0 || length <= 0)
        return false;
    const auto size = static_cast<std::int64_t>(ring_->frames);
    const bool jump = loopLen_ != 0 && length != loopLen_ &&
                      (head_ >= length || head_ > loopLen_ - std::min(kWrapFrames, loopLen_ / 4));
    loopLen_ = length;
    const double len = loopLen_;
    const int pre = std::min(preRoll_, loopLen_ / 4);
    const int fade = pre > 0 ? pre : std::min(kBlockFrames, loopLen_ / 4);
    const float nextGain = 1.0f - 0.5f * decay;
    const StereoRing ring{ring_->l.data(), ring_->r.data(), ring_->frames,
                          base::toDouble(ringPlace_.wrap(anchor_, size))};
    const double elapsed = base::toDouble(frame_ - anchor_);
    if (head_ >= len)
    {
        head_ -= len * base::floorExact(head_ / len);
        repeatGain_ *= nextGain;
    }
    else if (head_ < 0.0)
    {
        head_ += len * base::ceilExact(-head_ / len);
    }
    const double end = head_ + static_cast<double>(speed) * kBlockFrames;
    const double high = std::max(head_, end);
    if (std::min(head_, end) >= 1.0 && high <= len - std::max(2, fade) && high + 2.0 <= elapsed)
    {
        double pos = ring.start + head_;
        for (int n = 0; n < kBlockFrames; ++n)
        {
            ring.read(pos, true, l[n], r[n]);
            l[n] *= repeatGain_;
            r[n] *= repeatGain_;
            pos += static_cast<double>(speed);
        }
        head_ = end;
        return jump;
    }
    for (int n = 0; n < kBlockFrames; ++n)
    {
        const double now = elapsed + n;
        if (now < 0.0)
            continue;
        if (head_ <= now)
            ring.read(ring.start + head_, head_ >= 1.0 && head_ + 2.0 <= std::min(now, len), l[n], r[n]);
        const double toEnd = len - head_;
        if (toEnd < fade)
        {
            float left, right;
            double pos = pre > 0 ? ring.start - toEnd : ring.start;
            if (pos < 0.0)
                pos += static_cast<double>(ring.size);
            ring.read(pos, false, left, right);
            const float w = static_cast<float>(toEnd / fade);
            const float next = (1.0f - w) * nextGain;
            l[n] = l[n] * w + left * next;
            r[n] = r[n] * w + right * next;
        }
        l[n] *= repeatGain_;
        r[n] *= repeatGain_;
        head_ += static_cast<double>(speed);
        const bool wrapped = head_ >= len || head_ < 0.0;
        if (head_ >= len)
            head_ -= len * base::floorExact(head_ / len);
        else if (head_ < 0.0)
            head_ += len * base::ceilExact(-head_ / len);
        if (wrapped && decay > 0.0f)
            repeatGain_ *= nextGain;
    }
    return jump;
}

void XyFx::writeHistoryBlock(const float* l, const float* r) noexcept
{
    const auto size = static_cast<std::int64_t>(ring_->frames);
    const auto at = static_cast<std::size_t>(ringPlace_.at(frame_, size, kBlockFrames));
    const std::size_t first = std::min<std::size_t>(static_cast<std::size_t>(kBlockFrames), ring_->frames - at);
    std::memcpy(&ring_->l[at], l, sizeof(float) * first);
    std::memcpy(&ring_->r[at], r, sizeof(float) * first);
    if (first < static_cast<std::size_t>(kBlockFrames))
    {
        const std::size_t rem = static_cast<std::size_t>(kBlockFrames) - first;
        std::memcpy(&ring_->l[0], l + first, sizeof(float) * rem);
        std::memcpy(&ring_->r[0], r + first, sizeof(float) * rem);
    }
    ++historyWritesTotal_;
}

float XyFx::limitBlock(float* l, float* r) noexcept
{
    namespace xl = dsp::xy_limiter;
    const float peak = stereoPeak(l, r);
    const float target = xl::targetFor(peak);
    const float g0 = std::min(limGain_, target);
    if (g0 == 1.0f)
        return peak;
    const float g1 = std::min(target, xl::releaseBlock(g0, limRel_));
    xl::vec::applyRamp(l, r, kBlockFrames, g0, (g1 - g0) / static_cast<float>(kBlockFrames));
    limGain_ = g1;
    return -1.0f;
}

void XyFx::process(float* l, float* r) noexcept
{
    blockIndex_ = block_ != nullptr ? block_->blockIndex : (blockIndex_ + 1);
    if (hardStopping_ && ! running_ && ! touch_ && ! stripTouch_)
        hardStopping_ = false;
    const bool inputSilent = dsp::isPairSilentBelow(l, r, kBlockFrames, base::kIdleSleepThreshold);
    inPeak_ = inputSilent ? 0.0f : stereoPeak(l, r);
    const bool on = engaged() && ! changingTracks_;
    if (on || running_)
    {
        idleBlocks_ = 0;
        sleeping_ = false;
    }
    else if (inputSilent || busSleeping_)
    {
        if (idleBlocks_ < base::kIdleSleepHoldBlocks)
            ++idleBlocks_;
        if (idleBlocks_ >= base::kIdleSleepHoldBlocks || busSleeping_)
            sleeping_ = true;
    }
    else
    {
        idleBlocks_ = 0;
        sleeping_ = false;
    }

    // Hybrid On-Demand HistoryRing write: ONLY when History mode is armed AND NOT sleeping.
    if (ring_ != nullptr && xyUsesHistoryRing(effect_))
    {
        if (running_ && (looper() || own() == XyOwn::Repeat) && (wasOn_ || ! on) &&
            frame_ + kBlockFrames > anchor_ + static_cast<std::int64_t>(ring_->frames) - preRoll_)
            historyStart_ = frame_ + kBlockFrames;
        else if (! sleeping_ && ! busSleeping_)
            writeHistoryBlock(l, r);
    }

    nudgeFrames_ = nudgeFrames_ > kBlockFrames ? nudgeFrames_ - kBlockFrames : 0;
    const float target = on && playable() ? mix_ : 0.0f;
    bool bridge = false;
    if (! running_)
    {
        if (target <= 0.0f || ctx_ == nullptr)
        {
            if (gain_ > 0.0f && ctx_ != nullptr)
            {
                const float down = hardStopping_ || changingTracks_ ? gainStep_ : releaseStep_;
                for (int n = 0; n < kBlockFrames; ++n)
                {
                    gain_ = std::max(0.0f, gain_ - down);
                    l[n] = l[n] + (lastWetL_ - l[n]) * gain_;
                    r[n] = r[n] + (lastWetR_ - r[n]) * gain_;
                }
                if (gain_ <= 0.0f)
                    switchBridge_ = false;
                outPeak_ = stereoPeak(l, r);
            }
            else
            {
                gain_ = 0.0f;
                switchBridge_ = false;
                outPeak_ = inPeak_;
            }
            frame_ += kBlockFrames;
            return;
        }
        limGain_ = 1.0f;
        if (processorless())
            startOwn();
        else
            setDisabled(false);
        running_ = true;
        if (switchBridge_)
        {
            bridge = true;
            switchBridge_ = false;
        }
    }
    else if (processorless() && on && ! wasOn_)
    {
        startOwn();
        bridge = true;
    }
    if (! processorless() && ctx_ == nullptr)
    {
        running_ = false;
        wasOn_ = false;
        gain_ = 0.0f;
        switchBridge_ = false;
        outPeak_ = inPeak_;
        frame_ += kBlockFrames;
        return;
    }
    wasOn_ = on;
    const bool fullWet = gain_ == 1.0f && target == 1.0f;
    if (! fullWet)
    {
        std::memcpy(dryL_, l, sizeof dryL_);
        std::memcpy(dryR_, r, sizeof dryR_);
    }
    if (looper())
    {
        const float rate = looperSpeed(looperAxis(kLooperSpeed, 0.5f));
        const bool back = reverse_ || looperReverse(looperAxis(kLooperDirection, 0.0f));
        const double beats = kLooperBeats[looperStep(looperAxis(kLooperLength, kLooperDefaultLength))];
        bridge |= loopBlock(l, r, loopLength(beats), back ? -rate : rate, 0.0f);
    }
    else if (own() == XyOwn::Repeat)
    {
        const auto division = stepOf<std::size(kRepeatBeats)>(ownKnob(0));
        bridge |= loopBlock(l, r, loopLength(kRepeatBeats[division]), 1.0f, ownKnob(1));
    }
    else if (own() == XyOwn::TapeStop)
        tapeBlock(l, r);
    else if (own() != XyOwn::None)
    {
        XyOwnBlock b;
        for (int k = 0; k < 3; ++k)
            b.knob[k] = ownKnob(k);
        const auto& d = defaults_[static_cast<std::size_t>(effect_)];
        b.option[0] = d.options[0];
        b.option[1] = d.options[1];
        b.sampleRate = sampleRate_;
        if (block_ != nullptr)
        {
            b.bpm = block_->bpm;
            b.playing = block_->playing;
            b.ppqStart = block_->ppqStart;
            b.ppqEnd = block_->ppqEnd;
        }
        own_.process(own(), l, r, b);
    }
    else
    {
        procs_[0].process(l, r, *ctx_);
        if (pair())
            procs_[1].process(l, r, *ctx_);
    }
    using base::simd::F32x4;
    if (bridge)
    {
        const auto a = F32x4::splat(lastWetL_), b = F32x4::splat(lastWetR_);
        constexpr float step = 1.0f / kBlockFrames;
        auto w = F32x4::set(step, 2 * step, 3 * step, 4 * step);
        for (int n = 0; n < kBlockFrames; n += 4)
        {
            (a + (F32x4::load(l + n) - a) * w).store(l + n);
            (b + (F32x4::load(r + n) - b) * w).store(r + n);
            w = w + F32x4::splat(4 * step);
        }
    }
    lastWetL_ = l[kBlockFrames - 1];
    lastWetR_ = r[kBlockFrames - 1];
    const float wetPeak = limiter_ ? limitBlock(l, r) : -1.0f;
    if (fullWet)
        outPeak_ = wetPeak >= 0.0f ? wetPeak : stereoPeak(l, r);
    else
    {
        auto peak = F32x4::zero();
        alignas(16) float ramp[kBlockFrames];
        const bool moving = gain_ != target;
        if (gain_ < target)
            for (auto& g : ramp)
                g = gain_ = std::min(target, gain_ + gainStep_);
        else if (moving)
        {
            const float down = on || hardStopping_ || changingTracks_ ? gainStep_ : releaseStep_;
            for (auto& g : ramp)
                g = gain_ = std::max(target, gain_ - down);
        }
        for (int n = 0; n < kBlockFrames; n += 4)
        {
            const auto g = moving ? F32x4::load(ramp + n) : F32x4::splat(target);
            const auto dl = F32x4::load(dryL_ + n), dr = F32x4::load(dryR_ + n);
            const auto left = dl + (F32x4::load(l + n) - dl) * g;
            const auto right = dr + (F32x4::load(r + n) - dr) * g;
            left.store(l + n);
            right.store(r + n);
            peak = max(peak, max(abs(left), abs(right)));
        }
        outPeak_ = horizontalMax(peak);
    }
    if (! on && gain_ <= 0.0f)
    {
        if (! processorless())
            setDisabled(true);
        running_ = false;
        wasOn_ = false;
    }
    frame_ += kBlockFrames;
}
} // namespace engine::fxbank
