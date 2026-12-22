#include "engine/mix/Mixer.h"
#include "engine/mix/MixerInternal.h"

#include "dsp/BlockOps.h"
#include "engine/afs/AnalogFilterSlot.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/SidechainGraph.h"
#include "engine/mix/TrackSlot.h"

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
            case 0:
                l.volume = values[0];
                break;
            case 1:
                l.pan = values[1];
                break;
            case 2:
                l.send = values[2];
                break;
            default:
                l.mute = values[3] >= 0.5f;
                break;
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

void Mixer::setTrackVolume(int rack, int track, std::uint8_t volume, int frame) noexcept
{
    if (rack < 0 || rack >= kScenes || track < 0 || track >= kTracks)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    const std::uint8_t v = volume > 127u ? 127u : volume;
    params_[ri][ti].volume = v;
    if (((locks_[ri][ti].mask | overridden_[ri][ti]) & 1u) != 0u || mod_[ri][ti][0] != 0.0f)
    {
        retarget(rack, track, frame);
        return;
    }
    auto& fader = ramps_[ri][ti][kernels::Fader];
    fader.setTarget(detail::faderGain(v), frame);
    if (! fader.idle())
    {
        busyRamps_[ri] = static_cast<std::uint16_t>(busyRamps_[ri] | (1u << track));
        busyRackTrackMask_ = static_cast<std::uint16_t>(busyRackTrackMask_ | (1u << rack));
    }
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
    b.rackStripOut.fill(0);
    b.rackStripOutRacks = 0;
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
    const int r = rack & (kScenes - 1);
    const bool rackAudible = ((audibleRacks_ >> r) & 1u) != 0u;
    stripTrackCellImpl(r, track, blk, sendTap, sendTapB, gainsScratch, muteGainScratch, fx, afs, legacyInsert, active,
                       ghostKey, rackAudible, res);
}

void Mixer::stripTrackCellImpl(int rack, int track, StereoBlock& blk, StereoBlock& sendTap, StereoBlock* sendTapB,
                               float* gainsScratch, float* muteGainScratch, fxbank::FxSlotBank* fx,
                               afs::AnalogFilterSlot* afs, BusInsert* legacyInsert, bool active, bool ghostKey,
                               bool rackAudible, TrackResult& res) noexcept
{
    res = {};
    const auto ri = static_cast<std::size_t>(rack & (kScenes - 1));
    const auto ti = static_cast<std::size_t>(track & (kTracks - 1));
    const bool busy = ((busyRamps_[ri] >> ti) & 1u) != 0;
    auto& sendBRamp = sendBRamps_[ri][ti];
    const bool busySB = ((busySendBRamps_[ri] >> ti) & 1u) != 0 || ! sendBRamp.idle();
    const bool scSub =
        sidechain_ != nullptr && sidechain_->hasSubscribedTrackTap(static_cast<int>(ri), static_cast<int>(ti));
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

    const auto runTrackFxAndAfs = [&]() noexcept
    {
        if (legacyInsert != nullptr)
        {
            sanitizeBlock(blk.l, blk.r, kN);
            legacyInsert->process(blk.l, blk.r);
            return;
        }
        const bool needTrackFx = fx != nullptr && ! fx->insertIdle(static_cast<int>(ri), static_cast<int>(ti));
        const bool needAfs = afs != nullptr && ((afs->targetKind() == model::AfsTargetKind::Track &&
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
        else if (scSub && sidechain_ != nullptr)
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

    if (! busy && ! busySB && ! scSub && ! ghostKey && legacyInsert == nullptr)
    {
        const bool needTrackFx = fx != nullptr && ! fx->insertIdle(static_cast<int>(ri), static_cast<int>(ti));
        const bool needAfs = afs != nullptr && ((afs->targetKind() == model::AfsTargetKind::Track &&
                                                 afs->targetRack() == static_cast<int>(ri) &&
                                                 afs->targetTrack() == static_cast<int>(ti)) ||
                                                afs->dipping());
        if (! needTrackFx && ! needAfs && trackVolumeSettledZeroNoSend(static_cast<int>(ri), static_cast<int>(ti)))
            return;
    }

    if (scSub && sidechain_ != nullptr)
        sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PreFader, blk.l,
                                    blk.r);
    runTrackFxAndAfs();
    if (scSub && sidechain_ != nullptr)
        sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostInsert, blk.l,
                                    blk.r);

    kernels::StripArgs a;
    a.l = blk.l;
    a.r = blk.r;
    a.mute = mk == MuteRamp::Kind::Buffer ? muteGainScratch : nullptr;
    const auto& sp = params_[ri][ti];
    a.sendPostFader = ! sp.preFader;
    const bool sendBPostFader = ! sp.preFaderB;
    alignas(16) float constant[kernels::kLanes];
    const auto& sendLane = r[kernels::Send];
    // BOMB #1: gate child tracks' Send A and Send B taps to zero when parent rack is muted/inaudible.
    const bool sendOn = rackAudible && (sendLane.current() != 0.0f || sendLane.target() != 0.0f);
    const bool sendBOn =
        rackAudible && sendTapB != nullptr && (sendBRamp.current() != 0.0f || sendBRamp.target() != 0.0f);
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
                            gainsScratch + kernels::PanR * kN, 1.0f, 1.0f, sendBRamp, sendBPostFader,
                            gainsScratch + kernels::Fader * kN, 1.0f);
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
            res.meter = kernels::sanitizeAndMeter(blk.l, blk.r, kN); // NFR-030: bit-transparent
        else
            res.meter = kernels::strip(a, kN);
    }
    if (scSub && sidechain_ != nullptr)
    {
        // BOMB #1: gate child tracks' Sidechain PostFader publish when parent rack is muted/inaudible
        // (PreFader / PostInsert Ghost Key taps published above remain intact).
        if (rackAudible)
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostFader,
                                        blk.l, blk.r);
        else
            sidechain_->publishTrackTap(static_cast<int>(ri), static_cast<int>(ti), model::SidechainTap::PostFader,
                                        nullptr, nullptr);
    }
    res.out = true;
}

void Mixer::stripTrack(int t, BlockBuffers& b, const Hooks& h, bool active) noexcept
{
    const auto ti = static_cast<std::size_t>(t & (kTracks - 1));
    const int ownerRack = trackRackBus_[static_cast<std::size_t>(scene_)][ti];
    const bool rackAudible = ownerRack < 0 || ((audibleRacks_ >> ownerRack) & 1u) != 0u;
    const bool ghostKey = sidechain_ != nullptr && sidechain_->hasGhostKey(scene_, static_cast<int>(ti));
    stripTrackCellImpl(scene_, static_cast<int>(ti), b.track[ti], sendTap_[ti], &sendBTap_[ti], gains_[ti].data(),
                       muteGain_[ti].data(), nullptr, nullptr, h.insert[ti], active, ghostKey, rackAudible,
                       result_[ti]);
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
        const bool ownerAudible = rack < 0 || ((audibleRacks_ >> rack) & 1u) != 0u;
        const bool trackDirectOut = isTrackDirectOut(scene_, t);
        if (! trackDirectOut)
        {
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
        }
        if (ownerAudible && trackOutput(scene_, t) != 0u)
        {
            std::memcpy(&b.rackTrack[si][ti], &blk, sizeof(StereoBlock));
            b.rackStripOut[si] = static_cast<std::uint16_t>(b.rackStripOut[si] | (1u << t));
            b.rackStripOutRacks = static_cast<std::uint16_t>(b.rackStripOutRacks | (1u << si));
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
        if (ownerAudible)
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
} // namespace engine::mix
