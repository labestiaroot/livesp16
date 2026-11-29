// The pass-1 walker: rows by name or alias, var types checked, unknown properties and wrong types reported, coverage
// counted; the migration report's headline, text and JSON.
#include "services/interop/sp16/PropDesc.h"

#include <catch_amalgamated.hpp>

using namespace services::interop::sp16;

namespace
{
struct Toy
{
    Prop<std::int64_t> start;
    Prop<bool> loop;
    Prop<double> attack;
    Prop<std::string> url;
    Prop<Var> steps;
};

constexpr PropDesc<Toy> kToy[] = {
    row("startSample", "start", Evidence::Documented, &Toy::start),
    row("bLoop", "loop", Evidence::Observed, &Toy::loop),
    row("attackNorm", "attack", Evidence::Observed, &Toy::attack),
    row("audioSourceUrl", "", Evidence::Documented, &Toy::url),
    blob("Steps", "", Evidence::Firmware, &Toy::steps),
};
static_assert(uniqueNames(kToy));
} // namespace

TEST_CASE("interop walker: rows by either spelling, types checked, the rest reported", "[services][interop]")
{
    Node n;
    n.type = "PlaybackData";
    n.props = {{"start", Var::ofInt(1000)},          {"bLoop", Var::ofInt(1)},
               {"attackNorm", Var::ofInt(64)},       {"audioSourceUrl", Var::ofInt(3)},
               {"Steps", Var::ofBinary({std::byte {1}})}, {"mystery", Var::ofDouble(0.25)}};
    Toy t;
    MigrationReport report;
    int hits[std::size(kToy)] = {};
    Coverage cov {hits};
    readProps(n, t, kToy, report, "Scene 1 › Track 1 › PlaybackData", &cov);
    CHECK(t.start == 1000);
    CHECK(t.loop == true);       // an int flag
    CHECK(t.attack == 64.0);     // an int where a number is expected
    CHECK_FALSE(t.url.has_value()); // wrong type: absent, reported
    REQUIRE(t.steps.has_value());
    CHECK(t.steps->bin.size() == 1);
    REQUIRE(report.items().size() == 2);
    CHECK(report.items()[0].path == "Scene 1 › Track 1 › PlaybackData.audioSourceUrl");
    CHECK(report.items()[0].severity == Severity::Lost);
    CHECK(report.items()[0].stockValue == "int 3");
    CHECK(report.items()[1].path.ends_with(".mystery"));
    CHECK(report.items()[1].severity == Severity::Info);
    CHECK(hits[0] == 1);
    CHECK(hits[3] == 0);
    CHECK(asInt(Var::ofDouble(3.0)) == 3);
    CHECK_FALSE(asInt(Var::ofDouble(3.5)).has_value());
    CHECK_FALSE(asBool(Var::ofInt(2)).has_value());
}

TEST_CASE("interop report: headline, text and JSON", "[services][interop]")
{
    MigrationReport r;
    r.counts.scenes = 16;
    r.counts.tracks = 256;
    r.counts.midiTracks = 3;
    r.counts.as1Tracks = 1;
    r.counts.notes = 1204;
    r.counts.locks = 12;
    CHECK(r.headline() == "Imported 16 scenes, 256 tracks (3 MIDI, 1 AS-1), 1,204 notes, 12 locks.");
    r.add(Severity::Approx, trackPath(2, 4) + " › MidiCc2Data.param4Value", "int 300", "127", "clamped to 0–127",
          Evidence::Firmware);
    r.add(Severity::Lost, "Scene 1", "string \"a\\\"b\"", "", "unknown", Evidence::Assumed);
    r.counts.droppedLocks = 2;
    CHECK(r.headline().ends_with("; 1 value approximated, 1 value lost, 2 locks dropped."));
    CHECK(r.toText().find("approx  Scene 3 › Track 5 › MidiCc2Data.param4Value: int 300 → 127 (clamped to "
                          "0–127; firmware)") != std::string::npos);
    const auto json = r.toJson();
    CHECK(json.find("\"midiTracks\": 3") != std::string::npos);
    CHECK(json.find("\"stock\": \"string \\\"a\\\\\\\"b\\\"\"") != std::string::npos);
    CHECK(MigrationReport {}.toJson().find("\"items\": []") != std::string::npos);
}

TEST_CASE("interop report: items differing only in unit numbers group; JSON keeps every item", "[services][interop]")
{
    MigrationReport r;
    for (int s = 0; s < 2; ++s)
        for (int t = 0; t < 3; ++t)
            r.add(Severity::Info, trackPath(s, t) + " › MidiCc2Data.ccNo1", "int 71", "", "not used", Evidence::Documented);
    r.add(Severity::Info, trackPath(0, 0) + " › MidiCc2Data.ccNo1", "int 72", "", "not used", Evidence::Documented);
    r.add(Severity::Lost, "Scene 12 › Pattern 3 › Steps", "binary 9 bytes", "", "short", Evidence::Firmware);
    r.add(Severity::Info, "Scenes 2", "x", "", "y", Evidence::Assumed); // not a unit prefix: kept as is

    const auto g = r.groups();
    REQUIRE(g.size() == 4);
    CHECK(g[0].count == 6);
    CHECK(g[0].pathPattern == "Scene * › Track * › MidiCc2Data.ccNo1");
    CHECK(g[0].first.path == "Scene 1 › Track 1 › MidiCc2Data.ccNo1");
    CHECK(g[1].count == 1); // another value: its own group, with its real path
    CHECK(g[1].pathPattern == "Scene 1 › Track 1 › MidiCc2Data.ccNo1");
    CHECK(g[2].pathPattern == "Scene 12 › Pattern 3 › Steps");
    CHECK(g[3].pathPattern == "Scenes 2");

    const auto text = r.toText();
    CHECK(text.find("info  Scene * › Track * › MidiCc2Data.ccNo1: int 71 (not used; documented) ×6\n") !=
          std::string::npos);
    CHECK(text.find("int 72 (not used; documented)\n") != std::string::npos);
    const auto json = r.toJson();
    CHECK(json.find("Scene 2 › Track 3 › MidiCc2Data.ccNo1") != std::string::npos);
    CHECK(json.find("\"steps\": 0") != std::string::npos);
}
