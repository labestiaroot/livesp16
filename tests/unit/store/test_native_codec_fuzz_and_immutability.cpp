// Forensic Boundary Fuzzing & Disk-Immutability Suite for .sixteen (NativeCodec + Validate).
// Covers round-trip + adversarial malformed payloads for nestedRack, plugin, clipSlot, motionLanes,
// __proto__/constructor keys, NaN/Inf (1e309), out-of-range indices, negative/overflow sizes, path traversal,
// embedded NUL bytes, oversized arrays, and byte-identical disk immutability with zero .tmp residuals.
#include "core/model/ModelOps.h"
#include "services/store/NativeCodec.h"
#include "tests/unit/store/StoreTestSupport.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace m = core::model;
using namespace services::store;

namespace
{
std::vector<std::string> validateIssues(const m::Project& p)
{
    std::vector<std::string> issues;
    (void)m::validate(p, issues);
    return issues;
}

struct BundleSnapshot
{
    std::map<std::string, std::string> files;
    int tmpCount = 0;
};

BundleSnapshot snapshotDir(const juce::File& root)
{
    BundleSnapshot snap;
    auto all = root.findChildFiles(juce::File::findFiles, true, "*");
    for (const auto& f : all)
    {
        const auto rel = f.getRelativePathFrom(root).toStdString();
        if (rel.find(".tmp") != std::string::npos)
            ++snap.tmpCount;
        snap.files[rel] = storetest::readBytes(f);
    }
    return snap;
}

std::unique_ptr<m::Project> makeRichProject()
{
    auto p = m::newDefaultProject();
    m::SampleRef sample;
    sample.id = "s0";
    sample.path = "$Lib/kick.wav";
    sample.displayName = "kick";
    p->sampleRefs.entries.push_back(sample);

    auto& scene = p->scenes[0];
    // Track 0: NestedRack64
    {
        auto& tr = scene.tracks[0];
        tr.mode = m::TrackMode::NestedRack;
        tr.name = "DrumRack";
        m::NestedRack rack;
        m::RackCell c0;
        c0.machineKind = m::CellMachineKind::CellDrumSynth;
        c0.perCellStepCount = 11;
        c0.outputOverride = m::OutputPair::Out34;
        c0.cellMidiChannel = 10;
        c0.cellMidiNote = 36;
        c0.sampleId = "s0";
        c0.name = "Kick808";
        c0.volume = 115;
        c0.pan = -12;
        c0.mute = false;
        c0.solo = true;
        auto r1 = rack.withCell(0, c0);
        REQUIRE(r1.ok());
        m::RackCell c63;
        c63.machineKind = m::CellMachineKind::CellMidiLane;
        c63.perCellStepCount = 7;
        c63.outputOverride = m::OutputPair::PflCue;
        c63.cellMidiChannel = 2;
        c63.cellMidiNote = 99;
        c63.name = "ExtTrig";
        auto r2 = r1.value().withCell(63, c63);
        REQUIRE(r2.ok());
        tr.nestedRack = m::NestedRackPtr(r2.value());
    }

    // Track 1: PluginTrack (Tier S) + ClipSlot
    {
        auto& tr = scene.tracks[1];
        tr.mode = m::TrackMode::Plugin;
        tr.name = "AcidLead";
        tr.plugin.backend = "tier_s";
        tr.plugin.cpuTier = "S";
        tr.plugin.allowInRack64 = true;
        tr.plugin.path = "acid303";
        tr.plugin.uri = "acid303";
        tr.plugin.pluginId = "acid303";
        tr.plugin.name = "Acid 303";
        tr.plugin.presetKey = "init";
        tr.plugin.sidechainSourceTrack = 0;
        tr.plugin.midiFxIds = {"urn:midifx:arp"};

        tr.clipSlot.soundSource = m::ClipSoundSource::Clip;
        tr.clipSlot.sample = m::SampleKey{"s0"};
        tr.clipSlot.start = 128.0;
        tr.clipSlot.length = 4096.0;
        tr.clipSlot.crossfadeMs = 6.5;
        tr.clipSlot.loop = true;
        tr.clipSlot.active = true;
        tr.clipSlot.name = "LoopA";
    }

    // Pattern 0: MotionLanes
    {
        auto& pat = scene.patterns[0];
        pat.length = 16;
        m::MotionLane lane;
        lane.enabled = true;
        lane.targetParam = "track.volume";
        lane.trackIndex = 0;
        lane.smoothingMs = 25.0;
        lane.bipolar = true;
        lane.setStep(0, 0.25f, m::LockChange::Revert);
        lane.setStep(4, 0.75f, m::LockChange::Hold);
        lane.setStep(15, 1.0f, m::LockChange::Revert);
        pat.motionLanes.push_back(lane);
    }

    return p;
}
} // namespace

TEST_CASE("store: .sixteen round-trips nestedRack, plugin, clipSlot and motionLanes accurately", "[store][fuzz]")
{
    storetest::ScratchFolder scratch("native-roundtrip");
    const auto bundle = scratch / "rich.sixteen";

    auto orig = makeRichProject();
    const auto issues = validateIssues(*orig);
    INFO((issues.empty() ? std::string() : issues.front()));
    REQUIRE(issues.empty());

    REQUIRE(NativeCodec::save(*orig, bundle).ok());

    auto loaded = m::newDefaultProject();
    ImportReport report;
    REQUIRE(NativeCodec::readInto(bundle, *loaded, report).ok());
    CHECK(report.warnings.empty());
    CHECK(validateIssues(*loaded).empty());

    // Verify nestedRack round-trip
    REQUIRE(loaded->scenes[0].tracks[0].nestedRack.hasValue());
    const auto& rack = *loaded->scenes[0].tracks[0].nestedRack.get();
    CHECK(rack.cell(0).machineKind == m::CellMachineKind::CellDrumSynth);
    CHECK(rack.cell(0).perCellStepCount == 11);
    CHECK(rack.cell(0).outputOverride == m::OutputPair::Out34);
    CHECK(rack.cell(0).cellMidiChannel == 10);
    CHECK(rack.cell(0).cellMidiNote == 36);
    CHECK(rack.cell(0).name == "Kick808");
    CHECK(rack.cell(0).volume == 115);
    CHECK(rack.cell(0).pan == -12);
    CHECK(rack.cell(0).solo);
    CHECK(rack.cell(63).machineKind == m::CellMachineKind::CellMidiLane);
    CHECK(rack.cell(63).perCellStepCount == 7);
    CHECK(rack.cell(63).outputOverride == m::OutputPair::PflCue);

    // Verify plugin & clipSlot round-trip
    const auto& t1 = loaded->scenes[0].tracks[1];
    CHECK(t1.plugin.backend == "tier_s");
    CHECK(t1.plugin.cpuTier == "S");
    CHECK(t1.plugin.allowInRack64);
    CHECK(t1.plugin.uri == "acid303");
    CHECK(t1.plugin.sidechainSourceTrack == 0);
    REQUIRE(t1.plugin.midiFxIds.size() == 3);
    CHECK(t1.plugin.midiFxIds[0] == "urn:midifx:arp");
    CHECK(t1.plugin.midiFxIds[1].empty());
    CHECK(t1.plugin.midiFxIds[2].empty());
    CHECK(t1.clipSlot.soundSource == m::ClipSoundSource::Clip);
    CHECK(t1.clipSlot.active);
    CHECK(t1.clipSlot.name == "LoopA");
    CHECK(t1.clipSlot.crossfadeMs == 6.5);

    // Verify motionLanes round-trip
    const auto& lanes = loaded->scenes[0].patterns[0].motionLanes;
    REQUIRE(lanes.size() == 1);
    CHECK(lanes[0].enabled);
    CHECK(lanes[0].targetParam == "track.volume");
    CHECK(lanes[0].trackIndex == 0);
    CHECK(lanes[0].smoothingMs == 25.0);
    CHECK(lanes[0].bipolar);
    CHECK(lanes[0].hasStep(0));
    CHECK(lanes[0].hasStep(4));
    CHECK(lanes[0].hasStep(15));
    CHECK(lanes[0].values[4] == 0.75f);
    CHECK(lanes[0].change[4] == m::LockChange::Hold);
}

TEST_CASE("store: Validate rejects traversal, NUL bytes, Tier B in Rack64, int64 overflow and huge slices",
          "[store][fuzz]")
{
    SECTION("Tier B plugin with allowInRack64=true is rejected")
    {
        auto p = m::newDefaultProject();
        p->scenes[0].tracks[0].plugin.backend = "lv2";
        p->scenes[0].tracks[0].plugin.cpuTier = "B";
        p->scenes[0].tracks[0].plugin.allowInRack64 = true;
        CHECK_FALSE(validateIssues(*p).empty());
    }

    SECTION("path traversal and NUL bytes in plugin fields and midiFxIds are rejected")
    {
        {
            auto p = m::newDefaultProject();
            p->scenes[0].tracks[0].plugin.path = "../../etc/passwd";
            CHECK_FALSE(validateIssues(*p).empty());
        }
        {
            auto p = m::newDefaultProject();
            p->scenes[0].tracks[0].plugin.uri = "file:///zynthian/../../secret";
            CHECK_FALSE(validateIssues(*p).empty());
        }
        {
            auto p = m::newDefaultProject();
            p->scenes[0].tracks[0].plugin.pluginId = std::string("a\0b", 3);
            CHECK_FALSE(validateIssues(*p).empty());
        }
        {
            auto p = m::newDefaultProject();
            p->scenes[0].tracks[0].plugin.presetKey = std::string("k\0x", 3);
            CHECK_FALSE(validateIssues(*p).empty());
        }
        {
            auto p = m::newDefaultProject();
            p->scenes[0].tracks[0].plugin.midiFxIds = {"../escape.so"};
            CHECK_FALSE(validateIssues(*p).empty());
        }
        {
            auto p = m::newDefaultProject();
            p->scenes[0].tracks[0].plugin.midiFxIds = {std::string("m\0fx", 4)};
            CHECK_FALSE(validateIssues(*p).empty());
        }
    }

    SECTION("playback start + length int64 overflow and negative length are rejected")
    {
        {
            auto p = m::newDefaultProject();
            p->scenes[0].tracks[0].playback.start = std::numeric_limits<std::int64_t>::max() - 10;
            p->scenes[0].tracks[0].playback.length = 100;
            CHECK_FALSE(validateIssues(*p).empty());
        }
        {
            auto p = m::newDefaultProject();
            p->scenes[0].tracks[0].playback.length = -5;
            CHECK_FALSE(validateIssues(*p).empty());
        }
    }

    SECTION("oversized slices.grids (> 4096) and negative grid frames are rejected")
    {
        {
            auto p = m::newDefaultProject();
            p->scenes[0].tracks[0].slices.grids.assign(4097, 0);
            CHECK_FALSE(validateIssues(*p).empty());
        }
        {
            auto p = m::newDefaultProject();
            p->scenes[0].tracks[0].slices.grids = {0, -1};
            CHECK_FALSE(validateIssues(*p).empty());
        }
    }
}

TEST_CASE("store: .sixteen fuzzing handles NaN/Inf, out-of-range indices, __proto__, NUL and preserves disk",
          "[store][fuzz]")
{
    storetest::ScratchFolder scratch("native-fuzz-immut");
    const auto validBundle = scratch / "existing_valid.sixteen";
    auto validProj = makeRichProject();
    REQUIRE(NativeCodec::save(*validProj, validBundle).ok());

    const auto beforeValid = snapshotDir(validBundle);
    REQUIRE(beforeValid.tmpCount == 0);
    REQUIRE(beforeValid.files.count("meta.json") == 1);
    REQUIRE(beforeValid.files.count("project.json") == 1);

    // 1. Corrupt meta/project/pattern files with NUL byte -> NativeCodec::readInto fails cleanly
    {
        const auto badBundle = scratch / "nul_byte.sixteen";
        REQUIRE(NativeCodec::save(*validProj, badBundle).ok());
        std::string withNul = storetest::readBytes(badBundle.getChildFile("project.json"));
        withNul.push_back('\0');
        REQUIRE(storetest::writeBytes(badBundle.getChildFile("project.json"), withNul));
        const auto beforeBad = snapshotDir(badBundle);

        auto dst = m::newDefaultProject();
        ImportReport report;
        CHECK_FALSE(NativeCodec::readInto(badBundle, *dst, report).ok());
        const auto afterBad = snapshotDir(badBundle);
        CHECK(afterBad.files == beforeBad.files);
        CHECK(afterBad.tmpCount == 0);
    }

    // 2. Malformed JSON syntax in project.json & patterns/scene-01.json -> hard error, disk untouched
    for (const char* badJson : {"{not valid json", "", "[]", "{\"format\":123}"})
    {
        const auto badBundle = scratch / "syntax_bad.sixteen";
        badBundle.deleteRecursively();
        badBundle.createDirectory();
        REQUIRE(storetest::writeBytes(badBundle.getChildFile("meta.json"),
                                      R"({"format":{"name":"sixteen-project","version":1}})"));
        REQUIRE(storetest::writeBytes(badBundle.getChildFile("project.json"), badJson));
        const auto beforeBad = snapshotDir(badBundle);

        auto dst = m::newDefaultProject();
        ImportReport report;
        const auto res = NativeCodec::readInto(badBundle, *dst, report);
        CHECK((! res.ok() || ! report.warnings.empty()));
        const auto afterBad = snapshotDir(badBundle);
        CHECK(afterBad.files == beforeBad.files);
        CHECK(afterBad.tmpCount == 0);
    }

    // 3. Adversarial motionLanes (1e309 -> Inf, bool values, step=0, step=129, > 8 lanes),
    //    nestedRack (index -1, 64, bool index, disallowed machine, oversized cells > 256),
    //    __proto__ / constructor keys, oversized patterns (> 256), bool scene/index
    {
        const auto advBundle = scratch / "adversarial_values.sixteen";
        advBundle.deleteRecursively();
        advBundle.createDirectory();
        advBundle.getChildFile("patterns").createDirectory();

        REQUIRE(storetest::writeBytes(
            advBundle.getChildFile("meta.json"),
            R"({"format":{"name":"sixteen-project","version":1},"__proto__":{"polluted":true},"constructor":{}})"));

        // Build project.json with hostile nestedRack (300 cells, bad indices, disallowed machines, traversal plugin)
        std::string cellsJson;
        for (int i = 0; i < 270; ++i)
        {
            if (i > 0)
                cellsJson += ",";
            cellsJson += R"({"index":)" + std::to_string(i - 2) +
                         R"(,"machineKind":"WarpedStem","perCellStepCount":-5,"outputOverride":"InvalidPair",)"
                         R"("cellMidiChannel":99,"cellMidiNote":200,"volume":500,"pan":-999})";
        }
        const std::string projJson =
            std::string(R"({"format":{"name":"sixteen-project","version":1},"__proto__":{},"scenes":[{"tracks":[{)") +
            R"("mode":"NestedRack","nestedRack":{"cells":[)" + cellsJson +
            R"(]},"plugin":{"backend":"lv2","cpuTier":"B","allowInRack64":true,"path":"../../etc/passwd",)"
            R"("uri":"../../bad","midiFxIds":["../evil"]},"clipSlot":{"soundSource":"Clip","crossfadeMs":1e309}}]}]})";
        REQUIRE(storetest::writeBytes(advBundle.getChildFile("project.json"), projJson));

        // Build patterns/scene-01.json with > 256 patterns, bool scene, bool index, > 8 motionLanes, 1e309 & bool steps
        std::string lanesJson;
        for (int i = 0; i < 12; ++i)
        {
            if (i > 0)
                lanesJson += ",";
            lanesJson += R"({"enabled":true,"targetParam":"track.volume","trackIndex":99,"smoothingMs":1e309,)"
                         R"("steps":[{"step":0,"value":0.5},{"step":129,"value":0.5},{"step":true,"value":0.5},)"
                         R"({"step":1,"value":true},{"step":2,"value":1e309},{"step":3,"value":-1e309},)"
                         R"({"step":4,"value":"nan"},{"step":5,"value":0.5,"change":"BogusChange"}]})";
        }
        std::string patsJson =
            R"({"index":true},{"index":0},{"index":17},{"index":1,"motionLanes":[)" + lanesJson + "]}";
        for (int i = 0; i < 260; ++i)
            patsJson += R"(,{"index":1})";
        const std::string sceneJson = R"({"scene":true,"__proto__":{},"patterns":[)" + patsJson + "]}";
        REQUIRE(storetest::writeBytes(advBundle.getChildFile("patterns/scene-01.json"), sceneJson));

        const auto beforeAdv = snapshotDir(advBundle);
        auto dst = m::newDefaultProject();
        ImportReport report;
        const auto res = NativeCodec::readInto(advBundle, *dst, report);
        if (res.ok())
        {
            // Must emit warnings, clamp motionLanes <= 8, reject non-finite values, and fail model validation on
            // traversal/Tier-B-in-Rack64!
            CHECK_FALSE(report.warnings.empty());
            const auto& pat0 = dst->scenes[0].patterns[0];
            CHECK(pat0.motionLanes.size() <= static_cast<std::size_t>(m::kMaxMotionLanes));
            for (const auto& lane : pat0.motionLanes)
            {
                CHECK_FALSE(lane.hasStep(0)); // step 1 had bool value
                CHECK_FALSE(lane.hasStep(1)); // step 2 had 1e309 -> Inf
                CHECK_FALSE(lane.hasStep(2)); // step 3 had -1e309 -> -Inf
                CHECK_FALSE(lane.hasStep(3)); // step 4 had string value
                for (float v : lane.values)
                    CHECK(std::isfinite(v));
            }
            CHECK_FALSE(validateIssues(*dst).empty());
        }
        const auto afterAdv = snapshotDir(advBundle);
        CHECK(afterAdv.files == beforeAdv.files);
        CHECK(afterAdv.tmpCount == 0);
    }

    // 4. Existing valid project on disk MUST remain 100% byte-identical with zero .tmp files
    const auto afterValid = snapshotDir(validBundle);
    CHECK(afterValid.files == beforeValid.files);
    CHECK(afterValid.tmpCount == 0);
}

TEST_CASE("store: RT-01 JsonWriter handles 48-level and >260-level nested unknown JSON keys without stack overflow",
          "[store][fuzz][security][rt01]")
{
    storetest::ScratchFolder scratch("native-rt01-depth");

    auto makeDeepJson = [](int depth)
    {
        std::string nested;
        nested.reserve(static_cast<std::size_t>(depth) * 6 + 16);
        for (int i = 0; i < depth; ++i)
            nested += R"({"n":)";
        nested += "1";
        for (int i = 0; i < depth; ++i)
            nested += "}";
        return std::string(R"({"format":{"name":"sixteen-project","version":1},"x_deep":)") + nested + "}";
    };

    for (int depth : {48, 270})
    {
        const auto bundle = scratch / ("deep_" + std::to_string(depth) + ".sixteen").c_str();
        bundle.deleteRecursively();
        bundle.createDirectory();
        REQUIRE(storetest::writeBytes(bundle.getChildFile("meta.json"),
                                      R"({"format":{"name":"sixteen-project","version":1}})"));
        REQUIRE(storetest::writeBytes(bundle.getChildFile("project.json"), makeDeepJson(depth)));

        const auto before = snapshotDir(bundle);
        auto dst = m::newDefaultProject();
        ImportReport report;
        const auto res = NativeCodec::readInto(bundle, *dst, report);
        if (depth == 48)
        {
            REQUIRE(res.ok());
            // Re-encoding 48-level nested unknown extras MUST NOT overflow stack in JsonWriter (previous cap was 32)
            const auto encoded = NativeCodec::encode(*dst);
            CHECK_FALSE(encoded.empty());
        }
        else if (res.ok())
        {
            const auto encoded = NativeCodec::encode(*dst);
            CHECK_FALSE(encoded.empty());
        }

        const auto after = snapshotDir(bundle);
        CHECK(after.files == before.files);
        CHECK(after.tmpCount == 0);
    }

    // Directly exercise JsonWriter::var() beyond kMaxDepth (270 > 256) to prove bounded truncation with zero overflow
    {
        juce::var deep(1);
        for (int i = 0; i < 270; ++i)
        {
            auto* obj = new juce::DynamicObject();
            obj->setProperty("n", deep);
            deep = juce::var(obj);
        }
        const std::string serialized = services::store::detail::canonicalJson(deep);
        CHECK_FALSE(serialized.empty());
        CHECK(serialized.find("null") != std::string::npos);
    }
}

TEST_CASE("store: RT-02 rejects absolute path traversal and hard-rejects unsafe PluginTrack resetting out to default",
          "[store][fuzz][security][rt02]")
{
    storetest::ScratchFolder scratch("native-rt02-reject");

    // 1. Decoder::location() rejects "absolute" samplePool entry containing ".." traversal
    {
        const auto bundle = scratch / "abs_trav.sixteen";
        bundle.createDirectory();
        REQUIRE(storetest::writeBytes(
            bundle.getChildFile("meta.json"),
            R"({"format":{"name":"sixteen-project","version":1},"samplePool":{"entries":[{"id":"s0","location":"absolute","path":"/tmp/../../etc/passwd","name":"evil"}]}})"));
        REQUIRE(storetest::writeBytes(bundle.getChildFile("project.json"),
                                      R"({"format":{"name":"sixteen-project","version":1}})"));

        const auto before = snapshotDir(bundle);
        auto dst = m::newDefaultProject();
        ImportReport report;
        const auto res = NativeCodec::readInto(bundle, *dst, report);
        REQUIRE(res.ok());
        CHECK_FALSE(report.warnings.empty());
        for (const auto& entry : dst->sampleRefs.entries)
            CHECK(entry.path.find("..") == std::string::npos);
        CHECK(snapshotDir(bundle).files == before.files);
    }

    // 2. NativeCodec::readInto() hard-rejects unsafe PluginTrack (.., cpuTier "C", Tier B + allowInRack64=true)
    //    and resets `out` cleanly to default-initialised Project (detail::defaultProject())
    const std::unique_ptr<m::Project> headerDefault(new m::Project);
    const std::vector<std::pair<const char*, const char*>> unsafePlugins = {
        {"trav_path", R"({"backend":"clap","cpuTier":"S","path":"../../etc/passwd"})"},
        {"trav_uri", R"({"backend":"lv2","cpuTier":"S","uri":"file:///zynthian/../../etc/shadow"})"},
        {"tier_c", R"({"backend":"lv2","cpuTier":"C","uri":"urn:heavy:c"})"},
        {"tier_b_rack", R"({"backend":"lv2","cpuTier":"B","allowInRack64":true,"uri":"urn:heavy:b"})"},
    };

    for (const auto& [name, plugJson] : unsafePlugins)
    {
        const auto bundle = scratch / (std::string("unsafe_") + name + ".sixteen").c_str();
        bundle.createDirectory();
        REQUIRE(storetest::writeBytes(bundle.getChildFile("meta.json"),
                                      R"({"format":{"name":"sixteen-project","version":1}})"));
        REQUIRE(storetest::writeBytes(
            bundle.getChildFile("project.json"),
            std::string(
                R"({"format":{"name":"sixteen-project","version":1},"scenes":[{"tracks":[{"mode":"Plugin","plugin":)") +
                plugJson + "}]}]}"));

        const auto before = snapshotDir(bundle);
        // Pre-populate `dst` with non-default data to prove hard-reject resets `out` to default Project
        auto dst = makeRichProject();
        ImportReport report;
        const auto res = NativeCodec::readInto(bundle, *dst, report);
        CHECK_FALSE(res.ok());
        CHECK(*dst == *headerDefault);
        CHECK(dst->scenes[0].tracks[0].plugin.path.empty());
        CHECK(dst->scenes[0].tracks[0].plugin.uri.empty());
        CHECK(dst->scenes[0].tracks[0].plugin.cpuTier == "S");

        const auto after = snapshotDir(bundle);
        CHECK(after.files == before.files);
        CHECK(after.tmpCount == 0);
    }
}
