#include "app/TestTone.h"
#include "base/os/File.h"
#include "base/os/Time.h"
#include "base/threads/ThreadMap.h"
#include "platform/shared/audio/FileAudioDevice.h"
#include "platform/shared/audio/NullAudioDevice.h"
#include "platform/shared/audio/OfflineAudioDevice.h"
#include "platform/shared/audio/PcmFormat.h"
#include "platform/shared/audio/SoftwareDevices.h"
#include "platform/shared/audio/WavWriter.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstring>
#include <filesystem>

using namespace platform::shared;

namespace
{
hal::AudioFormat stereo(int period = 64)
{
    hal::AudioFormat f;
    f.rate = 44100;
    f.periodFrames = period;
    f.outputChannels = 2;
    return f;
}

std::uint32_t le32(const std::vector<std::byte>& b, std::size_t at)
{
    std::uint32_t v = 0;
    std::memcpy(&v, b.data() + at, 4);
    return v;
}

base::threads::ThreadMap normalMap()
{
    auto m = base::threads::desktopThreadMap();
    m.fitToLimit(0); // tests never need real-time scheduling
    return m;
}
} // namespace

TEST_CASE("PCM conversions saturate and round")
{
    REQUIRE(toS16(1.5f) == 32767);
    REQUIRE(toS16(-1.5f) == -32767);
    REQUIRE(toS16(0.0f) == 0);
    REQUIRE(fromS24(toS24(0.5f)) == Catch::Approx(0.5f).margin(1e-6));
    REQUIRE(fromS24(static_cast<std::int32_t>(0xFF800000u)) == -1.0f); // padding byte ignored, bit 23 is the sign
}

TEST_CASE("WAV writer writes a patched header")
{
    const std::string path = std::string(APP_ARTIFACT_DIR) + "/wav-writer.wav";
    WavWriter w;
    REQUIRE(w.open(path, 48000, 2, WavSampleFormat::Pcm16).ok());
    const std::int16_t frames[8] = {1, -1, 2, -2, 3, -3, 4, -4};
    REQUIRE(w.write(std::span<const std::int16_t>(frames)));
    REQUIRE(w.frames() == 4);
    REQUIRE(w.close().ok());
    auto bytes = base::os::readFile(path);
    REQUIRE(bytes.ok());
    REQUIRE(bytes.value().size() == 44 + 16);
    REQUIRE(le32(bytes.value(), 4) == 36 + 16);
    REQUIRE(le32(bytes.value(), 24) == 48000);
    REQUIRE(le32(bytes.value(), 40) == 16);

    REQUIRE(w.open(path, 44100, 1, WavSampleFormat::Float32).ok());
    const float f[3] = {0.25f, -0.5f, 1.0f};
    REQUIRE(w.write(std::span<const float>(f)));
    REQUIRE_FALSE(w.write(std::span<const std::int16_t>(frames))); // wrong sample type
    REQUIRE(w.close().ok());
    bytes = base::os::readFile(path);
    REQUIRE(bytes.value().size() == 46 + 12);
    REQUIRE(le32(bytes.value(), 42) == 12);
}

TEST_CASE("offline device renders the callback deterministically")
{
    OfflineAudioDevice dev(stereo(128), true);
    app::TestTone tone(1000.0);
    REQUIRE(dev.start(tone).ok());
    REQUIRE(dev.render(100));
    REQUIRE(dev.stats().periods == 100);
    REQUIRE(tone.periods() == 100);
    const auto& out = dev.captured();
    REQUIRE(out.size() == 2);
    REQUIRE(out[0].size() == 12800);
    float peak = 0;
    for (std::size_t i = 4410; i < out[0].size(); ++i)
        peak = std::max(peak, std::abs(out[0][i]));
    REQUIRE(peak == Catch::Approx(app::TestTone::kLevel).epsilon(0.01));
    REQUIRE(out[0] == out[1]);
    dev.stop();
    REQUIRE_FALSE(dev.render(1));
}

TEST_CASE("null device paces periods in real time")
{
    const auto map = normalMap();
    NullAudioDevice dev(NullAudioDevice::describe(), stereo(441), map); // 10 ms periods
    app::TestTone tone(0.0);
    REQUIRE(dev.start(tone).ok());
    REQUIRE_FALSE(dev.start(tone).ok());
    base::os::sleepForNs(205'000'000);
    dev.stop();
    const auto periods = dev.stats().periods;
    REQUIRE(periods >= 10); // ~20 expected; loose bounds for loaded CI machines
    REQUIRE(periods <= 25);
    const float load = dev.takeLoad(); // the average DSP load over the periods that ran, then a new window
    REQUIRE(load >= 0.0f);
    REQUIRE(load < 1.0f);
    REQUIRE(dev.takeLoad() < 0);
}

TEST_CASE("file device streams every period to the WAV file")
{
    const auto map = normalMap();
    const std::string path = std::string(APP_ARTIFACT_DIR) + "/file-device.wav";
    auto opened = openSoftwareDevice({"file:" + path, 44100, 441, 3, -1, -1}, map);
    REQUIRE(opened.ok());
    auto& dev = *opened.value();
    app::TestTone tone(440.0);
    REQUIRE(dev.start(tone).ok());
    base::os::sleepForNs(150'000'000);
    dev.stop();
    const auto periods = dev.stats().periods;
    REQUIRE(periods >= 5); // ~15 expected
    REQUIRE(dev.stats().xruns == 0);
    auto bytes = base::os::readFile(path);
    REQUIRE(bytes.ok());
    REQUIRE(bytes.value().size() == 44 + periods * 441 * 4);
}

TEST_CASE("software device ids")
{
    const auto map = normalMap();
    REQUIRE(isSoftwareDevice("null"));
    REQUIRE(isSoftwareDevice("file:/x.wav"));
    REQUIRE_FALSE(isSoftwareDevice("hw:0"));
    REQUIRE_FALSE(openSoftwareDevice({"file:", 44100, 256, 3, -1, -1}, map).ok());
    REQUIRE_FALSE(openSoftwareDevice({"null", 44100, 4, 3, -1, -1}, map).ok());
    REQUIRE_FALSE(openSoftwareDevice({"nope", 44100, 256, 3, -1, -1}, map).ok());
    REQUIRE(softwareDevices().size() == 3);
}

TEST_CASE("WAV writer supports Pcm24/Pcm32 and writeWavAtomic guarantees 0 .tmp leftovers", "[platform][wav]")
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::path(APP_ARTIFACT_DIR) / "wav-atomic-test";
    fs::remove_all(dir);
    fs::create_directories(dir);

    auto countTmp = [&]() {
        int n = 0;
        for (const auto& entry : fs::directory_iterator(dir))
            if (entry.path().filename().string().find(".tmp-") != std::string::npos)
                ++n;
        return n;
    };

    // Pcm24 packing & symmetric clamp [-8388608, 8388607].
    {
        const fs::path p24 = dir / "pcm24.wav";
        WavWriter w;
        REQUIRE(w.open(p24.string(), 44100, 1, WavSampleFormat::Pcm24).ok());
        const std::int32_t s24[3] = {-9000000, 0x123456, 9000000};
        REQUIRE(w.write(std::span<const std::int32_t>(s24)));
        REQUIRE(w.frames() == 3);
        REQUIRE(w.close().ok());
        auto bytes = base::os::readFile(p24.string());
        REQUIRE(bytes.ok());
        REQUIRE(bytes.value().size() == 44 + 9);
        CHECK(static_cast<std::uint8_t>(bytes.value()[44]) == 0x00u);
        CHECK(static_cast<std::uint8_t>(bytes.value()[45]) == 0x00u);
        CHECK(static_cast<std::uint8_t>(bytes.value()[46]) == 0x80u); // -8388608 LE
        CHECK(static_cast<std::uint8_t>(bytes.value()[47]) == 0x56u);
        CHECK(static_cast<std::uint8_t>(bytes.value()[48]) == 0x34u);
        CHECK(static_cast<std::uint8_t>(bytes.value()[49]) == 0x12u);
        CHECK(static_cast<std::uint8_t>(bytes.value()[50]) == 0xFFu);
        CHECK(static_cast<std::uint8_t>(bytes.value()[51]) == 0xFFu);
        CHECK(static_cast<std::uint8_t>(bytes.value()[52]) == 0x7Fu); // 8388607 LE
    }

    // Pcm32 via writeWavAtomic.
    const fs::path target = dir / "atomic32.wav";
    const std::int32_t s32[4] = {-2147483647 - 1, -1000, 1000, 2147483647};
    REQUIRE(writeWavAtomic(target, 48000, 2, WavSampleFormat::Pcm32,
                           [&](WavWriter& w) { return w.write(std::span<const std::int32_t>(s32)); })
                .ok());
    CHECK(countTmp() == 0);
    auto beforeBytes = base::os::readFile(target.string());
    REQUIRE(beforeBytes.ok());
    REQUIRE(beforeBytes.value().size() == 44 + 16);

    // Failed writeWavAtomic preserves existing target and leaves 0 .tmp-* files.
    auto failRes = writeWavAtomic(target, 48000, 2, WavSampleFormat::Pcm32, [](WavWriter& w) {
        const std::int32_t one[2] = {1, 2};
        (void) w.write(std::span<const std::int32_t>(one));
        return false;
    });
    CHECK_FALSE(failRes.ok());
    CHECK(countTmp() == 0);
    auto afterBytes = base::os::readFile(target.string());
    REQUIRE(afterBytes.ok());
    CHECK(afterBytes.value() == beforeBytes.value());

    fs::remove_all(dir);
}

TEST_CASE("paced audio device: destructor stops, joins period thread, and notifies callback", "[platform][audio]")
{
    struct TrackingCallback final : hal::AudioCallback
    {
        std::atomic<int> prepared {0};
        std::atomic<int> periods {0};
        std::atomic<int> stoppedCount {0};
        void prepare(const hal::AudioFormat&) override { prepared.fetch_add(1, std::memory_order_relaxed); }
        void process(const hal::AudioIO&) noexcept override { periods.fetch_add(1, std::memory_order_relaxed); }
        void stopped() noexcept override { stoppedCount.fetch_add(1, std::memory_order_relaxed); }
    };

    const auto map = normalMap();
    TrackingCallback cb;
    {
        NullAudioDevice dev(NullAudioDevice::describe(), stereo(441), map); // 10 ms periods
        REQUIRE(dev.start(cb).ok());
        for (int i = 0; i < 100 && cb.periods.load(std::memory_order_relaxed) == 0; ++i)
            base::os::sleepForNs(5'000'000);
        REQUIRE(cb.periods.load(std::memory_order_relaxed) >= 1);
        // Destroy dev without calling dev.stop() explicitly.
    }
    CHECK(cb.prepared.load(std::memory_order_relaxed) == 1);
    CHECK(cb.stoppedCount.load(std::memory_order_relaxed) == 1);
}
