#include "engine/mix/Mixer.h"

#include <algorithm>
#include <bit>

#include "base/simd/F32x4.h"
#include "dsp/BlockOps.h"
#include "dsp/GainLaw.h"
#include "engine/afs/AnalogFilterSlot.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/SidechainGraph.h"
#include "engine/mix/TrackSlot.h"
#include "engine/parallel/ForkJoin.h"

#include <cmath>
#include <cstring>
#include <limits>

namespace engine::mix
{
namespace
{
constexpr int kN = kBlockFrames;

int roundIndex(float v) noexcept
{
    if (! (v == v)) // NaN
        return 0;
    return static_cast<int>(v < 0.0f ? v - 0.5f : v + 0.5f);
}

int clampi(int v, int lo, int hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }

// Linear balance (track_mix.pan_gains, F097): 0 dB in the centre, no cross-feed.
void panGains(int p, float& l, float& r) noexcept
{
    l = r = 1.0f;
    if (p < 0)
        r = static_cast<float>(p + 64) * 0.015625f;
    else if (p > 0)
        l = static_cast<float>(64 - p) * 0.015625f;
}

float faderGain(int index) noexcept { return dsp::GainLaw::gain(index); }
float sendGain(int index) noexcept { return dsp::GainLaw::gain(index) * 0.5f; } // 127 → 1.0, 100 → 0.5

StripParams sanitise(StripParams p) noexcept
{
    p.volume = static_cast<std::uint8_t>(p.volume > 127 ? 127 : p.volume);
    p.send = static_cast<std::uint8_t>(p.send > 127 ? 127 : p.send);
    p.sendB = static_cast<std::uint8_t>(p.sendB > 127 ? 127 : p.sendB);
    p.pan = static_cast<std::int8_t>(clampi(p.pan, -64, 64));
    p.sendChannel = static_cast<std::uint8_t>(p.sendChannel > 1 ? 1 : p.sendChannel);
    return p;
}

RackBusParams sanitiseRack(RackBusParams p) noexcept
{
    p.volume = static_cast<std::uint8_t>(p.volume > 127 ? 127 : p.volume);
    p.send = static_cast<std::uint8_t>(p.send > 127 ? 127 : p.send);
    p.sendB = static_cast<std::uint8_t>(p.sendB > 127 ? 127 : p.sendB);
    p.pan = static_cast<std::int8_t>(clampi(p.pan, -64, 64));
    return p;
}

void sanitizeChannel(float* x, int n) noexcept
{
    using base::simd::F32x4;
    using base::simd::M32x4;
    const F32x4 lo = F32x4::splat(base::kDenormalThreshold);
    const F32x4 hi = F32x4::splat(std::numeric_limits<float>::max());
    const F32x4 zero = F32x4::zero();
    const int body = n - n % 4;
    for (int i = 0; i < body; i += 4)
    {
        const F32x4 v = F32x4::load(x + i);
        const F32x4 a = abs(v);
        const M32x4 ok = greaterEqual(a, lo) & lessEqual(a, hi);
        select(ok, v, zero).store(x + i);
    }
    for (int i = body; i < n; ++i)
    {
        const float v = x[i];
        const float a = v < 0.0f ? -v : v;
        x[i] = (a >= base::kDenormalThreshold && a <= std::numeric_limits<float>::max()) ? v : 0.0f;
    }
}

void sanitizeBlock(float* l, float* r, int n) noexcept
{
    sanitizeChannel(l, n);
    sanitizeChannel(r, n);
}

// dst = src × ramp (in place when dst == src); skips the multiply when the ramp is idle at exactly 1.
void applyGain(GainRamp& g, float* gainBuf, float* dstL, float* dstR, const float* srcL, const float* srcR) noexcept
{
    if (g.idle())
    {
        const float v = g.current();
        if (v == 1.0f)
        {
            if (dstL != srcL)
            {
                std::memcpy(dstL, srcL, sizeof(float) * kN);
                std::memcpy(dstR, srcR, sizeof(float) * kN);
            }
            return;
        }
        dsp::scale(dstL, srcL, v, kN);
        dsp::scale(dstR, srcR, v, kN);
        return;
    }
    g.fill(gainBuf, kN);
    if (dstL != srcL)
    {
        std::memcpy(dstL, srcL, sizeof(float) * kN);
        std::memcpy(dstR, srcR, sizeof(float) * kN);
    }
    dsp::multiply(dstL, gainBuf, kN);
    dsp::multiply(dstR, gainBuf, kN);
}

void storeMeter(MeterBlock& m, int index, const kernels::StereoMeter& v) noexcept
{
    m.peak[index][0] = v.peakL;
    m.peak[index][1] = v.peakR;
    m.sumSq[index][0] = v.sumL;
    m.sumSq[index][1] = v.sumR;
    if (v.peakL >= 1.0f || v.peakR >= 1.0f)
        m.clip |= 1u << index;
}

void computeSendBTap(const StereoBlock& src, StereoBlock& dst, const float* muteGain, bool rampPan,
                     const float* panLGain, const float* panRGain, float constPanL, float constPanR,
                     GainRamp& sendBRamp) noexcept
{
    alignas(16) float sbGain[kN];
    const bool sbRamp = ! sendBRamp.idle();
    if (sbRamp)
        sendBRamp.fill(sbGain, kN);
    const float sbConst = sendBRamp.current();

    using base::simd::F32x4;
    using base::simd::M32x4;
    const F32x4 lo = F32x4::splat(base::kDenormalThreshold);
    const F32x4 hi = F32x4::splat(std::numeric_limits<float>::max());
    const F32x4 zero = F32x4::zero();
    const F32x4 cpl = F32x4::splat(constPanL);
    const F32x4 cpr = F32x4::splat(constPanR);
    const F32x4 csb = F32x4::splat(sbConst);

    for (int i = 0; i < kN; i += 4)
    {
        F32x4 xl = F32x4::load(src.l + i);
        F32x4 xr = F32x4::load(src.r + i);
        const F32x4 al = abs(xl);
        const F32x4 ar = abs(xr);
        const M32x4 okl = (greaterEqual(al, lo) & lessEqual(al, hi)) | lessEqual(al, zero);
        const M32x4 okr = (greaterEqual(ar, lo) & lessEqual(ar, hi)) | lessEqual(ar, zero);
        xl = select(okl, xl, zero) * (rampPan ? F32x4::load(panLGain + i) : cpl);
        xr = select(okr, xr, zero) * (rampPan ? F32x4::load(panRGain + i) : cpr);
        if (muteGain != nullptr)
        {
            const F32x4 mg = F32x4::load(muteGain + i);
            xl = xl * mg;
            xr = xr * mg;
        }
        const F32x4 gs = sbRamp ? F32x4::load(sbGain + i) : csb;
        (xl * gs).store(dst.l + i);
        (xr * gs).store(dst.r + i);
    }
}
} // namespace

// ---- SoftLimiter ----

SoftLimiter::SoftLimiter() noexcept
{
    const double t = std::pow(10.0, -3.0 / 20.0);
    const double c = std::pow(10.0, -0.3 / 20.0);
    threshold_ = static_cast<float>(t);
    ceiling_ = static_cast<float>(c);
    if (static_cast<double>(ceiling_) > c)
        ceiling_ = std::nextafter(ceiling_, 0.0f); // the ceiling is never above −0.3 dBFS
    const double d = c - static_cast<double>(threshold_);
    scale_ = static_cast<float>(kTable / static_cast<double>(kRange) / d);
    for (int k = 0; k <= kTable; ++k)
    {
        const double u = k * static_cast<double>(kRange) / kTable;
        const float y = static_cast<float>(static_cast<double>(threshold_) + d * std::tanh(u));
        table_[k] = y < ceiling_ ? y : ceiling_;
    }
}

float SoftLimiter::shape(float x) const noexcept
{
    const float a = x < 0.0f ? -x : x;
    if (! (a > threshold_))
        return x;
    float u = (a - threshold_) * scale_;
    u = u < static_cast<float>(kTable) ? u : static_cast<float>(kTable);
    int i = static_cast<int>(u);
    i = i < kTable - 1 ? i : kTable - 1;
    const float f = u - static_cast<float>(i);
    const float t0 = table_[i], t1 = table_[i + 1];
    float y = t0 + f * (t1 - t0);
    y = y < ceiling_ ? y : ceiling_;
    return x < 0.0f ? -y : y;
}

void SoftLimiter::processChannel(float* x, int n) const noexcept
{
    if (dsp::peakAbs(x, n) <= threshold_)
        return; // transparent below −3 dBFS: nothing to do (the usual block)
    for (int i = 0; i < n; ++i)
        x[i] = shape(x[i]);
}

void SoftLimiter::process(float* l, float* r, int n) noexcept
{
    processChannel(l, n);
    processChannel(r, n);
}

float outputTrimGain(int index) noexcept
{
    static const std::array<float, 1024> table = [] {
        std::array<float, 1024> t {};
        for (int i = 1; i < 1024; ++i)
            t[static_cast<std::size_t>(i)] =
                static_cast<float>(std::pow(10.0, (-60.0 + (i - 1) * (60.0 / 1022.0)) / 20.0));
        return t;
    }();
    return table[static_cast<std::size_t>(clampi(index, 0, 1023))];
}

// ---- Mixer ----

Mixer::Mixer() noexcept
{
    (void) dsp::GainLaw::gain(0); // build the lazy tables here (message thread), never first on the audio thread
    (void) outputTrimGain(0);
    audible_.fill(0xFFFFu);
    for (auto& sc : trackRackBus_)
        sc.fill(-1);
    for (int s = 0; s < kScenes; ++s)
    {
        for (int t = 0; t < kTracks; ++t)
            retarget(s, t, 0);
        updateGates(s, 0);
    }
    for (int r = 0; r < kRackBuses; ++r)
        retargetRack(r, 0);
    updateRackGates(0);
    prepare(44100.0, kN);
}

void Mixer::prepare(double, int)
{
    // Every ramp lands on its target: the mixer starts settled at its parameters (our choice: no start-up ramps —
    // the research model's smoothers start at 1.0 and its mute fades in over the first 128 samples).
    for (int s = 0; s < kScenes; ++s)
    {
        const auto si = static_cast<std::size_t>(s);
        for (int t = 0; t < kTracks; ++t)
        {
            const auto ti = static_cast<std::size_t>(t);
            for (auto& r : ramps_[si][ti])
                r.reset(r.target());
            sendBRamps_[si][ti].reset(sendBRamps_[si][ti].target());
            mute_[si][ti].reset(((audible_[si] >> t) & 1u) == 0);
        }
    }
    for (int r = 0; r < kRackBuses; ++r)
    {
        for (auto& lane : rackRamps_[static_cast<std::size_t>(r)])
            lane.reset(lane.target());
        rackSendBRamps_[static_cast<std::size_t>(r)].reset(rackSendBRamps_[static_cast<std::size_t>(r)].target());
        rackMute_[static_cast<std::size_t>(r)].reset(((audibleRacks_ >> r) & 1u) == 0);
    }
    busyRamps_.fill(0);
    busySendBRamps_.fill(0);
    unsettledMutes_.fill(0);
    hardCut_.fill(0);
    busyRackTrackMask_ = 0;
    busyRackRamps_ = 0;
    busyRackSendBRamps_ = 0;
    unsettledRackMutes_ = 0;
    rackOut_ = 0;
    rackResult_.fill({});
    rackTrackSummary_.fill({});
    for (auto& row : trackPeak_)
        row.fill(0.0f);
    returnRamp_.reset(faderGain(global(GlobalParam::SendReturnVolume)));
    returnBRamp_.reset(faderGain(global(GlobalParam::SendBReturnVolume)));
    masterRamp_.reset(faderGain(global(GlobalParam::MasterVolume)));
    trimRamp_.reset(outputTrimGain(global(GlobalParam::OutputTrim)));
    return_.clear();
    returnB_.clear();
    returnActive_ = false;
    returnBActive_ = false;
    sendUsed_ = false;
    sendBUsed_ = false;
    sendBIdleBlocks_ = 0;
    sendBSleeping_ = false;
    lastSendBFx_ = nullptr;
    meters_ = {};
    metersDirty_ = false;
    rackMetersDirty_ = false;
    mainBusDirty_ = true;
    lastMainBusBuffers_ = nullptr;
}

const StripParams& Mixer::strip(int scene, int track) const noexcept
{
    return params_[static_cast<std::size_t>(clampi(scene, 0, kScenes - 1))]
                  [static_cast<std::size_t>(clampi(track, 0, kTracks - 1))];
}

StripParams Mixer::applied(int rack, int track) const noexcept
{
    return effective(clampi(rack, 0, kScenes - 1), clampi(track, 0, kTracks - 1));
}

bool Mixer::stepsMuted(int rack, int track) const noexcept
{
    return rack >= 0 && rack < kScenes && track >= 0 && track < kTracks &&
           ((stepMuted_[static_cast<std::size_t>(rack)] >> track) & 1u) != 0;
}

std::uint16_t Mixer::audibleMask(int rack) const noexcept
{
    return (rack >= 0 && rack < kScenes) ? audible_[static_cast<std::size_t>(rack)] : 0u;
}

void Mixer::updateBusyRackTrackBit(int rack) noexcept
{
    const auto ri = static_cast<std::size_t>(rack);
    const bool busy =
        busyRamps_[ri] != 0u || busySendBRamps_[ri] != 0u || unsettledMutes_[ri] != 0u || hardCut_[ri] != 0u;
    if (busy)
        busyRackTrackMask_ = static_cast<std::uint16_t>(busyRackTrackMask_ | (1u << rack));
    else
        busyRackTrackMask_ = static_cast<std::uint16_t>(busyRackTrackMask_ & ~(1u << rack));
}

void Mixer::setTrackRackBus(int scene, int track, int rackBus) noexcept
{
    if (scene < 0 || scene >= kScenes || track < 0 || track >= kTracks)
        return;
    if (rackBus < -1 || rackBus >= kRackBuses)
        return;
    const auto si = static_cast<std::size_t>(scene);
    trackRackBus_[si][static_cast<std::size_t>(track)] = static_cast<std::int8_t>(rackBus);
    if (rackBus >= 0)
    {
        sceneHasRackBus_ = static_cast<std::uint16_t>(sceneHasRackBus_ | (1u << scene));
    }
    else
    {
        bool any = false;
        for (int t = 0; t < kTracks; ++t)
            if (trackRackBus_[si][static_cast<std::size_t>(t)] >= 0)
            {
                any = true;
                break;
            }
        if (any)
            sceneHasRackBus_ = static_cast<std::uint16_t>(sceneHasRackBus_ | (1u << scene));
        else
            sceneHasRackBus_ = static_cast<std::uint16_t>(sceneHasRackBus_ & ~(1u << scene));
    }
}

int Mixer::trackRackBus(int scene, int track) const noexcept
{
    if (scene < 0 || scene >= kScenes || track < 0 || track >= kTracks)
        return -1;
    return trackRackBus_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)];
}

void Mixer::setRackBus(int /*scene*/, int rack, const RackBusParams& p, int frame) noexcept
{
    if (rack < 0 || rack >= kRackBuses)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const RackBusParams clean = sanitiseRack(p);
    const bool gateChanged = (rackParams_[ri].mute != clean.mute || rackParams_[ri].solo != clean.solo);
    rackParams_[ri] = clean;
    retargetRack(rack, frame);
    if (gateChanged)
        updateRackGates(frame);
}

const RackBusParams& Mixer::rackBus(int rack) const noexcept
{
    return rackParams_[static_cast<std::size_t>(clampi(rack, 0, kRackBuses - 1))];
}

StripParams Mixer::effective(int rack, int track) const noexcept
{
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    StripParams p = params_[ri][ti];
    const LockState& l = locks_[ri][ti];
    if (l.mask & 1u)
        p.volume = static_cast<std::uint8_t>(clampi(roundIndex(l.volume), 0, 127));
    if (l.mask & 2u)
        p.pan = static_cast<std::int8_t>(clampi(roundIndex(l.pan), -64, 64));
    if (l.mask & 4u)
        p.send = static_cast<std::uint8_t>(clampi(roundIndex(l.send), 0, 127));
    if (l.mask & 8u)
        p.mute = l.mute;
    // Modulation on top of the stored or locked value: an override replaces it, the offsets add, one clamp.
    const auto& m = mod_[ri][ti];
    const auto& o = override_[ri][ti];
    const std::uint8_t ov = overridden_[ri][ti];
    const auto modded = [&](int w, int base, int lo, int hi) noexcept {
        const auto wi = static_cast<std::size_t>(w);
        if ((ov >> w) & 1u)
            return clampi(roundIndex(o[wi] + m[wi]), lo, hi);
        return m[wi] != 0.0f ? clampi(base + roundIndex(m[wi]), lo, hi) : base;
    };
    p.volume = static_cast<std::uint8_t>(modded(0, p.volume, 0, 127));
    p.pan = static_cast<std::int8_t>(modded(1, p.pan, -64, 64));
    p.send = static_cast<std::uint8_t>(modded(2, p.send, 0, 127));
    return p;
}

void Mixer::setModulation(int rack, int track, StripMod which, float offset, bool hasOverride, float override) noexcept
{
    const auto w = static_cast<std::size_t>(which);
    if (rack < 0 || rack >= kScenes || track < 0 || track >= kTracks || w >= 3)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    const auto bit = static_cast<std::uint8_t>(1u << w);
    const bool had = (overridden_[ri][ti] & bit) != 0;
    float& m = mod_[ri][ti][w];
    float& o = override_[ri][ti][w];
    if (m == offset && had == hasOverride && (! hasOverride || o == override))
        return;
    m = offset;
    o = hasOverride ? override : 0.0f;
    overridden_[ri][ti] = static_cast<std::uint8_t>(hasOverride ? overridden_[ri][ti] | bit : overridden_[ri][ti] & ~bit);
    retarget(rack, track, 0);
}

void Mixer::retarget(int rack, int track, int frame) noexcept
{
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    const StripParams p = effective(rack, track);
    float gl = 1.0f, gr = 1.0f;
    panGains(p.pan, gl, gr);
    auto& r = ramps_[ri][ti];
    r[kernels::PanL].setTarget(gl, frame);
    r[kernels::PanR].setTarget(gr, frame);
    r[kernels::Send].setTarget(sendGain(p.send), frame);
    r[kernels::Fader].setTarget(faderGain(p.volume), frame);
    auto& sb = sendBRamps_[ri][ti];
    sb.setTarget(sendGain(p.sendB), frame);
    if (! sb.idle())
        busySendBRamps_[ri] = static_cast<std::uint16_t>(busySendBRamps_[ri] | (1u << track));
    for (const auto& lane : r)
        if (! lane.idle())
        {
            busyRamps_[ri] = static_cast<std::uint16_t>(busyRamps_[ri] | (1u << track));
            break;
        }
    updateBusyRackTrackBit(rack);
}

void Mixer::updateGates(int rack, int frame) noexcept
{
    // MIX-003 / SCN-012 (OQ-11): a track feeds the buses only if it is muted at neither the track nor the pattern level
    // and, when any solo is set at either level, it is soloed at either level. Changes go through the mute ramp.
    const auto ri = static_cast<std::size_t>(rack);
    std::uint16_t mute = patternMute_[ri], solo = patternSolo_[ri], baseMute = patternMute_[ri], lockMute = 0, steps = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        const StripParams p = effective(rack, t);
        const auto& own = params_[ri][static_cast<std::size_t>(t)];
        mute = static_cast<std::uint16_t>(mute | (p.mute ? 1u << t : 0u));
        solo = static_cast<std::uint16_t>(solo | (p.solo ? 1u << t : 0u));
        baseMute = static_cast<std::uint16_t>(baseMute | (own.mute ? 1u << t : 0u));
        steps = static_cast<std::uint16_t>(steps | (own.stopSteps ? 1u << t : 0u));
        if (p.mute && ! own.mute)
            lockMute = static_cast<std::uint16_t>(lockMute | 1u << t); // a step's MUTE lock (it silences its step)
    }
    const std::uint16_t soloMask = solo != 0 ? solo : 0xFFFFu;
    stepMuted_[ri] = static_cast<std::uint16_t>(steps & ~(~baseMute & soloMask));
    const auto audible = static_cast<std::uint16_t>((~mute & soloMask & ~steps) | (~lockMute & steps));
    std::uint32_t changed = static_cast<std::uint16_t>(audible ^ audible_[ri]);
    for (std::uint32_t t = 0; changed != 0; ++t, changed >>= 1)
        if (changed & 1u)
            mute_[ri][t].set(((audible >> t) & 1u) == 0, frame);
    audible_[ri] = audible;
    std::uint16_t unsettled = 0;
    for (int t = 0; t < kTracks; ++t)
        if (! mute_[ri][static_cast<std::size_t>(t)].settled())
            unsettled = static_cast<std::uint16_t>(unsettled | (1u << t));
    unsettledMutes_[ri] = unsettled;
    updateBusyRackTrackBit(rack);
    ++gatesRevision_;
}

void Mixer::setStrip(int rack, int track, const StripParams& p, int frame) noexcept
{
    if (rack < 0 || rack >= kScenes || track < 0 || track >= kTracks)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    const StripParams clean = sanitise(p);
    const StripParams& old = params_[ri][ti];
    const bool gateChanged =
        (old.mute != clean.mute || old.solo != clean.solo || old.stopSteps != clean.stopSteps);
    params_[ri][ti] = clean;
    retarget(rack, track, frame);
    if (gateChanged)
        updateGates(rack, frame);
}

void Mixer::setGlobal(GlobalParam p, float value, int frame) noexcept
{
    const auto i = static_cast<std::size_t>(p);
    if (i >= globals_.size())
        return;
    const int v = roundIndex(value);
    switch (p)
    {
        case GlobalParam::MasterVolume:
            globals_[i] = clampi(v, 0, 127);
            masterRamp_.setTarget(faderGain(globals_[i]), frame);
            break;
        case GlobalParam::SendReturnVolume:
            globals_[i] = clampi(v, 0, 127);
            returnRamp_.setTarget(faderGain(globals_[i]), frame);
            break;
        case GlobalParam::SendBReturnVolume:
            globals_[i] = clampi(v, 0, 127);
            returnBRamp_.setTarget(faderGain(globals_[i]), frame);
            break;
        case GlobalParam::HeadphoneVolume: globals_[i] = clampi(v, 0, 127); break;
        case GlobalParam::SoftLimiter:
        case GlobalParam::MasterLimiter: globals_[i] = value >= 0.5f ? 1 : 0; break;
        case GlobalParam::OutputTrim:
            globals_[i] = clampi(v, 0, 1023);
            trimRamp_.setTarget(outputTrimGain(globals_[i]), frame);
            break;
    }
}

void Mixer::setPatternMuteSoloForRack(int rack, std::uint16_t mute, std::uint16_t solo, int frame) noexcept
{
    if (rack < 0 || rack >= kScenes)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    if (patternMute_[ri] == mute && patternSolo_[ri] == solo)
        return;
    patternMute_[ri] = mute;
    patternSolo_[ri] = solo;
    updateGates(rack, frame);
}

void Mixer::setScene(int scene, int /*frame*/) noexcept
{
    // Non-destructive focus index update only (ADR-TWL-05): all 16 Racks remain concurrently armed and live.
    scene_ = scene & (kScenes - 1);
}

void Mixer::retargetRack(int rack, int frame) noexcept
{
    const auto ri = static_cast<std::size_t>(rack);
    const RackBusParams& p = rackParams_[ri];
    float gl = 1.0f, gr = 1.0f;
    panGains(p.pan, gl, gr);
    auto& r = rackRamps_[ri];
    r[kernels::PanL].setTarget(gl, frame);
    r[kernels::PanR].setTarget(gr, frame);
    r[kernels::Send].setTarget(sendGain(p.send), frame);
    r[kernels::Fader].setTarget(faderGain(p.volume), frame);
    auto& sb = rackSendBRamps_[ri];
    sb.setTarget(sendGain(p.sendB), frame);
    if (! sb.idle())
        busyRackSendBRamps_ |= 1u << rack;
    for (const auto& lane : r)
        if (! lane.idle())
        {
            busyRackRamps_ |= 1u << rack;
            break;
        }
}

void Mixer::updateRackGates(int frame) noexcept
{
    std::uint16_t mute = 0, solo = 0;
    for (int r = 0; r < kRackBuses; ++r)
    {
        const auto& p = rackParams_[static_cast<std::size_t>(r)];
        if (p.mute)
            mute = static_cast<std::uint16_t>(mute | (1u << r));
        if (p.solo)
            solo = static_cast<std::uint16_t>(solo | (1u << r));
    }
    const std::uint16_t soloMask = solo != 0 ? solo : 0xFFFFu;
    const auto audible = static_cast<std::uint16_t>(~mute & soloMask);
    std::uint32_t changed = static_cast<std::uint16_t>(audible ^ audibleRacks_);
    for (std::uint32_t r = 0; changed != 0; ++r, changed >>= 1)
        if ((changed & 1u) != 0)
            rackMute_[r].set(((audible >> r) & 1u) == 0, frame);
    audibleRacks_ = audible;
    std::uint16_t unsettled = 0;
    for (int r = 0; r < kRackBuses; ++r)
        if (! rackMute_[static_cast<std::size_t>(r)].settled())
            unsettled = static_cast<std::uint16_t>(unsettled | (1u << r));
    unsettledRackMutes_ = unsettled;
    ++gatesRevision_;
}

bool Mixer::finishRackLanes(int rack, const float* acc) noexcept
{
    auto& r = rackRamps_[static_cast<std::size_t>(rack)];
    bool busy = false;
    for (int k = 0; k < kernels::kLanes; ++k)
    {
        r[static_cast<std::size_t>(k)].finishBlock(acc[k], kN);
        busy = busy || ! r[static_cast<std::size_t>(k)].idle();
    }
    return ! busy;
}

void Mixer::applyLockValues(int rack, int track, std::uint8_t mask, std::uint8_t hold, const float* values,
                            int frame) noexcept
{
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    LockState& l = locks_[ri][ti];
    for (int k = 0; k < 4; ++k)
    {
        const auto bit = static_cast<std::uint8_t>(1u << k);
        if (mask & bit)
        {
            switch (k)
            {
                case 0: l.volume = values[0]; break;
                case 1: l.pan = values[1]; break;
                case 2: l.send = values[2]; break;
                default: l.mute = values[3] >= 0.5f; break;
            }
            l.mask = static_cast<std::uint8_t>(l.mask | bit);
            l.hold = static_cast<std::uint8_t>((l.hold & ~bit) | (hold & bit));
        }
        else if ((l.hold & bit) == 0)
            l.mask = static_cast<std::uint8_t>(l.mask & ~bit); // Revert: back to the strip's own value
    }
    retarget(rack, track, frame);
    updateGates(rack, frame);
}

void Mixer::hardMute(int rack, int track) noexcept
{
    if (rack < 0 || rack >= kScenes || track < 0 || track >= kTracks)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    mute_[ri][ti].cut();
    hardCut_[ri] = static_cast<std::uint16_t>(hardCut_[ri] | (1u << track));
    updateBusyRackTrackBit(rack);
}

bool Mixer::finishLanes(int rack, int track, const float* acc) noexcept
{
    auto& r = ramps_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)];
    bool busy = false;
    for (int k = 0; k < kernels::kLanes; ++k)
    {
        r[static_cast<std::size_t>(k)].finishBlock(acc[k], kN);
        busy = busy || ! r[static_cast<std::size_t>(k)].idle();
    }
    return ! busy;
}

void Mixer::beginTracks(BlockBuffers& b) noexcept
{
    if (mainBusDirty_ || lastMainBusBuffers_ != &b)
    {
        b.mainBus.clear();
        mainBusDirty_ = false;
        lastMainBusBuffers_ = &b;
    }
    b.activeRacksMask = 0;
    sendUsed_ = false;  // the Send A bus is cleared by its first tap (or by processSend): most blocks have no send
    sendBUsed_ = false; // the Send B bus is cleared by its first tap (or by processSend)
    stripOut_ = 0;
    rackOut_ = 0;
    if (metersDirty_)
    {
        std::memset(&meters_, 0, sizeof meters_);
        metersDirty_ = false;
        rackMetersDirty_ = false;
    }
}

void Mixer::clearRackMeters() noexcept
{
    if (rackMetersDirty_)
    {
        std::memset(meters_.rackPeak, 0, sizeof meters_.rackPeak);
        meters_.rackClip = 0;
        rackMetersDirty_ = false;
    }
}

void Mixer::stripTrackCell(int rack, int track, StereoBlock& blk, StereoBlock& sendTap, StereoBlock* sendTapB,
                           float* gainsScratch, float* muteGainScratch, fxbank::FxSlotBank* fx,
                           afs::AnalogFilterSlot* afs, BusInsert* legacyInsert, bool active, bool ghostKey,
                           TrackResult& res) noexcept
{
    res = {};
    const auto ri = static_cast<std::size_t>(rack & (kScenes - 1));
    const auto ti = static_cast<std::size_t>(track & (kTracks - 1));
    const bool busy = ((busyRamps_[ri] >> ti) & 1u) != 0;
    auto& sendBRamp = sendBRamps_[ri][ti];
    const bool busySB = ((busySendBRamps_[ri] >> ti) & 1u) != 0 || ! sendBRamp.idle();
    const bool scSub = sidechain_ != nullptr && sidechain_->hasSubscribedTrackTap(static_cast<int>(ri), static_cast<int>(ti));
    if (! active && ! busy && ! busySB && mute_[ri][ti].settled())
    {
        if (scSub)
        {
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PreFader,
                                        nullptr, nullptr);
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostInsert,
                                        nullptr, nullptr);
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostFader,
                                        nullptr, nullptr);
        }
        return;
    }

    auto& r = ramps_[ri][ti];
    const MuteRamp::Kind mk = mute_[ri][ti].fill(active ? muteGainScratch : nullptr, kN);
    res.muteSettled = mute_[ri][ti].settled();

    kernels::Ramp4 lanes;
    alignas(16) float acc[kernels::kLanes];
    if (busy)
        for (int k = 0; k < kernels::kLanes; ++k)
        {
            const auto& g = r[static_cast<std::size_t>(k)];
            lanes.cur[k] = g.current();
            lanes.step[k] = g.step();
            lanes.target[k] = g.target();
            lanes.start[k] = g.startIn(kN);
            lanes.end[k] = g.endIn(kN);
        }

    const auto runTrackFxAndAfs = [&]() noexcept {
        if (legacyInsert != nullptr)
        {
            sanitizeBlock(blk.l, blk.r, kN);
            legacyInsert->process(blk.l, blk.r);
            return;
        }
        const bool needTrackFx = fx != nullptr && ! fx->insertIdle(static_cast<int>(ri), static_cast<int>(ti));
        const bool needAfs =
            afs != nullptr && ((afs->targetKind() == model::AfsTargetKind::Track &&
                                afs->targetRack() == static_cast<int>(ri) &&
                                afs->targetTrack() == static_cast<int>(ti)) ||
                               afs->dipping());
        if (needTrackFx || needAfs)
            sanitizeBlock(blk.l, blk.r, kN);
        if (needAfs)
            afs->processAt(afs::Route::TrackPreFx, static_cast<int>(ri), static_cast<int>(ti), blk.l, blk.r);
        if (needTrackFx)
            fx->processTrackChain(static_cast<int>(ri), static_cast<int>(ti), blk.l, blk.r);
        if (needAfs)
            afs->processAt(afs::Route::TrackPostFx, static_cast<int>(ri), static_cast<int>(ti), blk.l, blk.r);
    };

    if (! active || mk == MuteRamp::Kind::Closed)
    {
        if (busy)
        {
            kernels::rampFill(lanes, gainsScratch, acc, kN);
            res.rampsIdle = finishLanes(static_cast<int>(ri), static_cast<int>(ti), acc);
        }
        if (busySB)
        {
            sendBRamp.fill(nullptr, kN);
            res.sendBRampIdle = sendBRamp.idle();
        }
        if (active && ghostKey && sidechain_ != nullptr)
        {
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PreFader,
                                        blk.l, blk.r);
            runTrackFxAndAfs();
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostInsert,
                                        blk.l, blk.r);
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostFader,
                                        nullptr, nullptr);
        }
        else if (scSub)
        {
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PreFader,
                                        nullptr, nullptr);
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostInsert,
                                        nullptr, nullptr);
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostFader,
                                        nullptr, nullptr);
        }
        return;
    }

    if (scSub)
        sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PreFader, blk.l,
                                    blk.r);
    runTrackFxAndAfs();
    if (scSub)
        sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostInsert, blk.l,
                                    blk.r);

    kernels::StripArgs a;
    a.l = blk.l;
    a.r = blk.r;
    a.mute = mk == MuteRamp::Kind::Buffer ? muteGainScratch : nullptr;
    alignas(16) float constant[kernels::kLanes];
    const auto& sendLane = r[kernels::Send];
    const bool sendOn = sendLane.current() != 0.0f || sendLane.target() != 0.0f;
    const bool sendBOn = sendTapB != nullptr && (sendBRamp.current() != 0.0f || sendBRamp.target() != 0.0f);
    if (sendOn)
    {
        std::fill(std::begin(sendTap.l), std::end(sendTap.l), -0.0f); // −0 + y = y for every y: the tap is exact
        std::fill(std::begin(sendTap.r), std::end(sendTap.r), -0.0f);
        a.sendL = sendTap.l;
        a.sendR = sendTap.r;
        res.send = true;
    }
    if (busy)
    {
        kernels::rampFill(lanes, gainsScratch, acc, kN);
        res.rampsIdle = finishLanes(static_cast<int>(ri), static_cast<int>(ti), acc);
        if (sendBOn)
        {
            computeSendBTap(blk, *sendTapB, a.mute, true, gainsScratch + kernels::PanL * kN,
                            gainsScratch + kernels::PanR * kN, 1.0f, 1.0f, sendBRamp);
            res.sendB = true;
            res.sendBRampIdle = sendBRamp.idle();
        }
        else if (busySB)
        {
            sendBRamp.fill(nullptr, kN);
            res.sendBRampIdle = sendBRamp.idle();
        }
        a.gains = gainsScratch;
        a.rampGains = true;
        res.meter = kernels::strip(a, kN);
    }
    else
    {
        for (int k = 0; k < kernels::kLanes; ++k)
            constant[k] = r[static_cast<std::size_t>(k)].current();
        if (sendBOn)
        {
            computeSendBTap(blk, *sendTapB, a.mute, false, nullptr, nullptr, constant[kernels::PanL],
                            constant[kernels::PanR], sendBRamp);
            res.sendB = true;
            res.sendBRampIdle = sendBRamp.idle();
        }
        else if (busySB)
        {
            sendBRamp.fill(nullptr, kN);
            res.sendBRampIdle = sendBRamp.idle();
        }
        a.gains = constant;
        if (a.mute == nullptr && ! sendOn && constant[kernels::PanL] == 1.0f && constant[kernels::PanR] == 1.0f &&
            constant[kernels::Fader] == 1.0f)
            res.meter = kernels::sanitizeAndMeter(blk.l, blk.r, kN); // NFR-030: bit-transparent
        else
            res.meter = kernels::strip(a, kN);
    }
    if (scSub)
        sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostFader, blk.l,
                                    blk.r);
    res.out = true;
}

void Mixer::stripTrack(int t, BlockBuffers& b, const Hooks& h, bool active) noexcept
{
    const auto ti = static_cast<std::size_t>(t & (kTracks - 1));
    const bool ghostKey = sidechain_ != nullptr && sidechain_->hasGhostKey(scene_, static_cast<int>(ti));
    stripTrackCell(scene_, static_cast<int>(ti), b.track[ti], sendTap_[ti], &sendBTap_[ti], gains_[ti].data(),
                   muteGain_[ti].data(), nullptr, nullptr, h.insert[ti], active, ghostKey, result_[ti]);
}

void Mixer::endTracks(BlockBuffers& b) noexcept
{
    const auto si = static_cast<std::size_t>(scene_);
    std::uint16_t rackWritten = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        const TrackResult& res = result_[ti];
        if (res.rampsIdle)
            busyRamps_[si] = static_cast<std::uint16_t>(busyRamps_[si] & ~(1u << t));
        if (res.sendBRampIdle)
            busySendBRamps_[si] = static_cast<std::uint16_t>(busySendBRamps_[si] & ~(1u << t));
        if (res.muteSettled)
            unsettledMutes_[si] = static_cast<std::uint16_t>(unsettledMutes_[si] & ~(1u << t));
        if (! res.out)
            continue;
        auto& blk = b.track[ti];
        const bool needSanitize = ! std::isfinite(res.meter.sumL + res.meter.sumR) ||
                                  (res.meter.peakL > 0.0f && res.meter.peakL < base::kDenormalThreshold) ||
                                  (res.meter.peakR > 0.0f && res.meter.peakR < base::kDenormalThreshold);
        if (needSanitize)
            sanitizeBlock(blk.l, blk.r, kN);
        const int rack = trackRackBus_[si][ti];
        if (rack >= 0 && rack < kRackBuses)
        {
            const auto ri = static_cast<std::size_t>(rack);
            if (((rackWritten >> rack) & 1u) == 0)
            {
                b.rackBus[ri].clear();
                rackWritten = static_cast<std::uint16_t>(rackWritten | (1u << rack));
            }
            dsp::add(b.rackBus[ri].l, blk.l, kN);
            dsp::add(b.rackBus[ri].r, blk.r, kN);
            b.activeRacksMask = static_cast<std::uint16_t>(b.activeRacksMask | (1u << rack));
        }
        else
        {
            dsp::add(b.mainBus.l, blk.l, kN);
            dsp::add(b.mainBus.r, blk.r, kN);
            mainBusDirty_ = true;
        }
        if (res.send)
        {
            if (needSanitize)
                sanitizeBlock(sendTap_[ti].l, sendTap_[ti].r, kN);
            if (! sendUsed_)
                b.sendBus.clear();
            sendUsed_ = true;
            dsp::add(b.sendBus.l, sendTap_[ti].l, kN);
            dsp::add(b.sendBus.r, sendTap_[ti].r, kN);
        }
        if (res.sendB)
        {
            if (needSanitize)
                sanitizeBlock(sendBTap_[ti].l, sendBTap_[ti].r, kN);
            if (! sendBUsed_)
                b.sendBusB.clear();
            sendBUsed_ = true;
            dsp::add(b.sendBusB.l, sendBTap_[ti].l, kN);
            dsp::add(b.sendBusB.r, sendBTap_[ti].r, kN);
        }
        storeMeter(meters_, t, res.meter);
        metersDirty_ = true;
        trackPeak_[si][ti] = std::max(res.meter.peakL, res.meter.peakR);
        stripOut_ = static_cast<std::uint16_t>(stripOut_ | 1u << t); // the assign feed is valid
    }
    // A hard-muted track that is still audible fades back in from the next block.
    for (std::uint32_t cut = hardCut_[si], t = 0; cut != 0; ++t, cut >>= 1)
        if ((cut & 1u) != 0 && ((audible_[si] >> t) & 1u) != 0)
        {
            mute_[si][t].set(false, 0);
            unsettledMutes_[si] = static_cast<std::uint16_t>(unsettledMutes_[si] | (1u << t));
        }
    hardCut_[si] = 0;
    updateBusyRackTrackBit(scene_);
}

void Mixer::endTracksSingleRack(int rack, BlockBuffers& b) noexcept
{
    const auto ri = static_cast<std::size_t>(rack & (kScenes - 1));
    const bool isFocused = static_cast<int>(ri) == scene_;
    bool rackWritten = false;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        const TrackResult& res = result_[ti];
        if (res.rampsIdle)
            busyRamps_[ri] = static_cast<std::uint16_t>(busyRamps_[ri] & ~(1u << t));
        if (res.sendBRampIdle)
            busySendBRamps_[ri] = static_cast<std::uint16_t>(busySendBRamps_[ri] & ~(1u << t));
        if (res.muteSettled)
            unsettledMutes_[ri] = static_cast<std::uint16_t>(unsettledMutes_[ri] & ~(1u << t));
        if (! res.out)
        {
            trackPeak_[ri][ti] = 0.0f;
            continue;
        }
        auto& blk = b.track[ti];
        const bool needSanitize = ! std::isfinite(res.meter.sumL + res.meter.sumR) ||
                                  (res.meter.peakL > 0.0f && res.meter.peakL < base::kDenormalThreshold) ||
                                  (res.meter.peakR > 0.0f && res.meter.peakR < base::kDenormalThreshold);
        if (needSanitize)
            sanitizeBlock(blk.l, blk.r, kN);
        if (! rackWritten)
        {
            std::memcpy(&b.rackBus[ri], &blk, sizeof(StereoBlock));
            rackWritten = true;
        }
        else
        {
            dsp::add(b.rackBus[ri].l, blk.l, kN);
            dsp::add(b.rackBus[ri].r, blk.r, kN);
        }
        b.activeRacksMask = static_cast<std::uint16_t>(b.activeRacksMask | (1u << ri));
        if (res.send)
        {
            if (needSanitize)
                sanitizeBlock(sendTap_[ti].l, sendTap_[ti].r, kN);
            if (! sendUsed_)
                b.sendBus.clear();
            sendUsed_ = true;
            dsp::add(b.sendBus.l, sendTap_[ti].l, kN);
            dsp::add(b.sendBus.r, sendTap_[ti].r, kN);
        }
        if (res.sendB)
        {
            if (needSanitize)
                sanitizeBlock(sendBTap_[ti].l, sendBTap_[ti].r, kN);
            if (! sendBUsed_)
                b.sendBusB.clear();
            sendBUsed_ = true;
            dsp::add(b.sendBusB.l, sendBTap_[ti].l, kN);
            dsp::add(b.sendBusB.r, sendBTap_[ti].r, kN);
        }
        trackPeak_[ri][ti] = std::max(res.meter.peakL, res.meter.peakR);
        if (isFocused)
        {
            storeMeter(meters_, t, res.meter);
            metersDirty_ = true;
            stripOut_ = static_cast<std::uint16_t>(stripOut_ | (1u << t));
        }
    }
    for (std::uint32_t cut = hardCut_[ri], t = 0; cut != 0; ++t, cut >>= 1)
        if ((cut & 1u) != 0 && ((audible_[ri] >> t) & 1u) != 0)
        {
            mute_[ri][t].set(false, 0);
            unsettledMutes_[ri] = static_cast<std::uint16_t>(unsettledMutes_[ri] | (1u << t));
        }
    hardCut_[ri] = 0;
    updateBusyRackTrackBit(static_cast<int>(ri));
}

void Mixer::recordRackTrackSummary(int rack, const RackTrackSummary& summary, const StereoBlock* rackSendTap,
                                   const StereoBlock* rackSendBTap,
                                   const std::array<kernels::StereoMeter, kTracks>* focusedMeters) noexcept
{
    const auto ri = static_cast<std::size_t>(rack & (kScenes - 1));
    rackTrackSummary_[ri] = summary;
    if (summary.sendUsed && rackSendTap != nullptr)
        std::memcpy(&rackTrackSendTap_[ri], rackSendTap, sizeof(StereoBlock));
    if (summary.sendBUsed && rackSendBTap != nullptr)
        std::memcpy(&rackTrackSendBTap_[ri], rackSendBTap, sizeof(StereoBlock));
    if (static_cast<int>(ri) == scene_ && focusedMeters != nullptr)
    {
        for (int t = 0; t < kTracks; ++t)
            if (((summary.focusedStripOut >> t) & 1u) != 0)
            {
                storeMeter(meters_, t, (*focusedMeters)[static_cast<std::size_t>(t)]);
                metersDirty_ = true;
            }
        stripOut_ = summary.focusedStripOut;
    }
}

void Mixer::endTracksMultiRack(BlockBuffers& b, std::uint16_t workRacksMask) noexcept
{
    b.activeTracks = 0;
    for (std::uint32_t rm = workRacksMask; rm != 0; rm &= rm - 1)
    {
        const int r = __builtin_ctz(rm);
        const auto ri = static_cast<std::size_t>(r);
        const RackTrackSummary& sum = rackTrackSummary_[ri];
        busyRamps_[ri] = static_cast<std::uint16_t>(busyRamps_[ri] & ~sum.rampsIdleMask);
        busySendBRamps_[ri] = static_cast<std::uint16_t>(busySendBRamps_[ri] & ~sum.sendBRampsIdleMask);
        unsettledMutes_[ri] = static_cast<std::uint16_t>(unsettledMutes_[ri] & ~sum.settledMuteMask);
        if (sum.rackHasOut)
            b.activeRacksMask = static_cast<std::uint16_t>(b.activeRacksMask | (1u << r));
        if (r == scene_)
            b.activeTracks = sum.focusedActiveTracks;
        if (sum.sendUsed)
        {
            if (! sendUsed_)
                b.sendBus.clear();
            sendUsed_ = true;
            dsp::add(b.sendBus.l, rackTrackSendTap_[ri].l, kN);
            dsp::add(b.sendBus.r, rackTrackSendTap_[ri].r, kN);
        }
        if (sum.sendBUsed)
        {
            if (! sendBUsed_)
                b.sendBusB.clear();
            sendBUsed_ = true;
            dsp::add(b.sendBusB.l, rackTrackSendBTap_[ri].l, kN);
            dsp::add(b.sendBusB.r, rackTrackSendBTap_[ri].r, kN);
        }
        for (std::uint32_t cut = hardCut_[ri], t = 0; cut != 0; ++t, cut >>= 1)
            if ((cut & 1u) != 0 && ((audible_[ri] >> t) & 1u) != 0)
            {
                mute_[ri][t].set(false, 0);
                unsettledMutes_[ri] = static_cast<std::uint16_t>(unsettledMutes_[ri] | (1u << t));
            }
        hardCut_[ri] = 0;
        updateBusyRackTrackBit(r);
    }
}

void Mixer::stripRack(int r, BlockBuffers& b, const Hooks& h, bool active) noexcept
{
    const auto ri = static_cast<std::size_t>(r & (kRackBuses - 1));
    auto& res = rackResult_[ri];
    res = {};
    const bool busy = ((busyRackRamps_ >> ri) & 1u) != 0;
    auto& sendBRamp = rackSendBRamps_[ri];
    const bool busySB = ((busyRackSendBRamps_ >> ri) & 1u) != 0 || ! sendBRamp.idle();
    const bool scSub = sidechain_ != nullptr && sidechain_->hasSubscribedRackTap(static_cast<int>(ri));
    if (! active && ! busy && ! busySB && rackMute_[ri].settled())
    {
        if (scSub)
        {
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PreFader, nullptr, nullptr);
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PostInsert, nullptr, nullptr);
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PostFader, nullptr, nullptr);
        }
        return;
    }

    auto& blk = b.rackBus[ri];
    auto& ramps = rackRamps_[ri];
    float* gains = rackGains_[ri];
    float* muteGain = rackMuteGain_[ri];
    const MuteRamp::Kind mk = rackMute_[ri].fill(active ? muteGain : nullptr, kN);

    kernels::Ramp4 lanes;
    alignas(16) float acc[kernels::kLanes];
    if (busy)
        for (int k = 0; k < kernels::kLanes; ++k)
        {
            const auto& g = ramps[static_cast<std::size_t>(k)];
            lanes.cur[k] = g.current();
            lanes.step[k] = g.step();
            lanes.target[k] = g.target();
            lanes.start[k] = g.startIn(kN);
            lanes.end[k] = g.endIn(kN);
        }

    if (! active || mk == MuteRamp::Kind::Closed)
    {
        if (busy)
        {
            kernels::rampFill(lanes, gains, acc, kN);
            res.rampsIdle = finishRackLanes(static_cast<int>(ri), acc);
        }
        if (busySB)
        {
            sendBRamp.fill(nullptr, kN);
            res.sendBRampIdle = sendBRamp.idle();
        }
        if (scSub)
        {
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PreFader, nullptr, nullptr);
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PostInsert, nullptr, nullptr);
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PostFader, nullptr, nullptr);
        }
        return;
    }

    if (scSub)
        sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PreFader, blk.l, blk.r);
    if (h.rackFx[ri] != nullptr)
    {
        sanitizeBlock(blk.l, blk.r, kN);
        h.rackFx[ri]->process(blk.l, blk.r);
    }
    if (scSub)
        sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PostInsert, blk.l, blk.r);

    kernels::StripArgs a;
    a.l = blk.l;
    a.r = blk.r;
    a.mute = mk == MuteRamp::Kind::Buffer ? muteGain : nullptr;
    alignas(16) float constant[kernels::kLanes];
    const auto& sendLane = ramps[kernels::Send];
    const bool sendOn = sendLane.current() != 0.0f || sendLane.target() != 0.0f;
    const bool sendBOn = sendBRamp.current() != 0.0f || sendBRamp.target() != 0.0f;
    if (sendOn)
    {
        auto& tap = rackSendTap_[ri];
        std::fill(std::begin(tap.l), std::end(tap.l), -0.0f);
        std::fill(std::begin(tap.r), std::end(tap.r), -0.0f);
        a.sendL = tap.l;
        a.sendR = tap.r;
        res.send = true;
    }
    if (busy)
    {
        kernels::rampFill(lanes, gains, acc, kN);
        res.rampsIdle = finishRackLanes(static_cast<int>(ri), acc);
        if (sendBOn)
        {
            computeSendBTap(blk, rackSendBTap_[ri], a.mute, true, gains + kernels::PanL * kN,
                            gains + kernels::PanR * kN, 1.0f, 1.0f, sendBRamp);
            res.sendB = true;
            res.sendBRampIdle = sendBRamp.idle();
        }
        else if (busySB)
        {
            sendBRamp.fill(nullptr, kN);
            res.sendBRampIdle = sendBRamp.idle();
        }
        a.gains = gains;
        a.rampGains = true;
        res.meter = kernels::strip(a, kN);
    }
    else
    {
        for (int k = 0; k < kernels::kLanes; ++k)
            constant[k] = ramps[static_cast<std::size_t>(k)].current();
        if (sendBOn)
        {
            computeSendBTap(blk, rackSendBTap_[ri], a.mute, false, nullptr, nullptr, constant[kernels::PanL],
                            constant[kernels::PanR], sendBRamp);
            res.sendB = true;
            res.sendBRampIdle = sendBRamp.idle();
        }
        else if (busySB)
        {
            sendBRamp.fill(nullptr, kN);
            res.sendBRampIdle = sendBRamp.idle();
        }
        a.gains = constant;
        if (a.mute == nullptr && ! sendOn && constant[kernels::PanL] == 1.0f && constant[kernels::PanR] == 1.0f &&
            constant[kernels::Fader] == 1.0f)
            res.meter = kernels::sanitizeAndMeter(blk.l, blk.r, kN); // bit-transparent unity
        else
            res.meter = kernels::strip(a, kN);
    }
    if (scSub)
        sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PostFader, blk.l, blk.r);
    res.out = true;
}

void Mixer::rackJob(void* ctx, std::uint32_t mask) noexcept
{
    auto* c = static_cast<RackJobCtx*>(ctx);
    for (std::uint32_t m = mask; m != 0; m &= m - 1)
    {
        const int r = __builtin_ctz(m);
        c->mixer->stripRack(r, *c->b, *c->h, ((c->activeMask >> r) & 1u) != 0);
    }
}

void Mixer::endRacks(BlockBuffers& b, std::uint32_t workMask) noexcept
{
    for (std::uint32_t m = workMask; m != 0; m &= m - 1)
    {
        const int r = __builtin_ctz(m);
        const auto ri = static_cast<std::size_t>(r);
        const TrackResult& res = rackResult_[ri];
        if (res.rampsIdle)
            busyRackRamps_ &= ~(1u << r);
        if (res.sendBRampIdle)
            busyRackSendBRamps_ &= ~(1u << r);
        if (rackMute_[ri].settled())
            unsettledRackMutes_ = static_cast<std::uint16_t>(unsettledRackMutes_ & ~(1u << r));
        if (! res.out)
            continue;
        auto& blk = b.rackBus[ri];
        const bool needSanitize = ! std::isfinite(res.meter.sumL + res.meter.sumR) ||
                                  (res.meter.peakL > 0.0f && res.meter.peakL < base::kDenormalThreshold) ||
                                  (res.meter.peakR > 0.0f && res.meter.peakR < base::kDenormalThreshold);
        if (needSanitize)
            sanitizeBlock(blk.l, blk.r, kN);
        dsp::add(b.mainBus.l, blk.l, kN);
        dsp::add(b.mainBus.r, blk.r, kN);
        mainBusDirty_ = true;
        rackOut_ = static_cast<std::uint16_t>(rackOut_ | (1u << r));
        meters_.rackPeak[ri][0] = res.meter.peakL;
        meters_.rackPeak[ri][1] = res.meter.peakR;
        if (res.meter.peakL >= 1.0f || res.meter.peakR >= 1.0f)
            meters_.rackClip = static_cast<std::uint16_t>(meters_.rackClip | (1u << r));
        metersDirty_ = true;
        rackMetersDirty_ = true;
        if (res.send)
        {
            if (needSanitize)
                sanitizeBlock(rackSendTap_[ri].l, rackSendTap_[ri].r, kN);
            if (! sendUsed_)
                b.sendBus.clear();
            sendUsed_ = true;
            dsp::add(b.sendBus.l, rackSendTap_[ri].l, kN);
            dsp::add(b.sendBus.r, rackSendTap_[ri].r, kN);
        }
        if (res.sendB)
        {
            if (needSanitize)
                sanitizeBlock(rackSendBTap_[ri].l, rackSendBTap_[ri].r, kN);
            if (! sendBUsed_)
                b.sendBusB.clear();
            sendBUsed_ = true;
            dsp::add(b.sendBusB.l, rackSendBTap_[ri].l, kN);
            dsp::add(b.sendBusB.r, rackSendBTap_[ri].r, kN);
        }
    }
}

void Mixer::processRacks(BlockBuffers& b, const Hooks& h, parallel::ForkJoin* fj) noexcept
{
    rackOut_ = 0;
    clearRackMeters();
    std::uint16_t fxHookMask = 0;
    for (int r = 0; r < kRackBuses; ++r)
        if (h.rackFx[static_cast<std::size_t>(r)] != nullptr)
            fxHookMask = static_cast<std::uint16_t>(fxHookMask | (1u << r));
    for (std::uint32_t m = fxHookMask & ~b.activeRacksMask; m != 0; m &= m - 1)
        b.rackBus[static_cast<std::size_t>(__builtin_ctz(m))].clear();
    b.activeRacksMask = static_cast<std::uint16_t>(b.activeRacksMask | fxHookMask);

    if (b.activeRacksMask == 0 && busyRackRamps_ == 0 && busyRackSendBRamps_ == 0 && unsettledRackMutes_ == 0)
        return;

    std::array<std::uint16_t, kRackBuses> costs {};
    const std::uint32_t workMask =
        (static_cast<std::uint32_t>(b.activeRacksMask) | busyRackRamps_ | busyRackSendBRamps_ | unsettledRackMutes_) &
        ((1u << kRackBuses) - 1u);
    for (std::uint32_t m = workMask; m != 0; m &= m - 1)
    {
        const int r = __builtin_ctz(m);
        rackResult_[static_cast<std::size_t>(r)] = {};
        if (((b.activeRacksMask >> r) & 1u) != 0)
        {
            const auto& rp = rackParams_[static_cast<std::size_t>(r)];
            const std::uint16_t fxCost = h.rackFx[static_cast<std::size_t>(r)] != nullptr ? 2u : 0u;
            costs[static_cast<std::size_t>(r)] =
                static_cast<std::uint16_t>(1u + ((rp.send > 0 || rp.sendB > 0) ? 1u : 0u) + fxCost);
        }
    }

    RackJobCtx ctx {this, &b, &h, b.activeRacksMask};
    if (sidechain_ != nullptr && sidechain_->rackWaveCount() > 1)
    {
        for (int w = 0; w < sidechain_->rackWaveCount(); ++w)
        {
            const std::uint32_t waveMask = workMask & sidechain_->rackWave(w);
            if (waveMask == 0u)
                continue;
            const int waveActiveRackFx = std::popcount(static_cast<unsigned>(fxHookMask & waveMask));
            std::uint32_t helper = 0u;
            if (fj != nullptr && waveActiveRackFx >= 2)
            {
                std::array<std::uint16_t, kRackBuses> waveCosts {};
                for (std::uint32_t wm = waveMask; wm != 0; wm &= wm - 1)
                {
                    const int r = __builtin_ctz(wm);
                    waveCosts[static_cast<std::size_t>(r)] = costs[static_cast<std::size_t>(r)];
                }
                helper = computeRackHelperPartition(waveCosts);
            }
            if (fj != nullptr && helper != 0u)
                fj->run(&Mixer::rackJob, &ctx, waveMask & ~helper, helper);
            else
                rackJob(&ctx, waveMask);
        }
    }
    else
    {
        const int activeRackFx = std::popcount(static_cast<unsigned>(fxHookMask & workMask));
        const std::uint32_t helper = (fj != nullptr && activeRackFx >= 2) ? computeRackHelperPartition(costs) : 0u;
        if (fj != nullptr && helper != 0u)
            fj->run(&Mixer::rackJob, &ctx, workMask & ~helper, helper);
        else
            rackJob(&ctx, workMask);
    }
    endRacks(b, workMask);
}

void Mixer::processSend(BlockBuffers& b, const Hooks& h) noexcept
{
    // Send A
    const bool scSubA = sidechain_ != nullptr && sidechain_->hasSubscribedSendTap(0);
    if (h.sendFx == nullptr)
    {
        // Send FX Off: the return is silence (audio-engine.md "Buses"; there is no dry path around the send FX).
        returnRamp_.fill(nullptr, kN);
        returnActive_ = false;
        b.sendActive = false;
        if (scSubA)
        {
            sidechain_->publishSendTap(0, model::SidechainTap::PreFader, nullptr, nullptr);
            sidechain_->publishSendTap(0, model::SidechainTap::PostInsert, nullptr, nullptr);
            sidechain_->publishSendTap(0, model::SidechainTap::PostFader, nullptr, nullptr);
        }
    }
    else
    {
        if (! sendUsed_)
            b.sendBus.clear();
        sendUsed_ = true;
        if (scSubA)
            sidechain_->publishSendTap(0, model::SidechainTap::PreFader, b.sendBus.l, b.sendBus.r);
        h.sendFx->process(b.sendBus.l, b.sendBus.r);
        if (scSubA)
            sidechain_->publishSendTap(0, model::SidechainTap::PostInsert, b.sendBus.l, b.sendBus.r);
        applyGain(returnRamp_, busGain_, return_.l, return_.r, b.sendBus.l, b.sendBus.r);
        if (scSubA)
            sidechain_->publishSendTap(0, model::SidechainTap::PostFader, return_.l, return_.r);
        returnActive_ = true;
        b.sendActive = true;
        storeMeter(meters_, kMeterSend, kernels::meter(return_.l, return_.r, kN));
        metersDirty_ = true;
    }

    // Send B (with -90 dBFS idle-sleep / silent skip)
    const bool scSubB = sidechain_ != nullptr && sidechain_->hasSubscribedSendTap(1);
    if (h.sendBFx != lastSendBFx_)
    {
        lastSendBFx_ = h.sendBFx;
        sendBIdleBlocks_ = 0;
        sendBSleeping_ = false;
    }
    if (h.sendBFx == nullptr || (! sendBUsed_ && sendBSleeping_))
    {
        returnBRamp_.fill(nullptr, kN);
        returnBActive_ = false;
        b.sendBActive = false;
        if (scSubB)
        {
            sidechain_->publishSendTap(1, model::SidechainTap::PreFader, nullptr, nullptr);
            sidechain_->publishSendTap(1, model::SidechainTap::PostInsert, nullptr, nullptr);
            sidechain_->publishSendTap(1, model::SidechainTap::PostFader, nullptr, nullptr);
        }
        return;
    }
    if (sendBUsed_)
    {
        sendBIdleBlocks_ = 0;
        sendBSleeping_ = false;
    }
    else
    {
        b.sendBusB.clear();
    }
    sendBUsed_ = true;
    if (scSubB)
        sidechain_->publishSendTap(1, model::SidechainTap::PreFader, b.sendBusB.l, b.sendBusB.r);
    h.sendBFx->process(b.sendBusB.l, b.sendBusB.r);
    if (scSubB)
        sidechain_->publishSendTap(1, model::SidechainTap::PostInsert, b.sendBusB.l, b.sendBusB.r);
    const float peakB = std::max(dsp::peakAbs(b.sendBusB.l, kN), dsp::peakAbs(b.sendBusB.r, kN));
    if (peakB <= base::kIdleSleepThreshold)
    {
        if (sendBIdleBlocks_ < base::kIdleSleepHoldBlocks)
            ++sendBIdleBlocks_;
        if (sendBIdleBlocks_ >= base::kIdleSleepHoldBlocks)
        {
            sendBSleeping_ = true;
            returnBRamp_.fill(nullptr, kN);
            returnBActive_ = false;
            b.sendBActive = false;
            if (scSubB)
                sidechain_->publishSendTap(1, model::SidechainTap::PostFader, nullptr, nullptr);
            return;
        }
    }
    else
    {
        sendBIdleBlocks_ = 0;
        sendBSleeping_ = false;
    }
    applyGain(returnBRamp_, busGain_, returnB_.l, returnB_.r, b.sendBusB.l, b.sendBusB.r);
    if (scSubB)
        sidechain_->publishSendTap(1, model::SidechainTap::PostFader, returnB_.l, returnB_.r);
    returnBActive_ = true;
    b.sendBActive = true;
}

void Mixer::processMaster(BlockBuffers& b, const Hooks& h) noexcept
{
    const bool scSub = sidechain_ != nullptr && sidechain_->hasSubscribedMasterTap();
    if (stripOut_ == 0 && rackOut_ == 0 && b.activeScenesMask == 0 && ! returnActive_ && ! returnBActive_ &&
        (monitorL_ == nullptr || monitorR_ == nullptr) && ! b.auxActive && h.masterFx == nullptr &&
        masterRamp_.idle() && trimRamp_.idle())
    {
        b.master.clear();
        masterActive_ = false;
        if (scSub)
        {
            sidechain_->publishMasterTap(model::SidechainTap::PreFader, nullptr, nullptr);
            sidechain_->publishMasterTap(model::SidechainTap::PostInsert, nullptr, nullptr);
            sidechain_->publishMasterTap(model::SidechainTap::PostFader, nullptr, nullptr);
        }
        return;
    }
    masterActive_ = true;
    // Sum Send A + Send B returns into mainBus PRE-MASTER (PR-MR-05) so Master FX processes the full mix + tails.
    if (returnActive_)
    {
        dsp::add(b.mainBus.l, return_.l, kN);
        dsp::add(b.mainBus.r, return_.r, kN);
        mainBusDirty_ = true;
    }
    if (returnBActive_)
    {
        dsp::add(b.mainBus.l, returnB_.l, kN);
        dsp::add(b.mainBus.r, returnB_.r, kN);
        mainBusDirty_ = true;
    }
    if (scSub)
        sidechain_->publishMasterTap(model::SidechainTap::PreFader, b.mainBus.l, b.mainBus.r);
    if (h.masterFx != nullptr)
    {
        h.masterFx->process(b.mainBus.l, b.mainBus.r);
        mainBusDirty_ = true;
    }
    if (scSub)
        sidechain_->publishMasterTap(model::SidechainTap::PostInsert, b.mainBus.l, b.mainBus.r);
    auto& m = b.master;
    std::memcpy(&m, &b.mainBus, sizeof(StereoBlock));
    if (monitorL_ != nullptr && monitorR_ != nullptr) // + input monitor, before the master fader
    {
        dsp::add(m.l, monitorL_, kN);
        dsp::add(m.r, monitorR_, kN);
    }
    applyGain(masterRamp_, busGain_, m.l, m.r, m.l, m.r);
    if (b.auxActive) // post-master additions (preview, metronome)
    {
        dsp::add(m.l, b.aux.l, kN);
        dsp::add(m.r, b.aux.r, kN);
    }
    if (globals_[static_cast<std::size_t>(GlobalParam::MasterLimiter)] != 0)
        limiter_.process(m.l, m.r, kN);
    if (scSub)
        sidechain_->publishMasterTap(model::SidechainTap::PostFader, m.l, m.r);
    storeMeter(meters_, kMeterMaster, kernels::meter(m.l, m.r, kN));
    metersDirty_ = true;
    if (trimInMaster_) // MIX-060 output trim (main); otherwise the output stage trims every output
        applyGain(trimRamp_, busGain2_, m.l, m.r, m.l, m.r);
    else
        trimRamp_.fill(nullptr, kN); // keep the ramp's state (global() / a later setTrimInMaster(true))
}
} // namespace engine::mix
