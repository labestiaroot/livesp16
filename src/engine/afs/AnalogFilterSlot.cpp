#include "engine/afs/AnalogFilterSlot.h"

#include "dsp/BlockOps.h"
#include "dsp/Vec.h"
#include "engine/Topology.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace engine::afs
{
// ============================================================================================ ExternalLoop ====

namespace
{
struct Click
{
    float v[ExternalLoop::kClickLength];
    Click() noexcept // −20 dBFS Hann burst (peak 0.1)
    {
        for (int j = 0; j < ExternalLoop::kClickLength; ++j)
            v[j] = static_cast<float>(0.1 * (0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * (j + 1) /
                                                                 (ExternalLoop::kClickLength + 1))));
    }
};
const Click kClick;
constexpr auto kBlockBytes = sizeof(float) * kBlockFrames;
} // namespace

const float* ExternalLoop::click() noexcept
{
    return kClick.v;
}

void ExternalLoop::prepare() noexcept
{
    reset();
    sendRamp_ = kSendFade; // prepare() settles: no fade-in
}

void ExternalLoop::reset() noexcept
{
    send_.clear();
    sendRamp_ = 0; // the send fades in over 128 samples: the return then starts from silence, whatever its latency
    if (ping_ != Ping::Idle)
        failPing(); // a change of the point interrupted the measurement
}

void ExternalLoop::startPing() noexcept
{
    ping_ = Ping::Flush; // the loop first empties of program (≤ 2048 frames of latency), then the click
    flushed_ = 0;
    captured_ = 0;
    clickSent_ = false;
}

void ExternalLoop::failPing() noexcept
{
    ping_ = Ping::Idle;
    latency_.store(-1, std::memory_order_release);
    pings_.store(pings_.load(std::memory_order_relaxed) + 1, std::memory_order_release);
}

void ExternalLoop::process(float* l, float* r) noexcept
{
    if (ping_ == Ping::Flush || ping_ == Ping::Capture)
    {
        send_.clear(); // the program is muted on the send while the loop empties and the click travels
        if (ping_ == Ping::Capture && ! clickSent_)
        {
            std::memcpy(send_.l, kClick.v, sizeof kClick.v);
            std::memcpy(send_.r, kClick.v, sizeof kClick.v);
            clickSent_ = true;
        }
    }
    else if (sendRamp_ < kSendFade)
    {
        for (int i = 0; i < kBlockFrames; ++i)
        {
            if (sendRamp_ < kSendFade)
                ++sendRamp_;
            const float g = static_cast<float>(sendRamp_) * (1.0f / kSendFade);
            send_.l[i] = l[i] * g;
            send_.r[i] = r[i] * g;
        }
    }
    else
    {
        std::memcpy(send_.l, l, kBlockBytes);
        std::memcpy(send_.r, r, kBlockBytes);
    }
    if (retL_ != nullptr && invertReturn_)
    {
        dsp::scale(l, retL_, -1.0f, kBlockFrames);
        dsp::scale(r, retR_, -1.0f, kBlockFrames);
    }
    else if (retL_ != nullptr)
    {
        std::memcpy(l, retL_, kBlockBytes);
        std::memcpy(r, retR_, kBlockBytes);
    }
    else
    {
        std::memset(l, 0, kBlockBytes);
        std::memset(r, 0, kBlockBytes);
    }
    advance();
}

void ExternalLoop::scaleSend(const float* gain) noexcept
{
    dsp::vec::mulv(send_.l, gain, kBlockFrames);
    dsp::vec::mulv(send_.r, gain, kBlockFrames);
}

void ExternalLoop::advance() noexcept
{
    // Once per block: called by process() and, for a block without it, by the slot's endBlock(); setReturn() re-arms
    // it at every block start.
    if (ticked_)
        return;
    ticked_ = true;
    switch (ping_)
    {
    case Ping::Idle: break;
    case Ping::Flush:
        flushed_ += kBlockFrames;
        if (flushed_ >= kFlushFrames)
            ping_ = Ping::Capture; // the click goes out with the next processed block
        break;
    case Ping::Capture:
        if (! clickSent_)
            break;
        if (captured_ + kBlockFrames <= kPingFrames)
        {
            if (retL_ != nullptr && invertReturn_)
                dsp::scale(capture_ + captured_, retL_, -1.0f, kBlockFrames);
            else if (retL_ != nullptr)
                std::memcpy(capture_ + captured_, retL_, kBlockBytes);
            else
                std::memset(capture_ + captured_, 0, kBlockBytes);
            captured_ += kBlockFrames;
        }
        if (captured_ >= kPingFrames)
        {
            ping_ = Ping::Analyse;
            nextLag_ = 0;
            best_ = 0.0f;
            bestLag_ = -1;
        }
        break;
    case Ping::Analyse:
    {
        const int last = kPingFrames - kClickLength; // inclusive
        const int to = std::min(nextLag_ + kLagsPerBlock, last + 1);
        correlate(capture_, kPingFrames, kClick.v, kClickLength, nextLag_, to, best_, bestLag_);
        nextLag_ = to;
        if (nextLag_ > last)
            finishAnalysis();
        break;
    }
    }
}

void ExternalLoop::correlate(const float* captured, int n, const float* clk, int clickLen, int fromLag, int toLag,
                             float& bestValue, int& bestLag) noexcept
{
    if (captured == nullptr || clk == nullptr || clickLen <= 0 || fromLag < 0 || n <= 0)
        return;
    // RED-01: strictly signed correlation (no fabs()) so 180-deg phase inversion is detected unambiguously.
    for (int lag = fromLag; lag < toLag && lag + clickLen <= n; ++lag)
    {
        float acc = 0.0f;
        for (int j = 0; j < clickLen; ++j)
            acc += captured[lag + j] * clk[j];
        if (acc > bestValue)
        {
            bestValue = acc;
            bestLag = lag;
        }
    }
}

void ExternalLoop::finishAnalysis() noexcept
{
    float energy = 0.0f;
    for (float v : kClick.v)
        energy += v * v;
    // Nothing above −60 dB of the click came back: failed. The capture starts with the return read in the click's own
    // block (the device input of the block before: the engine's one-block input latency is in the lag).
    const int result = best_ >= 1.0e-3f * energy && bestLag_ >= 0 ? bestLag_ : -1;
    ping_ = Ping::Idle;
    latency_.store(result, std::memory_order_release);
    pings_.store(pings_.load(std::memory_order_relaxed) + 1, std::memory_order_release);
}

// ======================================================================================== AnalogFilterSlot ====

AnalogFilterSlot::AnalogFilterSlot() noexcept
{
    for (int r = 0; r < base::kRacks; ++r)
        for (int t = 0; t < kTracks; ++t)
        {
            auto& h = hooks_[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)];
            h.slot = this;
            h.rack = r;
            h.track = t;
        }
    std::fill(std::begin(dipGain_), std::end(dipGain_), 1.0f);
}

void AnalogFilterSlot::prepare(double sampleRate, bool invertReturn) noexcept
{
    const double fs = (std::isfinite(sampleRate) && sampleRate > 0.0) ? sampleRate : 44100.0;
    loop_.setInvertReturn(invertReturn);
    loop_.prepare();
    overHoldSamples_ = static_cast<int>(0.5 * fs + 0.5);
    cur_ = target_ = wanted(); // no dip across a prepare
    phase_ = Dip::None;
    count_ = kDipSamples;
    clearDipPaths();
    dipBlock_ = false;
    std::fill(std::begin(dipGain_), std::end(dipGain_), 1.0f);
    driveCur_ = driveTarget_ = driveGain(drive_);
    driveLeft_ = 0;
    overPeak_ = 0.0f;
    overHold_ = 0;
    overLevel_.store(0.0f, std::memory_order_relaxed);
    pingPending_ = false;
    pingPendingBlocks_ = 0;
    sent_ = visited_ = driveRan_ = overRan_ = false;
    cancelCrossfade();
    xfBlock_ = false;
}

void AnalogFilterSlot::setLoopLatencyFrames(int frames) noexcept
{
    loopLatencyFrames_ = std::clamp(frames, 0, 65536);
}

void AnalogFilterSlot::setConfig(const AfsConfig& c) noexcept
{
    config_ = c;
    config_.track = static_cast<std::int8_t>(c.track < 0 ? -1 : std::min<int>(c.track, kTracks - 1));
    config_.targetRack = static_cast<std::int8_t>(std::clamp<int>(c.targetRack, 0, base::kRacks - 1));
    if (config_.targetKind == model::AfsTargetKind::Master && config_.track >= 0)
        config_.targetKind = model::AfsTargetKind::Track;
    request();
}

void AnalogFilterSlot::setTarget(model::AfsTargetKind kind, int targetRack, int targetTrack, bool active,
                                 bool postFx) noexcept
{
    AfsConfig c;
    c.active = active;
    c.postFx = postFx;
    c.targetKind = kind;
    c.targetRack = static_cast<std::int8_t>(std::clamp(targetRack, 0, base::kRacks - 1));
    c.track = (kind == model::AfsTargetKind::Track)
                  ? static_cast<std::int8_t>(targetTrack < 0 ? -1 : std::min(targetTrack, kTracks - 1))
                  : static_cast<std::int8_t>(-1);
    setConfig(c);
}

void AnalogFilterSlot::setDrive(int index1023) noexcept
{
    drive_ = std::clamp(index1023, 0, 1023);
    driveTarget_ = driveGain(drive_);
    driveStep_ = (driveTarget_ - driveCur_) / 100.0f; // F107: the 100-sample linear ramp
    driveLeft_ = 100;
}

static_assert(AnalogFilterSlot::primeBlocksForLatency(804) == base::kTracks,
              "Minimal-Delay contract: 804-frame Prophet-6 lag primes for kTracks blocks");

void AnalogFilterSlot::ping() noexcept
{
    if (! looping())
    {
        pingPending_ = false;
        pingPendingBlocks_ = 0;
        loop_.failPing();
        return;
    }
    if (phase_ == Dip::None && ! dipBlock_ && xf_ == Xfade::None && ! xfBlock_)
    {
        pingPending_ = false;
        pingPendingBlocks_ = 0;
        loop_.startPing();
        return;
    }
    // Actively looping while a dip or crossfade transition is in flight: defer ping until settled.
    pingPending_ = true;
    pingPendingBlocks_ = 0;
}

void AnalogFilterSlot::addDipPath(const Point& p) noexcept
{
    switch (p.kind)
    {
    case model::AfsTargetKind::Master:
        dipMasterPath_ = true;
        break;
    case model::AfsTargetKind::Rack:
        if (p.rack >= 0 && p.rack < base::kRacks)
            dipRackPaths_ = static_cast<std::uint16_t>(dipRackPaths_ | (1u << p.rack));
        break;
    case model::AfsTargetKind::Track:
        if (p.rack >= 0 && p.rack < base::kRacks && p.track >= 0 && p.track < kTracks)
            dipTrackPaths_[static_cast<std::size_t>(p.rack)] = static_cast<std::uint16_t>(
                dipTrackPaths_[static_cast<std::size_t>(p.rack)] | (1u << p.track));
        break;
    }
}

void AnalogFilterSlot::clearDipPaths() noexcept
{
    dipTrackPaths_.fill(0);
    dipRackPaths_ = 0;
    dipMasterPath_ = false;
}

AnalogFilterSlot::Point AnalogFilterSlot::wanted() const noexcept
{
    Point p;
    if (config_.targetKind == model::AfsTargetKind::Rack)
    {
        p.kind = model::AfsTargetKind::Rack;
        p.route = config_.postFx ? Route::RackPostFx : Route::RackPreFx;
        p.rack = static_cast<std::int8_t>(std::clamp<int>(config_.targetRack, 0, base::kRacks - 1));
        p.track = -1;
    }
    else if (config_.targetKind == model::AfsTargetKind::Track && config_.track >= 0)
    {
        p.kind = model::AfsTargetKind::Track;
        p.route = config_.postFx ? Route::TrackPostFx : Route::TrackPreFx;
        p.rack = static_cast<std::int8_t>(std::clamp<int>(config_.targetRack, 0, base::kRacks - 1));
        p.track = static_cast<std::int8_t>(std::clamp<int>(config_.track, 0, kTracks - 1));
    }
    else
    {
        p.kind = model::AfsTargetKind::Master;
        p.route = Route::Master;
        p.rack = 0;
        p.track = -1;
    }
    p.active = config_.active;
    p.loop = sendPort_ && returnPort_;
    return p;
}

void AnalogFilterSlot::request() noexcept
{
    const Point w = wanted();
    if (w == target_)
        return;
    target_ = w;
    if (phase_ == Dip::None && crossfades(w))
    {
        steer(w.active); // no dip: the primed crossfade (or its reversal)
        return;
    }
    switch (phase_)
    {
    case Dip::None:
        if (w == cur_)
            return;
        if (! w.active && ! cur_.active && xf_ == Xfade::None)
        {
            cur_ = w; // nothing sounds through the slot before or after (the master drive stays where it is)
            return;
        }
        phase_ = Dip::Down; // a running crossfade goes on under the dip; switchPoint() ends it
        clearDipPaths();
        addDipPath(cur_);
        addDipPath(w);
        break;
    case Dip::Down:
        addDipPath(w);
        break;
    case Dip::Up:
        phase_ = Dip::Down; // from the gain reached so far
        addDipPath(cur_);
        addDipPath(w);
        break;
    }
}

bool AnalogFilterSlot::crossfades(const Point& w) const noexcept
{
    // Only an ACTIVE toggle at the same point with the loop present before and after (its lag known) crossfades; the
    // rest (a point change, the loop coming or going, lag 0) keeps the AFS-006 dip.
    return loopLatencyFrames_ > 0 && w.loop && cur_.loop && w.samePoint(cur_) &&
           (w.active != cur_.active || xf_ != Xfade::None);
}

void AnalogFilterSlot::steer(bool on) noexcept
{
    if (xf_ == Xfade::None)
    {
        if (loop_.pinging())
            loop_.failPing(); // the measurement needs a steady loop
        // From the steady state: OFF has neither wet nor send, ON has both at 1.
        mix_ = cur_.active ? kCrossfadeSamples : 0;
        sendLevel_ = cur_.active ? ExternalLoop::kSendFade : 0;
    }
    if (on)
    {
        if (xf_ == Xfade::None || xf_ == Xfade::Out)
        {
            // The loop fills with program for its whole lag before the return is heard; a wet part still sounding
            // (ON during CrossfadeOut) fades out meanwhile, before the send's ramp-down reaches the return. The prime
            // covers the lag, the engine's one-block input latency of the return and the send's 128-sample fade-in:
            // the return is at full level when CrossfadeIn starts (804 → 16 blocks; the lag alone, 13 blocks, would
            // crossfade into a return still ramping in: a ~20 % dip).
            xf_ = Xfade::Prime;
            primeLeft_ = primeBlocksForLatency(loopLatencyFrames_);
        }
    }
    else if (xf_ != Xfade::Out)
        xf_ = Xfade::Out; // from the wet weight and the send level reached so far
}

void AnalogFilterSlot::cancelCrossfade() noexcept
{
    xf_ = Xfade::None;
    primeLeft_ = mix_ = sendLevel_ = 0;
}

void AnalogFilterSlot::crossfadeCurves() noexcept
{
    xfBlock_ = false;
    if (xf_ == Xfade::None)
        return;
    // The end, at the block boundary after the ramps reached it (never under a dip: its switch ends the crossfade).
    if (phase_ == Dip::None && ((xf_ == Xfade::In && mix_ == kCrossfadeSamples) ||
                                (xf_ == Xfade::Out && mix_ == 0 && sendLevel_ == 0)))
    {
        cur_ = target_;
        cancelCrossfade();
        return;
    }
    if (xf_ == Xfade::Prime && primeLeft_ == 0 && mix_ == 0)
        xf_ = Xfade::In;
    const int sendStep = xf_ == Xfade::Out ? -1 : 1;
    const int mixStep = xf_ == Xfade::In ? 1 : -1;
    sendFull_ = true;
    wetZero_ = true;
    wetFull_ = true;
    for (int i = 0; i < kBlockFrames; ++i)
    {
        sendLevel_ = std::clamp(sendLevel_ + sendStep, 0, ExternalLoop::kSendFade);
        mix_ = std::clamp(mix_ + mixStep, 0, kCrossfadeSamples);
        sendGain_[i] = static_cast<float>(sendLevel_) * (1.0f / ExternalLoop::kSendFade);
        mixGain_[i] = static_cast<float>(mix_) * (1.0f / kCrossfadeSamples);
        sendFull_ = sendFull_ && sendLevel_ == ExternalLoop::kSendFade;
        wetZero_ = wetZero_ && mix_ == 0;
        wetFull_ = wetFull_ && mix_ == kCrossfadeSamples;
    }
    if (xf_ == Xfade::Prime && primeLeft_ > 0)
        --primeLeft_;
    xfBlock_ = true;
}

void AnalogFilterSlot::switchPoint() noexcept
{
    const bool toLoop = target_.active && target_.loop;
    const bool sameLoop = cur_.active && cur_.loop && cur_.samePoint(target_) && xf_ == Xfade::None;
    cancelCrossfade(); // the dip reached 0: a running crossfade ends silent
    cur_ = target_;
    if (toLoop && ! sameLoop)
        loop_.reset(); // the send fades in (its return then starts from silence)
}

void AnalogFilterSlot::beginBlock(bool sendPort, const float* returnL, const float* returnR) noexcept
{
    const bool ret = returnL != nullptr && returnR != nullptr;
    loop_.setReturn(ret ? returnL : nullptr, ret ? returnR : nullptr);
    if (sendPort != sendPort_ || ret != returnPort_)
    {
        sendPort_ = sendPort;
        returnPort_ = ret;
        loopSeen_.store(sendPort && ret, std::memory_order_relaxed);
        request(); // the loop may come or go, with the dip
    }

    // AFS-006: the switch at the block boundary where the gain reached 0, then this block's gain curve.
    if (phase_ == Dip::Down && count_ == 0)
    {
        switchPoint();
        phase_ = Dip::Up;
    }
    dipBlock_ = phase_ != Dip::None;
    if (dipBlock_)
    {
        for (int i = 0; i < kBlockFrames; ++i)
        {
            if (phase_ == Dip::Down)
                count_ = count_ > 0 ? count_ - 1 : 0;
            else if (count_ < kDipSamples)
                ++count_;
            dipGain_[i] = static_cast<float>(count_) * (1.0f / kDipSamples);
        }
        if (phase_ == Dip::Up && count_ == kDipSamples)
            phase_ = Dip::None; // this block's curve still applies to dipPaths_
    }
    else
        clearDipPaths();
    crossfadeCurves(); // the primed crossfade's ramps of this block (or its end)
    if (pingPending_)
    {
        const bool settled = phase_ == Dip::None && ! dipBlock_ && xf_ == Xfade::None && ! xfBlock_;
        if (! looping() && ! (target_.active && target_.loop))
        {
            pingPending_ = false;
            pingPendingBlocks_ = 0;
            loop_.failPing();
        }
        else if (settled && looping())
        {
            pingPending_ = false;
            pingPendingBlocks_ = 0;
            loop_.startPing();
        }
        else if (++pingPendingBlocks_ >= kMaxPingPendingBlocks)
        {
            pingPending_ = false;
            pingPendingBlocks_ = 0;
            loop_.failPing();
        }
    }
}

std::uint32_t AnalogFilterSlot::keepAliveMask() const noexcept
{
    return keepAliveMask(0);
}

std::uint16_t AnalogFilterSlot::keepAliveMask(int rack) const noexcept
{
    if (rack < 0 || rack >= base::kRacks)
        return 0;
    std::uint16_t mask = 0;
    if ((looping() || xfBlock_ || xf_ != Xfade::None) &&
        cur_.kind == model::AfsTargetKind::Track && cur_.rack == rack && cur_.track >= 0)
    {
        mask = static_cast<std::uint16_t>(mask | (1u << cur_.track)); // a silent source: the return still sounds
    }
    if (dipActive())
        mask = static_cast<std::uint16_t>(mask | dipTrackPaths_[static_cast<std::size_t>(rack)]);
    return mask;
}

std::uint16_t AnalogFilterSlot::keepAliveRacksMask() const noexcept
{
    std::uint16_t mask = 0;
    if ((looping() || xfBlock_ || xf_ != Xfade::None) &&
        (cur_.kind == model::AfsTargetKind::Rack || cur_.kind == model::AfsTargetKind::Track) &&
        cur_.rack >= 0 && cur_.rack < base::kRacks)
    {
        mask = static_cast<std::uint16_t>(mask | (1u << cur_.rack));
    }
    if (dipActive())
    {
        mask = static_cast<std::uint16_t>(mask | dipRackPaths_);
        for (int r = 0; r < base::kRacks; ++r)
            if (dipTrackPaths_[static_cast<std::size_t>(r)] != 0)
                mask = static_cast<std::uint16_t>(mask | (1u << r));
    }
    return mask;
}

bool AnalogFilterSlot::keepAliveMaster() const noexcept
{
    if (loop_.pinging() || pingPending_)
        return true;
    if ((looping() || xfBlock_ || xf_ != Xfade::None) && cur_.kind == model::AfsTargetKind::Master)
        return true;
    if (dipActive() && (dipMasterPath_ || target_.kind == model::AfsTargetKind::Master))
        return true;
    return false;
}

void AnalogFilterSlot::wrapHooks(mix::Hooks& h, int rack) noexcept
{
    if (rack < 0 || rack >= base::kRacks)
        return;
    std::uint16_t need = dipBlock_ ? dipTrackPaths_[static_cast<std::size_t>(rack)] : 0u;
    if (cur_.kind == model::AfsTargetKind::Track && cur_.rack == rack && cur_.track >= 0)
        need = static_cast<std::uint16_t>(need | (1u << cur_.track));
    for (int t = 0; t < kTracks; ++t)
        if ((need >> t) & 1u)
        {
            auto& hook = hooks_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(t)];
            hook.inner = h.insert[static_cast<std::size_t>(t)];
            h.insert[static_cast<std::size_t>(t)] = &hook;
        }
}

void AnalogFilterSlot::TrackHook::process(float* l, float* r) noexcept
{
    slot->processAt(Route::TrackPreFx, rack, track, l, r);
    if (inner != nullptr)
        inner->process(l, r);
    slot->processAt(Route::TrackPostFx, rack, track, l, r);
}

void AnalogFilterSlot::processAt(Route route, int rack, int track, float* l, float* r) noexcept
{
    bool point = false;
    if (route == cur_.route)
    {
        if (route == Route::Master)
            point = true;
        else if (route == Route::RackPreFx || route == Route::RackPostFx)
            point = (rack == cur_.rack);
        else
            point = (rack == cur_.rack && track == cur_.track);
    }
    if (point)
    {
        visited_ = true;
        if (xfBlock_)
            crossfade(route, l, r);
        else if (cur_.active)
            run(l, r);
    }
    if (route == Route::Master)
    {
        if (xfBlock_)
        {
            if (cur_.route != Route::Master)
            {
                // A track or rack point crossfades: master's drive gain goes from DRIVE (wet 0) to unity (wet 1).
                driveBlend(l, r);
                if (! overRan_)
                    meterOver(l, r); // the non-master point did not run this block: OVER watches the master
            }
            // A MASTER crossfade drove and metered at the point above.
        }
        else if (! cur_.active)
        {
            // ACTIVE off: the DRIVE pot still drives the main output, as on the reference (F107). Unity at DRIVE 0.
            drive(l, r);
            meterOver(l, r); // the drive output feeds the DAC here too: OVER watches it whatever ACTIVE says
        }
    }
    if (dipBlock_)
    {
        const bool master = route == Route::Master && dipMasterPath_;
        const bool rackPath =
            route == Route::RackPostFx && rack >= 0 && rack < base::kRacks && ((dipRackPaths_ >> rack) & 1u) != 0;
        const bool trackPath = route == Route::TrackPostFx && rack >= 0 && rack < base::kRacks && track >= 0 &&
                               track < kTracks &&
                               ((dipTrackPaths_[static_cast<std::size_t>(rack)] >> track) & 1u) != 0;
        if (master || rackPath || trackPath)
            applyDip(l, r);
    }
}

void AnalogFilterSlot::run(float* l, float* r) noexcept
{
    drive(l, r);
    meterOver(l, r);
    if (cur_.loop)
    {
        loop_.process(l, r);
        sent_ = true;
    }
}

void AnalogFilterSlot::crossfade(Route route, float* l, float* r) noexcept
{
    // The loop is live (crossfades() asked for both ports at the same point): the send and the return run all along.
    if (route == Route::Master)
    {
        drive(l, r); // the one drive of the block on the master path
        meterOver(l, r);
        std::memcpy(dry_.l, l, kBlockBytes); // dry = the driven master (ACTIVE off's output)
        std::memcpy(dry_.r, r, kBlockBytes);
    }
    else
    {
        std::memcpy(dry_.l, l, kBlockBytes); // dry = the undriven track (ACTIVE off's track output)
        std::memcpy(dry_.r, r, kBlockBytes);
        if (driveCur_ != 1.0f) // the send carries the track driven at the block's gain (the master runs the ramp)
        {
            dsp::vec::mul(l, driveCur_, kBlockFrames);
            dsp::vec::mul(r, driveCur_, kBlockFrames);
        }
        meterOver(l, r); // the filter input
    }
    loop_.process(l, r); // send ← driven signal, l / r ← the return (inverted when invertReturn)
    if (! sendFull_)
        loop_.scaleSend(sendGain_);
    sent_ = true;
    if (wetZero_)
    {
        std::memcpy(l, dry_.l, kBlockBytes);
        std::memcpy(r, dry_.r, kBlockBytes);
    }
    else if (! wetFull_)
    {
        for (int i = 0; i < kBlockFrames; ++i)
        {
            const float a = mixGain_[i];
            l[i] = dry_.l[i] * (1.0f - a) + l[i] * a;
            r[i] = dry_.r[i] * (1.0f - a) + r[i] * a;
        }
    }
}

void AnalogFilterSlot::driveBlend(float* l, float* r) noexcept
{
    driveRan_ = true;
    for (int i = 0; i < kBlockFrames; ++i)
    {
        if (driveLeft_ > 0)
        {
            driveCur_ += driveStep_;
            if (--driveLeft_ == 0)
                driveCur_ = driveTarget_;
        }
        driveGain_[i] = driveCur_ + (1.0f - driveCur_) * mixGain_[i];
    }
    dsp::vec::mulv(l, driveGain_, kBlockFrames);
    dsp::vec::mulv(r, driveGain_, kBlockFrames);
}

void AnalogFilterSlot::meterOver(const float* l, const float* r) noexcept
{
    // OVER (AFS-011): peak of the drive output (the filter input), held 0.5 s.
    overRan_ = true;
    const float peak = std::max(dsp::peakAbs(l, kBlockFrames), dsp::peakAbs(r, kBlockFrames));
    if (peak == 0.0f && overPeak_ == 0.0f && overHold_ <= 0)
        return;
    if (peak >= overPeak_ || overHold_ <= 0)
    {
        overPeak_ = peak;
        overHold_ = overHoldSamples_;
    }
    else
        overHold_ -= kBlockFrames;
}

void AnalogFilterSlot::drive(float* l, float* r) noexcept
{
    driveRan_ = true;
    if (driveLeft_ > 0)
    {
        for (int i = 0; i < kBlockFrames; ++i)
        {
            if (driveLeft_ > 0)
            {
                driveCur_ += driveStep_;
                if (--driveLeft_ == 0)
                    driveCur_ = driveTarget_;
            }
            driveGain_[i] = driveCur_;
        }
        dsp::vec::mulv(l, driveGain_, kBlockFrames);
        dsp::vec::mulv(r, driveGain_, kBlockFrames);
    }
    else if (driveCur_ != 1.0f)
    {
        dsp::vec::mul(l, driveCur_, kBlockFrames);
        dsp::vec::mul(r, driveCur_, kBlockFrames);
    }
}

void AnalogFilterSlot::applyDip(float* l, float* r) const noexcept
{
    dsp::vec::mulv(l, dipGain_, kBlockFrames);
    dsp::vec::mulv(r, dipGain_, kBlockFrames);
}

void AnalogFilterSlot::routeOutputs(BlockBuffers& b) const noexcept
{
    constexpr int fsPort = static_cast<int>(OutPort::FilterSend);
    if (sent_)
    {
        b.port[2 * fsPort] = loop_.sendL();
        b.port[2 * fsPort + 1] = loop_.sendR();
    }
}

void AnalogFilterSlot::endBlock() noexcept
{
    if (! visited_ || ! cur_.active)
    {
        // The point was not processed (a silent or muted track, ACTIVE off): the drive ramp (unless the master ran it)
        // and the OVER hold keep time.
        if (driveLeft_ > 0 && ! driveRan_)
        {
            const int n = std::min(driveLeft_, kBlockFrames);
            driveCur_ += driveStep_ * static_cast<float>(n);
            driveLeft_ -= n;
            if (driveLeft_ == 0)
                driveCur_ = driveTarget_;
        }
        if (! overRan_ && (overHold_ > 0 || overPeak_ != 0.0f))
        {
            overHold_ -= kBlockFrames;
            if (overHold_ <= 0)
            {
                overHold_ = 0;
                overPeak_ = 0.0f;
            }
        }
    }
    loop_.advance(); // once per block: a measurement keeps time / captures / analyses (no-op otherwise)
    if (overLevel_.load(std::memory_order_relaxed) != overPeak_)
        overLevel_.store(overPeak_, std::memory_order_relaxed);
    visited_ = sent_ = driveRan_ = overRan_ = false;
}
} // namespace engine::afs
