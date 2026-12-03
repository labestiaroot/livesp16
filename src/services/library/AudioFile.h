// WAV and AIFF/AIFC headers and PCM conversion (LIB-020/021), ported from v1 services/library/AudioFile without JUCE:
// RIFF WAVE (PCM 8/16/24/32, IEEE float 32/64, WAVE_FORMAT_EXTENSIBLE), AIFF (PCM 8–32, big-endian) and AIFC
// (NONE/twos, sowt, fl32, fl64, in24, in32, raw).
//
// An own bounded parser: no read past what a chunk declares, no allocation from an untrusted size before it is checked
// against the file, at most kMaxChunks chunks visited (fuzzed: tests/unit/services/test_library_fuzz.cpp). Compressed
// or unknown codings (ADPCM, µ-law, DRM wrappers, RF64) are refused with a message.
//
// Bytes come through a ByteSource (a file, or memory in tests and for embedded data). Worker threads only.
#pragma once

#include "base/Result.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

namespace services::library
{
// Random-access bytes. read() returns how many bytes it copied (fewer at the end, 0 past it or on an I/O error).
class ByteSource
{
public:
    virtual ~ByteSource() = default;
    virtual std::int64_t size() const noexcept = 0;
    virtual std::size_t read(std::int64_t offset, void* dst, std::size_t n) noexcept = 0;
    virtual void releaseCache() noexcept {}
};

class MemorySource final : public ByteSource
{
public:
    explicit MemorySource(std::span<const std::byte> bytes) noexcept : bytes_(bytes) {}
    MemorySource(const void* data, std::size_t n) noexcept : bytes_(static_cast<const std::byte*>(data), n) {}
    std::int64_t size() const noexcept override { return static_cast<std::int64_t>(bytes_.size()); }
    std::size_t read(std::int64_t offset, void* dst, std::size_t n) noexcept override;

private:
    std::span<const std::byte> bytes_;
};

// A file opened read-only; the first kHeadBytes are read once at open (the headers of almost every WAV/AIFF), so a
// listing probe costs one open and one read.
enum class AccessHint : std::uint8_t
{
    Default,
    Sequential
};

class FileSource final : public ByteSource
{
public:
    using AccessHint = services::library::AccessHint;
    static constexpr std::size_t kHeadBytes = 4096;
    static base::Result<std::unique_ptr<FileSource>> open(const std::filesystem::path& file,
                                                          AccessHint hint = AccessHint::Default);

    ~FileSource() override;
    FileSource(const FileSource&) = delete;
    FileSource& operator= (const FileSource&) = delete;

    std::int64_t size() const noexcept override { return size_; }
    std::size_t read(std::int64_t offset, void* dst, std::size_t n) noexcept override;
    void releaseCache() noexcept override;

private:
    FileSource() = default;
#if defined(__unix__) || defined(__linux__) // lint-ok: POSIX native fd for O_NOATIME and pread
    int fd_ = -1;
#else
    std::ifstream in_;
#endif
    std::int64_t size_ = 0;
    std::size_t headLen_ = 0;
    unsigned char head_[kHeadBytes] {};
};

enum class AudioContainer : std::uint8_t
{
    Wav,
    Aiff,
    Flac
};

enum class PcmEncoding : std::uint8_t
{
    U8,
    S8,
    S16,
    S24,
    S32,
    F32,
    F64
};

struct AudioFileInfo
{
    AudioContainer container = AudioContainer::Wav;
    PcmEncoding encoding = PcmEncoding::S16;
    bool bigEndian = false;
    int channels = 0;
    double sampleRate = 0;
    int bitsPerSample = 0; // as stored (container bits)
    int bytesPerFrame = 0;
    std::int64_t frames = 0; // frames actually present in the file
    std::int64_t dataOffset = 0, dataBytes = 0;
    bool truncated = false;                         // the header promises more frames than the file holds
    std::optional<std::int64_t> loopStart, loopEnd; // first sustain/sample loop, source frames (WAV smpl, AIFF INST)

    double seconds() const noexcept { return sampleRate > 0 ? static_cast<double>(frames) / sampleRate : 0.0; }
};

inline constexpr int kMaxFileChannels = 64; // more is refused as damaged

// Header only (no sample data is read).
base::Result<AudioFileInfo> probeAudio(ByteSource& source);
base::Result<AudioFileInfo> probeAudioFile(const std::filesystem::path& file);

// The library's audio file names (LIB-010): .wav .wave .aif .aiff .aifc .flac, any case; never a hidden ".name".
bool isAudioFileName(std::string_view name) noexcept;

int bytesPerSample(PcmEncoding) noexcept;

// Converts `frames` interleaved frames of `srcChannels` channels at `src` into planar float (−1…1) at out[0..outCh):
// srcChannels ≤ 2 → copied channel by channel (outChannels == srcChannels); more → mixed down to stereo, out[0] =
// mean of the even-indexed channels, out[1] = mean of the odd-indexed ones (LIB-021, noted in the DecodeReport).
// Non-finite float samples (a damaged file) become 0; float samples beyond ±16 (+24 dB) are clamped there.
void convertPcm(const unsigned char* src, PcmEncoding, bool bigEndian, int srcChannels, std::int64_t frames,
                float* const* out, int outChannels) noexcept;
void convertPcm16(const unsigned char* src, PcmEncoding, bool bigEndian, int srcChannels, std::int64_t frames,
                  std::int16_t* const* out, int outChannels) noexcept;
} // namespace services::library
