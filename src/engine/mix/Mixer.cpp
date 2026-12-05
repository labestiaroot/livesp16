#include "engine/mix/Mixer.h"

#include <algorithm>

#include "base/simd/F32x4.h"
#include "dsp/BlockOps.h"
#include "dsp/GainLaw.h"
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
    p.pan = static_cast<std::int8_t>(clampi(p.pan, -64, 64));
    p.sendChannel = static_cast<std::uint8_t>(p.sendChannel > 1 ? 1 : p.sendChannel);
    return p;
}

RackBusParams sanitiseRack(RackBusParams p) noexcept
{
    p.volume = static_cast<std::uint8_t>(p.volume > 127 ? 127 : p.volume);
    p.send = static_cast<std::uint8_t>(p.send > 127 ? 127 : p.send);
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
    for (auto& sc : trackRackBus_)
        sc.fill(-1);
    for (int t = 0; t < kTracks; ++t)
        retarget(t, 0);
    for (int r = 0; r < kRackBuses; ++r)
        retargetRack(r, 0);
    updateGates(0);
    updateRackGates(0);
    prepare(44100.0, kN);
}

void Mixer::prepare(double, int)
{
    // Every ramp lands on its target: the mixer starts settled at its parameters (our choice: no start-up ramps —
    // the research model's smoothers start at 1.0 and its mute fades in over the first 128 samples).
    for (int t = 0; t < kTracks; ++t)
    {
        for (auto& r : ramps_[static_cast<std::size_t>(t)])
            r.reset(r.target());
        mute_[static_cast<std::size_t>(t)].reset(((audible_ >> t) & 1u) == 0);
    }
    for (int r = 0; r < kRackBuses; ++r)
    {
        for (auto& lane : rackRamps_[static_cast<std::size_t>(r)])
            lane.reset(lane.target());
        rackMute_[static_cast<std::size_t>(r)].reset(((audibleRacks_ >> r) & 1u) == 0);
    }
    busyRamps_ = 0;
    busyRackRamps_ = 0;
    hardCut_ = 0;
    unsettledRackMutes_ = 0;
    rackOut_ = 0;
    rackResult_.fill({});
    returnRamp_.reset(faderGain(global(GlobalParam::SendReturnVolume)));
    masterRamp_.reset(faderGain(global(GlobalParam::MasterVolume)));
    trimRamp_.reset(outputTrimGain(global(GlobalParam::OutputTrim)));
    return_.clear();
    returnActive_ = false;
    meters_ = {};
}

const StripParams& Mixer::strip(int scene, int track) const noexcept
{
    return params_[static_cast<std::size_t>(clampi(scene, 0, kScenes - 1))]
                  [static_cast<std::size_t>(clampi(track, 0, kTracks - 1))];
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

void Mixer::setRackBus(int scene, int rack, const RackBusParams& p, int frame) noexcept
{
    if (scene < 0 || scene >= kScenes || rack < 0 || rack >= kRackBuses)
        return;
    rackParams_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(rack)] = sanitiseRack(p);
    if (scene != scene_)
        return;
    retargetRack(rack, frame);
    updateRackGates(frame);
}

const RackBusParams& Mixer::rackBus(int scene, int rack) const noexcept
{
    return rackParams_[static_cast<std::size_t>(clampi(scene, 0, kScenes - 1))]
                      [static_cast<std::size_t>(clampi(rack, 0, kRackBuses - 1))];
}

StripParams Mixer::effective(int track) const noexcept
{
    StripParams p = params_[static_cast<std::size_t>(scene_)][static_cast<std::size_t>(track)];
    const LockState& l = locks_[static_cast<std::size_t>(track)];
    if (l.mask & 1u)
        p.volume = static_cast<std::uint8_t>(clampi(roundIndex(l.volume), 0, 127));
    if (l.mask & 2u)
        p.pan = static_cast<std::int8_t>(clampi(roundIndex(l.pan), -64, 64));
    if (l.mask & 4u)
        p.send = static_cast<std::uint8_t>(clampi(roundIndex(l.send), 0, 127));
    if (l.mask & 8u)
        p.mute = l.mute;
    // Modulation on top of the stored or locked value: an override replaces it, the offsets add, one clamp.
    const auto ti = static_cast<std::size_t>(track);
    const auto& m = mod_[ti];
    const auto& o = override_[ti];
    const std::uint8_t ov = overridden_[ti];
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

void Mixer::setModulation(int track, StripMod which, float offset, bool hasOverride, float override) noexcept
{
    const auto w = static_cast<std::size_t>(which);
    if (track < 0 || track >= kTracks || w >= 3)
        return;
    const auto ti = static_cast<std::size_t>(track);
    const auto bit = static_cast<std::uint8_t>(1u << w);
    const bool had = (overridden_[ti] & bit) != 0;
    float& m = mod_[ti][w];
    float& o = override_[ti][w];
    if (m == offset && had == hasOverride && (! hasOverride || o == override))
        return;
    m = offset;
    o = hasOverride ? override : 0.0f;
    overridden_[ti] = static_cast<std::uint8_t>(hasOverride ? overridden_[ti] | bit : overridden_[ti] & ~bit);
    retarget(track, 0);
}

void Mixer::retarget(int track, int frame) noexcept
{
    const StripParams p = effective(track);
    float gl = 1.0f, gr = 1.0f;
    panGains(p.pan, gl, gr);
    auto& r = ramps_[static_cast<std::size_t>(track)];
    r[kernels::PanL].setTarget(gl, frame);
    r[kernels::PanR].setTarget(gr, frame);
    r[kernels::Send].setTarget(sendGain(p.send), frame);
    r[kernels::Fader].setTarget(faderGain(p.volume), frame);
    for (const auto& lane : r)
        if (! lane.idle())
            busyRamps_ |= 1u << track;
}

void Mixer::updateGates(int frame) noexcept
{
    // MIX-003 / SCN-012 (OQ-11): a track feeds the buses only if it is muted at neither the track nor the pattern level
    // and, when any solo is set at either level, it is soloed at either level. Changes go through the mute ramp.
    std::uint16_t mute = patternMute_, solo = patternSolo_, baseMute = patternMute_, lockMute = 0, steps = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        const StripParams p = effective(t);
        const auto& own = params_[static_cast<std::size_t>(scene_)][static_cast<std::size_t>(t)];
        mute = static_cast<std::uint16_t>(mute | (p.mute ? 1u << t : 0u));
        solo = static_cast<std::uint16_t>(solo | (p.solo ? 1u << t : 0u));
        baseMute = static_cast<std::uint16_t>(baseMute | (own.mute ? 1u << t : 0u));
        steps = static_cast<std::uint16_t>(steps | (own.stopSteps ? 1u << t : 0u));
        if (p.mute && ! own.mute)
            lockMute = static_cast<std::uint16_t>(lockMute | 1u << t); // a step's MUTE lock (it silences its step)
    }
    const std::uint16_t soloMask = solo != 0 ? solo : 0xFFFFu;
    // A track whose MUTE MODE is STOP STEPS keeps sounding when muted / unsoloed (its ringing notes, live hits) and the
    // router skips its sequencer steps instead (the track's own and the pattern's mutes, solo — not a step's MUTE lock,
    // which still silences its own step). The other tracks (STOP SOUND) are gated here.
    stepMuted_ = static_cast<std::uint16_t>(steps & ~(~baseMute & soloMask));
    const auto audible = static_cast<std::uint16_t>((~mute & soloMask & ~steps) | (~lockMute & steps));
    std::uint32_t changed = static_cast<std::uint16_t>(audible ^ audible_);
    for (std::uint32_t t = 0; changed != 0; ++t, changed >>= 1)
        if (changed & 1u)
            mute_[t].set(((audible >> t) & 1u) == 0, frame);
    audible_ = audible;
}

void Mixer::setStrip(int scene, int track, const StripParams& p, int frame) noexcept
{
    if (scene < 0 || scene >= kScenes || track < 0 || track >= kTracks)
        return;
    params_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)] = sanitise(p);
    if (scene != scene_)
        return;
    retarget(track, frame);
    updateGates(frame);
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
        case GlobalParam::HeadphoneVolume: globals_[i] = clampi(v, 0, 127); break;
        case GlobalParam::SoftLimiter:
        case GlobalParam::MasterLimiter: globals_[i] = value >= 0.5f ? 1 : 0; break;
        case GlobalParam::OutputTrim:
            globals_[i] = clampi(v, 0, 1023);
            trimRamp_.setTarget(outputTrimGain(globals_[i]), frame);
            break;
    }
}

void Mixer::setPatternMuteSolo(std::uint16_t mute, std::uint16_t solo, int frame) noexcept
{
    patternMute_ = mute;
    patternSolo_ = solo;
    updateGates(frame);
}

void Mixer::setScene(int scene, int frame) noexcept
{
    if (scene < 0 || scene >= kScenes || scene == scene_)
        return;
    scene_ = scene;
    for (int t = 0; t < kTracks; ++t)
        retarget(t, frame);
    for (int r = 0; r < kRackBuses; ++r)
        retargetRack(r, frame);
    updateGates(frame);
    updateRackGates(frame);
}

void Mixer::retargetRack(int rack, int frame) noexcept
{
    const RackBusParams& p = rackParams_[static_cast<std::size_t>(scene_)][static_cast<std::size_t>(rack)];
    float gl = 1.0f, gr = 1.0f;
    panGains(p.pan, gl, gr);
    auto& r = rackRamps_[static_cast<std::size_t>(rack)];
    r[kernels::PanL].setTarget(gl, frame);
    r[kernels::PanR].setTarget(gr, frame);
    r[kernels::Send].setTarget(sendGain(p.send), frame);
    r[kernels::Fader].setTarget(faderGain(p.volume), frame);
    for (const auto& lane : r)
        if (! lane.idle())
            busyRackRamps_ |= 1u << rack;
}

void Mixer::updateRackGates(int frame) noexcept
{
    std::uint16_t mute = 0, solo = 0;
    for (int r = 0; r < kRackBuses; ++r)
    {
        const auto& p = rackParams_[static_cast<std::size_t>(scene_)][static_cast<std::size_t>(r)];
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

void Mixer::applyLockValues(int track, std::uint8_t mask, std::uint8_t hold, const float* values, int frame) noexcept
{
    LockState& l = locks_[static_cast<std::size_t>(track)];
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
    retarget(track, frame);
    updateGates(frame);
}

void Mixer::hardMute(int track) noexcept
{
    if (track < 0 || track >= kTracks)
        return;
    mute_[static_cast<std::size_t>(track)].cut();
    hardCut_ = static_cast<std::uint16_t>(hardCut_ | 1u << track);
}

bool Mixer::finishLanes(int track, const float* acc) noexcept
{
    auto& r = ramps_[static_cast<std::size_t>(track)];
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
    b.mainBus.clear();
    b.activeRacksMask = 0;
    sendUsed_ = false; // the send bus is cleared by its first tap (or by processSend): most blocks have no send
    stripOut_ = 0;
    rackOut_ = 0;
    std::memset(&meters_, 0, sizeof meters_);
}

void Mixer::stripTrack(int t, BlockBuffers& b, const Hooks& h, bool active) noexcept
{
    const auto ti = static_cast<std::size_t>(t & (kTracks - 1));
    auto& res = result_[ti];
    res = {};
    const bool busy = ((busyRamps_ >> ti) & 1u) != 0;
    if (! active && ! busy && mute_[ti].settled())
    {
        if (sidechain_ != nullptr && sidechain_->hasSubscribedTrackTap(static_cast<int>(ti)))
        {
            sidechain_->publishTrackTap(static_cast<int>(ti), model::SidechainTap::PreFader, nullptr, nullptr);
            sidechain_->publishTrackTap(static_cast<int>(ti), model::SidechainTap::PostInsert, nullptr, nullptr);
            sidechain_->publishTrackTap(static_cast<int>(ti), model::SidechainTap::PostFader, nullptr, nullptr);
        }
        return;
    }
    auto& blk = b.track[ti];
    auto& r = ramps_[ti];
    float* gains = gains_[ti];
    float* muteGain = muteGain_[ti];
    const MuteRamp::Kind mk = mute_[ti].fill(active ? muteGain : nullptr, kN);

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

    if (! active || mk == MuteRamp::Kind::Closed)
    {
        // Silent or fully muted: nothing reaches the buses, the ramps advance exactly as if they had run.
        if (busy)
        {
            kernels::rampFill(lanes, gains, acc, kN);
            res.rampsIdle = finishLanes(static_cast<int>(ti), acc);
        }
        if (sidechain_ != nullptr && sidechain_->hasSubscribedTrackTap(static_cast<int>(ti)))
        {
            sidechain_->publishTrackTap(static_cast<int>(ti), model::SidechainTap::PreFader, nullptr, nullptr);
            sidechain_->publishTrackTap(static_cast<int>(ti), model::SidechainTap::PostInsert, nullptr, nullptr);
            sidechain_->publishTrackTap(static_cast<int>(ti), model::SidechainTap::PostFader, nullptr, nullptr);
        }
        return;
    }
    const bool scSub = sidechain_ != nullptr && sidechain_->hasSubscribedTrackTap(static_cast<int>(ti));
    if (scSub)
        sidechain_->publishTrackTap(static_cast<int>(ti), model::SidechainTap::PreFader, blk.l, blk.r);
    if (h.insert[ti] != nullptr)
    {
        sanitizeBlock(blk.l, blk.r, kN);
        h.insert[ti]->process(blk.l, blk.r);
    }
    if (scSub)
        sidechain_->publishTrackTap(static_cast<int>(ti), model::SidechainTap::PostInsert, blk.l, blk.r);

    kernels::StripArgs a;
    a.l = blk.l;
    a.r = blk.r; // the main bus is summed by endTracks (track order)
    a.mute = mk == MuteRamp::Kind::Buffer ? muteGain : nullptr;
    alignas(16) float constant[kernels::kLanes];
    const auto& sendLane = r[kernels::Send];
    const bool sendOn = sendLane.current() != 0.0f || sendLane.target() != 0.0f;
    if (sendOn)
    {
        auto& tap = sendTap_[ti];
        std::fill(std::begin(tap.l), std::end(tap.l), -0.0f); // −0 + y = y for every y: the tap is exact
        std::fill(std::begin(tap.r), std::end(tap.r), -0.0f);
        a.sendL = tap.l;
        a.sendR = tap.r;
        res.send = true;
    }
    if (busy)
    {
        kernels::rampFill(lanes, gains, acc, kN);
        res.rampsIdle = finishLanes(static_cast<int>(ti), acc);
        a.gains = gains;
        a.rampGains = true;
        res.meter = kernels::strip(a, kN);
    }
    else
    {
        for (int k = 0; k < kernels::kLanes; ++k)
            constant[k] = r[static_cast<std::size_t>(k)].current();
        a.gains = constant;
        if (a.mute == nullptr && ! sendOn && constant[kernels::PanL] == 1.0f && constant[kernels::PanR] == 1.0f &&
            constant[kernels::Fader] == 1.0f)
            res.meter = kernels::sanitizeAndMeter(blk.l, blk.r, kN); // NFR-030: bit-transparent
        else
            res.meter = kernels::strip(a, kN);
    }
    if (scSub)
        sidechain_->publishTrackTap(static_cast<int>(ti), model::SidechainTap::PostFader, blk.l, blk.r);
    res.out = true;
}

void Mixer::endTracks(BlockBuffers& b) noexcept
{
    std::uint16_t rackWritten = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        const TrackResult& res = result_[ti];
        if (res.rampsIdle)
            busyRamps_ &= ~(1u << t);
        if (! res.out)
            continue;
        auto& blk = b.track[ti];
        const bool needSanitize = ! std::isfinite(res.meter.sumL + res.meter.sumR) ||
                                  (res.meter.peakL > 0.0f && res.meter.peakL < base::kDenormalThreshold) ||
                                  (res.meter.peakR > 0.0f && res.meter.peakR < base::kDenormalThreshold);
        if (needSanitize)
            sanitizeBlock(blk.l, blk.r, kN);
        const int rack = trackRackBus_[static_cast<std::size_t>(scene_)][ti];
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
        storeMeter(meters_, t, res.meter);
        stripOut_ = static_cast<std::uint16_t>(stripOut_ | 1u << t); // the assign feed is valid
    }
    // A hard-muted track that is still audible fades back in from the next block.
    for (std::uint32_t cut = hardCut_, t = 0; cut != 0; ++t, cut >>= 1)
        if ((cut & 1u) != 0 && ((audible_ >> t) & 1u) != 0)
            mute_[t].set(false, 0);
    hardCut_ = 0;
}

void Mixer::stripRack(int r, BlockBuffers& b, const Hooks& h, bool active) noexcept
{
    const auto ri = static_cast<std::size_t>(r & (kRackBuses - 1));
    auto& res = rackResult_[ri];
    res = {};
    const bool busy = ((busyRackRamps_ >> ri) & 1u) != 0;
    const bool scSub = sidechain_ != nullptr && sidechain_->hasSubscribedRackTap(static_cast<int>(ri));
    if (! active && ! busy && rackMute_[ri].settled())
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
        a.gains = gains;
        a.rampGains = true;
        res.meter = kernels::strip(a, kN);
    }
    else
    {
        for (int k = 0; k < kernels::kLanes; ++k)
            constant[k] = ramps[static_cast<std::size_t>(k)].current();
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
        rackOut_ = static_cast<std::uint16_t>(rackOut_ | (1u << r));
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
    }
}

void Mixer::processRacks(BlockBuffers& b, const Hooks& h, parallel::ForkJoin* fj) noexcept
{
    rackOut_ = 0;
    std::uint16_t fxHookMask = 0;
    for (int r = 0; r < kRackBuses; ++r)
        if (h.rackFx[static_cast<std::size_t>(r)] != nullptr)
            fxHookMask = static_cast<std::uint16_t>(fxHookMask | (1u << r));
    for (std::uint32_t m = fxHookMask & ~b.activeRacksMask; m != 0; m &= m - 1)
        b.rackBus[static_cast<std::size_t>(__builtin_ctz(m))].clear();
    b.activeRacksMask = static_cast<std::uint16_t>(b.activeRacksMask | fxHookMask);

    if (b.activeRacksMask == 0 && busyRackRamps_ == 0 && unsettledRackMutes_ == 0)
        return;

    std::array<std::uint16_t, kRackBuses> costs {};
    const std::uint32_t workMask =
        (static_cast<std::uint32_t>(b.activeRacksMask) | busyRackRamps_ | unsettledRackMutes_) &
        ((1u << kRackBuses) - 1u);
    for (std::uint32_t m = workMask; m != 0; m &= m - 1)
    {
        const int r = __builtin_ctz(m);
        rackResult_[static_cast<std::size_t>(r)] = {};
        if (((b.activeRacksMask >> r) & 1u) != 0)
        {
            const auto& rp = rackParams_[static_cast<std::size_t>(scene_)][static_cast<std::size_t>(r)];
            const std::uint16_t fxCost = h.rackFx[static_cast<std::size_t>(r)] != nullptr ? 2u : 0u;
            costs[static_cast<std::size_t>(r)] = static_cast<std::uint16_t>(1u + (rp.send > 0 ? 1u : 0u) + fxCost);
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
            std::uint32_t helper = 0u;
            if (fj != nullptr)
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
        const std::uint32_t helper = fj != nullptr ? computeRackHelperPartition(costs) : 0u;
        if (fj != nullptr && helper != 0u)
            fj->run(&Mixer::rackJob, &ctx, workMask & ~helper, helper);
        else
            rackJob(&ctx, workMask);
    }
    endRacks(b, workMask);
}

void Mixer::processSend(BlockBuffers& b, const Hooks& h) noexcept
{
    const bool scSub = sidechain_ != nullptr && sidechain_->hasSubscribedSendTap();
    if (h.sendFx == nullptr)
    {
        // Send FX Off: the return is silence (audio-engine.md "Buses"; there is no dry path around the send FX).
        returnRamp_.fill(nullptr, kN);
        returnActive_ = false;
        b.sendActive = false;
        if (scSub)
        {
            sidechain_->publishSendTap(model::SidechainTap::PreFader, nullptr, nullptr);
            sidechain_->publishSendTap(model::SidechainTap::PostInsert, nullptr, nullptr);
            sidechain_->publishSendTap(model::SidechainTap::PostFader, nullptr, nullptr);
        }
        return;
    }
    if (! sendUsed_)
        b.sendBus.clear();
    sendUsed_ = true;
    if (scSub)
        sidechain_->publishSendTap(model::SidechainTap::PreFader, b.sendBus.l, b.sendBus.r);
    h.sendFx->process(b.sendBus.l, b.sendBus.r);
    if (scSub)
        sidechain_->publishSendTap(model::SidechainTap::PostInsert, b.sendBus.l, b.sendBus.r);
    applyGain(returnRamp_, busGain_, return_.l, return_.r, b.sendBus.l, b.sendBus.r);
    if (scSub)
        sidechain_->publishSendTap(model::SidechainTap::PostFader, return_.l, return_.r);
    returnActive_ = true;
    b.sendActive = true;
    storeMeter(meters_, kMeterSend, kernels::meter(return_.l, return_.r, kN));
}

void Mixer::processMaster(BlockBuffers& b, const Hooks& h) noexcept
{
    const bool scSub = sidechain_ != nullptr && sidechain_->hasSubscribedMasterTap();
    if (stripOut_ == 0 && rackOut_ == 0 && b.activeScenesMask == 0 && ! returnActive_ &&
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
    if (scSub)
        sidechain_->publishMasterTap(model::SidechainTap::PreFader, b.mainBus.l, b.mainBus.r);
    if (h.masterFx != nullptr)
        h.masterFx->process(b.mainBus.l, b.mainBus.r);
    if (scSub)
        sidechain_->publishMasterTap(model::SidechainTap::PostInsert, b.mainBus.l, b.mainBus.r);
    auto& m = b.master;
    std::memcpy(&m, &b.mainBus, sizeof(StereoBlock));
    if (returnActive_) // the send return is added after the master FX (F106)
    {
        dsp::add(m.l, return_.l, kN);
        dsp::add(m.r, return_.r, kN);
    }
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
    if (trimInMaster_) // MIX-060 output trim (main); otherwise the output stage trims every output
        applyGain(trimRamp_, busGain2_, m.l, m.r, m.l, m.r);
    else
        trimRamp_.fill(nullptr, kN); // keep the ramp's state (global() / a later setTrimInMaster(true))
}
} // namespace engine::mix
