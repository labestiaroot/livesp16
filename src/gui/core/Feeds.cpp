#include "gui/core/Feeds.h"

#include "gui/core/UiState.h"
#include "gui/theme/Theme.h"

#include <algorithm>
#include <cmath>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr float kFlashRiseDb = 6.0f; // UID-503: a rise of ≥ 6 dB within one frame above −40 dB = a trigger
constexpr float kFlashFloorDb = -40.0f;
constexpr float kClipDb = -0.05f; // ≥ −0.05 dBFS counts as clipped
constexpr float kSilenceFloorDb = -120.0f; // matches toDb() / Level silence defaults

void decay(EngineFeeds::Level& l, const float in[2], double nowMs, double frameMs) noexcept
{
    const float fall = 20.0f * static_cast<float>(frameMs) / static_cast<float>(tk::motionMeterReleaseMs);
    for (int ch = 0; ch < 2; ++ch)
    {
        l.db[ch] = std::max(in[ch], l.db[ch] - fall);
        if (in[ch] > kSilenceFloorDb)
        {
            if (in[ch] >= l.peakDb[ch] || nowMs - l.peakAtMs[ch] > tk::motionPeakHoldMs)
            {
                l.peakDb[ch] = in[ch];
                l.peakAtMs[ch] = nowMs;
            }
        }
        else if (l.peakDb[ch] > kSilenceFloorDb && nowMs - l.peakAtMs[ch] > tk::motionPeakHoldMs)
        {
            l.peakDb[ch] = kSilenceFloorDb;
        }
        if (in[ch] >= kClipDb)
            l.clipAtMs[ch] = nowMs;
    }
}

void updatePeakHold(float& holdDb, double& holdAtMs, float inDb, double nowMs, double frameMs) noexcept
{
    constexpr float kFloor = EngineFeeds::kPeakHoldFloorDb;
    constexpr float kCeil = EngineFeeds::kPeakHoldCeilDb;
    constexpr float kSilence = EngineFeeds::kPeakHoldSilenceDb;
    const float decayStep = EngineFeeds::kPeakHoldDecayDbPerSec * static_cast<float>(frameMs) / 1000.0f;

    if (! std::isfinite(inDb) || inDb <= kFloor)
    {
        if (holdDb > kFloor && nowMs - holdAtMs > tk::motionPeakHoldMs)
        {
            holdDb -= decayStep;
            if (holdDb <= kFloor)
                holdDb = kSilence;
        }
        return;
    }

    const float clamped = std::clamp(inDb, kFloor, kCeil);
    if (clamped >= holdDb)
    {
        holdDb = clamped;
        holdAtMs = nowMs;
    }
    else if (nowMs - holdAtMs > tk::motionPeakHoldMs)
    {
        holdDb = std::max(clamped, holdDb - decayStep);
        if (holdDb <= clamped)
            holdAtMs = nowMs;
    }
}
} // namespace

float toDb(float linear) noexcept
{
    return linear > 1e-6f ? 20.0f * std::log10(linear) : -120.0f;
}

void EngineFeeds::poll(double nowMs, const UiState* state, std::uint16_t silencedMask) noexcept
{
    if (nowMs == lastPollMs_)
        return;
    const double frameMs = lastPollMs_ < -1e17 ? 1000.0 / 60.0 : std::clamp(nowMs - lastPollMs_, 0.0, 100.0);
    lastPollMs_ = nowMs;
    ++polls_;
    // UiSync's mute/volume truth also silences racks whose state says muted (single rack-meter truth: Feeds owns
    // the decaying holds, UiSync owns the mute/volume gating).
    std::uint16_t silenced = silencedMask;
    if (state != nullptr)
        for (std::size_t r = 0; r < base::kRacks; ++r)
            if (state->racks[r].mute || state->racks[r].volume <= 0)
                silenced = static_cast<std::uint16_t>(silenced | (std::uint16_t {1} << r));
    if (live_)
    {
        playhead_ = suppliedPlayhead_;
        const auto& m = supplied_;
        for (std::size_t t = 0; t < base::kTracks; ++t)
        {
            const float in[2] = {toDb(m.trackPeak[t][0]), toDb(m.trackPeak[t][1])};
            const float before = std::max(tracks_[t].db[0], tracks_[t].db[1]);
            const float now = std::max(in[0], in[1]);
            if (now > kFlashFloorDb && now - before >= kFlashRiseDb)
                hitMs_[t] = nowMs;
            decay(tracks_[t], in, nowMs, frameMs);
            updatePeakHold(trackPeakHold_[t], trackPeakHoldAtMs_[t], now, nowMs, frameMs);
        }
        const float master[2] = {toDb(m.masterPeak[0]), toDb(m.masterPeak[1])};
        const float send[2] = {toDb(m.sendPeak[0]), toDb(m.sendPeak[1])};
        const float sendB[2] = {toDb(m.sendBPeak[0]), toDb(m.sendBPeak[1])};
        const float headphone[2] = {toDb(m.headphonePeak[0]), toDb(m.headphonePeak[1])};
        decay(master_, master, nowMs, frameMs);
        decay(send_, send, nowMs, frameMs);
        decay(sendB_, sendB, nowMs, frameMs);
        decay(headphone_, headphone, nowMs, frameMs);
        updatePeakHold(masterPeakHold_, masterPeakHoldAtMs_, std::max(master[0], master[1]), nowMs, frameMs);
        updatePeakHold(sendPeakHold_, sendPeakHoldAtMs_, std::max(send[0], send[1]), nowMs, frameMs);
        updatePeakHold(sendBPeakHold_, sendBPeakHoldAtMs_, std::max(sendB[0], sendB[1]), nowMs, frameMs);
        updatePeakHold(headphonePeakHold_, headphonePeakHoldAtMs_, std::max(headphone[0], headphone[1]), nowMs, frameMs);
        for (std::size_t r = 0; r < base::kRacks; ++r)
        {
            const bool quiet = (silenced & (std::uint16_t {1} << r)) != 0;
            const float rackIn[2] = {quiet ? kPeakHoldSilenceDb : toDb(m.rackPeak[r][0]),
                                     quiet ? kPeakHoldSilenceDb : toDb(m.rackPeak[r][1])};
            decay(racks_[r], rackIn, nowMs, frameMs);
            updatePeakHold(rackPeakHold_[r], rackPeakHoldAtMs_[r], std::max(rackIn[0], rackIn[1]), nowMs, frameMs);
            rackGrDb_[r] = (! quiet && std::isfinite(m.rackGrDb[r])) ? m.rackGrDb[r] : 0.0f;
        }
    }
    else if (state != nullptr) // no feed: the shell's master meter and rack fallback
    {
        for (int ch = 0; ch < 2; ++ch)
        {
            master_.db[ch] = state->masterDb[ch];
            master_.peakDb[ch] = state->masterPeakDb[ch];
        }
        const float mPeak = std::max(state->masterPeakDb[0], state->masterPeakDb[1]);
        masterPeakHold_ =
            (std::isfinite(mPeak) && mPeak > kPeakHoldFloorDb) ? std::clamp(mPeak, kPeakHoldFloorDb, kPeakHoldCeilDb)
                                                               : kPeakHoldSilenceDb;
        for (std::size_t r = 0; r < base::kRacks; ++r)
        {
            racks_[r].db[0] = racks_[r].db[1] = state->racks[r].levelDb;
            racks_[r].peakDb[0] = racks_[r].peakDb[1] = state->racks[r].peakDb;
            const float rPeak = state->racks[r].peakDb;
            rackPeakHold_[r] = (std::isfinite(rPeak) && rPeak > kPeakHoldFloorDb)
                                   ? std::clamp(rPeak, kPeakHoldFloorDb, kPeakHoldCeilDb)
                                   : kPeakHoldSilenceDb;
            rackGrDb_[r] = state->racks[r].grDb;
        }
    }
    if (state != nullptr)
        for (std::size_t t = 0; t < base::kTracks; ++t)
            hitMs_[t] = std::max(hitMs_[t], state->tracks[t].lastHitMs); // pad presses (shell)
}
} // namespace gui
