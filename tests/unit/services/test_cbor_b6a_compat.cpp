// PR-B6A Pass 2 forensic QA: CBOR round-trip, legacy backward compatibility,
// adversarial fuzzing + sanitizeProject invariants, and stock .prj export degradation.
#include "base/Limits.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/Importer.h"
#include "services/interop/sp16/StepMatrix.h"
#include "services/interop/sp16/ValueTreeCodec.h"
#include "services/store/ModelCodec.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

using namespace services::store;
namespace cbor = services::store::cbor;
namespace sp16 = services::interop::sp16;

namespace
{
// CBOR schema tags from model/fields.def (PR-B6A additions).
constexpr std::int64_t kTagTrackLoopsStart = 1;
constexpr std::int64_t kTagTrackLoopsLength = 2;
constexpr std::int64_t kTagTrackLoopsRate = 3;
constexpr std::int64_t kTagTrackLoopsReset = 4;

constexpr std::int64_t kTagStepModStep = 1;
constexpr std::int64_t kTagStepModTrack = 2;
constexpr std::int64_t kTagStepModProb = 3;
constexpr std::int64_t kTagStepModCond = 4;

constexpr std::int64_t kTagStepExtrasTrackProb = 1;
constexpr std::int64_t kTagStepExtrasTrackCond = 2;
constexpr std::int64_t kTagStepExtrasOverrides = 3;

constexpr std::int64_t kTagPatternTrackLoops = 6;
constexpr std::int64_t kTagPatternStepExtras = 7;

constexpr std::int64_t kTagSeqStepProb = 6;
constexpr std::int64_t kTagSeqStepMute = 7;

constexpr std::int64_t kTagPatternLength = 1;
constexpr std::int64_t kTagPatternMutes = 2;
constexpr std::int64_t kTagPatternSolos = 3;
constexpr std::int64_t kTagPatternCells = 4;
constexpr std::int64_t kTagPatternLocks = 5;

constexpr std::int64_t kTagSeqRetrigCount = 1;
constexpr std::int64_t kTagSeqRetrigSpeed = 2;
constexpr std::int64_t kTagSeqOffset = 3;
constexpr std::int64_t kTagSeqShiftArea = 4;
constexpr std::int64_t kTagSeqTranspose = 5;

constexpr std::int64_t kTagProjectScenes = 3;
constexpr std::int64_t kTagSceneTracks = 4;
constexpr std::int64_t kTagScenePatterns = 5;
constexpr std::int64_t kTagTrackSeq = 18;

constexpr int kTrackRateCount = 6;
constexpr int kPhaseResetCount = 7;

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

const sp16::Node* findChild(const sp16::Node& node, std::string_view type)
{
    for (const auto& child : node.children)
    {
        if (child.type == type)
            return &child;
    }
    return nullptr;
}

int countReportItems(const sp16::MigrationReport& report, std::string_view path)
{
    int count = 0;
    for (const auto& item : report.items())
    {
        if (item.path == path)
            ++count;
    }
    return count;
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

std::vector<std::byte> bytesOf(std::initializer_list<std::uint8_t> raw)
{
    std::vector<std::byte> out;
    out.reserve(raw.size());
    for (const auto b : raw)
        out.push_back(static_cast<std::byte>(b));
    return out;
}

cbor::Value makeRawByteArray(int count, std::int64_t fillValue)
{
    cbor::Value arr(cbor::Array{});
    arr.array().reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i)
        arr.array().emplace_back(fillValue);
    return arr;
}
} // namespace

TEST_CASE("b6a.cbor: full round-trip of Pattern tags 6/7 and SequencerSettings tags 6/7", "[b6a][services][codec]")
{
    auto proj = model::newProject();

    // Populate non-default trackLoops and stepExtras across all racks (0..15) and tracks (0..15).
    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto ri = static_cast<std::size_t>(r);
        auto& pat = proj->scenes[ri].patterns[static_cast<std::size_t>(r % base::kPatterns)];
        pat.length = base::kStepsPerPattern;
        pat.trackLoops.reset = static_cast<model::PhaseReset>(r % kPhaseResetCount);

        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto ti = static_cast<std::size_t>(t);
            pat.trackLoops.start[ti] = static_cast<std::uint8_t>((r * 3 + t * 2) % base::kStepsPerPattern);
            pat.trackLoops.length[ti] = static_cast<std::uint8_t>(((r + t) % base::kStepsPerPattern) + 1);
            pat.trackLoops.rate[ti] = static_cast<model::TrackRate>((r + t) % kTrackRateCount);

            // Cover probability bounds 0, 50, 100 and all StepCondition values 0..37.
            const std::uint8_t prob = static_cast<std::uint8_t>((r + t) % 3 == 0 ? 0 : ((r + t) % 3 == 1 ? 50 : 100));
            const auto cond = static_cast<model::StepCondition>((r * base::kTracks + t) % model::kStepConditionCount);
            pat.stepExtras.trackProb[ti] = prob;
            pat.stepExtras.trackCond[ti] = cond;

            const int ovStep = (r * 4 + t) % base::kStepsPerPattern;
            const std::uint8_t ovProb = prob == 0 ? static_cast<std::uint8_t>(100) : static_cast<std::uint8_t>(0);
            const auto ovCond =
                static_cast<model::StepCondition>((static_cast<int>(cond) + 1) % model::kStepConditionCount);
            pat.stepExtras.setOverride(ovStep, t, ovProb, ovCond);

            // SequencerSettings tags 6 (stepProb) and 7 (stepMute) across edge values.
            auto& seq = proj->scenes[ri].tracks[ti].seq;
            seq.stepProb = (t % 3 == 0) ? 0 : ((t % 3 == 1) ? 50 : 100);
            seq.stepMute = ((r + t) % 2) == 1;
        }
    }

    // Exercise boundary step/track indices (0, 63) and non-trivial override-only pattern.
    {
        auto& boundaryPat = proj->scenes[0].patterns[1];
        boundaryPat.stepExtras.setOverride(0, 0, 42, model::StepCondition::First);
        boundaryPat.stepExtras.setOverride(base::kStepsPerPattern - 1, base::kTracks - 1, 0,
                                           model::StepCondition::R8of8);
        boundaryPat.stepExtras.setOverride(15, 7, 100, model::StepCondition::R3of7);
    }

    const cbor::Value encoded = toCbor(*proj);
    const cbor::Bytes raw = cbor::encode(encoded);
    auto decodedBytes = cbor::decode(raw);
    REQUIRE(decodedBytes.ok());

    DecodeReport decodeReport;
    auto out = std::make_unique<model::Project>();
    fromCbor(decodedBytes.value(), *out, decodeReport, "project");
    CHECK(decodeReport.warnings.empty());
    CHECK(decodeReport.unknownFields == 0);
    CHECK(*out == *proj);

    // Explicit bit-exact spot checks across racks/tracks/patterns.
    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto ri = static_cast<std::size_t>(r);
        const auto pi = static_cast<std::size_t>(r % base::kPatterns);
        CHECK(out->scenes[ri].patterns[pi].trackLoops == proj->scenes[ri].patterns[pi].trackLoops);
        CHECK(out->scenes[ri].patterns[pi].stepExtras == proj->scenes[ri].patterns[pi].stepExtras);
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto ti = static_cast<std::size_t>(t);
            CHECK(out->scenes[ri].tracks[ti].seq.stepProb == proj->scenes[ri].tracks[ti].seq.stepProb);
            CHECK(out->scenes[ri].tracks[ti].seq.stepMute == proj->scenes[ri].tracks[ti].seq.stepMute);
        }
    }

    // Running sanitizeProject on valid round-tripped data emits zero warnings.
    DecodeReport sanitizeReport;
    sanitizeProject(*out, sanitizeReport);
    CHECK(sanitizeReport.warnings.empty());
}

TEST_CASE("b6a.cbor: sparse wire layout for default vs non-default tags 6 and 7", "[b6a][services][codec]")
{
    // Default Pattern omits tags 6 and 7 entirely.
    model::Pattern defaultPat;
    const cbor::Value defaultPatCbor = toCbor(defaultPat);
    CHECK(defaultPatCbor.isMap());
    CHECK(defaultPatCbor.find(kTagPatternTrackLoops) == nullptr);
    CHECK(defaultPatCbor.find(kTagPatternStepExtras) == nullptr);

    // Pattern with only trackLoops.reset non-default emits tag 6 -> {4: reset}, omits inner tags 1..3 and outer tag 7.
    model::Pattern resetOnlyPat;
    resetOnlyPat.trackLoops.reset = model::PhaseReset::Bars4;
    const cbor::Value resetPatCbor = toCbor(resetOnlyPat);
    const auto* loopsNode = resetPatCbor.find(kTagPatternTrackLoops);
    REQUIRE(loopsNode != nullptr);
    REQUIRE(loopsNode->isMap());
    CHECK(loopsNode->find(kTagTrackLoopsStart) == nullptr);
    CHECK(loopsNode->find(kTagTrackLoopsLength) == nullptr);
    CHECK(loopsNode->find(kTagTrackLoopsRate) == nullptr);
    REQUIRE(loopsNode->find(kTagTrackLoopsReset) != nullptr);
    CHECK(loopsNode->find(kTagTrackLoopsReset)->asInt() == static_cast<int>(model::PhaseReset::Bars4));
    CHECK(resetPatCbor.find(kTagPatternStepExtras) == nullptr);

    // Pattern with only one StepModifier override emits tag 7 with sparse inner StepModifier tags.
    model::Pattern ovOnlyPat;
    ovOnlyPat.stepExtras.setOverride(0, 0, 100, model::StepCondition::R1of2);
    const cbor::Value ovPatCbor = toCbor(ovOnlyPat);
    CHECK(ovPatCbor.find(kTagPatternTrackLoops) == nullptr);
    const auto* extrasNode = ovPatCbor.find(kTagPatternStepExtras);
    REQUIRE(extrasNode != nullptr);
    const auto* ovArr = extrasNode->find(kTagStepExtrasOverrides);
    REQUIRE(ovArr != nullptr);
    REQUIRE(ovArr->isArray());
    REQUIRE(ovArr->asArray().size() == 1);
    const auto& ovMap = ovArr->asArray()[0];
    CHECK(ovMap.find(kTagStepModStep) == nullptr);  // default 0 omitted
    CHECK(ovMap.find(kTagStepModTrack) == nullptr); // default 0 omitted
    CHECK(ovMap.find(kTagStepModProb) == nullptr);  // default 100 omitted
    REQUIRE(ovMap.find(kTagStepModCond) != nullptr);
    CHECK(ovMap.find(kTagStepModCond)->asInt() == static_cast<int>(model::StepCondition::R1of2));

    // SequencerSettings omits tags 6/7 at defaults (100, false) and writes them at non-defaults (0, 50, true).
    model::SequencerSettings defaultSeq;
    const cbor::Value defaultSeqCbor = toCbor(defaultSeq);
    CHECK(defaultSeqCbor.find(kTagSeqStepProb) == nullptr);
    CHECK(defaultSeqCbor.find(kTagSeqStepMute) == nullptr);

    for (const int prob : {0, 50, 100})
    {
        for (const bool mute : {false, true})
        {
            model::SequencerSettings seq;
            seq.stepProb = prob;
            seq.stepMute = mute;
            const cbor::Value encodedSeq = toCbor(seq);
            const auto* pNode = encodedSeq.find(kTagSeqStepProb);
            const auto* mNode = encodedSeq.find(kTagSeqStepMute);
            if (prob == 100)
                CHECK(pNode == nullptr);
            else
            {
                REQUIRE(pNode != nullptr);
                CHECK(pNode->asInt() == prob);
            }
            if (! mute)
                CHECK(mNode == nullptr);
            else
            {
                REQUIRE(mNode != nullptr);
                CHECK(mNode->asBool() == true);
            }

            const auto bytes = cbor::encode(encodedSeq);
            const auto decoded = cbor::decode(bytes);
            REQUIRE(decoded.ok());
            DecodeReport rep;
            model::SequencerSettings back;
            fromCbor(decoded.value(), back, rep, "seq");
            CHECK(rep.warnings.empty());
            CHECK(back == seq);
        }
    }
}

TEST_CASE("b6a.cbor: legacy CBOR lacking tags 6 and 7 decodes cleanly to canonical defaults", "[b6a][services][codec]")
{
    SECTION("stripped tags from encoded full project preserve legacy fields and restore defaults")
    {
        auto proj = model::newProject();
        auto& pat = proj->scenes[2].patterns[3];
        pat.length = 32;
        pat.trackMutes[4] = true;
        pat.trackSolos[5] = true;
        pat.cells[1][7] = {model::Trig::Full, 99, -2, 1};
        pat.setLock({7, 1, model::LockSlot::Volume, 88.0, model::LockChange::Hold});
        pat.trackLoops.start[1] = 4;
        pat.trackLoops.length[1] = 12;
        pat.trackLoops.rate[1] = model::TrackRate::Div8;
        pat.trackLoops.reset = model::PhaseReset::Bar1;
        pat.stepExtras.trackProb[1] = 35;
        pat.stepExtras.trackCond[1] = model::StepCondition::R2of3;
        pat.stepExtras.setOverride(7, 1, 10, model::StepCondition::NotFirst);

        auto& seq = proj->scenes[2].tracks[1].seq;
        seq.retriggerCount = 3;
        seq.retriggerSpeed = 4;
        seq.offset = -6;
        seq.stepShiftArea = 0;
        seq.transpose = 7;
        seq.stepProb = 25;
        seq.stepMute = true;

        cbor::Value root = toCbor(*proj);
        auto* scenesVal = findMutableMapValue(root, kTagProjectScenes);
        REQUIRE(scenesVal != nullptr);
        auto* scene2Val = findMutableMapValue(*scenesVal, 2);
        REQUIRE(scene2Val != nullptr);
        auto* patsVal = findMutableMapValue(*scene2Val, kTagScenePatterns);
        REQUIRE(patsVal != nullptr);
        auto* pat3Val = findMutableMapValue(*patsVal, 3);
        REQUIRE(pat3Val != nullptr);
        REQUIRE(pat3Val->find(kTagPatternTrackLoops) != nullptr);
        REQUIRE(pat3Val->find(kTagPatternStepExtras) != nullptr);
        eraseMapKey(*pat3Val, kTagPatternTrackLoops);
        eraseMapKey(*pat3Val, kTagPatternStepExtras);

        auto* tracksVal = findMutableMapValue(*scene2Val, kTagSceneTracks);
        REQUIRE(tracksVal != nullptr);
        auto* track1Val = findMutableMapValue(*tracksVal, 1);
        REQUIRE(track1Val != nullptr);
        auto* seqVal = findMutableMapValue(*track1Val, kTagTrackSeq);
        REQUIRE(seqVal != nullptr);
        REQUIRE(seqVal->find(kTagSeqStepProb) != nullptr);
        REQUIRE(seqVal->find(kTagSeqStepMute) != nullptr);
        eraseMapKey(*seqVal, kTagSeqStepProb);
        eraseMapKey(*seqVal, kTagSeqStepMute);

        const auto raw = cbor::encode(root);
        const auto decoded = cbor::decode(raw);
        REQUIRE(decoded.ok());

        DecodeReport report;
        auto out = std::make_unique<model::Project>();
        fromCbor(decoded.value(), *out, report, "project");
        CHECK(report.warnings.empty());
        CHECK(report.unknownFields == 0);

        const auto& outPat = out->scenes[2].patterns[3];
        CHECK(outPat.length == 32);
        CHECK(outPat.trackMutes[4] == true);
        CHECK(outPat.trackSolos[5] == true);
        CHECK(outPat.cells[1][7] == pat.cells[1][7]);
        CHECK(outPat.locks == pat.locks);
        CHECK(outPat.trackLoops == model::TrackLoops{});
        CHECK(outPat.stepExtras == model::PatternStepExtras{});
        CHECK(outPat.stepExtras.overrides.empty());

        const auto& outSeq = out->scenes[2].tracks[1].seq;
        CHECK(outSeq.retriggerCount == 3);
        CHECK(outSeq.retriggerSpeed == 4);
        CHECK(outSeq.offset == -6);
        CHECK(outSeq.stepShiftArea == 0);
        CHECK(outSeq.transpose == 7);
        CHECK(outSeq.stepProb == 100);
        CHECK(outSeq.stepMute == false);
    }

    SECTION("hand-built raw legacy CBOR maps with only tags 1..5 decode cleanly")
    {
        cbor::Value rawPat(cbor::Map{});
        rawPat.set(kTagPatternLength, 24);
        rawPat.set(kTagPatternMutes, makeRawByteArray(base::kTracks, 0));
        rawPat.set(kTagPatternSolos, makeRawByteArray(base::kTracks, 0));
        rawPat.set(kTagPatternCells, cbor::Value(cbor::Map{}));
        rawPat.set(kTagPatternLocks, cbor::Value(cbor::Array{}));
        const auto patDecoded = cbor::decode(cbor::encode(rawPat));
        REQUIRE(patDecoded.ok());

        DecodeReport patRep;
        model::Pattern patOut;
        fromCbor(patDecoded.value(), patOut, patRep, "pattern");
        CHECK(patRep.warnings.empty());
        CHECK(patOut.length == 24);
        CHECK(patOut.trackLoops == model::TrackLoops{});
        CHECK(patOut.stepExtras == model::PatternStepExtras{});
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto ti = static_cast<std::size_t>(t);
            CHECK(patOut.trackLoops.start[ti] == 0);
            CHECK(patOut.trackLoops.length[ti] == 0);
            CHECK(patOut.trackLoops.rate[ti] == model::TrackRate::Div16);
            CHECK(patOut.stepExtras.trackProb[ti] == 100u);
            CHECK(patOut.stepExtras.trackCond[ti] == model::StepCondition::Always);
        }
        CHECK(patOut.trackLoops.reset == model::PhaseReset::Free);

        cbor::Value rawSeq(cbor::Map{});
        rawSeq.set(kTagSeqRetrigCount, 2);
        rawSeq.set(kTagSeqRetrigSpeed, 1);
        rawSeq.set(kTagSeqOffset, 5);
        rawSeq.set(kTagSeqShiftArea, 0);
        rawSeq.set(kTagSeqTranspose, -3);
        const auto seqDecoded = cbor::decode(cbor::encode(rawSeq));
        REQUIRE(seqDecoded.ok());

        DecodeReport seqRep;
        model::SequencerSettings seqOut;
        fromCbor(seqDecoded.value(), seqOut, seqRep, "seq");
        CHECK(seqRep.warnings.empty());
        CHECK(seqOut.retriggerCount == 2);
        CHECK(seqOut.retriggerSpeed == 1);
        CHECK(seqOut.offset == 5);
        CHECK(seqOut.stepShiftArea == 0);
        CHECK(seqOut.transpose == -3);
        CHECK(seqOut.stepProb == 100);
        CHECK(seqOut.stepMute == false);
    }
}

TEST_CASE("b6a.cbor: adversarial wrong types, invalid enums, and malformed CBOR fail safely", "[b6a][services][codec]")
{
    SECTION("wrong-typed Pattern tags 6 and 7 emit warnings and preserve defaults")
    {
        const std::vector<cbor::Value> badContainers = {
            cbor::Value(42), cbor::Value(true), cbor::Value("bad"), cbor::Value(nullptr), cbor::Value(cbor::Array{}),
        };
        for (const auto& bad : badContainers)
        {
            cbor::Value rawPat(cbor::Map{});
            rawPat.set(kTagPatternTrackLoops, bad);
            rawPat.set(kTagPatternStepExtras, bad);

            DecodeReport rep;
            model::Pattern out;
            fromCbor(rawPat, out, rep, "pattern");
            CHECK(out.trackLoops == model::TrackLoops{});
            CHECK(out.stepExtras == model::PatternStepExtras{});
            CHECK(hasWarningContaining(rep, "pattern.trackLoops: not a map"));
            CHECK(hasWarningContaining(rep, "pattern.stepExtras: not a map"));
        }
    }

    SECTION("out-of-range uint8 and invalid enum values inside tags 6 and 7 keep safe defaults")
    {
        cbor::Value loops(cbor::Map{});
        auto badStart = makeRawByteArray(base::kTracks, 0);
        badStart.array()[0] = cbor::Value(-1);
        badStart.array()[1] = cbor::Value(256);
        badStart.array()[2] = cbor::Value("oops");
        loops.set(kTagTrackLoopsStart, badStart);

        auto badLen = makeRawByteArray(base::kTracks, 0);
        badLen.array()[0] = cbor::Value(-5);
        badLen.array()[1] = cbor::Value(300);
        loops.set(kTagTrackLoopsLength, badLen);

        auto badRate = makeRawByteArray(base::kTracks, static_cast<int>(model::TrackRate::Div16));
        badRate.array()[0] = cbor::Value(-1);
        badRate.array()[1] = cbor::Value(kTrackRateCount);
        badRate.array()[2] = cbor::Value(255);
        badRate.array()[3] = cbor::Value(static_cast<int>(model::TrackRate::Div32));
        badRate.array()[4] = cbor::Value(static_cast<int>(model::TrackRate::Div4));
        loops.set(kTagTrackLoopsRate, badRate);

        loops.set(kTagTrackLoopsReset, cbor::Value(kPhaseResetCount));

        cbor::Value extras(cbor::Map{});
        auto badProb = makeRawByteArray(base::kTracks, 100);
        badProb.array()[0] = cbor::Value(-1);
        badProb.array()[1] = cbor::Value(256);
        badProb.array()[2] = cbor::Value(101); // fits uint8_t -> sanitizeProject clamps to 100
        extras.set(kTagStepExtrasTrackProb, badProb);

        auto badCond = makeRawByteArray(base::kTracks, 0);
        badCond.array()[0] = cbor::Value(-1);
        badCond.array()[1] = cbor::Value(model::kStepConditionCount);
        badCond.array()[2] = cbor::Value(255);
        badCond.array()[3] = cbor::Value(model::kStepConditionCount - 1);
        extras.set(kTagStepExtrasTrackCond, badCond);

        cbor::Value overrides(cbor::Array{});
        overrides.array().push_back(cbor::Value("not-a-map"));
        cbor::Value badMod(cbor::Map{});
        badMod.set(cbor::Value("strKey"), cbor::Value(1));
        badMod.set(kTagStepModStep, cbor::Value(-1));
        badMod.set(kTagStepModTrack, cbor::Value(256));
        badMod.set(kTagStepModProb, cbor::Value(-1));
        badMod.set(kTagStepModCond, cbor::Value(model::kStepConditionCount));
        overrides.array().push_back(badMod);
        extras.set(kTagStepExtrasOverrides, overrides);

        cbor::Value rawPat(cbor::Map{});
        rawPat.set(kTagPatternTrackLoops, loops);
        rawPat.set(kTagPatternStepExtras, extras);

        DecodeReport rep;
        model::Pattern out;
        fromCbor(rawPat, out, rep, "pattern");

        CHECK(out.trackLoops.start[0] == 0);
        CHECK(out.trackLoops.start[1] == 0);
        CHECK(out.trackLoops.start[2] == 0);
        CHECK(out.trackLoops.length[0] == 0);
        CHECK(out.trackLoops.length[1] == 0);
        CHECK(out.trackLoops.rate[0] == model::TrackRate::Div16);
        CHECK(out.trackLoops.rate[1] == model::TrackRate::Div16);
        CHECK(out.trackLoops.rate[2] == model::TrackRate::Div16);
        CHECK(out.trackLoops.rate[3] == model::TrackRate::Div32);
        CHECK(out.trackLoops.rate[4] == model::TrackRate::Div4);
        CHECK(out.trackLoops.reset == model::PhaseReset::Free);

        CHECK(out.stepExtras.trackProb[0] == 100u);
        CHECK(out.stepExtras.trackProb[1] == 100u);
        CHECK(out.stepExtras.trackProb[2] == 101u); // uint8_t value deferred to sanitizeProject
        CHECK(out.stepExtras.trackCond[0] == model::StepCondition::Always);
        CHECK(out.stepExtras.trackCond[1] == model::StepCondition::Always);
        CHECK(out.stepExtras.trackCond[2] == model::StepCondition::Always);
        CHECK(out.stepExtras.trackCond[3] == model::StepCondition::R8of8);

        CHECK(hasWarningContaining(rep, "pattern.trackLoops.start[0]: out of range"));
        CHECK(hasWarningContaining(rep, "pattern.trackLoops.start[2]: not an integer"));
        CHECK(hasWarningContaining(rep, "pattern.trackLoops.rate[1]: invalid enum value"));
        CHECK(hasWarningContaining(rep, "pattern.trackLoops.reset: invalid enum value"));
        CHECK(hasWarningContaining(rep, "pattern.stepExtras.trackCond[1]: invalid enum value"));
        CHECK(hasWarningContaining(rep, "pattern.stepExtras.overrides[0]: not a map"));
        CHECK(hasWarningContaining(rep, "pattern.stepExtras.overrides[1]: a text key (ignored)"));
        CHECK(hasWarningContaining(rep, "pattern.stepExtras.overrides[1].cond: invalid enum value"));
    }

    SECTION("adversarial SequencerSettings tags 6 and 7 wrong types and int64 extremes")
    {
        for (const auto& badProb :
             {cbor::Value("50"), cbor::Value(true), cbor::Value(50.5), cbor::Value(nullptr), cbor::Value(cbor::Array{}),
              cbor::Value(std::numeric_limits<long long>::max()), cbor::Value(std::numeric_limits<long long>::min())})
        {
            cbor::Value rawSeq(cbor::Map{});
            rawSeq.set(kTagSeqStepProb, badProb);
            DecodeReport rep;
            model::SequencerSettings out;
            fromCbor(rawSeq, out, rep, "seq");
            CHECK(out.stepProb == 100);
            CHECK(hasWarningContaining(rep, "seq.stepProb:"));
        }

        for (const auto& badMute : {cbor::Value("true"), cbor::Value(1.5), cbor::Value(nullptr),
                                    cbor::Value(cbor::Array{}), cbor::Value(cbor::Map{})})
        {
            cbor::Value rawSeq(cbor::Map{});
            rawSeq.set(kTagSeqStepMute, badMute);
            DecodeReport rep;
            model::SequencerSettings out;
            fromCbor(rawSeq, out, rep, "seq");
            CHECK(out.stepMute == false);
            CHECK(hasWarningContaining(rep, "seq.stepMute: not a boolean"));
        }

        // CBOR integer bool fallback per ModelCodec.h (0 -> false, nonzero -> true).
        cbor::Value intMute(cbor::Map{});
        intMute.set(kTagSeqStepMute, cbor::Value(1));
        DecodeReport intRep;
        model::SequencerSettings intOut;
        fromCbor(intMute, intOut, intRep, "seq");
        CHECK(intRep.warnings.empty());
        CHECK(intOut.stepMute == true);
    }

    SECTION("truncated and malformed raw CBOR payloads for tags 6 and 7 are rejected cleanly")
    {
        model::Pattern sample;
        sample.trackLoops.reset = model::PhaseReset::Bar1;
        sample.stepExtras.setOverride(3, 2, 40, model::StepCondition::R1of4);
        const auto valid = cbor::encode(toCbor(sample));
        REQUIRE(valid.size() > 4);

        // Every strict prefix truncation must fail cleanly.
        for (std::size_t n = 0; n < valid.size(); ++n)
        {
            const auto res = cbor::decode(std::span<const std::byte>(valid.data(), n));
            CHECK_FALSE(res.ok());
        }

        // Trailing garbage byte after a valid map must fail cleanly.
        auto withTrailing = valid;
        withTrailing.push_back(std::byte{0x00});
        CHECK_FALSE(cbor::decode(withTrailing).ok());

        // Duplicate map key (tag 6 repeated): {6: {}, 6: {}}.
        CHECK_FALSE(cbor::decode(bytesOf({0xA2, 0x06, 0xA0, 0x06, 0xA0})).ok());
        // Indefinite-length array under tag 7: {7: [_]}.
        CHECK_FALSE(cbor::decode(bytesOf({0xA1, 0x07, 0x9F, 0xFF})).ok());
        // Disallowed CBOR major-6 tag on tag 6: {6: 6(0)}.
        CHECK_FALSE(cbor::decode(bytesOf({0xA1, 0x06, 0xC6, 0x00})).ok());
    }
}

TEST_CASE("b6a.cbor: sanitizeProject clamps, deduplicates, sorts, and prunes PR-B6A invariants",
          "[b6a][services][codec]")
{
    auto proj = model::newProject();

    // Valid exact boundaries must pass with zero warnings.
    auto& cleanPat = proj->scenes[1].patterns[0];
    cleanPat.trackLoops.start[0] = static_cast<std::uint8_t>(base::kStepsPerPattern - 1);
    cleanPat.trackLoops.length[0] = static_cast<std::uint8_t>(base::kStepsPerPattern);
    cleanPat.trackLoops.length[1] = 0;
    cleanPat.trackLoops.rate[0] = model::TrackRate::Div32;
    cleanPat.trackLoops.rate[1] = model::TrackRate::Div4;
    cleanPat.trackLoops.reset = model::PhaseReset::Bars16;
    cleanPat.stepExtras.trackProb[0] = 0u;
    cleanPat.stepExtras.trackProb[1] = 100u;
    cleanPat.stepExtras.trackCond[0] = model::StepCondition::Always;
    cleanPat.stepExtras.trackCond[1] = model::StepCondition::R8of8;
    cleanPat.stepExtras.overrides = {
        {0, 0, 50, model::StepCondition::First},
        {base::kStepsPerPattern - 1, base::kTracks - 1, 0, model::StepCondition::R8of8},
    };
    proj->scenes[1].tracks[0].seq.stepProb = 0;
    proj->scenes[1].tracks[1].seq.stepProb = 100;

    DecodeReport cleanRep;
    sanitizeProject(*proj, cleanRep);
    CHECK(cleanRep.warnings.empty());

    // Now inject out-of-range, invalid enum, unsorted, duplicate, and redundant entries.
    auto& dirtyPat = proj->scenes[0].patterns[2];
    dirtyPat.trackLoops.reset = static_cast<model::PhaseReset>(kPhaseResetCount);
    dirtyPat.trackLoops.start[0] = static_cast<std::uint8_t>(base::kStepsPerPattern);
    dirtyPat.trackLoops.start[1] = 255u;
    dirtyPat.trackLoops.length[0] = static_cast<std::uint8_t>(base::kStepsPerPattern + 1);
    dirtyPat.trackLoops.length[1] = 255u;
    dirtyPat.trackLoops.rate[0] = static_cast<model::TrackRate>(kTrackRateCount);
    dirtyPat.trackLoops.rate[1] = static_cast<model::TrackRate>(255u);

    dirtyPat.stepExtras.trackProb[0] = 101u;
    dirtyPat.stepExtras.trackProb[1] = 255u;
    dirtyPat.stepExtras.trackProb[2] = 70u;
    dirtyPat.stepExtras.trackCond[0] = static_cast<model::StepCondition>(model::kStepConditionCount);
    dirtyPat.stepExtras.trackCond[1] = static_cast<model::StepCondition>(255u);
    dirtyPat.stepExtras.trackCond[2] = model::StepCondition::R1of2;

    dirtyPat.stepExtras.overrides = {
        // Invalid indices -> dropped.
        {static_cast<std::uint8_t>(base::kStepsPerPattern), 0, 50, model::StepCondition::First},
        {0, static_cast<std::uint8_t>(base::kTracks), 50, model::StepCondition::First},
        // Out-of-range prob on default track (100, Always) -> clamped to 100, then pruned as redundant.
        {9, 0, 150, model::StepCondition::Always},
        // Invalid cond on default track (100, Always) -> reset to Always, then pruned as redundant.
        {10, 0, 100, static_cast<model::StepCondition>(model::kStepConditionCount)},
        // Redundant override matching non-default track 2 (70, R1of2) -> pruned.
        {11, 2, 70, model::StepCondition::R1of2},
        // Duplicate (5, 3): first entry non-default, last entry default -> last wins and gets pruned.
        {5, 3, 20, model::StepCondition::First},
        {5, 3, 100, model::StepCondition::Always},
        // Unsorted valid entries + duplicate (2, 1): last entry (prob 33, R3of4) wins.
        {8, 1, 120, static_cast<model::StepCondition>(model::kStepConditionCount + 5)},
        {2, 4, 25, model::StepCondition::NotFirst},
        {2, 1, 80, model::StepCondition::R1of4},
        {2, 1, 33, model::StepCondition::R3of4},
    };

    proj->scenes[0].tracks[0].seq.stepProb = -1;
    proj->scenes[0].tracks[1].seq.stepProb = 101;

    // Also verify uint8_t overflow values (>63 / >64 / >100) arriving via raw CBOR -> fromCbor -> sanitizeProject.
    cbor::Value rawLoopOv(cbor::Map{});
    auto rawStart = makeRawByteArray(base::kTracks, 0);
    rawStart.array()[4] = cbor::Value(200);
    auto rawLen = makeRawByteArray(base::kTracks, 0);
    rawLen.array()[4] = cbor::Value(200);
    rawLoopOv.set(kTagTrackLoopsStart, rawStart);
    rawLoopOv.set(kTagTrackLoopsLength, rawLen);
    cbor::Value rawExtOv(cbor::Map{});
    auto rawProb = makeRawByteArray(base::kTracks, 100);
    rawProb.array()[4] = cbor::Value(200);
    cbor::Value rawMods(cbor::Array{});
    cbor::Value rawMod(cbor::Map{});
    rawMod.set(kTagStepModStep, cbor::Value(200));
    rawMod.set(kTagStepModTrack, cbor::Value(200));
    rawMod.set(kTagStepModProb, cbor::Value(200));
    rawMods.array().push_back(rawMod);
    rawExtOv.set(kTagStepExtrasTrackProb, rawProb);
    rawExtOv.set(kTagStepExtrasOverrides, rawMods);
    cbor::Value rawPatOv(cbor::Map{});
    rawPatOv.set(kTagPatternTrackLoops, rawLoopOv);
    rawPatOv.set(kTagPatternStepExtras, rawExtOv);
    DecodeReport cborRep;
    fromCbor(rawPatOv, proj->scenes[3].patterns[1], cborRep, "scenes[3].patterns[1]");
    CHECK(cborRep.warnings.empty());

    DecodeReport rep;
    sanitizeProject(*proj, rep);

    CHECK(proj->scenes[3].patterns[1].trackLoops.start[4] == static_cast<std::uint8_t>(base::kStepsPerPattern - 1));
    CHECK(proj->scenes[3].patterns[1].trackLoops.length[4] == static_cast<std::uint8_t>(base::kStepsPerPattern));
    CHECK(proj->scenes[3].patterns[1].stepExtras.trackProb[4] == 100u);
    CHECK(proj->scenes[3].patterns[1].stepExtras.overrides.empty());
    CHECK(hasWarningContaining(rep, "scenes[3].patterns[1].trackLoops.start[4]"));
    CHECK(hasWarningContaining(rep, "scenes[3].patterns[1].trackLoops.length[4]"));
    CHECK(hasWarningContaining(rep, "scenes[3].patterns[1].stepExtras.trackProb[4]"));
    CHECK(hasWarningContaining(rep, "scenes[3].patterns[1].stepExtras.overrides"));

    CHECK(dirtyPat.trackLoops.reset == model::PhaseReset::Free);
    CHECK(dirtyPat.trackLoops.start[0] == static_cast<std::uint8_t>(base::kStepsPerPattern - 1));
    CHECK(dirtyPat.trackLoops.start[1] == static_cast<std::uint8_t>(base::kStepsPerPattern - 1));
    CHECK(dirtyPat.trackLoops.length[0] == static_cast<std::uint8_t>(base::kStepsPerPattern));
    CHECK(dirtyPat.trackLoops.length[1] == static_cast<std::uint8_t>(base::kStepsPerPattern));
    CHECK(dirtyPat.trackLoops.rate[0] == model::TrackRate::Div16);
    CHECK(dirtyPat.trackLoops.rate[1] == model::TrackRate::Div16);

    CHECK(dirtyPat.stepExtras.trackProb[0] == 100u);
    CHECK(dirtyPat.stepExtras.trackProb[1] == 100u);
    CHECK(dirtyPat.stepExtras.trackProb[2] == 70u);
    CHECK(dirtyPat.stepExtras.trackCond[0] == model::StepCondition::Always);
    CHECK(dirtyPat.stepExtras.trackCond[1] == model::StepCondition::Always);
    CHECK(dirtyPat.stepExtras.trackCond[2] == model::StepCondition::R1of2);

    REQUIRE(dirtyPat.stepExtras.overrides.size() == 2);
    CHECK(dirtyPat.stepExtras.overrides[0] == model::StepModifier{2, 1, 33, model::StepCondition::R3of4});
    CHECK(dirtyPat.stepExtras.overrides[1] == model::StepModifier{2, 4, 25, model::StepCondition::NotFirst});
    CHECK(std::is_sorted(dirtyPat.stepExtras.overrides.begin(), dirtyPat.stepExtras.overrides.end(),
                         model::StepModifier::before));

    CHECK(proj->scenes[0].tracks[0].seq.stepProb == 0);
    CHECK(proj->scenes[0].tracks[1].seq.stepProb == 100);

    CHECK(hasWarningContaining(rep, "scenes[0].patterns[2].trackLoops.reset"));
    CHECK(hasWarningContaining(rep, "scenes[0].patterns[2].trackLoops.start[0]"));
    CHECK(hasWarningContaining(rep, "scenes[0].patterns[2].trackLoops.length[0]"));
    CHECK(hasWarningContaining(rep, "scenes[0].patterns[2].trackLoops.rate[0]"));
    CHECK(hasWarningContaining(rep, "scenes[0].patterns[2].stepExtras.trackProb[0]"));
    CHECK(hasWarningContaining(rep, "scenes[0].patterns[2].stepExtras.trackCond[0]"));
    CHECK(hasWarningContaining(rep, "scenes[0].patterns[2].stepExtras.overrides"));
    CHECK(hasWarningContaining(rep, "scenes[0].tracks[0].seq.stepProb"));
    CHECK(hasWarningContaining(rep, "scenes[0].tracks[1].seq.stepProb"));

    // Idempotence: second sanitize pass produces zero warnings and identical state.
    const auto snapshot = *proj;
    DecodeReport rep2;
    sanitizeProject(*proj, rep2);
    CHECK(rep2.warnings.empty());
    CHECK(*proj == snapshot);
}

TEST_CASE("b6a.export: default trackLoops and stepExtras emit zero PR-B6A warnings", "[b6a][services][interop]")
{
    auto proj = makeStockCleanProject();
    auto& pat = proj->scenes[0].patterns[0];
    pat.length = base::kStepsPerPattern;
    pat.cells[0][0].trig = model::Trig::Full;
    pat.cells[0][15].trig = model::Trig::Full;
    pat.cells[0][base::kStepsPerPattern - 1].trig = model::Trig::Full;

    sp16::MigrationReport report;
    const auto prjBytes = sp16::exportPrj(*proj, {}, {}, &report);
    REQUIRE(prjBytes.ok());
    CHECK(report.items().empty());
    CHECK(countReportItems(report, "Patterns.trackLoops") == 0);
    CHECK(countReportItems(report, "Patterns.stepExtras") == 0);

    const auto tree = sp16::readContainer(prjBytes.value());
    REQUIRE(tree.ok());
    const auto imported = sp16::importTree(tree.value());
    REQUIRE(imported.ok());
    const auto& inPat = imported.value().project->scenes[0].patterns[0];
    CHECK(inPat.length == base::kStepsPerPattern);
    CHECK(inPat.cells[0][0].trig == model::Trig::Full);
    CHECK(inPat.cells[0][15].trig == model::Trig::Full);
    CHECK(inPat.cells[0][base::kStepsPerPattern - 1].trig == model::Trig::Full);
    CHECK(inPat.trackLoops == model::TrackLoops{});
    CHECK(inPat.stepExtras == model::PatternStepExtras{});
}

TEST_CASE("b6a.export: each non-default trackLoops and stepExtras field triggers non-fatal warning",
          "[b6a][services][interop]")
{
    SECTION("polymeter triggers on length != patLen, start != 0, rate != Div16, and reset != Free")
    {
        for (int variant = 0; variant < 4; ++variant)
        {
            INFO("variant=" << variant);
            auto proj = makeStockCleanProject();
            auto& pat = proj->scenes[0].patterns[0];
            pat.length = 16;
            pat.cells[0][0].trig = model::Trig::Full;
            pat.cells[0][15].trig = model::Trig::Full;
            if (variant == 0)
                pat.trackLoops.length[0] = 12;
            else if (variant == 1)
                pat.trackLoops.start[1] = 2;
            else if (variant == 2)
                pat.trackLoops.rate[2] = model::TrackRate::Div8T;
            else
                pat.trackLoops.reset = model::PhaseReset::Bars2;

            sp16::MigrationReport report;
            const auto prjBytes = sp16::exportPrj(*proj, {}, {}, &report);
            REQUIRE(prjBytes.ok());
            CHECK(countReportItems(report, "Patterns.trackLoops") == 1);
            CHECK(countReportItems(report, "Patterns.stepExtras") == 0);
            const auto* item = findReportItem(report, "Patterns.trackLoops");
            REQUIRE(item != nullptr);
            CHECK(item->severity == sp16::Severity::Lost);
            CHECK(item->stockValue == "1 patterns");
            CHECK(item->mappedValue == "1/16 global pattern length");
        }
    }

    SECTION("start >= patLen falls back to uniform pattern grid without polymeter warning")
    {
        auto proj = makeStockCleanProject();
        auto& pat = proj->scenes[0].patterns[0];
        pat.length = 16;
        pat.trackLoops.start[0] = 20;

        sp16::MigrationReport report;
        const auto prjBytes = sp16::exportPrj(*proj, {}, {}, &report);
        REQUIRE(prjBytes.ok());
        CHECK(countReportItems(report, "Patterns.trackLoops") == 0);
    }

    SECTION("stepExtras triggers on trackProb < 100, trackCond != Always, prob override, and cond override")
    {
        for (int variant = 0; variant < 4; ++variant)
        {
            INFO("variant=" << variant);
            auto proj = makeStockCleanProject();
            auto& pat = proj->scenes[0].patterns[0];
            if (variant == 0)
                pat.stepExtras.trackProb[3] = 75u;
            else if (variant == 1)
                pat.stepExtras.trackCond[4] = model::StepCondition::R2of4;
            else if (variant == 2)
                pat.stepExtras.overrides.push_back({5, 2, 40u, model::StepCondition::Always});
            else
                pat.stepExtras.overrides.push_back({7, 1, 100u, model::StepCondition::NotFirst});

            sp16::MigrationReport report;
            const auto prjBytes = sp16::exportPrj(*proj, {}, {}, &report);
            REQUIRE(prjBytes.ok());
            CHECK(countReportItems(report, "Patterns.trackLoops") == 0);
            CHECK(countReportItems(report, "Patterns.stepExtras") == 1);
            const auto* item = findReportItem(report, "Patterns.stepExtras");
            REQUIRE(item != nullptr);
            CHECK(item->severity == sp16::Severity::Lost);
            CHECK(item->stockValue == "1 patterns");
            CHECK(item->mappedValue == "100% ALWAYS");
        }
    }

    SECTION("redundant default override emits zero stepExtras warnings")
    {
        auto proj = makeStockCleanProject();
        auto& pat = proj->scenes[0].patterns[0];
        pat.stepExtras.overrides.push_back({0, 0, 100u, model::StepCondition::Always});

        sp16::MigrationReport report;
        const auto prjBytes = sp16::exportPrj(*proj, {}, {}, &report);
        REQUIRE(prjBytes.ok());
        CHECK(countReportItems(report, "Patterns.stepExtras") == 0);
    }
}

TEST_CASE("b6a.export: multi-pattern degradation writes triggers 1..64 in 1/16 and counts affected patterns",
          "[b6a][services][interop]")
{
    auto proj = makeStockCleanProject();
    // Two polymeter patterns across two scenes.
    auto& p0 = proj->scenes[0].patterns[0];
    p0.length = base::kStepsPerPattern;
    p0.trackLoops.length[0] = 12;
    p0.trackLoops.rate[1] = model::TrackRate::Div8;
    p0.stepExtras.trackProb[0] = 60u;
    p0.stepExtras.setOverride(15, 0, 25u, model::StepCondition::R1of3);
    p0.cells[0][0].trig = model::Trig::Full;
    p0.cells[0][15].trig = model::Trig::Full;
    p0.cells[0][base::kStepsPerPattern - 1].trig = model::Trig::Full;

    auto& p1 = proj->scenes[1].patterns[2];
    p1.length = 32;
    p1.trackLoops.reset = model::PhaseReset::Bar1;
    p1.stepExtras.trackCond[2] = model::StepCondition::NotFirst;

    auto& p2 = proj->scenes[2].patterns[1];
    p2.stepExtras.setOverride(3, 5, 100u, model::StepCondition::R4of4);

    sp16::MigrationReport report;
    const auto prjBytes = sp16::exportPrj(*proj, {}, {}, &report);
    REQUIRE(prjBytes.ok());

    const auto* polyItem = findReportItem(report, "Patterns.trackLoops");
    const auto* condItem = findReportItem(report, "Patterns.stepExtras");
    REQUIRE(polyItem != nullptr);
    REQUIRE(condItem != nullptr);
    CHECK(polyItem->stockValue == "2 patterns");
    CHECK(condItem->stockValue == "3 patterns");

    // Verify raw exported StepData holds steps 1, 16, and 64 uniformly.
    const auto tree = sp16::readContainer(prjBytes.value());
    REQUIRE(tree.ok());
    const auto* scene0 = findChild(tree.value(), "SceneData0");
    REQUIRE(scene0 != nullptr);
    const auto* pat0 = findChild(*scene0, "PatternData0");
    REQUIRE(pat0 != nullptr);
    REQUIRE(pat0->prop("Length") != nullptr);
    CHECK(pat0->prop("Length")->i == base::kStepsPerPattern);
    REQUIRE(pat0->prop("Steps") != nullptr);
    const auto recs = sp16::decodeSteps(pat0->prop("Steps")->bin);
    REQUIRE(recs.ok());
    CHECK(recs.value()[sp16::recordIndex(0, 0)].programmed());
    CHECK(recs.value()[sp16::recordIndex(15, 0)].programmed());
    CHECK(recs.value()[sp16::recordIndex(base::kStepsPerPattern - 1, 0)].programmed());
    CHECK_FALSE(recs.value()[sp16::recordIndex(1, 0)].programmed());

    // Re-import succeeds cleanly with degraded defaults and preserved triggers.
    const auto reimported = sp16::importTree(tree.value());
    REQUIRE(reimported.ok());
    const auto& backPat = reimported.value().project->scenes[0].patterns[0];
    CHECK(backPat.length == base::kStepsPerPattern);
    CHECK(backPat.cells[0][0].trig == model::Trig::Full);
    CHECK(backPat.cells[0][15].trig == model::Trig::Full);
    CHECK(backPat.cells[0][base::kStepsPerPattern - 1].trig == model::Trig::Full);
    CHECK(backPat.trackLoops == model::TrackLoops{});
    CHECK(backPat.stepExtras == model::PatternStepExtras{});
}
