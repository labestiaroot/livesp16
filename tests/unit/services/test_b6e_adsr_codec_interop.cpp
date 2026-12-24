// PR-B6E Pass 2 Forensic Services/Interop Suite (app::services — tests_services):
//   - CBOR schema tags from model/fields.def: Project.scenes=3, Scene.tracks=4, Track.ampEnv=17,
//     AmpEnvelope.decay=11, AmpEnvelope.sustain=12.
//   - Legacy CBOR track payload lacking tags 11/12 decodes to decay=0.0, sustain=1.0.
//   - Sparse serialization (ModelCodec.h:74-90) omits default 0.0/1.0 and round-trips non-default values.
//   - Adversarial non-finite / wrong-type values (ModelCodec.h:312-318) warn "not a finite number" and keep defaults.
//   - Stock .prj import (Importer.cpp:497-538) sets/keeps decay=0.0, sustain=1.0.
//   - Stock .prj export (Exporter.cpp:23,324,335-340) emits Severity::Lost at
//     trackPath(r, t) + " › AmpEnvelopeData.adsr" with exact stockValue/mappedValue iff decay > 0.0 || sustain < 1.0.
#include "base/Limits.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/Importer.h"
#include "services/interop/sp16/ValueTreeCodec.h"
#include "services/store/ModelCodec.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace services::store;
namespace cbor = services::store::cbor;
namespace sp16 = services::interop::sp16;

namespace
{
constexpr std::int64_t kTagProjectScenes = 3;
constexpr std::int64_t kTagSceneTracks = 4;
constexpr std::int64_t kTagTrackAmpEnv = 17;

constexpr std::int64_t kTagAmpEnvAttack = 1;
constexpr std::int64_t kTagAmpEnvHold = 2;
constexpr std::int64_t kTagAmpEnvRelease = 3;
constexpr std::int64_t kTagAmpEnvVolume = 4;
constexpr std::int64_t kTagAmpEnvSync = 5;
constexpr std::int64_t kTagAmpEnvVelSens = 6;
constexpr std::int64_t kTagAmpEnvRetrigger = 7;
constexpr std::int64_t kTagAmpEnvAttackCurve = 8;
constexpr std::int64_t kTagAmpEnvReleaseCurve = 9;
constexpr std::int64_t kTagAmpEnvBypass = 10;
constexpr std::int64_t kTagAmpEnvDecay = 11;
constexpr std::int64_t kTagAmpEnvSustain = 12;

bool hasWarningContaining(const DecodeReport& report, std::string_view needle)
{
    return std::any_of(report.warnings.begin(), report.warnings.end(),
                       [needle](const std::string& w) { return w.find(needle) != std::string::npos; });
}

void eraseMapKey(cbor::Value& val, std::int64_t key)
{
    if (! val.isMap())
        return;
    auto& entries = val.map();
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [key](const auto& kv) { return kv.first.isInt() && kv.first.asInt() == key; }),
                  entries.end());
}

cbor::Value* findMutableMapValue(cbor::Value& val, std::int64_t key)
{
    if (! val.isMap())
        return nullptr;
    for (auto& kv : val.map())
    {
        if (kv.first.isInt() && kv.first.asInt() == key)
            return &kv.second;
    }
    return nullptr;
}

const sp16::MigrationItem* findReportItem(const sp16::MigrationReport& report, std::string_view path)
{
    for (const auto& item : report.items())
    {
        if (item.path == path)
            return &item;
    }
    return nullptr;
}

int countAdsrItems(const sp16::MigrationReport& report)
{
    int count = 0;
    for (const auto& item : report.items())
    {
        if (item.path.find("AmpEnvelopeData.adsr") != std::string::npos)
            ++count;
    }
    return count;
}

std::unique_ptr<model::Project> makeStockCleanProject()
{
    auto proj = model::newProject();
    for (int r = 0; r < base::kRacks; ++r)
    {
        auto& bus = proj->scenes[static_cast<std::size_t>(r)].bus;
        bus.launchMode = model::LaunchMode::Exclusive;
        bus.mute = (r != 0);
    }
    return proj;
}

sp16::Node makeStockProjectNodeWithAmpEnv()
{
    sp16::Node envNode;
    envNode.type = "AmpEnvelopeData";
    envNode.props.emplace_back("attackNorm", sp16::Var::ofDouble(20.0 / 127.0));
    envNode.props.emplace_back("holdNorm", sp16::Var::ofDouble(30.0 / 127.0));
    envNode.props.emplace_back("releaseNorm", sp16::Var::ofDouble(40.0 / 127.0));
    envNode.props.emplace_back("volumeIndex", sp16::Var::ofInt(96));
    envNode.props.emplace_back("bSync", sp16::Var::ofBool(true));
    envNode.props.emplace_back("bVelocityEffective", sp16::Var::ofBool(false));
    envNode.props.emplace_back("bRetriggerMode", sp16::Var::ofBool(true));
    envNode.props.emplace_back("attackCurveType", sp16::Var::ofString("Curve"));
    envNode.props.emplace_back("releaseCurveType", sp16::Var::ofString("Curve"));
    envNode.props.emplace_back("bBypass", sp16::Var::ofBool(true));
    // Synthetic unknown stock properties must not populate decay/sustain.
    envNode.props.emplace_back("decayNorm", sp16::Var::ofDouble(0.5));
    envNode.props.emplace_back("sustainNorm", sp16::Var::ofDouble(0.25));

    sp16::Node trackNode;
    trackNode.type = "TrackData0";
    trackNode.children.push_back(std::move(envNode));

    sp16::Node sceneNode;
    sceneNode.type = "SceneData0";
    sceneNode.children.push_back(std::move(trackNode));

    sp16::Node root;
    root.type = "ProjectData";
    root.children.push_back(std::move(sceneNode));
    return root;
}
} // namespace

TEST_CASE("b6e codec: sparse wire layout and round-trip for AmpEnvelope tags 11/12", "[b6e][services][codec]")
{
    model::AmpEnvelope defEnv{};
    const cbor::Value defEncoded = toCbor(defEnv);
    REQUIRE(defEncoded.isMap());
    CHECK(defEncoded.find(kTagAmpEnvDecay) == nullptr);
    CHECK(defEncoded.find(kTagAmpEnvSustain) == nullptr);

    model::AmpEnvelope decayOnly{};
    decayOnly.decay = 0.5;
    const cbor::Value dOnlyEncoded = toCbor(decayOnly);
    REQUIRE(dOnlyEncoded.find(kTagAmpEnvDecay) != nullptr);
    CHECK(dOnlyEncoded.find(kTagAmpEnvDecay)->asDouble() == Catch::Approx(0.5));
    CHECK(dOnlyEncoded.find(kTagAmpEnvSustain) == nullptr);

    model::AmpEnvelope sustainOnly{};
    sustainOnly.sustain = 0.25;
    const cbor::Value sOnlyEncoded = toCbor(sustainOnly);
    CHECK(sOnlyEncoded.find(kTagAmpEnvDecay) == nullptr);
    REQUIRE(sOnlyEncoded.find(kTagAmpEnvSustain) != nullptr);
    CHECK(sOnlyEncoded.find(kTagAmpEnvSustain)->asDouble() == Catch::Approx(0.25));

    auto proj = model::newProject();
    for (int r = 0; r < base::kRacks; ++r)
    {
        for (int t = 0; t < base::kTracks; ++t)
        {
            const int dIdx = r * 8 + (t % 8);
            const int sIdx = t * 8 + (r % 8);
            auto& e = proj->scenes[static_cast<std::size_t>(r)].tracks[static_cast<std::size_t>(t)].ampEnv;
            e.decay = static_cast<double>(dIdx) / 127.0;
            e.sustain = static_cast<double>(sIdx) / 127.0;
        }
    }

    const cbor::Bytes raw = cbor::encode(toCbor(*proj));
    const auto decoded = cbor::decode(raw);
    REQUIRE(decoded.ok());

    DecodeReport rep;
    auto out = std::make_unique<model::Project>();
    fromCbor(decoded.value(), *out, rep, "project");
    CHECK(rep.warnings.empty());
    CHECK(rep.unknownFields == 0);
    CHECK(*out == *proj);
}

TEST_CASE("b6e codec: legacy CBOR track payload lacking tags 11/12 decodes to decay=0.0 sustain=1.0",
          "[b6e][services][codec]")
{
    SECTION("stripped tags from encoded full project preserve legacy fields and restore defaults")
    {
        auto proj = model::newProject();
        auto& e = proj->scenes[2].tracks[5].ampEnv;
        e.attack = 20.0 / 127.0;
        e.hold = 30.0 / 128.0;
        e.release = 40.0 / 128.0;
        e.volume = 95;
        e.sync = true;
        e.velocitySensitive = false;
        e.retrigger = true;
        e.attackCurve = model::EnvelopeCurve::Curve;
        e.releaseCurve = model::EnvelopeCurve::Curve;
        e.bypass = true;
        e.decay = 0.75;
        e.sustain = 0.25;

        cbor::Value root = toCbor(*proj);
        auto* scenesVal = findMutableMapValue(root, kTagProjectScenes);
        REQUIRE(scenesVal != nullptr);
        auto* scene2Val = findMutableMapValue(*scenesVal, 2);
        REQUIRE(scene2Val != nullptr);
        auto* tracksVal = findMutableMapValue(*scene2Val, kTagSceneTracks);
        REQUIRE(tracksVal != nullptr);
        auto* track5Val = findMutableMapValue(*tracksVal, 5);
        REQUIRE(track5Val != nullptr);
        auto* envVal = findMutableMapValue(*track5Val, kTagTrackAmpEnv);
        REQUIRE(envVal != nullptr);
        REQUIRE(envVal->find(kTagAmpEnvDecay) != nullptr);
        REQUIRE(envVal->find(kTagAmpEnvSustain) != nullptr);
        eraseMapKey(*envVal, kTagAmpEnvDecay);
        eraseMapKey(*envVal, kTagAmpEnvSustain);

        const auto decoded = cbor::decode(cbor::encode(root));
        REQUIRE(decoded.ok());

        DecodeReport rep;
        auto out = std::make_unique<model::Project>();
        fromCbor(decoded.value(), *out, rep, "project");
        CHECK(rep.warnings.empty());
        CHECK(rep.unknownFields == 0);

        const auto& outEnv = out->scenes[2].tracks[5].ampEnv;
        CHECK(outEnv.attack == Catch::Approx(20.0 / 127.0).margin(1e-12));
        CHECK(outEnv.hold == Catch::Approx(30.0 / 128.0).margin(1e-12));
        CHECK(outEnv.release == Catch::Approx(40.0 / 128.0).margin(1e-12));
        CHECK(outEnv.volume == 95);
        CHECK(outEnv.sync);
        CHECK_FALSE(outEnv.velocitySensitive);
        CHECK(outEnv.retrigger);
        CHECK(outEnv.attackCurve == model::EnvelopeCurve::Curve);
        CHECK(outEnv.releaseCurve == model::EnvelopeCurve::Curve);
        CHECK(outEnv.bypass);
        CHECK(outEnv.decay == Catch::Approx(0.0).margin(1e-12));
        CHECK(outEnv.sustain == Catch::Approx(1.0).margin(1e-12));
    }

    SECTION("hand-built raw AmpEnvelope CBOR map with tags 1..10 only")
    {
        cbor::Value raw(cbor::Map{});
        raw.set(kTagAmpEnvAttack, 0.1);
        raw.set(kTagAmpEnvHold, 0.2);
        raw.set(kTagAmpEnvRelease, 0.3);
        raw.set(kTagAmpEnvVolume, 88);
        raw.set(kTagAmpEnvSync, true);
        raw.set(kTagAmpEnvVelSens, false);
        raw.set(kTagAmpEnvRetrigger, true);
        raw.set(kTagAmpEnvAttackCurve, 1);
        raw.set(kTagAmpEnvReleaseCurve, 1);
        raw.set(kTagAmpEnvBypass, true);

        const auto decoded = cbor::decode(cbor::encode(raw));
        REQUIRE(decoded.ok());

        DecodeReport rep;
        model::AmpEnvelope out{};
        fromCbor(decoded.value(), out, rep, "ampEnv");
        CHECK(rep.warnings.empty());
        CHECK(out.volume == 88);
        CHECK(out.decay == Catch::Approx(0.0).margin(1e-12));
        CHECK(out.sustain == Catch::Approx(1.0).margin(1e-12));
    }
}

TEST_CASE("b6e codec: string and non-finite decay/sustain emit 'not a finite number' and keep defaults",
          "[b6e][services][codec]")
{
    const double nanVal = std::numeric_limits<double>::quiet_NaN();
    const double infVal = std::numeric_limits<double>::infinity();
    const std::vector<cbor::Value> badValues{
        cbor::Value("0.5"), cbor::Value(nanVal),  cbor::Value(infVal),        cbor::Value(-infVal),
        cbor::Value(true),  cbor::Value(nullptr), cbor::Value(cbor::Array{}), cbor::Value(cbor::Map{}),
    };

    for (const auto& bad : badValues)
    {
        cbor::Value raw(cbor::Map{});
        raw.set(kTagAmpEnvDecay, bad);
        raw.set(kTagAmpEnvSustain, bad);

        DecodeReport rep;
        model::AmpEnvelope out{};
        fromCbor(raw, out, rep, "ampEnv");
        CHECK(out.decay == Catch::Approx(0.0).margin(1e-12));
        CHECK(out.sustain == Catch::Approx(1.0).margin(1e-12));
        CHECK(hasWarningContaining(rep, "ampEnv.decay: not a finite number"));
        CHECK(hasWarningContaining(rep, "ampEnv.sustain: not a finite number"));
    }
}

TEST_CASE("b6e interop: stock .prj import keeps decay=0.0 sustain=1.0", "[b6e][services][interop]")
{
    const sp16::Node root = makeStockProjectNodeWithAmpEnv();
    const auto prjBytes = sp16::writeContainer(root);
    const auto imported = sp16::importPrj(prjBytes);
    REQUIRE(imported.ok());
    REQUIRE(imported.value().project != nullptr);

    const auto& env = imported.value().project->scenes[0].tracks[0].ampEnv;
    CHECK(env.attack == Catch::Approx(20.0 / 127.0).margin(1e-12));
    CHECK(env.hold == Catch::Approx(30.0 / 128.0).margin(1e-12));
    CHECK(env.release == Catch::Approx(40.0 / 128.0).margin(1e-12));
    CHECK(env.volume == 96);
    CHECK(env.sync);
    CHECK_FALSE(env.velocitySensitive);
    CHECK(env.retrigger);
    CHECK(env.attackCurve == model::EnvelopeCurve::Curve);
    CHECK(env.releaseCurve == model::EnvelopeCurve::Curve);
    CHECK(env.bypass);
    CHECK(env.decay == Catch::Approx(0.0).margin(1e-12));
    CHECK(env.sustain == Catch::Approx(1.0).margin(1e-12));
}

TEST_CASE("b6e interop: stock export reports Severity::Lost for non-default ADSR only", "[b6e][services][interop]")
{
    SECTION("default decay=0.0 sustain=1.0 emits zero adsr warnings")
    {
        auto proj = makeStockCleanProject();
        sp16::MigrationReport report;
        const auto prjBytes = sp16::exportPrj(*proj, {}, {}, &report);
        REQUIRE(prjBytes.ok());
        CHECK(countAdsrItems(report) == 0);
    }

    SECTION("decay-only, sustain-only, and both emit exact Severity::Lost items and import resets to AHR defaults")
    {
        auto proj = makeStockCleanProject();
        proj->scenes[0].tracks[0].ampEnv.decay = 64.0 / 127.0;
        proj->scenes[0].tracks[0].ampEnv.sustain = 1.0;

        proj->scenes[2].tracks[5].ampEnv.decay = 0.0;
        proj->scenes[2].tracks[5].ampEnv.sustain = 32.0 / 127.0;

        proj->scenes[15].tracks[15].ampEnv.decay = 100.0 / 127.0;
        proj->scenes[15].tracks[15].ampEnv.sustain = 20.0 / 127.0;

        sp16::MigrationReport report;
        const auto prjBytes = sp16::exportPrj(*proj, {}, {}, &report);
        REQUIRE(prjBytes.ok());
        CHECK(countAdsrItems(report) == 3);

        struct Expect
        {
            int r;
            int t;
            const char* stockValue;
        };
        const Expect expects[] = {
            {0, 0, "decay=64, sustain=127"},
            {2, 5, "decay=0, sustain=32"},
            {15, 15, "decay=100, sustain=20"},
        };
        for (const auto& ex : expects)
        {
            const std::string path = sp16::trackPath(ex.r, ex.t) + " \xE2\x80\xBA AmpEnvelopeData.adsr";
            const auto* item = findReportItem(report, path);
            REQUIRE(item != nullptr);
            CHECK(item->severity == sp16::Severity::Lost);
            CHECK(item->stockValue == ex.stockValue);
            CHECK(item->mappedValue == "AHR (decay=0, sustain=127)");
            CHECK(item->evidence == sp16::Evidence::Assumed);
        }

        const auto reimported = sp16::importPrj(prjBytes.value());
        REQUIRE(reimported.ok());
        for (const auto& ex : expects)
        {
            const auto& e = reimported.value()
                                .project->scenes[static_cast<std::size_t>(ex.r)]
                                .tracks[static_cast<std::size_t>(ex.t)]
                                .ampEnv;
            CHECK(e.decay == Catch::Approx(0.0).margin(1e-12));
            CHECK(e.sustain == Catch::Approx(1.0).margin(1e-12));
        }
    }
}
