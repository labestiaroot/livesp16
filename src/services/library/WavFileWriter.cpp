// Crash-safe H-1 WAV writer for dsp::SampleBuffer (WavFileWriter.h).
#include "services/library/WavFileWriter.h"

#include "base/os/File.h"
#include "base/os/Process.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <system_error>
#include <vector>

namespace services::library
{
namespace fs = std::filesystem;

namespace
{
constexpr std::uint32_t kFmtSizePcm = 16;
constexpr std::uint32_t kFmtSizeFloat = 18;
constexpr std::uint32_t kBits16 = 16;
constexpr std::uint32_t kBits24 = 24;
constexpr std::uint32_t kBits32 = 32;
constexpr std::int64_t kMinS16 = -32768;
constexpr std::int64_t kMaxS16 = 32767;
constexpr std::int64_t kMinS24 = -8388608;
constexpr std::int64_t kMaxS24 = 8388607;
constexpr std::int64_t kMinS32 = -2147483648LL;
constexpr std::int64_t kMaxS32 = 2147483647LL;
constexpr std::size_t kChunkFrames = 2048;

void put16(unsigned char* p, std::uint32_t v) noexcept
{
    p[0] = static_cast<unsigned char>(v & 0xFFu);
    p[1] = static_cast<unsigned char>((v >> 8) & 0xFFu);
}

void put32(unsigned char* p, std::uint32_t v) noexcept
{
    for (int i = 0; i < 4; ++i)
        p[i] = static_cast<unsigned char>((v >> (8 * i)) & 0xFFu);
}

void putFourCC(unsigned char* p, char a, char b, char c, char d) noexcept
{
    p[0] = static_cast<unsigned char>(a);
    p[1] = static_cast<unsigned char>(b);
    p[2] = static_cast<unsigned char>(c);
    p[3] = static_cast<unsigned char>(d);
}

std::string uniqueTmpSuffix()
{
    std::random_device rd;
    char hex[9];
    std::snprintf(hex, sizeof hex, "%08x", static_cast<unsigned>(rd()));
    return ".tmp-" + std::to_string(base::os::processId()) + "-" + hex;
}

int bytesPerSampleFor(WavBitDepth fmt) noexcept
{
    switch (fmt)
    {
    case WavBitDepth::Pcm16:
        return 2;
    case WavBitDepth::Pcm24:
        return 3;
    case WavBitDepth::Pcm32:
    case WavBitDepth::Float32:
        return 4;
    }
    return 0;
}

bool validBuffer(const dsp::SampleBuffer& b) noexcept
{
    if (b.frames <= 0 || b.channels < 1 || b.channels > 2)
        return false;
    if (b.isInt16())
        return b.ch16[0] != nullptr && (b.channels == 1 || b.ch16[1] != nullptr);
    return b.ch[0] != nullptr && (b.channels == 1 || b.ch[1] != nullptr);
}
} // namespace

base::Result<void> writeSampleBufferWavAtomic(const fs::path& target, const dsp::SampleBuffer& buffer,
                                              WavBitDepth format, std::int64_t startFrame, std::int64_t lengthFrames)
{
    if (target.empty() || ! validBuffer(buffer))
        return base::Result<void>::failure("Invalid sample buffer or target", target.string());

    const std::int64_t s = std::clamp<std::int64_t>(startFrame, 0, buffer.frames);
    const std::int64_t len = lengthFrames < 0 ? (buffer.frames - s) : std::clamp<std::int64_t>(lengthFrames, 0, buffer.frames - s);
    if (len <= 0)
        return base::Result<void>::failure("Empty sample range", target.string());

    const int channels = buffer.channels;
    const int rate = static_cast<int>(std::llround(std::isfinite(buffer.sampleRate) && buffer.sampleRate > 0.0
                                                       ? buffer.sampleRate
                                                       : 44100.0));
    const int bps = bytesPerSampleFor(format);
    const std::uint64_t frameBytes = static_cast<std::uint64_t>(bps * channels);
    const std::uint64_t totalDataBytes = static_cast<std::uint64_t>(len) * frameBytes;
    if (rate <= 0 || totalDataBytes > 0xFFFFFF00ULL)
        return base::Result<void>::failure("WAV size or sample rate out of range", target.string());

    const fs::path parent = target.parent_path().empty() ? fs::path(".") : target.parent_path();
    std::error_code ec;
    fs::create_directories(parent, ec);
    if (ec)
        return base::Result<void>::failure("Cannot create folder for WAV", parent.string() + ": " + ec.message());

    const fs::path tmp = parent / (target.filename().string() + uniqueTmpSuffix());
    auto removeTmp = [&]() {
        std::error_code rmEc;
        fs::remove(tmp, rmEc);
    };

    std::FILE* f = std::fopen(tmp.string().c_str(), "wb");
    if (f == nullptr)
        return base::Result<void>::failure("Cannot create temporary WAV", tmp.string() + ": " + std::strerror(errno));

    const bool isFloat = format == WavBitDepth::Float32;
    const std::uint32_t fmtSize = isFloat ? kFmtSizeFloat : kFmtSizePcm;
    const std::uint32_t bitsPerSample =
        format == WavBitDepth::Pcm16 ? kBits16 : (format == WavBitDepth::Pcm24 ? kBits24 : kBits32);
    const auto dataBytes32 = static_cast<std::uint32_t>(totalDataBytes);

    unsigned char h[46] {};
    putFourCC(h, 'R', 'I', 'F', 'F');
    put32(h + 4, 4 + (8 + fmtSize) + 8 + dataBytes32);
    putFourCC(h + 8, 'W', 'A', 'V', 'E');
    putFourCC(h + 12, 'f', 'm', 't', ' ');
    put32(h + 16, fmtSize);
    put16(h + 20, isFloat ? 3 : 1);
    put16(h + 22, static_cast<std::uint32_t>(channels));
    put32(h + 24, static_cast<std::uint32_t>(rate));
    put32(h + 28, static_cast<std::uint32_t>(rate) * static_cast<std::uint32_t>(frameBytes));
    put16(h + 32, static_cast<std::uint32_t>(frameBytes));
    put16(h + 34, bitsPerSample);
    std::size_t hdrLen = 36;
    if (isFloat)
        hdrLen += 2;
    putFourCC(h + hdrLen, 'd', 'a', 't', 'a');
    put32(h + hdrLen + 4, dataBytes32);
    hdrLen += 8;

    bool ok = std::fwrite(h, 1, hdrLen, f) == hdrLen;
    std::vector<unsigned char> chunk(kChunkFrames * static_cast<std::size_t>(frameBytes));

    for (std::int64_t done = 0; ok && done < len; done += static_cast<std::int64_t>(kChunkFrames))
    {
        const std::size_t n = static_cast<std::size_t>(std::min<std::int64_t>(kChunkFrames, len - done));
        unsigned char* p = chunk.data();
        for (std::size_t i = 0; i < n; ++i)
        {
            const std::int64_t frameIdx = s + done + static_cast<std::int64_t>(i);
            for (int c = 0; c < channels; ++c)
            {
                if (format == WavBitDepth::Pcm16)
                {
                    std::int16_t v = 0;
                    if (buffer.isInt16())
                        v = buffer.ch16[c][frameIdx];
                    else
                    {
                        const float raw = buffer.ch[c][frameIdx];
                        const float fv = std::isfinite(raw) ? std::clamp(raw, -1.0f, 1.0f) : 0.0f;
                        const double scaled = static_cast<double>(fv) * 32768.0;
                        v = static_cast<std::int16_t>(std::clamp<long long>(std::llround(scaled), kMinS16, kMaxS16));
                    }
                    put16(p, static_cast<std::uint16_t>(v));
                    p += 2;
                }
                else if (format == WavBitDepth::Pcm24)
                {
                    const float raw = buffer.sampleAt(c, frameIdx);
                    const float fv = std::isfinite(raw) ? std::clamp(raw, -1.0f, 1.0f) : 0.0f;
                    const double scaled = static_cast<double>(fv) * 8388608.0;
                    const auto v =
                        static_cast<std::int32_t>(std::clamp<long long>(std::llround(scaled), kMinS24, kMaxS24));
                    const auto u = static_cast<std::uint32_t>(v);
                    p[0] = static_cast<unsigned char>(u & 0xFFu);
                    p[1] = static_cast<unsigned char>((u >> 8) & 0xFFu);
                    p[2] = static_cast<unsigned char>((u >> 16) & 0xFFu);
                    p += 3;
                }
                else if (format == WavBitDepth::Pcm32)
                {
                    const float raw = buffer.sampleAt(c, frameIdx);
                    const float fv = std::isfinite(raw) ? std::clamp(raw, -1.0f, 1.0f) : 0.0f;
                    const double scaled = static_cast<double>(fv) * 2147483648.0;
                    const auto v =
                        static_cast<std::int32_t>(std::clamp<long long>(std::llround(scaled), kMinS32, kMaxS32));
                    put32(p, static_cast<std::uint32_t>(v));
                    p += 4;
                }
                else
                {
                    const float fv = buffer.sampleAt(c, frameIdx);
                    const float finite = std::isfinite(fv) ? fv : 0.0f;
                    std::uint32_t u = 0;
                    std::memcpy(&u, &finite, 4);
                    put32(p, u);
                    p += 4;
                }
            }
        }
        const std::size_t bytes = n * static_cast<std::size_t>(frameBytes);
        ok = std::fwrite(chunk.data(), 1, bytes, f) == bytes;
    }

    ok = ok && base::os::syncStdioFile(f);
    ok = (std::fclose(f) == 0) && ok;
    if (! ok)
    {
        removeTmp();
        return base::Result<void>::failure("Writing WAV file failed", target.string());
    }

    if (auto r = base::os::replaceFile(tmp.string(), target.string()); ! r)
    {
        removeTmp();
        return r.error();
    }
    if (auto r = base::os::syncDirectory(parent.string()); ! r)
        return r.error();
    return {};
}
} // namespace services::library
