// Wave 2B Regression Suite 2 (Services): P0-04 StockZip cumulative cap / StockPackage 128 MiB cap,
// P1-15 dynamic FLAC non-finite maxSeconds & peak-RAM guard, P2-01 StockDisk & SampleLibrary symlink
// .dat sidecar rejection, P2-09 WavFileWriter extreme float / NaN clamping without llround UB, and
// P2-17/P2-18/P2-19 ModelCodec sanitizeProject bounds + valid round-trip preservation.
#include "FlacTestEncoder.h"
#include "LibraryTestAudio.h"

#include "base/os/File.h"
#include "dsp/SampleBuffer.h"
#include "model/Project.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/interop/sp16/StockZip.h"
#include "services/interop/sp16/ValueTreeCodec.h"
#include "services/library/Decoder.h"
#include "services/library/SampleLibrary.h"
#include "services/library/WavFileWriter.h"
#include "services/store/Cbor.h"
#include "services/store/ModelCodec.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{
namespace fs = std::filesystem;
using namespace services::interop::sp16;
using namespace services::library;
namespace store = services::store;

bool hasWarningContaining(const store::DecodeReport& report, std::string_view needle)
{
    for (const auto& w : report.warnings)
    {
        if (w.find(needle) != std::string::npos)
            return true;
    }
    return false;
}

bool hasMigrationItem(const MigrationReport& report, Severity sev, std::string_view pathPart, std::string_view rulePart)
{
    for (const auto& item : report.items())
    {
        if (item.severity == sev && item.path.find(pathPart) != std::string::npos &&
            item.rule.find(rulePart) != std::string::npos)
            return true;
    }
    return false;
}

std::vector<unsigned char> makeSampleAdjunctDat(double bars, double bpm, std::int32_t sampleNum = 0)
{
    Node n;
    n.type = "SampleAdjunctData";
    n.props = {{"bar", Var::ofDouble(bars)}, {"bpm", Var::ofDouble(bpm)}, {"sampleNum", Var::ofInt(sampleNum)}};
    const auto encoded = encodeTree(n);
    std::vector<unsigned char> raw(encoded.size());
    std::memcpy(raw.data(), encoded.data(), encoded.size());
    return raw;
}

void writeMinimalWav(const fs::path& file, std::int64_t frames = 256, int channels = 1, double rate = 44100.0)
{
    libtest::Spec s;
    s.channels = channels;
    s.rate = rate;
    s.encoding = PcmEncoding::S16;
    const std::vector<std::vector<float>> pcm(static_cast<std::size_t>(channels),
                                              libtest::sine(frames, 220.0, rate, 0.5));
    REQUIRE(libtest::writeFile(file, libtest::encode(s, pcm)));
}

std::int16_t readLe16(const std::vector<std::byte>& b, std::size_t off) noexcept
{
    const auto lo = static_cast<std::uint16_t>(std::to_integer<unsigned char>(b[off]));
    const auto hi = static_cast<std::uint16_t>(std::to_integer<unsigned char>(b[off + 1]));
    return static_cast<std::int16_t>(lo | static_cast<std::uint16_t>(hi << 8));
}

std::int32_t readLe24(const std::vector<std::byte>& b, std::size_t off) noexcept
{
    const auto b0 = static_cast<std::uint32_t>(std::to_integer<unsigned char>(b[off]));
    const auto b1 = static_cast<std::uint32_t>(std::to_integer<unsigned char>(b[off + 1]));
    const auto b2 = static_cast<std::uint32_t>(std::to_integer<unsigned char>(b[off + 2]));
    std::uint32_t u = b0 | (b1 << 8) | (b2 << 16);
    if ((u & 0x00800000u) != 0u)
        u |= 0xFF000000u;
    return static_cast<std::int32_t>(u);
}

std::int32_t readLe32(const std::vector<std::byte>& b, std::size_t off) noexcept
{
    const auto b0 = static_cast<std::uint32_t>(std::to_integer<unsigned char>(b[off]));
    const auto b1 = static_cast<std::uint32_t>(std::to_integer<unsigned char>(b[off + 1]));
    const auto b2 = static_cast<std::uint32_t>(std::to_integer<unsigned char>(b[off + 2]));
    const auto b3 = static_cast<std::uint32_t>(std::to_integer<unsigned char>(b[off + 3]));
    return static_cast<std::int32_t>(b0 | (b1 << 8) | (b2 << 16) | (b3 << 24));
}

std::size_t findDataChunkPayloadOffset(const std::vector<std::byte>& wav) noexcept
{
    for (std::size_t i = 12; i + 8 <= wav.size(); ++i)
    {
        if (wav[i] == std::byte{'d'} && wav[i + 1] == std::byte{'a'} && wav[i + 2] == std::byte{'t'} &&
            wav[i + 3] == std::byte{'a'})
            return i + 8;
    }
    return wav.size();
}
} // namespace

TEST_CASE("audit-v1 P0-04: StockZip blocks cumulative zip-bomb above maxTotalBytes and enforces 128 MiB caps",
          "[services][audit-v1][p0-04][zip]")
{
    static_assert(kMaxPackageBytes == 128u * 1024u * 1024u);
    static_assert(kMaxTotalInflatedBytes == 128u * 1024u * 1024u);
    CHECK(kMaxPackageBytes == 128u * 1024u * 1024u);
    CHECK(kMaxTotalInflatedBytes == 128u * 1024u * 1024u);

    // 4 highly compressible entries of 32 KiB each (total 128 KiB inflated, ~hundreds of bytes compressed).
    constexpr std::size_t kEntrySize = 32u * 1024u;
    std::vector<ZipEntry> entries;
    entries.reserve(4);
    for (int i = 0; i < 4; ++i)
    {
        ZipEntry e;
        e.name = "bomb_" + std::to_string(i) + ".bin";
        e.data.assign(kEntrySize, static_cast<std::byte>(0x41 + i));
        e.level = 9;
        entries.push_back(std::move(e));
    }

    auto packed = writeZip(entries);
    REQUIRE(packed.ok());
    REQUIRE(packed.value().size() < 4096u); // compressed payload is tiny relative to 128 KiB inflated

    // Each individual entry is <= 64 KiB (and <= kMaxEntryBytes), but cumulative 128 KiB exceeds 96 KiB.
    constexpr std::size_t kPerEntryCap = 64u * 1024u;
    constexpr std::size_t kTightTotalCap = 96u * 1024u;
    auto blocked = readZip(packed.value(), kPerEntryCap, kTightTotalCap);
    REQUIRE_FALSE(blocked.ok());
    CHECK(blocked.error().message.find("too large once unpacked") != std::string::npos);

    // Boundary: exact cumulative cap (128 KiB) succeeds and preserves every entry intact.
    auto exact = readZip(packed.value(), kPerEntryCap, 4u * kEntrySize);
    REQUIRE(exact.ok());
    REQUIRE(exact.value().size() == 4u);
    for (std::size_t i = 0; i < 4u; ++i)
    {
        CHECK(exact.value()[i].name == entries[i].name);
        CHECK(exact.value()[i].data == entries[i].data);
    }

    // One byte below cumulative total still fails cleanly.
    auto oneShort = readZip(packed.value(), kPerEntryCap, 4u * kEntrySize - 1u);
    REQUIRE_FALSE(oneShort.ok());
}

TEST_CASE("audit-v1 P1-15: dynamic FLAC Decoder rejects non-finite maxSeconds and enforces peak-RAM split without UB",
          "[services][audit-v1][p1-15][decoder][flac]")
{
    flactest::FlacSpec spec;
    spec.sampleRate = 44100;
    spec.channels = 1;
    spec.bitsPerSample = 16;
    spec.blockSize = 256;
    spec.zeroTotalSamples = true; // triggers dynamic STREAMINFO totalSamples == 0 decode path
    spec.mode = flactest::SubframeMode::Fixed2;

    constexpr std::size_t kFrames = 512;
    std::vector<std::int32_t> pcm(kFrames);
    for (std::size_t i = 0; i < kFrames; ++i)
        pcm[i] = static_cast<std::int32_t>((static_cast<int>(i % 64) - 32) * 256);

    const auto flacBytes = flactest::encodeFlac(spec, {pcm});
    REQUIRE_FALSE(flacBytes.empty());

    const std::array<double, 4> nonFiniteAndNeg{
        std::numeric_limits<double>::quiet_NaN(),
        std::numeric_limits<double>::infinity(),
        -std::numeric_limits<double>::infinity(),
        -0.5,
    };

    for (const double badMaxSeconds : nonFiniteAndNeg)
    {
        MemorySource src(flacBytes.data(), flacBytes.size());
        DecodeReport report;
        DecodeOptions opts;
        opts.maxSeconds = badMaxSeconds;
        auto res = Decoder::decode(src, 44100.0, report, opts);
        REQUIRE(res.ok());
        REQUIRE(res.value().buffer != nullptr);
        CHECK(res.value().buffer->frames == static_cast<std::int64_t>(kFrames));

        // decodedBytes must also never UB on non-finite maxSeconds.
        const std::size_t est = Decoder::decodedBytes(report.source, 44100.0, badMaxSeconds);
        CHECK(est > 0u);
    }

    // Tiny limitBytes < 2 fails cleanly with kNoMemory.
    {
        MemorySource src(flacBytes.data(), flacBytes.size());
        DecodeReport report;
        DecodeOptions opts;
        opts.limitBytes = 1;
        auto res = Decoder::decode(src, 44100.0, report, opts);
        REQUIRE_FALSE(res.ok());
        CHECK(res.error().message == Decoder::kNoMemory);
    }

    // Peak-RAM split: dynamic buffer receives effLimitBytes / 2; a tight limit below 2x PCM payload fails cleanly.
    {
        MemorySource src(flacBytes.data(), flacBytes.size());
        DecodeReport report;
        DecodeOptions opts;
        opts.limitBytes = 1024; // 512 frames * 2 bytes = 1024 bytes, dynLimitBytes = 512 < 1024
        auto res = Decoder::decode(src, 44100.0, report, opts);
        REQUIRE_FALSE(res.ok());
    }
}

TEST_CASE("audit-v1 P2-01: StockDisk and SampleLibrary reject symlinked .dat sidecars pointing outside root",
          "[services][audit-v1][p2-01][symlink]")
{
    libtest::TempDir tmp("audit_p2_01");
    const fs::path outsideDir = tmp.dir() / "outside";
    const fs::path diskRoot = tmp.dir() / "stock_disk";
    const fs::path libRoot = tmp.dir() / "sample_lib";
    fs::create_directories(outsideDir);
    fs::create_directories(diskRoot / "Samples");

    // Valid sidecar living outside both roots.
    const fs::path outsideDat = outsideDir / "secret.dat";
    REQUIRE(libtest::writeFile(outsideDat, makeSampleAdjunctDat(4.0, 138.0, 44100)));

    SECTION("StockDisk refuses symlinked .dat sidecar pointing outside diskRoot and inside diskRoot")
    {
        const fs::path wav = diskRoot / "Samples" / "kick.wav";
        writeMinimalWav(wav);
        std::error_code ec;
        fs::create_symlink(outsideDat, fs::path(wav.string() + ".dat"), ec);
        REQUIRE_FALSE(ec);

        // Also test a regular in-root sidecar as positive control.
        const fs::path okWav = diskRoot / "Samples" / "snare.wav";
        writeMinimalWav(okWav);
        REQUIRE(libtest::writeFile(fs::path(okWav.string() + ".dat"), makeSampleAdjunctDat(2.0, 124.0, 22050)));

        StockDisk disk({diskRoot, {}, true, 20000, 8});
        MigrationReport report;

        const auto hit = disk.locate("$Int0/%Smp/kick.wav", report);
        REQUIRE(hit.has_value());
        CHECK_FALSE(hit->sidecar.has_value());
        CHECK(hasMigrationItem(report, Severity::Lost, "kick.wav.dat", "refused"));

        const auto control = disk.locate("$Int0/%Smp/snare.wav", report);
        REQUIRE(control.has_value());
        REQUIRE(control->sidecar.has_value());
        CHECK(control->sidecar->bpm == Catch::Approx(124.0));
        CHECK(control->sidecar->bar == Catch::Approx(2.0));
    }

    SECTION("SampleLibrary listNow and searchNow ignore symlinked .dat sidecar outside library root")
    {
        Workers workers(1);
        SampleLibrary library(workers);
        REQUIRE(library.setRoot(libRoot).ok());

        const fs::path samplesDir = libRoot / "Samples";
        const fs::path evilWav = samplesDir / "evil_loop.wav";
        const fs::path goodWav = samplesDir / "good_loop.wav";
        writeMinimalWav(evilWav);
        writeMinimalWav(goodWav);

        std::error_code ec;
        fs::create_symlink(outsideDat, fs::path(evilWav.string() + ".dat"), ec);
        REQUIRE_FALSE(ec);
        REQUIRE(libtest::writeFile(fs::path(goodWav.string() + ".dat"), makeSampleAdjunctDat(8.0, 128.0, 88200)));

        const auto listed = library.listNow("$Lib/Samples", SortOrder::AToZ);
        REQUIRE(listed.size() == 2u);
        for (const auto& entry : listed)
        {
            if (entry.name == "evil_loop.wav")
            {
                CHECK(entry.bpm == 0.0);
                CHECK(entry.bars == 0.0);
            }
            else if (entry.name == "good_loop.wav")
            {
                CHECK(entry.bpm == Catch::Approx(128.0));
                CHECK(entry.bars == Catch::Approx(8.0));
            }
            else
            {
                FAIL("Unexpected entry: " << entry.name);
            }
        }

        const auto found = library.searchNow("evil_loop");
        REQUIRE(found.size() == 1u);
        CHECK(found[0].bpm == 0.0);
        CHECK(found[0].bars == 0.0);
        workers.drain();
    }
}

TEST_CASE("audit-v1 P2-09: WavFileWriter clamps extreme finite floats and NaN/Inf cleanly across Pcm16/Pcm24/Pcm32",
          "[services][audit-v1][p2-09][wav]")
{
    libtest::TempDir tmp("audit_p2_09");

    constexpr std::int64_t kFrames = 8;
    SampleBufferPtr buf(dsp::allocateSampleBuffer(kFrames, 1, 44100.0, dsp::SampleStorage::Float32));
    REQUIRE(buf != nullptr);
    float* ch0 = dsp::writableChannel(buf.get(), 0);
    REQUIRE(ch0 != nullptr);

    ch0[0] = 1e30f;
    ch0[1] = -1e30f;
    ch0[2] = std::numeric_limits<float>::quiet_NaN();
    ch0[3] = std::numeric_limits<float>::infinity();
    ch0[4] = -std::numeric_limits<float>::infinity();
    ch0[5] = 1.0f;
    ch0[6] = -1.0f;
    ch0[7] = 0.0f;

    SECTION("Pcm16")
    {
        const fs::path out = tmp.dir() / "extreme_16.wav";
        REQUIRE(writeSampleBufferWavAtomic(out, *buf, WavBitDepth::Pcm16).ok());
        auto bytes = base::os::readFile(out.string());
        REQUIRE(bytes.ok());
        const std::size_t off = findDataChunkPayloadOffset(bytes.value());
        REQUIRE(off + static_cast<std::size_t>(kFrames) * 2u == bytes.value().size());

        CHECK(readLe16(bytes.value(), off + 0u * 2u) == 32767);
        CHECK(readLe16(bytes.value(), off + 1u * 2u) == -32768);
        CHECK(readLe16(bytes.value(), off + 2u * 2u) == 0);
        CHECK(readLe16(bytes.value(), off + 3u * 2u) == 0);
        CHECK(readLe16(bytes.value(), off + 4u * 2u) == 0);
        CHECK(readLe16(bytes.value(), off + 5u * 2u) == 32767);
        CHECK(readLe16(bytes.value(), off + 6u * 2u) == -32768);
        CHECK(readLe16(bytes.value(), off + 7u * 2u) == 0);
    }

    SECTION("Pcm24")
    {
        const fs::path out = tmp.dir() / "extreme_24.wav";
        REQUIRE(writeSampleBufferWavAtomic(out, *buf, WavBitDepth::Pcm24).ok());
        auto bytes = base::os::readFile(out.string());
        REQUIRE(bytes.ok());
        const std::size_t off = findDataChunkPayloadOffset(bytes.value());
        REQUIRE(off + static_cast<std::size_t>(kFrames) * 3u == bytes.value().size());

        CHECK(readLe24(bytes.value(), off + 0u * 3u) == 8388607);
        CHECK(readLe24(bytes.value(), off + 1u * 3u) == -8388608);
        CHECK(readLe24(bytes.value(), off + 2u * 3u) == 0);
        CHECK(readLe24(bytes.value(), off + 3u * 3u) == 0);
        CHECK(readLe24(bytes.value(), off + 4u * 3u) == 0);
        CHECK(readLe24(bytes.value(), off + 5u * 3u) == 8388607);
        CHECK(readLe24(bytes.value(), off + 6u * 3u) == -8388608);
        CHECK(readLe24(bytes.value(), off + 7u * 3u) == 0);
    }

    SECTION("Pcm32")
    {
        const fs::path out = tmp.dir() / "extreme_32.wav";
        REQUIRE(writeSampleBufferWavAtomic(out, *buf, WavBitDepth::Pcm32).ok());
        auto bytes = base::os::readFile(out.string());
        REQUIRE(bytes.ok());
        const std::size_t off = findDataChunkPayloadOffset(bytes.value());
        REQUIRE(off + static_cast<std::size_t>(kFrames) * 4u == bytes.value().size());

        CHECK(readLe32(bytes.value(), off + 0u * 4u) == 2147483647);
        CHECK(readLe32(bytes.value(), off + 1u * 4u) == (-2147483647 - 1));
        CHECK(readLe32(bytes.value(), off + 2u * 4u) == 0);
        CHECK(readLe32(bytes.value(), off + 3u * 4u) == 0);
        CHECK(readLe32(bytes.value(), off + 4u * 4u) == 0);
        CHECK(readLe32(bytes.value(), off + 5u * 4u) == 2147483647);
        CHECK(readLe32(bytes.value(), off + 6u * 4u) == (-2147483647 - 1));
        CHECK(readLe32(bytes.value(), off + 7u * 4u) == 0);
    }
}

TEST_CASE("audit-v1 P2-17/P2-18/P2-19: ModelCodec sanitizeProject clamps ampEnv, lfo, and slices with warnings",
          "[services][audit-v1][p2-17][p2-18][p2-19][codec]")
{
    SECTION("out-of-range ampEnv, lfo, and slices fields are sanitized and warned")
    {
        auto p = model::newProject();

        // Track 0: high-side / invalid-enum / NaN overflows
        auto& t0 = p->scenes[0].tracks[0];
        t0.ampEnv.decay = std::numeric_limits<double>::quiet_NaN();
        t0.ampEnv.sustain = 4.25;
        t0.lfo.triggerMode = static_cast<model::LfoTriggerMode>(99);
        t0.lfo.triggerOn = static_cast<model::LfoTriggerOn>(99);
        t0.lfo.syncTable = static_cast<model::lfo::SyncTable>(99);
        t0.lfo.speed = 999.0;
        t0.lfo.depth = 250;
        t0.lfo.phaseOffset = 200;
        t0.lfo.randomSeedCount = 300;
        t0.slices.gridCount = 200;
        t0.slices.windowOffset = 99;
        t0.slices.colours.assign(static_cast<std::size_t>(model::slice::kTableSlices + 5), 42);
        t0.slices.colours[0] = -9;
        t0.slices.grids = {0, 1000, 1}; // odd length -> trailing element dropped

        // Track 1: low-side / negative / NaN overflows + legacy negative depth promotion
        auto& t1 = p->scenes[0].tracks[1];
        t1.ampEnv.decay = -0.5;
        t1.ampEnv.sustain = std::numeric_limits<double>::quiet_NaN();
        t1.lfo.speed = std::numeric_limits<double>::quiet_NaN();
        t1.lfo.destination = "track.pan";
        t1.lfo.depth = -150;
        t1.lfo.phaseOffset = -5;
        t1.lfo.randomSeedCount = -10;
        t1.slices.gridCount = 0;
        t1.slices.windowOffset = -3;

        store::DecodeReport report;
        store::sanitizeProject(*p, report);

        // P2-17: ampEnv.{decay, sustain}
        CHECK(t0.ampEnv.decay == 0.0);
        CHECK(t0.ampEnv.sustain == 1.0);
        CHECK(t1.ampEnv.decay == 0.0);
        CHECK(t1.ampEnv.sustain == 1.0);
        CHECK(hasWarningContaining(report, "scenes[0].tracks[0].ampEnv.decay"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[0].ampEnv.sustain"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[1].ampEnv.decay"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[1].ampEnv.sustain"));

        // P2-18: lfo.{triggerMode, triggerOn, syncTable, speed, depth, phaseOffset, randomSeedCount}
        CHECK(t0.lfo.triggerMode == model::LfoTriggerMode::Retrigger);
        CHECK(t0.lfo.triggerOn == model::LfoTriggerOn::Pad);
        CHECK(t0.lfo.syncTable == model::lfo::SyncTable::Steps);
        CHECK(t0.lfo.speed == Catch::Approx(static_cast<double>(model::lfo::kKnobMax)));
        CHECK(t0.lfo.depth == 127);
        CHECK(t0.lfo.phaseOffset == 127);
        CHECK(t0.lfo.randomSeedCount == 127);
        CHECK(t1.lfo.speed == Catch::Approx(21.0));
        CHECK(t1.lfo.targets[0].destination == "track.pan");
        CHECK(t1.lfo.targets[0].depth == -100);
        CHECK(t1.lfo.depth == 0);
        CHECK(t1.lfo.phaseOffset == 0);
        CHECK(t1.lfo.randomSeedCount == 0);
        CHECK(hasWarningContaining(report, "scenes[0].tracks[0].lfo.triggerMode"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[0].lfo.triggerOn"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[0].lfo.syncTable"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[0].lfo.speed"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[0].lfo.depth"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[0].lfo.phaseOffset"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[0].lfo.randomSeedCount"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[1].lfo.speed"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[1].lfo.depth"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[1].lfo.phaseOffset"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[1].lfo.randomSeedCount"));

        // P2-19: slices.{gridCount, windowOffset, colours, grids}
        CHECK(t0.slices.gridCount == model::slice::kTableSlices);
        CHECK(t0.slices.windowOffset == model::slice::kTableSlices - 1);
        REQUIRE(t0.slices.colours.size() == static_cast<std::size_t>(model::slice::kTableSlices));
        CHECK(t0.slices.colours[0] == -1);
        CHECK(t0.slices.colours[1] == model::kPaletteColours - 1);
        CHECK(t0.slices.grids == std::vector<std::int64_t>{0, 1000});
        CHECK(t1.slices.gridCount == 1);
        CHECK(t1.slices.windowOffset == 0);
        CHECK(hasWarningContaining(report, "scenes[0].tracks[0].slices.gridCount"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[0].slices.windowOffset"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[0].slices.colours"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[0].slices.grids"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[1].slices.gridCount"));
        CHECK(hasWarningContaining(report, "scenes[0].tracks[1].slices.windowOffset"));
    }

    SECTION("valid ampEnv, lfo, and slices values round-trip through CBOR + sanitizeProject with zero warnings")
    {
        auto p = model::newProject();
        auto& tr = p->scenes[2].tracks[3];
        tr.ampEnv.decay = 0.35;
        tr.ampEnv.sustain = 0.72;
        tr.lfo.triggerMode = model::LfoTriggerMode::OneShot;
        tr.lfo.triggerOn = model::LfoTriggerOn::Both;
        tr.lfo.syncTable = model::lfo::SyncTable::Musical;
        tr.lfo.speed = 64.5;
        tr.lfo.depth = 90;
        tr.lfo.phaseOffset = 48;
        tr.lfo.randomSeedCount = 19;
        tr.lfo.targets[0] = model::LfoTarget{"track.volume", static_cast<std::int8_t>(90), 0, 0u, {}};
        tr.slices.gridCount = 32;
        tr.slices.windowOffset = 15;
        tr.slices.colours = {-1, 0, 7, model::kPaletteColours - 1};
        tr.slices.grids = {0, 1024, 1, 2048};

        const auto encoded = store::cbor::encode(store::toCbor(*p));
        auto decoded = store::cbor::decode(encoded);
        REQUIRE(decoded.ok());

        auto back = std::make_unique<model::Project>();
        store::DecodeReport report;
        store::fromCbor(decoded.value(), *back, report);
        store::sanitizeProject(*back, report);

        CHECK(report.warnings.empty());
        const auto& out = back->scenes[2].tracks[3];
        CHECK(out.ampEnv == tr.ampEnv);
        CHECK(out.lfo.triggerMode == tr.lfo.triggerMode);
        CHECK(out.lfo.triggerOn == tr.lfo.triggerOn);
        CHECK(out.lfo.syncTable == tr.lfo.syncTable);
        CHECK(out.lfo.speed == Catch::Approx(tr.lfo.speed));
        CHECK(out.lfo.depth == tr.lfo.depth);
        CHECK(out.lfo.phaseOffset == tr.lfo.phaseOffset);
        CHECK(out.lfo.randomSeedCount == tr.lfo.randomSeedCount);
        CHECK(out.lfo.targets == tr.lfo.targets);
        CHECK(out.slices == tr.slices);
    }
}

TEST_CASE("audit-v1 M16: ModelCodec sanitizeProject and sanitizeEffectSlot clamp NaN/Inf/out-of-range FX params",
          "[services][audit-v1][codec]")
{
    const double qnan = std::numeric_limits<double>::quiet_NaN();
    const double pinf = std::numeric_limits<double>::infinity();

    auto poisonParams = [&](std::array<double, base::kKnobs>& params)
    {
        params[0] = qnan;
        params[1] = pinf;
        params[2] = -0.5;
        params[3] = 1.5;
        params[4] = 0.25;
        params[5] = 0.75;
    };
    auto checkClamped = [](const std::array<double, base::kKnobs>& params)
    {
        CHECK(params[0] == 0.0);
        CHECK(params[1] == 0.0);
        CHECK(params[2] == 0.0);
        CHECK(params[3] == 1.0);
        CHECK(params[4] == Catch::Approx(0.25));
        CHECK(params[5] == Catch::Approx(0.75));
    };

    auto p = model::newProject();
    auto& trackFx = p->scenes[0].tracks[0].chainSlot(0);
    trackFx.type = model::EffectType::Chorus;
    poisonParams(trackFx.params);

    model::EffectSettings mem{};
    mem.type = model::EffectType::Reverb;
    poisonParams(mem.params);
    trackFx.memory.push_back(mem);

    p->sendChainSlot(0).type = model::EffectType::SendDelay;
    poisonParams(p->sendChainSlot(0).params);

    p->sendBChainSlot(0).type = model::EffectType::Reverb;
    poisonParams(p->sendBChainSlot(0).params);

    p->masterChainSlot(0).type = model::EffectType::StudioEq;
    poisonParams(p->masterChainSlot(0).params);

    p->scenes[0].bus.deviceChain[0].type = model::EffectType::Compressor;
    poisonParams(p->scenes[0].bus.deviceChain[0].params);

    store::DecodeReport report;
    store::sanitizeProject(*p, report);

    CHECK(report.warnings.size() >= 24u);
    checkClamped(p->scenes[0].tracks[0].chainSlot(0).params);
    REQUIRE(p->scenes[0].tracks[0].chainSlot(0).memory.size() == 1u);
    checkClamped(p->scenes[0].tracks[0].chainSlot(0).memory[0].params);
    checkClamped(p->sendChainSlot(0).params);
    checkClamped(p->sendBChainSlot(0).params);
    checkClamped(p->masterChainSlot(0).params);
    checkClamped(p->scenes[0].bus.deviceChain[0].params);

    // Direct sanitizeEffectSlot check as well.
    model::EffectSlot standalone{};
    standalone.type = model::EffectType::Distortion;
    poisonParams(standalone.params);
    store::DecodeReport slotReport;
    store::sanitizeEffectSlot(standalone, "standalone", slotReport);
    CHECK(slotReport.warnings.size() == 4u);
    checkClamped(standalone.params);
}

TEST_CASE("audit-v1 M11: StockZip::readZip rejects traversal dot-segment entry names '..' and '.'",
          "[services][audit-v1][zip]")
{
    CHECK_FALSE(isPlainEntryName(".."));
    CHECK_FALSE(isPlainEntryName("."));

    auto makePatchedZip = [](std::string_view placeholder, std::string_view replacement)
    {
        REQUIRE(placeholder.size() == replacement.size());
        ZipEntry e;
        e.name = std::string(placeholder);
        e.data = {std::byte{'x'}, std::byte{'y'}, std::byte{'z'}};
        e.level = 0;
        auto packed = writeZip(std::span<const ZipEntry>(&e, 1));
        REQUIRE(packed.ok());
        auto bytes = std::move(packed.value());

        // Patch entry name in both local file header (offset 30) and central directory record (dirAt + 46).
        constexpr std::size_t kLocalNameOff = 30u;
        constexpr std::size_t kEndSize = 22u;
        constexpr std::size_t kCentralNameOff = 46u;
        REQUIRE(bytes.size() > kLocalNameOff + placeholder.size() + kEndSize);
        const std::size_t endOff = bytes.size() - kEndSize;
        const auto dirAt = static_cast<std::size_t>(readLe32(bytes, endOff + 16u));
        REQUIRE(dirAt + kCentralNameOff + placeholder.size() <= endOff);

        auto patchAt = [&](std::size_t off)
        {
            for (std::size_t k = 0; k < placeholder.size(); ++k)
            {
                REQUIRE(bytes[off + k] == static_cast<std::byte>(placeholder[k]));
                bytes[off + k] = static_cast<std::byte>(replacement[k]);
            }
        };
        patchAt(kLocalNameOff);
        patchAt(dirAt + kCentralNameOff);
        return bytes;
    };

    const auto dotDotZip = makePatchedZip("aa", "..");
    auto resDotDot = readZip(dotDotZip, 4096u, 4096u);
    REQUIRE_FALSE(resDotDot.ok());
    CHECK(resDotDot.error().message.find("unsafe name") != std::string::npos);

    const auto singleDotZip = makePatchedZip("a", ".");
    auto resSingleDot = readZip(singleDotZip, 4096u, 4096u);
    REQUIRE_FALSE(resSingleDot.ok());
    CHECK(resSingleDot.error().message.find("unsafe name") != std::string::npos);
}
