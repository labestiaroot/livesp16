// One secondary audio device bridged into the master clock domain (plan §8.2–§8.5).
//
//   device thread (T_usb: the secondary's own period thread, role UsbAudio) — the bridge is its hal::AudioCallback:
//     capture   every input channel of the period → capRing (device frames, cheap copies; only the master converts,
//               and only the routed channels)
//     playback  playRing (master frames) → ASRC_out at 1 / ratio · (1 + trim) → the routed output channels; the
//               rest silent. Dry ring: fade out 64, re-prime, fade in 256.
//   master thread (the engine's audio thread), once per master period around the engine:
//     beginPeriod()     drift controller on the capture fill (the playback fill for an output-only device) →
//                       ratio; ASRC_in pulls one period of every routed input; fades
//     collectInputs()   engine input pointers of the routed inputs
//     endPeriod()       the routed engine outputs (× gain) → playRing; every other device channel gets silence
//
// Fades (plan §8.5): attach and re-prime fade in over 256 samples; a dry capture ring fades out over ≤ 64 samples of
// what is still in it and re-primes to target (the integrator is kept); unplug (the device thread's stopped()) fades
// the inputs out over ≤ 256 samples (5.8 ms) from the ring, then they are absent; a routing change fades out 64 and in
// 256; requestStop() fades out 256 and reports Quiet. A fade always ends where the signal ends: the ring counts as
// dry while 64 samples are still left in it, and a lost/stop fade is shortened to what the ring holds. A full ring
// (the master stalled) makes the device skip its periods (counted, MirroredRing::skip); the master plays out and fades
// what the ring holds, then re-primes. The master never waits on the device thread.
//
// Clocks: the loops see fills extrapolated on the reader's own clock (ReaderClock of its frame count) from a model of
// the writer's position (FillEstimator), so neither USB bursts nor wake-up jitter on either side reach the ratio.
// The first attach waits out the 1 s burst-learning window in silence before it fades in. A stall is not a burst: a
// delivery gap or run longer than 20 ms (USB bursts are 1–8 ms) seen while learning starts the window again (the
// device thread often stalls just after the device starts, at boot above all), and a run that long never raises the
// playback target. The learned burst is capped so that the target always fits the capture ring, else the bridge
// would never prime (silent both ways until reopened).
//
// prepare() allocates (message thread, neither thread running). Everything else is real-time safe.
#pragma once

#include "audio/bridge/BridgeTypes.h"
#include "audio/bridge/DriftController.h"
#include "audio/bridge/MirroredRing.h"
#include "base/rt/ObjectSwap.h"
#include "base/rt/SeqLock.h"
#include "dsp/Asrc.h"
#include "hal/Audio.h"

#include <atomic>
#include <bit>
#include <memory>
#include <type_traits>
#include <vector>

namespace audio::bridge
{
struct BridgeConfig
{
    double masterRate = 44100.0;
    int masterPeriod = 256;    // frames per master period (the controller's sampling rate)
    double deviceRate = 44100.0;
    int devicePeriod = 128;    // frames per device period
    int deviceInputs = 0, deviceOutputs = 0;
    dsp::AsrcQuality quality = dsp::AsrcQuality::Standard;
    bool seeded = false;       // seedPpm is the device's stored offset (a re-plug locks in ~1 s)
    double seedPpm = 0.0;
    int ringFrames = MirroredRing::kDefaultFrames;
};

// A gain ramp: linear from the current gain to a target over n samples.
class Envelope
{
public:
    void set(float g) noexcept
    {
        gain_ = target_ = g;
        left_ = 0;
    }
    void rampTo(float target, int samples) noexcept
    {
        target_ = target;
        left_ = samples > 0 ? samples : 0;
        step_ = left_ > 0 ? (target - gain_) / static_cast<float>(left_) : 0.0f;
        if (left_ == 0)
            gain_ = target;
    }
    float gain() const noexcept { return gain_; }
    float target() const noexcept { return target_; }
    bool ramping() const noexcept { return left_ > 0; }
    int left() const noexcept { return left_; }
    // The next n gains into g[0 … n).
    void render(float* g, int n) noexcept
    {
        for (int i = 0; i < n; ++i)
        {
            if (left_ > 0)
            {
                gain_ = --left_ == 0 ? target_ : gain_ + step_;
            }
            g[i] = gain_;
        }
    }

private:
    float gain_ = 0.0f, target_ = 0.0f, step_ = 0.0f;
    int left_ = 0;
};

class SecondaryBridge final : public hal::AudioCallback
{
public:
    static constexpr int kFadeIn = 256, kFadeOutDrop = 64, kFadeOutLost = 256;
    static constexpr int kMaxPeriod = 4096;
    static constexpr double kStallSeconds = 0.02; // longer than any USB burst
    static constexpr int kMaxRelearns = 4;        // then a stalling device learns its (capped) worst

    SecondaryBridge();
    ~SecondaryBridge() override;

    // ---- message thread ----
    void prepare(const BridgeConfig& config);
    const BridgeConfig& config() const noexcept { return config_; }
    // Publishes a new routing (taken by the master at its next period, with a 64/256 fade).
    void setRoute(const BridgeRoute& route);
    void collectRetired(std::uint64_t masterPeriod) { routes_.collect(masterPeriod); }
    void requestStop() noexcept { stopRequested_.store(true, std::memory_order_release); }
    // Marks the device lost (the device manager saw hal::AudioDevice::lost()); the master fades out.
    void markLost() noexcept { lost_.store(true, std::memory_order_release); }
    BridgeStats stats() const noexcept;

    // ---- any thread ----
    BridgeState state() const noexcept { return state_.load(std::memory_order_acquire); }
    bool lost() const noexcept { return lost_.load(std::memory_order_acquire); }

    // ---- device thread (hal::AudioCallback of the secondary) ----
    void prepare(const hal::AudioFormat&) override {}
    void process(const hal::AudioIO& io) noexcept override;
    void stopped() noexcept override { markLost(); }

    // ---- master thread ----
    // `nowNs`: the master's monotonic wake time (hal::AudioIO::wakeNs).
    void beginPeriod(int frames, std::uint64_t periodIndex, std::int64_t nowNs) noexcept;
    // Sets engineIn[e] for every routed engine input e < numIn: the converted period, or null while the device is
    // lost (absent). Other entries are left alone.
    void collectInputs(const float** engineIn, int numIn) const noexcept;
    void endPeriod(const float* const* engineOut, int numOut, int frames) noexcept;
    double ratio() const noexcept { return ratio_; }
    static constexpr bool isRatioLockFree() noexcept { return AtomicRatio::isLockFree(); }

private:
    // Lock-free double ratio transport: uses native 64-bit atomic when lock-free, and a 32-bit atomic seqlock
    // fallback on 32-bit armel targets so libatomic mutex locks are never invoked on the audio/USB threads.
    template <bool Direct64 = std::atomic<std::uint64_t>::is_always_lock_free>
    struct AtomicRatioImpl
    {
        static_assert(std::atomic<std::uint32_t>::is_always_lock_free, "32-bit atomics must be lock-free");

        void store(double r) noexcept
        {
            const auto bits = std::bit_cast<std::uint64_t>(r);
            if constexpr (Direct64)
            {
                storage_.store(bits, std::memory_order_release);
            }
            else
            {
                const std::uint32_t s = storage_.seq.load(std::memory_order_relaxed);
                storage_.seq.store(s + 1u, std::memory_order_relaxed);
                std::atomic_thread_fence(std::memory_order_release);
                storage_.lo.store(static_cast<std::uint32_t>(bits & 0xFFFFFFFFu), std::memory_order_relaxed);
                storage_.hi.store(static_cast<std::uint32_t>(bits >> 32), std::memory_order_relaxed);
                storage_.seq.store(s + 2u, std::memory_order_release);
            }
        }

        double load() const noexcept
        {
            if constexpr (Direct64)
            {
                return std::bit_cast<double>(storage_.load(std::memory_order_acquire));
            }
            else
            {
                for (;;)
                {
                    const std::uint32_t s1 = storage_.seq.load(std::memory_order_acquire);
                    if ((s1 & 1u) != 0u)
                        continue;
                    const std::uint32_t lo = storage_.lo.load(std::memory_order_relaxed);
                    const std::uint32_t hi = storage_.hi.load(std::memory_order_relaxed);
                    std::atomic_thread_fence(std::memory_order_acquire);
                    if (storage_.seq.load(std::memory_order_relaxed) == s1)
                    {
                        const std::uint64_t bits =
                            (static_cast<std::uint64_t>(hi) << 32) | static_cast<std::uint64_t>(lo);
                        return std::bit_cast<double>(bits);
                    }
                }
            }
        }

        static constexpr bool isLockFree() noexcept
        {
            if constexpr (Direct64)
                return std::atomic<std::uint64_t>::is_always_lock_free;
            else
                return std::atomic<std::uint32_t>::is_always_lock_free;
        }

    private:
        struct Split32
        {
            std::atomic<std::uint32_t> seq {0};
            std::atomic<std::uint32_t> lo {0};
            std::atomic<std::uint32_t> hi {0};
        };
        std::conditional_t<Direct64, std::atomic<std::uint64_t>, Split32> storage_ {};
    };
    using AtomicRatio = AtomicRatioImpl<>;

    void startPriming() noexcept;
    void controlFromPlayback() noexcept;
    void finishRouteSwap(int frames) noexcept;
    void pullCapture(int frames) noexcept;
    void deviceCapture(const hal::AudioIO& io) noexcept;
    void devicePlayback(const hal::AudioIO& io) noexcept;
    void publish() noexcept;
    void updatePlayTarget() noexcept;
    void trackDrift(double u) noexcept;

    BridgeConfig config_ {};
    double nominal_ = 1.0;
    bool hasCapture_ = false, hasPlayback_ = false;
    int capRoutes_ = 0;      // capture routes the buffers hold
    dsp::AsrcTable tableIn_, tableOut_;

    // capture: device thread writes, master reads
    MirroredRing capRing_;
    dsp::Asrc asrcIn_;
    DriftController control_;
    FillEstimator capFillEst_;
    std::int64_t masterNowNs_ = 0;   // the master's clock at this period (ReaderClock of its frame count)
    ReaderClock masterClock_;
    std::uint64_t masterFrames_ = 0;
    double pendingMax_ = 0.0;        // the most the device had produced but not delivered (device frames)
    double stallFrames_ = 0.0;       // a delivery gap or run longer than this is a stall (device frames)
    double burstCap_ = 0.0;          // the largest burst whose target fits the capture ring (device frames)
    int relearns_ = 0;               // learning windows restarted after a stall
    bool learnStalled_ = false;      // the last learning period saw a stall
    double drift_ = 0.0;             // master: the correction averaged over ~2 s (DRIFT)
    bool driftPrimed_ = false;
    std::uint64_t capBase_ = 0;
    std::vector<float> capBuf_; // one master period per route input
    std::vector<float> gains_, routeGains_, stopGains_; // per-sample gains (master)
    Envelope capEnv_, routeEnv_, stopEnv_;
    bool capPrimedOnce_ = false;
    bool capAbsent_ = false;         // the inputs are absent this period (lost, faded out)
    int capFill_ = 0;

    // playback: master writes, device thread reads
    MirroredRing playRing_;
    dsp::Asrc asrcOut_;
    PlaybackTrim trim_;
    FillEstimator playFillEst_;      // device thread
    ReaderClock playClock_;          // device thread
    std::uint64_t devFrames_ = 0;    // device thread: frames of every period since prepare (its clock)
    double playTarget_ = 0.0;
    std::uint64_t playBase_ = 0;     // device thread
    bool playPrimed_ = false;        // device thread
    Envelope playEnv_;               // device thread
    std::vector<float> devGains_;    // device thread
    std::atomic<std::uint64_t> playBasePub_ {0};
    std::atomic<std::uint64_t> playMask_ {0};
    std::uint64_t heldMask_ = 0;     // master: channels of the previous route, kept until the ring has played them
    std::int64_t holdFrames_ = 0;

    // routing (master)
    base::rt::ObjectSwap<BridgeRoute> routes_;
    const BridgeRoute* active_ = nullptr;
    const BridgeRoute* next_ = nullptr;

    // shared state
    AtomicRatio ratioBits_ {};
    std::atomic<bool> lost_ {false}, stopRequested_ {false}, overflowed_ {false};
    std::atomic<BridgeState> state_ {BridgeState::Idle};
    std::atomic<std::uint64_t> playDrops_ {0}, overflows_ {0};
    std::atomic<std::uint64_t> devicePeriods_ {0}; // device thread → any: process() calls
    std::atomic<bool> heardSignal_ {false};        // device thread → any: a non-zero capture sample came in
    std::atomic<int> playFillPub_ {0};
    std::atomic<int> playTargetPub_ {0}; // master → device thread (follows the learned burst)
    std::atomic<bool> playArmed_ {false}; // master → device thread: the burst is learned, playback may prime
    std::atomic<int> devBurstPub_ {0};   // device thread → master: the largest run of periods at one wake (frames)
    std::int64_t devLastWakeNs_ = 0;     // device thread
    int devRun_ = 0, devBurst_ = 0;      // device thread
    int devStallFrames_ = 0;             // device thread: a run longer than this is a stall (copy of stallFrames_)
    double ratio_ = 1.0;
    std::uint64_t drops_ = 0, periods_ = 0;
    base::rt::SeqLock<BridgeStats> stats_;
};
} // namespace audio::bridge
