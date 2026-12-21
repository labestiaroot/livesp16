#include "base/os/File.h"
#include "base/os/Process.h"
#include "base/os/Time.h"
#include "base/threads/ThreadMap.h"
#include "platform/shared/audio/FileAudioDevice.h"
#include "platform/shared/audio/PcmFormat.h"
#include "platform/shared/audio/WavWriter.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <csignal>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace platform::shared;

namespace
{
namespace fs = std::filesystem;

constexpr std::uint32_t kOpenPlaceholderDataBytes = 0xFFFFFFFFu - 64u;
constexpr std::size_t kPackChunkSamples = 2048u;

std::uint16_t readLe16(const std::vector<std::byte>& b, std::size_t at)
{
    REQUIRE(at + 2u <= b.size());
    std::uint16_t v = 0;
    std::memcpy(&v, b.data() + at, sizeof(v));
    return v;
}

std::uint32_t readLe32(const std::vector<std::byte>& b, std::size_t at)
{
    REQUIRE(at + 4u <= b.size());
    std::uint32_t v = 0;
    std::memcpy(&v, b.data() + at, sizeof(v));
    return v;
}

std::int16_t readLeS16(const std::vector<std::byte>& b, std::size_t at)
{
    REQUIRE(at + 2u <= b.size());
    std::int16_t v = 0;
    std::memcpy(&v, b.data() + at, sizeof(v));
    return v;
}

std::int32_t readLeS24(const std::vector<std::byte>& b, std::size_t at)
{
    REQUIRE(at + 3u <= b.size());
    const std::uint32_t raw = static_cast<std::uint32_t>(static_cast<std::uint8_t>(b[at])) |
                              (static_cast<std::uint32_t>(static_cast<std::uint8_t>(b[at + 1u])) << 8) |
                              (static_cast<std::uint32_t>(static_cast<std::uint8_t>(b[at + 2u])) << 16);
    return static_cast<std::int32_t>(raw << 8) >> 8;
}

std::int32_t readLeS32(const std::vector<std::byte>& b, std::size_t at)
{
    REQUIRE(at + 4u <= b.size());
    std::int32_t v = 0;
    std::memcpy(&v, b.data() + at, sizeof(v));
    return v;
}

float readLeF32(const std::vector<std::byte>& b, std::size_t at)
{
    REQUIRE(at + 4u <= b.size());
    float v = 0.0f;
    std::memcpy(&v, b.data() + at, sizeof(v));
    return v;
}

float makeF32(std::uint32_t bits)
{
    float v = 0.0f;
    static_assert(sizeof(v) == sizeof(bits));
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

std::uint32_t bitsF32(float v)
{
    std::uint32_t b = 0;
    static_assert(sizeof(v) == sizeof(b));
    std::memcpy(&b, &v, sizeof(b));
    return b;
}

std::string_view readTag(const std::vector<std::byte>& b, std::size_t at)
{
    REQUIRE(at + 4u <= b.size());
    return {reinterpret_cast<const char*>(b.data() + at), 4u};
}

void checkWavHeader(const std::vector<std::byte>& bytes, int rate, int channels, WavSampleFormat format,
                    std::uint32_t expectedDataBytes)
{
    const bool isFloat = format == WavSampleFormat::Float32;
    const std::uint32_t fmtSize = isFloat ? 18u : 16u;
    const std::uint16_t audioFormat = isFloat ? 3u : 1u;
    const std::uint16_t bits = format == WavSampleFormat::Pcm16 ? 16u : (format == WavSampleFormat::Pcm24 ? 24u : 32u);
    const std::uint16_t blockAlign = static_cast<std::uint16_t>(channels * static_cast<int>(bits / 8u));
    const std::uint64_t rawByteRate = static_cast<std::uint64_t>(rate) * static_cast<std::uint64_t>(blockAlign);
    const std::uint32_t expectedByteRate =
        static_cast<std::uint32_t>(std::min<std::uint64_t>(rawByteRate, 0xFFFFFFFFULL));
    const std::size_t headerSize = isFloat ? 46u : 44u;

    REQUIRE(bytes.size() >= headerSize);
    CHECK(readTag(bytes, 0u) == "RIFF");
    CHECK(readLe32(bytes, 4u) == 4u + (8u + fmtSize) + 8u + expectedDataBytes);
    CHECK(readTag(bytes, 8u) == "WAVE");
    CHECK(readTag(bytes, 12u) == "fmt ");
    CHECK(readLe32(bytes, 16u) == fmtSize);
    CHECK(readLe16(bytes, 20u) == audioFormat);
    CHECK(readLe16(bytes, 22u) == static_cast<std::uint16_t>(channels));
    CHECK(readLe32(bytes, 24u) == static_cast<std::uint32_t>(rate));
    CHECK(readLe32(bytes, 28u) == expectedByteRate);
    CHECK(readLe16(bytes, 32u) == blockAlign);
    CHECK(readLe16(bytes, 34u) == bits);
    if (isFloat)
    {
        CHECK(readLe16(bytes, 36u) == 0u); // cbSize = 0
        CHECK(readTag(bytes, 38u) == "data");
        CHECK(readLe32(bytes, 42u) == expectedDataBytes);
    }
    else
    {
        CHECK(readTag(bytes, 36u) == "data");
        CHECK(readLe32(bytes, 40u) == expectedDataBytes);
    }
}

class TempDir
{
public:
    explicit TempDir(std::string_view label)
    {
        static std::atomic<std::uint64_t> counter{0};
        std::random_device rd;
        const std::uint64_t seq = counter.fetch_add(1, std::memory_order_relaxed);
        path_ = fs::temp_directory_path() /
                ("cov5a_audio_" + std::string(label) + "_" + std::to_string(base::os::processId()) + "_" +
                 std::to_string(seq) + "_" + std::to_string(rd()));
        std::error_code ec;
        fs::remove_all(path_, ec);
        REQUIRE(fs::create_directories(path_, ec));
    }

    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    const fs::path& path() const noexcept { return path_; }

private:
    fs::path path_;
};

base::threads::ThreadMap normalMap()
{
    auto m = base::threads::desktopThreadMap();
    m.fitToLimit(0);
    return m;
}

hal::AudioFormat makeFormat(double rate, int periodFrames, int outputChannels)
{
    hal::AudioFormat f;
    f.rate = rate;
    f.periodFrames = periodFrames;
    f.outputChannels = outputChannels;
    return f;
}

struct PatternCallback final : hal::AudioCallback
{
    std::atomic<int> prepared{0};
    std::atomic<std::uint64_t> periods{0};
    std::atomic<int> stoppedCount{0};
    float level = 0.25f;

    void prepare(const hal::AudioFormat&) override { prepared.fetch_add(1, std::memory_order_relaxed); }

    void process(const hal::AudioIO& io) noexcept override
    {
        for (std::size_t c = 0; c < io.outputs.size(); ++c)
        {
            float* out = io.outputs[c];
            const float value = (c % 2u == 0u) ? level : -level;
            for (int i = 0; i < io.frames; ++i)
                out[i] = value;
        }
        periods.fetch_add(1, std::memory_order_relaxed);
    }

    void stopped() noexcept override { stoppedCount.fetch_add(1, std::memory_order_relaxed); }
};

void waitForPeriods(const PatternCallback& cb, std::uint64_t target)
{
    for (int i = 0; i < 400 && cb.periods.load(std::memory_order_relaxed) < target; ++i)
        base::os::sleepForNs(5'000'000);
    REQUIRE(cb.periods.load(std::memory_order_relaxed) >= target);
}

#if defined(__unix__) || defined(__APPLE__)
class ScopedFd
{
public:
    explicit ScopedFd(int fd = -1) noexcept : fd_(fd) {}
    ~ScopedFd() { reset(); }

    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;

    int get() const noexcept { return fd_; }

    void reset(int fd = -1) noexcept
    {
        if (fd_ >= 0)
            ::close(fd_);
        fd_ = fd;
    }

private:
    int fd_ = -1;
};

class ScopedIgnoreSigpipe
{
public:
    ScopedIgnoreSigpipe() noexcept
    {
        struct sigaction ignoreAction
        {
        };
        ignoreAction.sa_handler = SIG_IGN;
        sigemptyset(&ignoreAction.sa_mask);
        ignoreAction.sa_flags = 0;
        installed_ = (::sigaction(SIGPIPE, &ignoreAction, &previous_) == 0);
    }

    ~ScopedIgnoreSigpipe()
    {
        if (installed_)
            (void)::sigaction(SIGPIPE, &previous_, nullptr);
    }

    ScopedIgnoreSigpipe(const ScopedIgnoreSigpipe&) = delete;
    ScopedIgnoreSigpipe& operator=(const ScopedIgnoreSigpipe&) = delete;

    bool installed() const noexcept { return installed_; }

private:
    struct sigaction previous_
    {
    };
    bool installed_ = false;
};

void runWavWriterFifoFailure(const fs::path& fifo, WavSampleFormat format)
{
    REQUIRE(::mkfifo(fifo.c_str(), 0600) == 0);
    ScopedFd readFd(::open(fifo.c_str(), O_RDONLY | O_NONBLOCK));
    REQUIRE(readFd.get() >= 0);

    WavWriter w;
    REQUIRE(w.open(fifo.string(), 48000, 2, format).ok());
    REQUIRE(w.isOpen());
    readFd.reset(); // No readers left: next stdio flush hits EPIPE.

    bool writeOk = true;
    for (int iter = 0; iter < 64 && writeOk; ++iter)
    {
        if (format == WavSampleFormat::Pcm16)
        {
            std::vector<std::int16_t> samples(4096u, 1234);
            writeOk = w.write(std::span<const std::int16_t>(samples));
        }
        else if (format == WavSampleFormat::Pcm24 || format == WavSampleFormat::Pcm32)
        {
            std::vector<std::int32_t> samples(4096u, 0x010203);
            writeOk = w.write(std::span<const std::int32_t>(samples));
        }
        else
        {
            std::vector<float> samples(4096u, 0.25f);
            writeOk = w.write(std::span<const float>(samples));
        }
    }
    REQUIRE_FALSE(writeOk);

    // Subsequent writes remain latched in failure state.
    if (format == WavSampleFormat::Pcm16)
    {
        const std::array<std::int16_t, 2> tail{1, 2};
        CHECK_FALSE(w.write(std::span<const std::int16_t>(tail)));
    }
    else if (format == WavSampleFormat::Pcm24 || format == WavSampleFormat::Pcm32)
    {
        const std::array<std::int32_t, 2> tail{1, 2};
        CHECK_FALSE(w.write(std::span<const std::int32_t>(tail)));
    }
    else
    {
        const std::array<float, 2> tail{0.1f, -0.1f};
        CHECK_FALSE(w.write(std::span<const float>(tail)));
    }

    CHECK_FALSE(w.close().ok());
    CHECK_FALSE(w.isOpen());
    CHECK(w.close().ok()); // Idempotent after failed close.
}

void runFileAudioDeviceFifoLatch(const fs::path& fifo, WavSampleFormat format)
{
    REQUIRE(::mkfifo(fifo.c_str(), 0600) == 0);
    ScopedFd readFd(::open(fifo.c_str(), O_RDONLY | O_NONBLOCK));
    REQUIRE(readFd.get() >= 0);

    const auto map = normalMap();
    FileAudioDevice dev(fifo.string(), makeFormat(48000.0, 480, 2), map, format, 1.0);
    PatternCallback cb;
    CHECK_FALSE(dev.writeFailed());
    REQUIRE(dev.start(cb).ok());
    readFd.reset(); // Force EPIPE once stdio flushes.

    for (int i = 0; i < 400 && ! dev.writeFailed(); ++i)
        base::os::sleepForNs(10'000'000);
    REQUIRE(dev.writeFailed());

    const std::uint64_t latchedFrames = dev.framesWritten();
    const std::uint64_t latchedPeriods = cb.periods.load(std::memory_order_relaxed);
    for (int i = 0; i < 80 && cb.periods.load(std::memory_order_relaxed) < latchedPeriods + 5u; ++i)
        base::os::sleepForNs(5'000'000);
    CHECK(dev.writeFailed());
    CHECK(dev.framesWritten() == latchedFrames);
    CHECK(cb.periods.load(std::memory_order_relaxed) > latchedPeriods);

    dev.stop();
    CHECK(dev.writeFailed());
    CHECK(dev.framesWritten() == latchedFrames);

    // Reopen with an active non-blocking reader drained on the main thread (no extra thread, exception-safe).
    readFd.reset(::open(fifo.c_str(), O_RDONLY | O_NONBLOCK));
    REQUIRE(readFd.get() >= 0);
    PatternCallback cb2;
    REQUIRE(dev.start(cb2).ok());
    CHECK_FALSE(dev.writeFailed());

    std::array<char, 4096> drainBuf{};
    for (int i = 0; i < 200 && dev.framesWritten() == 0u; ++i)
    {
        while (::read(readFd.get(), drainBuf.data(), drainBuf.size()) > 0)
        {
        }
        base::os::sleepForNs(5'000'000);
    }
    CHECK_FALSE(dev.writeFailed());
    CHECK(dev.framesWritten() > 0u);
    dev.stop();
    readFd.reset();
}
#endif
} // namespace

TEST_CASE("PcmFormat metadata and scalar special values (NaN, Inf, subnormals, signed zero, bounds)",
          "[platform][pcm][cov5a]")
{
    CHECK(pcmBytes(PcmFormat::S16) == 2u);
    CHECK(pcmBytes(PcmFormat::S24) == 4u);
    CHECK(pcmBytes(PcmFormat::S32) == 4u);
    CHECK(std::string_view(pcmName(PcmFormat::S16)) == "S16_LE");
    CHECK(std::string_view(pcmName(PcmFormat::S24)) == "S24_LE");
    CHECK(std::string_view(pcmName(PcmFormat::S32)) == "S32_LE");

    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float qnanNeg = makeF32(bitsF32(qnan) ^ 0x80000000u);
    const float snan = std::numeric_limits<float>::signaling_NaN();
    const float posInf = std::numeric_limits<float>::infinity();
    const float negInf = -posInf;
    const float denorm = std::numeric_limits<float>::denorm_min();
    const float fltMax = std::numeric_limits<float>::max();

    // S16 extremes, special values, and rounding boundaries.
    CHECK(toS16(qnan) == 0);
    CHECK(toS16(qnanNeg) == 0);
    CHECK(toS16(snan) == 0);
    CHECK(toS16(posInf) == 32767);
    CHECK(toS16(negInf) == -32767);
    CHECK(toS16(denorm) == 0);
    CHECK(toS16(-denorm) == 0);
    CHECK(toS16(0.0f) == 0);
    CHECK(toS16(-0.0f) == 0);
    CHECK(toS16(1.0f) == 32767);
    CHECK(toS16(-1.0f) == -32767);
    CHECK(toS16(1.5f) == 32767);
    CHECK(toS16(-1.5f) == -32767);
    CHECK(toS16(1.0e10f) == 32767);
    CHECK(toS16(-1.0e10f) == -32767);
    CHECK(toS16(fltMax) == 32767);
    CHECK(toS16(-fltMax) == -32767);
    CHECK(toS16(0.4f / 32767.0f) == 0);
    CHECK(toS16(-0.4f / 32767.0f) == 0);
    CHECK(toS16(0.5f / 32767.0f) == 1);
    CHECK(toS16(-0.5f / 32767.0f) == -1);
    CHECK(toS16(1.0f / 32767.0f) == 1);
    CHECK(toS16(-1.0f / 32767.0f) == -1);
    CHECK(toS16(0.5f) == 16384);
    CHECK(toS16(-0.5f) == -16384);

    // S24 extremes, special values, and rounding boundaries.
    CHECK(toS24(qnan) == 0);
    CHECK(toS24(qnanNeg) == 0);
    CHECK(toS24(snan) == 0);
    CHECK(toS24(posInf) == 8388607);
    CHECK(toS24(negInf) == -8388607);
    CHECK(toS24(denorm) == 0);
    CHECK(toS24(-denorm) == 0);
    CHECK(toS24(0.0f) == 0);
    CHECK(toS24(-0.0f) == 0);
    CHECK(toS24(1.0f) == 8388607);
    CHECK(toS24(-1.0f) == -8388607);
    CHECK(toS24(1.5f) == 8388607);
    CHECK(toS24(-1.5f) == -8388607);
    CHECK(toS24(1.0e10f) == 8388607);
    CHECK(toS24(-1.0e10f) == -8388607);
    CHECK(toS24(fltMax) == 8388607);
    CHECK(toS24(-fltMax) == -8388607);
    CHECK(toS24(0.4f / 8388607.0f) == 0);
    CHECK(toS24(-0.4f / 8388607.0f) == 0);
    CHECK(toS24(0.5f / 8388607.0f) == 1);
    CHECK(toS24(-0.5f / 8388607.0f) == -1);
    CHECK(toS24(1.0f / 8388607.0f) == 1);
    CHECK(toS24(-1.0f / 8388607.0f) == -1);
    CHECK(toS24(0.5f) == 4194304);
    CHECK(toS24(-0.5f) == -4194304);

    // S32 extremes, special values, and rounding boundaries (truncation toward zero).
    CHECK(toS32(qnan) == 0);
    CHECK(toS32(qnanNeg) == 0);
    CHECK(toS32(snan) == 0);
    CHECK(toS32(posInf) == 2147483520);
    CHECK(toS32(negInf) == -2147483520);
    CHECK(toS32(denorm) == 0);
    CHECK(toS32(-denorm) == 0);
    CHECK(toS32(0.0f) == 0);
    CHECK(toS32(-0.0f) == 0);
    CHECK(toS32(1.0f) == 2147483520);
    CHECK(toS32(-1.0f) == -2147483520);
    CHECK(toS32(1.5f) == 2147483520);
    CHECK(toS32(-1.5f) == -2147483520);
    CHECK(toS32(1.0e10f) == 2147483520);
    CHECK(toS32(-1.0e10f) == -2147483520);
    CHECK(toS32(fltMax) == 2147483520);
    CHECK(toS32(-fltMax) == -2147483520);
    CHECK(toS32(0.4f / 2147483520.0f) == 0);
    CHECK(toS32(0.5f / 2147483520.0f) == 0);
    CHECK(toS32(1.0f / 2147483520.0f) == 1);
    CHECK(toS32(-0.4f / 2147483520.0f) == 0);
    CHECK(toS32(-0.5f / 2147483520.0f) == 0);
    CHECK(toS32(-1.0f / 2147483520.0f) == -1);
    CHECK(toS32(0.5f) == 1073741760);
    CHECK(toS32(-0.5f) == -1073741760);
}

TEST_CASE("PcmFormat unpackers, padding-byte masking, symmetry, and round-trip bounds", "[platform][pcm][cov5a]")
{
    CHECK(fromS16(0) == 0.0f);
    CHECK(fromS16(-32768) == -1.0f);
    CHECK(fromS16(32767) == Catch::Approx(32767.0f / 32768.0f).margin(1e-7f));
    CHECK(fromS16(-32767) == Catch::Approx(-32767.0f / 32768.0f).margin(1e-7f));

    // Top padding byte must always be ignored for S24_LE.
    CHECK(fromS24(0x00000000) == 0.0f);
    CHECK(fromS24(static_cast<std::int32_t>(0xFF000000u)) == 0.0f);
    CHECK(fromS24(static_cast<std::int32_t>(0x007FFFFFu)) == Catch::Approx(8388607.0f / 8388608.0f).margin(1e-7f));
    CHECK(fromS24(static_cast<std::int32_t>(0xAB7FFFFFu)) == fromS24(0x007FFFFF));
    CHECK(fromS24(static_cast<std::int32_t>(0x00800000u)) == -1.0f);
    CHECK(fromS24(static_cast<std::int32_t>(0x55800000u)) == -1.0f);
    CHECK(fromS24(static_cast<std::int32_t>(0xFF800000u)) == -1.0f);
    CHECK(fromS24(static_cast<std::int32_t>(0x00FFFFFFu)) == Catch::Approx(-1.0f / 8388608.0f).margin(1e-7f));
    CHECK(fromS24(static_cast<std::int32_t>(0xFFFFFFFFu)) == fromS24(0x00FFFFFF));

    CHECK(fromS32(0) == 0.0f);
    CHECK(fromS32(std::numeric_limits<std::int32_t>::min()) == -1.0f);
    CHECK(fromS32(-2147483520) == Catch::Approx(-2147483520.0f / 2147483648.0f).margin(1e-7f));
    CHECK(fromS32(2147483520) == Catch::Approx(2147483520.0f / 2147483648.0f).margin(1e-7f));
    CHECK(fromS32(std::numeric_limits<std::int32_t>::max()) == Catch::Approx(1.0f).margin(1e-7f));

    // Exhaustive S16 int -> float -> int round-trip bound (max 1 LSB; -32768 clamps to -32767).
    CHECK(toS16(fromS16(-32768)) == -32767);
    float prevF = -2.0f;
    for (int v = -32768; v <= 32767; ++v)
    {
        const auto sample = static_cast<std::int16_t>(v);
        const float f = fromS16(sample);
        const int rt = static_cast<int>(toS16(f));
        REQUIRE(std::abs(rt - v) <= 1);
        if (v > -32768)
        {
            REQUIRE(f >= prevF);
            REQUIRE(fromS16(static_cast<std::int16_t>(-v)) == -f);
        }
        prevF = f;
    }

    // Odd symmetry, monotonicity, and float -> int -> float round-trip error across [-1, 1].
    std::int16_t prev16 = -32767;
    std::int32_t prev24 = -8388607;
    std::int32_t prev32 = -2147483520;
    for (int i = -1000; i <= 1000; ++i)
    {
        const float x = static_cast<float>(i) / 1000.0f;
        const std::int16_t s16 = toS16(x);
        const std::int32_t s24 = toS24(x);
        const std::int32_t s32 = toS32(x);
        REQUIRE(s16 == -toS16(-x));
        REQUIRE(s24 == -toS24(-x));
        REQUIRE(s32 == -toS32(-x));
        REQUIRE(s16 >= prev16);
        REQUIRE(s24 >= prev24);
        REQUIRE(s32 >= prev32);
        prev16 = s16;
        prev24 = s24;
        prev32 = s32;
        REQUIRE(std::fabs(fromS16(s16) - x) <= (2.0f / 32768.0f));
        REQUIRE(std::fabs(fromS24(s24) - x) <= (1.0f / 8388607.0f) + 1e-6f);
        REQUIRE(std::fabs(fromS32(s32) - x) <= 1e-6f);
    }
}

TEST_CASE("PcmFormat interleave and deinterleave handle slices, extremes, and zero frames", "[platform][pcm][cov5a]")
{
    constexpr unsigned kChannels = 4u;
    constexpr unsigned kFirst = 1u;
    constexpr unsigned kCount = 2u;
    constexpr unsigned kFrames = 8u;

    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float posInf = std::numeric_limits<float>::infinity();
    const float negInf = -posInf;
    const float denorm = std::numeric_limits<float>::denorm_min();

    const std::array<float, kFrames> ch0{0.0f, -0.0f, 0.5f, -0.5f, 1.0f, -1.0f, 1.5f, -1.5f};
    const std::array<float, kFrames> ch1{qnan, posInf, negInf, denorm, -denorm, 0.25f, -0.25f, 1.0e10f};
    const std::array<const float*, kCount> srcPlanar{ch0.data(), ch1.data()};

    std::array<float, kFrames> out0{};
    std::array<float, kFrames> out1{};
    std::array<float*, kCount> dstPlanar{out0.data(), out1.data()};

    // S16 slice interleave / deinterleave preserves untouched channels.
    {
        constexpr std::int16_t kSentinel = 0x1234;
        std::array<std::int16_t, kFrames * kChannels> interleaved{};
        interleaved.fill(kSentinel);
        interleave(srcPlanar.data(), kCount, interleaved.data(), PcmFormat::S16, kChannels, kFirst, kFrames);
        for (unsigned i = 0u; i < kFrames; ++i)
        {
            CHECK(interleaved[i * kChannels + 0u] == kSentinel);
            CHECK(interleaved[i * kChannels + 1u] == toS16(ch0[i]));
            CHECK(interleaved[i * kChannels + 2u] == toS16(ch1[i]));
            CHECK(interleaved[i * kChannels + 3u] == kSentinel);
        }
        deinterleave(interleaved.data(), PcmFormat::S16, kChannels, kFirst, kCount, dstPlanar.data(), kFrames);
        for (unsigned i = 0u; i < kFrames; ++i)
        {
            CHECK(out0[i] == fromS16(toS16(ch0[i])));
            CHECK(out1[i] == fromS16(toS16(ch1[i])));
        }
    }

    // S24 slice interleave / deinterleave preserves untouched channels and ignores dirty top padding bytes.
    {
        constexpr std::int32_t kSentinel = 0x012345;
        std::array<std::int32_t, kFrames * kChannels> interleaved{};
        interleaved.fill(kSentinel);
        interleave(srcPlanar.data(), kCount, interleaved.data(), PcmFormat::S24, kChannels, kFirst, kFrames);
        for (unsigned i = 0u; i < kFrames; ++i)
        {
            CHECK(interleaved[i * kChannels + 0u] == kSentinel);
            CHECK(interleaved[i * kChannels + 1u] == toS24(ch0[i]));
            CHECK(interleaved[i * kChannels + 2u] == toS24(ch1[i]));
            CHECK(interleaved[i * kChannels + 3u] == kSentinel);
            interleaved[i * kChannels + 1u] = static_cast<std::int32_t>(
                (static_cast<std::uint32_t>(interleaved[i * kChannels + 1u]) & 0x00FFFFFFu) | 0xAA000000u);
            interleaved[i * kChannels + 2u] = static_cast<std::int32_t>(
                (static_cast<std::uint32_t>(interleaved[i * kChannels + 2u]) & 0x00FFFFFFu) | 0x55000000u);
        }
        deinterleave(interleaved.data(), PcmFormat::S24, kChannels, kFirst, kCount, dstPlanar.data(), kFrames);
        for (unsigned i = 0u; i < kFrames; ++i)
        {
            CHECK(out0[i] == fromS24(toS24(ch0[i])));
            CHECK(out1[i] == fromS24(toS24(ch1[i])));
        }
    }

    // S32 slice interleave / deinterleave preserves untouched channels.
    {
        constexpr std::int32_t kSentinel = 0x13579BDF;
        std::array<std::int32_t, kFrames * kChannels> interleaved{};
        interleaved.fill(kSentinel);
        interleave(srcPlanar.data(), kCount, interleaved.data(), PcmFormat::S32, kChannels, kFirst, kFrames);
        for (unsigned i = 0u; i < kFrames; ++i)
        {
            CHECK(interleaved[i * kChannels + 0u] == kSentinel);
            CHECK(interleaved[i * kChannels + 1u] == toS32(ch0[i]));
            CHECK(interleaved[i * kChannels + 2u] == toS32(ch1[i]));
            CHECK(interleaved[i * kChannels + 3u] == kSentinel);
        }
        deinterleave(interleaved.data(), PcmFormat::S32, kChannels, kFirst, kCount, dstPlanar.data(), kFrames);
        for (unsigned i = 0u; i < kFrames; ++i)
        {
            CHECK(out0[i] == fromS32(toS32(ch0[i])));
            CHECK(out1[i] == fromS32(toS32(ch1[i])));
        }
    }

    // frames == 0 for every format (valid sentinel buffers remain untouched; count == 0 accepts nullptr).
    for (const PcmFormat fmt : {PcmFormat::S16, PcmFormat::S24, PcmFormat::S32})
    {
        std::array<std::uint8_t, 64> rawSentinel{};
        rawSentinel.fill(0x5Au);
        const auto rawCopy = rawSentinel;
        std::array<float, 4> planarSentinel{9.0f, 8.0f, 7.0f, 6.0f};
        const auto planarCopy = planarSentinel;
        const std::array<const float*, 2> zeroSrc{planarSentinel.data(), planarSentinel.data()};
        std::array<float*, 2> zeroDst{planarSentinel.data(), planarSentinel.data()};

        interleave(zeroSrc.data(), 2u, rawSentinel.data(), fmt, kChannels, kFirst, 0u);
        CHECK(rawSentinel == rawCopy);
        deinterleave(rawSentinel.data(), fmt, kChannels, kFirst, 2u, zeroDst.data(), 0u);
        CHECK(planarSentinel == planarCopy);

        interleave(nullptr, 0u, nullptr, fmt, kChannels, kFirst, 0u);
        deinterleave(nullptr, fmt, kChannels, kFirst, 0u, nullptr, 0u);
    }
}

TEST_CASE("WavWriter writes byte-exact RIFF/WAVE headers and payloads across channels and formats",
          "[platform][wav][cov5a]")
{
    TempDir dir("wav-formats");
    constexpr std::array<int, 4> kRates{44100, 48000, 88200, 96000};
    constexpr std::array<int, 4> kChannelCounts{1, 2, 4, 8};

    for (std::size_t ci = 0; ci < kChannelCounts.size(); ++ci)
    {
        const int channels = kChannelCounts[ci];
        const int rate = kRates[ci];
        const std::size_t frameCount = 5u;
        const std::size_t sampleCount = frameCount * static_cast<std::size_t>(channels);

        // Pcm16
        {
            const fs::path p = dir.path() / ("pcm16_" + std::to_string(channels) + "ch.wav");
            std::vector<std::int16_t> samples(sampleCount);
            for (std::size_t i = 0; i < sampleCount; ++i)
                samples[i] = static_cast<std::int16_t>(static_cast<int>(i) * 1000 - 15000);
            WavWriter w;
            REQUIRE(w.open(p.string(), rate, channels, WavSampleFormat::Pcm16).ok());
            REQUIRE(w.write(std::span<const std::int16_t>(samples)));
            REQUIRE(w.frames() == frameCount);
            REQUIRE(w.close().ok());

            auto bytes = base::os::readFile(p.string());
            REQUIRE(bytes.ok());
            const std::uint32_t dataBytes = static_cast<std::uint32_t>(sampleCount * 2u);
            REQUIRE(bytes.value().size() == 44u + dataBytes);
            checkWavHeader(bytes.value(), rate, channels, WavSampleFormat::Pcm16, dataBytes);
            for (std::size_t i = 0; i < sampleCount; ++i)
                CHECK(readLeS16(bytes.value(), 44u + i * 2u) == samples[i]);
        }

        // Pcm24
        {
            const fs::path p = dir.path() / ("pcm24_" + std::to_string(channels) + "ch.wav");
            std::vector<std::int32_t> samples(sampleCount);
            for (std::size_t i = 0; i < sampleCount; ++i)
                samples[i] = static_cast<std::int32_t>(i) * 200000 - 4000000;
            samples[0] = -9000000;
            samples[sampleCount - 1u] = 9000000;
            WavWriter w;
            REQUIRE(w.open(p.string(), rate, channels, WavSampleFormat::Pcm24).ok());
            REQUIRE(w.write(std::span<const std::int32_t>(samples)));
            REQUIRE(w.frames() == frameCount);
            REQUIRE(w.close().ok());

            auto bytes = base::os::readFile(p.string());
            REQUIRE(bytes.ok());
            const std::uint32_t dataBytes = static_cast<std::uint32_t>(sampleCount * 3u);
            REQUIRE(bytes.value().size() == 44u + dataBytes);
            checkWavHeader(bytes.value(), rate, channels, WavSampleFormat::Pcm24, dataBytes);
            for (std::size_t i = 0; i < sampleCount; ++i)
            {
                const std::int32_t expected = std::clamp(samples[i], -8388608, 8388607);
                CHECK(readLeS24(bytes.value(), 44u + i * 3u) == expected);
            }
        }

        // Pcm32
        {
            const fs::path p = dir.path() / ("pcm32_" + std::to_string(channels) + "ch.wav");
            std::vector<std::int32_t> samples(sampleCount);
            for (std::size_t i = 0; i < sampleCount; ++i)
                samples[i] = static_cast<std::int32_t>(static_cast<std::int64_t>(i) * 1000000 - 1000000);
            samples[0] = std::numeric_limits<std::int32_t>::min();
            samples[sampleCount - 1u] = std::numeric_limits<std::int32_t>::max();
            WavWriter w;
            REQUIRE(w.open(p.string(), rate, channels, WavSampleFormat::Pcm32).ok());
            REQUIRE(w.write(std::span<const std::int32_t>(samples)));
            REQUIRE(w.frames() == frameCount);
            REQUIRE(w.close().ok());

            auto bytes = base::os::readFile(p.string());
            REQUIRE(bytes.ok());
            const std::uint32_t dataBytes = static_cast<std::uint32_t>(sampleCount * 4u);
            REQUIRE(bytes.value().size() == 44u + dataBytes);
            checkWavHeader(bytes.value(), rate, channels, WavSampleFormat::Pcm32, dataBytes);
            for (std::size_t i = 0; i < sampleCount; ++i)
                CHECK(readLeS32(bytes.value(), 44u + i * 4u) == samples[i]);
        }

        // Float32
        {
            const fs::path p = dir.path() / ("f32_" + std::to_string(channels) + "ch.wav");
            std::vector<float> samples(sampleCount);
            for (std::size_t i = 0; i < sampleCount; ++i)
                samples[i] = static_cast<float>(static_cast<int>(i) - 4) * 0.125f;
            WavWriter w;
            REQUIRE(w.open(p.string(), rate, channels, WavSampleFormat::Float32).ok());
            REQUIRE(w.write(std::span<const float>(samples)));
            REQUIRE(w.frames() == frameCount);
            REQUIRE(w.close().ok());

            auto bytes = base::os::readFile(p.string());
            REQUIRE(bytes.ok());
            const std::uint32_t dataBytes = static_cast<std::uint32_t>(sampleCount * 4u);
            REQUIRE(bytes.value().size() == 46u + dataBytes);
            checkWavHeader(bytes.value(), rate, channels, WavSampleFormat::Float32, dataBytes);
            for (std::size_t i = 0; i < sampleCount; ++i)
                CHECK(bitsF32(readLeF32(bytes.value(), 46u + i * 4u)) == bitsF32(samples[i]));
        }
    }

    // Pcm24 multi-chunk packing across kPackChunkSamples (2048).
    {
        const fs::path p = dir.path() / "pcm24_multichunk.wav";
        const std::size_t totalSamples = kPackChunkSamples + 137u;
        std::vector<std::int32_t> samples(totalSamples);
        for (std::size_t i = 0; i < totalSamples; ++i)
            samples[i] = static_cast<std::int32_t>(static_cast<int>(i) * 1931 - 1000000);
        samples[0] = -9000000;
        samples[kPackChunkSamples - 1u] = -8388609;
        samples[kPackChunkSamples] = 8388608;
        samples[totalSamples - 1u] = 9000000;
        WavWriter w;
        REQUIRE(w.open(p.string(), 48000, 1, WavSampleFormat::Pcm24).ok());
        REQUIRE(w.write(std::span<const std::int32_t>(samples)));
        REQUIRE(w.frames() == totalSamples);
        REQUIRE(w.close().ok());

        auto bytes = base::os::readFile(p.string());
        REQUIRE(bytes.ok());
        REQUIRE(bytes.value().size() == 44u + totalSamples * 3u);
        checkWavHeader(bytes.value(), 48000, 1, WavSampleFormat::Pcm24, static_cast<std::uint32_t>(totalSamples * 3u));
        CHECK(readLeS24(bytes.value(), 44u + 0u) == -8388608);
        CHECK(readLeS24(bytes.value(), 44u + (kPackChunkSamples - 1u) * 3u) == -8388608);
        CHECK(readLeS24(bytes.value(), 44u + kPackChunkSamples * 3u) == 8388607);
        CHECK(readLeS24(bytes.value(), 44u + (totalSamples - 1u) * 3u) == 8388607);
        for (std::size_t i = 1; i + 1u < totalSamples; ++i)
        {
            if (i == kPackChunkSamples - 1u || i == kPackChunkSamples)
                continue;
            CHECK(readLeS24(bytes.value(), 44u + i * 3u) == std::clamp(samples[i], -8388608, 8388607));
        }
    }
}

TEST_CASE("WavWriter uses 64-bit byteRate saturation and non-wrapping open-state 4 GiB RIFF header",
          "[platform][wav][cov5a]")
{
    TempDir dir("wav-limits");

    // 1_000_000_000 Hz * 2 ch * 3 bytes = 6_000_000_000 (> UINT32_MAX): must saturate at 0xFFFFFFFF without UB.
    {
        const fs::path p = dir.path() / "byterate_clamp_pcm24.wav";
        WavWriter w;
        REQUIRE(w.open(p.string(), 1000000000, 2, WavSampleFormat::Pcm24).ok());
        REQUIRE(w.close().ok());
        auto bytes = base::os::readFile(p.string());
        REQUIRE(bytes.ok());
        REQUIRE(bytes.value().size() == 44u);
        checkWavHeader(bytes.value(), 1000000000, 2, WavSampleFormat::Pcm24, 0u);
        CHECK(readLe32(bytes.value(), 28u) == 0xFFFFFFFFu);
    }

    // 192_000 Hz * 6000 ch * 4 bytes = 4_608_000_000 (> UINT32_MAX): must saturate at 0xFFFFFFFF without UB.
    {
        const fs::path p = dir.path() / "byterate_clamp_f32.wav";
        WavWriter w;
        REQUIRE(w.open(p.string(), 192000, 6000, WavSampleFormat::Float32).ok());
        REQUIRE(w.close().ok());
        auto bytes = base::os::readFile(p.string());
        REQUIRE(bytes.ok());
        REQUIRE(bytes.value().size() == 46u);
        checkWavHeader(bytes.value(), 192000, 6000, WavSampleFormat::Float32, 0u);
        CHECK(readLe32(bytes.value(), 28u) == 0xFFFFFFFFu);
    }

    // 1_000_000_000 Hz * 1 ch * 4 bytes = 4_000_000_000 (< UINT32_MAX): must remain exact (not clamped).
    {
        const fs::path p = dir.path() / "byterate_exact_f32.wav";
        WavWriter w;
        REQUIRE(w.open(p.string(), 1000000000, 1, WavSampleFormat::Float32).ok());
        REQUIRE(w.close().ok());
        auto bytes = base::os::readFile(p.string());
        REQUIRE(bytes.ok());
        REQUIRE(bytes.value().size() == 46u);
        checkWavHeader(bytes.value(), 1000000000, 1, WavSampleFormat::Float32, 0u);
        CHECK(readLe32(bytes.value(), 28u) == 4000000000u);
    }

    // Open-state RIFF/data placeholder (0xFFFFFFFF - 64) must not wrap 32-bit RIFF size before close() patches it.
    // Note: WavWriter::close()'s private dataBytes_ > kMaxRiffDataBytes (0xFFFFFFF0 - 46) guard cannot be reached
    // in a black-box host unit test without writing > 4 GiB through std::fwrite.
    {
        const fs::path p = dir.path() / "open_placeholder_pcm16.wav";
        std::vector<std::int16_t> samples(32768u, 0); // 64 KiB forces stdio to flush the initial header.
        WavWriter w;
        REQUIRE(w.open(p.string(), 48000, 2, WavSampleFormat::Pcm16).ok());
        REQUIRE(w.write(std::span<const std::int16_t>(samples)));
        auto openBytes = base::os::readFile(p.string());
        REQUIRE(openBytes.ok());
        REQUIRE(openBytes.value().size() >= 44u);
        checkWavHeader(openBytes.value(), 48000, 2, WavSampleFormat::Pcm16, kOpenPlaceholderDataBytes);

        REQUIRE(w.close().ok());
        auto closedBytes = base::os::readFile(p.string());
        REQUIRE(closedBytes.ok());
        const std::uint32_t finalDataBytes = static_cast<std::uint32_t>(samples.size() * sizeof(std::int16_t));
        REQUIRE(closedBytes.value().size() == 44u + finalDataBytes);
        checkWavHeader(closedBytes.value(), 48000, 2, WavSampleFormat::Pcm16, finalDataBytes);
    }

    {
        const fs::path p = dir.path() / "open_placeholder_f32.wav";
        std::vector<float> samples(16384u, 0.0f); // 64 KiB forces stdio to flush the initial header.
        WavWriter w;
        REQUIRE(w.open(p.string(), 48000, 2, WavSampleFormat::Float32).ok());
        REQUIRE(w.write(std::span<const float>(samples)));
        auto openBytes = base::os::readFile(p.string());
        REQUIRE(openBytes.ok());
        REQUIRE(openBytes.value().size() >= 46u);
        checkWavHeader(openBytes.value(), 48000, 2, WavSampleFormat::Float32, kOpenPlaceholderDataBytes);

        REQUIRE(w.close().ok());
        auto closedBytes = base::os::readFile(p.string());
        REQUIRE(closedBytes.ok());
        const std::uint32_t finalDataBytes = static_cast<std::uint32_t>(samples.size() * sizeof(float));
        REQUIRE(closedBytes.value().size() == 46u + finalDataBytes);
        checkWavHeader(closedBytes.value(), 48000, 2, WavSampleFormat::Float32, finalDataBytes);
    }
}

TEST_CASE("WavWriter rejects invalid arguments, wrong formats, and handles reopen and idempotent close",
          "[platform][wav][cov5a]")
{
    TempDir dir("wav-invalid");
    const std::array<std::int16_t, 2> s16{1, -1};
    const std::array<std::int32_t, 2> s32{1, -1};
    const std::array<float, 2> f32{0.5f, -0.5f};

    // Closed writer rejects all writes and closes idempotently.
    {
        WavWriter w;
        CHECK_FALSE(w.isOpen());
        CHECK(w.frames() == 0u);
        CHECK_FALSE(w.write(std::span<const std::int16_t>(s16)));
        CHECK_FALSE(w.write(std::span<const std::int32_t>(s32)));
        CHECK_FALSE(w.write(std::span<const float>(f32)));
        CHECK(w.close().ok());
        CHECK(w.close().ok());
    }

    // Invalid open parameters.
    {
        WavWriter w;
        const fs::path validPath = dir.path() / "never_created.wav";
        const fs::path missingDirPath = dir.path() / "no_such_subdir" / "out.wav";
        CHECK_FALSE(w.open("", 48000, 2, WavSampleFormat::Pcm16).ok());
        CHECK_FALSE(w.open(missingDirPath.string(), 48000, 2, WavSampleFormat::Pcm16).ok());
        CHECK_FALSE(w.open(dir.path().string(), 48000, 2, WavSampleFormat::Pcm16).ok()); // EISDIR even as root.
        CHECK_FALSE(w.open(validPath.string(), 0, 2, WavSampleFormat::Pcm16).ok());
        CHECK_FALSE(w.open(validPath.string(), -48000, 2, WavSampleFormat::Pcm16).ok());
        CHECK_FALSE(w.open(validPath.string(), 48000, 0, WavSampleFormat::Pcm16).ok());
        CHECK_FALSE(w.open(validPath.string(), 48000, -2, WavSampleFormat::Pcm16).ok());
        CHECK_FALSE(w.isOpen());
        CHECK_FALSE(fs::exists(validPath));
    }

    // Wrong-format writes fail without latching failed_ for subsequent valid writes.
    for (const WavSampleFormat fmt :
         {WavSampleFormat::Pcm16, WavSampleFormat::Pcm24, WavSampleFormat::Pcm32, WavSampleFormat::Float32})
    {
        const fs::path p = dir.path() / ("mismatch_" + std::to_string(static_cast<int>(fmt)) + ".wav");
        WavWriter w;
        REQUIRE(w.open(p.string(), 48000, 2, fmt).ok());
        if (fmt == WavSampleFormat::Pcm16)
        {
            CHECK_FALSE(w.write(std::span<const std::int32_t>(s32)));
            CHECK_FALSE(w.write(std::span<const float>(f32)));
            const std::int16_t zeroSentinel = 0;
            CHECK(w.write(std::span<const std::int16_t>(&zeroSentinel, 0u)));
            CHECK(w.frames() == 0u);
            CHECK(w.write(std::span<const std::int16_t>(s16)));
        }
        else if (fmt == WavSampleFormat::Pcm24 || fmt == WavSampleFormat::Pcm32)
        {
            CHECK_FALSE(w.write(std::span<const std::int16_t>(s16)));
            CHECK_FALSE(w.write(std::span<const float>(f32)));
            const std::int32_t zeroSentinel = 0;
            CHECK(w.write(std::span<const std::int32_t>(&zeroSentinel, 0u)));
            CHECK(w.frames() == 0u);
            CHECK(w.write(std::span<const std::int32_t>(s32)));
        }
        else
        {
            CHECK_FALSE(w.write(std::span<const std::int16_t>(s16)));
            CHECK_FALSE(w.write(std::span<const std::int32_t>(s32)));
            const float zeroSentinel = 0.0f;
            CHECK(w.write(std::span<const float>(&zeroSentinel, 0u)));
            CHECK(w.frames() == 0u);
            CHECK(w.write(std::span<const float>(f32)));
        }
        CHECK(w.frames() == 1u);
        REQUIRE(w.close().ok());
        CHECK(w.close().ok());
    }

    // Re-open closes & patches previous file; failing re-open still closes previous file.
    {
        const fs::path p1 = dir.path() / "first.wav";
        const fs::path p2 = dir.path() / "second.wav";
        WavWriter w;
        REQUIRE(w.open(p1.string(), 48000, 1, WavSampleFormat::Pcm16).ok());
        const std::array<std::int16_t, 4> four{10, 20, 30, 40};
        REQUIRE(w.write(std::span<const std::int16_t>(four)));
        REQUIRE(w.open(p2.string(), 44100, 1, WavSampleFormat::Pcm16).ok());
        CHECK(w.frames() == 0u);
        auto b1 = base::os::readFile(p1.string());
        REQUIRE(b1.ok());
        REQUIRE(b1.value().size() == 44u + 8u);
        checkWavHeader(b1.value(), 48000, 1, WavSampleFormat::Pcm16, 8u);

        CHECK_FALSE(w.open(dir.path().string(), 44100, 1, WavSampleFormat::Pcm16).ok());
        CHECK_FALSE(w.isOpen());
        auto b2 = base::os::readFile(p2.string());
        REQUIRE(b2.ok());
        REQUIRE(b2.value().size() == 44u);
        checkWavHeader(b2.value(), 44100, 1, WavSampleFormat::Pcm16, 0u);
    }

    // writeWavAtomic rejects empty target and empty fill callback with zero leftovers.
    CHECK_FALSE(writeWavAtomic(fs::path{}, 48000, 2, WavSampleFormat::Pcm16, [](WavWriter&) { return true; }).ok());
    const fs::path atomicTarget = dir.path() / "atomic_empty_fill.wav";
    CHECK_FALSE(writeWavAtomic(atomicTarget, 48000, 2, WavSampleFormat::Pcm16, nullptr).ok());
    CHECK_FALSE(fs::exists(atomicTarget));
}

#if defined(__unix__) || defined(__APPLE__)
TEST_CASE("WavWriter latches write failures on broken FIFO without crashing and closes idempotently",
          "[platform][wav][cov5a]")
{
    ScopedIgnoreSigpipe ignoreSigpipe;
    REQUIRE(ignoreSigpipe.installed());
    TempDir dir("wav-fifo");

    runWavWriterFifoFailure(dir.path() / "fail_pcm16.wav", WavSampleFormat::Pcm16);
    runWavWriterFifoFailure(dir.path() / "fail_pcm24.wav", WavSampleFormat::Pcm24);
    runWavWriterFifoFailure(dir.path() / "fail_pcm32.wav", WavSampleFormat::Pcm32);
    runWavWriterFifoFailure(dir.path() / "fail_f32.wav", WavSampleFormat::Float32);
}
#endif

TEST_CASE("FileAudioDevice validates configuration and handles describe and lifecycle edges",
          "[platform][audio][cov5a]")
{
    const auto emptyInfo = FileAudioDevice::describe();
    CHECK(emptyInfo.id == "file");
    CHECK(emptyInfo.kind == hal::AudioDeviceKind::File);
    const auto pathInfo = FileAudioDevice::describe("/tmp/demo.wav");
    CHECK(pathInfo.id == "file:/tmp/demo.wav");

    TempDir dir("file-audio");
    const auto map = normalMap();
    const double qnan = std::numeric_limits<double>::quiet_NaN();
    const double posInf = std::numeric_limits<double>::infinity();

    // Invalid configurations fail cleanly in opened() (do NOT pass NaN/Inf rate to avoid static_cast<int> UB).
    {
        const fs::path valid = dir.path() / "invalid_cfg.wav";
        const std::array<hal::AudioFormat, 6> badFormats{
            makeFormat(44100.0, 256, 0),  makeFormat(44100.0, 256, -1), makeFormat(0.0, 256, 2),
            makeFormat(-44100.0, 256, 2), makeFormat(44100.0, 0, 2),    makeFormat(44100.0, -64, 2),
        };
        for (const auto& fmt : badFormats)
        {
            FileAudioDevice dev(valid.string(), fmt, map, WavSampleFormat::Pcm16, 1.0);
            PatternCallback cb;
            CHECK_FALSE(dev.start(cb).ok());
            CHECK_FALSE(dev.writeFailed());
            CHECK(dev.framesWritten() == 0u);
            dev.stop();
        }

        const std::array<double, 5> badRings{0.0, -0.5, qnan, posInf, -posInf};
        for (const double ringSeconds : badRings)
        {
            FileAudioDevice dev(valid.string(), makeFormat(44100.0, 256, 2), map, WavSampleFormat::Pcm16, ringSeconds);
            PatternCallback cb;
            CHECK_FALSE(dev.start(cb).ok());
            CHECK_FALSE(dev.writeFailed());
            CHECK(dev.framesWritten() == 0u);
        }

        const std::array<std::string, 3> badPaths{"", (dir.path() / "missing" / "out.wav").string(),
                                                  dir.path().string()};
        for (const auto& badPath : badPaths)
        {
            FileAudioDevice dev(badPath, makeFormat(44100.0, 256, 2), map, WavSampleFormat::Pcm16, 1.0);
            PatternCallback cb;
            CHECK_FALSE(dev.start(cb).ok());
            CHECK_FALSE(dev.writeFailed());
            CHECK(dev.framesWritten() == 0u);
        }
        CHECK_FALSE(fs::exists(valid));
    }

    // Pcm16 start / double-start / stop / double-stop / restart lifecycle.
    {
        const fs::path p = dir.path() / "lifecycle_pcm16.wav";
        FileAudioDevice dev(p.string(), makeFormat(44100.0, 441, 2), map, WavSampleFormat::Pcm16, 1.0);
        PatternCallback cb;
        dev.stop(); // Stop before start is a safe no-op.
        REQUIRE(dev.start(cb).ok());
        CHECK_FALSE(dev.start(cb).ok()); // Double start rejected.
        waitForPeriods(cb, 4u);
        dev.stop();
        dev.stop(); // Double stop is a safe no-op.

        const std::uint64_t periods1 = cb.periods.load(std::memory_order_relaxed);
        CHECK(periods1 >= 4u);
        CHECK(dev.stats().periods == periods1);
        CHECK(dev.stats().xruns == 0u);
        CHECK_FALSE(dev.writeFailed());
        CHECK(dev.framesWritten() == periods1 * 441u);
        auto bytes = base::os::readFile(p.string());
        REQUIRE(bytes.ok());
        const std::uint32_t expectedData = static_cast<std::uint32_t>(periods1 * 441u * 2u * 2u);
        REQUIRE(bytes.value().size() == 44u + expectedData);
        checkWavHeader(bytes.value(), 44100, 2, WavSampleFormat::Pcm16, expectedData);
        CHECK(readLeS16(bytes.value(), 44u) == toS16(0.25f));
        CHECK(readLeS16(bytes.value(), 46u) == toS16(-0.25f));

        // Restart resets framesWritten() and overwrites file cleanly. Track fresh callback because
        // PacedAudioDevice::periods_ is cumulative across restarts.
        PatternCallback cb2;
        REQUIRE(dev.start(cb2).ok());
        waitForPeriods(cb2, 2u);
        dev.stop();
        const std::uint64_t periods2 = cb2.periods.load(std::memory_order_relaxed);
        CHECK(periods2 >= 2u);
        CHECK(dev.framesWritten() == periods2 * 441u);
        auto bytes2 = base::os::readFile(p.string());
        REQUIRE(bytes2.ok());
        const std::uint32_t expectedData2 = static_cast<std::uint32_t>(periods2 * 441u * 2u * 2u);
        REQUIRE(bytes2.value().size() == 44u + expectedData2);
        checkWavHeader(bytes2.value(), 44100, 2, WavSampleFormat::Pcm16, expectedData2);
    }

    // Float32 lifecycle writes exact IEEE float samples.
    {
        const fs::path p = dir.path() / "lifecycle_f32.wav";
        FileAudioDevice dev(p.string(), makeFormat(48000.0, 480, 2), map, WavSampleFormat::Float32, 1.0);
        PatternCallback cb;
        REQUIRE(dev.start(cb).ok());
        waitForPeriods(cb, 3u);
        dev.stop();

        const std::uint64_t periods = cb.periods.load(std::memory_order_relaxed);
        CHECK(periods >= 3u);
        CHECK(dev.stats().xruns == 0u);
        CHECK_FALSE(dev.writeFailed());
        CHECK(dev.framesWritten() == periods * 480u);
        auto bytes = base::os::readFile(p.string());
        REQUIRE(bytes.ok());
        const std::uint32_t expectedData = static_cast<std::uint32_t>(periods * 480u * 2u * 4u);
        REQUIRE(bytes.value().size() == 46u + expectedData);
        checkWavHeader(bytes.value(), 48000, 2, WavSampleFormat::Float32, expectedData);
        CHECK(bitsF32(readLeF32(bytes.value(), 46u)) == bitsF32(0.25f));
        CHECK(bitsF32(readLeF32(bytes.value(), 50u)) == bitsF32(-0.25f));
    }

    // Destructor while running stops, joins writer thread, notifies callback, and patches WAV header.
    {
        const fs::path p = dir.path() / "dtor_flush.wav";
        PatternCallback cb;
        {
            FileAudioDevice dev(p.string(), makeFormat(44100.0, 441, 2), map, WavSampleFormat::Pcm16, 1.0);
            REQUIRE(dev.start(cb).ok());
            waitForPeriods(cb, 3u);
        }
        CHECK(cb.prepared.load(std::memory_order_relaxed) == 1);
        CHECK(cb.stoppedCount.load(std::memory_order_relaxed) == 1);
        const std::uint64_t periods = cb.periods.load(std::memory_order_relaxed);
        REQUIRE(periods >= 3u);
        auto bytes = base::os::readFile(p.string());
        REQUIRE(bytes.ok());
        const std::uint32_t expectedData = static_cast<std::uint32_t>(periods * 441u * 2u * 2u);
        REQUIRE(bytes.value().size() == 44u + expectedData);
        checkWavHeader(bytes.value(), 44100, 2, WavSampleFormat::Pcm16, expectedData);
    }
}

#if defined(__unix__) || defined(__APPLE__)
TEST_CASE("FileAudioDevice latches write failures persistently and resets on reopen", "[platform][audio][cov5a]")
{
    ScopedIgnoreSigpipe ignoreSigpipe;
    REQUIRE(ignoreSigpipe.installed());
    TempDir dir("file-audio-fifo");

    runFileAudioDeviceFifoLatch(dir.path() / "latch_pcm16.wav", WavSampleFormat::Pcm16);
    runFileAudioDeviceFifoLatch(dir.path() / "latch_f32.wav", WavSampleFormat::Float32);
}
#endif
