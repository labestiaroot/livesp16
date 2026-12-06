// OQ-02 (C25): ArrangementData.Sections 8-byte binary layout (EP085_Main_R), full exportPrj <-> importPrj
// round-trip with Arrangement, SliceData.grids, RibbonUser and ScaleSettingMidi, and boundary/fuzz safety.
#include "InteropCompare.h"
#include "model/SliceTable.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/Importer.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/interop/sp16/ValueTreeCodec.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <vector>

using namespace services::interop::sp16;

namespace
{
const Node* findChild(const Node& n, std::string_view type)
{
    for (const auto& c : n.children)
        if (c.type == type)
            return &c;
    return nullptr;
}

std::uint32_t readLe32(std::span<const std::byte> b, std::size_t at)
{
    return static_cast<std::uint32_t>(b[at]) | (static_cast<std::uint32_t>(b[at + 1]) << 8) |
           (static_cast<std::uint32_t>(b[at + 2]) << 16) | (static_cast<std::uint32_t>(b[at + 3]) << 24);
}

void setProp(Node& n, std::string_view key, Var v)
{
    for (auto& [k, val] : n.props)
    {
        if (k == key)
        {
            val = std::move(v);
            return;
        }
    }
    n.props.emplace_back(std::string(key), std::move(v));
}
} // namespace

TEST_CASE("oq02: SectionRecord byte-level layout matches EP085_Main_R", "[services][interop][oq02]")
{
    const SectionRecord def;
    CHECK(def.a == 65536);
    CHECK(def.b == 0);
    CHECK(def.isDefault());
    CHECK(def.scene() == 0);
    CHECK(def.pattern() == 0);
    CHECK(def.repeats() == 1);
    CHECK(def.fixedBpm() == 0.0f);

    const SectionRecord packedDef = SectionRecord::pack(0, 0, 1, 0.0f);
    CHECK(packedDef == def);
    CHECK(packedDef.isDefault());

    const float bpm = 128.75f;
    const SectionRecord r1 = SectionRecord::pack(5, 11, 42, bpm);
    CHECK_FALSE(r1.isDefault());
    CHECK(r1.scene() == 5);
    CHECK(r1.pattern() == 11);
    CHECK(r1.repeats() == 42);
    CHECK(r1.fixedBpm() == Catch::Approx(bpm));

    const std::vector<SectionRecord> recs {def, r1};
    const auto blob = encodeSections(recs);
    REQUIRE(blob.size() >= 2);
    CHECK(static_cast<std::uint8_t>(blob[0]) == 0x78);

    const auto inflated = inflateZlib(blob, kSectionsBytes);
    REQUIRE(inflated);
    REQUIRE(inflated.value().size() == 16);

    const auto& raw = inflated.value();
    // Record 0: default (0, 0, 1, 0.0f) -> a=0x00010000 (65536), b=0
    CHECK(static_cast<int>(raw[0]) == 0);
    CHECK(static_cast<int>(raw[1]) == 0);
    CHECK(static_cast<int>(raw[2]) == 1);
    CHECK(static_cast<int>(raw[3]) == 0);
    CHECK(readLe32(raw, 0) == 65536u);
    CHECK(readLe32(raw, 4) == 0u);

    // Record 1: byte 0 = scene, byte 1 = pattern, byte 2 = repeats, byte 3 = 0, bytes 4..7 = IEEE-754 float32
    CHECK(static_cast<int>(raw[8]) == 5);
    CHECK(static_cast<int>(raw[9]) == 11);
    CHECK(static_cast<int>(raw[10]) == 42);
    CHECK(static_cast<int>(raw[11]) == 0);
    std::uint32_t expectedBpmBits = 0;
    std::memcpy(&expectedBpmBits, &bpm, sizeof(expectedBpmBits));
    CHECK(readLe32(raw, 12) == expectedBpmBits);

    const auto decoded = decodeSections(blob);
    REQUIRE(decoded);
    REQUIRE(decoded.value().size() == 2);
    CHECK(decoded.value() == recs);
}

TEST_CASE("oq02: exportPrj <-> importPrj round-trip with Arrangement, SliceData, RibbonUser and ScaleSettingMidi",
          "[services][interop][oq02]")
{
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    p->settings.playArrangement = true;
    for (int r = 0; r < base::kRacks; ++r)
    {
        p->scenes[static_cast<std::size_t>(r)].bus.launchMode = model::LaunchMode::Exclusive;
        p->scenes[static_cast<std::size_t>(r)].bus.mute = (r != 0);
    }

    // Multi-row Arrangement: both fixed BPM and inherited BPM (nullopt).
    p->arrangement.sections = {
        {0, 1, 2, 132.5, {}},
        {2, 3, 4, std::nullopt, {}},
        {15, 15, 99, 88.25, {}},
    };

    // SliceData.grids: manual slices (kAddedTag) and gridCount.
    auto& tr0 = p->scenes[0].tracks[0];
    tr0.playback.length = 44100;
    tr0.slices.gridCount = 1;
    tr0.slices.grids = {
        model::slice::kAddedTag, 4000,
        model::slice::kAddedTag, 12000,
        model::slice::kAddedTag, 28000,
    };

    auto& tr1 = p->scenes[0].tracks[1];
    tr1.playback.length = 44100;
    tr1.slices.gridCount = 4;
    tr1.slices.grids = {model::slice::kAddedTag, 7500};

    // ScaleSettingMidi: Chromatic, scalePosition=60 (position=0), rootNote=60.
    auto& tr2 = p->scenes[0].tracks[2];
    tr2.type = model::TrackType::Midi;
    tr2.midiScale = {0, 0, 60, {}};

    // RibbonUser: 255 (empty) + mapped LFO target IDs.
    p->ribbon.user[0][0] = {"", 1.0, 0.0, {}}; // exports as 255
    p->ribbon.user[0][1] = {"playback.pitch", 0.9, 0.1, {}}; // stock id 10
    p->ribbon.user[1][2] = {"track.volume", 0.8, 0.2, {}};   // stock id 30
    p->ribbon.user[1][7] = {"send.amount", 1.0, 0.0, {}};    // stock id 32

    MigrationReport exportReport;
    const auto prjBytes = exportPrj(*p, {}, {}, &exportReport);
    INFO(exportReport.toText());
    REQUIRE(prjBytes);
    CHECK(exportReport.count(Severity::Lost) == 0);

    // Inspect the exported container tree to verify exact stock encodings.
    const auto tree = readContainer(prjBytes.value());
    REQUIRE(tree);

    const auto* arrNode = findChild(tree.value(), "ArrangementData0");
    REQUIRE(arrNode != nullptr);
    REQUIRE(arrNode->prop("length") != nullptr);
    CHECK(arrNode->prop("length")->i == 3);
    REQUIRE(arrNode->prop("Sections") != nullptr);
    const auto sections = decodeSections(arrNode->prop("Sections")->bin);
    REQUIRE(sections);
    REQUIRE(sections.value().size() == kSectionCount);
    CHECK(sections.value()[0] == SectionRecord::pack(0, 1, 2, 132.5f));
    CHECK(sections.value()[1] == SectionRecord::pack(2, 3, 4, 0.0f));
    CHECK(sections.value()[2] == SectionRecord::pack(15, 15, 99, 88.25f));
    CHECK(sections.value()[3].isDefault());

    const auto* sc0 = findChild(tree.value(), "SceneData0");
    REQUIRE(sc0 != nullptr);
    const auto* td0 = findChild(*sc0, "TrackData0");
    REQUIRE(td0 != nullptr);
    const auto* sd0 = findChild(*td0, "SliceData");
    REQUIRE(sd0 != nullptr);
    REQUIRE(sd0->prop("nGrids") != nullptr);
    CHECK(sd0->prop("nGrids")->i == 1);
    REQUIRE(sd0->prop("grids") != nullptr);
    CHECK(sd0->prop("grids")->a.size() == 5); // 0, 4000, 12000, 28000, 44100

    const auto* td2 = findChild(*sc0, "TrackData2");
    REQUIRE(td2 != nullptr);
    const auto* sm2 = findChild(*td2, "ScaleSettingMidi");
    REQUIRE(sm2 != nullptr);
    REQUIRE(sm2->prop("scaleTypeMidi") != nullptr);
    CHECK(sm2->prop("scaleTypeMidi")->s == "Chromatic");
    REQUIRE(sm2->prop("scalePosition") != nullptr);
    CHECK(sm2->prop("scalePosition")->i == 60);
    REQUIRE(sm2->prop("rootNote") != nullptr);
    CHECK(sm2->prop("rootNote")->i == 60);

    const auto* rbNode = findChild(tree.value(), "RibbonData");
    REQUIRE(rbNode != nullptr);
    const auto* rbUser1 = findChild(*rbNode, "UserSetting0");
    const auto* rbUser2 = findChild(*rbNode, "UserSetting1");
    REQUIRE(rbUser1 != nullptr);
    REQUIRE(rbUser2 != nullptr);
    const auto* u1p1 = findChild(*rbUser1, "Item0");
    const auto* u1p2 = findChild(*rbUser1, "Item1");
    const auto* u2p3 = findChild(*rbUser2, "Item2");
    const auto* u2p8 = findChild(*rbUser2, "Item7");
    REQUIRE(u1p1 != nullptr);
    REQUIRE(u1p2 != nullptr);
    REQUIRE(u2p3 != nullptr);
    REQUIRE(u2p8 != nullptr);
    REQUIRE(u1p1->prop("target") != nullptr);
    REQUIRE(u1p2->prop("target") != nullptr);
    REQUIRE(u2p3->prop("target") != nullptr);
    REQUIRE(u2p8->prop("target") != nullptr);
    CHECK(u1p1->prop("target")->i == 255);
    CHECK(u1p2->prop("target")->i == 10);
    CHECK(u2p3->prop("target")->i == 30);
    CHECK(u2p8->prop("target")->i == 32);

    // Full importPrj round-trip.
    const auto reimported = importPrj(prjBytes.value());
    REQUIRE(reimported);
    INFO(reimported.value().report.toText());
    CHECK(reimported.value().report.count(Severity::Lost) == 0);

    const auto& q = *reimported.value().project;
    CHECK(q.settings.playArrangement);
    REQUIRE(q.arrangement.sections.size() == 3);
    CHECK(q.arrangement.sections[0].scene == 0);
    CHECK(q.arrangement.sections[0].pattern == 1);
    CHECK(q.arrangement.sections[0].repeats == 2);
    REQUIRE(q.arrangement.sections[0].bpm.has_value());
    CHECK(*q.arrangement.sections[0].bpm == Catch::Approx(132.5));

    CHECK(q.arrangement.sections[1].scene == 2);
    CHECK(q.arrangement.sections[1].pattern == 3);
    CHECK(q.arrangement.sections[1].repeats == 4);
    CHECK_FALSE(q.arrangement.sections[1].bpm.has_value());

    CHECK(q.arrangement.sections[2].scene == 15);
    CHECK(q.arrangement.sections[2].pattern == 15);
    CHECK(q.arrangement.sections[2].repeats == 99);
    REQUIRE(q.arrangement.sections[2].bpm.has_value());
    CHECK(*q.arrangement.sections[2].bpm == Catch::Approx(88.25));

    // Manual SliceData.grids round-trip on track 0.
    CHECK(q.scenes[0].tracks[0].slices.gridCount == 1);
    CHECK(q.scenes[0].tracks[0].slices.grids == tr0.slices.grids);

    // Track 1 gridCount + kAddedTag manual point 7500 survives as kAddedTag entries.
    const auto& g1 = q.scenes[0].tracks[1].slices.grids;
    REQUIRE(g1.size() >= 8);
    bool found7500 = false;
    for (std::size_t i = 0; i + 1 < g1.size(); i += 2)
    {
        CHECK(g1[i] == model::slice::kAddedTag);
        if (g1[i + 1] == 7500)
            found7500 = true;
    }
    CHECK(found7500);

    // RibbonUser & ScaleSettingMidi match.
    CHECK(q.ribbon == p->ribbon);
    CHECK(q.scenes[0].tracks[2].midiScale == tr2.midiScale);
}

TEST_CASE("oq02: boundary and adversarial fuzz handling for SectionRecord and zlib blobs", "[services][interop][fuzz]")
{
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();

    // Non-finite, zero, and negative BPMs pack safely to 0.0f (wordB == 0).
    for (const float badBpm : {qnan, pinf, ninf, -120.0f, -0.0f, 0.0f})
    {
        const auto rec = SectionRecord::pack(1, 2, 3, badBpm);
        CHECK(rec.b == 0);
        CHECK(std::isfinite(rec.fixedBpm()));
        CHECK(rec.fixedBpm() == 0.0f);
    }

    // Out-of-range scene, pattern, repeats clamp cleanly.
    const auto lowClamp = SectionRecord::pack(-5, -1, 0, 120.0f);
    CHECK(lowClamp.scene() == 0);
    CHECK(lowClamp.pattern() == 0);
    CHECK(lowClamp.repeats() == 1);
    CHECK(lowClamp.fixedBpm() == Catch::Approx(120.0f));

    const auto highClamp = SectionRecord::pack(99, 40, 250, 140.0f);
    CHECK(highClamp.scene() == 15);
    CHECK(highClamp.pattern() == 15);
    CHECK(highClamp.repeats() == 99);
    CHECK(highClamp.fixedBpm() == Catch::Approx(140.0f));

    // Raw SectionRecord bit patterns with NaN / +-Inf / negative float return finite 0.0f.
    for (const std::int32_t rawBits : {static_cast<std::int32_t>(0x7FC00000u),
                                       static_cast<std::int32_t>(0x7F800000u),
                                       static_cast<std::int32_t>(0xFF800000u),
                                       static_cast<std::int32_t>(0xC2C80000u)}) // -100.0f
    {
        const SectionRecord raw {65536, rawBits};
        CHECK(std::isfinite(raw.fixedBpm()));
        CHECK(raw.fixedBpm() == 0.0f);
    }

    // Corrupt / truncated zlib blobs fail gracefully.
    CHECK_FALSE(decodeSections({}));
    CHECK_FALSE(decodeSections(asBytes("not-a-zlib-stream")));

    const auto validBlob = encodeSections(std::vector<SectionRecord>(10));
    REQUIRE(validBlob.size() > 4);
    CHECK_FALSE(decodeSections(std::span(validBlob).first(1)));
    CHECK_FALSE(decodeSections(std::span(validBlob).first(validBlob.size() / 2)));
    CHECK_FALSE(decodeSections(std::span(validBlob).first(validBlob.size() - 1)));

    // Inflates to non-multiple of 8 bytes.
    for (const std::size_t badSize : {std::size_t {1}, std::size_t {7}, std::size_t {9}, std::size_t {15}})
        CHECK_FALSE(decodeSections(deflateZlib(std::vector<std::byte>(badSize, std::byte {0xAA}), 6)));

    // Oversized inflated blob (> kSectionsBytes * 4) is rejected.
    CHECK_FALSE(decodeSections(deflateZlib(std::vector<std::byte>(kSectionsBytes * 4 + 8, std::byte {0}), 6)));

    // Raw out-of-range section bytes + absurd BPM inside an imported tree are clamped safely.
    auto p = model::newProject();
    const auto baseBytes = exportPrj(*p, {});
    REQUIRE(baseBytes);
    auto tree = readContainer(baseBytes.value());
    REQUIRE(tree);
    Node* arrNode = nullptr;
    for (auto& c : tree.value().children)
        if (c.type == "ArrangementData0")
            arrNode = &c;
    REQUIRE(arrNode != nullptr);

    const float hugeBpm = 9999.0f;
    std::uint32_t hugeBits = 0;
    std::memcpy(&hugeBits, &hugeBpm, sizeof(hugeBits));
    SectionRecord dirty;
    dirty.a = static_cast<std::int32_t>(99u | (40u << 8) | (250u << 16));
    dirty.b = static_cast<std::int32_t>(hugeBits);
    std::vector<SectionRecord> rawRecs(kSectionCount);
    rawRecs[0] = dirty;
    setProp(*arrNode, "length", Var::ofInt(1));
    setProp(*arrNode, "Sections", Var::ofBinary(encodeSections(rawRecs)));

    const auto clampedImport = importTree(tree.value());
    REQUIRE(clampedImport);
    REQUIRE(clampedImport.value().project->arrangement.sections.size() == 1);
    const auto& sec = clampedImport.value().project->arrangement.sections[0];
    CHECK(sec.scene == 15);
    CHECK(sec.pattern == 15);
    CHECK(sec.repeats == 99);
    REQUIRE(sec.bpm.has_value());
    CHECK(*sec.bpm == Catch::Approx(300.0)); // ProjectTempo maxValue

    // Truncated Sections blob inside ArrangementData0 does not crash importTree and reports Severity::Lost.
    setProp(*arrNode, "Sections", Var::ofBinary(std::vector<std::byte>(validBlob.begin(), validBlob.begin() + 3)));
    const auto corruptImport = importTree(tree.value());
    REQUIRE(corruptImport);
    CHECK(corruptImport.value().report.count(Severity::Lost) >= 1);
}
