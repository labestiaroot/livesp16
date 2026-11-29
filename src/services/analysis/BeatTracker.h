// AUDIO IN sync's beat tracker: the beat grid (tempo and the time of each beat) of the monitored input, followed
// causally so the transport can lock onto a DJ mixer or a drum machine through its audio (a 4/4 kick works best).
// Fed by app/AudioBeatSync's thread from the engine's input tap; pure logic (the tests feed it rendered grooves).
//
// Method (the classic causal tracker: a tempo from the onset autocorrelation, a phase from a comb over the past
// beats, then each beat observed and the grid fitted to the observations):
//   1. onset envelope (OnsetEnvelope, ~200 Hz): the tempo estimator (BpmDetector) gets both bands' rises; the phase
//      envelope weighs the low band (the kick) over the high one, so off-beat hats do not pull the grid half a beat;
//   2. SEARCHING: every kEstimateHops the BpmDetector's tempo; two readings in a row within kAgree give a period T;
//      the phase is the position whose comb (the envelope at that position and kCombBeats beats back, decaying
//      weights) scores best; the past beats of that grid are observed (step 3) and LOCKED once kAcquireHits of them
//      are found where the grid says (and the comb's peak stands out of its mean by kCombPeak);
//   3. LOCKED: each beat of the grid, once the envelope around it is complete, is observed: the envelope's peak within
//      ±kWindow·T of the prediction, refined with a parabola, counts when it stands kPeakRatio above the envelope's
//      running mean, is within ±kOnGrid·T and reaches kOnLevel of the beats' level (the running average of the
//      observed beats' peaks: quiet hats on the beat do not keep a grid the kick left); the beat is heard off the grid
//      when the strongest peak of the whole beat lies elsewhere, reaches kOffLevel of the level and is kOffOver above
//      the on-grid one (a new track half a beat away); the grid (origin and period) is the weighted least-squares line
//      through the last kFit observed beats (newer beats weigh more: λ = kFitDecay per beat), so the tempo follows a
//      pitch fader and the jitter of single beats averages out;
//   4. HOLDING after kHoldMisses beats without an observation (a breakdown): the grid runs on at its last tempo and
//      LOCKED again after kResumeHits observed beats on it (the level sinks by kLevelDecay per beat meanwhile, so a
//      fader pulled down is found again); beats heard off the grid (kOffLimit of the last 8) or a
//      clearly different tempo for kTempoMismatch readings (a new track) start SEARCHING again.
// The beat index counts the grid's beats since it was acquired (holding keeps counting), for the bar position.
//
// No allocation after construction; one thread at a time.
#pragma once

#include "services/analysis/BpmDetector.h"
#include "services/analysis/OnsetEnvelope.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace services::analysis
{
class BeatTracker
{
public:
    struct Options
    {
        double sampleRate = 44100.0;
        double minBpm = 70.0; // lint-ok: AUDIO INPUT BPM's range
        double maxBpm = 180.0;
    };
    enum class State : std::uint8_t { Searching, Locked, Holding };
    struct Grid
    {
        State state = State::Searching;
        double bpm = 0;              // the grid's tempo (unrounded)
        double beatSample = 0;       // input sample (counted from reset) of the grid's latest beat
        std::int64_t beatIndex = 0;  // that beat's index (counted since the grid was acquired)
        std::uint32_t generation = 0; // +1 at every acquisition (the indices start over)
        double confidence = 0;       // 0..1: the share of the last kFit beats that were observed
    };

    static constexpr int kEstimateHops = 50;   // the tempo reading every 250 ms
    static constexpr double kAgree = 0.015;    // two readings this close (relative) give the period
    static constexpr int kCombBeats = 8;       // beats the comb (and the acquisition's observations) look back
    static constexpr double kCombDecay = 0.85; // weight per beat back
    static constexpr double kCombPeak = 1.4;   // the comb's best over its mean, to acquire
    static constexpr int kAcquireHits = 5;     // of the kCombBeats past beats, found on the grid
    static constexpr double kWindow = 0.2;     // a beat is looked for within ±kWindow · T of its prediction
    static constexpr double kOnGrid = 0.1;     // an observation within ±kOnGrid · T counts as on the grid …
    static constexpr double kOnLevel = 0.35;   // … at this share of the beats' level at least
    static constexpr double kOffLevel = 0.5;   // the beat's strongest peak off the grid at this share of the level …
    static constexpr double kOffOver = 1.5;    // … and this much above the on-grid one: heard off the grid
    static constexpr double kLevelDecay = 0.97;  // the beats' level per beat while HOLDING (a fader pulled down)
    static constexpr double kPeakRatio = 2.5;  // a beat's peak over the envelope's running mean
    static constexpr int kFit = 12;            // observations the grid is fitted to
    static constexpr double kFitDecay = 0.8;   // weight per beat back
    static constexpr int kHoldMisses = 3;      // beats without an observation: HOLDING
    static constexpr int kResumeHits = 2;      // observations on the grid: LOCKED again
    static constexpr int kOffLimit = 5;        // of the last 8 beats heard off the grid: SEARCHING
    static constexpr double kTempoOff = 0.04;  // a tempo reading this far (not an octave) …
    static constexpr int kTempoMismatch = 12;  // … this many times in a row (3 s): SEARCHING
    static constexpr double kHighWeight = 0.35; // the high band in the phase envelope (the low band = 1)

    BeatTracker();
    explicit BeatTracker(Options options);

    // Stereo input (either pointer may be null): the mid signal.
    void push(const float* left, const float* right, std::size_t frames) noexcept;
    void reset() noexcept;

    const Grid& grid() const noexcept { return grid_; }
    std::uint32_t seq() const noexcept { return seq_; } // +1 whenever grid() changed
    // The index of the grid beat nearest to input sample `sample` (the bar's beat 1 when the user marks it).
    std::int64_t beatIndexNear(double sample) const noexcept;
    double samplesPushed() const noexcept { return static_cast<double>(samples_); }
    const Options& options() const noexcept { return options_; }
    // The envelope's lag (input samples) between a hit and the envelope peak it makes, taken off every beat time.
    double onsetDelaySamples() const noexcept { return delaySamples_; }

private:
    void sample(float x) noexcept;
    void hop() noexcept;
    float env(std::int64_t i) const noexcept;     // the phase envelope at hop i (0 outside the history)
    float smooth(std::int64_t i) const noexcept;  // (1 2 1) / 4 around hop i
    double smoothAt(double x) const noexcept;     // linear between hops
    bool available(double from, double to) const noexcept; // [from, to] is within the history and complete
    struct Peak
    {
        bool found = false;
        double pos = 0, value = 0;
    };
    Peak peakNear(double expected, double halfWidth) const noexcept; // the highest local peak in the window
    double comb(double pos, double period) const noexcept;
    void estimateTempo() noexcept;
    bool acquire(double period) noexcept;
    void observeDue() noexcept;
    void observe(std::int64_t index) noexcept;
    void fit() noexcept;
    void addObservation(std::int64_t index, double pos, bool hit) noexcept;
    void publish() noexcept;
    void setState(State s) noexcept;
    double predicted(std::int64_t index) const noexcept { return origin_ + period_ * static_cast<double>(index); }

    Options options_;
    OnsetEnvelope envelope_;
    BpmDetector detector_;
    int hop_ = 1;
    double rate_ = 200.0; // hops per second
    double minPeriod_ = 0, maxPeriod_ = 0;
    std::vector<float> history_; // the phase envelope, by hop index modulo its size
    std::int64_t hops_ = 0;      // hops so far (the next hop's index)
    std::uint64_t samples_ = 0;
    double mean_ = 0;            // the phase envelope's running mean (~2 s)
    double level_ = 0;           // the observed beats' peak level
    double delaySamples_ = 0;

    // The grid: beat k at hop origin_ + k · period_.
    State state_ = State::Searching;
    double origin_ = 0, period_ = 0;
    std::int64_t nextIndex_ = 0; // the next beat to observe
    std::uint32_t generation_ = 0;
    struct Observation
    {
        std::int64_t index = 0;
        double pos = 0;
        bool hit = false;
    };
    std::array<Observation, kFit> obs_ {}; // the last kFit beats, by index modulo kFit
    int obsCount_ = 0;
    std::uint8_t offBits_ = 0;  // the last 8 beats: 1 = heard off the grid
    int misses_ = 0, resumeHits_ = 0, tempoOff_ = 0;
    int sinceEstimate_ = 0;
    double candidate_ = 0;      // the last tempo reading's period (SEARCHING)

    Grid grid_ {};
    std::uint32_t seq_ = 0;
};
} // namespace services::analysis
