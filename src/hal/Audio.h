// Audio devices (plan §8, §13). The platform lists and opens devices; each open device runs its own period thread
// (role Audio for the master, UsbAudio for a secondary) and calls the AudioCallback once per device period with
// de-interleaved float buffers. Everything clock-domain related above this (secondary bridges, ASRC, routing) lives in
// the platform-independent audio/ module.
//
// Thread annotations: [message] message/UI thread, [rt] the device's period thread, [any] any thread.
#pragma once

#include "base/Result.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace hal
{
class AnalogLoop;

enum class SampleFormat : std::uint8_t
{
    S16,
    S24,     // 24 bits in 32 (low-aligned)
    S24_3LE, // packed 3 bytes
    S32,
    F32,
};

enum class AudioDeviceKind : std::uint8_t
{
    Internal, // the unit's codec group
    Usb,      // a USB audio interface
    System,   // a desktop sound server or PCM (PipeWire/PulseAudio "default", JACK)
    File,     // the file / offline devices
    Virtual,  // tests
};

// One rate and the channel counts the device offers at it (USB altsettings differ per rate: the AudioFuse has
// 10 ch only at 176.4/192 kHz — plan §8.2).
struct RateLayout
{
    double rate = 44100.0;
    int inputChannels = 0;
    int outputChannels = 0;
    std::vector<SampleFormat> formats;
};

struct AudioDeviceInfo
{
    std::string id;    // stable key across runs and re-plugs ("int", "usb:<name>|<usbid>", "alsa:default", "jack")
    std::string name;  // shown to the user
    AudioDeviceKind kind = AudioDeviceKind::System;
    std::vector<RateLayout> layouts;
    bool canBeMaster = true;
    bool present = true;
};

struct AudioRequest
{
    std::string id;
    double rate = 44100.0;
    int periodFrames = 256;
    int periods = 3;
    int inputChannels = -1;  // −1 = all the device has at that rate
    int outputChannels = -1;
    bool secondary = false;  // a bridged secondary (plan §8.2): its period thread runs as Role::UsbAudio
};

// What was actually opened.
struct AudioFormat
{
    double rate = 44100.0;
    int periodFrames = 256;
    int periods = 3;
    int inputChannels = 0;
    int outputChannels = 0;
    SampleFormat format = SampleFormat::F32;
};

struct ChannelInfo
{
    std::string name; // "MAIN L", "OUT 3", "Analog In 1", "FL"
};

// One period of audio, de-interleaved.
struct AudioIO
{
    std::span<const float* const> inputs;  // inputChannels pointers, `frames` samples each
    std::span<float* const> outputs;       // outputChannels pointers; the callback writes every sample
    int frames = 0;
    std::uint64_t periodIndex = 0;         // periods since start
    std::int64_t wakeNs = 0;               // monotonic time the period thread woke for this period (DLL input)
};

class AudioCallback
{
public:
    virtual ~AudioCallback() = default;
    virtual void prepare(const AudioFormat& format) = 0; // [message] before start
    virtual void process(const AudioIO& io) noexcept = 0; // [rt]
    virtual void stopped() noexcept {}                    // [rt] or [message]: the device stopped (unplug, error)
};

struct AudioStats
{
    std::uint64_t periods = 0;
    std::uint64_t xruns = 0;
    // W6 telemetry: periods the non-blocking aux streams gave up on (PHONES / FILTER SEND playback) and periods
    // without fresh capture data (LINE IN / FILTER RETURN). Populated by the codec group; 0 on the other devices.
    std::uint64_t auxDrops = 0;
    std::uint64_t captureGaps = 0;
    std::int64_t outputLatencyFrames = 0; // device queue + converter, as the device reports it
    std::int64_t inputLatencyFrames = 0;
    float load = 0.0f;                    // fraction of the period spent in process()
};

// A period thread's DSP load: the time spent in the callback against the real time of the periods it rendered. last()
// is the latest period alone; take() is the average since the previous take, what a DSP meter shows. A single period
// may run past its slot without a crack, since the device queues several periods (3 by default): only a load that
// stays above 100 % drains the queue. One writer (the period thread), one reader for take() (the message thread).
class LoadMeter
{
public:
    void record(std::int64_t spentNs, std::int64_t periodNs) noexcept // [rt] once per period
    {
        if (periodNs <= 0)
            return;
        spentNs = std::max<std::int64_t>(spentNs, 0);
        std::int64_t permille = 0;
        if (spentNs <= std::numeric_limits<std::int64_t>::max() / 1000)
            permille = std::min<std::int64_t>((spentNs * 1000) / periodNs, 10000);
        else
        {
            const double ratio = (static_cast<double>(spentNs) * 1000.0) / static_cast<double>(periodNs);
            permille = ratio >= 10000.0 ? 10000 : static_cast<std::int64_t>(ratio);
        }
        last_.store(static_cast<std::uint32_t>(permille), std::memory_order_relaxed);
        spentNs_.fetch_add(static_cast<std::uint64_t>(spentNs), std::memory_order_relaxed);
        periodNs_.fetch_add(static_cast<std::uint64_t>(periodNs), std::memory_order_relaxed);
    }
    float last() const noexcept { return static_cast<float>(last_.load(std::memory_order_relaxed)) / 1000.0f; } // [any]
    // The average load since the previous call (1 = the callback ran for the whole time), then a new window; -1 = no
    // period ran. The two sums are taken one after the other: a period recorded in between is split across two
    // windows, one period's worth of error in hundreds.
    float take() noexcept // [message]
    {
        const std::uint64_t spent = spentNs_.exchange(0, std::memory_order_relaxed);
        const std::uint64_t period = periodNs_.exchange(0, std::memory_order_relaxed);
        return period == 0 ? -1.0f : static_cast<float>(static_cast<double>(spent) / static_cast<double>(period));
    }

private:
    std::atomic<std::uint32_t> last_ {0}; // permille
    std::atomic<std::uint64_t> spentNs_ {0}, periodNs_ {0}; // since the last take
};

class AudioDevice
{
public:
    virtual ~AudioDevice() = default;
    virtual const AudioDeviceInfo& info() const noexcept = 0;                 // [any]
    virtual const AudioFormat& format() const noexcept = 0;                   // [any]
    virtual std::span<const ChannelInfo> inputs() const noexcept = 0;         // [any]
    virtual std::span<const ChannelInfo> outputs() const noexcept = 0;        // [any]
    virtual base::Result<void> start(AudioCallback& callback) = 0;            // [message]
    virtual void stop() = 0;                                                  // [message] joins the period thread
    virtual AudioStats stats() const noexcept = 0;                            // [any]
    // The average DSP load since the previous call (LoadMeter::take), -1 = unknown or no period. [message] one reader
    virtual float takeLoad() noexcept { return -1.0f; }
    virtual bool lost() const noexcept = 0;                                   // [any] unplugged or fatal error
    virtual AnalogLoop* analogLoop() noexcept { return nullptr; }             // the unit's filter loop
};

class AudioSystem
{
public:
    virtual ~AudioSystem() = default;
    virtual std::vector<AudioDeviceInfo> list() = 0;                                              // [message]
    virtual base::Result<std::unique_ptr<AudioDevice>> open(const AudioRequest& request) = 0;   // [message]
    // A pollable handle that becomes readable when devices appear or disappear (−1 = no hot-plug), and the count of
    // changes so far. [any]
    virtual int changeHandle() const noexcept { return -1; }
    virtual std::uint64_t changeCount() noexcept { return 0; }
};

// The unit's analog filter send/return switches and CV (plan §5.6).
class AnalogLoop
{
public:
    virtual ~AnalogLoop() = default;
    virtual void selectLoop() = 0; // the board's filter on the send / return loop (its normal position)
    virtual void setLimiter(bool on) = 0;
    virtual void setHighpassCv(std::uint16_t value12bit) = 0;
};
} // namespace hal
