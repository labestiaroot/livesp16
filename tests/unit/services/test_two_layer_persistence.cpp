// Two-layer persistence & compatibility contracts (PR-TWL-01):
// - .sixteen bundle CBOR round-trip (patternScope, scenePattern, trackPatterns, RackBus, Track::rackBus)
// - Legacy CBOR bundle backward compatibility & malformed CBOR boundary safety
// - Stock .prj import compatibility (Global scope, empty RackBuses, track.rackBus == -1, pattern mirroring)
// - H-1 atomic failure / read-only directory immutability boundary (zero .tmp residuals, byte + CRC-32C identical)
#include "base/os/File.h"
#include "model/Project.h"
#include "services/interop/sp16/Importer.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Bundle.h"
#include "services/store/Cbor.h"
#include "services/store/ModelCodec.h"

#include "InteropFixtures.h"

#include <catch_amalgamated.hpp>

#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <system_error>
#include <vector>

namespace
{
namespace fs = std::filesystem;
namespace cbor = services::store::cbor;
using services::store::AtomicWriter;
using services::store::DecodeReport;
using services::store::Dirty;
using services::store::openBundle;
using services::store::saveBundle;

struct ScopedScratch
{
    fs::path dir;
    std::vector<fs::path> lockedDirs;

    explicit ScopedScratch(const std::string& name) : dir(fs::path(APP_ARTIFACT_DIR) / "services" / ("twl-" + name))
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir);
    }

    ~ScopedScratch()
    {
        for (const auto& p : lockedDirs)
        {
            std::error_code ec;
            fs::permissions(p, fs::perms::owner_all, fs::perm_options::replace, ec);
        }
        std::error_code ec;
        fs::remove_all(dir, ec);
    }

    ScopedScratch(const ScopedScratch&) = delete;
    ScopedScratch& operator=(const ScopedScratch&) = delete;
};

struct BundleSnapshot
{
    std::map<std::string, std::vector<std::byte>> files;
    std::map<std::string, std::uint32_t> crcs;

    friend bool operator==(const BundleSnapshot&, const BundleSnapshot&) = default;
};

BundleSnapshot captureSnapshot(const fs::path& bundle)
{
    BundleSnapshot snap;
    REQUIRE(fs::is_directory(bundle));
    for (const auto& entry : fs::recursive_directory_iterator(bundle))
    {
        if (! entry.is_regular_file())
            continue;
        const auto rel = fs::relative(entry.path(), bundle).generic_string();
        auto bytes = base::os::readFile(entry.path().string(), 64u << 20);
        REQUIRE(bytes.ok());
        const auto crc = services::store::crc32c(bytes.value());
        snap.files.emplace(rel, std::move(bytes.value()));
        snap.crcs.emplace(rel, crc);
    }
    return snap;
}

int countTempResiduals(const fs::path& parent)
{
    int count = 0;
    for (const auto& entry : fs::directory_iterator(parent))
    {
        const auto name = entry.path().filename().string();
        if (name.find(".tmp-") != std::string::npos || name.find(".new") != std::string::npos ||
            name.find(".bak") != std::string::npos || name.find(".commit") != std::string::npos)
            ++count;
    }
    return count;
}

std::unique_ptr<model::Project> makeRichTwoLayerProject()
{
    auto p = model::newProject();
    p->settings.tempo = 128.5;
    p->settings.currentScene = 2;
    p->settings.currentPattern = 4;
    p->settings.patternScope = model::PatternScope::Track;

    for (int s = 0; s < base::kScenes; ++s)
    {
        auto& sc = p->scenes[static_cast<std::size_t>(s)];
        sc.scenePattern = static_cast<std::uint8_t>((s * 2 + 1) % base::kPatterns);
        for (int t = 0; t < base::kTracks; ++t)
            sc.trackPatterns[static_cast<std::size_t>(t)] =
                static_cast<std::uint8_t>((s + t * 3 + 2) % base::kPatterns);
    }

    auto& bus0 = p->scenes[0].bus;
    bus0.name = "Kick Bus";
    bus0.colour = 3;
    bus0.volume = 115;
    bus0.pan = -18;
    bus0.mute = true;
    bus0.solo = false;
    bus0.sendA = 32;
    bus0.sendB = 96;
    bus0.output = model::OutputAssign::Out34;
    bus0.launchQuantize = model::QuantizeUnit::Bar;
    bus0.launchMode = model::LaunchMode::Exclusive;

    auto& bus15 = p->scenes[15].bus;
    bus15.name = "Master Return";
    bus15.colour = 15;
    bus15.volume = 72;
    bus15.pan = 64;
    bus15.mute = false;
    bus15.solo = true;
    bus15.sendA = 127;
    bus15.sendB = 0;
    bus15.output = model::OutputAssign::Mono7;
    bus15.launchQuantize = model::QuantizeUnit::Off;
    bus15.launchMode = model::LaunchMode::Layered;
    return p;
}
} // namespace

TEST_CASE("two-layer persistence: .sixteen bundle round-trips pattern scopes, RackBuses and Track::rackBus",
          "[services][two-layer]")
{
    ScopedScratch scratch("roundtrip");
    const auto bundle = scratch.dir / "TwoLayer.sixteen";
    const auto p = makeRichTwoLayerProject();

    REQUIRE(saveBundle(*p, bundle).ok());
    const auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(opened.value().report.warnings.empty());
    CHECK(opened.value().report.unknownFields == 0);
    CHECK_FALSE(opened.value().readOnly);

    const auto& back = *opened.value().project;
    CHECK(back == *p);
    CHECK(back.settings.patternScope == model::PatternScope::Track);
    CHECK(back.scenes[0].bus == p->scenes[0].bus);
    CHECK(back.scenes[15].bus == p->scenes[15].bus);
    for (int s = 0; s < base::kScenes; ++s)
        for (int t = 0; t < base::kTracks; ++t)
            CHECK(back.effectivePattern(s, t) == p->effectivePattern(s, t));

    // Incremental dirty save updating only scene 2 and project settings preserves all two-layer state.
    auto modified = std::make_unique<model::Project>(back);
    modified->settings.patternScope = model::PatternScope::Scene;
    modified->scenes[2].scenePattern = 13;
    modified->scenes[2].bus.name = "Perc";
    modified->scenes[2].bus.volume = 84;

    Dirty dirty = Dirty::none();
    dirty.project = true;
    dirty.scenes.set(2);
    REQUIRE(saveBundle(*modified, bundle, {dirty, "2"}).ok());

    const auto reopened = openBundle(bundle);
    REQUIRE(reopened.ok());
    CHECK(reopened.value().report.warnings.empty());
    CHECK(*reopened.value().project == *modified);
    CHECK(reopened.value().project->effectivePattern(2, 9) == 13);
}

TEST_CASE("two-layer persistence: legacy CBOR bundle omitting two-layer fields decodes defaults cleanly",
          "[services][two-layer]")
{
    ScopedScratch scratch("legacy-cbor");
    const auto bundle = scratch.dir / "Legacy.sixteen";
    fs::create_directories(bundle);

    // Build a minimal v1/legacy CBOR project (no tag 16 patternScope) and scenes (no tags 10/11/12, no Track tag 28).
    cbor::Value projSettings(cbor::Map{});
    projSettings.set(9, 114.0); // tempo
    projSettings.set(14, 1);    // currentScene
    projSettings.set(15, 6);    // currentPattern
    cbor::Value projMap(cbor::Map{});
    projMap.set(1, projSettings);
    const auto projBytes = cbor::encode(projMap);

    cbor::Array manifestChunks;
    REQUIRE(base::os::writeFileSynced((bundle / "project.cbor").string(), projBytes).ok());
    cbor::Value projEntry(cbor::Map{});
    projEntry.set(1, "project.cbor");
    projEntry.set(2, 2); // legacy v4 project schema
    projEntry.set(3, static_cast<unsigned long long>(projBytes.size()));
    projEntry.set(4, static_cast<unsigned long long>(services::store::crc32c(projBytes)));
    manifestChunks.push_back(std::move(projEntry));

    for (int s = 0; s < base::kScenes; ++s)
    {
        cbor::Value sceneMap(cbor::Map{});
        if (s == 1)
        {
            sceneMap.set(1, "Legacy Scene");
            cbor::Value track0(cbor::Map{});
            track0.set(4, 88); // volume only; omits tag 28 rackBus
            cbor::Value tracks(cbor::Map{});
            tracks.set(0, std::move(track0));
            sceneMap.set(4, std::move(tracks));
        }
        const auto sceneBytes = cbor::encode(sceneMap);
        const auto chunkName = services::store::sceneChunkName(s);
        REQUIRE(base::os::writeFileSynced((bundle / chunkName).string(), sceneBytes).ok());

        cbor::Value sceneEntry(cbor::Map{});
        sceneEntry.set(1, chunkName);
        sceneEntry.set(2, 1); // legacy v4 scene schema
        sceneEntry.set(3, static_cast<unsigned long long>(sceneBytes.size()));
        sceneEntry.set(4, static_cast<unsigned long long>(services::store::crc32c(sceneBytes)));
        manifestChunks.push_back(std::move(sceneEntry));
    }

    cbor::Value manifest(cbor::Map{});
    manifest.set(1, services::store::kBundleFormat);
    manifest.set(2, services::store::kBundleSchema);
    manifest.set(3, "2");
    manifest.set(4, std::move(manifestChunks));
    const auto manifestBytes = cbor::encode(manifest);
    REQUIRE(base::os::writeFileSynced((bundle / "manifest.cbor").string(), manifestBytes).ok());

    const auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(opened.value().report.warnings.empty());
    CHECK(opened.value().report.unknownFields == 0);
    CHECK_FALSE(opened.value().readOnly);

    const auto& p = *opened.value().project;
    CHECK(p.settings.tempo == 114.0);
    CHECK(p.settings.currentScene == 1);
    CHECK(p.settings.currentPattern == 6);
    CHECK(p.settings.patternScope == model::PatternScope::Global);
    CHECK(p.scenes[1].name == "Legacy Scene");
    CHECK(p.scenes[1].tracks[0].volume == 88);

    model::RackBus expectedDefaultBus{};
    expectedDefaultBus.launchMode = model::LaunchMode::Exclusive;
    for (int s = 0; s < base::kScenes; ++s)
    {
        const auto& sc = p.scenes[static_cast<std::size_t>(s)];
        CHECK(sc.scenePattern == 0);
        expectedDefaultBus.mute = (s != p.settings.currentScene);
        CHECK(sc.bus == expectedDefaultBus);
        for (int t = 0; t < base::kTracks; ++t)
            CHECK(sc.trackPatterns[static_cast<std::size_t>(t)] == 0);
    }

    // Malformed CBOR values on Rack/pattern tags emit warnings and retain defaults safely.
    cbor::Value badScene(cbor::Map{});
    badScene.set(15, cbor::Array{1, 2, 3}); // bus: expects map, got array
    badScene.set(11, "bad");                // scenePattern: expects uint8, got text
    badScene.set(12, cbor::Map{{0, 1}});    // trackPatterns: expects array, got map
    cbor::Value badTrack(cbor::Map{});
    badTrack.set(3, "not-an-int"); // chokeGroup: expects int, got text
    badScene.set(4, cbor::Map{{0, std::move(badTrack)}});

    DecodeReport dmgReport;
    model::Scene dmgScene;
    services::store::fromCbor(badScene, dmgScene, dmgReport, "scenes[0]");
    CHECK(dmgReport.warnings.size() == 4);
    CHECK(dmgScene.scenePattern == 0);
    CHECK(dmgScene.tracks[0].chokeGroup == 0);
    CHECK(dmgScene.bus == model::RackBus{});
}

TEST_CASE("two-layer persistence: stock .prj import initializes Global scope, empty RackBuses and pattern mirroring",
          "[services][two-layer][interop]")
{
    for (const char* name : {"basic", "full"})
    {
        INFO("fixture " << name);
        INTEROP_FIXTURE(g, name);
        const auto im = services::interop::sp16::importPrj(interop_test::bytesOf(g.prj));
        REQUIRE(im.ok());

        const auto& p = *im.value().project;
        CHECK(p.settings.patternScope == model::PatternScope::Global);
        const int expectedPat = std::clamp(p.settings.currentPattern, 0, base::kPatterns - 1);
        if (std::string_view(name) == "full")
            CHECK(expectedPat == 5);

        model::RackBus expectedBus{};
        expectedBus.launchMode = model::LaunchMode::Exclusive;
        for (int s = 0; s < base::kScenes; ++s)
        {
            const auto& sc = p.scenes[static_cast<std::size_t>(s)];
            CHECK(static_cast<int>(sc.scenePattern) == expectedPat);
            expectedBus.mute = (s != p.settings.currentScene);
            CHECK(sc.bus == expectedBus);
            for (int t = 0; t < base::kTracks; ++t)
            {
                CHECK(static_cast<int>(sc.trackPatterns[static_cast<std::size_t>(t)]) == expectedPat);
                CHECK(p.effectivePattern(s, t) == expectedPat);
            }
        }
    }
}

TEST_CASE("two-layer persistence: H-1 atomic failure & read-only directory keep existing bundle immutable",
          "[services][two-layer][store]")
{
    ScopedScratch scratch("h1-immutability");
    const auto bundle = scratch.dir / "Protected.sixteen";

    const auto v1 = makeRichTwoLayerProject();
    REQUIRE(saveBundle(*v1, bundle).ok());
    const BundleSnapshot snapV1 = captureSnapshot(bundle);
    REQUIRE(snapV1.files.size() == 18);

    SECTION("AtomicWriter Fault::Fail at Seal, MoveOld and Install leaves v1 byte-identical with zero .tmp residuals")
    {
        for (const auto step : {AtomicWriter::Step::Seal, AtomicWriter::Step::MoveOld, AtomicWriter::Step::Install})
        {
            INFO("fault step " << static_cast<int>(step));
            AtomicWriter w(bundle, AtomicWriter::Mode::Posix);
            REQUIRE(w.writeFile("project.cbor", "corrupt-v2-attempt").ok());
            REQUIRE(w.writeFile("scene-01.cbor", "corrupt-scene-v2").ok());
            w.setFaultHook([step](AtomicWriter::Step s)
                           { return s == step ? AtomicWriter::Fault::Fail : AtomicWriter::Fault::None; });
            const auto res = w.commit();
            CHECK_FALSE(res.ok());
            CHECK(countTempResiduals(scratch.dir) == 0);
            CHECK(captureSnapshot(bundle) == snapV1);
        }
        const auto opened = openBundle(bundle);
        REQUIRE(opened.ok());
        CHECK(*opened.value().project == *v1);
    }

    SECTION("AtomicWriter Fault::Crash and Fault::Torn before install preserve or roll forward cleanly on recovery")
    {
        // Crash during Seal: staging folder left behind, existing bundle intact; recovery removes staging.
        {
            AtomicWriter w(bundle, AtomicWriter::Mode::Posix);
            REQUIRE(w.writeFile("project.cbor", "partial-crash").ok());
            w.setFaultHook(
                [](AtomicWriter::Step s)
                { return s == AtomicWriter::Step::Seal ? AtomicWriter::Fault::Crash : AtomicWriter::Fault::None; });
            CHECK_FALSE(w.commit().ok());
        }
        AtomicWriter::recoverLeftovers(scratch.dir);
        CHECK(countTempResiduals(scratch.dir) == 0);
        CHECK(captureSnapshot(bundle) == snapV1);

        // Torn FAT rename at MoveOld before Install with v1 still in place: recovery keeps valid complete bundle.
        {
            const auto fatDir = scratch.dir / "fat-torn";
            fs::create_directories(fatDir);
            const auto fatBundle = fatDir / "Fat.sixteen";
            REQUIRE(saveBundle(*v1, fatBundle).ok());
            const auto fatSnap = captureSnapshot(fatBundle);

            AtomicWriter w(fatBundle, AtomicWriter::Mode::Fat);
            REQUIRE(w.writeFile("project.cbor", "torn-project").ok());
            w.setFaultHook(
                [](AtomicWriter::Step s)
                { return s == AtomicWriter::Step::Seal ? AtomicWriter::Fault::Crash : AtomicWriter::Fault::None; });
            CHECK_FALSE(w.commit().ok());
            AtomicWriter::recoverLeftovers(fatDir);
            CHECK(countTempResiduals(fatDir) == 0);
            CHECK(captureSnapshot(fatBundle) == fatSnap);
        }
    }

    SECTION("Read-only parent directory (0555) rejects saveBundle and leaves existing bundle byte-identical")
    {
        if (::geteuid() == 0)
            SKIP("running as root bypasses 0555 directory write restrictions");

        // Run under system temp (/tmp on WSL/Linux) so POSIX 0555 directory write restrictions are enforced by
        // ext4/tmpfs.
        const auto roRoot = fs::temp_directory_path() / ("livesp16_twl_ro_" + std::to_string(base::os::processId()));
        std::error_code prepEc;
        fs::remove_all(roRoot, prepEc);
        const auto roDir = roRoot / "readonly-parent";
        fs::create_directories(roDir);
        const auto roBundle = roDir / "Song.sixteen";
        REQUIRE(saveBundle(*v1, roBundle).ok());
        const BundleSnapshot beforeSnap = captureSnapshot(roBundle);

        auto v2 = makeRichTwoLayerProject();
        v2->settings.patternScope = model::PatternScope::Scene;
        v2->scenes[0].scenePattern = 15;
        v2->scenes[0].bus.volume = 12;

        scratch.lockedDirs.push_back(roDir);
        scratch.lockedDirs.push_back(roRoot);
        fs::permissions(roDir,
                        fs::perms::owner_read | fs::perms::owner_exec | fs::perms::group_read | fs::perms::group_exec |
                            fs::perms::others_read | fs::perms::others_exec,
                        fs::perm_options::replace);

        const auto saveRes = saveBundle(*v2, roBundle);

        // Restore 0755 immediately after the failed save attempt so inspection and teardown work cleanly.
        fs::permissions(roDir, fs::perms::owner_all, fs::perm_options::replace);

        CHECK_FALSE(saveRes.ok());
        CHECK(countTempResiduals(roDir) == 0);
        CHECK(captureSnapshot(roBundle) == beforeSnap);

        const auto opened = openBundle(roBundle);
        REQUIRE(opened.ok());
        CHECK(opened.value().report.warnings.empty());
        CHECK(*opened.value().project == *v1);
        fs::remove_all(roRoot, prepEc);
    }
}

TEST_CASE("two-layer persistence: 170-slot DeviceChain, SidechainSource and legacy tag omission",
          "[services][two-layer][device-chain]")
{
    ScopedScratch scratch("device-chain-roundtrip");
    const auto bundle = scratch.dir / "DeviceChain170.sixteen";

    auto p = model::newProject();
    auto& sc = p->scenes[1];

    // Extra Track inserts (unit 2 -> extraInsertFx[0]) with SidechainSource
    sc.tracks[0].extraInsertFx[0].type = model::EffectType::Compressor;
    sc.tracks[0].extraInsertFx[0].params = {0.2, 0.4, 0.6, 0.8, 0.1, 0.9};
    sc.tracks[0].extraInsertFx[0].sidechain = {model::BusKind::Track, 3, model::SidechainTap::PostFader};
    constexpr std::size_t kLastExtraInsert = static_cast<std::size_t>(base::kExtraInsertsPerTrack - 1);
    sc.tracks[1].extraInsertFx[kLastExtraInsert].type = model::EffectType::MultiModeFilter;
    sc.tracks[1].extraInsertFx[kLastExtraInsert].bypass = true;
    sc.tracks[1].extraInsertFx[kLastExtraInsert].sidechain = {model::BusKind::Rack, 2, model::SidechainTap::PostInsert};

    // RackBus::deviceChain[0..kRackChainMax-1]
    constexpr std::size_t kLastRackSlot = static_cast<std::size_t>(base::kRackChainMax - 1);
    sc.bus.deviceChain[0].type = model::EffectType::ParametricEq2;
    sc.bus.deviceChain[0].sidechain = {model::BusKind::Track, 5, model::SidechainTap::PreFader};
    sc.bus.deviceChain[kLastRackSlot].type = model::EffectType::Chorus;
    sc.bus.deviceChain[kLastRackSlot].params[5] = 0.55;

    // Project::extraSendFx[0..kExtraSendSlots-1] and Project::extraMasterFx[0..kExtraMasterSlots-1]
    constexpr std::size_t kLastExtraSend = static_cast<std::size_t>(base::kExtraSendSlots - 1);
    constexpr std::size_t kLastExtraMaster = static_cast<std::size_t>(base::kExtraMasterSlots - 1);
    p->extraSendFx[kLastExtraSend].type = model::EffectType::Reverb;
    p->extraSendFx[kLastExtraSend].sidechain = {model::BusKind::Track, 1, model::SidechainTap::PostFader};
    p->extraMasterFx[0].type = model::EffectType::Compressor;
    p->extraMasterFx[0].sidechain = {model::BusKind::Rack, 4, model::SidechainTap::PostFader};
    p->extraMasterFx[kLastExtraMaster].type = model::EffectType::Distortion;
    p->extraMasterFx[kLastExtraMaster].bypass = true;

    REQUIRE(saveBundle(*p, bundle).ok());
    const auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(opened.value().report.warnings.empty());
    CHECK(opened.value().report.unknownFields == 0);
    const auto& back = *opened.value().project;
    CHECK(back == *p);
    CHECK(back.scenes[1].tracks[0].extraInsertFx[0].sidechain ==
          model::SidechainSource{model::BusKind::Track, 3, model::SidechainTap::PostFader});
    CHECK(back.scenes[1].tracks[1].extraInsertFx[kLastExtraInsert].sidechain ==
          model::SidechainSource{model::BusKind::Rack, 2, model::SidechainTap::PostInsert});
    CHECK(back.scenes[1].bus.deviceChain[0].sidechain ==
          model::SidechainSource{model::BusKind::Track, 5, model::SidechainTap::PreFader});
    CHECK(back.extraSendFx[kLastExtraSend].type == model::EffectType::Reverb);
    CHECK(back.extraMasterFx[kLastExtraMaster].type == model::EffectType::Distortion);

    // Legacy CBOR omitting Track tag 29 (extraInsertFx), RackBus tag 11 (deviceChain),
    // and EffectSlot tag 11 (sidechain).
    cbor::Value legacySlot(cbor::Map{});
    legacySlot.set(1, static_cast<int>(model::EffectType::Chorus));
    legacySlot.set(7, true); // bypass

    cbor::Value legacyTrack(cbor::Map{});
    legacyTrack.set(4, 91); // volume
    legacyTrack.set(22, cbor::Map{{0, std::move(legacySlot)}});

    cbor::Value legacyRack(cbor::Map{});
    legacyRack.set(1, "LegacyRack");
    legacyRack.set(3, 80);

    cbor::Value legacyScene(cbor::Map{});
    legacyScene.set(1, "Legacy170");
    legacyScene.set(4, cbor::Map{{2, std::move(legacyTrack)}});
    legacyScene.set(15, std::move(legacyRack));

    DecodeReport report;
    auto decodedScene = std::make_unique<model::Scene>();
    services::store::fromCbor(legacyScene, *decodedScene, report, "legacy");
    CHECK(report.warnings.empty());
    CHECK(report.unknownFields == 0);
    CHECK(decodedScene->name == "Legacy170");
    CHECK(decodedScene->tracks[2].volume == 91);
    CHECK(decodedScene->tracks[2].insertFx[0].type == model::EffectType::Chorus);
    CHECK(decodedScene->tracks[2].insertFx[0].sidechain == model::SidechainSource{});
    for (int u = 0; u < base::kExtraInsertsPerTrack; ++u)
        CHECK(decodedScene->tracks[2].extraInsertFx[static_cast<std::size_t>(u)].type == model::EffectType::Off);
    for (int u = 0; u < base::kRackChainMax; ++u)
        CHECK(decodedScene->bus.deviceChain[static_cast<std::size_t>(u)].type == model::EffectType::Off);
    CHECK(decodedScene->bus.name == "LegacyRack");

    // Stock .prj import initializes all extra DeviceChain slots and SidechainSource fields cleanly.
    INTEROP_FIXTURE(g, "full");
    const auto im = services::interop::sp16::importPrj(interop_test::bytesOf(g.prj));
    REQUIRE(im.ok());
    const auto& imported = *im.value().project;
    for (int u = 0; u < base::kExtraSendSlots; ++u)
    {
        CHECK(imported.extraSendFx[static_cast<std::size_t>(u)].type == model::EffectType::Off);
        CHECK(imported.extraSendFx[static_cast<std::size_t>(u)].sidechain == model::SidechainSource{});
    }
    for (int u = 0; u < base::kExtraMasterSlots; ++u)
    {
        CHECK(imported.extraMasterFx[static_cast<std::size_t>(u)].type == model::EffectType::Off);
        CHECK(imported.extraMasterFx[static_cast<std::size_t>(u)].sidechain == model::SidechainSource{});
    }
    for (int s = 0; s < base::kScenes; ++s)
    {
        const auto& scIn = imported.scenes[static_cast<std::size_t>(s)];
        for (int u = 0; u < base::kRackChainMax; ++u)
            CHECK(scIn.bus.deviceChain[static_cast<std::size_t>(u)].type == model::EffectType::Off);
        for (int t = 0; t < base::kTracks; ++t)
            for (int u = 0; u < base::kExtraInsertsPerTrack; ++u)
                CHECK(scIn.tracks[static_cast<std::size_t>(t)].extraInsertFx[static_cast<std::size_t>(u)].type ==
                      model::EffectType::Off);
    }
}

TEST_CASE(
    "SPEC-D2-16 & SPEC-D2-17: CBOR omitted/unknown tags decode safely without corrupting project settings or disk",
    "[services][prd2][spec-d2-16][spec-d2-17]")
{
    ScopedScratch scratch("prd2-cbor-boundary");
    const auto bundle = scratch.dir / "Boundary.sixteen";
    auto proj = model::newProject();
    proj->settings.patternScope = model::PatternScope::Scene;
    proj->settings.patternQuantize = model::QuantizeUnit::Bar;
    REQUIRE(saveBundle(*proj, bundle).ok());

    const auto snapBefore = captureSnapshot(bundle);
    const auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(opened.value().project->settings.patternScope == model::PatternScope::Scene);
    CHECK(opened.value().project->settings.patternQuantize == model::QuantizeUnit::Bar);
    CHECK(countTempResiduals(scratch.dir) == 0);

    // Unknown future CBOR tags inside project.cbor are ignored cleanly (forward compat, zero crash).
    cbor::Value settings(cbor::Map{});
    settings.set(9, 124.0);  // tempo
    settings.set(999, true); // unknown future field
    cbor::Value root(cbor::Map{});
    root.set(1, std::move(settings));
    DecodeReport rep;
    auto decoded = model::newProject();
    services::store::fromCbor(root, *decoded, rep, "boundary");
    CHECK(decoded->settings.tempo == Catch::Approx(124.0));
    CHECK(rep.unknownFields >= 1);

    // Verify original bundle on disk remains byte-for-byte & CRC-32C intact with 0 .tmp residuals.
    CHECK(captureSnapshot(bundle) == snapBefore);
    CHECK(countTempResiduals(scratch.dir) == 0);
}
