#include "platform/shared/audio/WavWriter.h"

#include <cerrno>
#include <cstring>

namespace platform::shared
{
namespace
{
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
} // namespace

WavWriter::~WavWriter() { (void) close(); }

bool WavWriter::writeHeader(std::uint32_t dataBytes)
{
    // Float data needs WAVE_FORMAT_IEEE_FLOAT (3) and an 18-byte fmt chunk with cbSize = 0 (plus a fact chunk is
    // optional and omitted; every reader we use accepts it).
    const bool isFloat = format_ == WavSampleFormat::Float32;
    const std::uint32_t fmtSize = isFloat ? 18 : 16;
    unsigned char h[46] {};
    std::memcpy(h, "RIFF", 4);
    put32(h + 4, 4 + (8 + fmtSize) + 8 + dataBytes);
    std::memcpy(h + 8, "WAVEfmt ", 8);
    put32(h + 16, fmtSize);
    put16(h + 20, isFloat ? 3 : 1);
    put16(h + 22, static_cast<std::uint32_t>(channels_));
    put32(h + 24, static_cast<std::uint32_t>(rate_));
    put32(h + 28, static_cast<std::uint32_t>(rate_ * bytesPerFrame()));
    put16(h + 32, static_cast<std::uint32_t>(bytesPerFrame()));
    put16(h + 34, isFloat ? 32 : 16);
    std::size_t n = 36;
    if (isFloat)
        n += 2; // cbSize = 0
    std::memcpy(h + n, "data", 4);
    put32(h + n + 4, dataBytes);
    n += 8;
    return std::fwrite(h, 1, n, file_) == n;
}

base::Result<void> WavWriter::open(const std::string& path, int rate, int channels, WavSampleFormat format)
{
    (void) close();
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
    // WAV is little-endian like every target (base/Compiler.h checks), so the samples go out as they are.
    const auto n = std::fwrite(samples.data(), sizeof(std::int16_t), samples.size(), file_);
    dataBytes_ += n * sizeof(std::int16_t);
    failed_ = n != samples.size();
    return ! failed_;
}

bool WavWriter::write(std::span<const float> samples)
{
    if (file_ == nullptr || format_ != WavSampleFormat::Float32 || failed_)
        return false;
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
        ok = writeHeader(static_cast<std::uint32_t>(dataBytes_ > 0xFFFFFFF0u ? 0xFFFFFFF0u : dataBytes_)) && ok;
    ok = std::fclose(file_) == 0 && ok;
    file_ = nullptr;
    if (! ok)
        return base::Result<void>::failure("Writing the audio file failed", path_);
    return {};
}
} // namespace platform::shared
