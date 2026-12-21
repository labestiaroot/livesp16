// PR-COV-4 Pass 2 QA: platform_shared regressions.
#include "base/os/Process.h"
#include "base/os/Time.h"
#include "base/threads/ThreadMap.h"
#include "hal/Audio.h"
#include "platform/shared/audio/FileAudioDevice.h"
#include "platform/shared/audio/PacedAudioDevice.h"
#include "platform/shared/audio/PcmFormat.h"
#include "platform/shared/audio/PlanarBuffers.h"
#include "platform/shared/audio/WavWriter.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <span>
#include <string>
#include <utility>

namespace fs = std::filesystem;

namespace
{
struct UniqueTempDir
{
    fs::path path;
    bool created = false;
    explicit UniqueTempDir(const char* tag)
    {
        static std::atomic<unsigned> seq{0};
        const auto n = seq.fetch_add(1, std::memory_order_relaxed);
        path = fs::temp_directory_path() / (std::string("livesp16-cov4-plat-") + tag + "-" +
                                            std::to_string(base::os::processId()) + "-" + std::to_string(n));
        std::error_code ec;
        created = fs::create_directory(path, ec);
    }
    ~UniqueTempDir()
    {
        if (created && ! path.empty())
        {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }
    UniqueTempDir(const UniqueTempDir&) = delete;
    UniqueTempDir& operator=(const UniqueTempDir&) = delete;
};

struct Callback final : hal::AudioCallback
{
    std::atomic<std::uint64_t> periods{0};
    void prepare(const hal::AudioFormat&) override {}
    void process(const hal::AudioIO& io) noexcept override
    {
        for (std::size_t c = 0; c < io.outputs.size(); ++c)
            for (int i = 0; i < io.frames; ++i)
                io.outputs[c][i] = 0.0f;
        periods.fetch_add(1, std::memory_order_relaxed);
    }
    void stopped() noexcept override {}
};

class StubDevice final : public platform::shared::PacedAudioDevice
{
public:
    StubDevice(hal::AudioDeviceInfo info, hal::AudioFormat format, const base::threads::ThreadMap& map)
        : PacedAudioDevice(std::move(info), format, map)
    {
    }
    std::atomic<int> openedCount{0};
    std::atomic<int> closedCount{0};
    std::atomic<int> deliverCount{0};
    std::atomic<bool> sleepInCallback{false};

    void doCountXrun() noexcept { countXrun(); }

protected:
    base::Result<void> opened() override
    {
        openedCount.fetch_add(1, std::memory_order_relaxed);
        return {};
    }
    void closed() override { closedCount.fetch_add(1, std::memory_order_relaxed); }
    void deliver(const platform::shared::PlanarBuffers&) noexcept override
    {
        deliverCount.fetch_add(1, std::memory_order_relaxed);
        if (sleepInCallback.load(std::memory_order_relaxed))
            base::os::sleepForNs(120'000'000);
    }
};

template <typename Pred> bool waitFor(Pred&& pred, int maxSteps = 400)
{
    for (int i = 0; i < maxSteps; ++i)
    {
        if (pred())
            return true;
        base::os::sleepForNs(5'000'000);
    }
    return pred();
}
} // namespace

TEST_CASE("cov4 platform: FileAudioDevice validation and frames", "[cov4][platform][audio]")
{
    UniqueTempDir dir("filedev");
    REQUIRE(dir.created);
    auto map = base::threads::desktopThreadMap();
    map.fitToLimit(0);
    hal::AudioFormat fmt{};
    fmt.rate = 44100.0;
    fmt.periodFrames = 64;
    fmt.outputChannels = 2;
    fmt.inputChannels = 0;

    auto mkBad = [&](auto mutate)
    {
        hal::AudioFormat f = fmt;
        mutate(f);
        platform::shared::FileAudioDevice dev((dir.path / "out.wav").string(), f, map,
                                              platform::shared::WavSampleFormat::Pcm16);
        Callback cb;
        return dev.start(cb);
    };

    CHECK_FALSE(mkBad([](hal::AudioFormat& f) { f.rate = std::numeric_limits<double>::quiet_NaN(); }).ok());
    CHECK_FALSE(mkBad([](hal::AudioFormat& f) { f.rate = std::numeric_limits<double>::infinity(); }).ok());
    CHECK_FALSE(mkBad([](hal::AudioFormat& f) { f.rate = -std::numeric_limits<double>::infinity(); }).ok());
    CHECK_FALSE(
        mkBad([](hal::AudioFormat& f) { f.rate = static_cast<double>(std::numeric_limits<int>::max()) + 1.0; }).ok());
    CHECK_FALSE(mkBad([](hal::AudioFormat& f) { f.rate = 0.0; }).ok());
    CHECK_FALSE(mkBad([](hal::AudioFormat& f) { f.rate = -1.0; }).ok());

    {
        platform::shared::FileAudioDevice dev((dir.path / "out24.wav").string(), fmt, map,
                                              platform::shared::WavSampleFormat::Pcm24);
        Callback cb;
        CHECK_FALSE(dev.start(cb).ok());
    }
    {
        platform::shared::FileAudioDevice dev((dir.path / "out32.wav").string(), fmt, map,
                                              platform::shared::WavSampleFormat::Pcm32);
        Callback cb;
        CHECK_FALSE(dev.start(cb).ok());
    }
    {
        platform::shared::FileAudioDevice dev((dir.path / "outbad.wav").string(), fmt, map,
                                              static_cast<platform::shared::WavSampleFormat>(99));
        Callback cb;
        CHECK_FALSE(dev.start(cb).ok());
    }

    for (const auto sampleFmt : {platform::shared::WavSampleFormat::Pcm16, platform::shared::WavSampleFormat::Float32})
    {
        const fs::path wav =
            dir.path / (sampleFmt == platform::shared::WavSampleFormat::Pcm16 ? "pcm16.wav" : "float.wav");
        platform::shared::FileAudioDevice dev(wav.string(), fmt, map, sampleFmt);
        Callback cb;
        REQUIRE(dev.start(cb).ok());
        REQUIRE(waitFor([&] { return dev.framesWritten() > 0; }));
        dev.stop();
        CHECK(dev.framesWritten() > 0);
        CHECK(fs::exists(wav));
    }
}

TEST_CASE("cov4 platform: PacedAudioDevice resets counters on restart", "[cov4][platform][audio]")
{
    auto map = base::threads::desktopThreadMap();
    map.fitToLimit(0);
    hal::AudioDeviceInfo info{};
    hal::AudioFormat fmt{};
    fmt.rate = 1000.0;
    fmt.periodFrames = 50; // 50 ms period: enough margin to observe reset right after restart
    fmt.outputChannels = 1;
    fmt.inputChannels = 0;

    StubDevice dev(info, fmt, map);
    Callback cb;
    dev.stop(); // idle no-op

    REQUIRE(dev.start(cb).ok());
    CHECK_FALSE(dev.start(cb).ok()); // double start refused
    dev.doCountXrun();
    dev.sleepInCallback.store(true, std::memory_order_relaxed);
    REQUIRE(waitFor([&] { return dev.latePeriods() > 0 && dev.stats().periods > 0; }));
    dev.sleepInCallback.store(false, std::memory_order_relaxed);
    dev.stop();
    CHECK(dev.openedCount.load(std::memory_order_relaxed) == 1);
    CHECK(dev.closedCount.load(std::memory_order_relaxed) == 1);
    CHECK(dev.stats().periods > 0);
    CHECK(dev.stats().xruns >= 1);
    CHECK(dev.latePeriods() > 0);

    REQUIRE(dev.start(cb).ok());
    CHECK(dev.stats().periods == 0);
    CHECK(dev.stats().xruns == 0);
    CHECK(dev.latePeriods() == 0);
    dev.stop();
    CHECK(dev.openedCount.load(std::memory_order_relaxed) == 2);
    CHECK(dev.closedCount.load(std::memory_order_relaxed) == 2);
    dev.stop(); // idempotent
}

TEST_CASE("cov4 platform: WavWriter validation and empty writes", "[cov4][platform][wav]")
{
    UniqueTempDir dir("wav");
    REQUIRE(dir.created);

    {
        platform::shared::WavWriter w;
        CHECK_FALSE(
            w.open((dir.path / "bad_enum.wav").string(), 44100, 2, static_cast<platform::shared::WavSampleFormat>(99))
                .ok());
        CHECK_FALSE(
            w.open((dir.path / "zero_ch.wav").string(), 44100, 0, platform::shared::WavSampleFormat::Pcm16).ok());
        CHECK_FALSE(
            w.open((dir.path / "neg_ch.wav").string(), 44100, -1, platform::shared::WavSampleFormat::Pcm16).ok());
        CHECK_FALSE(w.open((dir.path / "zero_rate.wav").string(), 0, 2, platform::shared::WavSampleFormat::Pcm16).ok());
        CHECK_FALSE(
            w.open((dir.path / "neg_rate.wav").string(), -44100, 2, platform::shared::WavSampleFormat::Pcm16).ok());
        CHECK_FALSE(
            w.open((dir.path / "ovf16.wav").string(), 44100, 0xFFFF / 2 + 1, platform::shared::WavSampleFormat::Pcm16)
                .ok());
        CHECK_FALSE(
            w.open((dir.path / "ovf24.wav").string(), 44100, 0xFFFF / 3 + 1, platform::shared::WavSampleFormat::Pcm24)
                .ok());
        CHECK_FALSE(
            w.open((dir.path / "ovf32.wav").string(), 44100, 0xFFFF / 4 + 1, platform::shared::WavSampleFormat::Pcm32)
                .ok());
        CHECK_FALSE(w.open((dir.path / "ovff32.wav").string(), 44100, 0xFFFF / 4 + 1,
                           platform::shared::WavSampleFormat::Float32)
                        .ok());
    }

    for (const auto fmt : {platform::shared::WavSampleFormat::Pcm16, platform::shared::WavSampleFormat::Pcm24,
                           platform::shared::WavSampleFormat::Pcm32, platform::shared::WavSampleFormat::Float32})
    {
        platform::shared::WavWriter w;
        REQUIRE(
            w.open((dir.path / ("e" + std::to_string(static_cast<int>(fmt)) + ".wav")).string(), 44100, 1, fmt).ok());
        if (fmt == platform::shared::WavSampleFormat::Pcm16)
            CHECK(w.write(std::span<const std::int16_t>{}));
        else if (fmt == platform::shared::WavSampleFormat::Pcm24 || fmt == platform::shared::WavSampleFormat::Pcm32)
            CHECK(w.write(std::span<const std::int32_t>{}));
        else
            CHECK(w.write(std::span<const float>{}));
        CHECK(w.frames() == 0);
        REQUIRE(w.close().ok());
    }

    {
        platform::shared::WavWriter closed;
        CHECK_FALSE(closed.write(std::span<const std::int16_t>{}));
        CHECK_FALSE(closed.write(std::span<const std::int32_t>{}));
        CHECK_FALSE(closed.write(std::span<const float>{}));
    }
    {
        platform::shared::WavWriter w;
        REQUIRE(
            w.open((dir.path / "mismatch16.wav").string(), 44100, 1, platform::shared::WavSampleFormat::Pcm16).ok());
        CHECK_FALSE(w.write(std::span<const std::int32_t>{}));
        CHECK_FALSE(w.write(std::span<const float>{}));
        (void)w.close();
    }
    {
        platform::shared::WavWriter w;
        REQUIRE(
            w.open((dir.path / "mismatchf32.wav").string(), 44100, 1, platform::shared::WavSampleFormat::Float32).ok());
        CHECK_FALSE(w.write(std::span<const std::int16_t>{}));
        CHECK_FALSE(w.write(std::span<const std::int32_t>{}));
        (void)w.close();
    }
}

TEST_CASE("cov4 platform: PcmFormat no-ops preserve sentinels", "[cov4][platform][pcm]")
{
    std::array<float, 4> dst0{}, dst1{}, dst2{};
    dst0.fill(1.23f);
    dst1.fill(2.34f);
    dst2.fill(3.45f);
    const std::array<float, 4> orig0 = dst0, orig1 = dst1, orig2 = dst2;
    float* ptrs[3] = {dst0.data(), dst1.data(), dst2.data()};
    const float* cptrs[3] = {dst0.data(), dst1.data(), dst2.data()};

    for (const auto fmt :
         {platform::shared::PcmFormat::S16, platform::shared::PcmFormat::S24, platform::shared::PcmFormat::S32})
    {
        std::int16_t buf16[4] = {1, 2, 3, 4};
        std::int32_t buf32[4] = {1, 2, 3, 4};
        void* src = (fmt == platform::shared::PcmFormat::S16) ? static_cast<void*>(buf16) : static_cast<void*>(buf32);

        platform::shared::deinterleave(src, fmt, 2, 0, 1, ptrs, 0);
        platform::shared::deinterleave(src, fmt, 2, 0, 0, ptrs, 2);
        platform::shared::deinterleave(nullptr, fmt, 2, 0, 1, ptrs, 2);
        platform::shared::deinterleave(src, fmt, 2, 0, 1, nullptr, 2);

        platform::shared::interleave(cptrs, 1, src, fmt, 2, 0, 0);
        platform::shared::interleave(cptrs, 0, src, fmt, 2, 0, 2);
        platform::shared::interleave(cptrs, 1, nullptr, fmt, 2, 0, 2);
        platform::shared::interleave(nullptr, 1, src, fmt, 2, 0, 2);

        CHECK(std::memcmp(dst0.data(), orig0.data(), sizeof(dst0)) == 0);
        CHECK(std::memcmp(dst1.data(), orig1.data(), sizeof(dst1)) == 0);
        CHECK(std::memcmp(dst2.data(), orig2.data(), sizeof(dst2)) == 0);
    }
}
