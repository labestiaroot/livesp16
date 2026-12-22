#include "services/store/ModelCodec.h"

#include "base/Limits.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdint>

using namespace services::store;
namespace cbor = services::store::cbor;

TEST_CASE("b3a.model_codec: legacy oversized EffectSlot arrays truncate with non-fatal warning",
          "[b3a][services][codec]")
{
    // Track insertFx (2 slots now, legacy 6).
    model::Track t;
    t.insertFx[0].type = model::EffectType::InsertDelay;
    t.insertFx[1].type = model::EffectType::InsertDelay;
    auto trackVal = toCbor(t);

    cbor::Value legacyArr(cbor::Array{});
    for (int i = 0; i < 6; ++i)
    {
        model::EffectSlot s;
        s.type = (i < 2) ? model::EffectType::InsertDelay : model::EffectType::Reverb;
        legacyArr.array().push_back(toCbor(s));
    }
    trackVal.set(22, legacyArr);

    DecodeReport report;
    model::Track out;
    fromCbor(trackVal, out, report, "track");
    CHECK(out.insertFx[0].type == model::EffectType::InsertDelay);
    CHECK(out.insertFx[1].type == model::EffectType::InsertDelay);
    bool sawTrunc = false;
    for (const auto& w : report.warnings)
        sawTrunc = sawTrunc || (w.find("legacy FX chain truncated") != std::string::npos);
    CHECK(sawTrunc);

    // Track extraInsertFx (1 slot now, legacy 4) and exact-fit array (size 1 -> no warning).
    cbor::Value legacyExtra(cbor::Array{});
    for (int i = 0; i < 4; ++i)
    {
        model::EffectSlot s;
        s.type = (i == 0) ? model::EffectType::InsertDelay : model::EffectType::Reverb;
        legacyExtra.array().push_back(toCbor(s));
    }
    auto trackVal2 = toCbor(t);
    trackVal2.set(29, legacyExtra);
    DecodeReport reportExtra;
    model::Track outExtra;
    fromCbor(trackVal2, outExtra, reportExtra, "track");
    CHECK(outExtra.extraInsertFx[0].type == model::EffectType::InsertDelay);
    bool sawExtra = false;
    for (const auto& w : reportExtra.warnings)
        sawExtra = sawExtra || (w.find("legacy FX chain truncated") != std::string::npos);
    CHECK(sawExtra);

    cbor::Value exactExtra(cbor::Array{});
    model::EffectSlot exactSlot;
    exactSlot.type = model::EffectType::Chorus;
    exactExtra.array().push_back(toCbor(exactSlot));
    auto trackExact = toCbor(t);
    trackExact.set(29, exactExtra);
    DecodeReport reportExact;
    model::Track outExact;
    fromCbor(trackExact, outExact, reportExact, "track");
    CHECK(outExact.extraInsertFx[0].type == model::EffectType::Chorus);
    CHECK(reportExact.warnings.empty());

    // Rack bus deviceChain (3 slots now, legacy 4).
    model::RackBus bus;
    bus.deviceChain[0].type = model::EffectType::Chorus;
    auto busVal = toCbor(bus);
    const long long rackKey = 11;
    cbor::Value rackLegacy(cbor::Array{});
    for (int i = 0; i < 4; ++i)
    {
        model::EffectSlot s;
        s.type = (i < 3) ? model::EffectType::Chorus : model::EffectType::Reverb;
        rackLegacy.array().push_back(toCbor(s));
    }
    busVal.set(static_cast<unsigned>(rackKey), rackLegacy);
    DecodeReport r2;
    model::RackBus busOut;
    fromCbor(busVal, busOut, r2, "bus");
    CHECK(busOut.deviceChain[0].type == model::EffectType::Chorus);
    CHECK(busOut.deviceChain[2].type == model::EffectType::Chorus);
    bool sawRack = false;
    for (const auto& w : r2.warnings)
        sawRack = sawRack || (w.find("legacy FX chain truncated") != std::string::npos);
    CHECK(sawRack);

    // Project extraSendFx (1 slot now, legacy 4) and extraSendBFx (1 slot now, legacy 4).
    model::Project proj = *model::newProject();
    auto projVal = toCbor(proj);
    cbor::Value sendLegacy(cbor::Array{});
    for (int i = 0; i < 4; ++i)
    {
        model::EffectSlot s;
        s.type = model::EffectType::Reverb;
        sendLegacy.array().push_back(toCbor(s));
    }
    projVal.set(11, sendLegacy);
    projVal.set(15, sendLegacy);
    DecodeReport rSend;
    model::Project projSend;
    fromCbor(projVal, projSend, rSend, "project");
    CHECK(projSend.extraSendFx[0].type == model::EffectType::Reverb);
    CHECK(projSend.extraSendBFx[0].type == model::EffectType::Reverb);
    int sendTruncCount = 0;
    for (const auto& w : rSend.warnings)
        if (w.find("legacy FX chain truncated") != std::string::npos)
            ++sendTruncCount;
    CHECK(sendTruncCount == 2);

    // Project master chain (3 slots total: masterFx + 2 extras; legacy 6).
    cbor::Value masterLegacy(cbor::Array{});
    for (int i = 0; i < 6; ++i)
    {
        model::EffectSlot s;
        s.type = model::EffectType::MasterLimiter;
        masterLegacy.array().push_back(toCbor(s));
    }
    auto projVal2 = toCbor(proj);
    projVal2.set(12, masterLegacy);
    DecodeReport rMaster;
    model::Project projMaster;
    fromCbor(projVal2, projMaster, rMaster, "project");
    CHECK(projMaster.extraMasterFx[0].type == model::EffectType::MasterLimiter);
    CHECK(projMaster.extraMasterFx[1].type == model::EffectType::MasterLimiter);
    bool sawMaster = false;
    for (const auto& w : rMaster.warnings)
        sawMaster = sawMaster || (w.find("legacy FX chain truncated") != std::string::npos);
    CHECK(sawMaster);
}

TEST_CASE("b3a.model_codec: legacy EffectSlot map index out of range warns (truncated)", "[b3a][services][codec]")
{
    model::Track t;
    auto v = toCbor(t);

    cbor::Value m(cbor::Map{});
    model::EffectSlot s;
    s.type = model::EffectType::InsertDelay;
    m.map().emplace_back(0, toCbor(s));
    m.map().emplace_back(base::kInsertsPerTrack, toCbor(s)); // exact overflow boundary (2 for 2-slot insertFx)
    m.map().emplace_back(-1, toCbor(s));                     // negative key -> generic ignored warning
    v.set(22, m);

    DecodeReport report;
    model::Track out;
    fromCbor(v, out, report, "track");
    CHECK(out.insertFx[0].type == model::EffectType::InsertDelay);
    bool sawTrunc = false;
    bool sawNeg = false;
    for (const auto& w : report.warnings)
    {
        sawTrunc = sawTrunc || (w.find("exceeds chain cap") != std::string::npos);
        sawNeg = sawNeg || (w.find("element index out of range (ignored)") != std::string::npos);
    }
    CHECK(sawTrunc);
    CHECK(sawNeg);
}

TEST_CASE("b3a.model_codec: ribbon.user legacy FX slot out-of-range is sanitized with warning",
          "[b3a][services][codec]")
{
    auto p = model::newProject();
    // Exact boundary: kTotalFxChainSlots - 1 (102) stays intact with no warning.
    p->ribbon.user[0][0].kind = 2;
    p->ribbon.user[0][0].scope = static_cast<std::uint16_t>(base::kTotalFxChainSlots - 1);
    // Exact overflow: kTotalFxChainSlots (103) is cleared with warning.
    p->ribbon.user[0][1].kind = 2;
    p->ribbon.user[0][1].scope = static_cast<std::uint16_t>(base::kTotalFxChainSlots);
    // Non-FX item kind (kind != 2) with scope >= cap stays intact with no warning.
    p->ribbon.user[0][2].kind = 1;
    p->ribbon.user[0][2].scope = static_cast<std::uint16_t>(base::kTotalFxChainSlots + 5);

    DecodeReport report;
    sanitizeProject(*p, report);

    CHECK(p->ribbon.user[0][0].kind == 2);
    CHECK(p->ribbon.user[0][0].scope == static_cast<std::uint16_t>(base::kTotalFxChainSlots - 1));
    CHECK(p->ribbon.user[0][1].kind == 0);
    CHECK(p->ribbon.user[0][1].scope == 0);
    CHECK(p->ribbon.user[0][2].kind == 1);
    CHECK(p->ribbon.user[0][2].scope == static_cast<std::uint16_t>(base::kTotalFxChainSlots + 5));
    int ribbonWarnings = 0;
    bool sawCleared = false;
    for (const auto& w : report.warnings)
    {
        if (w.find("ribbon.user[") != std::string::npos)
            ++ribbonWarnings;
        if (w.find("ribbon.user[0][1].scope") != std::string::npos && w.find("exceeds chain cap") != std::string::npos)
            sawCleared = true;
    }
    CHECK(ribbonWarnings == 1);
    CHECK(sawCleared);
}

TEST_CASE("b3a.model_codec: validateFxMap accepts indices 0..127 and detects duplicates in both mask words",
          "[b3a][services][codec]")
{
    std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> fxMap{};
    for (auto& row : fxMap)
        row.fill(-1);

    fxMap[0][0] = 0;
    fxMap[0][1] = 63;  // word 0 max
    fxMap[0][2] = 64;  // word 1 min
    fxMap[0][3] = 127; // word 1 max
    fxMap[1][0] = 65;
    DecodeReport report;
    CHECK(validateFxMap(fxMap, report));
    CHECK(report.warnings.empty());

    // Duplicate in word 0 (index 63).
    auto dupW0 = fxMap;
    dupW0[2][0] = 63;
    DecodeReport reportW0;
    CHECK_FALSE(validateFxMap(dupW0, reportW0));
    bool sawDup63 = false;
    for (const auto& w : reportW0.warnings)
        sawDup63 = sawDup63 || (w.find("duplicate chain index: 63") != std::string::npos);
    CHECK(sawDup63);

    // Duplicate in word 1 (index 64 and 127).
    auto dupW1 = fxMap;
    dupW1[2][2] = 64;
    dupW1[2][3] = 127;
    DecodeReport reportW1;
    CHECK_FALSE(validateFxMap(dupW1, reportW1));
    bool sawDup64 = false;
    bool sawDup127 = false;
    for (const auto& w : reportW1.warnings)
    {
        sawDup64 = sawDup64 || (w.find("duplicate chain index: 64") != std::string::npos);
        sawDup127 = sawDup127 || (w.find("duplicate chain index: 127") != std::string::npos);
    }
    CHECK(sawDup64);
    CHECK(sawDup127);

    std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> bad{};
    for (auto& row : bad)
        row.fill(-1);
    bad[0][0] = static_cast<std::int8_t>(-2);
    DecodeReport reportBad;
    CHECK_FALSE(validateFxMap(bad, reportBad));
}
