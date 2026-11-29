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
    if (retL_ != nullptr)
    {
        if (invertReturn_)
        {
            for (int i = 0; i < kBlockFrames; ++i)
            {
                l[i] = -retL_[i];
                r[i] = -retR_[i];
            }
        }
        else
        {
            std::memcpy(l, retL_, kBlockBytes);
            std::memcpy(r, retR_, kBlockBytes);
        }
    }
    else
    {
        std::memset(l, 0, kBlockBytes);
        std::memset(r, 0, kBlockBytes);
    }
    advance();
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
            if (retL_ != nullptr)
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
    for (int lag = fromLag; lag < toLag && lag + clickLen <= n; ++lag)
    {
        float acc = 0.0f;
        for (int j = 0; j < clickLen; ++j)
            acc += captured[lag + j] * clk[j];
        const float a = std::fabs(acc);
        if (a > bestValue)
        {
            bestValue = a;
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
    for (int t = 0; t < kTracks; ++t)
    {
        hooks_[static_cast<std::size_t>(t)].slot = this;
        hooks_[static_cast<std::size_t>(t)].track = t;
    }
    std::fill(std::begin(dipGain_), std::end(dipGain_), 1.0f);
}

void AnalogFilterSlot::prepare(double sampleRate) noexcept
{
    const double fs = sampleRate > 0.0 ? sampleRate : 44100.0;
    loop_.prepare();
    overHoldSamples_ = static_cast<int>(0.5 * fs + 0.5);
    cur_ = target_ = wanted(); // no dip across a prepare
    phase_ = Dip::None;
    count_ = kDipSamples;
    dipPaths_ = 0;
    dipBlock_ = false;
    std::fill(std::begin(dipGain_), std::end(dipGain_), 1.0f);
    driveCur_ = driveTarget_ = driveGain(drive_);
    driveLeft_ = 0;
    overPeak_ = 0.0f;
    overHold_ = 0;
    overLevel_.store(0.0f, std::memory_order_relaxed);
    sent_ = visited_ = driveRan_ = overRan_ = false;
}

void AnalogFilterSlot::setConfig(const AfsConfig& c) noexcept
{
    config_ = c;
    config_.track = static_cast<std::int8_t>(c.track < 0 ? -1 : std::min<int>(c.track, kTracks - 1));
    request();
}

void AnalogFilterSlot::setDrive(int index1023) noexcept
{
    drive_ = std::clamp(index1023, 0, 1023);
    driveTarget_ = driveGain(drive_);
    driveStep_ = (driveTarget_ - driveCur_) / 100.0f; // F107: the 100-sample linear ramp
    driveLeft_ = 100;
}

void AnalogFilterSlot::ping() noexcept
{
    if (looping() && phase_ == Dip::None)
        loop_.startPing();
    else
        loop_.failPing();
}

AnalogFilterSlot::Point AnalogFilterSlot::wanted() const noexcept
{
    Point p;
    if (config_.track < 0)
        p.route = Route::Master;
    else
    {
        p.route = config_.postFx ? Route::TrackPostFx : Route::TrackPreFx;
        p.track = config_.track;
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
    switch (phase_)
    {
    case Dip::None:
        if (w == cur_)
            return;
        if (! w.active && ! cur_.active)
        {
            cur_ = w; // nothing sounds through the slot before or after (the master drive stays where it is)
            return;
        }
        phase_ = Dip::Down;
        dipPaths_ = pathBit(cur_) | pathBit(w);
        break;
    case Dip::Down: dipPaths_ |= pathBit(w); break;
    case Dip::Up:
        phase_ = Dip::Down; // from the gain reached so far
        dipPaths_ |= pathBit(cur_) | pathBit(w);
        break;
    }
}

void AnalogFilterSlot::switchPoint() noexcept
{
    const bool toLoop = target_.active && target_.loop;
    const bool sameLoop = cur_.active && cur_.loop && cur_.samePoint(target_);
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
        dipPaths_ = 0;
}

std::uint32_t AnalogFilterSlot::keepAliveMask() const noexcept
{
    if (cur_.route == Route::Master || ! looping() || cur_.track < 0)
        return 0;
    return 1u << cur_.track; // a silent source: the return still sounds
}

void AnalogFilterSlot::wrapHooks(mix::Hooks& h) noexcept
{
    std::uint32_t need = dipBlock_ ? (dipPaths_ & 0xFFFFu) : 0u;
    if (cur_.route != Route::Master && cur_.track >= 0)
        need |= 1u << cur_.track;
    for (int t = 0; t < kTracks; ++t)
        if ((need >> t) & 1u)
        {
            auto& hook = hooks_[static_cast<std::size_t>(t)];
            hook.inner = h.insert[static_cast<std::size_t>(t)];
            h.insert[static_cast<std::size_t>(t)] = &hook;
        }
}

void AnalogFilterSlot::TrackHook::process(float* l, float* r) noexcept
{
    slot->processAt(Route::TrackPreFx, track, l, r);
    if (inner != nullptr)
        inner->process(l, r);
    slot->processAt(Route::TrackPostFx, track, l, r);
}

void AnalogFilterSlot::processAt(Route route, int track, float* l, float* r) noexcept
{
    const bool point = route == cur_.route && (route == Route::Master || track == cur_.track);
    if (point)
    {
        visited_ = true;
        if (cur_.active)
            run(l, r);
    }
    // ACTIVE off: the DRIVE pot still drives the main output, as on the reference (F107). Unity at DRIVE 0.
    if (route == Route::Master && ! cur_.active)
    {
        drive(l, r);
        meterOver(l, r); // the drive output feeds the DAC here too: OVER watches it whatever ACTIVE says
    }
    if (dipBlock_)
    {
        const bool master = route == Route::Master && ((dipPaths_ >> kMasterPath) & 1u) != 0;
        const bool trackPath =
            route == Route::TrackPostFx && track >= 0 && ((dipPaths_ >> (track & (kTracks - 1))) & 1u) != 0;
        if (master || trackPath)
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

void AnalogFilterSlot::meterOver(const float* l, const float* r) noexcept
{
    // OVER (AFS-011): peak of the drive output (the filter input), held 0.5 s.
    overRan_ = true;
    const float peak = std::max(dsp::peakAbs(l, kBlockFrames), dsp::peakAbs(r, kBlockFrames));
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
        if (! overRan_)
        {
            overHold_ -= kBlockFrames;
            if (overHold_ <= 0)
                overPeak_ = 0.0f;
        }
    }
    loop_.advance(); // once per block: a measurement keeps time / captures / analyses (no-op otherwise)
    overLevel_.store(overPeak_, std::memory_order_relaxed);
    visited_ = sent_ = driveRan_ = overRan_ = false;
}
} // namespace engine::afs
