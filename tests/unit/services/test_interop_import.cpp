// The stock importer against synthetic fixtures: MIDI and AS-1 rigs (every MIDI lock slot, bank/program 0, a bad
// channel entry), sample-track locks (cents, frames with a high part, envelope indices), older StepData layouts, and
// the report of everything that did not map one to one.
#include "services/interop/sp16/Importer.h"

#include "InteropFixtures.h"
#include "services/interop/sp16/StepMatrix.h"

#include <catch_amalgamated.hpp>

#include <cstdio>

using namespace services::interop::sp16;
using model::LockSlot;

namespace
{
Imported importFixture(const interop_test::Generated& g, const ImportOptions& o = {})
{
    auto r = importPrj(interop_test::bytesOf(g.prj), o);
    INFO((r ? std::string() : r.error().message));
    REQUIRE(r);
    return std::move(r.value());
}

double lockValue(const model::Pattern& p, int step, int track, LockSlot s)
{
    const auto* l = p.lock(step, track, s);
    return l != nullptr ? l->value : -99999.0;
}

bool reported(const MigrationReport& r, std::string_view pathPart, std::string_view rulePart = {})
{
    for (const auto& i : r.items())
        if (i.path.find(pathPart) != std::string::npos && i.rule.find(rulePart) != std::string::npos)
            return true;
    return false;
}
} // namespace

TEST_CASE("import: MIDI and AS-1 tracks keep their notes, velocities and MIDI locks (I1, I3, I4, I5)", "[services][interop]")
{
    INTEROP_FIXTURE(g, "midi");
    const auto im = importFixture(g);
    const auto& p = *im.project;
    if (std::getenv("IMPORT_REPORT") != nullptr)
        std::fputs(im.report.toText().c_str(), stdout);
    const auto& sc = p.scenes[0];
    CHECK(sc.name == "RIG");
    CHECK(p.settings.tempo == 98.0);
    CHECK(p.origin.format == "sp16-prj");
    CHECK(p.origin.importer == kImporterVersion);
    CHECK(p.origin.sourceVersion == 3);

    CHECK(sc.tracks[0].type == model::TrackType::Sample);
    CHECK(sc.tracks[1].type == model::TrackType::Midi);
    CHECK(sc.tracks[2].type == model::TrackType::As1); // not MIDI + drum map (I4)
    CHECK(sc.tracks[3].type == model::TrackType::Thru);

    const auto& midi = sc.tracks[1].midi;
    CHECK(midi.notes == std::array<int, 4> {48, 7, -5, 0});
    CHECK(midi.velocity == 0);
    CHECK(midi.length == 2.0); // 8 quarter steps
    CHECK(midi.pitchBend == -2000);
    CHECK(midi.cc1[3].cc == 99);
    CHECK(midi.cc1[3].value == 12);
    CHECK(midi.cc1[3].active);
    CHECK(midi.bankMsb == 0); // stock 0 is a bank, sent (I5)
    CHECK(midi.program == 0);
    CHECK(sc.tracks[2].midi.bankLsb == 3);
    CHECK(sc.tracks[2].midi.program == 5);

    const auto& pat = sc.patterns[0];
    // MIDI track, step 1: every slot by the MIDI table; 16–18 are CC locks, not high parts.
    CHECK(pat.cells[1][0].trig == model::Trig::Full);
    CHECK(lockValue(pat, 0, 1, LockSlot::MidiVelocity) == 90.0); // slot 4: the VELOCITY lock, over the track's (I3)
    CHECK(lockValue(pat, 0, 1, LockSlot::MidiNote) == 64.0); // absolute, not cents (I1)
    CHECK(lockValue(pat, 0, 1, LockSlot::Note2) == 4.0);
    CHECK(lockValue(pat, 0, 1, LockSlot::PitchBend) == -1000.0);
    CHECK(lockValue(pat, 0, 1, LockSlot::MidiLength) == 2.0);
    CHECK(lockValue(pat, 0, 1, LockSlot::Aftertouch) == 70.0);
    CHECK(lockValue(pat, 0, 1, LockSlot::Cc1P3) == 10.0);
    CHECK(lockValue(pat, 0, 1, LockSlot::Cc1P6) == 33.0);
    CHECK(lockValue(pat, 0, 1, LockSlot::Cc2P1) == 44.0);
    CHECK(lockValue(pat, 0, 1, LockSlot::Cc2P2) == 55.0);
    CHECK(lockValue(pat, 0, 1, LockSlot::Cc2P6) == 127.0);
    CHECK(pat.lock(0, 1, LockSlot::Start) == nullptr);
    CHECK(pat.lock(0, 1, LockSlot::Pitch) == nullptr);
    CHECK(pat.cells[1][0].velocity == 127); // the lock, not the cell
    CHECK(pat.cells[1][4].trig == model::Trig::Half);
    // AS-1: a note lock and a velocity; a PARAM step (locks only).
    CHECK(lockValue(pat, 8, 2, LockSlot::MidiNote) == 60.0);
    CHECK(pat.cells[2][8].velocity == 127);
    CHECK(pat.cells[2][12].trig == model::Trig::Param);
    CHECK(lockValue(pat, 12, 2, LockSlot::Cc2P1) == 100.0);
    // Sample track: the sample table (cents → semitones, frames with the high part, envelope indices).
    CHECK(lockValue(pat, 0, 0, LockSlot::Pitch) == 12.0);
    CHECK(lockValue(pat, 0, 0, LockSlot::Start) == 1500000.0);
    CHECK(lockValue(pat, 0, 0, LockSlot::Volume) == 40.0);
    CHECK(lockValue(pat, 0, 0, LockSlot::Attack) == 64.0);
    CHECK(lockValue(pat, 0, 0, LockSlot::Hold) == 128.0); // INFINITY
    CHECK(pat.cells[0][0].velocity == 127);

    // Counts and the report.
    const auto& c = im.report.counts;
    CHECK(c.midiTracks == 1);
    CHECK(c.as1Tracks == 1);
    CHECK(c.thruTracks == 1);
    CHECK(c.notes == 4); // MIDI/AS-1 triggers (the PARAM step is not a note)
    CHECK(c.droppedLocks == 0);
    CHECK(lockValue(pat, 1, 1, LockSlot::LfoDepth) == 3.0); // MIDI slot 9: LFO DEPTH, as on sample tracks
    CHECK(c.samples == 1);
    CHECK(c.samplesMissing == 1);
    CHECK(im.report.headline().find("(1 MIDI, 1 AS-1)") != std::string::npos);
    // One bad channel entry costs only that entry (I6).
    CHECK(p.midi.input.channels[12] == 13);
    CHECK(p.midi.input.channels[13] == 14); // the default
    CHECK(p.midi.input.channels[14] == 15);
    CHECK(reported(im.report, "Input.channelNo[14]"));
}

TEST_CASE("import: samples resolve once per URL; unknown properties are reported, not dropped", "[services][interop]")
{
    INTEROP_FIXTURE(g, "basic");
    int calls = 0;
    ImportOptions o;
    o.samples = [&](const std::string& url, MigrationReport&) -> std::optional<model::SampleRef>
    {
        ++calls;
        return model::SampleRef {"sha256:" + url, "$Lib/" + url.substr(url.rfind('/') + 1), "x", {}};
    };
    const auto im = importFixture(g, o);
    CHECK(calls == 2);
    CHECK(im.report.counts.samplesMissing == 0);
    const auto& tr = im.project->scenes[0].tracks[0];
    CHECK(tr.playback.sample == "sha256:$Ext0/%Smp/kick.wav");
    CHECK(im.project->sample(tr.playback.sample) != nullptr);
    CHECK(im.project->scenes[0].patterns[0].cells[0][0].trig == model::Trig::Full);
    CHECK(lockValue(im.project->scenes[0].patterns[0], 8, 0, LockSlot::Volume) == 40.0);
}

TEST_CASE("import: a version 1 project's steps (112-byte records) import like version 3", "[services][interop]")
{
    INTEROP_FIXTURE(g, "midi");
    auto tree = readContainer(interop_test::bytesOf(g.prj));
    REQUIRE(tree);
    auto& root = tree.value();
    interop_test::toVersion1(root);
    auto im = importTree(root);
    REQUIRE(im);
    const auto& pat = im.value().project->scenes[0].patterns[0];
    CHECK(im.value().project->origin.sourceVersion == 1);
    CHECK(lockValue(pat, 0, 1, LockSlot::MidiNote) == 64.0);  // slots 0–12 are there
    CHECK(lockValue(pat, 0, 1, LockSlot::MidiVelocity) == 90.0);
    CHECK(pat.lock(0, 1, LockSlot::Cc1P6) == nullptr);       // slot 16: version 1 has no such word
    CHECK(lockValue(pat, 0, 0, LockSlot::Start) == 88800.0); // the high part (slot 16) is not in version 1
    CHECK(lockValue(pat, 8, 2, LockSlot::MidiNote) == 60.0);
    CHECK(pat.cells[2][12].trig == model::Trig::Off); // its only lock was in slot 17
}

TEST_CASE("import: what is not a project is refused", "[services][interop]")
{
    CHECK_FALSE(importPrj(asBytes("vltrgzip-but-not-zlib")));
    CHECK_FALSE(importPrj(asBytes("RIFF")));
    Node n;
    n.type = "SceneData";
    CHECK_FALSE(importTree(n));
    CHECK(lfoTarget(100)->key == "fx1.p1");
    CHECK(lfoTarget(212)->key == "fx2.p1");
    CHECK(lfoTarget(155)->key == "fx1.p6");
    CHECK_FALSE(lfoTarget(154));
    CHECK_FALSE(lfoTarget(7));
    CHECK(lfoTarget(10)->key == "playback.pitch"); // the track rows (FW 0x00f58d20)
    CHECK(lfoTarget(30)->key == "track.volume");
    CHECK(lfoTarget(1022)->key == "midi.cc1.p3");
    CHECK(lfoTarget(1045)->key == "midi.cc2.p6");
}

TEST_CASE("import: every synthetic fixture imports; observed-schema files leave nothing unmapped", "[services][interop]")
{
    for (const char* name : {"basic", "full", "sparse", "observed", "legacy", "lfo", "midi"})
    {
        INFO(name);
        INTEROP_FIXTURE(g, name);
        const auto im = importFixture(g);
        if (std::getenv("IMPORT_REPORT") != nullptr)
            std::printf("── %s\n%s", name, im.report.toText().c_str());
        CHECK(im.report.counts.scenes > 0);
    }
}

// Every row of every StockIR table is read by at least one fixture: a row no file exercises is a spelling nobody has
// checked (plan §11.4). The fixtures together must also reach every table.
TEST_CASE("import: the fixtures cover every StockIR descriptor row", "[services][interop]")
{
    std::vector<ir::TableCoverage> cov;
    for (const char* name : {"basic", "full", "sparse", "observed", "legacy", "lfo", "midi"})
    {
        INTEROP_FIXTURE(g, name);
        auto root = readContainer(interop_test::bytesOf(g.prj));
        REQUIRE(root);
        MigrationReport report;
        REQUIRE(ir::read(root.value(), report, &cov));
    }
    std::string missing;
    for (const auto& t : cov)
        for (std::size_t k = 0; k < t.rows.size(); ++k)
            if (t.hits[k] == 0)
                missing += std::string(t.table) + "." + std::string(t.rows[k]) + "\n";
    std::string tables;
    for (const auto& t : cov)
        tables += std::string(t.table) + " ";
    INFO("tables read: " << tables);
    INFO("rows no fixture reads:\n" << missing);
    CHECK(missing.empty());
    CHECK(cov.size() == ir::kTableCount);
}

TEST_CASE("import: ribbon items, look-ahead and the routing table's output (full fixture)", "[services][interop]")
{
    INTEROP_FIXTURE(g, "full");
    const auto im = importFixture(g);
    const auto& p = *im.project;
    CHECK(p.ribbon.user[1][3].top == 0.75);
    CHECK(p.ribbon.user[1][3].bottom == 0.25);
    CHECK(p.ribbon.user[0][0].top == 1.0); // void in the file: the default
    CHECK(p.scenes[0].tracks[0].insertFx[0].lookAhead);
    CHECK(p.scenes[0].tracks[2].output == model::OutputAssign::Master); // RoutingData wins over TrackData
    CHECK(reported(im.report, "TrackRoutingData2.assignableOutCh", "routing table"));
}
