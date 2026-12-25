#include "engine/mix/Mixer.h"
#include "engine/mix/MixerInternal.h"

#include "dsp/BlockOps.h"
#include "engine/fx/SidechainGraph.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace engine::mix
{
using detail::computeSendBTap;
using detail::kN;
using detail::sanitizeBlock;
using detail::storeMeter;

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

void Mixer::endTracksSingleRack(int rack, BlockBuffers& b) noexcept
{
    const auto ri = static_cast<std::size_t>(rack & (kScenes - 1));
    const bool isFocused = static_cast<int>(ri) == scene_;
    const bool rackAudible = ((audibleRacks_ >> ri) & 1u) != 0u;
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
        // BOMB #2 exclusivity: direct-out tracks bypass parent rackBus (no double-output to MAIN + OUT 3/4..7/8).
        if (! isTrackDirectOut(static_cast<int>(ri), t))
        {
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
        }
        // BOMB #1 + #2: populate all-16-rack direct-out storage for every audible rack with an assigned track output.
        if (rackAudible && trackOutput(static_cast<int>(ri), t) != 0u)
        {
            std::memcpy(&b.rackTrack[ri][ti], &blk, sizeof(StereoBlock));
            b.rackStripOut[ri] = static_cast<std::uint16_t>(b.rackStripOut[ri] | (1u << t));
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
        trackPeak_[ri][ti] = std::max(res.meter.peakL, res.meter.peakR);
        if (isFocused)
        {
            storeMeter(meters_, t, res.meter);
            metersDirty_ = true;
            if (rackAudible)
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
    const bool ghostKey = sidechain_ != nullptr && ((sidechain_->ghostKeyRacksMask() >> ri) & 1u) != 0;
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

    const auto runRackFx = [&]() noexcept
    {
        if (h.rackFx[ri] != nullptr)
        {
            sanitizeBlock(blk.l, blk.r, kN);
            h.rackFx[ri]->process(blk.l, blk.r);
        }
        if (h.xyFx != nullptr && h.xyFxTargetRack == static_cast<int>(ri))
        {
            sanitizeBlock(blk.l, blk.r, kN);
            h.xyFx->process(blk.l, blk.r);
        }
    };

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
        if (active && ghostKey && sidechain_ != nullptr)
        {
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PreFader, blk.l, blk.r);
            runRackFx();
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PostInsert, blk.l, blk.r);
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PostFader, nullptr, nullptr);
        }
        else if (scSub && sidechain_ != nullptr)
        {
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PreFader, nullptr, nullptr);
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PostInsert, nullptr, nullptr);
            sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PostFader, nullptr, nullptr);
        }
        return;
    }

    if (scSub)
        sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PreFader, blk.l, blk.r);
    runRackFx();
    if (scSub)
        sidechain_->publishRackTap(static_cast<int>(ri), model::SidechainTap::PostInsert, blk.l, blk.r);

    kernels::StripArgs a;
    a.l = blk.l;
    a.r = blk.r;
    a.mute = mk == MuteRamp::Kind::Buffer ? muteGain : nullptr;
    const auto& rp = rackParams_[ri];
    a.sendPostFader = ! rp.sendAPreFader;
    const bool sendBPostFader = ! rp.sendBPreFader;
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
                            gains + kernels::PanR * kN, 1.0f, 1.0f, sendBRamp, sendBPostFader,
                            gains + kernels::Fader * kN, 1.0f);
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
                            constant[kernels::PanR], sendBRamp, sendBPostFader, nullptr, constant[kernels::Fader]);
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
} // namespace engine::mix
