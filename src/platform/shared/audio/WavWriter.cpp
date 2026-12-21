#include "platform/shared/audio/WavWriter.h"

#include "base/os/File.h"
#include "base/os/Process.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <random>
#include <string_view>
#include <system_error>

namespace platform::shared
{
namespace fs = std::filesystem;

namespace
{
constexpr std::uint32_t kFmtSizePcm = 16;
constexpr std::uint32_t kFmtSizeFloat = 18;
constexpr std::uint32_t kBits16 = 16;
constexpr std::uint32_t kBits24 = 24;
constexpr std::uint32_t kBits32 = 32;
constexpr std::int32_t kMinS24 = -8388608;
constexpr std::int32_t kMaxS24 = 8388607;
constexpr std::size_t kPackChunkSamples = 2048;
constexpr std::uint32_t kMaxRiffDataBytes = 0xFFFFFFF0u - 46u;

void put16(unsigned char* p, std::uint32_t v) noexcept
{
    p[0] = static_cast<unsigned char>(v & 0xFF);
    p[1] = static_cast<unsigned char>((v >> 8) & 0xFF);
}
void put32(unsigned char* p, std::uint32_t v) noexcept
{
    for (int i = 0; i < 4; ++i)
        p[i] = static_cast<unsigned char>((v >> (8 * i)) & 0xFF);
}
void putTag(unsigned char* p, std::string_view tag) noexcept
{
    for (std::size_t i = 0; i < tag.size(); ++i)
        p[i] = static_cast<unsigned char>(tag[i]);
}

std::string uniqueTmpSuffix()
{
    std::random_device rd;
    char hex[9];
    std::snprintf(hex, sizeof hex, "%08x", static_cast<unsigned>(rd()));
    return ".tmp-" + std::to_string(base::os::processId()) + "-" + hex;
}
} // namespace

WavWriter::~WavWriter() { (void) close(); }

bool WavWriter::writeHeader(std::uint32_t dataBytes)
{
    // Float data needs WAVE_FORMAT_IEEE_FLOAT (3) and an 18-byte fmt chunk with cbSize = 0 (plus a fact chunk is
    // optional and omitted; every reader we use accepts it).
    const bool isFloat = format_ == WavSampleFormat::Float32;
    const std::uint32_t fmtSize = isFloat ? kFmtSizeFloat : kFmtSizePcm;
    const std::uint32_t bitsPerSample =
        format_ == WavSampleFormat::Pcm16 ? kBits16 : (format_ == WavSampleFormat::Pcm24 ? kBits24 : kBits32);
    const std::uint32_t clampedData = std::min(dataBytes, kMaxRiffDataBytes);
    const std::uint64_t byteRate = static_cast<std::uint64_t>(rate_) * static_cast<std::uint64_t>(bytesPerFrame());
    unsigned char h[46] {};
    putTag(h, "RIFF");
    put32(h + 4, 4 + (8 + fmtSize) + 8 + clampedData);
    putTag(h + 8, "WAVEfmt ");
    put32(h + 16, fmtSize);
    put16(h + 20, isFloat ? 3 : 1);
    put16(h + 22, static_cast<std::uint32_t>(channels_));
    put32(h + 24, static_cast<std::uint32_t>(rate_));
    put32(h + 28, static_cast<std::uint32_t>(std::min<std::uint64_t>(byteRate, 0xFFFFFFFFULL)));
    put16(h + 32, static_cast<std::uint32_t>(bytesPerFrame()));
    put16(h + 34, bitsPerSample);
    std::size_t n = 36;
    if (isFloat)
        n += 2; // cbSize = 0
    putTag(h + n, "data");
    put32(h + n + 4, clampedData);
    n += 8;
    return std::fwrite(h, 1, n, file_) == n;
}

base::Result<void> WavWriter::open(const std::string& path, int rate, int channels, WavSampleFormat format)
{
    (void) close();
    const int bps = bytesPerSample(format);
    if (rate <= 0 || channels < 1 || bps == 0 || channels > (0xFFFF / bps))
        return base::Result<void>::failure("Invalid audio format", path);
    file_ = std::fopen(path.c_str(), "wb");
    if (file_ == nullptr)
        return base::Result<void>::failure("Cannot create the audio file", path + ": " + std::strerror(errno));
    path_ = path;
    rate_ = rate;
    channels_ = channels;
    format_ = format;
    dataBytes_ = 0;
    failed_ = false;
    if (! writeHeader(0xFFFFFFFFu - 64)) // "unknown length" until close() patches it
    {
        std::fclose(file_);
        file_ = nullptr;
        return base::Result<void>::failure("Cannot write the audio file", path);
    }
    return {};
}

bool WavWriter::write(std::span<const std::int16_t> samples)
{
    if (file_ == nullptr || format_ != WavSampleFormat::Pcm16 || failed_)
        return false;
    if (samples.empty())
        return true;
    // WAV is little-endian like every target (base/Compiler.h checks), so the samples go out as they are.
    const auto n = std::fwrite(samples.data(), sizeof(std::int16_t), samples.size(), file_);
    dataBytes_ += n * sizeof(std::int16_t);
    failed_ = n != samples.size();
    return ! failed_;
}

bool WavWriter::write(std::span<const std::int32_t> samples)
{
    if (file_ == nullptr || (format_ != WavSampleFormat::Pcm24 && format_ != WavSampleFormat::Pcm32) || failed_)
        return false;
    if (samples.empty())
        return true;
    if (format_ == WavSampleFormat::Pcm32)
    {
        const auto n = std::fwrite(samples.data(), sizeof(std::int32_t), samples.size(), file_);
        dataBytes_ += n * sizeof(std::int32_t);
        failed_ = n != samples.size();
        return ! failed_;
    }

    std::array<unsigned char, kPackChunkSamples * 3> packed {};
    std::size_t at = 0;
    while (at < samples.size())
    {
        const std::size_t take = std::min<std::size_t>(kPackChunkSamples, samples.size() - at);
        for (std::size_t i = 0; i < take; ++i)
        {
            const std::int32_t clamped = std::clamp(samples[at + i], kMinS24, kMaxS24);
            const auto u = static_cast<std::uint32_t>(clamped);
            packed[i * 3 + 0] = static_cast<unsigned char>(u & 0xFFu);
            packed[i * 3 + 1] = static_cast<unsigned char>((u >> 8) & 0xFFu);
            packed[i * 3 + 2] = static_cast<unsigned char>((u >> 16) & 0xFFu);
        }
        const std::size_t bytes = take * 3;
        const std::size_t wrote = std::fwrite(packed.data(), 1, bytes, file_);
        dataBytes_ += wrote;
        if (wrote != bytes)
        {
            failed_ = true;
            return false;
        }
        at += take;
    }
    return true;
}

bool WavWriter::write(std::span<const float> samples)
{
    if (file_ == nullptr || format_ != WavSampleFormat::Float32 || failed_)
        return false;
    if (samples.empty())
        return true;
    const auto n = std::fwrite(samples.data(), sizeof(float), samples.size(), file_);
    dataBytes_ += n * sizeof(float);
    failed_ = n != samples.size();
    return ! failed_;
}

base::Result<void> WavWriter::close()
{
    if (file_ == nullptr)
        return {};
    bool ok = ! failed_;
    if (std::fseek(file_, 0, SEEK_SET) == 0) // not on a FIFO
        ok = writeHeader(static_cast<std::uint32_t>(dataBytes_ > kMaxRiffDataBytes ? kMaxRiffDataBytes : dataBytes_)) &&
             ok;
    ok = std::fclose(file_) == 0 && ok;
    file_ = nullptr;
    if (! ok)
        return base::Result<void>::failure("Writing the audio file failed", path_);
    return {};
}

base::Result<void> writeWavAtomic(const fs::path& target, int rate, int channels, WavSampleFormat format,
                                  const std::function<bool(WavWriter&)>& fill)
{
    if (target.empty() || ! fill)
        return base::Result<void>::failure("Invalid WAV target", target.string());

    const fs::path parent = target.parent_path().empty() ? fs::path(".") : target.parent_path();
    std::error_code ec;
    fs::create_directories(parent, ec);
    if (ec)
        return base::Result<void>::failure("Cannot create folder for audio file", parent.string() + ": " + ec.message());

    const fs::path tmp = parent / (target.filename().string() + uniqueTmpSuffix());
    auto cleanupTmp = [&]() {
        std::error_code rmEc;
        fs::remove(tmp, rmEc);
    };

    {
        WavWriter writer;
        if (auto r = writer.open(tmp.string(), rate, channels, format); ! r)
        {
            cleanupTmp();
            return r.error();
        }
        if (! fill(writer))
        {
            (void) writer.close();
            cleanupTmp();
            return base::Result<void>::failure("Writing the audio file failed", target.string());
        }
        if (auto r = writer.close(); ! r)
        {
            cleanupTmp();
            return r.error();
        }
    }

    if (auto r = base::os::syncFile(tmp.string()); ! r)
    {
        cleanupTmp();
        return r.error();
    }
    if (auto r = base::os::replaceFile(tmp.string(), target.string()); ! r)
    {
        cleanupTmp();
        return r.error();
    }
    if (auto r = base::os::syncDirectory(parent.string()); ! r)
        return r.error();
    return {};
}
} // namespace platform::shared
