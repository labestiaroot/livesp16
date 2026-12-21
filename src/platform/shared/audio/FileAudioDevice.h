// The file device: renders in real time into a WAV file instead of a sound card — what automated checks listen to.
// Selected by the device id "file:<path.wav>".
//
// The period thread converts each period to interleaved 16-bit (or float) frames into a pre-allocated lock-free ring;
// a writer thread (role Recorder) streams the ring to the file. A full ring (the disk fell behind) drops that period
// and counts an xrun. stop() drains the ring and patches the RIFF sizes.
#pragma once

#include "base/os/Thread.h"
#include "platform/shared/audio/PacedAudioDevice.h"
#include "platform/shared/audio/WavWriter.h"

#include <atomic>
#include <string>
#include <vector>

namespace platform::shared
{
class FileAudioDevice final : public PacedAudioDevice
{
public:
    FileAudioDevice(std::string path, hal::AudioFormat format, const base::threads::ThreadMap& map,
                    WavSampleFormat sampleFormat = WavSampleFormat::Pcm16, double ringSeconds = 1.0);
    ~FileAudioDevice() override;

    static hal::AudioDeviceInfo describe(const std::string& path = {});
    std::uint64_t framesWritten() const noexcept { return written_.load(std::memory_order_relaxed); }
    bool writeFailed() const noexcept { return writeFailed_.load(std::memory_order_relaxed); }

protected:
    base::Result<void> opened() override;
    void closed() override;
    void deliver(const PlanarBuffers& buffers) noexcept override;

private:
    void runWriter() noexcept;
    std::size_t drain();

    std::string path_;
    WavSampleFormat sampleFormat_;
    double ringSeconds_;
    const base::threads::ThreadMap& map_;
    WavWriter writer_;
    std::vector<float> ring_; // ringFrames_ interleaved frames (converted to 16 bit by the writer)
    std::vector<float> chunk_;
    std::size_t ringFrames_ = 0;
    alignas(64) std::atomic<std::uint64_t> head_ {0}; // frames produced (period thread)
    alignas(64) std::atomic<std::uint64_t> tail_ {0}; // frames consumed (writer thread)
    std::vector<std::int16_t> pcm_;
    base::os::Thread writerThread_;
    std::atomic<bool> quitWriter_ {false};
    std::atomic<bool> writeFailed_{false};
    std::atomic<std::uint64_t> written_ {0};
};
} // namespace platform::shared
