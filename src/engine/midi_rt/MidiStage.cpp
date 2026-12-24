#include "engine/midi_rt/MidiStage.h"

#include "engine/Engine.h"

#include <algorithm>
#include <cmath>

namespace engine::midi_rt
{
namespace
{
constexpr int kSteerFrames = 2048;       // the phase error is steered out over ~46 ms of the clock's tempo
constexpr double kMaxSteer = 0.05;       // ±5 % rate while steering (plan §9.3)
constexpr int kAudioSteerFrames = 16384; // the audio input's grid: over ~370 ms (its beats jitter by a few ms)
constexpr double kAudioMaxSteer = 0.02;
constexpr double kMaxNudgeOffsetQuarters = 4.0; // ±1 bar clamp prevents runaway drift if nudge stays held
} // namespace

MidiStage::MidiStage() noexcept
{
    for (int t = 0; t < base::kTracks; ++t)
        inChannel_[static_cast<std::size_t>(t)] = outChannel_[static_cast<std::size_t>(t)] =
            static_cast<std::int8_t>(t + 1);
    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto ri = static_cast<std::size_t>(r);
        inRackChannel_[ri] = outRackChannel_[ri] = static_cast<std::uint8_t>(r + 1);
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto ti = static_cast<std::size_t>(t);
            inRackTrackChannel_[ri][ti] = outRackTrackChannel_[ri][ti] = static_cast<std::uint8_t>(t + 1);
        }
    }
    outSched_.attach(&hub_);
    for (auto& port : ccCache_)
        for (auto& ch : port)
            ch.fill(-1);
    lastScene_.fill(-1);
}

void MidiStage::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    clock_.prepare(sampleRate_);
    queue_.prepare();
    follower_.prepare(sampleRate_);
    outSched_.reset();
    setOutLatencyMs(outLatencyMs_); // the compensation in frames depends on the rate
    clockOut_.prepare(sampleRate_);
    pendingStart_ = Pending::None;
    pendingStartAt_ = 0;
    resumePpq_ = -1.0;
    lostHandled_ = false;
    bankPending_ = true;
    startedOnce_ = false;
    lastScene_.fill(-1);
    nudgeOffset_ = 0.0;
    blockStart_ = 0;
    noteMask_.fill(0);
    gatedRacksMask_ = 0;
    newlyGatedRacks_ = 0;
    remoteScene_ = -1;
    activityAt_.fill(-(1LL << 40));
    for (int p = 0; p < kMaxPorts; ++p)
        generation_[static_cast<std::size_t>(p)] = hub_.generation(p);
    setCcResend(ccResend_);
    if (correctionInstalled_ && engine_ != nullptr)
        engine_->transport().transport().setCorrection(nullptr, nullptr);
    correctionInstalled_ = following_ = false;
}

void MidiStage::setEnable(bool output, Enable which, bool on) noexcept
{
    (output ? out_ : in_)[static_cast<std::size_t>(which)] = on;
}

void MidiStage::setInChannel(int track, int channel) noexcept
{
    const auto ti = static_cast<std::size_t>(track & kTracksMask);
    const int clamped = channel < 0 ? 0 : (channel > kChannels ? kChannels : channel);
    inChannel_[ti] = static_cast<std::int8_t>(clamped);
    inRackTrackChannel_[0][ti] = static_cast<std::uint8_t>(clamped);
}

void MidiStage::setOutChannel(int track, int channel) noexcept
{
    // CH1–16, no OFF for legacy 1D API (A p.48).
    const auto ti = static_cast<std::size_t>(track & kTracksMask);
    const int clamped = channel < 1 ? 1 : (channel > kChannels ? kChannels : channel);
    if (outChannel_[ti] != static_cast<std::int8_t>(clamped))
        outSched_.rackTrackNotesOff(0, static_cast<int>(ti));
    outChannel_[ti] = static_cast<std::int8_t>(clamped);
    outRackTrackChannel_[0][ti] = static_cast<std::uint8_t>(clamped);
}

void MidiStage::setMapMode(bool output, std::uint8_t mode) noexcept
{
    const std::uint8_t m = mode != 0u ? 1u : 0u;
    if (output)
    {
        if (outMapMode_ != m)
        {
            outMapMode_ = m;
            outSched_.allNotesOff();
        }
    }
    else
    {
        inMapMode_ = m;
    }
}

void MidiStage::setInRackChannel(int rack, int channel) noexcept
{
    const auto ri = static_cast<std::size_t>(rack & (base::kRacks - 1));
    const int clamped = channel < 0 ? 0 : (channel > kChannels ? kChannels : channel);
    inRackChannel_[ri] = static_cast<std::uint8_t>(clamped);
}

void MidiStage::setOutRackChannel(int rack, int channel) noexcept
{
    const int r = rack & (base::kRacks - 1);
    const auto ri = static_cast<std::size_t>(r);
    const int clamped = channel < 0 ? 0 : (channel > kChannels ? kChannels : channel);
    if (outRackChannel_[ri] != static_cast<std::uint8_t>(clamped))
    {
        outRackChannel_[ri] = static_cast<std::uint8_t>(clamped);
        if (outMapMode_ == 1u)
            outSched_.rackNotesOff(r);
    }
}

void MidiStage::setInRackTrackChannel(int rack, int track, int channel) noexcept
{
    const auto ri = static_cast<std::size_t>(rack & (base::kRacks - 1));
    const auto ti = static_cast<std::size_t>(track & kTracksMask);
    const int clamped = channel < 0 ? 0 : (channel > kChannels ? kChannels : channel);
    inRackTrackChannel_[ri][ti] = static_cast<std::uint8_t>(clamped);
    if (ri == 0u)
        inChannel_[ti] = static_cast<std::int8_t>(clamped);
}

void MidiStage::setOutRackTrackChannel(int rack, int track, int channel) noexcept
{
    const int r = rack & (base::kRacks - 1);
    const int t = track & kTracksMask;
    const auto ri = static_cast<std::size_t>(r);
    const auto ti = static_cast<std::size_t>(t);
    const int clamped = channel < 0 ? 0 : (channel > kChannels ? kChannels : channel);
    if (outRackTrackChannel_[ri][ti] != static_cast<std::uint8_t>(clamped))
    {
        outRackTrackChannel_[ri][ti] = static_cast<std::uint8_t>(clamped);
        if (outMapMode_ == 0u)
            outSched_.rackTrackNotesOff(r, t);
    }
    if (ri == 0u)
        outChannel_[ti] = static_cast<std::int8_t>(clamped);
}

void MidiStage::setSyncSource(SyncSource s) noexcept
{
    if (s != sync_)
    {
        shownTempo_ = 0.0f; // the new source's tempo is shown once it has one
        nudgeOffset_ = 0.0;
    }
    sync_ = s;
}

void MidiStage::setSyncPorts(int dinPort, int usbPort) noexcept
{
    dinPort_ = dinPort & (kMaxPorts - 1);
    usbPort_ = usbPort & (kMaxPorts - 1);
}

void MidiStage::setCcResend(CcResend r) noexcept
{
    ccResend_ = r;
    for (auto& port : ccCache_)
        for (auto& ch : port)
            ch.fill(-1);
}

void MidiStage::setOutLatencyMs(int ms) noexcept
{
    outLatencyMs_ = std::clamp(ms, 0, 200); // ≤ 200 ms: far beyond any port's lead, and bounded as frames below
    const long long frames =
        static_cast<long long>(std::llround((static_cast<double>(outLatencyMs_) / 1000.0) * sampleRate_));
    outLatencyFrames_ = static_cast<int>(std::clamp<long long>(frames, 0, 32768));
    outSched_.setLatencyFrames(outLatencyFrames_);
}

void MidiStage::setGatedRacksMask(std::uint16_t mask) noexcept
{
    newlyGatedRacks_ = static_cast<std::uint16_t>(newlyGatedRacks_ | (mask & ~gatedRacksMask_));
    gatedRacksMask_ = mask;
}

void MidiStage::setTrack(int scene, int track, const TxTrack& t) noexcept
{
    tracks_[static_cast<std::size_t>(scene & (base::kScenes - 1))][static_cast<std::size_t>(track & kTracksMask)] = t;
}

bool MidiStage::setTrackParam(int scene, int track, params::ParamId id, float value) noexcept
{
    return applyTxParam(
        tracks_[static_cast<std::size_t>(scene & (base::kScenes - 1))][static_cast<std::size_t>(track & kTracksMask)],
        id, value);
}

const TxTrack& MidiStage::track(int scene, int t) const noexcept
{
    return tracks_[static_cast<std::size_t>(scene & (base::kScenes - 1))][static_cast<std::size_t>(t & kTracksMask)];
}

void MidiStage::beginPeriod(std::int64_t frame, std::int64_t timeNs, int frames, int leadFrames) noexcept
{
    clock_.period(frame, timeNs, frames, leadFrames);
    hub_.publishAnchor(clock_.anchor());
}

void MidiStage::updateFollowing() noexcept
{
    const bool midi =
        (sync_ == SyncSource::DinMidi || sync_ == SyncSource::UsbMidi) && in_[static_cast<std::size_t>(Enable::Clock)];
    const bool want = midi || followingGrid();
    if (midi != following_ || (midi && syncPort() != followPort_))
    {
        following_ = midi;
        followPort_ = syncPort(); // another master (DIN ↔ USB): its ticks start a fresh fit
        follower_.reset();
        pendingStart_ = Pending::None;
        pendingStartAt_ = 0;
        resumePpq_ = -1.0;
        lostHandled_ = false;
    }
    if (want == correctionInstalled_ || engine_ == nullptr)
        return;
    engine_->transport().transport().setCorrection(want ? &MidiStage::correction : nullptr, want ? this : nullptr);
    correctionInstalled_ = want;
    if (! want)
        event(static_cast<int>(EngineEvent::Kind::SyncTempo), 0, 0, 0, 0.0f);
}

void MidiStage::correction(void* self, double ppq, double& bpm, double& phase) noexcept
{
    static_cast<MidiStage*>(self)->correct(ppq, bpm, phase);
}

void MidiStage::correct(double ppq, double& bpm, double& phase) noexcept
{
    auto& tr = engine_->transport().transport();
    // NUDGE while following (FW setMidiNudgeOnUp/Down): a persistent offset of the phase, cleared by RESET.
    // Applied only once a valid clock + phase reference exist, using the master's pure rate (qpf from tempo).
    auto applyNudge = [&](double qpf) noexcept
    {
        if (tr.nudge() != 0)
        {
            nudgeOffset_ =
                std::clamp(nudgeOffset_ + tr.nudge() * static_cast<double>(tr.nudgeAmount()) * qpf * kBlockFrames,
                           -kMaxNudgeOffsetQuarters, kMaxNudgeOffsetQuarters);
        }
    };

    double target = 0.0, tempo = 0.0;
    bool hasPhase = false;
    const bool audio = sync_ == SyncSource::AudioIn;
    if (followingGrid())
    {
        const BeatGrid& grid = audio ? audioGrid_ : grid_;
        if (! grid.valid || ! (grid.bpm > 0.0))
            return;
        tempo = grid.bpm;
        if (grid.mode != BeatGrid::Bpm)
        {
            const double qpf = tempo / (60.0 * sampleRate_);
            applyNudge(qpf);
            // The master's beat in our quarters: beat phase from its time; BAR also places the beat in the bar.
            // The frame heard at beatNs is rendered `lead` earlier; the audio input's grid names that frame itself.
            const double beatFrame = grid.beatFrame >= 0.0
                                         ? grid.beatFrame
                                         : clock_.frameOf(grid.beatNs) -
                                               static_cast<double>(clock_.anchor().leadNs) / clock_.anchor().nsPerFrame;
            const double beatsSince = (static_cast<double>(blockStart_) - beatFrame) * qpf;
            const double period = grid.mode == BeatGrid::Bar ? 4.0 : 1.0;
            const double masterPhase = (grid.mode == BeatGrid::Bar ? (grid.beatInBar - 1) : 0) + beatsSince;
            const double ours = ppq - nudgeOffset_;
            double d = std::fmod(masterPhase - ours, period);
            d = d > period / 2 ? d - period : (d < -period / 2 ? d + period : d);
            target = ppq + d;
            hasPhase = true;
        }
    }
    else
    {
        if (! following_ || ! follower_.locked() || follower_.lost(blockStart_))
            return; // SYN-013: the last tempo is kept (the transport keeps its corrected rate)
        tempo = follower_.tempo();
        if (! (tempo > 0.0))
            return;
        const double qpf = tempo / (60.0 * sampleRate_);
        if (! follower_.hasPosition() && ! follower_.positionPending() && pendingStart_ == Pending::None)
        {
            // No Start / SPP placed the clock (sync switched on while playing, the clock back after a loss): the
            // transport keeps its bars and locks onto the nearest tick.
            follower_.adoptPosition(ppq - nudgeOffset_ +
                                    (follower_.lastTickTime() - static_cast<double>(blockStart_)) * qpf);
        }
        if (follower_.hasPosition())
        {
            applyNudge(qpf);
            target = follower_.ppqAt(static_cast<double>(blockStart_)) + nudgeOffset_;
            hasPhase = true;
        }
    }
    double b = tempo;
    if (hasPhase)
    {
        const double err = target - ppq; // quarters
        if (std::fabs(err) > (audio ? kAudioJump : 0.5 / 24.0))
            phase = err; // far off (SPP, a lost stretch of clock): jump onto the clock
        else
        {
            const double qpf = tempo / (60.0 * sampleRate_);
            const double maxSteer = audio ? kAudioMaxSteer : kMaxSteer;
            double steer = err / (qpf * (audio ? kAudioSteerFrames : kSteerFrames));
            steer = steer > maxSteer ? maxSteer : (steer < -maxSteer ? -maxSteer : steer);
            b = tempo * (1.0 + steer);
        }
    }
    bpm = b;
}

bool MidiStage::syncLost() const noexcept
{
    switch (sync_)
    {
    case SyncSource::Internal:
        return false;
    case SyncSource::ProDjLink:
        return ! grid_.valid;
    case SyncSource::AudioIn:
        return ! audioGrid_.valid || audioGrid_.holding;
    default:
        return following_ && (follower_.ticks() == 0 || follower_.lost(blockStart_));
    }
}

float MidiStage::nudgeOffsetMs() const noexcept
{
    if (sync_ == SyncSource::Internal || nudgeOffset_ == 0.0)
        return 0.0f;
    double bpm = 0.0;
    if (sync_ == SyncSource::ProDjLink && grid_.valid && grid_.bpm > 0.0)
        bpm = grid_.bpm;
    else if (sync_ == SyncSource::AudioIn && audioGrid_.valid && audioGrid_.bpm > 0.0)
        bpm = audioGrid_.bpm;
    else if (following_ && follower_.locked() && follower_.tempo() > 0.0)
        bpm = follower_.tempo();
    else if (shownTempo_ > 0.0f)
        bpm = static_cast<double>(shownTempo_);
    else if (engine_ != nullptr && engine_->transport().bpm() > 0.0)
        bpm = engine_->transport().bpm();
    else
        bpm = 120.0;
    return static_cast<float>(nudgeOffset_ * 60000.0 / bpm);
}

MidiStats MidiStage::stats() const noexcept
{
    MidiStats s;
    s.received = queue_.received();
    s.late = queue_.late();
    s.notesIn = notesIn_;
    s.ccsIn = ccsIn_;
    s.ticksIn = ticksIn_;
    s.sent = outSched_.sent();
    s.dropped = outSched_.dropped() + queue_.dropped() + hub_.inDropped() + hub_.outDropped() + hub_.writerDropped();
    s.ignored = ignored_;
    s.burstTruncations = outSched_.burstTruncations();
    return s;
}
} // namespace engine::midi_rt
