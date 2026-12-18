// PR-D4 Pass 1 QA: Telemetry JSON durability (periods + atomic replace).
// Drives compiled production header app/Telemetry.h; asserts on-disk effects only.
#include "app/Telemetry.h"
#include "base/os/File.h"

#include <catch_amalgamated.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace
{
struct TempDir
{
    fs::path path;
    explicit TempDir(const char* tag)
    {
        const auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::path(APP_ARTIFACT_DIR) / "app" / (std::string("d4-") + tag + "-" + std::to_string(ns));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

int tmpResiduals(const fs::path& dir)
{
    int n = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    {
        if (it->path().filename().string().find(".tmp") != std::string::npos)
            ++n;
    }
    return n;
}

std::string readText(const fs::path& p)
{
    auto r = base::os::readFile(p.string(), 64u << 20);
    REQUIRE(r.ok());
    const auto& bytes = r.value();
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

app::TelemetrySnapshot makeSnap(std::uint64_t periods, std::uint64_t xruns)
{
    app::TelemetrySnapshot s;
    s.cores = {11, 22, 33, 44};
    s.cpuOverall = 17;
    s.dspLoad = 12.5f;
    s.xruns = xruns;
    s.periods = periods;
    s.periodFrames = 128;
    s.rssKb = 123456u;
    s.tempC = 42.5;
    s.samplePoolBytes = 111111u;
    s.onDemandFxBytes = 222222u;
    s.scene = 2;
    s.pattern = 3;
    return s;
}
} // namespace

TEST_CASE("d4 telemetry periods serialized exactly including large >32-bit values", "[d4][app][telemetry]")
{
    TempDir tmp("telemetry-periods");
    const fs::path out = tmp.path / "telemetry.json";

    constexpr std::uint64_t kLargeA = 4294967301ULL;   // 0x1_0000_0005 (> 32 bits)
    constexpr std::uint64_t kLargeB = 1099511627775ULL; // 0xFF_FFFF_FFFF (> 32 bits)
    constexpr std::uint64_t kXruns = 8589934593ULL;     // 0x2_0000_0001 (> 32 bits)

    REQUIRE(app::writeTelemetryJson(out, makeSnap(kLargeA, kXruns)));
    std::string text = readText(out);
    CHECK_FALSE(text.empty());
    CHECK(text.front() == '{');
    CHECK(text.find(std::string("\"periods\": ") + std::to_string(kLargeA)) != std::string::npos);
    CHECK(text.find(std::string("\"xruns\": ") + std::to_string(kXruns)) != std::string::npos);
    CHECK(text.find("\"temp_c\": 42.5") != std::string::npos);
    CHECK(tmpResiduals(tmp.path) == 0);

    REQUIRE(app::writeTelemetryJson(out, makeSnap(kLargeB, kXruns)));
    text = readText(out);
    CHECK(text.find(std::string("\"periods\": ") + std::to_string(kLargeB)) != std::string::npos);
    CHECK(text.find("4294967301") == std::string::npos); // old value fully replaced
    CHECK(tmpResiduals(tmp.path) == 0);
}

TEST_CASE("d4 telemetry writeTelemetryJson atomically replaces target with valid JSON, zero .tmp",
          "[d4][app][telemetry]")
{
    TempDir tmp("telemetry-atomic");
    const fs::path out = tmp.path / "sub" / "telemetry.json";

    REQUIRE(app::writeTelemetryJson(out, makeSnap(7ULL, 9ULL)));
    const std::string before = readText(out);
    REQUIRE_FALSE(before.empty());

    REQUIRE(app::writeTelemetryJson(out, makeSnap(424242ULL, 777ULL)));
    const std::string after = readText(out);
    CHECK_FALSE(after.empty());
    CHECK(after.front() == '{');
    CHECK(after.back() == '\n');
    CHECK(after.find("\"periods\": 424242") != std::string::npos);
    CHECK(after.find("\"periods\": 7\n") == std::string::npos);
    CHECK(after != before);
    CHECK(tmpResiduals(tmp.path) == 0);
    // No stray tmp next to the target even after two overwrites.
    CHECK_FALSE(fs::exists(fs::path(out.string() + ".tmp")));
}

TEST_CASE("d4 telemetry copyTelemetryToStick atomically replaces with valid JSON, zero .tmp",
          "[d4][app][telemetry]")
{
    TempDir tmp("telemetry-stick");
    const fs::path src = tmp.path / "telemetry.json";
    const fs::path stick = tmp.path / "stick";

    REQUIRE(app::writeTelemetryJson(src, makeSnap(1234567890123ULL, 5ULL)));
    const std::string srcText = readText(src);
    REQUIRE_FALSE(srcText.empty());

    std::error_code mkEc;
    fs::create_directories(stick, mkEc);
    REQUIRE(!mkEc);
    REQUIRE(app::copyTelemetryToStick(src, stick.string()));
    const fs::path dst = stick / "livesp16-telemetry.json";
    CHECK(readText(dst) == srcText);
    CHECK_FALSE(readText(dst).empty());
    CHECK(tmpResiduals(stick) == 0);
    CHECK_FALSE(fs::exists(fs::path(dst.string() + ".tmp")));

    // Second copy with new periods atomically replaces the stick copy.
    REQUIRE(app::writeTelemetryJson(src, makeSnap(9876543210987ULL, 6ULL)));
    const std::string srcText2 = readText(src);
    REQUIRE(app::copyTelemetryToStick(src, stick.string()));
    CHECK(readText(dst) == srcText2);
    CHECK(readText(dst).find("\"periods\": 9876543210987") != std::string::npos);
    CHECK(tmpResiduals(stick) == 0);
    CHECK(tmpResiduals(tmp.path) == 0);
}
TEST_CASE("d4 telemetry drop counters serialize accurately", "[d4][app][telemetry]")
{
    TempDir tmp("telemetry-drops");
    const fs::path out = tmp.path / "telemetry.json";

    app::TelemetrySnapshot s = makeSnap(1234ULL, 5678ULL);
    s.ampEnvelopeDropped = 9876543210ULL;
    s.cmdDropped = 1ULL;
    s.installDropped = 4294967301ULL;
    s.noteDropped = 0ULL;

    REQUIRE(app::writeTelemetryJson(out, s));
    const std::string text = readText(out);
    CHECK(text.find("\"amp_envelope_dropped\": 9876543210") != std::string::npos);
    CHECK(text.find("\"cmd_dropped\": 1") != std::string::npos);
    CHECK(text.find("\"install_dropped\": 4294967301") != std::string::npos);
    CHECK(text.find("\"note_dropped\": 0") != std::string::npos);
    CHECK(tmpResiduals(tmp.path) == 0);
}

TEST_CASE("d4 telemetry sample pool and on-demand fx bytes serialize accurately", "[d4][app][telemetry]")
{
    TempDir tmp("telemetry-pools");
    const fs::path out = tmp.path / "telemetry.json";

    app::TelemetrySnapshot s = makeSnap(1234ULL, 5678ULL);
    s.cores = {1, 2, 3, 4};
    s.cpuOverall = 5;
    s.dspLoad = 6.25f;
    s.periodFrames = 7;
    s.rssKb = 8;
    s.tempC = 9.5;
    s.scene = 10;
    s.pattern = 11;
    s.ampEnvelopeDropped = 12;
    s.cmdDropped = 13;
    s.installDropped = 14;
    s.noteDropped = 15;
    s.samplePoolBytes = 4294967301ULL;
    s.onDemandFxBytes = 1099511627775ULL;

    REQUIRE(app::writeTelemetryJson(out, s));
    const std::string text = readText(out);
    CHECK(text.find("\"c0\": 1") != std::string::npos);
    CHECK(text.find("\"c1\": 2") != std::string::npos);
    CHECK(text.find("\"c2\": 3") != std::string::npos);
    CHECK(text.find("\"c3\": 4") != std::string::npos);
    CHECK(text.find("\"cpu_pct\": 5") != std::string::npos);
    CHECK(text.find("\"period_frames\": 7") != std::string::npos);
    CHECK(text.find("\"rss_kb\": 8") != std::string::npos);
    CHECK(text.find("\"temp_c\": 9.5") != std::string::npos);
    CHECK(text.find("\"scene\": 10") != std::string::npos);
    CHECK(text.find("\"pattern\": 11") != std::string::npos);
    CHECK(text.find("\"amp_envelope_dropped\": 12") != std::string::npos);
    CHECK(text.find("\"cmd_dropped\": 13") != std::string::npos);
    CHECK(text.find("\"install_dropped\": 14") != std::string::npos);
    CHECK(text.find("\"note_dropped\": 15") != std::string::npos);
    CHECK(text.find("\"sample_pool_bytes\": 4294967301") != std::string::npos);
    CHECK(text.find("\"on_demand_fx_bytes\": 1099511627775") != std::string::npos);
    CHECK(tmpResiduals(tmp.path) == 0);
}

TEST_CASE("d4 telemetry auxDrops/captureGaps default to 0 and serialize as aux_drops/capture_gaps",
          "[d4][app][telemetry]")
{
    TempDir tmp("telemetry-aux");
    const fs::path out = tmp.path / "telemetry.json";

    app::TelemetrySnapshot s; // default-constructed
    CHECK(s.auxDrops == 0);
    CHECK(s.captureGaps == 0);

    s = makeSnap(42ULL, 7ULL);
    CHECK(s.auxDrops == 0);
    CHECK(s.captureGaps == 0);
    s.auxDrops = 4294967301ULL;   // > 32-bit
    s.captureGaps = 1099511627775ULL;

    REQUIRE(app::writeTelemetryJson(out, s));
    const std::string text = readText(out);
    CHECK(text.find("\"aux_drops\": 4294967301") != std::string::npos);
    CHECK(text.find("\"capture_gaps\": 1099511627775") != std::string::npos);

    // Round-trip-like check: rewriting with defaults clears the counters in JSON.
    app::TelemetrySnapshot clean = makeSnap(1ULL, 0ULL);
    REQUIRE(app::writeTelemetryJson(out, clean));
    const std::string cleanText = readText(out);
    CHECK(cleanText.find("\"aux_drops\": 0") != std::string::npos);
    CHECK(cleanText.find("\"capture_gaps\": 0") != std::string::npos);
    CHECK(tmpResiduals(tmp.path) == 0);
}

TEST_CASE("d4 telemetry SSOT pool/bridge/voice counters serialize defaults and non-zero values",
          "[d4][app][telemetry]")
{
    TempDir tmp("telemetry-ssot");
    const fs::path out = tmp.path / "telemetry.json";

    // Defaults: all 8 new SSOT fields must be present as 0.
    app::TelemetrySnapshot dflt;
    REQUIRE(app::writeTelemetryJson(out, dflt));
    const std::string defText = readText(out);
    CHECK(defText.find("\"device_pool_retire_full\": 0") != std::string::npos);
    CHECK(defText.find("\"device_pool_full_drops\": 0") != std::string::npos);
    CHECK(defText.find("\"device_pool_pooled\": 0") != std::string::npos);
    CHECK(defText.find("\"bridge_cmd_dropped\": 0") != std::string::npos);
    CHECK(defText.find("\"bridge_install_dropped\": 0") != std::string::npos);
    CHECK(defText.find("\"bridge_note_dropped\": 0") != std::string::npos);
    CHECK(defText.find("\"voice_dropped_events\": 0") != std::string::npos);
    CHECK(defText.find("\"stretch_lane_fallbacks\": 0") != std::string::npos);
    CHECK(tmpResiduals(tmp.path) == 0);

    // Non-zero (include >32-bit) values round-trip exactly into JSON.
    app::TelemetrySnapshot s = makeSnap(42ULL, 7ULL);
    s.devicePoolRetireFull = 4294967301ULL;   // > 32-bit
    s.devicePoolFullDrops = 17ULL;
    s.devicePoolPooled = 256ULL;
    s.bridgeCmdDropped = 1099511627775ULL;    // > 32-bit
    s.bridgeInstallDropped = 3ULL;
    s.bridgeNoteDropped = 99ULL;
    s.voiceDroppedEvents = 8589934593ULL;     // > 32-bit
    s.stretchLaneFallbacks = 5ULL;
    REQUIRE(app::writeTelemetryJson(out, s));
    const std::string text = readText(out);
    CHECK(text.find("\"device_pool_retire_full\": 4294967301") != std::string::npos);
    CHECK(text.find("\"device_pool_full_drops\": 17") != std::string::npos);
    CHECK(text.find("\"device_pool_pooled\": 256") != std::string::npos);
    CHECK(text.find("\"bridge_cmd_dropped\": 1099511627775") != std::string::npos);
    CHECK(text.find("\"bridge_install_dropped\": 3") != std::string::npos);
    CHECK(text.find("\"bridge_note_dropped\": 99") != std::string::npos);
    CHECK(text.find("\"voice_dropped_events\": 8589934593") != std::string::npos);
    CHECK(text.find("\"stretch_lane_fallbacks\": 5") != std::string::npos);
    CHECK(tmpResiduals(tmp.path) == 0);
}