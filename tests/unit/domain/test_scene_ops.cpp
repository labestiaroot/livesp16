// domain::scenes: the SCENE MANAGER's copy / paste / swap / delete of scenes, patterns, step ranges and tracks, the
// scene name and the selection — each edit one undo step restored bit-exactly, refusals as null.
#include "domain/SceneOps.h"

#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

using namespace domain::scenes;

namespace
{
bool run(edit::CommandBus& bus, std::unique_ptr<edit::Command> c)
{
    if (! c)
        return false;
    bus.execute(std::move(c));
    return true;
}

// A project with some content: scene 1 named, pattern 1 of scene 1 with triggers and a lock on track 3.
std::unique_ptr<model::Project> sample()
{
    auto p = model::newProject();
    auto& s = p->scenes[0];
    s.name = "INTRO";
    s.tracks[2].volume = 77;
    auto& pat = s.patterns[0];
    pat.length = 16;
    for (int st = 0; st < 16; st += 4)
        pat.cells[2][static_cast<std::size_t>(st)].trig = model::Trig::Full;
    pat.setLock(model::StepLock {4, 2, model::LockSlot::Volume, 30.0, model::LockChange::Revert});
    pat.trackMutes[2] = true;
    return p;
}

const model::Pattern& pattern(const edit::CommandBus& b, int s, int p)
{
    return b.project().scenes[static_cast<std::size_t>(s)].patterns[static_cast<std::size_t>(p)];
}
} // namespace

TEST_CASE("scenes: scene copy / paste / swap / delete and undo")
{
    edit::CommandBus bus(sample());
    const auto original = std::make_unique<model::Project>(bus.project());
    CHECK(hasContent(bus.project(), 0));
    CHECK_FALSE(hasContent(bus.project(), 1));

    Clipboard clip;
    CHECK_FALSE(clip.pasteScene(bus.project(), 1)); // empty clipboard
    REQUIRE(clip.copyScene(bus.project(), 0));
    CHECK_FALSE(clip.pastePattern(bus.project(), 1, 0)); // another kind
    CHECK_FALSE(clip.pasteScene(bus.project(), 0));      // no change
    REQUIRE(run(bus, clip.pasteScene(bus.project(), 5)));
    {
        auto expected5 = original->scenes[0];
        std::swap(expected5.rackBuses[0], expected5.rackBuses[5]);
        CHECK(bus.project().scenes[5] == expected5);
        for (const auto& tr : bus.project().scenes[5].tracks)
            CHECK(tr.rackBus == -1);
    }
    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);

    REQUIRE(run(bus, swapScenes(bus.project(), 0, 3)));
    CHECK(bus.project().scenes[3].name == "INTRO");
    {
        auto expected0 = original->scenes[3];
        std::swap(expected0.rackBuses[0], expected0.rackBuses[3]);
        CHECK(bus.project().scenes[0] == expected0);
        for (const auto& tr : bus.project().scenes[0].tracks)
            CHECK(tr.rackBus == -1);
    }
    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);
    CHECK_FALSE(swapScenes(bus.project(), 1, 1));
}

TEST_CASE("scenes: pattern copy / paste / swap / delete")
{
    edit::CommandBus bus(sample());
    const auto original = std::make_unique<model::Project>(bus.project());
    Clipboard clip;
    REQUIRE(clip.copyPattern(bus.project(), 0, 0));
    REQUIRE(run(bus, clip.pastePattern(bus.project(), 2, 7)));
    CHECK(pattern(bus, 2, 7) == original->scenes[0].patterns[0]);
    REQUIRE(run(bus, swapPatterns(bus.project(), 0, 0, 0, 1)));
    CHECK(pattern(bus, 0, 1) == original->scenes[0].patterns[0]);
    CHECK(pattern(bus, 0, 0) == model::Pattern {});
    CHECK_FALSE(resetPattern(bus.project(), 0, 0)); // already the default
    REQUIRE(run(bus, resetPattern(bus.project(), 0, 1)));
    CHECK_FALSE(hasContent(pattern(bus, 0, 1)));
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);

    REQUIRE(run(bus, resetScene(bus.project(), 0)));
    CHECK(bus.project().scenes[0] == defaultScene(0));
    CHECK_FALSE(resetScene(bus.project(), 0));
    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);
}

TEST_CASE("scenes: a pattern's motion lanes move with it")
{
    auto proj = sample();
    auto& t3 = proj->scenes[0].tracks[2];
    t3.motion.push_back(model::MotionLane {"filter.cutoff", 0, {{0.0, 0.25}, {8.0, 0.75}}, {}});
    t3.motion.push_back(model::MotionLane {"pan", 3, {{2.0, -10.0}}, {}});
    edit::CommandBus bus(std::move(proj));
    const auto original = std::make_unique<model::Project>(bus.project());
    const auto lanes = [&](int s, int t) -> const std::vector<model::MotionLane>& {
        return bus.project().scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)].motion;
    };
    const auto count = [&](int s, int t, int pat) {
        return std::count_if(lanes(s, t).begin(), lanes(s, t).end(), [&](const auto& l) { return l.pattern == pat; });
    };

    // Swap in one scene: pattern 1's lane goes to 2, pattern 4's lane stays.
    REQUIRE(run(bus, swapPatterns(bus.project(), 0, 0, 0, 1)));
    CHECK(count(0, 2, 0) == 0);
    CHECK(count(0, 2, 1) == 1);
    CHECK(count(0, 2, 3) == 1);
    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);

    // Swap across scenes: the lane goes to the other scene's track.
    REQUIRE(run(bus, swapPatterns(bus.project(), 0, 0, 1, 5)));
    CHECK(count(0, 2, 0) == 0);
    REQUIRE(count(1, 2, 5) == 1);
    CHECK(lanes(1, 2).back().points.size() == 2);
    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);

    // Paste brings the lanes, delete drops them.
    Clipboard clip;
    REQUIRE(clip.copyPattern(bus.project(), 0, 0));
    REQUIRE(run(bus, clip.pastePattern(bus.project(), 0, 7)));
    CHECK(count(0, 2, 0) == 1);
    CHECK(count(0, 2, 7) == 1);
    CHECK_FALSE(clip.pastePattern(bus.project(), 0, 7)); // nothing left to change
    REQUIRE(run(bus, resetPattern(bus.project(), 0, 0)));
    CHECK(count(0, 2, 0) == 0);
    CHECK(count(0, 2, 7) == 1);
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);

    // A pattern with lanes but no steps still swaps (the lanes are its content).
    REQUIRE(run(bus, swapPatterns(bus.project(), 0, 3, 0, 4)));
    CHECK(count(0, 2, 4) == 1);
    CHECK_FALSE(swapPatterns(bus.project(), 0, 5, 0, 6)); // both empty
}

TEST_CASE("scenes: step ranges wrap at the pattern length (EDT-005)")
{
    edit::CommandBus bus(sample());
    const auto original = std::make_unique<model::Project>(bus.project());
    Clipboard clip;
    REQUIRE(clip.copySteps(bus.project(), 0, 0, 2, 4, 4)); // steps 5–8 of track 3: a trigger and a lock on step 5
    CHECK_FALSE(clip.copySteps(bus.project(), 0, 0, 2, 62, 4)); // past the matrix
    REQUIRE(run(bus, clip.pasteSteps(bus.project(), 0, 0, 5, 14))); // onto track 6 from step 15: wraps to 15, 16, 1, 2
    const auto& p = pattern(bus, 0, 0);
    CHECK(p.cells[5][14].trig == model::Trig::Full);
    CHECK(p.cells[5][15].empty());
    CHECK(p.cells[5][0].empty());
    REQUIRE(p.lock(14, 5, model::LockSlot::Volume) != nullptr);
    CHECK(p.lock(14, 5, model::LockSlot::Volume)->value == 30.0);
    CHECK(p.lock(4, 2, model::LockSlot::Volume) != nullptr); // the source keeps its lock

    REQUIRE(run(bus, clearSteps(bus.project(), 0, 0, -1, 0, 16)));
    CHECK_FALSE(hasContent(pattern(bus, 0, 0)));
    CHECK(pattern(bus, 0, 0).locks.empty());
    CHECK_FALSE(clearSteps(bus.project(), 0, 0, -1, 0, 16)); // nothing left
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);

    // A 32-step span into a 16-step pattern keeps its matrix positions (EDT-006).
    REQUIRE(clip.copySteps(bus.project(), 0, 0, -1, 0, 32));
    REQUIRE(run(bus, clip.pasteSteps(bus.project(), 1, 0, -1, 8)));
    CHECK(pattern(bus, 1, 0).cells[2][8].trig == model::Trig::Full);
    CHECK(pattern(bus, 1, 0).cells[2][20].trig == model::Trig::Full); // step 13 → 21, beyond the length, kept
}

TEST_CASE("scenes: tracks with and without their sequence, the pool check")
{
    edit::CommandBus bus(sample());
    const auto original = std::make_unique<model::Project>(bus.project());
    Clipboard clip;
    REQUIRE(clip.copyTrack(bus.project(), 0, 2, true));
    REQUIRE(run(bus, clip.pasteTrack(bus.project(), 1, 9, true)));
    const auto& s1 = bus.project().scenes[1];
    CHECK(s1.tracks[9].volume == 77);
    CHECK(s1.patterns[0].cells[9][0].trig == model::Trig::Full);
    CHECK(s1.patterns[0].trackMutes[9]);
    REQUIRE(s1.patterns[0].lock(4, 9, model::LockSlot::Volume) != nullptr);
    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);

    REQUIRE(run(bus, clip.pasteTrack(bus.project(), 1, 9, false))); // the settings only
    CHECK(bus.project().scenes[1].tracks[9].volume == 77);
    CHECK_FALSE(hasContent(bus.project().scenes[1].patterns[0]));
    REQUIRE(bus.undo());

    REQUIRE(run(bus, resetTrack(bus.project(), 0, 2, true)));
    CHECK(bus.project().scenes[0].tracks[2] == defaultTrack(2));
    CHECK(bus.project().scenes[0].tracks[2].rackBus == -1);
    CHECK_FALSE(hasContent(pattern(bus, 0, 0)));
    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);

    // A track that plays a sample the pool does not know (a clip from another project) is refused.
    auto other = sample();
    other->scenes[0].tracks[2].playback.sample = "sha:unknown";
    Clipboard foreign;
    REQUIRE(foreign.copyTrack(*other, 0, 2, false));
    CHECK_FALSE(foreign.pasteTrack(bus.project(), 0, 4, false));
}

TEST_CASE("scenes: name and selection")
{
    edit::CommandBus bus(sample());
    REQUIRE(run(bus, renameScene(bus.project(), 1, "VERSE")));
    CHECK(bus.project().scenes[1].name == "VERSE");
    CHECK_FALSE(renameScene(bus.project(), 1, "VERSE"));
    REQUIRE(run(bus, renameScene(bus.project(), 1, std::string(40, 'x'))));
    CHECK(bus.project().scenes[1].name.size() == kMaxSceneName);
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[1].name.empty());

    const auto depth = bus.history().undoDepth();
    REQUIRE(run(bus, setCurrent(bus.project(), 4, 2)));
    CHECK(bus.project().settings.currentScene == 4);
    CHECK(bus.project().settings.currentPattern == 2);
    CHECK(bus.history().undoDepth() == depth); // a selection is not an undo step
    CHECK_FALSE(setCurrent(bus.project(), 4, 2));

    // A pattern of a scene with a SCENE BPM sets the tempo; a scene without one keeps it.
    const double tempo = bus.project().settings.tempo;
    REQUIRE(run(bus, setCurrent(bus.project(), 3, 0)));
    CHECK(bus.project().settings.tempo == tempo);
    auto withBpm = sample();
    withBpm->scenes[5].bpm = 93.5;
    edit::CommandBus bpmBus(std::move(withBpm));
    REQUIRE(run(bpmBus, setCurrent(bpmBus.project(), 5, 1)));
    CHECK(bpmBus.project().settings.tempo == 93.5);
}

namespace
{
model::SampleRef makePoolSample(std::string id)
{
    model::SampleRef e;
    e.id = std::move(id);
    e.name = "kick.wav";
    return e;
}

std::unique_ptr<model::Project> richProjectForCopyTests()
{
    auto p = sample();
    p->samples.push_back(makePoolSample("sha256:kick"));

    auto& s0 = p->scenes[0];
    s0.colour = 5;
    s0.bpm = 134.25;
    s0.scenePattern = 6;
    s0.trackPatterns[2] = 9;
    s0.sendFx.type = model::EffectType::SendDelay;
    s0.masterFx.type = model::EffectType::Compressor;
    s0.routing.assignMode = model::AssignMode::EightChannel;
    s0.rackBuses[4].name = "DRUMS";
    s0.rackBuses[4].volume = 92;

    auto& src = s0.tracks[2];
    src.type = model::TrackType::Sample;
    src.triggerMode = model::TriggerMode::Gate;
    src.chokeGroup = 3;
    src.volume = 88;
    src.pan = -25;
    src.mute = true;
    src.solo = true;
    src.muteMode = model::MuteMode::Steps;
    src.colour = 7;
    src.category = "KICKS";
    src.name = "KICK_PRO";
    src.motionRec = true;
    src.output = model::OutputAssign::Out34;
    src.rackBus = 4;

    src.playback.start = 120;
    src.playback.loopStart = 240;
    src.playback.length = 4096;
    src.playback.loop = true;
    src.playback.reverse = true;
    src.playback.pitchCents = -350;
    src.playback.stretch = model::StretchMode::MasterTempo;
    src.playback.sample = "sha256:kick";
    src.playback.bypass = true;

    src.ampEnv.attack = 0.15;
    src.ampEnv.hold = 0.6;
    src.ampEnv.release = 0.35;
    src.ampEnv.volume = 111;
    src.ampEnv.sync = true;
    src.ampEnv.velocitySensitive = false;
    src.ampEnv.retrigger = true;
    src.ampEnv.attackCurve = model::EnvelopeCurve::Curve;
    src.ampEnv.releaseCurve = model::EnvelopeCurve::Curve;
    src.ampEnv.bypass = true;

    src.slices.grids = {0, 512, 1024};
    src.slices.gridCount = 8;
    src.slices.windowOffset = 2;
    src.slices.colours = {1, 2, -1};

    src.padScale = {3, -2, 4, {}};
    src.midiScale = {5, 1, 48, {}};
    src.seq = {4, 3, -6, 0, 5, {}};

    src.lfo.speed = 42.5;
    src.lfo.depth = 99;
    src.lfo.phaseOffset = 180;
    src.lfo.destination = "playback.pitch";
    src.lfo.shape = model::LfoShape::SawDown;
    src.lfo.triggerMode = model::LfoTriggerMode::Free;
    src.lfo.triggerOn = model::LfoTriggerOn::Step;
    src.lfo.sync = true;
    src.lfo.randomSeedCount = 7;
    src.lfo.bypass = true;

    src.midi.notes = {64, 4, 7, 11};
    src.midi.velocity = 118;
    src.midi.length = 2.5;
    src.midi.noteBypass = true;
    src.midi.pitchBend = 2048;
    src.midi.pitchBendActive = true;
    src.midi.aftertouch = 64;
    src.midi.aftertouchActive = true;
    src.midi.cc1[0] = {11, 90, true, {}};
    src.midi.cc1Bypass = true;
    src.midi.cc2[0] = {74, 80, true, {}};
    src.midi.cc2Bypass = true;
    src.midi.bankMsb = 3;
    src.midi.bankLsb = 9;
    src.midi.program = 42;

    src.motion = {
        model::MotionLane {"track.volume", 0, {{0.0, 40.0}, {12.0, 100.0}}, {}},
        model::MotionLane {"playback.pitch", 15, {{4.0, -200.0}}, {}},
    };

    for (int pat = 0; pat < base::kPatterns; ++pat)
    {
        auto& pt = s0.patterns[static_cast<std::size_t>(pat)];
        pt.cells[2][static_cast<std::size_t>(pat)].trig = model::Trig::Full;
        pt.cells[2][static_cast<std::size_t>(pat)].velocity = static_cast<std::uint8_t>(60 + pat);
        pt.trackMutes[2] = (pat % 2) == 0;
        pt.trackSolos[2] = (pat % 3) == 0;
        pt.setLock(model::StepLock {static_cast<std::uint8_t>(pat), 2, model::LockSlot::Volume, 10.0 + pat,
                                    model::LockChange::Hold});
    }

    // Distinct destination content on (S5, T11) and (S2, T2) to verify overwrite vs preservation.
    auto& s5 = p->scenes[5];
    s5.trackPatterns[11] = 3;
    s5.tracks[11].volume = 33;
    s5.tracks[11].motion = {model::MotionLane {"track.pan", 2, {{1.0, 12.0}}, {}}};
    s5.patterns[0].cells[11][1].trig = model::Trig::Half;
    s5.patterns[0].setLock(model::StepLock {1, 11, model::LockSlot::Pan, -15.0, model::LockChange::Revert});

    auto& s2 = p->scenes[2];
    s2.trackPatterns[2] = 5;
    s2.tracks[2].volume = 44;
    s2.tracks[2].motion = {model::MotionLane {"track.pan", 1, {{3.0, -8.0}}, {}}};
    s2.patterns[4].cells[2][7].trig = model::Trig::Half;

    return p;
}
} // namespace

TEST_CASE("scenes: copyTrackTo across scenes clones all track fields, 16 pattern columns, trackPatterns, and undo/redo")
{
    edit::CommandBus bus(richProjectForCopyTests());
    const auto original = std::make_unique<model::Project>(bus.project());

    SECTION("withSeq = true")
    {
        REQUIRE(run(bus, copyTrackTo(bus.project(), 0, 2, 5, 11, true)));
        const auto afterCopy = std::make_unique<model::Project>(bus.project());
        const auto& srcTrack = original->scenes[0].tracks[2];
        const auto& dstTrack = afterCopy->scenes[5].tracks[11];

        CHECK(dstTrack == srcTrack);
        CHECK(dstTrack.playback == srcTrack.playback);
        CHECK(dstTrack.ampEnv == srcTrack.ampEnv);
        CHECK(dstTrack.slices == srcTrack.slices);
        CHECK(dstTrack.padScale == srcTrack.padScale);
        CHECK(dstTrack.midiScale == srcTrack.midiScale);
        CHECK(dstTrack.seq == srcTrack.seq);
        CHECK(dstTrack.lfo == srcTrack.lfo);
        CHECK(dstTrack.midi == srcTrack.midi);
        CHECK(dstTrack.rackBus == srcTrack.rackBus);
        CHECK(dstTrack.motion == srcTrack.motion);
        CHECK(afterCopy->scenes[5].trackPatterns[11] == original->scenes[0].trackPatterns[2]);
        CHECK(afterCopy->scenes[5].trackPatterns[11] == 9);

        for (int pat = 0; pat < base::kPatterns; ++pat)
        {
            const auto& srcPat = original->scenes[0].patterns[static_cast<std::size_t>(pat)];
            const auto& dstPat = afterCopy->scenes[5].patterns[static_cast<std::size_t>(pat)];
            CHECK(dstPat.cells[11] == srcPat.cells[2]);
            CHECK(dstPat.trackMutes[11] == srcPat.trackMutes[2]);
            CHECK(dstPat.trackSolos[11] == srcPat.trackSolos[2]);
            const auto* lock = dstPat.lock(pat, 11, model::LockSlot::Volume);
            REQUIRE(lock != nullptr);
            CHECK(lock->track == 11);
            CHECK(lock->value == 10.0 + pat);
            CHECK(dstPat.lock(1, 11, model::LockSlot::Pan) == nullptr);
            // Source lock remains targeted to track 2.
            REQUIRE(afterCopy->scenes[0].patterns[static_cast<std::size_t>(pat)].lock(pat, 2, model::LockSlot::Volume) !=
                    nullptr);
        }

        REQUIRE(bus.undo());
        CHECK(bus.project() == *original);
        REQUIRE(bus.redo());
        CHECK(bus.project() == *afterCopy);
    }

    SECTION("withSeq = false preserves destination 16 pattern columns, motion, and trackPatterns")
    {
        REQUIRE(run(bus, copyTrackTo(bus.project(), 0, 2, 5, 11, false)));
        const auto afterCopy = std::make_unique<model::Project>(bus.project());
        const auto& srcTrack = original->scenes[0].tracks[2];
        const auto& dstTrack = afterCopy->scenes[5].tracks[11];

        CHECK(dstTrack.playback == srcTrack.playback);
        CHECK(dstTrack.ampEnv == srcTrack.ampEnv);
        CHECK(dstTrack.slices == srcTrack.slices);
        CHECK(dstTrack.padScale == srcTrack.padScale);
        CHECK(dstTrack.midiScale == srcTrack.midiScale);
        CHECK(dstTrack.seq == srcTrack.seq);
        CHECK(dstTrack.lfo == srcTrack.lfo);
        CHECK(dstTrack.midi == srcTrack.midi);
        CHECK(dstTrack.rackBus == srcTrack.rackBus);
        CHECK(dstTrack.motion == original->scenes[5].tracks[11].motion);
        CHECK(afterCopy->scenes[5].trackPatterns[11] == 3);
        for (int pat = 0; pat < base::kPatterns; ++pat)
        {
            CHECK(afterCopy->scenes[5].patterns[static_cast<std::size_t>(pat)].cells[11] ==
                  original->scenes[5].patterns[static_cast<std::size_t>(pat)].cells[11]);
            CHECK(afterCopy->scenes[5].patterns[static_cast<std::size_t>(pat)].locks ==
                  original->scenes[5].patterns[static_cast<std::size_t>(pat)].locks);
        }

        REQUIRE(bus.undo());
        CHECK(bus.project() == *original);
        REQUIRE(bus.redo());
        CHECK(bus.project() == *afterCopy);
    }

    SECTION("boundary refusals")
    {
        CHECK_FALSE(copyTrackTo(bus.project(), 0, 2, 0, 2, true));
        CHECK_FALSE(copyTrackTo(bus.project(), -1, 0, 1, 0, true));
        CHECK_FALSE(copyTrackTo(bus.project(), 0, -1, 1, 0, true));
        CHECK_FALSE(copyTrackTo(bus.project(), 0, 0, base::kScenes, 0, true));
        CHECK_FALSE(copyTrackTo(bus.project(), 0, 0, 1, base::kTracks, true));
        CHECK_FALSE(copyTrackTo(bus.project(), 1, 0, 2, 0, true)); // identical default tracks -> no-op null
    }
}

TEST_CASE("scenes: copyTrackToScenes clones into mask, skips srcScene, syncs trackPatterns, and reverts all in 1 undo/redo")
{
    edit::CommandBus bus(richProjectForCopyTests());
    const auto original = std::make_unique<model::Project>(bus.project());
    const std::uint16_t mask = (std::uint16_t {1} << 0) | (std::uint16_t {1} << 2) | (std::uint16_t {1} << 7) |
                               (std::uint16_t {1} << 15);

    REQUIRE(run(bus, copyTrackToScenes(bus.project(), 0, 2, mask, true)));
    const auto afterCopy = std::make_unique<model::Project>(bus.project());

    CHECK(afterCopy->scenes[0] == original->scenes[0]); // srcScene skipped even when bit 0 is set
    CHECK(afterCopy->scenes[1] == original->scenes[1]); // unmasked scene untouched
    for (const int dstS : {2, 7, 15})
    {
        const auto& dst = afterCopy->scenes[static_cast<std::size_t>(dstS)];
        CHECK(dst.tracks[2] == original->scenes[0].tracks[2]);
        CHECK(dst.trackPatterns[2] == 9);
        for (int pat = 0; pat < base::kPatterns; ++pat)
        {
            CHECK(dst.patterns[static_cast<std::size_t>(pat)].cells[2] ==
                  original->scenes[0].patterns[static_cast<std::size_t>(pat)].cells[2]);
            CHECK(dst.patterns[static_cast<std::size_t>(pat)].lock(pat, 2, model::LockSlot::Volume) != nullptr);
        }
    }

    // 1 single undo reverts ALL target scenes; 1 single redo restores ALL target scenes.
    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);
    REQUIRE(bus.redo());
    CHECK(bus.project() == *afterCopy);

    REQUIRE(bus.undo());
    REQUIRE(run(bus, copyTrackToScenes(bus.project(), 0, 2, mask, false)));
    CHECK(bus.project().scenes[2].tracks[2].volume == 88);
    CHECK(bus.project().scenes[2].trackPatterns[2] == 5);
    CHECK(bus.project().scenes[2].tracks[2].motion == original->scenes[2].tracks[2].motion);
    CHECK(bus.project().scenes[2].patterns[4].cells[2][7].trig == model::Trig::Half);

    CHECK_FALSE(copyTrackToScenes(bus.project(), 0, 2, 0, true));
    CHECK_FALSE(copyTrackToScenes(bus.project(), 0, 2, std::uint16_t {1} << 0, true));
    CHECK_FALSE(copyTrackToScenes(bus.project(), -1, 2, mask, true));
    CHECK_FALSE(copyTrackToScenes(bus.project(), 0, base::kTracks, mask, true));
}

TEST_CASE("scenes: resetTrack resets trackPatterns withSequence=true and copySceneTo clones full scene with undo/redo")
{
    edit::CommandBus bus(richProjectForCopyTests());
    const auto original = std::make_unique<model::Project>(bus.project());

    REQUIRE(run(bus, resetTrack(bus.project(), 0, 2, false)));
    CHECK(bus.project().scenes[0].tracks[2].volume == defaultTrack(2).volume);
    CHECK(bus.project().scenes[0].trackPatterns[2] == 9);
    CHECK(bus.project().scenes[0].tracks[2].motion == original->scenes[0].tracks[2].motion);
    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);

    REQUIRE(run(bus, resetTrack(bus.project(), 0, 2, true)));
    const auto afterReset = std::make_unique<model::Project>(bus.project());
    CHECK(afterReset->scenes[0].tracks[2] == defaultTrack(2));
    CHECK(afterReset->scenes[0].tracks[2].rackBus == -1);
    CHECK(afterReset->scenes[0].trackPatterns[2] == 0);
    for (int pat = 0; pat < base::kPatterns; ++pat)
    {
        CHECK(afterReset->scenes[0].patterns[static_cast<std::size_t>(pat)].cells[2] == model::TrackSteps {});
        CHECK(afterReset->scenes[0].patterns[static_cast<std::size_t>(pat)].lock(pat, 2, model::LockSlot::Volume) ==
              nullptr);
    }
    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);
    REQUIRE(bus.redo());
    CHECK(bus.project() == *afterReset);
    REQUIRE(bus.undo());

    REQUIRE(run(bus, copySceneTo(bus.project(), 0, 9)));
    const auto afterSceneCopy = std::make_unique<model::Project>(bus.project());
    {
        auto expectedScene9 = original->scenes[0];
        std::swap(expectedScene9.rackBuses[0], expectedScene9.rackBuses[9]);
        CHECK(afterSceneCopy->scenes[9] == expectedScene9);
        for (int t = 0; t < base::kTracks; ++t)
            CHECK(afterSceneCopy->scenes[9].tracks[static_cast<std::size_t>(t)].rackBus == (t == 2 ? 4 : -1));
    }
    CHECK_FALSE(copySceneTo(*afterSceneCopy, 0, 9)); // already identical -> no-op null
    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);
    REQUIRE(bus.redo());
    CHECK(bus.project() == *afterSceneCopy);

    CHECK_FALSE(copySceneTo(bus.project(), 0, 0));
    CHECK_FALSE(copySceneTo(bus.project(), -1, 1));
    CHECK_FALSE(copySceneTo(bus.project(), 0, base::kScenes));
}

TEST_CASE("scenes: AnalogFilterSlot exclusivity (RED-01/ERR-11) and sample-pool readiness")
{
    auto p = richProjectForCopyTests();
    // S0 T2 owns AFS via scene override; S5 T11 does not.
    p->scenes[0].afs = model::AfsSettings {true, model::AfsRouteMode::Pre, 0, 2, {}};
    edit::CommandBus bus(std::move(p));
    const auto original = std::make_unique<model::Project>(bus.project());

    CHECK(trackOwnsAfs(bus.project(), 0, 2));
    CHECK_FALSE(trackOwnsAfs(bus.project(), 0, 3));
    CHECK_FALSE(trackOwnsAfs(bus.project(), 5, 11));
    CHECK_FALSE(trackOwnsAfs(bus.project(), -1, 0));
    CHECK_FALSE(trackOwnsAfs(bus.project(), 0, base::kTracks));
    CHECK(copyTrackAfsNotice(bus.project(), 0, 2, 5, 11));
    CHECK_FALSE(copyTrackAfsNotice(bus.project(), 0, 2, 0, 2));
    CHECK_FALSE(copyTrackAfsNotice(bus.project(), 0, 3, 5, 11));

    // Copying an AFS-owning source onto a non-AFS destination leaves destination AFS off and preserves source AFS.
    REQUIRE(run(bus, copyTrackTo(bus.project(), 0, 2, 5, 11, true)));
    CHECK(trackOwnsAfs(bus.project(), 0, 2));
    CHECK_FALSE(trackOwnsAfs(bus.project(), 5, 11));
    REQUIRE(bus.undo());

    // Copying a non-AFS source onto an AFS-owning destination disables destination track-owned AFS route.
    auto p2 = std::make_unique<model::Project>(*original);
    p2->scenes[5].afs = model::AfsSettings {true, model::AfsRouteMode::Post, 1, 11, {}};
    bus.replaceProject(std::move(p2));
    CHECK(trackOwnsAfs(bus.project(), 5, 11));
    CHECK_FALSE(trackOwnsAfs(bus.project(), 0, 3));
    CHECK(copyTrackAfsNotice(bus.project(), 0, 3, 5, 11));
    REQUIRE(run(bus, copyTrackTo(bus.project(), 0, 3, 5, 11, false)));
    CHECK_FALSE(trackOwnsAfs(bus.project(), 5, 11));
    REQUIRE(bus.project().scenes[5].afs.has_value());
    CHECK_FALSE(bus.project().scenes[5].afs->enabled);
    CHECK(bus.project().scenes[5].afs->routeMode == model::AfsRouteMode::Off);
    CHECK(bus.project().scenes[5].afs->sendTrack == -1);
    CHECK(trackOwnsAfs(bus.project(), 0, 2)); // source scene AFS untouched
    REQUIRE(bus.undo());
    CHECK(trackOwnsAfs(bus.project(), 5, 11));

    // Clipboard pasteTrack also clears destination track-owned AFS when source does not own AFS.
    Clipboard clip;
    REQUIRE(clip.copyTrack(bus.project(), 0, 3, false));
    REQUIRE(run(bus, clip.pasteTrack(bus.project(), 5, 11, false)));
    CHECK_FALSE(trackOwnsAfs(bus.project(), 5, 11));
    REQUIRE(bus.undo());

    // Master-routed AFS is not track-owned even if sendTrack matches.
    auto p3 = std::make_unique<model::Project>(*original);
    p3->settings.afs = model::AfsSettings {true, model::AfsRouteMode::Master, 0, 2, {}};
    p3->scenes[0].afs.reset();
    CHECK_FALSE(trackOwnsAfs(*p3, 0, 2));

    // Sample-pool readiness checks.
    CHECK(trackSamplesKnown(bus.project(), 0, 2));
    CHECK(sceneSamplesKnown(bus.project(), 0));
    auto pMissing = std::make_unique<model::Project>(*original);
    pMissing->scenes[0].tracks[2].playback.sample = "sha256:missing";
    CHECK_FALSE(trackSamplesKnown(*pMissing, 0, 2));
    CHECK(trackSamplesKnown(*pMissing, 0, 3));
    CHECK_FALSE(sceneSamplesKnown(*pMissing, 0));
    CHECK_FALSE(trackSamplesKnown(*pMissing, -1, 0));
    CHECK_FALSE(sceneSamplesKnown(*pMissing, base::kScenes));
    CHECK_FALSE(copyTrackTo(*pMissing, 0, 2, 5, 11, true));
    CHECK_FALSE(copyTrackToScenes(*pMissing, 0, 2, std::uint16_t {1} << 5, true));
    CHECK_FALSE(copySceneTo(*pMissing, 0, 5));
}

TEST_CASE("scenes: sanitizeTrackSidechains via copyTrackTo / pasteTrack clears self-ref, breaks cycles, keeps acyclic",
          "[domain][scenes][sidechain]")
{
    auto proj = model::newProject();
    auto& sc = proj->scenes[0];

    // Valid acyclic chain on destination scene: T4 -> T7 -> T9, plus T1 -> T0.
    sc.tracks[4].chainSlot(0).sidechain = {model::BusKind::Track, 7, model::SidechainTap::PostFader};
    sc.tracks[7].chainSlot(0).sidechain = {model::BusKind::Track, 9, model::SidechainTap::PreFader};
    sc.tracks[1].chainSlot(0).sidechain = {model::BusKind::Track, 0, model::SidechainTap::PostFader};

    // Source track in scene 1 (T2) has:
    //  slot 0: Track 5 (will become self-ref if copied onto S0 T5)
    //  slot 1: Track 1 (creates cycle T0 -> T1 -> T0 if copied onto S0 T0)
    //  slot 2: Track 4 (acyclic on S0 T0: T0 -> T4 -> T7 -> T9)
    //  slot 3: Rack 3 (cross-tier, always valid)
    auto& src = proj->scenes[1].tracks[2];
    src.volume = 66;
    src.chainSlot(0).sidechain = {model::BusKind::Track, 5, model::SidechainTap::PostFader};
    src.chainSlot(1).sidechain = {model::BusKind::Track, 1, model::SidechainTap::PostInsert};
    src.chainSlot(2).sidechain = {model::BusKind::Track, 4, model::SidechainTap::PreFader};
    src.chainSlot(3).sidechain = {model::BusKind::Rack, 3, model::SidechainTap::PostFader};
    src.chainSlot(4).sidechain = {model::BusKind::Send, 0, model::SidechainTap::PostFader};

    edit::CommandBus bus(std::move(proj));
    const auto baseline = std::make_unique<model::Project>(bus.project());

    SECTION("copyTrackTo onto S0 T5 clears self-reference T5->T5 while preserving acyclic edges")
    {
        REQUIRE(run(bus, copyTrackTo(bus.project(), 1, 2, 0, 5, false)));
        const auto& dst = bus.project().scenes[0].tracks[5];
        CHECK(dst.volume == 66);
        CHECK(dst.chainSlot(0).sidechain == model::SidechainSource {}); // self-reference T5->T5 cleared
        CHECK(dst.chainSlot(1).sidechain == model::SidechainSource {model::BusKind::Track, 1, model::SidechainTap::PostInsert});
        CHECK(dst.chainSlot(2).sidechain == model::SidechainSource {model::BusKind::Track, 4, model::SidechainTap::PreFader});
        CHECK(dst.chainSlot(3).sidechain == model::SidechainSource {model::BusKind::Rack, 3, model::SidechainTap::PostFader});
        CHECK(dst.chainSlot(4).sidechain == model::SidechainSource {model::BusKind::Send, 0, model::SidechainTap::PostFader});

        REQUIRE(bus.undo());
        CHECK(bus.project() == *baseline);
    }

    SECTION("Clipboard::pasteTrack onto S0 T0 breaks cycle T0->T1->T0 while keeping acyclic edges")
    {
        Clipboard clip;
        REQUIRE(clip.copyTrack(bus.project(), 1, 2, false));
        REQUIRE(run(bus, clip.pasteTrack(bus.project(), 0, 0, false)));
        const auto& dst = bus.project().scenes[0].tracks[0];
        CHECK(dst.chainSlot(0).sidechain == model::SidechainSource {model::BusKind::Track, 5, model::SidechainTap::PostFader});
        CHECK(dst.chainSlot(1).sidechain == model::SidechainSource {}); // cycle T0->T1->T0 broken
        CHECK(dst.chainSlot(2).sidechain == model::SidechainSource {model::BusKind::Track, 4, model::SidechainTap::PreFader});
        CHECK(dst.chainSlot(3).sidechain == model::SidechainSource {model::BusKind::Rack, 3, model::SidechainTap::PostFader});

        REQUIRE(bus.undo());
        CHECK(bus.project() == *baseline);
    }

    SECTION("direct sanitizeTrackSidechains handles invalid enum/out-of-range and multi-hop cycles")
    {
        model::Scene directScene;
        directScene.tracks[0].chainSlot(0).sidechain = {model::BusKind::Track, 1, model::SidechainTap::PostFader};
        directScene.tracks[1].chainSlot(0).sidechain = {model::BusKind::Track, 2, model::SidechainTap::PostFader};
        directScene.tracks[2].chainSlot(0).sidechain = {model::BusKind::Track, 0, model::SidechainTap::PostFader};
        directScene.tracks[2].chainSlot(1).sidechain = {model::BusKind::Track, 2, model::SidechainTap::PostFader};
        directScene.tracks[2].chainSlot(2).sidechain = {model::BusKind::Rack, 99, model::SidechainTap::PostFader};
        directScene.tracks[2].chainSlot(3).sidechain = {model::BusKind::Track, 6, model::SidechainTap::PostFader};

        CHECK(sanitizeTrackSidechains(directScene, 2));
        CHECK(directScene.tracks[2].chainSlot(0).sidechain == model::SidechainSource {}); // cycle 2->0->1->2
        CHECK(directScene.tracks[2].chainSlot(1).sidechain == model::SidechainSource {}); // self 2->2
        CHECK(directScene.tracks[2].chainSlot(2).sidechain == model::SidechainSource {}); // out-of-range Rack
        CHECK(directScene.tracks[2].chainSlot(3).sidechain ==
              model::SidechainSource {model::BusKind::Track, 6, model::SidechainTap::PostFader});
        CHECK_FALSE(sanitizeTrackSidechains(directScene, 2)); // idempotent once clean
    }
}

TEST_CASE("BUG2: newProject, defaultScene, resetTrack initialize rackBus == -1 sentinel, and scene/track "
          "copy/paste/swap preserve -1, remap srcScene -> dstScene, preserve custom rackBus, and swap rackBuses",
          "[domain][scenes][bug2]")
{
    auto p = model::newProject();
    for (int s = 0; s < base::kScenes; ++s)
    {
        const auto ds = defaultScene(s);
        for (int t = 0; t < base::kTracks; ++t)
        {
            CHECK(p->scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)].rackBus == -1);
            CHECK(ds.tracks[static_cast<std::size_t>(t)].rackBus == -1);
        }
    }

    // Scene 2: explicit owning-scene route (==2), explicit custom route (==11), and default sentinel (==-1).
    p->scenes[2].tracks[0].volume = 81;
    p->scenes[2].tracks[0].rackBus = 2; // matches srcScene -> remaps to dstScene
    p->scenes[2].tracks[1].volume = 82;
    p->scenes[2].tracks[1].rackBus = 11; // explicit custom -> preserved
    p->scenes[2].tracks[2].volume = 83;  // keeps rackBus == -1 ("follow owning scene") sentinel
    p->scenes[2].rackBuses[2].name = "RACK_S2";
    p->scenes[2].rackBuses[2].volume = 91;
    p->scenes[2].rackBuses[7].name = "RACK_7_ON_S2";
    p->scenes[2].rackBuses[7].volume = 64;

    // Scene 7: explicit owning-scene route (==7), explicit custom route (==12), and default sentinel (==-1).
    p->scenes[7].tracks[0].volume = 72;
    p->scenes[7].tracks[0].rackBus = 7; // matches srcScene on reverse swap -> remaps to 2
    p->scenes[7].tracks[1].volume = 73;
    p->scenes[7].tracks[1].rackBus = 12; // explicit custom -> preserved
    p->scenes[7].tracks[2].volume = 74;  // keeps rackBus == -1 sentinel
    p->scenes[7].rackBuses[7].name = "RACK_S7";
    p->scenes[7].rackBuses[7].volume = 73;
    p->scenes[7].rackBuses[2].name = "RACK_2_ON_S7";
    p->scenes[7].rackBuses[2].volume = 55;

    edit::CommandBus bus(std::move(p));
    const auto baseline = std::make_unique<model::Project>(bus.project());

    // 1. resetTrack restores rackBus == -1 sentinel (both withSequence=false and true), overriding any explicit/custom route.
    REQUIRE(run(bus, resetTrack(bus.project(), 2, 0, false)));
    CHECK(bus.project().scenes[2].tracks[0].rackBus == -1);
    REQUIRE(bus.undo());
    REQUIRE(run(bus, resetTrack(bus.project(), 2, 1, false)));
    CHECK(bus.project().scenes[2].tracks[1].rackBus == -1);
    REQUIRE(bus.undo());
    REQUIRE(run(bus, resetTrack(bus.project(), 2, 1, true)));
    CHECK(bus.project().scenes[2].tracks[1].rackBus == -1);
    REQUIRE(bus.undo());
    CHECK(bus.project() == *baseline);

    // 2. copyTrackTo remaps srcScene -> dstScene, preserves custom rackBus, and keeps -1 sentinel as -1.
    REQUIRE(run(bus, copyTrackTo(bus.project(), 2, 0, 7, 4, false)));
    CHECK(bus.project().scenes[7].tracks[4].rackBus == 7);
    REQUIRE(run(bus, copyTrackTo(bus.project(), 2, 1, 7, 5, false)));
    CHECK(bus.project().scenes[7].tracks[5].rackBus == 11);
    REQUIRE(run(bus, copyTrackTo(bus.project(), 2, 2, 7, 6, false)));
    CHECK(bus.project().scenes[7].tracks[6].rackBus == -1);
    CHECK(bus.project().scenes[7].tracks[6].volume == 83);
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project() == *baseline);

    // 3. copyTrackToScenes remaps srcScene -> each dstScene, preserves custom rackBus, and keeps -1 sentinel as -1.
    const std::uint16_t mask = (std::uint16_t {1} << 4) | (std::uint16_t {1} << 9);
    REQUIRE(run(bus, copyTrackToScenes(bus.project(), 2, 0, mask, false)));
    CHECK(bus.project().scenes[4].tracks[0].rackBus == 4);
    CHECK(bus.project().scenes[9].tracks[0].rackBus == 9);
    REQUIRE(bus.undo());
    REQUIRE(run(bus, copyTrackToScenes(bus.project(), 2, 1, mask, false)));
    CHECK(bus.project().scenes[4].tracks[1].rackBus == 11);
    CHECK(bus.project().scenes[9].tracks[1].rackBus == 11);
    REQUIRE(bus.undo());
    REQUIRE(run(bus, copyTrackToScenes(bus.project(), 2, 2, mask, false)));
    CHECK(bus.project().scenes[4].tracks[2].rackBus == -1);
    CHECK(bus.project().scenes[4].tracks[2].volume == 83);
    CHECK(bus.project().scenes[9].tracks[2].rackBus == -1);
    CHECK(bus.project().scenes[9].tracks[2].volume == 83);
    REQUIRE(bus.undo());
    CHECK(bus.project() == *baseline);

    // 4. Clipboard::copyTrack / pasteTrack remaps srcScene -> dstScene, preserves custom rackBus, and keeps -1 sentinel as -1.
    Clipboard clip;
    REQUIRE(clip.copyTrack(bus.project(), 2, 0, false));
    REQUIRE(run(bus, clip.pasteTrack(bus.project(), 7, 3, false)));
    CHECK(bus.project().scenes[7].tracks[3].rackBus == 7);
    REQUIRE(bus.undo());
    REQUIRE(clip.copyTrack(bus.project(), 2, 1, false));
    REQUIRE(run(bus, clip.pasteTrack(bus.project(), 7, 3, false)));
    CHECK(bus.project().scenes[7].tracks[3].rackBus == 11);
    REQUIRE(bus.undo());
    REQUIRE(clip.copyTrack(bus.project(), 2, 2, false));
    REQUIRE(run(bus, clip.pasteTrack(bus.project(), 7, 3, false)));
    CHECK(bus.project().scenes[7].tracks[3].rackBus == -1);
    CHECK(bus.project().scenes[7].tracks[3].volume == 83);
    REQUIRE(bus.undo());
    CHECK(bus.project() == *baseline);

    // 5. copySceneTo remaps explicit 2 -> 7, preserves custom 11 and -1 sentinel, and swaps rackBuses[2] <-> rackBuses[7].
    REQUIRE(run(bus, copySceneTo(bus.project(), 2, 7)));
    CHECK(bus.project().scenes[7].tracks[0].rackBus == 7);
    CHECK(bus.project().scenes[7].tracks[1].rackBus == 11);
    CHECK(bus.project().scenes[7].tracks[2].rackBus == -1);
    CHECK(bus.project().scenes[7].tracks[2].volume == 83);
    CHECK(bus.project().scenes[7].rackBuses[7].name == "RACK_S2");
    CHECK(bus.project().scenes[7].rackBuses[7].volume == 91);
    CHECK(bus.project().scenes[7].rackBuses[2].name == "RACK_7_ON_S2");
    CHECK(bus.project().scenes[7].rackBuses[2].volume == 64);
    REQUIRE(bus.undo());
    CHECK(bus.project() == *baseline);

    // 6. Clipboard::copyScene / pasteScene does the exact same remapping, -1 preservation, and rackBus swap.
    REQUIRE(clip.copyScene(bus.project(), 2));
    REQUIRE(run(bus, clip.pasteScene(bus.project(), 7)));
    CHECK(bus.project().scenes[7].tracks[0].rackBus == 7);
    CHECK(bus.project().scenes[7].tracks[1].rackBus == 11);
    CHECK(bus.project().scenes[7].tracks[2].rackBus == -1);
    CHECK(bus.project().scenes[7].tracks[2].volume == 83);
    CHECK(bus.project().scenes[7].rackBuses[7].name == "RACK_S2");
    CHECK(bus.project().scenes[7].rackBuses[2].name == "RACK_7_ON_S2");
    REQUIRE(bus.undo());
    CHECK(bus.project() == *baseline);

    // 7. swapScenes(2, 7) remaps explicit src->dst in both scenes, preserves custom 11/12 and -1 sentinels, and swaps
    //    rackBuses[2] <-> rackBuses[7].
    REQUIRE(run(bus, swapScenes(bus.project(), 2, 7)));
    CHECK(bus.project().scenes[7].tracks[0].rackBus == 7);
    CHECK(bus.project().scenes[7].tracks[1].rackBus == 11);
    CHECK(bus.project().scenes[7].tracks[2].rackBus == -1);
    CHECK(bus.project().scenes[7].tracks[2].volume == 83);
    CHECK(bus.project().scenes[7].rackBuses[7].name == "RACK_S2");
    CHECK(bus.project().scenes[7].rackBuses[2].name == "RACK_7_ON_S2");
    CHECK(bus.project().scenes[2].tracks[0].rackBus == 2);
    CHECK(bus.project().scenes[2].tracks[1].rackBus == 12);
    CHECK(bus.project().scenes[2].tracks[2].rackBus == -1);
    CHECK(bus.project().scenes[2].tracks[2].volume == 74);
    CHECK(bus.project().scenes[2].rackBuses[2].name == "RACK_S7");
    CHECK(bus.project().scenes[2].rackBuses[7].name == "RACK_2_ON_S7");
    REQUIRE(bus.undo());
    CHECK(bus.project() == *baseline);
}
