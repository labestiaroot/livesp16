#include "audio/bridge/SecondaryBridge.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace audio::bridge
{
namespace
{
constexpr double kJitterSeconds = 0.003;
// Undelivered beyond the learned maximum (plus a master period) by this much: the device has likely stopped.
constexpr double kLateSeconds = 0.001;
constexpr std::int64_t kBurstGapNs = 1000000; // periods handled closer together than this are one burst

// The largest m ≤ n whose conversion fits in `avail` frames.
int fitting(const dsp::Asrc& a, int n, int avail, double step) noexcept
{
    int m = static_cast<int>(static_cast<double>(avail - a.table()->lookahead()) / step);
    m = std::clamp(m, 0, n);
    while (m > 0 && a.framesNeeded(m, step) > avail)
        --m;
    while (m < n && a.framesNeeded(m + 1, step) <= avail) // the estimate ignores the phase: it can be short
        ++m;
    return m;
}

// Gains for a dry ring: 1 (the current gain) until the fade, a fade to 0 over the last ≤ fade frames of `made`, then 0.
void dryGains(Envelope& env, float* g, int made, int n, int fade) noexcept
{
    const int len = std::min(fade, made);
    env.render(g, made - len);
    env.rampTo(0.0f, len);
    env.render(g + (made - len), len);
    env.set(0.0f);
    std::fill(g + made, g + n, 0.0f);
}
} // namespace

SecondaryBridge::SecondaryBridge() = default;
SecondaryBridge::~SecondaryBridge() = default;

void SecondaryBridge::prepare(const BridgeConfig& config)
{
    config_ = config;
    if (! std::isfinite(config_.masterRate) || config_.masterRate <= 0.0)
        config_.masterRate = 44100.0;
    if (! std::isfinite(config_.deviceRate) || config_.deviceRate <= 0.0)
        config_.deviceRate = 44100.0;
    config_.masterPeriod = std::clamp(config_.masterPeriod, 1, kMaxPeriod);
    config_.devicePeriod = std::clamp(config_.devicePeriod, 1, kMaxPeriod);
    config_.deviceInputs = std::clamp(config_.deviceInputs, 0, kMaxDeviceChannels);
    config_.deviceOutputs = std::clamp(config_.deviceOutputs, 0, kMaxDeviceChannels);
    nominal_ = config_.deviceRate / config_.masterRate;
    hasCapture_ = config_.deviceInputs > 0;
    hasPlayback_ = config_.deviceOutputs > 0;

    tableIn_.build(config_.quality, dsp::AsrcTable::cutoffFor(nominal_));
    tableOut_.build(config_.quality, dsp::AsrcTable::cutoffFor(1.0 / nominal_));
    const int scale = std::max(1, static_cast<int>(std::ceil(nominal_)));
    capRing_.allocate(config_.deviceInputs, config_.ringFrames * scale);
    playRing_.allocate(config_.deviceOutputs, config_.ringFrames);
    capRoutes_ = std::min(kMaxDeviceChannels, 2 * std::max(1, config_.deviceInputs));
    capBuf_.assign(static_cast<std::size_t>(capRoutes_) * kMaxPeriod, 0.0f);
    gains_.assign(kMaxPeriod, 0.0f);
    routeGains_.assign(kMaxPeriod, 1.0f);
    stopGains_.assign(kMaxPeriod, 1.0f);
    devGains_.assign(kMaxPeriod, 0.0f);

    // A target P + B + J (+ the converter's history and one device period of slack) must fit the capture ring.
    stallFrames_ = kStallSeconds * config_.deviceRate;
    devStallFrames_ = static_cast<int>(stallFrames_);
    burstCap_ = std::max(DriftTuning {}.minBurst,
                         capRing_.capacity() - std::lround(config_.masterPeriod * nominal_) -
                             kJitterSeconds * config_.deviceRate - tableIn_.history() - config_.devicePeriod);
    relearns_ = 0;
    learnStalled_ = false;
    const double seed = config_.seeded ? config_.seedPpm : 0.0;
    if (hasCapture_)
        control_.reset(static_cast<int>(std::lround(config_.masterPeriod * nominal_)), config_.deviceRate,
                       config_.seeded, seed);
    else // an output-only device: the playback ring steers (its burst is the device period)
    {
        control_.reset(config_.masterPeriod, config_.masterRate, config_.seeded, seed);
        control_.observeBurst(config_.devicePeriod / nominal_);
    }
    playTarget_ = hasCapture_ ? config_.masterPeriod + std::max<double>(config_.devicePeriod, control_.burst()) / nominal_ +
                                    kJitterSeconds * config_.masterRate
                              : control_.target();
    playTargetPub_.store(static_cast<int>(std::ceil(playTarget_)), std::memory_order_relaxed);
    trim_.reset(playTarget_, config_.masterPeriod);
    capFillEst_.reset();
    playFillEst_.reset();
    playClock_.reset();
    devFrames_ = 0;
    masterClock_.reset();
    masterFrames_ = 0;
    pendingMax_ = 0.0;
    capAbsent_ = false;
    drift_ = seed * 1e-6;
    driftPrimed_ = false;
    ratio_ = nominal_ * (1.0 + seed * 1e-6);
    ratioBits_.store(ratio_);
    asrcIn_.prepare(tableIn_, ratio_);
    asrcOut_.prepare(tableOut_, 1.0 / ratio_);

    capBase_ = playBase_ = 0;
    playBasePub_.store(0, std::memory_order_relaxed);
    playArmed_.store(false, std::memory_order_relaxed);
    devBurstPub_.store(0, std::memory_order_relaxed);
    devLastWakeNs_ = 0;
    devRun_ = devBurst_ = 0;
    playPrimed_ = false;
    capEnv_.set(0.0f);
    playEnv_.set(0.0f);
    routeEnv_.set(1.0f);
    stopEnv_.set(1.0f);
    lost_.store(false, std::memory_order_relaxed);
    stopRequested_.store(false, std::memory_order_relaxed);
    overflowed_.store(false, std::memory_order_relaxed);
    playDrops_.store(0, std::memory_order_relaxed);
    overflows_.store(0, std::memory_order_relaxed);
    devicePeriods_.store(0, std::memory_order_relaxed);
    heardSignal_.store(false, std::memory_order_relaxed);
    drops_ = periods_ = 0;
    capFill_ = 0;
    capPrimedOnce_ = false;
    heldMask_ = 0;
    holdFrames_ = 0;
    state_.store(hasCapture_ ? BridgeState::Priming : BridgeState::Running, std::memory_order_release);
    publish();
}

void SecondaryBridge::setRoute(const BridgeRoute& route)
{
    routes_.offer(std::make_unique<BridgeRoute>(route)); // rt-ok: message thread
}

BridgeStats SecondaryBridge::stats() const noexcept
{
    BridgeStats s = stats_.load();
    s.state = state();
    s.playDrops = playDrops_.load(std::memory_order_relaxed);
    s.overflows = overflows_.load(std::memory_order_relaxed);
    s.playFill = playFillPub_.load(std::memory_order_relaxed);
    s.devicePeriods = devicePeriods_.load(std::memory_order_relaxed);
    s.heardSignal = heardSignal_.load(std::memory_order_relaxed);
    return s;
}

// ---------------------------------------------------------------------------------------------- device thread

void SecondaryBridge::process(const hal::AudioIO& io) noexcept
{
    devicePeriods_.fetch_add(1, std::memory_order_relaxed);
    // Until the first non-zero sample: a device that streams but is not ready delivers digital zeros (seen with
    // interfaces opened while they were still starting up); the device manager reopens it.
    if (! heardSignal_.load(std::memory_order_relaxed))
        for (const float* ch : io.inputs)
            if (ch != nullptr && std::any_of(ch, ch + io.frames, [](float v) { return v != 0.0f; }))
            {
                heardSignal_.store(true, std::memory_order_relaxed);
                break;
            }
    deviceCapture(io);
    devicePlayback(io);
}

void SecondaryBridge::deviceCapture(const hal::AudioIO& io) noexcept
{
    const int channels = std::min(static_cast<int>(io.inputs.size()), capRing_.channels());
    if (channels <= 0 || io.frames <= 0)
        return;
    if (capRing_.writable() < io.frames) // the master fell behind (or stopped): it re-primes
    {
        capRing_.skip(io.frames, io.wakeNs);
        overflowed_.store(true, std::memory_order_release);
        overflows_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    for (int c = 0; c < channels; ++c)
    {
        const float* src = io.inputs[static_cast<std::size_t>(c)];
        if (src != nullptr)
            capRing_.write(c, src, io.frames);
        else
            capRing_.writeRamp(c, nullptr, io.frames, 0.0f, 0.0f);
    }
    capRing_.commit(io.frames, io.wakeNs);
}

void SecondaryBridge::devicePlayback(const hal::AudioIO& io) noexcept
{
    const int n = std::min(io.frames, kMaxPeriod);
    const int outs = static_cast<int>(io.outputs.size());
    for (int c = 0; c < outs; ++c)
        if (io.outputs[static_cast<std::size_t>(c)] != nullptr)
            std::fill_n(io.outputs[static_cast<std::size_t>(c)], io.frames, 0.0f);
    const int channels = std::min(outs, playRing_.channels());
    if (channels <= 0 || n <= 0)
        return;
    std::int64_t stamp = 0;
    std::uint64_t skipped = 0;
    const std::uint64_t w = playRing_.snapshot(stamp, &skipped);
    int avail = static_cast<int>(w - playBase_);
    // Periods handled less than 1 ms apart are one burst: playback must hold a burst's worth beyond the master period.
    // A run counts once it has ended, and not at all when it is longer than a stall (a thread catching up after a
    // stall is not a burst; the ring runs dry and re-primes instead).
    if (devLastWakeNs_ != 0 && io.wakeNs - devLastWakeNs_ < kBurstGapNs)
        devRun_ += n;
    else
    {
        if (devRun_ > devBurst_ && devRun_ <= devStallFrames_)
        {
            devBurst_ = devRun_;
            devBurstPub_.store(devBurst_, std::memory_order_relaxed);
        }
        devRun_ = n;
    }
    devLastWakeNs_ = io.wakeNs;
    // The fill estimate's deviation from the raw fill depends only on where the writer is at the reader's time, not
    // on the reader's base: it runs from the first commit on, so it has settled by the time playback starts (a fresh
    // envelope jumps by up to a burst while it finds its edge).
    const std::int64_t devNow = playClock_.update(devFrames_, io.wakeNs, config_.deviceRate);
    devFrames_ += static_cast<std::uint64_t>(n);
    double estDev = 0.0;
    if (w > 0)
    {
        const double raw = avail - asrcOut_.frac();
        estDev = playFillEst_.update(raw, w, stamp, devNow, config_.masterRate, skipped) - raw;
    }
    // The target follows the burst the master learned.
    const int target = playTargetPub_.load(std::memory_order_relaxed);
    trim_.setTarget(target);
    if (! playPrimed_)
    {
        if (avail < target + asrcOut_.history())
            return;
        if (! playArmed_.load(std::memory_order_acquire))
        {
            // Still learning the burst: keep the ring at its target, play silence.
            playRing_.release(w - static_cast<std::uint64_t>(target) - static_cast<std::uint64_t>(asrcOut_.history()));
            return;
        }
        const int start = static_cast<int>(std::lround(target - estDev)); // the estimated fill on the target
        if (start < asrcOut_.history())
        {
            // As on the capture side: more undelivered than the target, discard so that the master can write.
            playBase_ = w;
            playRing_.release(w - std::min<std::uint64_t>(w, static_cast<std::uint64_t>(asrcOut_.history())));
            return;
        }
        if (avail < start + asrcOut_.history())
            return;
        playBase_ = w - static_cast<std::uint64_t>(start);
        avail = start;
        asrcOut_.reset(1.0 / ratioBits_.load());
        trim_.reset(target, config_.masterPeriod);
        playEnv_.set(0.0f);
        playEnv_.rampTo(1.0f, kFadeIn);
        playPrimed_ = true;
    }
    const double trim =
        hasCapture_ ? trim_.update(avail - asrcOut_.frac() + estDev) : 0.0;
    const double step = (1.0 + trim) / ratioBits_.load();
    const std::uint64_t mask = playMask_.load(std::memory_order_acquire);
    const float* in[kMaxDeviceChannels];
    float* out[kMaxDeviceChannels];
    for (int c = 0; c < channels; ++c)
    {
        const bool on = (mask >> c & 1u) != 0;
        in[c] = on ? playRing_.at(c, playBase_) : nullptr;
        out[c] = on ? io.outputs[static_cast<std::size_t>(c)] : nullptr;
    }
    // As on the capture side: dry once this period and a 64-sample fade no longer fit, so the fade is made of signal.
    const int reach = fitting(asrcOut_, n + kFadeOutDrop, avail, step);
    const bool dry = reach < n;
    const int made = dry ? std::min(n, reach) : n;
    playBase_ += static_cast<std::uint64_t>(asrcOut_.process(in, out, channels, made, step));
    playRing_.release(playBase_ - static_cast<std::uint64_t>(asrcOut_.history()));
    playBasePub_.store(playBase_, std::memory_order_release);
    playFillPub_.store(avail, std::memory_order_relaxed);
    float* g = devGains_.data();
    if (dry)
    {
        dryGains(playEnv_, g, made, n, kFadeOutDrop);
        playDrops_.fetch_add(1, std::memory_order_relaxed);
        playPrimed_ = false;
    }
    else
        playEnv_.render(g, n);
    for (int c = 0; c < channels; ++c)
        if (out[c] != nullptr)
            for (int i = 0; i < n; ++i)
                out[c][i] *= g[i];
}

// ---------------------------------------------------------------------------------------------- master thread

void SecondaryBridge::startPriming() noexcept
{
    control_.rearm();
    state_.store(BridgeState::Priming, std::memory_order_release);
}

void SecondaryBridge::beginPeriod(int frames, std::uint64_t periodIndex, std::int64_t nowNs) noexcept
{
    ++periods_;
    frames = std::clamp(frames, 0, kMaxPeriod);
    // The master's own clock (its frame count), not its wake time: a late wake would show as a jump of the
    // extrapolated fill by the lateness (2 ms = 88 frames), noise the loop would turn into ratio ripple.
    masterNowNs_ = masterClock_.update(masterFrames_, nowNs, config_.masterRate);
    masterFrames_ += static_cast<std::uint64_t>(frames);
    // A new routing: fade the current one out (≤ 64), then the new one in (finishRouteSwap).
    const BridgeRoute* r = routes_.update(periodIndex);
    if (r != active_ && r != next_)
    {
        if (active_ == nullptr)
        {
            active_ = r;
            routeEnv_.set(0.0f);
            routeEnv_.rampTo(1.0f, kFadeIn);
        }
        else
        {
            next_ = r;
            routeEnv_.rampTo(0.0f, std::min(kFadeOutDrop, frames));
        }
    }
    routeEnv_.render(routeGains_.data(), frames);

    BridgeState st = state();
    if (lost_.load(std::memory_order_acquire) && st != BridgeState::Lost)
    {
        capEnv_.rampTo(0.0f, kFadeOutLost);
        st = BridgeState::Lost;
        state_.store(st, std::memory_order_release);
    }
    else if (stopRequested_.load(std::memory_order_acquire) &&
             (st == BridgeState::Priming || st == BridgeState::Running))
    {
        capEnv_.rampTo(0.0f, kFadeOutLost);
        stopEnv_.rampTo(0.0f, kFadeOutLost);
        st = BridgeState::Stopping;
        state_.store(st, std::memory_order_release);
    }
    stopEnv_.render(stopGains_.data(), frames);
    if (hasCapture_)
        pullCapture(frames);
    else if (st == BridgeState::Running)
        controlFromPlayback();
    if (st == BridgeState::Stopping && ! capEnv_.ramping() && ! stopEnv_.ramping())
        state_.store(BridgeState::Quiet, std::memory_order_release);
    publish();
}

void SecondaryBridge::trackDrift(double u) noexcept
{
    // DRIFT: the correction averaged over ~2 s. While the loop settles its integrator alone can sit tens of ppm off
    // with the proportional term carrying the rest; the average is what the clocks really differ by.
    const double a = std::min(1.0, config_.masterPeriod / (2.0 * config_.masterRate));
    drift_ = driftPrimed_ ? drift_ + a * (u - drift_) : u;
    driftPrimed_ = true;
}

void SecondaryBridge::updatePlayTarget() noexcept
{
    if (! hasPlayback_)
        return;
    if (hasCapture_)
    {
        // The device thread plays in the bursts it captures in (and those it measured itself).
        const double burst =
            std::max({static_cast<double>(config_.devicePeriod), control_.burst(),
                      std::min(stallFrames_, static_cast<double>(devBurstPub_.load(std::memory_order_relaxed)))});
        playTarget_ = config_.masterPeriod + burst / nominal_ + kJitterSeconds * config_.masterRate;
    }
    else
        playTarget_ = control_.target();
    playTargetPub_.store(static_cast<int>(std::ceil(playTarget_)), std::memory_order_relaxed);
    if (control_.learned())
        playArmed_.store(true, std::memory_order_release);
}

void SecondaryBridge::controlFromPlayback() noexcept
{
    // More fill than target = the device consumes too slowly = the ratio is too high: mirror the error.
    control_.observeBurst(devBurstPub_.load(std::memory_order_relaxed) / nominal_);
    updatePlayTarget();
    if (playBasePub_.load(std::memory_order_relaxed) == 0) // the device side has not started yet
        return;
    // The raw fill: the device takes whole periods (several at once in a burst), a sawtooth the loop's prefilter
    // smooths. Open: extrapolating the device's base on its own clock, as the capture side does for the writer.
    const auto fill = static_cast<double>(playRing_.written() - playBasePub_.load(std::memory_order_acquire));
    const double u = control_.update(2.0 * control_.target() - fill);
    ratio_ = nominal_ * (1.0 + u);
    trackDrift(u);
    ratioBits_.store(ratio_);
}

void SecondaryBridge::pullCapture(int n) noexcept
{
    const int routes = active_ != nullptr ? std::min(active_->inputCount, capRoutes_) : 0;
    for (int k = 0; k < routes; ++k)
        std::fill_n(capBuf_.data() + static_cast<std::size_t>(k) * kMaxPeriod, n, 0.0f);
    // We fell behind (the device skipped periods for want of room). What the ring holds is intact (the writer skips,
    // it never overwrites): this period still plays from it and fades out, then the ring re-primes to target.
    const bool overflowed = overflowed_.exchange(false, std::memory_order_acq_rel);
    std::int64_t stamp = 0;
    std::uint64_t skipped = 0;
    const std::uint64_t w = capRing_.snapshot(stamp, &skipped);
    int avail = static_cast<int>(w - capBase_);
    capFill_ = avail;
    // As on the playback side: the estimator runs from the first commit on, through priming. estDev = the frames the
    // device has produced but not yet delivered.
    double estDev = 0.0;
    if (w > 0)
    {
        const double raw = avail - asrcIn_.frac();
        estDev = capFillEst_.update(raw, w, stamp, masterNowNs_, config_.deviceRate, skipped) - raw;
    }
    // The loop holds the extrapolated fill on target, so the raw fill dips below it by what is still undelivered: a
    // URB, plus the part of a device period the previous URB left over, plus the device thread's lateness. The burst
    // B of the target is the largest of that and of the largest delivery seen during the learning window.
    if (! control_.learned())
    {
        // A stall while learning (the device delivered nothing for longer than any burst, or caught up in one run):
        // learn again from here, as a reopened device would. After a few, the stalls count, capped below.
        const double pending = estDev + tableIn_.lookahead();
        const bool stalled = pending > stallFrames_ || capRing_.maxCommit() > stallFrames_;
        if (stalled && relearns_ < kMaxRelearns)
        {
            relearns_ += learnStalled_ ? 0 : 1;
            pendingMax_ = 0.0;
            capRing_.clearMaxCommit();
            control_.relearn();
        }
        else
            pendingMax_ = std::max(pendingMax_, pending);
        learnStalled_ = stalled;
    }
    control_.observeBurst(std::min(std::max(static_cast<double>(capRing_.maxCommit()), pendingMax_), burstCap_));
    updatePlayTarget();
    BridgeState st = state();
    if (st == BridgeState::Priming)
    {
        // The ring's fill is a sawtooth of the device's bursts: prime so that its estimated mean (not the fill of this
        // moment, anywhere on the tooth) sits on the target, or the loop starts a part of a burst off.
        const int target = static_cast<int>(std::lround(control_.target() - estDev));
        if (target < asrcIn_.history())
        {
            // More undelivered than the whole target (the device has not committed for long, e.g. after it found
            // the ring full): discard the ring so that it can deliver again; the estimate is sane after that.
            capBase_ = w;
            capRing_.release(w - std::min<std::uint64_t>(w, static_cast<std::uint64_t>(asrcIn_.history())));
            return;
        }
        if (avail < target + asrcIn_.history())
            return; // silence until the ring holds its target
        capBase_ = w - static_cast<std::uint64_t>(target);
        if (! control_.learned())
        {
            // The first attach waits out the burst learning window, dropping what the device delivers meanwhile.
            capRing_.release(capBase_ - static_cast<std::uint64_t>(asrcIn_.history()));
            return;
        }
        avail = target;
        asrcIn_.reset(ratio_);
        capEnv_.set(0.0f);
        capEnv_.rampTo(1.0f, kFadeIn);
        capPrimedOnce_ = true;
        st = BridgeState::Running;
        state_.store(st, std::memory_order_release);
    }
    // Absent from the first period after the fade-out has ended (the fade's last period still carries signal).
    capAbsent_ = st == BridgeState::Lost && ! capEnv_.ramping() && capEnv_.gain() == 0.0f;
    if (st == BridgeState::Quiet || st == BridgeState::Idle ||
        ((st == BridgeState::Lost || st == BridgeState::Stopping) && ! capEnv_.ramping() && capEnv_.gain() == 0.0f))
        return;
    if (st == BridgeState::Running)
    {
        const double u = control_.update(avail - asrcIn_.frac() + estDev);
        ratio_ = nominal_ * (1.0 + u);
        trackDrift(u);
        ratioBits_.store(ratio_);
    }
    const float* in[kMaxDeviceChannels];
    float* out[kMaxDeviceChannels];
    for (int k = 0; k < routes; ++k)
    {
        const auto& route = active_->inputs[static_cast<std::size_t>(k)];
        const bool ok = route.deviceChannel < capRing_.channels();
        in[k] = ok ? capRing_.at(route.deviceChannel, capBase_) : nullptr;
        out[k] = ok ? capBuf_.data() + static_cast<std::size_t>(k) * kMaxPeriod : nullptr;
    }
    // What the ring can still give (output frames): a fade must end where the signal ends, never cut it. Running and
    // with the device clearly later than it ever was while the burst was learned (it has likely stopped), the ring counts as
    // dry once this period and a 64-sample fade after it no longer fit, so the fade-out is still made of signal;
    // otherwise only when this period does not fit (more is on its way). Fading out (lost, stopping), the fade is
    // shortened to what is left.
    const int reach = fitting(asrcIn_, n + kFadeOutLost, avail, ratio_);
    bool dry = false;
    if (st == BridgeState::Running)
    {
        // The learned maximum was sampled at master period boundaries over one second: the true one can be up to a
        // master period more (the boundaries walk across the device's burst pattern at the clocks' offset).
        const bool late = control_.learned() &&
                          estDev > pendingMax_ + config_.masterPeriod * nominal_ + kLateSeconds * config_.deviceRate;
        dry = reach < n + (late ? kFadeOutDrop : 0) || overflowed;
    }
    else
    {
        if (capEnv_.ramping() && capEnv_.left() > reach)
            capEnv_.rampTo(0.0f, reach);
        dry = reach < n;
    }
    const int made = dry ? std::min(n, reach) : n;
    capBase_ += static_cast<std::uint64_t>(asrcIn_.process(in, out, routes, made, ratio_));
    capRing_.release(capBase_ - static_cast<std::uint64_t>(asrcIn_.history()));
    float* g = gains_.data();
    if (dry)
    {
        if (st == BridgeState::Running)
        {
            dryGains(capEnv_, g, made, n, kFadeOutDrop);
            ++drops_;
            startPriming(); // the integrator is kept
        }
        else
        {
            capEnv_.render(g, made); // reaches 0 at `made` (shortened above)
            capEnv_.set(0.0f);
            std::fill(g + made, g + n, 0.0f);
        }
    }
    else
        capEnv_.render(g, n);
    for (int i = 0; i < n; ++i)
        g[i] *= routeGains_[static_cast<std::size_t>(i)];
    for (int k = 0; k < routes; ++k)
        if (out[k] != nullptr)
            for (int i = 0; i < n; ++i)
                out[k][i] *= g[i];
}

void SecondaryBridge::collectInputs(const float** engineIn, int numIn) const noexcept
{
    if (active_ == nullptr)
        return;
    const BridgeState st = state();
    const bool absent = st == BridgeState::Lost && capAbsent_;
    const int routes = std::min(active_->inputCount, capRoutes_);
    for (int k = 0; k < routes; ++k)
    {
        const int e = active_->inputs[static_cast<std::size_t>(k)].engineInput;
        if (e >= 0 && e < numIn)
            engineIn[e] = absent ? nullptr : capBuf_.data() + static_cast<std::size_t>(k) * kMaxPeriod;
    }
}

void SecondaryBridge::endPeriod(const float* const* engineOut, int numOut, int frames) noexcept
{
    frames = std::clamp(frames, 0, kMaxPeriod);
    const BridgeState st = state();
    if (hasPlayback_ && st != BridgeState::Lost && st != BridgeState::Quiet)
    {
        if (playRing_.writable() < frames) // the device thread stalled: it re-primes when it comes back
        {
            playRing_.skip(frames, masterNowNs_);
            overflows_.fetch_add(1, std::memory_order_relaxed);
        }
        else
        {
            float* g = gains_.data();
            for (int i = 0; i < frames; ++i)
                g[i] = routeGains_[static_cast<std::size_t>(i)] * stopGains_[static_cast<std::size_t>(i)];
            for (int c = 0; c < playRing_.channels(); ++c)
            {
                const BridgeRoute::Output o =
                    active_ != nullptr ? active_->outputs[static_cast<std::size_t>(c)] : BridgeRoute::Output {};
                const float* src = o.engineOutput >= 0 && o.engineOutput < numOut ? engineOut[o.engineOutput] : nullptr;
                if (src != nullptr)
                    playRing_.writeScaled(c, src, g, o.gain, frames);
                else
                    playRing_.writeRamp(c, nullptr, frames, 0.0f, 0.0f);
            }
            playRing_.commit(frames, masterNowNs_);
        }
    }
    finishRouteSwap(frames);
    publish();
}

void SecondaryBridge::finishRouteSwap(int frames) noexcept
{
    if (next_ != nullptr && ! routeEnv_.ramping() && routeEnv_.gain() == 0.0f)
    {
        // The old route's last (faded) frames are still in the play ring: keep its channels converted until played.
        heldMask_ |= active_ != nullptr ? active_->outputMask() : 0;
        holdFrames_ = 2 * playRing_.capacity();
        active_ = next_;
        next_ = nullptr;
        routeEnv_.rampTo(1.0f, kFadeIn);
    }
    if (holdFrames_ > 0 && (holdFrames_ -= frames) <= 0)
        heldMask_ = 0;
    playMask_.store((active_ != nullptr ? active_->outputMask() : 0) | heldMask_, std::memory_order_release);
}

void SecondaryBridge::publish() noexcept
{
    BridgeStats s;
    s.state = state();
    s.locked = control_.locked();
    s.pinned = control_.pinned();
    s.ppm = drift_ * 1e6;
    s.correctionPpm = (ratio_ / nominal_ - 1.0) * 1e6;
    s.drops = drops_;
    s.captureFill = capFill_;
    s.captureTarget = hasCapture_ ? static_cast<int>(std::lround(control_.target())) : 0;
    s.burst = static_cast<int>(std::lround(control_.burst()));
    s.playTarget = static_cast<int>(std::lround(playTarget_));
    const double fir = 0.5 * tableIn_.taps();
    if (hasCapture_)
        s.inputLatencyMs = (control_.burst() + control_.target() - config_.masterPeriod * nominal_ + fir) /
                           config_.deviceRate * 1000.0;
    if (hasPlayback_)
        s.outputLatencyMs = (playTarget_ + 0.5 * tableOut_.taps()) / config_.masterRate * 1000.0;
    s.deviceRate = config_.deviceRate;
    s.masterPeriods = periods_;
    s.faded = s.state == BridgeState::Quiet ||
              (s.state == BridgeState::Lost && (! hasCapture_ || (! capEnv_.ramping() && capEnv_.gain() == 0.0f)));
    stats_.store(s);
}
} // namespace audio::bridge
