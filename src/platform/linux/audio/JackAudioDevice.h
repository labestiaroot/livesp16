// The JACK backend (plan §13.2, §8.6): the JACK server (jackd or PipeWire-JACK) is the master clock domain; JACK's
// process thread calls the engine. Ports are named by logical output and input:
//
//   outputs  main_L main_R out3 out4 out5 out6 out7 out8   (the desktop map of app/EngineHost: pairs MAIN, 3/4 …)
//   inputs   in_1 in_2 …                                   (LINE IN = the first pair)
//
// MAIN (and the first inputs) are connected to the system's physical ports when the device starts, unless
// jack_connect=0. JACK's rate is followed (the app puts the fixed-ratio converter in front of the engine when it is not
// 44.1 kHz); a buffer-size change is followed too (the callback simply gets the new frame count; periods longer than
// kMaxChunk are cut); a sample-rate change while running or the server going away marks the device lost; JACK's xrun
// callback is counted.
//
// The optional MIDI ports midi_in / midi_out (JackMidiPorts) are served inside the same process callback.
#pragma once

#include "hal/Audio.h"
#include "platform/linux/audio/JackApi.h"

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace platform::linux_desktop
{
class JackMidiPorts;

struct JackOptions
{
    std::string clientName = "livesp16";
    bool autoConnect = true; // MAIN → the first two physical playback ports, in_1/in_2 ← the first two captures
    bool midi = false;       // register midi_in / midi_out
};

// The logical port names (pure; tested).
std::string jackOutputName(int channel);
std::string jackInputName(int channel);

// The server as a device entry, when one runs (a short-lived probe client). Nothing without a server.
std::optional<hal::AudioDeviceInfo> probeJack(const jack::JackApi& api, const std::string& clientName = "livesp16");

class JackAudioDevice final : public hal::AudioDevice
{
public:
    static constexpr int kMaxChannels = 32;
    static constexpr int kDefaultOutputs = 8;
    static constexpr int kDefaultInputs = 2;
    static constexpr int kMaxChunk = 2048;

    // `api` must outlive the device. The request's rate and period are JACK's business and ignored.
    static base::Result<std::unique_ptr<JackAudioDevice>> open(const jack::JackApi& api, const hal::AudioRequest& request,
                                                              const JackOptions& options = {});
    ~JackAudioDevice() override;
    JackAudioDevice(const JackAudioDevice&) = delete;
    JackAudioDevice& operator= (const JackAudioDevice&) = delete;

    const hal::AudioDeviceInfo& info() const noexcept override { return info_; }
    const hal::AudioFormat& format() const noexcept override { return format_; }
    std::span<const hal::ChannelInfo> inputs() const noexcept override { return inputNames_; }
    std::span<const hal::ChannelInfo> outputs() const noexcept override { return outputNames_; }
    base::Result<void> start(hal::AudioCallback& callback) override;
    void stop() override;
    hal::AudioStats stats() const noexcept override;
    float takeLoad() noexcept override { return load_.take(); }
    bool lost() const noexcept override { return lost_.load(std::memory_order_relaxed); }

    // The server's current buffer size (follows the buffer-size callback).
    int bufferFrames() const noexcept { return bufferFrames_.load(std::memory_order_relaxed); }
    // The MIDI ports, when opened with options.midi (null otherwise); shared with the hal::MidiPort that serves them.
    std::shared_ptr<JackMidiPorts> midi() const noexcept { return midi_; }
    // The full JACK names of our ports ("livesp16:main_L").
    std::vector<std::string> portNames() const;

private:
    JackAudioDevice(const jack::JackApi& api, jack::client_t* client, JackOptions options);
    static int processThunk(jack::nframes_t frames, void* self) noexcept;
    static int bufferSizeThunk(jack::nframes_t frames, void* self) noexcept;
    static int sampleRateThunk(jack::nframes_t rate, void* self) noexcept;
    static int xrunThunk(void* self) noexcept;
    static void shutdownThunk(void* self) noexcept;
    void process(jack::nframes_t frames) noexcept;
    void connectPhysical();

    const jack::JackApi& api_;
    jack::client_t* client_;
    JackOptions options_;
    hal::AudioDeviceInfo info_;
    hal::AudioFormat format_;
    std::vector<hal::ChannelInfo> inputNames_, outputNames_;
    std::vector<jack::port_t*> inPorts_, outPorts_;
    std::vector<const float*> inPtr_;
    std::vector<float*> outPtr_;
    std::shared_ptr<JackMidiPorts> midi_;
    hal::AudioCallback* callback_ = nullptr;
    bool active_ = false;
    std::atomic<bool> lost_ {false};
    std::atomic<int> bufferFrames_ {0};
    std::atomic<std::uint64_t> periods_ {0}, xruns_ {0};
    hal::LoadMeter load_;
};
} // namespace platform::linux_desktop
