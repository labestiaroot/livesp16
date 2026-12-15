// The drift controller of one secondary device (plan §8.3): keeps the capture ring's fill at its target by steering
// the converter's ratio (device frames per master frame) — a two-stage PI loop on a low-passed fill error.
//
//   target   P_master + B_burst + J: B_burst = max(what the bridge reports, 45 frames), learned during the first
//            second (USB delivers in URB bursts of 1–8 ms), J = 3 ms of scheduling jitter (132 frames at 44.1 kHz).
//            The bridge reports the largest of the largest delivery and the most frames ever undelivered (see
//            FillEstimator), and starts the loop only after the learning second.
//   error    e = (fill − target) / P_master, sampled once per master period, low-passed by an EMA α = 1/32. The fill is
//            FillEstimator's extrapolated one, not the raw count.
//   acquire  Kp 4e-3, Ki 4e-6 (critically damped, Ki = Kp² / 4; τ ≈ 2.9 s) for 9 s (≈ 3 τ); seeded with a stored
//            offset, until the error is below P/4 and the integrator has moved < 10 ppm for 1 s (a re-plug: ~1 s).
//   track    Kp 5e-4, Ki 6.25e-8 (τ ≈ 23 s); the integrator carries over; the gains glide from the acquisition ones
//            over 1 s (a Kp step would step the ratio, an audible phase jump).
//   gains    stated for P = 256 and scaled with the period (Kp · P/256, Ki · (P/256)²), so the time constants are the
//            same at every BUFFER SIZE.
//   priming  the owner starts (and re-primes) with the estimated fill at exactly the target, discarding the excess: a
//            start-up error of a whole burst would wind the integrator up by hundreds of ppm.
//   clamp    ±1000 ppm on the correction; a loop held at the clamp for 2 s is "pinned" (a fault the GUI reports).
//   seed     the integrator starts from the device's stored ppm, so a re-plug locks in well under a second.
//
// Deviations from the plan's §8.3 sketch, found in tests/unit/audio/test_drift_controller.cpp and test_bridge_sim.cpp:
// acquisition ends on a settled integrator or after 9 s, not after 3 s (which left 30–50 ppm of bias for the slow
// track loop); no dead zone on the P term (with it the loop is integral-only near the target and oscillates with a
// 25 s period); gains scaled with P; the burst is learned before the loop runs (a target rising under a running loop
// is an error step the acquisition overshoots on by hundreds of ppm); the loop sees an extrapolated fill.
//
// The playback direction reuses this ratio; its own trim (PlaybackTrim) is a P-only correction on the play ring.
// Plain arithmetic, no state shared between threads: the owner (the master side of the bridge) calls update().
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace audio::bridge
{
struct DriftTuning
{
    double alpha = 1.0 / 32.0;
    double acquireSeconds = 9.0;  // at most (≈ 3 τ of the acquire loop)
    double lockSeconds = 1.0;     // |m| < P/4 with the integrator settled for this long ends acquisition early
    double settledPpm = 10.0;     // "settled": the integrator moved less than this over the calm window
    double kpAcquire = 4e-3, kiAcquire = 4e-6;
    double kpTrack = 5e-4, kiTrack = 6.25e-8;
    double clamp = 1e-3;          // ±1000 ppm
    double pinnedSeconds = 2.0;
    double minBurst = 45.0;       // frames: one 1 ms URB at 44.1 kHz
    double jitterSeconds = 0.003; // J
    double learnSeconds = 1.0;    // B_burst learning window
    double deadZone = 0.0;        // P-term dead zone as a fraction of B_burst (0: see the note above)
    double referencePeriod = 256.0; // the period the gains are stated for
};

class DriftController
{
public:
    enum class Stage : std::uint8_t
    {
        Acquire,
        Track,
    };

    // `masterPeriod` frames per master period at `masterRate`; `seeded`: `seedPpm` is the device's stored offset.
    void reset(int masterPeriod, double masterRate, bool seeded = false, double seedPpm = 0.0,
               const DriftTuning& tuning = {}) noexcept;
    // Restarts the error filter after a re-prime (the integrator, stage and learned burst are kept).
    void rearm() noexcept { primed_ = false; }

    // Reports the largest burst (frames) seen so far, once per master period; the first learnSeconds of calls set the
    // target. The bridge makes these calls while it primes and starts the loop only once the target is learned: a
    // target that rises under a running loop is an error step the acquisition integrator overshoots on, and the track
    // stage takes tens of seconds to bleed that overshoot off.
    void observeBurst(double frames) noexcept;
    // Starts the learning window again (a stall seen while learning is not a burst; before the loop runs only).
    void relearn() noexcept;
    bool learned() const noexcept { return observed_ >= learnPeriods_; }
    double target() const noexcept { return target_; }
    double burst() const noexcept { return burst_; }

    // One master period: `fill` frames in the ring (signed sense: more fill than target = raise the ratio). Returns the
    // correction u; the ratio is nominal · (1 + u).
    double update(double fill) noexcept;

    double correction() const noexcept { return u_; }
    double ppm() const noexcept { return integral_ * 1e6; } // the other clock's offset as the loop has found it
    Stage stage() const noexcept { return stage_; }
    bool locked() const noexcept { return stage_ == Stage::Track; }
    bool pinned() const noexcept { return pinnedPeriods_ >= pinnedLimit_; }
    double filteredError() const noexcept { return m_; } // frames

private:
    DriftTuning t_ {};
    int period_ = 256;
    double rate_ = 44100.0;
    double target_ = 433.0, burst_ = 45.0;
    double m_ = 0.0, integral_ = 0.0, u_ = 0.0, calmRef_ = 0.0;
    bool primed_ = false, seeded_ = false;
    Stage stage_ = Stage::Acquire;
    std::int64_t periods_ = 0, calmPeriods_ = 0, pinnedPeriods_ = 0, blendPeriods_ = 0, observed_ = 0;
    std::int64_t acquirePeriods_ = 0, lockPeriods_ = 0, learnPeriods_ = 0, pinnedLimit_ = 0;
};

// The fill a loop sees. The raw fill jumps by whole bursts (a 4 ms URB = 176 frames) and, sampled by a reader whose
// period differs from the writer's, beats slowly (the phase between the two walks through a whole writer period every
// period / offset: 128 frames at 300 ppm = every 10 s, well inside the loop's bandwidth). Fed to the loop, both become
// ratio ripple, i.e. phase modulation in the converter. So the loop is fed the writer's position extrapolated to the
// reader's time instead: P(t) = r·t + c with the writer's nominal rate r; data committed at stamp s cannot have been
// produced after s, so c ≥ written − r·s for every commit and the tightest bound wins: c = max(c − decay, written −
// r·s); late wake-ups only lower the bound. The returned fill is P(now) − base: the frames the writer has produced
// by now, committed or not. It is at least the raw fill, by up to a burst plus the writer's lateness, which is what
// the target P + B + J leaves room for: regulated to the target, the raw fill never falls below about P. Every commit
// gives a valid bound (a backlog delivered late is still data produced before its stamp), so the envelope needs no
// warm-up; only a writer clock off its nominal rate moves it, which the decay follows.
class FillEstimator
{
public:
    void reset() noexcept { primed_ = false; }
    // `rawFill`: written − the reader's base; `written`/`stampNs`: the ring's last commit; `nowNs`: the reader's time;
    // `framesPerSecond`: the writer's NOMINAL rate (never the loop's own estimate: fed back, the loop would only see
    // what it already believes). A real rate up to 1000 ppm off shows as a slow drift of c, which the max follows
    // upward and the decay downward.
    // `skipped`: frames the writer dropped for want of room (MirroredRing::skip) — produced, never delivered.
    double update(double rawFill, std::uint64_t written, std::int64_t stampNs, std::int64_t nowNs,
                  double framesPerSecond, std::uint64_t skipped = 0) noexcept
    {
        if (! std::isfinite(rawFill) || ! std::isfinite(framesPerSecond) || framesPerSecond <= 0.0)
            return std::isfinite(rawFill) ? rawFill : 0.0;
        if (! primed_)
        {
            originNs_ = stampNs;
            lastNs_ = nowNs;
        }
        const double r = framesPerSecond * 1e-9;
        const double k = static_cast<double>(skipped);
        // The envelope lives in produced frames (delivered + skipped), where the writer's position is continuous.
        const double v = static_cast<double>(written) + k - r * static_cast<double>(stampNs - originNs_);
        const double dt = static_cast<double>(nowNs - lastNs_) * 1e-9;
        lastNs_ = nowNs;
        c_ = primed_ ? std::max(c_ - kDecayPerSecond * (dt > 0.0 ? dt : 0.0), v) : v;
        primed_ = true;
        const double position = r * static_cast<double>(nowNs - originNs_) + c_ - k; // back in delivered frames
        // Not clamped to the raw fill: a reader that woke late sees commits made after its own clock's `now`, and
        // counting them would put its lateness back into the fill.
        return position - (static_cast<double>(written) - rawFill);
    }

private:
    static constexpr double kDecayPerSecond = 60.0; // frames/s: > 1000 ppm of 44.1 kHz
    std::int64_t originNs_ = 0, lastNs_ = 0;
    double c_ = 0.0;
    bool primed_ = false;
};

// The time a reader's position belongs to, for a reader that runs in bursts (a USB device thread handling several
// periods at one wake): the wake time is the same for all of them although each period plays later than the one
// before, which would show the burst as a sawtooth in the fill. The reader's position is linear in its own clock:
// T(pos) = pos / rate + c, and every period runs at or after its time, so c is the lower envelope of wake − pos / rate
// (rising by 1500 ppm of elapsed time between hits, more than any real clock offset). A wake more than 20 ms later
// than its position says is a lost stretch of time, not jitter: the clock re-anchors there.
class ReaderClock
{
public:
    void reset() noexcept { primed_ = false; }
    std::int64_t update(std::uint64_t position, std::int64_t wakeNs, double framesPerSecond) noexcept
    {
        if (! std::isfinite(framesPerSecond) || framesPerSecond <= 0.0)
            return wakeNs;
        const double p = static_cast<double>(position) * 1e9 / framesPerSecond;
        const double off = static_cast<double>(wakeNs) - p;
        if (! primed_)
        {
            c_ = off;
            lastNs_ = wakeNs;
            primed_ = true;
        }
        const double dt = static_cast<double>(wakeNs - lastNs_);
        lastNs_ = wakeNs;
        c_ = std::min(c_ + kRise * (dt > 0.0 ? dt : 0.0), off);
        // Far later than any jitter: the reader lost time (an xrun, a stall); its position no longer tells the time.
        if (off - c_ > kStallNs)
            c_ = off;
        return static_cast<std::int64_t>(c_ + p);
    }

private:
    static constexpr double kRise = 1.5e-3;
    static constexpr double kStallNs = 20e6;
    double c_ = 0.0;
    std::int64_t lastNs_ = 0;
    bool primed_ = false;
};

// The playback ring's trim (plan §8.3): P-only on its low-passed fill error, ±50 ppm, on top of the capture ratio.
class PlaybackTrim
{
public:
    void reset(double target, double scale, double kp = 2e-4, double clamp = 50e-6) noexcept
    {
        target_ = std::isfinite(target) ? target : 0.0;
        scale_ = (std::isfinite(scale) && scale > 1.0) ? scale : 1.0;
        kp_ = std::isfinite(kp) ? kp : 2e-4;
        clamp_ = (std::isfinite(clamp) && clamp >= 0.0) ? clamp : 50e-6;
        m_ = 0.0;
        primed_ = false;
    }
    void setTarget(double target) noexcept
    {
        if (std::isfinite(target))
            target_ = target;
    }
    double target() const noexcept { return target_; }
    // More fill than target = the device should consume faster: positive trim.
    double update(double fill) noexcept
    {
        if (! std::isfinite(fill))
            return 0.0;
        const double e = fill - target_;
        m_ = primed_ ? m_ + (e - m_) * (1.0 / 32.0) : e;
        primed_ = true;
        const double u = kp_ * m_ / scale_;
        if (! std::isfinite(u))
            return 0.0;
        return u > clamp_ ? clamp_ : (u < -clamp_ ? -clamp_ : u);
    }

private:
    double target_ = 0.0, scale_ = 256.0, kp_ = 2e-4, clamp_ = 50e-6, m_ = 0.0;
    bool primed_ = false;
};
} // namespace audio::bridge
