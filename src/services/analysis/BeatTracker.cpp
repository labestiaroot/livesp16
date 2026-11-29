#include "services/analysis/BeatTracker.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace services::analysis
{
namespace
{
constexpr double kHistorySeconds = 12.0; // the phase envelope kept: kCombBeats beats at 70 BPM and margins
constexpr double kMeanSeconds = 2.0;     // the running mean's time constant
// The envelope's peak trails the hit: the energies' one-poles rise over ~10 ms, and a hop's value is known at its end.
// Measured on rendered kicks and clicks (tests/unit/services/test_analysis_beat.cpp, "onset delay").
constexpr double kOnsetDelaySeconds = 0.0074;

std::int64_t floorDiv(double x) noexcept { return static_cast<std::int64_t>(std::floor(x)); }
} // namespace

BeatTracker::BeatTracker() : BeatTracker(Options {}) {}

BeatTracker::BeatTracker(Options options)
    : options_(options), envelope_(options.sampleRate),
      detector_(BpmDetector::Options {options.sampleRate, options.minBpm, options.maxBpm, 8.0})
{
    options_.sampleRate = envelope_.sampleRate();
    options_.minBpm = detector_.options().minBpm;
    options_.maxBpm = detector_.options().maxBpm;
    hop_ = envelope_.hop();
    rate_ = envelope_.rate();
    minPeriod_ = 60.0 * rate_ / options_.maxBpm;
    maxPeriod_ = 60.0 * rate_ / options_.minBpm;
    history_.assign(static_cast<std::size_t>(std::lround(kHistorySeconds * rate_)), 0.0f);
    delaySamples_ = kOnsetDelaySeconds * options_.sampleRate;
}

void BeatTracker::reset() noexcept
{
    envelope_.reset();
    detector_.reset();
    std::fill(history_.begin(), history_.end(), 0.0f);
    hops_ = 0;
    samples_ = 0;
    mean_ = 0;
    level_ = 0;
    state_ = State::Searching;
    origin_ = period_ = 0;
    nextIndex_ = 0;
    obs_ = {};
    obsCount_ = 0;
    offBits_ = 0;
    misses_ = resumeHits_ = tempoOff_ = sinceEstimate_ = 0;
    candidate_ = 0;
    grid_ = {};
    grid_.generation = generation_;
    ++seq_;
}

void BeatTracker::push(const float* left, const float* right, std::size_t frames) noexcept
{
    if (left == nullptr && right == nullptr)
        return;
    for (std::size_t i = 0; i < frames; ++i)
    {
        const float l = left != nullptr ? left[i] : 0.0f, r = right != nullptr ? right[i] : 0.0f;
        sample(left != nullptr && right != nullptr ? 0.5f * (l + r) : l + r);
    }
    samples_ += frames;
}

void BeatTracker::sample(float x) noexcept
{
    if (envelope_.sample(x))
        hop();
}

void BeatTracker::hop() noexcept
{
    const double low = envelope_.lowRise(), high = envelope_.highRise();
    const double p = low + kHighWeight * high;
    history_[static_cast<std::size_t>(hops_ % static_cast<std::int64_t>(history_.size()))] = static_cast<float>(p);
    detector_.pushOnset(static_cast<float>(low + high));
    mean_ += (p - mean_) / (kMeanSeconds * rate_);
    ++hops_;
    if (++sinceEstimate_ >= kEstimateHops)
    {
        sinceEstimate_ = 0;
        estimateTempo();
    }
    if (state_ != State::Searching)
        observeDue();
}

// ---- the envelope ----

float BeatTracker::env(std::int64_t i) const noexcept
{
    const auto size = static_cast<std::int64_t>(history_.size());
    if (i < 0 || i >= hops_ || i <= hops_ - size)
        return 0.0f;
    return history_[static_cast<std::size_t>(i % size)];
}

float BeatTracker::smooth(std::int64_t i) const noexcept { return 0.25f * (env(i - 1) + 2.0f * env(i) + env(i + 1)); }

double BeatTracker::smoothAt(double x) const noexcept
{
    const auto i = floorDiv(x);
    const double f = x - static_cast<double>(i);
    return (1.0 - f) * static_cast<double>(smooth(i)) + f * static_cast<double>(smooth(i + 1));
}

bool BeatTracker::available(double from, double to) const noexcept
{
    const auto size = static_cast<std::int64_t>(history_.size());
    return floorDiv(from) - 1 > hops_ - size && floorDiv(to) + 2 < hops_;
}

BeatTracker::Peak BeatTracker::peakNear(double expected, double halfWidth) const noexcept
{
    Peak p;
    const auto first = static_cast<std::int64_t>(std::ceil(expected - halfWidth));
    const auto last = floorDiv(expected + halfWidth);
    std::int64_t best = first;
    float bestV = -1.0f;
    for (auto i = first; i <= last; ++i)
        if (const float v = smooth(i); v > bestV)
        {
            bestV = v;
            best = i;
        }
    // A peak at the window's edge is the slope of a hit outside it.
    if (bestV <= 0.0f || smooth(best - 1) > bestV || smooth(best + 1) > bestV)
        return p;
    const double a = static_cast<double>(smooth(best - 1)), b = static_cast<double>(bestV),
                 c = static_cast<double>(smooth(best + 1));
    const double den = a - 2 * b + c;
    p.pos = static_cast<double>(best) + (den < 0 ? std::clamp(0.5 * (a - c) / den, -0.5, 0.5) : 0.0);
    p.value = b;
    p.found = b >= kPeakRatio * mean_ && b > 1e-6;
    return p;
}

double BeatTracker::comb(double pos, double period) const noexcept
{
    double s = 0, w = 1, sw = 0;
    for (int k = 0; k < kCombBeats; ++k, w *= kCombDecay)
    {
        s += w * smoothAt(pos - k * period);
        sw += w;
    }
    return s / sw;
}

// ---- the tempo and the acquisition ----

void BeatTracker::estimateTempo() noexcept
{
    const auto e = detector_.estimate();
    if (! e.valid || ! (e.rawBpm > 0.0))
    {
        candidate_ = 0;
        return; // no reading is no evidence against the grid
    }
    const double period = 60.0 * rate_ / e.rawBpm;
    if (state_ == State::Searching)
    {
        if (candidate_ > 0 && std::fabs(period / candidate_ - 1.0) <= kAgree && acquire(0.5 * (period + candidate_)))
        {
            candidate_ = 0;
            setState(State::Locked);
            return;
        }
        candidate_ = period;
        return;
    }
    // LOCKED / HOLDING: a clearly different tempo that is not an octave (or 3:2) of the grid's is a new track.
    const double r = period_ / period; // the reading's tempo over the grid's
    bool related = false;
    for (const double k : {1.0, 2.0, 0.5, 1.5, 2.0 / 3.0})
        related |= std::fabs(r / k - 1.0) <= kTempoOff;
    if (related)
        tempoOff_ = 0;
    else if (++tempoOff_ >= kTempoMismatch)
    {
        candidate_ = period;
        setState(State::Searching);
    }
}

bool BeatTracker::acquire(double period) noexcept
{
    if (period < 0.9 * minPeriod_ || period > 1.1 * maxPeriod_)
        return false;
    // The latest beat position whose observation window is complete, and kCombBeats beats of envelope before it.
    const double latest = static_cast<double>(hops_) - 3.0 - kWindow * period;
    const double earliest = latest - period - (kCombBeats - 1) * period - kWindow * period;
    if (! available(earliest, latest + kWindow * period))
        return false;
    // The comb over one period of positions; its best stands out of its mean.
    const int n = static_cast<int>(std::ceil(period));
    double best = -1, sum = 0;
    int bestI = 0;
    for (int i = 0; i < n; ++i)
    {
        const double v = comb(latest - i, period);
        sum += v;
        if (v > best)
        {
            best = v;
            bestI = i;
        }
    }
    if (! (best > 0.0) || best < kCombPeak * sum / n)
        return false;
    double q = latest - bestI;
    {
        const double a = comb(q - 1, period), c = comb(q + 1, period);
        const double den = a - 2 * best + c;
        if (den < 0)
            q += std::clamp(0.5 * (a - c) / den, -0.5, 0.5);
    }
    // The grid's past beats, observed: beat 0 at q.
    origin_ = q;
    period_ = period;
    obs_ = {};
    obsCount_ = 0;
    offBits_ = 0;
    int hits = 0;
    double level = 0;
    for (int k = -(kCombBeats - 1); k <= 0; ++k)
    {
        const double e = predicted(k);
        const Peak p = peakNear(e, kWindow * period);
        const bool on = p.found && std::fabs(p.pos - e) <= kOnGrid * period;
        addObservation(k, on ? p.pos : e, on);
        hits += on ? 1 : 0;
        level += on ? p.value : 0.0;
    }
    if (hits < kAcquireHits)
    {
        period_ = 0;
        return false;
    }
    ++generation_;
    level_ = level / hits;
    fit();
    nextIndex_ = 1;
    misses_ = resumeHits_ = tempoOff_ = 0;
    return true;
}

// ---- following ----

void BeatTracker::observeDue() noexcept
{
    while (state_ != State::Searching)
    {
        const double e = predicted(nextIndex_);
        if (floorDiv(e + kWindow * period_) + 3 > hops_)
            break;
        observe(nextIndex_++);
    }
}

void BeatTracker::observe(std::int64_t index) noexcept
{
    const double e = predicted(index);
    const Peak near = peakNear(e, kWindow * period_);
    const Peak strongest = peakNear(e, 0.5 * period_);
    const bool off = strongest.found && std::fabs(strongest.pos - e) > kOnGrid * period_ &&
                     strongest.value >= kOffLevel * level_ &&
                     (! near.found || strongest.value > kOffOver * near.value);
    const bool on = ! off && near.found && std::fabs(near.pos - e) <= kOnGrid * period_ &&
                    near.value >= kOnLevel * level_;
    offBits_ = static_cast<std::uint8_t>((offBits_ << 1) | (off ? 1 : 0));
    addObservation(index, on ? near.pos : e, on);
    if (std::popcount(offBits_) >= kOffLimit)
    {
        setState(State::Searching); // beats heard, but not where the grid says: start over
        return;
    }
    if (on)
    {
        level_ += 0.2 * (near.value - level_);
        fit();
    }
    if (state_ == State::Locked)
    {
        misses_ = on ? 0 : misses_ + 1;
        if (misses_ >= kHoldMisses)
        {
            setState(State::Holding);
            return;
        }
    }
    else if (state_ == State::Holding)
    {
        level_ *= kLevelDecay;
        resumeHits_ = on ? resumeHits_ + 1 : 0;
        if (resumeHits_ >= kResumeHits)
        {
            setState(State::Locked);
            return;
        }
    }
    publish();
}

void BeatTracker::addObservation(std::int64_t index, double pos, bool hit) noexcept
{
    const auto slot = static_cast<std::size_t>(((index % kFit) + kFit) % kFit);
    obs_[slot] = {index, pos, hit};
    obsCount_ = std::min(obsCount_ + 1, kFit);
}

void BeatTracker::fit() noexcept
{
    std::int64_t latest = obs_[0].index;
    for (int i = 1; i < obsCount_; ++i)
        latest = std::max(latest, obs_[static_cast<std::size_t>(i)].index);
    double sw = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
    int n = 0;
    for (int i = 0; i < obsCount_; ++i)
    {
        const auto& o = obs_[static_cast<std::size_t>(i)];
        if (! o.hit || latest - o.index >= kFit)
            continue;
        const double x = static_cast<double>(o.index - latest);
        const double w = std::pow(kFitDecay, -x);
        sw += w;
        sx += w * x;
        sy += w * o.pos;
        sxx += w * x * x;
        sxy += w * x * o.pos;
        ++n;
    }
    const double den = sw * sxx - sx * sx;
    if (n < 3 || ! (den > 0.0))
        return;
    const double slope = (sw * sxy - sx * sy) / den;
    if (slope < 0.9 * minPeriod_ || slope > 1.1 * maxPeriod_)
        return;
    const double at = (sy - slope * sx) / sw; // the line at the latest index
    period_ = slope;
    origin_ = at - slope * static_cast<double>(latest);
}

void BeatTracker::setState(State s) noexcept
{
    state_ = s;
    misses_ = resumeHits_ = 0;
    if (s == State::Searching)
    {
        tempoOff_ = 0;
        offBits_ = 0;
    }
    publish();
}

void BeatTracker::publish() noexcept
{
    Grid g;
    g.state = state_;
    g.generation = generation_;
    if (state_ != State::Searching && period_ > 0)
    {
        const auto k = floorDiv((static_cast<double>(hops_) - 1.0 - origin_) / period_);
        g.bpm = 60.0 * rate_ / period_;
        g.beatIndex = k;
        // A hop's value is known at its end: hop i covers the samples up to (i + 1) · hop.
        g.beatSample = (predicted(k) + 1.0) * hop_ - delaySamples_;
        int hits = 0;
        for (int i = 0; i < obsCount_; ++i)
            hits += obs_[static_cast<std::size_t>(i)].hit ? 1 : 0;
        g.confidence = static_cast<double>(hits) / kFit;
    }
    grid_ = g;
    ++seq_;
}

std::int64_t BeatTracker::beatIndexNear(double sample) const noexcept
{
    if (state_ == State::Searching || ! (period_ > 0))
        return 0;
    const double x = (sample + delaySamples_) / hop_ - 1.0;
    return static_cast<std::int64_t>(std::llround((x - origin_) / period_));
}
} // namespace services::analysis
