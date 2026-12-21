// PR-COV-4 Pass 2 QA: targeted branch coverage for src/services/store/Bundle.cpp,
// src/services/interop/sp16/Exporter.cpp, Importer.cpp, and StockIR.cpp.
#include "base/os/File.h"
#include "model/Project.h"
#include "model/SliceTable.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/Importer.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/interop/sp16/StockIR.h"
#include "services/interop/sp16/ValueTreeCodec.h"
#include "services/store/Bundle.h"
#include "services/store/Cbor.h"
#include "services/store/ModelCodec.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{
namespace fs = std::filesystem;
namespace cbor = services::store::cbor;
namespace sp16 = services::interop::sp16;

struct TempDir
{
    fs::path path;

    explicit TempDir(const char* prefix)
    {
        static std::atomic<int> seq{0};
        const auto n = seq.fetch_add(1, std::memory_order_relaxed);
        path = fs::path(APP_ARTIFACT_DIR) / (std::string(prefix) + "-" + std::to_string(n));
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

void writeBytes(const fs::path& p, const std::vector<std::byte>& bytes)
{
    fs::create_directories(p.parent_path());
    auto r = base::os::writeFileSynced(p.string(), bytes);
    REQUIRE(r.ok());
}

cbor::Bytes encodeManifest(int bundleSchema, cbor::Array chunks, cbor::Value app = cbor::Value("2.0"))
{
    cbor::Value root(cbor::Map{});
    root.set(1, std::string(services::store::kBundleFormat));
    root.set(2, bundleSchema);
    root.set(3, std::move(app));
    root.set(4, std::move(chunks));
    return cbor::encode(root);
}

cbor::Value chunkEntry(const std::string& file, int schema, const cbor::Bytes& bytes)
{
    cbor::Value e(cbor::Map{});
    e.set(1, file);
    e.set(2, schema);
    e.set(3, static_cast<unsigned long long>(bytes.size()));
    e.set(4, static_cast<unsigned long long>(services::store::crc32c(bytes)));
    return e;
}

sp16::Node makeNode(std::string type, std::vector<std::pair<std::string, sp16::Var>> props = {},
                    std::vector<sp16::Node> children = {})
{
    return sp16::Node{std::move(type), std::move(props), std::move(children)};
}

std::vector<std::byte> makeBadSectionsBlob()
{
    return {std::byte{0x01}, std::byte{0x02}};
}

std::vector<std::byte> makeSectionsWithNonFiniteBpm()
{
    std::vector<sp16::SectionRecord> recs(static_cast<std::size_t>(sp16::kSectionCount));
    recs[0] = sp16::SectionRecord::pack(0, 0, 2, std::numeric_limits<float>::quiet_NaN());
    recs[1] = sp16::SectionRecord::pack(1, 2, 4, 130.0f);
    return sp16::encodeSections(recs);
}

std::vector<std::byte> makeStepsWithEdgeCases()
{
    std::vector<sp16::StepRecord> recs(static_cast<std::size_t>(sp16::kStepCount * sp16::kTrackCount),
                                       sp16::StepRecord::emptyRecord());
    auto& r0 = recs[sp16::recordIndex(0, 0)];
    r0.trigger = 0;
    r0.value2 = 0;
    r0.typeFlags = 15;
    r0.slots[0] = sp16::LockWord{0, 1200, 0, false};
    r0.slots[1] = sp16::LockWord{0, 100, 1, false};
    r0.slots[16] = sp16::LockWord{0, 1, 16, false}; // high slot for Start
    r0.slots[20] = sp16::LockWord{0, 5, 20, false}; // dropped unknown slot
    auto& r1 = recs[sp16::recordIndex(1, 0)];
    r1.trigger = 5; // misnamed position
    r1.value2 = 9;
    r1.typeFlags = 9; // unknown flag -> approx FULL
    auto& r2 = recs[sp16::recordIndex(2, 0)];
    r2.trigger = sp16::kEmptyTrigger;
    r2.value2 = sp16::kEmptyValue2;
    r2.typeFlags = 8;
    r2.slots[5] = sp16::LockWord{0, 1000, 5, false}; // LockOnly PARAM step
    return sp16::encodeSteps(recs);
}
} // namespace

TEST_CASE("cov4 bundle: malformed manifests, checksums, newer schema, legacy migration and nested save",
          "[services][store][bundle][cov4]")
{
    TempDir tmp("cov4-bundle");

    // 1. Missing manifest and damaged manifest variants.
    CHECK_FALSE(services::store::openBundle(tmp.path / "missing").ok());
    auto badRoot = tmp.path / "bad-root";
    writeBytes(badRoot / "manifest.cbor", cbor::encode(cbor::Value(42)));
    CHECK_FALSE(services::store::openBundle(badRoot).ok());

    auto badFmt = tmp.path / "bad-fmt";
    {
        cbor::Value m(cbor::Map{});
        m.set(1, std::string("wrong-format"));
        writeBytes(badFmt / "manifest.cbor", cbor::encode(m));
        CHECK_FALSE(services::store::openBundle(badFmt).ok());
    }

    // Invalid schema, app version, chunks array, chunk entry types.
    const auto checkDamagedManifest = [&](const char* name, cbor::Value m)
    {
        auto dir = tmp.path / name;
        writeBytes(dir / "manifest.cbor", cbor::encode(m));
        CHECK_FALSE(services::store::openBundle(dir).ok());
    };
    {
        cbor::Value m(cbor::Map{});
        m.set(1, std::string(services::store::kBundleFormat));
        m.set(2, -1);
        checkDamagedManifest("bad-schema", std::move(m));
    }
    {
        cbor::Value m(cbor::Map{});
        m.set(1, std::string(services::store::kBundleFormat));
        m.set(3, 123);
        checkDamagedManifest("bad-app", std::move(m));
    }
    {
        cbor::Value m(cbor::Map{});
        m.set(1, std::string(services::store::kBundleFormat));
        m.set(4, 123);
        checkDamagedManifest("bad-chunks", std::move(m));
    }
    {
        cbor::Value m(cbor::Map{});
        m.set(1, std::string(services::store::kBundleFormat));
        m.set(4, cbor::Array{cbor::Value(7)});
        checkDamagedManifest("bad-chunk-entry", std::move(m));
    }
    {
        cbor::Value e(cbor::Map{});
        e.set(1, 99);
        cbor::Value m(cbor::Map{});
        m.set(1, std::string(services::store::kBundleFormat));
        m.set(4, cbor::Array{std::move(e)});
        checkDamagedManifest("bad-chunk-file", std::move(m));
    }
    {
        cbor::Value e(cbor::Map{});
        e.set(1, std::string("project.cbor"));
        e.set(2, -5);
        cbor::Value m(cbor::Map{});
        m.set(1, std::string(services::store::kBundleFormat));
        m.set(4, cbor::Array{std::move(e)});
        checkDamagedManifest("bad-chunk-schema", std::move(m));
    }
    {
        cbor::Value e(cbor::Map{});
        e.set(1, std::string("project.cbor"));
        e.set(3, -1);
        cbor::Value m(cbor::Map{});
        m.set(1, std::string(services::store::kBundleFormat));
        m.set(4, cbor::Array{std::move(e)});
        checkDamagedManifest("bad-chunk-size", std::move(m));
    }
    {
        cbor::Value e(cbor::Map{});
        e.set(1, std::string("project.cbor"));
        e.set(4, -1);
        cbor::Value m(cbor::Map{});
        m.set(1, std::string(services::store::kBundleFormat));
        m.set(4, cbor::Array{std::move(e)});
        checkDamagedManifest("bad-chunk-crc", std::move(m));
    }

    // 2. Traversal chunk entries ignored, missing/corrupt/non-map chunks reported, newer schema opens read-only.
    auto mixed = tmp.path / "mixed";
    {
        cbor::Bytes nonMapBytes = cbor::encode(cbor::Value(123));
        cbor::Bytes badCbor = {std::byte{0xFF}, std::byte{0xFE}};
        cbor::Array list;
        cbor::Value trav(cbor::Map{});
        trav.set(1, std::string("../escape.cbor"));
        list.push_back(std::move(trav));
        cbor::Value hidden(cbor::Map{});
        hidden.set(1, std::string(".hidden.cbor"));
        list.push_back(std::move(hidden));
        list.push_back(chunkEntry("project.cbor", services::store::kProjectSchema + 1, nonMapBytes));
        list.push_back(chunkEntry("scene-01.cbor", 2, badCbor));
        cbor::Value wrongCrc(cbor::Map{});
        wrongCrc.set(1, std::string("scene-02.cbor"));
        wrongCrc.set(2, 2);
        wrongCrc.set(3, static_cast<unsigned long long>(nonMapBytes.size()));
        wrongCrc.set(4, 12345ULL);
        list.push_back(std::move(wrongCrc));
        writeBytes(mixed / "project.cbor", nonMapBytes);
        writeBytes(mixed / "scene-01.cbor", badCbor);
        writeBytes(mixed / "scene-02.cbor", nonMapBytes);
        writeBytes(mixed / "manifest.cbor", encodeManifest(services::store::kBundleSchema + 1, std::move(list)));
        auto opened = services::store::openBundle(mixed, {.threads = 1});
        REQUIRE(opened.ok());
        CHECK(opened.value().readOnly);
        CHECK_FALSE(opened.value().report.warnings.empty());
    }

    // 3. Legacy v1 scene migration covering tags 6, 7, 8, 9, 10, 13, 14, 28, bad CBOR, non-diagonal bus and diffs.
    auto legacy = tmp.path / "legacy";
    {
        auto proj = model::newProject();
        proj->settings.currentScene = 0;
        auto projCbor = services::store::toCbor(*proj);
        std::erase_if(projCbor.map(), [](const auto& kv) { return kv.first.isInt() && kv.first.asInt() == 3; });
        const auto projBytes = cbor::encode(projCbor);

        cbor::Array list;
        list.push_back(chunkEntry("project.cbor", 1, projBytes));
        writeBytes(legacy / "project.cbor", projBytes);

        for (int s = 0; s < base::kScenes; ++s)
        {
            auto sc = proj->scenes[static_cast<std::size_t>(s)];
            if (s == 0 || s == 1)
            {
                sc.tracks[0].unknown.fields.push_back({28, cbor::encode(cbor::Value(99))}); // invalid rackBus
                cbor::Map rbMap;
                rbMap.push_back({cbor::Value("bad"), cbor::Value(1)}); // non-int key
                rbMap.push_back({cbor::Value(99), cbor::Value(1)});    // out-of-range key
                model::RackBus nonDiag{};
                nonDiag.volume = 55;
                rbMap.push_back({cbor::Value(3), services::store::toCbor(nonDiag)});
                sc.unknown.fields.push_back({10, cbor::encode(cbor::Value(std::move(rbMap)))});
                model::EffectSlot fx{};
                fx.type = s == 0 ? model::EffectType::Chorus : model::EffectType::Flanger;
                sc.unknown.fields.push_back({6, cbor::encode(services::store::toCbor(fx))});
                sc.unknown.fields.push_back({7, cbor::encode(services::store::toCbor(fx))});
                cbor::Value esMap(cbor::Map{});
                esMap.map().emplace_back(0LL, services::store::toCbor(fx));
                sc.unknown.fields.push_back({13, cbor::encode(esMap)});
                cbor::Value emMap(cbor::Map{});
                emMap.map().emplace_back(0LL, services::store::toCbor(fx));
                sc.unknown.fields.push_back({14, cbor::encode(emMap)});
                model::SceneRouting rt{};
                rt.headphoneSource = s == 0 ? 1 : 2;
                sc.unknown.fields.push_back({8, cbor::encode(services::store::toCbor(rt))});
                model::AfsSettings afs{};
                afs.enabled = (s == 1);
                afs.sendTrack = s == 0 ? 2 : -1;
                sc.unknown.fields.push_back({9, cbor::encode(services::store::toCbor(afs))});
            }
            else if (s == 2)
            {
                sc.unknown.fields.push_back({10, cbor::encode(cbor::Value(42))}); // non-map rackBuses
                std::vector<std::byte> badCbor(1, std::byte{0xFF});
                sc.unknown.fields.push_back({6, std::move(badCbor)}); // invalid CBOR bytes
            }
            const auto scBytes = cbor::encode(services::store::toCbor(sc));
            const auto name = services::store::sceneChunkName(s);
            writeBytes(legacy / name, scBytes);
            list.push_back(chunkEntry(name, 1, scBytes));
        }
        writeBytes(legacy / "manifest.cbor", encodeManifest(1, std::move(list)));
        auto opened = services::store::openBundle(legacy, {.threads = 2});
        REQUIRE(opened.ok());
        CHECK(opened.value().project->settings.afs.targetKind == model::AfsTargetKind::Track);
        CHECK_FALSE(opened.value().report.warnings.empty());
    }

    // 4. saveBundle creating nested parent dirs + extraFiles + folders + carried-over mismatch.
    auto nested = tmp.path / "a" / "b" / "proj.sixteen";
    auto proj = model::newProject();
    auto srcExtra = tmp.path / "blob.bin";
    writeBytes(srcExtra, {std::byte{1}, std::byte{2}, std::byte{3}});
    services::store::SaveOptions opts;
    opts.extraFiles.push_back({"meta.bin", {std::byte{9}, std::byte{8}}});
    opts.folders.push_back({"plugins", {{"blob.bin", srcExtra}}});
    REQUIRE(services::store::saveBundle(*proj, nested, opts).ok());
    // Tamper scene-01.cbor size/crc then re-save with Dirty::none() so carried() detects mismatch and rewrites it.
    writeBytes(nested / "scene-01.cbor", {std::byte{0xAA}});
    opts.dirty = services::store::Dirty::none();
    REQUIRE(services::store::saveBundle(*proj, nested, opts).ok());
}

TEST_CASE("cov4 interop exporter, importer and StockIR: edge branches and round-trip diagnostics",
          "[services][interop][cov4]")
{
    // Export fresh project exercising Plugin/StudioDSP/Toggle/Steps/name/Thru/motion/extra FX/SendB/AFS/Ribbon/MIDI.
    auto proj = model::newProject();
    auto& s0 = proj->scenes[0];
    proj->settings.recQuantize = model::QuantizeUnit::Step;
    proj->settings.afs.targetKind = model::AfsTargetKind::Rack;
    proj->settings.afs.targetRack = 1;
    proj->settings.sendBReturnVolume = 80;
    proj->extraSendFx[0].type = model::EffectType::Utility;
    proj->sendBFx.type = model::EffectType::StudioEq;
    proj->extraSendBFx[0].type = model::EffectType::StudioComp;
    proj->extraMasterFx[0].type = model::EffectType::AutoFilter;
    proj->extraMasterFx[1].type = model::EffectType::Saturator;
    proj->masterFx.type = model::EffectType::VintagePitch;
    proj->sendFx.type = model::EffectType::Plugin;
    proj->scenes[1].bus.mute = false;
    proj->scenes[1].bus.launchMode = model::LaunchMode::Layered;
    proj->scenes[1].bus.sendB = 20;
    proj->scenes[1].bus.deviceChain[0].type = model::EffectType::MasterLimiter;
    proj->scenes[1].bus.deviceChain[1].type = model::EffectType::MultiDelay;
    proj->scenes[1].bus.deviceChain[2].type = model::EffectType::MultiReverb;

    s0.tracks[0].name = "Kick";
    s0.tracks[0].triggerMode = model::TriggerMode::Toggle;
    s0.tracks[0].muteMode = model::MuteMode::Steps;
    s0.tracks[0].motion.push_back(model::MotionLane{});
    s0.tracks[0].playback.sample = "local:missing";
    s0.tracks[0].playback.length = 44100;
    s0.tracks[0].slices.gridCount = 1;
    for (int i = 0; i < 70; ++i)
    {
        s0.tracks[0].slices.grids.push_back(model::slice::kAddedTag);
        s0.tracks[0].slices.grids.push_back(i * 100 + 10);
    }
    s0.tracks[0].slices.grids.push_back(-5);
    s0.tracks[0].slices.grids.push_back(-10);
    s0.tracks[0].extraInsertFx[0].type = model::EffectType::Plugin;
    s0.tracks[0].send.amountB = 12;
    s0.tracks[0].ampEnv.hold = 127.0 / 128.0;
    s0.tracks[0].ampEnv.release = 1.0;
    s0.tracks[0].lfo.destination = "unknown.dest";
    s0.tracks[0].midi.noteBypass = true;
    s0.tracks[1].type = model::TrackType::Thru;
    s0.tracks[1].inputSource = 2;
    s0.tracks[2].type = model::TrackType::Plugin;
    s0.tracks[3].type = model::TrackType::Midi;
    s0.tracks[4].type = model::TrackType::As1;
    s0.patterns[0].cells[0][0].trig = model::Trig::Full;
    s0.patterns[0].cells[0][0].velocity = 80;
    s0.patterns[0].cells[0][0].offset = 3;
    s0.patterns[0].setLock({0, 0, model::LockSlot::Hold, 127.0, model::LockChange::Hold});
    s0.patterns[0].setLock({0, 0, model::LockSlot::Volume, 99.0, model::LockChange::Glide});
    s0.patterns[0].setLock({0, 3, model::LockSlot::Slice, 2.0, model::LockChange::Revert}); // dropped on MIDI
    proj->ribbon.user[0][0].target = "not.a.real.target";
    proj->ribbon.user[0][1].target.clear();
    proj->midi.input.channels[0] = 0; // OFF
    proj->midi.output.channels[1] = 99;
    proj->midiLearn.push_back(model::MidiLearn{});
    proj->arrangement.sections.resize(1005);

    auto exported = sp16::exportTree(*proj, nullptr);
    REQUIRE(exported.ok());
    CHECK_FALSE(exported.value().report.items().empty());

    // Invalid original bytes passed to exportPrj returns failure.
    const std::vector<std::byte> junk = {std::byte{1}, std::byte{2}, std::byte{3}};
    CHECK_FALSE(sp16::exportPrj(*proj, junk).ok());

    // Cross-rack AFS approx branch.
    proj->settings.afs.targetKind = model::AfsTargetKind::Track;
    proj->settings.afs.targetRack = 2;
    proj->settings.afs.sendTrack = 0;
    proj->settings.currentScene = 0;
    auto crossRack = sp16::exportTree(*proj, nullptr);
    REQUIRE(crossRack.ok());

    // Importer & StockIR coverage via synthetic ValueTree with malformed/duplicate/unknown/non-finite entries.
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    sp16::Node badRoot = makeNode("NotProjectData");
    sp16::MigrationReport rep;
    std::vector<sp16::ir::TableCoverage> cov;
    CHECK_FALSE(sp16::ir::read(badRoot, rep, &cov).ok());

    sp16::Node fxNode = makeNode(
        "InsertFx0",
        {
            {"effectType", sp16::Var::ofString("FxType_VintagePitch")},
            {"params",
             sp16::Var::ofArray({sp16::Var::ofArray({sp16::Var::ofString("Custom"), sp16::Var::ofDouble(nan)}),
                                 sp16::Var::ofInt(7),
                                 sp16::Var::ofArray({sp16::Var::ofString("None"), sp16::Var::ofDouble(2.0)}),
                                 sp16::Var::ofArray({sp16::Var::ofString("None"), sp16::Var::ofDouble(0.5)}),
                                 sp16::Var::ofArray({sp16::Var::ofString("None"), sp16::Var::ofDouble(0.5)}),
                                 sp16::Var::ofArray({sp16::Var::ofString("None"), sp16::Var::ofDouble(0.5)})})},
            {"bType1", sp16::Var::ofString("OtherOption")},
        },
        {makeNode("ExtraFxChild")});
    sp16::Node midiTrack =
        makeNode("MidiTrackData", {},
                 {makeNode("MidiNoteData", {{"length", sp16::Var::ofString("bad")}}),
                  makeNode("MidiCc1Data", {{"pitchBendValue", sp16::Var::ofInt(10000)}}), makeNode("MidiCc2Data"),
                  makeNode("MidiOtherData", {{"bankselmsb", sp16::Var::ofInt(-1)}}),
                  makeNode("MidiModeData", {{"midimode", sp16::Var::ofInt(5)}}), makeNode("UnknownMidiChild")});
    sp16::Node trk0 = makeNode(
        "TrackData0", {{"trackMode", sp16::Var::ofString("Instrument")}, {"colourIndex", sp16::Var::ofInt(99)}},
        {makeNode("PlaybackData", {{"audioSourceUrl", sp16::Var::ofString("$Int0/missing.wav")}}),
         makeNode("AmpEnvelopeData", {{"attackNorm", sp16::Var::ofDouble(nan)},
                                      {"holdNorm", sp16::Var::ofDouble(inf)},
                                      {"releaseNorm", sp16::Var::ofDouble(-inf)}}),
         makeNode("SequencerData", {{"retriggerSpeed", sp16::Var::ofInt((1 << 16) | 7)},
                                    {"stepShiftArea", sp16::Var::ofString("StepShiftArea_All")}}),
         makeNode("SliceData", {{"grids", sp16::Var::ofArray({sp16::Var::ofInt(10), sp16::Var::ofInt(5)})}}),
         makeNode("ScaleSetting",
                  {{"scaleType", sp16::Var::ofString("Scale_Unknown")}, {"windowOffset", sp16::Var::ofInt(100)}}),
         makeNode("ScaleSettingMidi",
                  {{"scaleTypeMidi", sp16::Var::ofInt(2)}, {"scalePosition", sp16::Var::ofInt(90)}}),
         fxNode,
         makeNode("InsertFx9"), // out of range
         makeNode("InsertFx0"), // duplicate
         makeNode("LfoData", {{"speed", sp16::Var::ofDouble(0.5)},
                              {"destination", sp16::Var::ofInt(999)},
                              {"triggerOn", sp16::Var::ofString("FullAndHalf")}}),
         midiTrack, makeNode("UnknownTrackChild")});
    sp16::Node routing0 =
        makeNode("RoutingData", {{"headphoneOutCh", sp16::Var::ofInt(3)}, {"daveSmithSendTrack", sp16::Var::ofInt(1)}},
                 {makeNode("TrackRoutingData0", {{"assignableOutCh", sp16::Var::ofString("OutputAssign_Out3_4")}},
                           {makeNode("DeepChild")}),
                  makeNode("TrackRoutingData0"), makeNode("TrackRoutingData99"), makeNode("UnknownRoutingChild")});
    sp16::Node pat0 = makeNode("PatternData0",
                               {{"Length", sp16::Var::ofInt(2)},
                                {"TrackMutes", sp16::Var::ofArray({sp16::Var::ofInt(1)})},
                                {"Steps", sp16::Var::ofBinary(makeStepsWithEdgeCases())}},
                               {makeNode("UnknownPatChild")});
    sp16::Node scene0 = makeNode("SceneData0", {{"bpm", sp16::Var::ofDouble(nan)}},
                                 {trk0,
                                  makeNode("TrackData0"),  // duplicate
                                  makeNode("TrackData99"), // out of range
                                  pat0,
                                  makeNode("PatternData16"), // global numbering for scene 1 (misplaced here)
                                  makeNode("SendFx", {{"effectType", sp16::Var::ofString("FxType_Chorus")},
                                                      {"params", sp16::Var::ofArray({sp16::Var::ofInt(1)})}}),
                                  makeNode("MasterFx", {{"effectType", sp16::Var::ofString("FxType_Flanger")}}),
                                  routing0, makeNode("UnknownSceneChild")});
    sp16::Node scene1 = makeNode("SceneData1", {{"bpm", sp16::Var::ofDouble(140.0)}},
                                 {makeNode("SendFx", {{"effectType", sp16::Var::ofString("FxType_Phaser")}}),
                                  makeNode("MasterFx", {{"effectType", sp16::Var::ofString("FxType_InsertDelay")}}),
                                  makeNode("RoutingData", {{"bDaveSmithFilter", sp16::Var::ofBool(true)},
                                                           {"headphoneOutCh", sp16::Var::ofInt(5)}})});
    sp16::Node ribbon = makeNode(
        "RibbonData", {},
        {makeNode("UserSetting0", {},
                  {makeNode("Item0", {{"target", sp16::Var::ofString("no.such.param")}}),
                   makeNode("Item1", {{"target", sp16::Var::ofInt(9999)}}),
                   makeNode("Item2", {{"target", sp16::Var::ofBool(true)}}), makeNode("UnknownItem")}),
         makeNode("UserSetting99"),
         makeNode("PitchSetting", {{"topCent", sp16::Var::ofInt(200)}, {"bottomCent", sp16::Var::ofInt(-200)}}),
         makeNode("UnknownRibbonChild")});
    sp16::Node midi = makeNode("MidiSettingData", {},
                               {makeNode("Input", {{"channelNo", sp16::Var::ofArray({sp16::Var::ofInt(99)})}}),
                                makeNode("Output"), makeNode("UnknownMidiPort")});
    sp16::Node root =
        makeNode("ProjectData",
                 {{"swingRate", sp16::Var::ofDouble(nan)},
                  {"patternQuantizeUnit", sp16::Var::ofString("QuantizeUnit_Unknown")},
                  {"padQuantizeUnit", sp16::Var::ofInt((1 << 16) | 3)},
                  {"versionNo", sp16::Var::ofInt(99)}},
                 {scene0, scene1,
                  makeNode("ArrangementData0", {{"length", sp16::Var::ofInt(2)},
                                                {"Sections", sp16::Var::ofBinary(makeSectionsWithNonFiniteBpm())}}),
                  makeNode("ArrangementData1"), // duplicate arrangement
                  ribbon, midi, makeNode("UnknownRootChild")});

    auto irRes = sp16::ir::read(root, rep, &cov);
    REQUIRE(irRes.ok());
    CHECK_FALSE(cov.empty());

    auto imp = sp16::importTree(root);
    REQUIRE(imp.ok());
    CHECK_FALSE(imp.value().report.items().empty());

    // Export back over the original tree (exercises restoreUnchanged + write).
    auto reexp = sp16::exportTree(*imp.value().project, &root);
    REQUIRE(reexp.ok());

    // Also cover invalid arrangement blob.
    sp16::Node badArrRoot =
        makeNode("ProjectData", {},
                 {makeNode("ArrangementData0", {{"length", sp16::Var::ofInt(1)},
                                                {"Sections", sp16::Var::ofBinary(makeBadSectionsBlob())}})});
    auto badArrImp = sp16::importTree(badArrRoot);
    REQUIRE(badArrImp.ok());
    CHECK_FALSE(badArrImp.value().report.items().empty());
}
