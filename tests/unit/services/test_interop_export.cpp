// The stock exporter: an unedited import exports to the original tree exactly; edits survive export → import while
// everything else of the original (unknown properties and nodes, locks in slots freesp16 does not know, clamped
// values) stays; a project made in freesp16 exports a complete observed-schema tree that imports back the same.
// The property test of plan §11.4: import(export(import(x))) == import(x).
#include "services/interop/sp16/Exporter.h"

#include "InteropCompare.h"
#include "InteropFixtures.h"
#include "services/interop/sp16/StepMatrix.h"

#include <catch_amalgamated.hpp>

#include <cstdio>
#include <set>

using namespace services::interop::sp16;
using interop_test::firstDiff;
using interop_test::sameProject;
using model::LockSlot;

namespace
{
constexpr const char* kFixtures[] = {"basic", "full", "sparse", "observed", "legacy", "lfo", "midi"};

Node treeOf(const interop_test::Generated& g)
{
    auto t = readContainer(interop_test::bytesOf(g.prj));
    REQUIRE(t);
    return std::move(t.value());
}

std::unique_ptr<model::Project> importOf(const Node& tree)
{
    auto r = importTree(tree);
    REQUIRE(r);
    return std::move(r.value().project);
}

Exported exportOf(const model::Project& p, const Node* original)
{
    auto r = exportTree(p, original);
    INFO((r ? std::string() : r.error().message));
    REQUIRE(r);
    return std::move(r.value());
}

const Node* child(const Node& n, std::string_view type)
{
    for (const auto& c : n.children)
        if (c.type == type)
            return &c;
    return nullptr;
}
} // namespace

TEST_CASE("export: an unedited import gives back the original tree, for every fixture", "[services][interop]")
{
    for (const char* name : kFixtures)
    {
        INFO(name);
        INTEROP_FIXTURE(g, name);
        const auto tree = treeOf(g);
        const auto p = importOf(tree);
        const auto e = exportOf(*p, &tree);
        const auto diff = firstDiff(tree, e.tree);
        INFO(diff);
        CHECK(diff.empty());
        if (std::getenv("EXPORT_REPORT") != nullptr)
            std::printf("── %s\n%s", name, e.report.toText().c_str());
    }
}

TEST_CASE("export: import(export(import(x))) == import(x) (and the same bytes again)", "[services][interop]")
{
    for (const char* name : kFixtures)
    {
        INFO(name);
        INTEROP_FIXTURE(g, name);
        const auto tree = treeOf(g);
        const auto p = importOf(tree);
        const auto e = exportOf(*p, &tree);
        const auto again = importOf(e.tree);
        sameProject(*p, *again);
        const auto e2 = exportOf(*again, &e.tree);
        CHECK(writeContainer(e2.tree) == writeContainer(e.tree));
    }
}

TEST_CASE("export: edits survive; unknown properties, nodes and lock slots of the original stay", "[services][interop]")
{
    INTEROP_FIXTURE(g, "full");
    const auto tree = treeOf(g);
    auto p = importOf(tree);
    auto& sc = p->scenes[0];
    p->settings.tempo = 97.5;
    p->settings.swing = 60;
    sc.name = "EDIT";
    sc.tracks[0].volume = 77;
    sc.tracks[0].playback.loop = false;
    sc.tracks[0].insertFx[0].type = model::EffectType::MultiModeFilter;
    sc.tracks[0].insertFx[0].type1 = 2;
    sc.tracks[0].insertFx[0].params[0] = 0.75;
    sc.tracks[4].type = model::TrackType::As1; // a sample track becomes AS-1
    sc.tracks[4].midi.notes[0] = 36;
    sc.tracks[4].midi.length = 2.5;
    auto& pat = sc.patterns[0];
    pat.cells[0][9].trig = model::Trig::Half;
    pat.setLock({9, 0, LockSlot::Pitch, -5.0, model::LockChange::Revert});
    pat.setLock({9, 0, LockSlot::Start, 3'000'000.0, model::LockChange::Revert});            // a high part
    pat.setLock({9, 0, LockSlot::Fx1P2, 1048576.0 / kValueFull, model::LockChange::Revert}); // a 22-bit step
    pat.cells[4][0].trig = model::Trig::Full;
    pat.setLock({0, 4, LockSlot::MidiVelocity, 0.0, model::LockChange::Revert}); // OFF, not 1 or the track's
    pat.setLock({0, 4, LockSlot::MidiNote, 40.0, model::LockChange::Revert});
    pat.clearLock(4, 0, LockSlot::Volume); // the fixture's step 5 lock

    const auto e = exportOf(*p, &tree);
    const auto q = importOf(e.tree);
    sameProject(*p, *q);
    CHECK(q->scenes[0].tracks[4].type == model::TrackType::As1);
    REQUIRE(q->scenes[0].patterns[0].lock(0, 4, LockSlot::MidiVelocity) != nullptr);
    CHECK(q->scenes[0].patterns[0].lock(0, 4, LockSlot::MidiVelocity)->value == 0.0);

    // Kept from the original: the unknown property and node, the clamped monitor volume, the unknown track mode.
    const auto* scene0 = child(e.tree, "SceneData0");
    REQUIRE(scene0 != nullptr);
    const auto* t6 = child(*scene0, "TrackData5");
    REQUIRE(t6 != nullptr);
    REQUIRE(t6->prop("futureField") != nullptr);
    CHECK(t6->prop("futureField")->i == 123456789012);
    CHECK(child(e.tree, "MysteryData") != nullptr);
    REQUIRE(e.tree.prop("monitorVolume") != nullptr);
    CHECK(e.tree.prop("monitorVolume")->i == 300);
    const auto* t2 = child(*scene0, "TrackData1");
    REQUIRE(t2 != nullptr);
    CHECK(t2->prop("trackMode")->s == "Granular");
    // The edited track 1 kept its property spelling and order; the edited value is there.
    const auto* t1 = child(*scene0, "TrackData0");
    REQUIRE(t1 != nullptr);
    CHECK(t1->prop("volume")->i == 77);
    // Locks in slots freesp16 does not know survive an edited pattern: the fixture's step 7 slot 16 word (a
    // high part without a low one on a sample track).
    const auto* pd = child(*scene0, "PatternData0");
    REQUIRE(pd != nullptr);
    const auto recs = decodeSteps(pd->prop("Steps")->bin);
    REQUIRE(recs);
    const auto& r7 = recs.value()[recordIndex(6, 2)];
    CHECK_FALSE(r7.slots[16].empty);
    CHECK(r7.slots[16].value22 == 3);
    // The Start lock's high part.
    const auto& r10 = recs.value()[recordIndex(9, 0)];
    CHECK(r10.slots[1].value22 == 3'000'000 % kFrameBase);
    CHECK(r10.slots[16].value22 == 3'000'000 / kFrameBase);
    CHECK(r10.typeFlags == 11);
}

TEST_CASE("export: a project made in freesp16 gives a complete observed-schema tree", "[services][interop]")
{
    auto p = model::newProject();
    auto& sc = p->scenes[2];
    sc.name = "NEW";
    sc.bpm = 133.0;
    sc.tracks[1].type = model::TrackType::Midi;
    sc.tracks[1].midi.program = 0; // a real program, not OFF (I5)
    sc.tracks[1].midi.cc2[3] = {12, 99, true, {}};
    sc.tracks[2].type = model::TrackType::Thru;
    sc.tracks[3].lfo.destination = "fx1.p2";
    sc.tracks[3].insertFx[0].type = model::EffectType::Phaser;
    sc.tracks[5].ampEnv.hold = 1.0;
    sc.tracks[5].ampEnv.release = 64.0 / 128.0;
    sc.tracks[6].insertFx[1].type = model::EffectType::Ducker;
    sc.tracks[6].insertFx[1].type1 = 4;
    p->routing.fxMode = model::FxMode::Send;
    for (int r = 0; r < base::kRacks; ++r)
    {
        p->scenes[static_cast<std::size_t>(r)].bus.launchMode = model::LaunchMode::Exclusive;
        p->scenes[static_cast<std::size_t>(r)].bus.mute = (r != 0);
    }
    sc.tracks[7].output = model::OutputAssign::Out56;
    auto& pat = sc.patterns[3];
    pat.length = 32;
    pat.trackMutes[2] = true;
    pat.cells[1][0].trig = model::Trig::Full;
    pat.setLock({0, 1, LockSlot::MidiVelocity, 64.0, model::LockChange::Revert});
    pat.setLock({0, 1, LockSlot::Cc2P4, 101.0, model::LockChange::Revert});
    pat.setLock({0, 1, LockSlot::MidiLength, 1.5, model::LockChange::Revert});
    pat.cells[0][4].trig = model::Trig::Param;
    pat.setLock({4, 0, LockSlot::Attack, 30.0, model::LockChange::Revert});
    pat.setLock({4, 0, LockSlot::Release, 128.0, model::LockChange::Revert});
    p->settings.patternQuantize = model::QuantizeUnit::Bar;
    p->midi.output.channels[0] = 10;
    p->midi.output.rackTrackChannels[0][0] = 10;
    p->ribbon.user[0][2].top = 0.5;

    const auto e = exportOf(*p, nullptr);
    INFO(e.report.toText());
    CHECK(e.report.items().empty());
    const auto q = importOf(e.tree);
    sameProject(*p, *q);
    CHECK(q->scenes[2].tracks[1].midi.program == 0);

    // Every node and property a real file has (the generator's observed schema), on every track of every scene.
    INTEROP_FIXTURE(g, "observed");
    const auto real = treeOf(g);
    const auto* realScene = child(real, "SceneData15");
    const auto* ourScene = child(e.tree, "SceneData15");
    REQUIRE(realScene != nullptr);
    REQUIRE(ourScene != nullptr);
    std::function<void(const Node&, const Node&, const std::string&)> covers =
        [&](const Node& a, const Node& b, const std::string& w)
    {
        for (const auto& [k, v] : a.props)
        {
            INFO(w << "." << k);
            CHECK(b.prop(k) != nullptr);
        }
        for (const auto& c : a.children)
        {
            INFO(w << " › " << c.type);
            const auto* d = child(b, c.type);
            CHECK(d != nullptr);
            if (d != nullptr)
                covers(c, *d, w + " › " + c.type);
        }
    };
    covers(*realScene, *ourScene, "SceneData15");
    for (const char* node : {"ArrangementData0", "RibbonData", "MidiSettingData"})
    {
        INFO(node);
        REQUIRE(child(real, node) != nullptr);
        REQUIRE(child(e.tree, node) != nullptr);
        covers(*child(real, node), *child(e.tree, node), node);
    }
    for (const auto& [k, v] : real.props)
    {
        INFO("ProjectData." << k);
        CHECK(e.tree.prop(k) != nullptr);
    }
}

TEST_CASE("export: what the stock cannot hold is reported", "[services][interop]")
{
    auto p = model::newProject();
    auto& t = p->scenes[0].tracks[0];
    t.type = model::TrackType::Plugin;
    t.name = "LEAD";
    t.insertFx[0].type = model::EffectType::VintagePitch;
    t.insertFx[1].type = model::EffectType::Plugin;
    t.ampEnv.hold = 127.0 / 128.0;
    t.lfo.destination = "volume";
    p->scenes[0].tracks[1].playback.sample = "sha256:abc";
    p->samples.push_back({"sha256:abc", "$Lib/a.wav", "a.wav", {}});
    auto& pat = p->scenes[0].patterns[0];
    pat.cells[2][0] = {model::Trig::Full, 80, 3, 0};
    pat.setLock({0, 2, LockSlot::Loop, 1.0, model::LockChange::Revert}); // LOOP has no stock slot
    pat.setLock({0, 2, LockSlot::Volume, 10.0, model::LockChange::Glide});
    p->arrangement.sections.push_back({1, 0, 1, {}});
    p->midiLearn.push_back({});

    const auto e = exportOf(*p, nullptr);
    const auto text = e.report.toText();
    INFO(text);
    for (const char* rule : {"no stock counterpart", "the stock has no track names", "freesp16's own effect",
                             "a hosted CLAP effect", "the stock has 127 steps", "no stock destination id",
                             "sample not on the stock disk", "no stock slot for this parameter", "value-change field",
                             "per-step velocity", "freesp16's own step settings", "MIDI learn"})
    {
        INFO(rule);
        CHECK(text.find(rule) != std::string::npos);
    }

    // The counts are what the file holds, in the importer's terms; a re-import counts the same.
    const auto& n = e.report.counts;
    CHECK(e.report.headline().starts_with("Exported 16 scenes, 256 tracks"));
    CHECK(e.report.toJson().find("\"direction\": \"export\"") != std::string::npos);
    CHECK(n.steps == 1);
    CHECK(n.locks == 1);
    CHECK(n.droppedLocks == 1);
    CHECK(n.samples == 1);
    CHECK(n.samplesMissing == 1);
    const auto again = importTree(e.tree).value();
    const auto& m = again.report.counts;
    CHECK(m.scenes == n.scenes);
    CHECK(m.tracks == n.tracks);
    CHECK(m.sampleTracks == n.sampleTracks + 1); // the PLUGIN track is written as a sample track
    CHECK(m.patterns == n.patterns);
    CHECK(m.steps == n.steps);
    CHECK(m.locks == n.locks);
    CHECK(again.project->arrangement.sections.size() == 1);
    CHECK_FALSE(again.report.exported);
}

TEST_CASE("export: a version 1 original is written as version 3 (reported), its content the same",
          "[services][interop]")
{
    INTEROP_FIXTURE(g, "midi");
    auto tree = treeOf(g);
    interop_test::toVersion1(tree);
    const auto p = importOf(tree);
    const auto e = exportOf(*p, &tree);
    INFO(e.report.toText());
    CHECK(e.report.count(Severity::Approx) == 1);
    REQUIRE(e.tree.prop("versionNo") != nullptr);
    CHECK(e.tree.prop("versionNo")->i == 3);
    const auto q = importOf(e.tree);
    sameProject(*p, *q);
    CHECK(q->origin.sourceVersion == 3);
}

TEST_CASE("export: every envelope time and envelope lock comes back exactly (but HOLD / RELEASE 127)",
          "[services][interop]")
{
    auto p = model::newProject();
    // 128 values, one per track over 8 scenes; the locks on steps 1–64 of two patterns of scene 1.
    for (int k = 0; k <= 128; ++k)
    {
        auto& t = p->scenes[static_cast<std::size_t>(k / base::kTracks % base::kScenes)]
                      .tracks[static_cast<std::size_t>(k % base::kTracks)];
        t.ampEnv.attack = std::min(k, 127) / 127.0;
        t.ampEnv.hold = k == 127 ? 0.5 : k / 128.0;
        t.ampEnv.release = k == 127 ? 0.25 : k / 128.0;
        auto& pat = p->scenes[0].patterns[static_cast<std::size_t>(k / base::kStepsPerPattern)];
        const auto step = static_cast<std::uint8_t>(k % base::kStepsPerPattern);
        pat.cells[0][step].trig = model::Trig::Full;
        pat.setLock({step, 0, LockSlot::Attack, static_cast<double>(std::min(k, 127)), model::LockChange::Revert});
        if (k != 127)
        {
            pat.setLock({step, 0, LockSlot::Hold, static_cast<double>(k), model::LockChange::Revert});
            pat.setLock({step, 0, LockSlot::Release, static_cast<double>(k), model::LockChange::Revert});
        }
    }
    const auto e = exportOf(*p, nullptr);
    INFO(e.report.toText());
    CHECK(e.report.count(Severity::Approx) == 0);
    const auto q = importOf(e.tree);
    sameProject(*p, *q);

    auto r = model::newProject();
    r->scenes[0].tracks[0].ampEnv.hold = 127.0 / 128.0;
    r->scenes[0].tracks[0].ampEnv.release = 127.0 / 128.0;
    r->scenes[0].patterns[0].cells[0][0].trig = model::Trig::Full;
    r->scenes[0].patterns[0].setLock({0, 0, LockSlot::Hold, 127.0, model::LockChange::Revert});
    const auto e2 = exportOf(*r, nullptr);
    INFO(e2.report.toText());
    CHECK(e2.report.count(Severity::Approx) == 3);
    const auto q2 = importOf(e2.tree);
    CHECK(q2->scenes[0].tracks[0].ampEnv.hold == 126.0 / 128.0);
    CHECK(q2->scenes[0].patterns[0].lock(0, 0, LockSlot::Hold)->value == 126.0);
}

TEST_CASE("export: a deleted step whose record named another position is written empty", "[services][interop]")
{
    INTEROP_FIXTURE(g, "full");
    const auto tree = treeOf(g);
    auto p = importOf(tree);
    // full.json: scene 1 pattern 1, step 8 of track 4 holds a record naming track 9, step 40.
    auto& cell = p->scenes[0].patterns[0].cells[3][7];
    REQUIRE(cell.trig == model::Trig::Full);
    cell.trig = model::Trig::Off;
    const auto e = exportOf(*p, &tree);
    const auto* scene = child(e.tree, "SceneData0");
    REQUIRE(scene != nullptr);
    const auto* pattern = child(*scene, "PatternData0");
    REQUIRE(pattern != nullptr);
    const auto recs = decodeSteps(pattern->prop("Steps")->bin);
    REQUIRE(recs);
    const auto& rec = recs.value()[recordIndex(7, 3)];
    CHECK_FALSE(rec.programmed());
    CHECK_FALSE(rec.hasLocks());
    CHECK(rec.trigger == StepRecord::emptyRecord().trigger);
    CHECK(rec.value2 == StepRecord::emptyRecord().value2);
    CHECK(importOf(e.tree)->scenes[0].patterns[0].cells[3][7].trig == model::Trig::Off);
}

TEST_CASE("export: all 8 SP16:LIVE Studio DSP effects degrade to Off with clean loss entries", "[services][interop]")
{
    auto p = model::newProject();
    for (int r = 0; r < base::kRacks; ++r)
    {
        p->scenes[static_cast<std::size_t>(r)].bus.launchMode = model::LaunchMode::Exclusive;
        p->scenes[static_cast<std::size_t>(r)].bus.mute = (r != 0);
    }
    auto& sc = p->scenes[0];
    sc.tracks[0].insertFx[0].type = model::EffectType::Utility;
    sc.tracks[0].insertFx[1].type = model::EffectType::StudioEq;
    sc.tracks[1].insertFx[0].type = model::EffectType::StudioComp;
    sc.tracks[1].insertFx[1].type = model::EffectType::AutoFilter;
    sc.tracks[2].insertFx[0].type = model::EffectType::MultiDelay;
    sc.tracks[2].insertFx[1].type = model::EffectType::MultiReverb;
    p->sendFx.type = model::EffectType::Saturator;
    p->masterFx.type = model::EffectType::MasterLimiter;

    const auto e = exportOf(*p, nullptr);
    const auto* scene0 = child(e.tree, "SceneData0");
    REQUIRE(scene0 != nullptr);
    const auto* t0 = child(*scene0, "TrackData0");
    const auto* t1 = child(*scene0, "TrackData1");
    const auto* t2 = child(*scene0, "TrackData2");
    REQUIRE(t0 != nullptr);
    REQUIRE(t1 != nullptr);
    REQUIRE(t2 != nullptr);

    for (const Node* fxNode :
         {child(*t0, "InsertFx0"), child(*t0, "InsertFx1"), child(*t1, "InsertFx0"), child(*t1, "InsertFx1"),
          child(*t2, "InsertFx0"), child(*t2, "InsertFx1"), child(*scene0, "SendFx"), child(*scene0, "MasterFx")})
    {
        REQUIRE(fxNode != nullptr);
        REQUIRE(fxNode->prop("effectType") != nullptr);
        CHECK(fxNode->prop("effectType")->s == "Off");
    }

    std::set<std::string> seen;
    for (const auto& item : e.report.items())
    {
        if (item.rule == "SP16:LIVE Studio DSP (no stock counterpart)")
        {
            CHECK(item.severity == Severity::Lost);
            CHECK(item.mappedValue == "Off");
            seen.insert(item.stockValue);
        }
    }
    const std::set<std::string> expected{"UTILITY",   "STUDIO EQ",      "STUDIO COMP", "AUTO FILTER",
                                         "SATURATOR", "MASTER LIMITER", "MULTI DELAY", "MULTI REVERB"};
    CHECK(seen == expected);
    // 6 per-track insert slots + project-global SendFx & MasterFx replicated into kScenes stock SceneData nodes:
    CHECK(e.report.count(Severity::Lost) == 6 + 2 * base::kScenes);

    const auto again = importOf(e.tree);
    CHECK(again->scenes[0].tracks[0].insertFx[0].type == model::EffectType::Off);
    CHECK(again->scenes[0].tracks[0].insertFx[1].type == model::EffectType::Off);
    CHECK(again->scenes[0].tracks[1].insertFx[0].type == model::EffectType::Off);
    CHECK(again->scenes[0].tracks[1].insertFx[1].type == model::EffectType::Off);
    CHECK(again->scenes[0].tracks[2].insertFx[0].type == model::EffectType::Off);
    CHECK(again->scenes[0].tracks[2].insertFx[1].type == model::EffectType::Off);
    CHECK(again->sendFx.type == model::EffectType::Off);
    CHECK(again->masterFx.type == model::EffectType::Off);
}
