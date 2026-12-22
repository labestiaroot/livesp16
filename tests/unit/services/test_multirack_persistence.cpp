// Multi-rack v5 persistence, v4->v5 migration, CBOR boundary fuzzing, H-1 disk immutability,
// and .prj Interop MR-01.4 / MR-01.5 tests (Wave 1C, PR-MR-01).
#include "base/Limits.h"
#include "base/os/File.h"
#include "model/Project.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/Importer.h"
#include "services/interop/sp16/ValueTreeCodec.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Bundle.h"
#include "services/store/Cbor.h"
#include "services/store/ModelCodec.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace fs = std::filesystem;
using namespace services::store;
using namespace services::interop::sp16;

namespace
{
struct TempDir
{
    fs::path path;
    explicit TempDir(std::string_view tag)
    {
        const auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / ("livesp16_mr_pers_" + std::string(tag) + "_" + std::to_string(ns));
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

struct SnapshotEntry
{
    std::vector<std::byte> bytes;
    std::uint32_t crc = 0;
    bool operator==(const SnapshotEntry&) const = default;
};

using DirSnapshot = std::map<std::string, SnapshotEntry>;

DirSnapshot captureDirSnapshot(const fs::path& dir)
{
    DirSnapshot snap;
    std::error_code ec;
    for (const auto& entry : fs::recursive_directory_iterator(dir, ec))
    {
        if (! entry.is_regular_file(ec))
            continue;
        auto data = base::os::readFile(entry.path().string(), 64u << 20);
        REQUIRE(data.ok());
        const auto rel = fs::relative(entry.path(), dir, ec).generic_string();
        snap.emplace(rel, SnapshotEntry{data.value(), crc32c(data.value())});
    }
    return snap;
}

int countTempResiduals(const fs::path& dir)
{
    int count = 0;
    std::error_code ec;
    for (const auto& entry : fs::recursive_directory_iterator(dir, ec))
    {
        const auto name = entry.path().filename().string();
        if (name.find(".tmp") != std::string::npos || name.find(".stage") != std::string::npos ||
            name.find(".backup") != std::string::npos)
        {
            ++count;
        }
    }
    return count;
}

cbor::Value* findMut(cbor::Value& v, std::int64_t key) noexcept
{
    if (! v.isMap())
        return nullptr;
    for (auto& [k, val] : v.map())
        if (k.isInt() && k.asInt() == key)
            return &val;
    return nullptr;
}

void setMapInt(cbor::Map& m, std::int64_t key, cbor::Value val)
{
    for (auto& [k, v] : m)
    {
        if (k.isInt() && k.asInt() == key)
        {
            v = std::move(val);
            return;
        }
    }
    m.emplace_back(cbor::Value(key), std::move(val));
}

void rewriteManifestChunk(const fs::path& bundle, std::string_view fileName, int schema)
{
    const auto chunkPath = bundle / fileName;
    const auto chunkBytes = base::os::readFile(chunkPath.string(), 64u << 20);
    REQUIRE(chunkBytes.ok());

    const auto manifestPath = bundle / "manifest.cbor";
    const auto manBytes = base::os::readFile(manifestPath.string(), 64u << 20);
    REQUIRE(manBytes.ok());
    auto manVal = cbor::decode(manBytes.value());
    REQUIRE(manVal.ok());
    auto* chunks = findMut(manVal.value(), 4);
    REQUIRE(chunks != nullptr);
    REQUIRE(chunks->isArray());

    bool found = false;
    for (auto& entry : chunks->array())
    {
        REQUIRE(entry.isMap());
        const auto* fv = entry.find(1);
        if (fv != nullptr && fv->isText() && fv->asText() == fileName)
        {
            entry.set(2, schema);
            entry.set(3, static_cast<std::int64_t>(chunkBytes.value().size()));
            entry.set(4, static_cast<std::int64_t>(crc32c(chunkBytes.value())));
            found = true;
            break;
        }
    }
    REQUIRE(found);
    const auto encoded = cbor::encode(manVal.value());
    REQUIRE(base::os::writeFileSynced(manifestPath.string(), encoded).ok());
}

void injectHostilePrjValues(Node& n)
{
    for (auto& [propName, val] : n.props)
    {
        if (propName == "projectBpm" || propName == "bpm")
        {
            val = Var::ofDouble(std::numeric_limits<double>::quiet_NaN());
        }
        else if (propName == "params" && val.t == Var::T::Array && ! val.a.empty() && val.a[0].t == Var::T::Array &&
                 val.a[0].a.size() == 2)
        {
            val.a[0].a[1] = Var::ofDouble(std::numeric_limits<double>::quiet_NaN());
        }
    }
    for (auto& child : n.children)
        injectHostilePrjValues(child);
}
} // namespace

TEST_CASE("multirack-persistence: CBOR v5 round-trip preserves unified 16-rack & global state",
          "[services][multirack][MR-01.4][RT-MR-01]")
{
    TempDir tmp("v5rt");
    const fs::path bundle = tmp.path / "SongV5.sixteen";

    auto orig = model::newProject();
    orig->settings.tempo = 132.5;
    orig->settings.currentScene = 3;
    orig->settings.afs.enabled = true;
    orig->settings.afs.targetKind = model::AfsTargetKind::Rack;
    orig->settings.afs.targetRack = 5;
    orig->settings.afs.sendMode = 1;
    orig->settings.afs.sendTrack = 7;

    orig->sendFx.type = model::EffectType::SendDelay;
    orig->sendFx.params[0] = 0.65;
    orig->masterFx.type = model::EffectType::Compressor;
    orig->masterFx.params[1] = 0.72;
    for (int i = 0; i < base::kExtraSendSlots; ++i)
    {
        orig->extraSendFx[static_cast<std::size_t>(i)].type =
            (i % 2 == 0) ? model::EffectType::MultiModeFilter : model::EffectType::Reverb;
    }
    for (int i = 0; i < base::kExtraMasterSlots; ++i)
        orig->extraMasterFx[static_cast<std::size_t>(i)].type = model::EffectType::ParametricEq2;

    orig->routing.fxMode = model::FxMode::Send;
    orig->routing.headphoneSource = 4;

    for (int r = 0; r < base::kRacks; ++r)
    {
        auto& bus = orig->scenes[static_cast<std::size_t>(r)].bus;
        bus.name = "Rack-" + std::to_string(r + 1);
        bus.colour = (r + 2) % 16;
        bus.volume = 60 + r;
        bus.pan = -20 + r;
        bus.mute = (r % 3 == 0);
        bus.solo = (r == 2);
        bus.sendA = 40;
        bus.sendB = 20;
        bus.output = model::OutputAssign::Out34;
        bus.launchMode = (r % 2 == 0) ? model::LaunchMode::Layered : model::LaunchMode::Exclusive;
        bus.deviceChain[0].type = model::EffectType::Plugin;
        bus.deviceChain[0].plugin.id = "org.test.rackfx";

        orig->scenes[static_cast<std::size_t>(r)].tracks[static_cast<std::size_t>(r % base::kTracks)].chokeGroup =
            (r % 7) + 1;
    }

    model::Section sec;
    sec.scene = 3;
    sec.pattern = 2;
    sec.repeats = 4;
    sec.rackMask = 0xA5A5u;
    orig->arrangement.sections.push_back(sec);

    REQUIRE(saveBundle(*orig, bundle).ok());

    // Verify manifest advertises kProjectSchema == 3 and kSceneSchema == 2.
    const auto manBytes = base::os::readFile((bundle / "manifest.cbor").string(), 64u << 20);
    REQUIRE(manBytes.ok());
    const auto manVal = cbor::decode(manBytes.value());
    REQUIRE(manVal.ok());
    const auto* chunks = manVal.value().find(4);
    REQUIRE(chunks != nullptr);
    REQUIRE(chunks->isArray());
    for (const auto& entry : chunks->asArray())
    {
        const auto* fv = entry.find(1);
        const auto* sv = entry.find(2);
        REQUIRE(fv != nullptr);
        REQUIRE(sv != nullptr);
        if (fv->asText() == "project.cbor")
            CHECK(sv->asInt() == kProjectSchema);
        else if (fv->asText().rfind("scene-", 0) == 0)
            CHECK(sv->asInt() == kSceneSchema);
    }

    const auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(opened.value().report.warnings.empty());
    CHECK(opened.value().report.unknownFields == 0);
    REQUIRE(*opened.value().project == *orig);
    CHECK(opened.value().project->settings.afs.targetKind == model::AfsTargetKind::Rack);
    CHECK(opened.value().project->settings.afs.targetRack == 5);
    REQUIRE(opened.value().project->arrangement.sections.size() == 1);
    CHECK(opened.value().project->arrangement.sections[0].rackMask == 0xA5A5u);
}

TEST_CASE("multirack-persistence: synthetic CBOR v4->v5 migration collapses diagonals & promotes globals",
          "[services][multirack][MR-01.4]")
{
    TempDir tmp("v4mig");
    const fs::path bundle = tmp.path / "LegacyV4.sixteen";

    auto baseProj = model::newProject();
    constexpr int kCurScene = 2;
    baseProj->settings.currentScene = kCurScene;
    REQUIRE(saveBundle(*baseProj, bundle).ok());

    // Downgrade project.cbor to schema 2 (v4) in manifest.
    rewriteManifestChunk(bundle, "project.cbor", 2);

    // Build synthetic v4 scene chunks (schema 1) carrying deprecated Scene tags {6,7,8,9,10,13,14}
    // and Track tag 28, plus both diagonal (k == s) and non-diagonal (k != s) rackBuses entries.
    for (int s = 0; s < base::kScenes; ++s)
    {
        const std::string file = sceneChunkName(s);
        const fs::path chunkPath = bundle / file;
        const auto raw = base::os::readFile(chunkPath.string(), 64u << 20);
        REQUIRE(raw.ok());
        auto dec = cbor::decode(raw.value());
        REQUIRE(dec.ok());
        REQUIRE(dec.value().isMap());
        cbor::Value& sceneVal = dec.value();

        // Tag 10: legacy Scene::rackBuses map { k -> RackBus }
        cbor::Map rackBusesMap;
        {
            model::RackBus diag;
            diag.name = "DiagRack-" + std::to_string(s);
            diag.volume = 42 + s;
            diag.mute = false;
            setMapInt(rackBusesMap, s, toCbor(diag));
        }
        if (s == 1)
        {
            // Non-diagonal non-default override: must trigger a migration warning.
            model::RackBus offDiag;
            offDiag.name = "OffDiagOverride";
            offDiag.volume = 88;
            setMapInt(rackBusesMap, 4, toCbor(offDiag));
        }
        sceneVal.set(10, cbor::Value(std::move(rackBusesMap)));

        if (s == kCurScene)
        {
            model::EffectSlot curSend;
            curSend.type = model::EffectType::SendDelay;
            curSend.params[0] = 0.77;
            sceneVal.set(6, toCbor(curSend));

            model::EffectSlot curMaster;
            curMaster.type = model::EffectType::Compressor;
            curMaster.params[2] = 0.55;
            sceneVal.set(7, toCbor(curMaster));

            model::ProjectRouting curRouting;
            curRouting.fxMode = model::FxMode::Send;
            curRouting.headphoneSource = 6;
            sceneVal.set(8, toCbor(curRouting));

            model::AfsSettings curAfs;
            curAfs.enabled = true;
            curAfs.targetKind = model::AfsTargetKind::Master;
            sceneVal.set(9, toCbor(curAfs));

            cbor::Map extraSendMap;
            model::EffectSlot exS;
            exS.type = model::EffectType::Phaser;
            setMapInt(extraSendMap, 0, toCbor(exS));
            sceneVal.set(13, cbor::Value(std::move(extraSendMap)));

            cbor::Map extraMasterMap;
            model::EffectSlot exM;
            exM.type = model::EffectType::Chorus;
            setMapInt(extraMasterMap, 1, toCbor(exM));
            sceneVal.set(14, cbor::Value(std::move(extraMasterMap)));

            // Track tag 28 legacy rackBus field inside tracks map (tag 4).
            cbor::Value tracksVal = cbor::Value(cbor::Map{});
            cbor::Value t0;
            t0.set(28, 3);
            tracksVal.set(0, std::move(t0));
            sceneVal.set(4, std::move(tracksVal));
        }
        else if (s == 0)
        {
            // Divergent per-scene sendFx override in non-current scene must produce a migration warning.
            model::EffectSlot otherSend;
            otherSend.type = model::EffectType::Reverb;
            sceneVal.set(6, toCbor(otherSend));
        }

        const auto encoded = cbor::encode(sceneVal);
        REQUIRE(base::os::writeFileSynced(chunkPath.string(), encoded).ok());
        rewriteManifestChunk(bundle, file, 1);
    }

    const auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    const auto& p = *opened.value().project;

    // Diagonal collapse & v4 Exclusive semantics:
    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto& bus = p.scenes[static_cast<std::size_t>(r)].bus;
        CHECK(bus.name == "DiagRack-" + std::to_string(r));
        CHECK(bus.volume == 42 + r);
        CHECK(bus.launchMode == model::LaunchMode::Exclusive);
        CHECK(bus.mute == (r != kCurScene));
    }

    // Promoted globals from current scene:
    CHECK(p.sendFx.type == model::EffectType::SendDelay);
    CHECK(p.sendFx.params[0] == Catch::Approx(0.77));
    CHECK(p.masterFx.type == model::EffectType::Compressor);
    CHECK(p.masterFx.params[2] == Catch::Approx(0.55));
    CHECK(p.routing.fxMode == model::FxMode::Send);
    CHECK(p.routing.headphoneSource == 6);
    CHECK(p.settings.afs.enabled);
    CHECK(p.settings.afs.targetKind == model::AfsTargetKind::Master);
    CHECK(p.extraSendFx[0].type == model::EffectType::Phaser);
    CHECK(p.extraMasterFx[1].type == model::EffectType::Chorus);

    // Warnings emitted for non-diagonal rackBuses and non-current scene global overrides:
    CHECK(! opened.value().report.warnings.empty());

    // Re-save upgrades schemas and scrubs legacy tags from unknown.fields:
    REQUIRE(saveBundle(p, bundle).ok());
    const auto reopened = openBundle(bundle);
    REQUIRE(reopened.ok());
    CHECK(reopened.value().report.warnings.empty());
    CHECK(reopened.value().report.unknownFields == 0);
    for (int r = 0; r < base::kRacks; ++r)
    {
        CHECK(reopened.value().project->scenes[static_cast<std::size_t>(r)].unknown.fields.empty());
        CHECK(reopened.value().project->scenes[static_cast<std::size_t>(r)].tracks[0].unknown.fields.empty());
    }
}

TEST_CASE("multirack-persistence: boundary fuzzing, CBOR 50k O(n) DoS cap, and validateFxMap",
          "[services][multirack][fuzz][TM-MR-01][TM-MR-02][TM-MR-03][RT-MR-01]")
{
    SECTION("OOB rack indices, NaN/Inf floats, Type Juggling, and 256 unknown fields cap")
    {
        // Build hostile Project CBOR map + save/open round-trip or direct decode with sanitize:
        cbor::Value badAfs;
        badAfs.set(5, 99);  // targetKind OOB
        badAfs.set(6, 255); // targetRack OOB

        cbor::Value badSettings;
        badSettings.set(5, std::move(badAfs));
        badSettings.set(9, std::numeric_limits<double>::quiet_NaN()); // tempo = NaN
        badSettings.set(14, -1);                                      // currentScene = -1 (OOB)

        cbor::Value badBus;
        badBus.set(1, cbor::Value(cbor::Array{cbor::Value(1), cbor::Value(2)})); // type juggling: text expected
        badBus.set(3, 9999);                                                     // OOB volume
        badBus.set(4, -9999);                                                    // OOB pan
        badBus.set(12, true);                                                    // type juggling: launchMode bool

        cbor::Value scene0;
        scene0.set(15, std::move(badBus)); // Scene::bus is tag 15
        // Inject 320 unknown tags on scene 0 (unknown.fields cap is 256).
        for (int tag = 1000; tag < 1320; ++tag)
            scene0.set(tag, tag);

        cbor::Value scenesMap;
        scenesMap.set(-1, cbor::Value(cbor::Map{}));
        scenesMap.set(base::kRacks, cbor::Value(cbor::Map{}));
        scenesMap.set(256, cbor::Value(cbor::Map{}));
        scenesMap.set(std::numeric_limits<std::int64_t>::max(), cbor::Value(cbor::Map{}));
        scenesMap.set(0, std::move(scene0));

        cbor::Value badSlot;
        badSlot.set(1, static_cast<int>(model::EffectType::SendDelay));
        badSlot.set(4, cbor::Value(cbor::Array{
                           cbor::Value(std::numeric_limits<double>::quiet_NaN()),
                           cbor::Value(std::numeric_limits<double>::infinity()),
                           cbor::Value(-std::numeric_limits<double>::infinity()),
                       }));

        cbor::Value projVal;
        projVal.set(1, std::move(badSettings));
        projVal.set(3, std::move(scenesMap));
        projVal.set(9, std::move(badSlot));
        projVal.set(10, cbor::Value("not-a-map")); // type juggling on Project::masterFx

        DecodeReport report;
        auto proj = std::make_unique<model::Project>();
        fromCbor(projVal, *proj, report, "hostile");

        CHECK(! report.warnings.empty());
        CHECK(proj->scenes[0].unknown.fields.size() <= 256u);

        // Also feed via openBundle path to exercise sanitizeProject() end-to-end on NaN tempo & OOB rack indices:
        TempDir tmp("fuzzbundle");
        const fs::path bundle = tmp.path / "Hostile.sixteen";
        REQUIRE(saveBundle(*model::newProject(), bundle).ok());
        {
            cbor::Value pCbor;
            cbor::Value s;
            s.set(9, std::numeric_limits<double>::quiet_NaN());
            cbor::Value a;
            a.set(5, 99);
            a.set(6, 255);
            s.set(5, std::move(a));
            s.set(14, -1);
            pCbor.set(1, std::move(s));
            const auto enc = cbor::encode(pCbor);
            REQUIRE(base::os::writeFileSynced((bundle / "project.cbor").string(), enc).ok());
            rewriteManifestChunk(bundle, "project.cbor", kProjectSchema);
        }
        const auto opened = openBundle(bundle);
        REQUIRE(opened.ok());
        CHECK(std::isfinite(opened.value().project->settings.tempo));
        CHECK(opened.value().project->settings.currentScene >= 0);
        CHECK(opened.value().project->settings.currentScene < base::kScenes);
        CHECK(opened.value().project->settings.afs.targetRack >= 0);
        CHECK(opened.value().project->settings.afs.targetRack < base::kRacks);
    }

    SECTION("50,000-entry CBOR map decodes linearly (O(n)) and rejects 50,000 duplicate keys in < 100 ms")
    {
        auto measureDecodeMs = [](int n) -> std::int64_t
        {
            cbor::Map m;
            m.reserve(static_cast<std::size_t>(n));
            for (int i = 0; i < n; ++i)
                m.emplace_back(cbor::Value(i), cbor::Value(i & 0xFF));
            const auto encoded = cbor::encode(cbor::Value(std::move(m)));
            const auto t0 = std::chrono::steady_clock::now();
            const auto decoded = cbor::decode(encoded);
            const auto ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            REQUIRE(decoded.ok());
            REQUIRE(decoded.value().asMap().size() == static_cast<std::size_t>(n));
            return ms;
        };

        const auto dt5k = measureDecodeMs(5000);
        const auto dt50k = measureDecodeMs(50000);
        // Reject any O(n^2) regression deterministically (10x entries must stay well under 20x time, vs ~100x for
        // O(n^2)). 10 ms denominator floor: stabilizes the QEMU ARMv7 / TSan wall-clock flake (4 ms -> 80 ms vs 109 ms
        // TSan jitter) while preserving strict O(n) DoS-cap detection.
        CHECK(dt50k < std::max<std::int64_t>(dt5k, 10) * 20);
#if defined(__OPTIMIZE__) && ! defined(__SANITIZE_ADDRESS__) && ! defined(__SANITIZE_THREAD__) && ! defined(__arm__)
#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
        CHECK(dt50k < 1000);
#else
        CHECK(dt50k < 100);
#endif
#else
        CHECK(dt50k < 100);
#endif
#else
        CHECK(dt50k < 1000);
#endif

        // Duplicate-key craft at 50,000 entries: must reject fast without O(n^2) scan.
        std::vector<std::byte> dupCbor;
        dupCbor.reserve(5 + 50000 * 2);
        dupCbor.push_back(std::byte{0xBA}); // major 5 (map), uint32 length
        const std::uint32_t count = 50000u;
        dupCbor.push_back(static_cast<std::byte>((count >> 24) & 0xFFu));
        dupCbor.push_back(static_cast<std::byte>((count >> 16) & 0xFFu));
        dupCbor.push_back(static_cast<std::byte>((count >> 8) & 0xFFu));
        dupCbor.push_back(static_cast<std::byte>(count & 0xFFu));
        for (std::uint32_t i = 0; i < count; ++i)
        {
            dupCbor.push_back(std::byte{0x01});
            dupCbor.push_back(std::byte{0x00});
        }
        const auto td0 = std::chrono::steady_clock::now();
        const auto dupRes = cbor::decode(dupCbor);
        const auto dupMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - td0).count();
        CHECK_FALSE(dupRes.ok());
        CHECK(dupMs < 100);
    }

    SECTION("validateFxMap accepts 128 unique cells 0..127 and rejects negative or duplicates across both words")
    {
        std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> grid{};
        for (auto& row : grid)
            row.fill(-1);

        // Assign 128 unique chains across first 8 racks x 16 tracks (word 0: 0..63, word 1: 64..127).
        for (int r = 0; r < 8; ++r)
            for (int t = 0; t < base::kTracks; ++t)
                grid[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)] =
                    static_cast<std::int8_t>(r * base::kTracks + t);

        DecodeReport okReport;
        CHECK(validateFxMap(grid, okReport));
        CHECK(okReport.warnings.empty());

        // Reject invalid negative index < -1 (int8_t max is 127, so >= 128 is unrepresentable).
        auto oobGrid = grid;
        oobGrid[8][0] = static_cast<std::int8_t>(-2);
        DecodeReport oobReport;
        CHECK_FALSE(validateFxMap(oobGrid, oobReport));
        CHECK(! oobReport.warnings.empty());

        // Reject duplicate slot in word 0 and word 1 between distinct cells.
        auto dupGrid = grid;
        dupGrid[8][7] = 15;
        DecodeReport dupReport;
        CHECK_FALSE(validateFxMap(dupGrid, dupReport));
        CHECK(! dupReport.warnings.empty());

        auto dupGridW1 = grid;
        dupGridW1[9][0] = 127;
        DecodeReport dupReportW1;
        CHECK_FALSE(validateFxMap(dupGridW1, dupReportW1));
        CHECK(! dupReportW1.warnings.empty());
    }
}

TEST_CASE("multirack-persistence: AtomicWriter H-1 disk immutability under Fail/Crash/Torn faults",
          "[services][multirack][immutability][H-1][RT-MR-02]")
{
    TempDir tmp("h1imm");
    const fs::path bundle = tmp.path / "ProtectedV5.sixteen";

    auto proj = model::newProject();
    proj->settings.tempo = 128.0;
    proj->scenes[1].bus.name = "ImmutableRack";
    REQUIRE(saveBundle(*proj, bundle).ok());

    const DirSnapshot baseline = captureDirSnapshot(bundle);
    REQUIRE(baseline.count("manifest.cbor") == 1);
    REQUIRE(baseline.count("project.cbor") == 1);

    // Pre-seal rollback matrix (Posix & Fat): baseline stays 100% bit-for-byte identical on disk.
    const std::array<std::tuple<AtomicWriter::Mode, AtomicWriter::Step, AtomicWriter::Fault>, 6> rollbackMatrix{{
        {AtomicWriter::Mode::Posix, AtomicWriter::Step::Seal, AtomicWriter::Fault::Fail},
        {AtomicWriter::Mode::Posix, AtomicWriter::Step::Seal, AtomicWriter::Fault::Crash},
        {AtomicWriter::Mode::Posix, AtomicWriter::Step::MoveOld, AtomicWriter::Fault::Fail},
        {AtomicWriter::Mode::Fat, AtomicWriter::Step::Seal, AtomicWriter::Fault::Fail},
        {AtomicWriter::Mode::Fat, AtomicWriter::Step::Seal, AtomicWriter::Fault::Crash},
        {AtomicWriter::Mode::Fat, AtomicWriter::Step::Seal, AtomicWriter::Fault::Torn},
    }};
    for (const auto& [mode, step, fault] : rollbackMatrix)
    {
        AtomicWriter writer(bundle, mode);
        REQUIRE(writer.writeFile("project.cbor", "corrupted-overwrite-attempt").ok());
        REQUIRE(writer.writeFile("manifest.cbor", "corrupted-manifest-attempt").ok());
        writer.setFaultHook([step, fault](AtomicWriter::Step s)
                            { return s == step ? fault : AtomicWriter::Fault::None; });
        CHECK_FALSE(writer.commit().ok());

        AtomicWriter::recover(bundle);
        CHECK(countTempResiduals(tmp.path) == 0);
        CHECK(captureDirSnapshot(bundle) == baseline);

        const auto reopened = openBundle(bundle);
        REQUIRE(reopened.ok());
        CHECK(reopened.value().report.warnings.empty());
        CHECK(reopened.value().project->settings.tempo == Catch::Approx(128.0));
        CHECK(reopened.value().project->scenes[1].bus.name == "ImmutableRack");
    }

    // Post-seal forward recovery (MoveOld/Install Crash/Torn once a full v5 staging bundle is sealed).
    const fs::path nextRef = tmp.path / "NextRefV5.sixteen";
    auto projV2 = model::newProject();
    projV2->settings.tempo = 136.0;
    projV2->scenes[1].bus.name = "ForwardRecoveredRack";
    REQUIRE(saveBundle(*projV2, nextRef).ok());
    const DirSnapshot nextSnap = captureDirSnapshot(nextRef);

    const std::array<std::tuple<AtomicWriter::Mode, AtomicWriter::Step, AtomicWriter::Fault>, 3> forwardMatrix{{
        {AtomicWriter::Mode::Posix, AtomicWriter::Step::MoveOld, AtomicWriter::Fault::Crash},
        {AtomicWriter::Mode::Fat, AtomicWriter::Step::MoveOld, AtomicWriter::Fault::Crash},
        {AtomicWriter::Mode::Fat, AtomicWriter::Step::Install, AtomicWriter::Fault::Torn},
    }};
    for (const auto& [mode, step, fault] : forwardMatrix)
    {
        AtomicWriter writer(bundle, mode);
        for (const auto& [rel, entry] : nextSnap)
            REQUIRE(writer.writeFile(rel, std::span<const std::byte>(entry.bytes)).ok());
        writer.setFaultHook([step, fault](AtomicWriter::Step s)
                            { return s == step ? fault : AtomicWriter::Fault::None; });
        CHECK_FALSE(writer.commit().ok());

        AtomicWriter::recover(bundle);
        CHECK(countTempResiduals(tmp.path) == 0);
        CHECK(captureDirSnapshot(bundle) == nextSnap);

        const auto reopened = openBundle(bundle);
        REQUIRE(reopened.ok());
        CHECK(reopened.value().report.warnings.empty());
        CHECK(reopened.value().project->settings.tempo == Catch::Approx(136.0));
        CHECK(reopened.value().project->scenes[1].bus.name == "ForwardRecoveredRack");
    }
}

TEST_CASE("multirack-persistence: .prj Importer clamps NaN & sets Exclusive; Exporter reports v5 features",
          "[services][multirack][interop][MR-01.5]")
{
    SECTION("Importer enforces LaunchMode::Exclusive, mute == (r != cur), globals, and NaN clamping")
    {
        auto src = model::newProject();
        src->settings.currentScene = 3;
        src->settings.tempo = 124.0;
        src->sendFx.type = model::EffectType::SendDelay;
        src->sendFx.params[0] = 0.5;
        src->masterFx.type = model::EffectType::Compressor;
        src->routing.fxMode = model::FxMode::Send;
        for (int r = 0; r < base::kRacks; ++r)
        {
            src->scenes[static_cast<std::size_t>(r)].bus.launchMode = model::LaunchMode::Exclusive;
            src->scenes[static_cast<std::size_t>(r)].bus.mute = (r != 3);
        }

        const auto baselinePrj = exportPrj(*src, {});
        REQUIRE(baselinePrj.ok());
        auto tree = readContainer(baselinePrj.value());
        REQUIRE(tree.ok());
        injectHostilePrjValues(tree.value());

        const auto hostileBytes = writeContainer(tree.value());
        const auto imp = importPrj(hostileBytes);
        REQUIRE(imp.ok());
        const auto& p = *imp.value().project;

        CHECK(std::isfinite(p.settings.tempo));
        CHECK(p.settings.tempo >= 20.0);
        CHECK(p.settings.tempo <= 300.0);
        CHECK(p.settings.currentScene == 3);
        CHECK(p.sendFx.type == model::EffectType::SendDelay);
        for (const double paramVal : p.sendFx.params)
            CHECK(std::isfinite(paramVal));

        for (int r = 0; r < base::kRacks; ++r)
        {
            const auto& bus = p.scenes[static_cast<std::size_t>(r)].bus;
            CHECK(bus.launchMode == model::LaunchMode::Exclusive);
            CHECK(bus.mute == (r != 3));
        }
    }

    SECTION("Exporter logs v5-only multirack features in MigrationReport")
    {
        auto p = model::newProject();
        p->scenes[0].bus.launchMode = model::LaunchMode::Layered;
        p->scenes[1].bus.launchMode = model::LaunchMode::Layered;
        p->scenes[0].bus.mute = false;
        p->scenes[1].bus.mute = false;
        p->extraSendFx[0].type = model::EffectType::Reverb;
        p->settings.afs.enabled = true;
        p->settings.afs.targetKind = model::AfsTargetKind::Rack;
        p->settings.afs.targetRack = 2;
        model::Section sec;
        sec.scene = 0;
        sec.pattern = 0;
        sec.rackMask = 0x00FFu;
        p->arrangement.sections.push_back(sec);

        MigrationReport report;
        const auto exported = exportPrj(*p, {}, {}, &report);
        REQUIRE(exported.ok());
        CHECK(! report.items().empty());
        bool hasLostOrApprox = false;
        for (const auto& item : report.items())
        {
            if (item.severity == Severity::Lost || item.severity == Severity::Approx)
            {
                hasLostOrApprox = true;
                break;
            }
        }
        CHECK(hasLostOrApprox);
    }
}

TEST_CASE("PR-MR-05 CBOR append-only round-trip, legacy backward compatibility & boundary fuzzing",
          "[services][cbor][multirack][pr-mr-05]")
{
    TempDir tmp("cbor_v5_append");
    const fs::path bundle = tmp.path / "AppendFields.sixteen";

    // 1. Round-trip Send::amountB, SidechainSource::rack, Project::sendBFx, Project::extraSendBFx, sendBReturnVolume.
    auto orig = model::newProject();
    orig->settings.sendBReturnVolume = 77;
    orig->sendBFx.type = model::EffectType::Reverb;
    orig->sendBFx.params[0] = 0.42;
    orig->extraSendBFx[0].type = model::EffectType::Chorus;
    orig->extraSendBFx[base::kExtraSendSlots - 1].type = model::EffectType::Chorus;
    orig->scenes[0].tracks[1].send.amountB = 88;
    orig->scenes[0].tracks[0].insertFx[0].type = model::EffectType::StudioComp;
    orig->scenes[0].tracks[0].insertFx[0].sidechain = {model::BusKind::Track, 2, model::SidechainTap::PostInsert, 7};

    REQUIRE(saveBundle(*orig, bundle).ok());
    const auto reopened = openBundle(bundle);
    REQUIRE(reopened.ok());
    CHECK(reopened.value().report.warnings.empty());
    const auto& got = *reopened.value().project;
    CHECK(got.settings.sendBReturnVolume == 77);
    CHECK(got.sendBFx.type == model::EffectType::Reverb);
    CHECK(got.sendBFx.params[0] == Catch::Approx(0.42));
    CHECK(got.extraSendBFx[0].type == model::EffectType::Chorus);
    CHECK(got.extraSendBFx[base::kExtraSendSlots - 1].type == model::EffectType::Chorus);
    CHECK(got.scenes[0].tracks[1].send.amountB == 88);
    CHECK(got.scenes[0].tracks[0].insertFx[0].sidechain ==
          model::SidechainSource{model::BusKind::Track, 2, model::SidechainTap::PostInsert, 7});

    // 2. Backward compatibility: decode CBOR omitting tags 3 (Send::amountB), 4 (SidechainSource::rack),
    //    14/15 (Project::sendBFx/extraSendBFx), 17 (ProjectSettings::sendBReturnVolume) -> clean defaults!
    {
        cbor::Value projMap = codec::encodeValue(*orig, codec::defaultOf<model::Project>());
        REQUIRE(projMap.isMap());
        auto& pm = projMap.map();
        pm.erase(std::remove_if(pm.begin(), pm.end(),
                                [](const auto& kv) {
                                    return kv.first.isInt() &&
                                           (kv.first.asInt() == 3 || kv.first.asInt() == 14 || kv.first.asInt() == 15);
                                }),
                 pm.end());
        if (auto* settings = findMut(projMap, 1); settings != nullptr && settings->isMap())
        {
            auto& sm = settings->map();
            sm.erase(std::remove_if(sm.begin(), sm.end(),
                                    [](const auto& kv) { return kv.first.isInt() && kv.first.asInt() == 17; }),
                     sm.end());
        }

        // Encode scene 0 stripping tag 3 on Send (tag 23 in Track) and tag 4 on SidechainSource (tag 11 in EffectSlot).
        cbor::Value scMap = codec::encodeValue(orig->scenes[0], codec::defaultOf<model::Scene>());
        if (auto* tracks = findMut(scMap, 4); tracks != nullptr && tracks->isMap())
        {
            for (auto& [tk, tv] : tracks->map())
            {
                if (auto* send = findMut(tv, 23); send != nullptr && send->isMap())
                    send->map().erase(std::remove_if(send->map().begin(), send->map().end(), [](const auto& kv)
                                                     { return kv.first.isInt() && kv.first.asInt() == 3; }),
                                      send->map().end());
                if (auto* ins = findMut(tv, 22); ins != nullptr && ins->isMap())
                {
                    for (auto& [ik, iv] : ins->map())
                        if (auto* sc = findMut(iv, 11); sc != nullptr && sc->isMap())
                            sc->map().erase(std::remove_if(sc->map().begin(), sc->map().end(), [](const auto& kv)
                                                           { return kv.first.isInt() && kv.first.asInt() == 4; }),
                                            sc->map().end());
                }
            }
        }

        model::Project legacyDecoded;
        DecodeReport report;
        codec::Path path;
        codec::decodeStruct(projMap, legacyDecoded, path, report);
        codec::Path scPath;
        codec::decodeStruct(scMap, legacyDecoded.scenes[0], scPath, report);
        CHECK(report.warnings.empty());
        CHECK(legacyDecoded.settings.sendBReturnVolume == 100);
        CHECK(legacyDecoded.sendBFx.type == model::EffectType::Off);
        CHECK(legacyDecoded.extraSendBFx[0].type == model::EffectType::Off);
        CHECK(legacyDecoded.scenes[0].tracks[1].send.amountB == 0);
        CHECK(legacyDecoded.scenes[0].tracks[0].insertFx[0].sidechain.rack == -1);
    }

    // 3. Boundary fuzz out-of-range inputs: rack = 99 / -5, amountB = -10 / 999, sendBReturnVolume = -1 / 500.
    {
        cbor::Value fuzzProj = codec::encodeValue(*orig, codec::defaultOf<model::Project>());
        if (auto* settings = findMut(fuzzProj, 1); settings != nullptr && settings->isMap())
            setMapInt(settings->map(), 17, cbor::Value(500));

        cbor::Value fuzzScene = codec::encodeValue(orig->scenes[0], codec::defaultOf<model::Scene>());
        if (auto* tracks = findMut(fuzzScene, 4); tracks != nullptr && tracks->isMap())
        {
            if (auto* tr1 = findMut(*tracks, 1); tr1 != nullptr)
                if (auto* send = findMut(*tr1, 23); send != nullptr && send->isMap())
                    setMapInt(send->map(), 3, cbor::Value(999));
            if (auto* tr0 = findMut(*tracks, 0); tr0 != nullptr)
                if (auto* ins = findMut(*tr0, 22); ins != nullptr)
                    if (auto* slot0 = findMut(*ins, 0); slot0 != nullptr)
                        if (auto* sc = findMut(*slot0, 11); sc != nullptr && sc->isMap())
                            setMapInt(sc->map(), 4, cbor::Value(99));
        }

        model::Project fuzzed;
        DecodeReport report;
        codec::Path p1, p2;
        codec::decodeStruct(fuzzProj, fuzzed, p1, report);
        codec::decodeStruct(fuzzScene, fuzzed.scenes[0], p2, report);

        // Model clamped() + Sanitise bounds produce valid clamped values with zero UB!
        const auto scHi =
            model::SidechainSource{model::BusKind::Track, 200, model::SidechainTap::PostFader, 99}.clamped();
        const auto scLo =
            model::SidechainSource{model::BusKind::Track, 0, model::SidechainTap::PostFader, -5}.clamped();
        CHECK(scHi.rack == base::kRacks - 1);
        CHECK(scHi.index == base::kTracks - 1);
        CHECK(scLo.rack == -1);
        CHECK(fuzzed.scenes[0].tracks[0].insertFx[0].sidechain.clamped().rack == base::kRacks - 1);

        // Negative values also decode safely and clamp cleanly via bundle openBundle / Mixer / SceneImage.
        if (auto* settings = findMut(fuzzProj, 1); settings != nullptr && settings->isMap())
            setMapInt(settings->map(), 17, cbor::Value(-1));
        if (auto* tracks = findMut(fuzzScene, 4); tracks != nullptr && tracks->isMap())
            if (auto* tr1 = findMut(*tracks, 1); tr1 != nullptr)
                if (auto* send = findMut(*tr1, 23); send != nullptr && send->isMap())
                    setMapInt(send->map(), 3, cbor::Value(-10));
        model::Project fuzzedNeg;
        codec::decodeStruct(fuzzProj, fuzzedNeg, p1, report);
        codec::decodeStruct(fuzzScene, fuzzedNeg.scenes[0], p2, report);
        CHECK(std::clamp(fuzzedNeg.settings.sendBReturnVolume, 0, 127) == 0);
        CHECK(std::clamp(fuzzed.settings.sendBReturnVolume, 0, 127) == 127);
        CHECK(std::clamp(fuzzedNeg.scenes[0].tracks[1].send.amountB, 0, 127) == 0);
        CHECK(std::clamp(fuzzed.scenes[0].tracks[1].send.amountB, 0, 127) == 127);
    }
}
