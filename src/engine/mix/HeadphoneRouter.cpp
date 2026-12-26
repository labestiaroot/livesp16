#include "engine/mix/HeadphoneRouter.h"

#include "base/Limits.h"
#include "dsp/BlockOps.h"
#include "dsp/GainLaw.h"
#include "engine/mix/RouterKernels.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace engine::mix
{
namespace
{
constexpr int kN = kBlockFrames;
constexpr int kGate = HeadphoneRouter::kGateFrames;

float levelGain(int index) noexcept
{
    index = index < 0 ? 0 : (index > 127 ? 127 : index);
    return dsp::GainLaw::headphoneGain(index); // MIX-041: the fader law × 0.5 (127 = unity)
}

// The selector input of a cue (research SOURCE_PAIRS with router +0x98 = 1: CueMaster and Cue12 are both in2/3).
int sourceOf(Cue c) noexcept
{
    const int i = static_cast<int>(c);
    return i <= static_cast<int>(Cue::Out12) ? 0 : (i <= static_cast<int>(Cue::Out78) ? i - 1 : 4 + i - 5);
}
} // namespace

// ---- Gate: fx_processors.MuteSmoother (N = 44) ----

void HeadphoneRouter::Gate::reset(bool muted) noexcept
{
    muted_ = muted;
    rem_ = 0;
    state_ = muted ? 2 : 0;
    g_ = muted ? 0.0f : 1.0f;
    step_ = muted ? kInv : -kInv;
}

void HeadphoneRouter::Gate::set(bool muted) noexcept
{
    if (muted_ == muted)
        return;
    step_ = muted ? -kInv : kInv;
    muted_ = muted;
    rem_ = kGate - rem_;
    state_ = 1;
}

HeadphoneRouter::Gate::Kind HeadphoneRouter::Gate::fill(float* out, int n) noexcept
{
    if (state_ == 0)
        return Kind::Open;
    if (state_ == 2)
        return Kind::Closed;
    const int total = n;
    int i = 0;
    for (;;)
    {
        if (n == 0)
            return Kind::Buffer;
        if (state_ != 1) // closed after a fade-out that ended in this block
        {
            for (int k = 0; k < n; ++k)
                out[i + k] = 0.0f;
            return Kind::Buffer;
        }
        float g = g_;
        if (n <= rem_)
        {
            for (int k = 0; k < n; ++k)
            {
                out[i + k] = g;
                g = g + step_;
            }
            g_ = g;
            rem_ -= n;
            return Kind::Buffer;
        }
        for (int k = 0; k < rem_; ++k)
        {
            out[i + k] = g;
            g = g + step_;
        }
        i += rem_;
        if (! muted_)
            break;
        n -= rem_;
        state_ = 2;
        rem_ = 0;
        g_ = 0.0f;
    }
    state_ = 0; // open: the rest of the block at gain 1 (the reference leaves those samples untouched)
    rem_ = 0;
    g_ = 1.0f;
    for (; i < total; ++i)
        out[i] = 1.0f;
    return Kind::Buffer;
}

// ---- HeadphoneRouter ----

HeadphoneRouter::HeadphoneRouter() noexcept
{
    (void) dsp::GainLaw::gain(0); // the lazy table, here (message thread)
    level_.reset(levelGain(100));
    gate_.reset(true);
}

void HeadphoneRouter::prepare(double) noexcept
{
    active_ = pending_ = effectiveCue(requested_, mode_);
    curSrc_ = tgtSrc_ = sourceOf(active_);
    sel_.reset(1.0f);
    gate_.reset(active_ == Cue::Master);
    level_.reset(level_.target());
    idleBlocks_ = 0;
    sleeping_ = false;
}

void HeadphoneRouter::setCue(int cueIndex) noexcept
{
    if (cueIndex < 0 || cueIndex >= kCues)
        cueIndex = 0;
    requested_ = static_cast<Cue>(cueIndex);
    retarget(effectiveCue(requested_, mode_));
}

void HeadphoneRouter::setMode(AssignMode m) noexcept
{
    mode_ = m;
    retarget(effectiveCue(requested_, mode_));
}

void HeadphoneRouter::setLevel(float index) noexcept
{
    int i = 0;
    if (std::isfinite(index))
    {
        const double d = std::clamp(static_cast<double>(index), 0.0, 127.0);
        i = static_cast<int>(d + 0.5);
    }
    level_.setTarget(levelGain(i), 0);
}

void HeadphoneRouter::retarget(Cue c) noexcept
{
    pending_ = c; // the selection (research setHeadphoneSource stores the target; process() fades)
    tgtSrc_ = sourceOf(c);
    if (tgtSrc_ == curSrc_)
        active_ = c; // the same selector input (MASTER / OUT 1-2, or a re-selection)
}

void HeadphoneRouter::process(const OutputBuffers& out, const float* const*, const MonitorBuses& mon, float* l,
                              float* r) noexcept
{
    // 0. the selector (research Selector.process): fade the old input out, switch in the first block that starts
    //    with the fade-out over and fade the new one in; a re-selection during the fade-out: see the header (F209).
    if (curSrc_ != tgtSrc_)
    {
        sel_.setTarget(0.0f);
        if (sel_.idle())
        {
            curSrc_ = tgtSrc_;
            active_ = pending_;
            sel_.setTarget(1.0f);
        }
    }
    else if (! quirk_ && sel_.target() == 0.0f)
        sel_.setTarget(1.0f);

    // 1. the selected source (one pair, or one channel duplicated), × the selector fade.
    const float* sl = nullptr;
    const float* sr = nullptr;
    if (curSrc_ < kRouterPairs)
    {
        sl = out.channel(2 * curSrc_);
        sr = out.channel(2 * curSrc_ + 1);
    }
    else
        sl = sr = out.channel(curSrc_ - kRouterPairs);

    // Update monitor gate target before sleep check so cue switches wake immediately.
    gate_.set((gatePendingQuirk_ ? pending_ : active_) == Cue::Master);

    // S24_LE -120 dBFS idle-sleep (ADR-DSP-LIFECYCLE §5.3.2):
    // Sleep only when selector, gate, and level ramps are all idle AND all active sources < -120 dBFS for 4 blocks.
    const bool selIdle = (curSrc_ == tgtSrc_) && sel_.idle();
    const bool allRampsIdle = selIdle && gate_.idle() && level_.idle();
    const bool levelMuted = level_.idle() && level_.current() == 0.0f;
    const bool cueSilent =
        (selIdle && sel_.current() == 0.0f) || dsp::isPairSilentBelow(sl, sr, kN, base::kPhonesSleepThreshold);
    const bool monSilent =
        gate_.closed() || (dsp::isPairSilentBelow(mon.auxL, mon.auxR, kN, base::kPhonesSleepThreshold) &&
                           dsp::isPairSilentBelow(mon.inputL, mon.inputR, kN, base::kPhonesSleepThreshold));
    // SSOT-09 (B3): a non-null phonesAux pair carries isolated preview/metronome this block; sleep only when it
    // is absent or below -120 dBFS (S24_LE), matching the cue/monitor sleep threshold. Audible (> -120 dBFS)
    // samples wake immediately on block 1 via the idleBlocks_ reset below.
    const bool phonesAuxSilent = dsp::isPairSilentBelow(mon.phonesL, mon.phonesR, kN, base::kPhonesSleepThreshold);
    if (phonesAuxSilent && allRampsIdle && (levelMuted || (cueSilent && monSilent)))
    {
        if (idleBlocks_ < base::kIdleSleepHoldBlocks)
            ++idleBlocks_;
        if (idleBlocks_ >= base::kIdleSleepHoldBlocks)
        {
            sleeping_ = true;
            std::memset(l, 0, sizeof(float) * kN);
            std::memset(r, 0, sizeof(float) * kN);
            return;
        }
    }
    else
    {
        idleBlocks_ = 0;
        sleeping_ = false;
    }

    const bool ramp = ! sel_.idle();
    if (ramp)
        sel_.fill(sl != nullptr && sr != nullptr ? selGain_ : nullptr, kN);
    if (sl == nullptr || sr == nullptr || (! ramp && sel_.current() == 0.0f))
    {
        std::memset(l, 0, sizeof(float) * kN);
        std::memset(r, 0, sizeof(float) * kN);
    }
    else if (! ramp) // idle at 1
    {
        std::memcpy(l, sl, sizeof(float) * kN);
        std::memcpy(r, sr, sizeof(float) * kN);
    }
    else
    {
        routing::copyGain(l, sl, selGain_, kN);
        routing::copyGain(r, sr, selGain_, kN);
    }

    // 2a. the monitor buses (Metronome / non-isolated Preview + InputMonitor) behind the 44-sample gate
    //     (closed while the cue is MASTER to prevent +6 dB double summing).
    const auto kind = gate_.fill(gateGain_, kN);
    if (kind != Gate::Kind::Closed)
    {
        const float* pairs[2][2] = {{mon.auxL, mon.auxR}, {mon.inputL, mon.inputR}};
        for (const auto& p : pairs)
        {
            if (p[0] == nullptr || p[1] == nullptr)
                continue;
            if (kind == Gate::Kind::Buffer)
            {
                routing::addGain(l, p[0], gateGain_, kN);
                routing::addGain(r, p[1], gateGain_, kN);
            }
            else
            {
                routing::add(l, p[0], kN);
                routing::add(r, p[1], kN);
            }
        }
    }

    // 2b. isolated pre-listening (BlockBuffers::phonesAux): unity sum across ALL cues incl. MASTER (NO gate).
    if (mon.phonesL != nullptr && mon.phonesR != nullptr)
    {
        routing::add(l, mon.phonesL, kN);
        routing::add(r, mon.phonesR, kN);
    }

    // 3. the HEADPHONES level (100-sample ramp).
    if (level_.idle())
    {
        const float v = level_.current();
        if (v != 1.0f)
        {
            routing::copyScale(l, l, v, kN);
            routing::copyScale(r, r, v, kN);
        }
    }
    else
    {
        level_.fill(levelGain_, kN);
        routing::multiply(l, levelGain_, kN);
        routing::multiply(r, levelGain_, kN);
    }
}
} // namespace engine::mix
