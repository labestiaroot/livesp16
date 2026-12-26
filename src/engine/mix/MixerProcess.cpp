#include "engine/mix/Mixer.h"
#include "engine/mix/MixerInternal.h"

#include "dsp/BlockOps.h"
#include "engine/fx/SidechainGraph.h"
#include "engine/mix/TrackSlot.h"
#include "engine/parallel/ForkJoin.h"

#include <bit>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace engine::mix
{
using detail::applyGain;
using detail::kN;
using detail::sanitizeBlock;
using detail::storeMeter;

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
    if (! std::isfinite(x))
        return 0.0f; // NaN / inf never pass through the limiter (PR-F0)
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
    const float peak = dsp::peakAbs(x, n);
    if (std::isfinite(peak) && peak <= threshold_)
        return; // transparent below −3 dBFS: nothing to do (the usual block)
    for (int i = 0; i < n; ++i)
        x[i] = shape(x[i]);
}

void SoftLimiter::process(float* l, float* r, int n) noexcept
{
    processChannel(l, n);
    processChannel(r, n);
}

// ---- Mixer RT top-level block dispatch ----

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
        if (! isExclusiveDirectOut(rackParams_[ri].outAssign))
        {
            dsp::add(b.mainBus.l, blk.l, kN);
            dsp::add(b.mainBus.r, blk.r, kN);
            mainBusDirty_ = true;
        }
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
    rackIdleForXyMask_ = 0xFFFFu;
    for (int r = 0; r < kRackBuses; ++r)
    {
        const auto ri = static_cast<std::size_t>(r);
        const bool mutedClosed = rackMuteSettledClosed(r) && ! rackRampsBusy(r);
        const bool hasRackFx = h.rackFx[ri] != nullptr;
        const bool hasRackXy = (h.xyFx != nullptr && h.xyFxAwake && h.xyFxTargetRack == r);
        const bool hasTrackAudio = ((b.activeRacksMask >> r) & 1u) != 0;
        if (! mutedClosed && (hasTrackAudio || hasRackFx || rackRampsBusy(r)))
            rackIdleForXyMask_ = static_cast<std::uint16_t>(rackIdleForXyMask_ & ~(1u << r));
        if (! hasRackFx && ! hasRackXy)
            continue;
        if (mutedClosed)
        {
            if (sidechain_ != nullptr && sidechain_->hasSubscribedRackTap(r))
            {
                sidechain_->publishRackTap(r, model::SidechainTap::PreFader, nullptr, nullptr);
                sidechain_->publishRackTap(r, model::SidechainTap::PostInsert, nullptr, nullptr);
                sidechain_->publishRackTap(r, model::SidechainTap::PostFader, nullptr, nullptr);
            }
            continue;
        }
        fxHookMask = static_cast<std::uint16_t>(fxHookMask | (1u << r));
    }
    for (std::uint32_t m = fxHookMask & ~b.activeRacksMask; m != 0; m &= m - 1)
        b.rackBus[static_cast<std::size_t>(__builtin_ctz(m))].clear();
    b.activeRacksMask = static_cast<std::uint16_t>(b.activeRacksMask | fxHookMask);

    if (b.activeRacksMask == 0 && busyRackRamps_ == 0 && busyRackSendBRamps_ == 0 && unsettledRackMutes_ == 0)
        return;

    std::array<std::uint16_t, kRackBuses> costs{};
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
            const bool hasRackXy = (h.xyFx != nullptr && h.xyFxAwake && h.xyFxTargetRack == r);
            const std::uint16_t fxCost = static_cast<std::uint16_t>(
                (h.rackFx[static_cast<std::size_t>(r)] != nullptr ? 2u : 0u) + (hasRackXy ? 2u : 0u));
            costs[static_cast<std::size_t>(r)] =
                static_cast<std::uint16_t>(1u + ((rp.send > 0 || rp.sendB > 0) ? 1u : 0u) + fxCost);
        }
    }

    RackJobCtx ctx{this, &b, &h, b.activeRacksMask};
    const bool hasWorker = fj != nullptr && fj->hasWorker();
    if (sidechain_ != nullptr && sidechain_->rackWaveCount() > 1)
    {
        for (int w = 0; w < sidechain_->rackWaveCount(); ++w)
        {
            const std::uint32_t waveMask = workMask & sidechain_->rackWave(w);
            if (waveMask == 0u)
                continue;
            const int waveActiveRackFx = std::popcount(static_cast<unsigned>(fxHookMask & waveMask));
            std::uint32_t helper = 0u;
            if (hasWorker && waveActiveRackFx >= 2)
            {
                std::array<std::uint16_t, kRackBuses> waveCosts{};
                for (std::uint32_t wm = waveMask; wm != 0; wm &= wm - 1)
                {
                    const int r = __builtin_ctz(wm);
                    waveCosts[static_cast<std::size_t>(r)] = costs[static_cast<std::size_t>(r)];
                }
                helper = computeRackHelperPartition(waveCosts);
            }
            const std::uint32_t core = waveMask & ~helper;
            if (hasWorker && helper != 0u && core != 0u)
                fj->run(&Mixer::rackJob, &ctx, core, helper);
            else
            {
                if (fj != nullptr)
                    fj->recordSkippedWorker();
                rackJob(&ctx, waveMask);
            }
        }
    }
    else
    {
        const int activeRackFx = std::popcount(static_cast<unsigned>(fxHookMask & workMask));
        const std::uint32_t helper = (hasWorker && activeRackFx >= 2) ? computeRackHelperPartition(costs) : 0u;
        const std::uint32_t core = workMask & ~helper;
        if (hasWorker && helper != 0u && core != 0u)
            fj->run(&Mixer::rackJob, &ctx, core, helper);
        else
        {
            if (fj != nullptr)
                fj->recordSkippedWorker();
            rackJob(&ctx, workMask);
        }
    }
    endRacks(b, workMask);
}

void Mixer::processSend(BlockBuffers& b, const Hooks& h) noexcept
{
    // Send A (with -90 dBFS idle-sleep / silent skip, symmetric with Send B)
    const bool scSubA = sidechain_ != nullptr && sidechain_->hasSubscribedSendTap(0);
    if (h.sendFx != lastSendAFx_)
    {
        lastSendAFx_ = h.sendFx;
        sendAIdleBlocks_ = 0;
        sendASleeping_ = false;
    }
    if (h.sendFx == nullptr || (! sendUsed_ && sendASleeping_))
    {
        // Send FX Off or idle-sleeping: the return is silence (audio-engine.md "Buses").
        returnRamp_.fill(nullptr, kN);
        if (returnActive_ || h.sendFx == nullptr)
        {
            storeMeter(meters_, kMeterSend, {});
            metersDirty_ = true;
        }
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
        if (sendUsed_)
        {
            sendAIdleBlocks_ = 0;
            sendASleeping_ = false;
        }
        else
        {
            b.sendBus.clear();
        }
        sendUsed_ = true;
        if (scSubA)
            sidechain_->publishSendTap(0, model::SidechainTap::PreFader, b.sendBus.l, b.sendBus.r);
        h.sendFx->process(b.sendBus.l, b.sendBus.r);
        if (scSubA)
            sidechain_->publishSendTap(0, model::SidechainTap::PostInsert, b.sendBus.l, b.sendBus.r);
        const bool silentA = dsp::isPairSilentBelow(b.sendBus.l, b.sendBus.r, kN, base::kIdleSleepThreshold);
        bool sendASleptNow = false;
        if (silentA)
        {
            if (sendAIdleBlocks_ < base::kIdleSleepHoldBlocks)
                ++sendAIdleBlocks_;
            if (sendAIdleBlocks_ >= base::kIdleSleepHoldBlocks && returnRamp_.idle())
            {
#if ! defined(NDEBUG) || defined(APP_RT_CHECKS)
                assert(! sendASleeping_ && "Send A sleep-edge cleanup invoked twice without wake");
#endif
                sendASleeping_ = true;
                sendASleptNow = true;
                returnRamp_.fill(nullptr, kN);
                returnActive_ = false;
                b.sendActive = false;
                storeMeter(meters_, kMeterSend, {});
                metersDirty_ = true;
                if (scSubA)
                {
                    sidechain_->publishSendTap(0, model::SidechainTap::PreFader, nullptr, nullptr);
                    sidechain_->publishSendTap(0, model::SidechainTap::PostInsert, nullptr, nullptr);
                    sidechain_->publishSendTap(0, model::SidechainTap::PostFader, nullptr, nullptr);
                }
            }
        }
        else
        {
            sendAIdleBlocks_ = 0;
            sendASleeping_ = false;
        }
        if (! sendASleptNow)
        {
            applyGain(returnRamp_, busGain_, return_.l, return_.r, b.sendBus.l, b.sendBus.r);
            if (scSubA)
                sidechain_->publishSendTap(0, model::SidechainTap::PostFader, return_.l, return_.r);
            returnActive_ = true;
            b.sendActive = true;
            storeMeter(meters_, kMeterSend, kernels::meter(return_.l, return_.r, kN));
            metersDirty_ = true;
        }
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
        if (returnBActive_ || h.sendBFx == nullptr)
        {
            storeMeter(meters_, kMeterSendB, {});
            metersDirty_ = true;
        }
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
    const bool silentB = dsp::isPairSilentBelow(b.sendBusB.l, b.sendBusB.r, kN, base::kIdleSleepThreshold);
    bool sendBSleptNow = false;
    if (silentB)
    {
        if (sendBIdleBlocks_ < base::kIdleSleepHoldBlocks)
            ++sendBIdleBlocks_;
        if (sendBIdleBlocks_ >= base::kIdleSleepHoldBlocks && returnBRamp_.idle())
        {
#if ! defined(NDEBUG) || defined(APP_RT_CHECKS)
            assert(! sendBSleeping_ && "Send B sleep-edge cleanup invoked twice without wake");
#endif
            sendBSleeping_ = true;
            sendBSleptNow = true;
            returnBRamp_.fill(nullptr, kN);
            returnBActive_ = false;
            b.sendBActive = false;
            storeMeter(meters_, kMeterSendB, {});
            metersDirty_ = true;
            if (scSubB)
            {
                sidechain_->publishSendTap(1, model::SidechainTap::PreFader, nullptr, nullptr);
                sidechain_->publishSendTap(1, model::SidechainTap::PostInsert, nullptr, nullptr);
                sidechain_->publishSendTap(1, model::SidechainTap::PostFader, nullptr, nullptr);
            }
        }
    }
    else
    {
        sendBIdleBlocks_ = 0;
        sendBSleeping_ = false;
    }
    if (! sendBSleptNow)
    {
        applyGain(returnBRamp_, busGain_, returnB_.l, returnB_.r, b.sendBusB.l, b.sendBusB.r);
        if (scSubB)
            sidechain_->publishSendTap(1, model::SidechainTap::PostFader, returnB_.l, returnB_.r);
        returnBActive_ = true;
        b.sendBActive = true;
        storeMeter(meters_, kMeterSendB, kernels::meter(returnB_.l, returnB_.r, kN));
        metersDirty_ = true;
    }
}

void Mixer::processMaster(BlockBuffers& b, const Hooks& h) noexcept
{
    const bool scSub = sidechain_ != nullptr && sidechain_->hasSubscribedMasterTap();
    if (h.masterFx != lastMasterFx_)
    {
        lastMasterFx_ = h.masterFx;
        masterFxIdleBlocks_ = 0;
        masterFxSleeping_ = false;
    }
    const bool sendAToMain = returnActive_ && sendOutAssign_[0] == 0u;
    const bool sendBToMain = returnBActive_ && sendOutAssign_[1] == 0u;
    const bool hasMasterInput = stripOut_ != 0 || rackOut_ != 0 || sendAToMain || sendBToMain;
    const bool hasPostMasterAudio = (monitorL_ != nullptr && monitorR_ != nullptr) || b.auxActive || b.masterAuxActive;
    const bool masterFxAwake = h.masterFx != nullptr && (hasMasterInput || ! masterFxSleeping_);
    const bool xyOnMaster = (h.xyFx != nullptr && h.xyFxTargetRack < 0);
    const bool xyFxAwake = xyOnMaster && h.xyFxAwake; // SSOT-06: the engine's XY awake verdict
    const bool masterRampsIdle = masterRamp_.idle() && trimRamp_.idle();
    // SSOT-06: what the XY FX is fed this block — the master slept, or the XY hook was the only reason it stayed
    // awake (a draining master FX is the XY FX's input, so it keeps the bus not-idle until it sleeps). The engine
    // returns this as the XY bus-sleep signal: feeding the master's XY-induced awakeness back instead would reset
    // the XY FX's idle drain every block and keep the master and the XY FX awake on each other forever.
    masterIdleForXy_ =
        ! hasMasterInput && ! hasPostMasterAudio && masterRampsIdle && (! masterFxAwake || masterFxSleeping_);
    if (! hasMasterInput && ! hasPostMasterAudio && ! masterFxAwake && ! xyFxAwake && masterRampsIdle)
    {
        b.master.clear();
        if (masterActive_)
        {
            storeMeter(meters_, kMeterMaster, {});
            metersDirty_ = true;
        }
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
    // Sum Send A + Send B returns into mainBus PRE-MASTER (PR-MR-05) only when assigned to Master (BOMB #2).
    if (sendAToMain)
    {
        dsp::add(b.mainBus.l, return_.l, kN);
        dsp::add(b.mainBus.r, return_.r, kN);
        mainBusDirty_ = true;
    }
    if (sendBToMain)
    {
        dsp::add(b.mainBus.l, returnB_.l, kN);
        dsp::add(b.mainBus.r, returnB_.r, kN);
        mainBusDirty_ = true;
    }
    if (scSub)
        sidechain_->publishMasterTap(model::SidechainTap::PreFader, b.mainBus.l, b.mainBus.r);
    if (masterFxAwake)
    {
        if (hasMasterInput)
        {
            masterFxIdleBlocks_ = 0;
            masterFxSleeping_ = false;
        }
        h.masterFx->process(b.mainBus.l, b.mainBus.r);
        mainBusDirty_ = true;
        const bool silentM = dsp::isPairSilentBelow(b.mainBus.l, b.mainBus.r, kN, base::kIdleSleepThreshold);
        if (! hasMasterInput && silentM)
        {
            if (masterFxIdleBlocks_ < base::kIdleSleepHoldBlocks)
                ++masterFxIdleBlocks_;
            if (masterFxIdleBlocks_ >= base::kIdleSleepHoldBlocks && masterRampsIdle)
            {
#if ! defined(NDEBUG) || defined(APP_RT_CHECKS)
                assert(! masterFxSleeping_ && "Master sleep-edge cleanup invoked twice without wake");
#endif
                masterFxSleeping_ = true;
            }
        }
        else if (! silentM)
        {
            masterFxIdleBlocks_ = 0;
            masterFxSleeping_ = false;
        }
        if (! hasMasterInput && ! hasPostMasterAudio && ! xyFxAwake && masterFxSleeping_ && masterRampsIdle)
        {
            b.master.clear();
            storeMeter(meters_, kMeterMaster, {});
            metersDirty_ = true;
            masterActive_ = false;
            if (scSub)
            {
                sidechain_->publishMasterTap(model::SidechainTap::PreFader, nullptr, nullptr);
                sidechain_->publishMasterTap(model::SidechainTap::PostInsert, nullptr, nullptr);
                sidechain_->publishMasterTap(model::SidechainTap::PostFader, nullptr, nullptr);
            }
            return;
        }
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
    if (xyOnMaster) // XY FX strictly BEFORE masterRamp_ & AFS (ADR-DSP-LIFECYCLE §6.1)
        h.xyFx->process(m.l, m.r);
    applyGain(masterRamp_, busGain_, m.l, m.r, m.l, m.r);
    if (b.auxActive) // post-master additions (preview, metronome)
    {
        dsp::add(m.l, b.aux.l, kN);
        dsp::add(m.r, b.aux.r, kN);
    }
    if (b.masterAuxActive) // master-only post-master additions (metronome monitor=Master only)
    {
        dsp::add(m.l, b.masterAux.l, kN);
        dsp::add(m.r, b.masterAux.r, kN);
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
