// Song mode on the audio thread (ARR-004…008; ported from v1 test_arr_sequencer): the Arranger against the scene switcher's boundary contract on
// a transport model — row changes on the exact pattern-end frames (mixed lengths 8/16/64, repeats, fixed and "--"
// BPMs, every PATTERN QUANTIZE unit), end stop and loop, manual switches refused, SPP = the start table at every row
// start, startFrom / locate, plan swaps while playing, 999 rows.
#include "ArrTestUtil.h"

#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/seq/ArrangementPlan.h"
#include "engine/seq/ChainPlan.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

using namespace arrtest;

namespace
{
// The acceptance song: five rows, pattern lengths 16 / 8 / 64 / 16 / 8, repeats, fixed and "--" BPMs.
const std::vector<Row> kSong {
    {0, 0, 16, 2, 0.0f},   // 1.1 ×2  --   (120 BPM in force)
    {0, 1, 8, 3, 140.0f},  // 1.2 ×3  140
    {1, 0, 64, 1, 0.0f},   // 2.1 ×1  --   (stays 140)
    {0, 2, 16, 1, 90.0f},  // 1.3 ×1  90
    {1, 1, 8, 2, 0.0f},    // 2.2 ×2  --   (stays 90)
};

std::vector<std::pair<std::int64_t, int>> rowSwitches(const SongRig& rig, const std::vector<Row>& rows)
{
    // The switches the rig saw, as (frame, row) — rows differ from their predecessor, so every row change switches.
    std::vector<std::pair<std::int64_t, int>> out;
    std::size_t row = 1;
    for (const auto& s : rig.switches)
    {
        if (row >= rows.size())
            break;
        if (s.scene == rows[row].scene && s.pattern == rows[row].pattern)
            out.emplace_back(s.frame, static_cast<int>(row++));
    }
    return out;
}

void playFromTop(SongRig& rig)
{
    rig.run(4); // stopped: the first row is cued (its scene / pattern and BPM)
    rig.origin = rig.clock.block * engine::kBlockFrames;
    rig.clock.command({engine::TransportCmd::Play, 0.0});
}
} // namespace

TEST_CASE("seq.arranger: a 5-row song changes rows on the exact pattern-end frames for every quantize unit",
          "[arrangement]")
{
    const auto unit = GENERATE(es::SwitchUnit::Pattern, es::SwitchUnit::Bar, es::SwitchUnit::Beat, es::SwitchUnit::Step,
                               es::SwitchUnit::Off);
    SongRig rig;
    rig.sw.setUnit(unit);
    setSong(rig, kSong);
    playFromTop(rig);
    const auto want = expectRows(kSong, 120.0);
    REQUIRE(want.rows.size() == 4);
    rig.run(want.endFrame / 64 + 40);
    // The model: 8 quarters at 120 BPM → frame 176 400; the rest follow from the block tempo steps.
    CHECK(want.rows.front().first == 176400);
    CHECK(rowSwitches(rig, kSong) == want.rows);
    // No switch other than the four row changes and, after the stop, the cue back to row 1 (immediate, block start).
    REQUIRE(rig.switches.size() == 5);
    const std::int64_t stopBlock = want.endFrame / 64 + 1; // the transport stops at the block after the end
    CHECK(rig.switches.back() == Switch {stopBlock * 64, 0, 0});
    CHECK(rig.clock.stops() == 1);
    CHECK_FALSE(rig.seq.active());
    CHECK(rig.seq.playing().row == -1);
    // Fixed BPMs step at the row change (the next block start); "--" keeps the tempo in force.
    std::vector<double> tempos;
    for (const auto& c : rig.clock.commands)
        if (c.kind == engine::TransportCmd::SetTempo && (tempos.empty() || tempos.back() != c.value))
            tempos.push_back(c.value);
    CHECK(tempos == std::vector<double> {140.0, 90.0});
    CHECK(rig.clock.tempo == 90.0);
}

TEST_CASE("seq.arranger: SPP out equals the start table at every row start and advances by sixteenths", "[arrangement]")
{
    SongRig rig;
    setSong(rig, kSong);
    playFromTop(rig);
    std::int64_t last = -1;
    bool monotonic = true;
    for (int i = 0; i < 20000 && rig.clock.stops() == 0; ++i)
    {
        rig.step();
        if (rig.seq.active())
        {
            const auto pos = rig.seq.songPosition16th();
            monotonic = monotonic && pos >= last && pos - last <= 1;
            last = pos;
        }
    }
    CHECK(monotonic);
    CHECK(last == rig.plan->startPpq16[5] - 1); // the last sixteenth before the end
    REQUIRE(rig.rowStarts.size() == 5);
    for (const auto& [row, pos] : rig.rowStarts)
        CHECK(pos == rig.plan->startPpq16[static_cast<std::size_t>(row)]);
}

TEST_CASE("seq.arranger: loop plays row 1 again exactly at the end; repeats count passes", "[arrangement]")
{
    SongRig rig;
    rig.seq.setLoop(true);
    const std::vector<Row> rows {{0, 0, 8, 3, 0.0f}, {0, 5, 16, 1, 0.0f}};
    setSong(rig, rows);
    playFromTop(rig);
    rig.run(3000); // > 2 loops (10 quarters each at 120 BPM = 220 500 frames ≈ 3 445 blocks per loop… run 3000 + more)
    rig.run(4000);
    // Row 2 at 3 × 2 quarters = 6 q (132 300 frames), row 1 again at 10 q (220 500), row 2 at 16 q (352 800), …
    REQUIRE(rig.switches.size() >= 3);
    CHECK(rig.switches[0] == Switch {132300, 0, 5});
    CHECK(rig.switches[1] == Switch {220500, 0, 0});
    CHECK(rig.switches[2] == Switch {352800, 0, 5});
    CHECK(rig.clock.stops() == 0);
    CHECK(rig.seq.active());
}

TEST_CASE("seq.arranger: manual scene/pattern requests are refused while song mode is on", "[arrangement]")
{
    SongRig rig;
    setSong(rig, kSong);
    CHECK_FALSE(rig.seq.refusesSwitch(17.0f)); // the plan is not installed yet (step 5 installs it)
    rig.step();
    CHECK(rig.seq.refusesSwitch(17.0f));
    CHECK_FALSE(rig.seq.refusesSwitch(-1.0f)); // cancel, block, unblock still pass
    CHECK_FALSE(rig.seq.refusesSwitch(-2.0f));
    CHECK(rig.seq.suspendsChain());
    rig.seq.setSongMode(false);
    CHECK_FALSE(rig.seq.refusesSwitch(17.0f));
    CHECK_FALSE(rig.seq.suspendsChain());
    rig.seq.setSongMode(true);
    auto empty = std::make_unique<es::ArrangementPlan>(); // an empty arrangement: song mode does nothing
    rig.installed = empty.get();
    rig.step();
    CHECK_FALSE(rig.seq.refusesSwitch(17.0f));
}

TEST_CASE("seq.arranger: startFrom cues a row when stopped and jumps at the next pattern end when playing",
          "[arrangement]")
{
    SongRig rig;
    setSong(rig, kSong);
    rig.run(2);
    rig.seq.startFrom(2); // row 3 (2.1, 64 steps)
    rig.run(2);
    CHECK(rig.sw.state().scene == 1);
    CHECK(rig.sw.state().pattern == 0);
    CHECK(rig.seq.songPosition16th() == rig.plan->startPpq16[2]);
    const std::int64_t playAt = rig.clock.block * 64;
    rig.clock.command({engine::TransportCmd::Play, 0.0});
    rig.step();
    CHECK(rig.seq.playing().row == 2);
    CHECK(rig.seq.playing().remaining == 1);
    // While playing: jump to row 1 at the end of the current pass (16 quarters at 120 BPM = 352 800 frames).
    rig.seq.startFrom(0);
    rig.run(6000);
    REQUIRE_FALSE(rig.switches.empty());
    const auto it =
        std::find_if(rig.switches.begin(), rig.switches.end(), [&](const Switch& s) { return s.frame > playAt; });
    REQUIRE(it != rig.switches.end());
    CHECK(*it == Switch {playAt + 352800, 0, 0});
    // The cue returns to row 1 after a stop at the top.
    rig.clock.command({engine::TransportCmd::Stop, 1.0});
    rig.run(3);
    CHECK(rig.seq.playing().cued == 0);
}

TEST_CASE("seq.arranger: pause holds the row and pass; locate16th cues the row and pass that contain it",
          "[arrangement]")
{
    SongRig rig;
    setSong(rig, kSong);
    playFromTop(rig);
    rig.run(3000); // inside row 2 (starts at 176 400 frames = block 2 756)
    REQUIRE(rig.seq.playing().row == 1);
    const auto rowBefore = rig.seq.playing();
    rig.clock.command({engine::TransportCmd::Stop, 0.0}); // pause
    rig.run(10);
    CHECK(rig.seq.playing().row == rowBefore.row);
    CHECK(rig.seq.playing().remaining == rowBefore.remaining);
    // SPP while stopped (to the top): sixteenth 45 lies in row 2 (starts at 32, 8 per pass), its 2nd pass → cued at
    // that pass's start (40), 2 passes left. Row 3 (64 steps) starts at 56.
    rig.clock.command({engine::TransportCmd::Stop, 1.0});
    rig.run(2);
    rig.seq.locate16th(45);
    rig.run(2);
    CHECK(rig.seq.playing().cued == 1);
    CHECK(rig.seq.songPosition16th() == 40);
    CHECK(rig.sw.state().pattern == 1);
    rig.clock.command({engine::TransportCmd::Play, 0.0});
    rig.step();
    CHECK(rig.seq.playing().row == 1);
    CHECK(rig.seq.playing().remaining == 2);
    rig.seq.locate16th(57); // playing: row 3 at the next pattern end
    rig.run(1500);          // 8 steps at 140 BPM = 37 800 frames
    CHECK(rig.seq.playing().row == 2);
}

TEST_CASE("seq.arranger: a new plan keeps the playing row; song mode off leaves the pattern playing", "[arrangement]")
{
    SongRig rig;
    setSong(rig, kSong);
    playFromTop(rig);
    rig.run(3000);
    REQUIRE(rig.seq.playing().row == 1);
    auto shorter = std::make_unique<es::ArrangementPlan>(*rig.plan);
    shorter->count = 2;
    shorter->startPpq16[2] = rig.plan->startPpq16[2];
    rig.installed = shorter.get();
    rig.run(1);
    CHECK(rig.seq.playing().row == 1);
    rig.run(4000); // row 2 ends at 14 quarters (≈ 2.57 s at 140 after 4 s): the shorter song ends there
    CHECK(rig.clock.stops() == 1);
    // Song mode off while playing: the current pattern keeps looping, no switch.
    SongRig r2;
    setSong(r2, kSong);
    playFromTop(r2);
    r2.run(1000);
    r2.seq.setSongMode(false);
    const auto n = r2.switches.size();
    r2.run(8000);
    CHECK(r2.switches.size() == n);
    CHECK(r2.clock.stops() == 0);
}

TEST_CASE("seq.arranger: song mode on while playing enters row 1 at the next pattern end", "[arrangement]")
{
    SongRig rig;
    setSong(rig, kSong);
    rig.seq.setSongMode(false);
    rig.sw.request(3, 7); // stopped: immediate
    rig.run(2);
    rig.clock.command({engine::TransportCmd::Play, 0.0});
    rig.run(100);
    rig.sw.request(4, 4); // a user request pending when song mode comes on: the song wins at the boundary
    rig.seq.setSongMode(true);
    rig.run(2000); // pattern 3.8 (16 steps) ends at 4 quarters = 88 200 frames
    REQUIRE(rig.switches.size() >= 2);
    CHECK(rig.switches[1] == Switch {128 + 88200, 0, 0}); // PLAY at block 2
    CHECK(rig.seq.playing().row == 0);
}

TEST_CASE("seq.arranger: 999 rows play, each on its pass end", "[arrangement]")
{
    SongRig rig;
    std::vector<Row> rows;
    for (int i = 0; i < 999; ++i)
        rows.push_back({i % 3 == 2 ? 1 : 0, i % 2, 8, 1, i == 0 ? 300.0f : 0.0f});
    for (int i = 1; i < 999; ++i)
        if (rows[static_cast<std::size_t>(i)].scene == rows[static_cast<std::size_t>(i - 1)].scene &&
            rows[static_cast<std::size_t>(i)].pattern == rows[static_cast<std::size_t>(i - 1)].pattern)
            rows[static_cast<std::size_t>(i)].pattern = 2; // consecutive rows differ: every row change switches
    setSong(rig, rows);
    playFromTop(rig);
    const auto want = expectRows(rows, 120.0);
    REQUIRE(want.rows.size() == 998);
    rig.run(want.endFrame / 64 + 4);
    CHECK(rig.seq.rowChanges() == 999);
    const auto got = rowSwitches(rig, rows);
    CHECK(got.size() == want.rows.size());
    for (std::size_t i = 0; i < std::min(got.size(), want.rows.size()); ++i)
        if (got[i] != want.rows[i])
            FAIL("row " << want.rows[i].second << " at frame " << got[i].first << ", expected " << want.rows[i].first);
    CHECK(rig.clock.stops() == 1);
    for (const auto& [row, pos] : rig.rowStarts)
        if (pos != rig.plan->startPpq16[static_cast<std::size_t>(row)])
            FAIL("row " << row << " starts at sixteenth " << pos);
}

TEST_CASE("seq.arranger: while switching is blocked a row that needs a switch holds", "[arrangement]")
{
    SongRig rig;
    setSong(rig, kSong);
    playFromTop(rig);
    rig.sw.setSwitchable(false); // SAMPLING / EDIT open (SCN-023)
    rig.run(6000);
    CHECK(rig.switches.size() <= 1); // the cue before PLAY at most
    CHECK(rig.seq.playing().row == 0);
    rig.sw.setSwitchable(true);
    rig.run(1400); // the next pass end (16 steps at 120 BPM = 1 378 blocks)
    CHECK(rig.seq.playing().row == 1);
}

TEST_CASE("seq.arranger: the plan is built from the project's arrangement and pattern lengths", "[arrangement]")
{
    auto project = model::newProject();
    project->scenes[0].patterns[1].length = 8;
    project->scenes[2].patterns[3].length = 64;
    auto& rows = project->arrangement.sections;
    rows.push_back({.scene = 0, .pattern = 1, .repeats = 3, .bpm = 140.0});
    rows.push_back({.scene = 2, .pattern = 3, .repeats = 0}); // repeats clamped to 1, "--"
    rows.push_back({.scene = 0, .pattern = 0, .repeats = 500, .bpm = 0.0}); // clamped to 99; BPM 0 = "--"
    auto plan = std::make_unique<es::ArrangementPlan>();
    es::buildArrangementPlan(*project, *plan);
    REQUIRE(plan->count == 3);
    CHECK(plan->rows[0].scene == 0);
    CHECK(plan->rows[0].pattern == 1);
    CHECK(plan->rows[0].repeats == 3);
    CHECK(plan->rows[0].bpm == 140.0f);
    CHECK(plan->rows[1].repeats == 1);
    CHECK(plan->rows[1].bpm == 0.0f);
    CHECK(plan->rows[2].repeats == es::kMaxRepeats);
    CHECK(plan->rows[2].bpm == 0.0f);
    CHECK(plan->startPpq16[0] == 0);
    CHECK(plan->startPpq16[1] == 3 * 8);
    CHECK(plan->startPpq16[2] == 3 * 8 + 64);
    CHECK(plan->startPpq16[3] == 3 * 8 + 64 + es::kMaxRepeats * project->scenes[0].patterns[0].length);
    CHECK(plan->passLength16(0) == 8);
    CHECK(plan->rowAt(30) == 1);
    // An empty arrangement: no song.
    project->arrangement.sections.clear();
    es::buildArrangementPlan(*project, *plan);
    CHECK(plan->count == 0);
    CHECK(plan->rowAt(0) == -1);
}

TEST_CASE("seq.arranger: afterSwitch applies row bpm and preserves tempoBefore on '--' row over scene bpm (real Engine)",
          "[arrangement]")
{
    engine::Engine eng;
    engine::EngineConfig cfg;
    cfg.sampleRate = 48000.0;
    eng.prepare(cfg);

    // Scene 1 has a fixed scene BPM that must NOT win when the row is "--".
    eng.switcher().setSceneBpm(1, 170.0f);
    eng.switcher().setPatternLength(0, 0, 16);
    eng.switcher().setPatternLength(1, 0, 16);

    engine::seq::ArrangementPlan plan {};
    plan.count = 2;
    plan.rows[0] = {0, 0, 1, 140.0f, 0}; // fixed 140 BPM
    plan.rows[1] = {1, 0, 1, 0.0f, 0};    // "--" (nullopt) -> preserve tempoBefore
    plan.startPpq16[0] = 0;
    plan.startPpq16[1] = 16; // one 16-step pass
    plan.startPpq16[2] = 32;

    eng.setArrangementPlan(&plan);
    eng.arranger().setSongMode(true);
    eng.transport().setTempo(120.0);

    // Start playback; arranger cues row 0 and applies its fixed BPM.
    eng.transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
    for (int i = 0; i < 4; ++i)
        eng.processBlock();

    REQUIRE(eng.arranger().active());
    CHECK(eng.arranger().playing().row == 0);
    CHECK(eng.transport().bpm() == 140.0);

    // Run until row 1 starts (pattern end of 16 steps at 140 BPM).
    const int blocksToRow1 =
        static_cast<int>(std::ceil((4.0 * 60.0 * 48000.0 / 140.0) / static_cast<double>(engine::kBlockFrames))) + 8;
    for (int i = 0; i < blocksToRow1; ++i)
        eng.processBlock();

    REQUIRE(eng.arranger().active());
    CHECK(eng.arranger().playing().row == 1);
    // Row 1 is "--": preserve tempoBefore (140), do NOT adopt scene BPM 170.
    CHECK(eng.transport().bpm() == 140.0);
}

TEST_CASE("DD-P1-03: song mode suspends ChainPlayer without destroying it and resumes on exit (real Engine)",
          "[arrangement][dd-p1-03]")
{
    engine::Engine eng;
    engine::EngineConfig cfg;
    cfg.sampleRate = 48000.0;
    eng.prepare(cfg);
    engine::bridge::EngineBridge bridge(eng);

    eng.switcher().setPatternLength(0, 0, 8);
    eng.switcher().setPatternLength(0, 1, 8);
    eng.switcher().setPatternLength(0, 2, 8);
    eng.switcher().setPatternLength(1, 0, 8);

    auto chainPlan = std::make_unique<engine::seq::ChainPlan>();
    chainPlan->scene = 0;
    chainPlan->length = 3;
    chainPlan->patterns[0] = 0;
    chainPlan->patterns[1] = 1;
    chainPlan->patterns[2] = 2;

    // Row 0 keeps scene 0 pattern 1 active while song mode is engaged so ChainPlayer is suspended without
    // losing alignment with its current entry.
    auto arrPlan = std::make_unique<engine::seq::ArrangementPlan>();
    arrPlan->count = 2;
    arrPlan->rows[0] = {0, 1, 4, 0.0f, 1};
    arrPlan->rows[1] = {1, 0, 1, 0.0f, 2};
    arrPlan->startPpq16[0] = 0;
    arrPlan->startPpq16[1] = 32;
    arrPlan->startPpq16[2] = 40;

    REQUIRE(bridge.install(engine::bridge::InstallKind::Chain, 0, 0, std::move(chainPlan)));
    REQUIRE(bridge.install(engine::bridge::InstallKind::Arrangement, 0, 0, std::move(arrPlan)));
    REQUIRE(bridge.transport(engine::TransportCmd::SetTempo, 120.0));
    REQUIRE(bridge.transport(engine::TransportCmd::Play, 0.0));
    for (int i = 0; i < 2; ++i)
        eng.processBlock();

    REQUIRE(eng.chain().active());
    CHECK(eng.chain().index() == 0);
    CHECK_FALSE(eng.arranger().engaged());
    CHECK(eng.switcher().state().pattern == 0);

    // 8 steps at 120 BPM (48 kHz) = 2 quarters = 48 000 frames = 750 blocks of 64 frames.
    const int passBlocks =
        static_cast<int>(std::ceil((2.0 * 60.0 * 48000.0 / 120.0) / static_cast<double>(engine::kBlockFrames))) + 10;
    for (int i = 0; i < passBlocks; ++i)
        eng.processBlock();

    REQUIRE(eng.chain().active());
    CHECK(eng.chain().advances() == 1);
    CHECK(eng.chain().index() == 1);
    CHECK(eng.switcher().state().pattern == 1);

    // Engage song mode: ChainPlayer is suspended but keeps its plan, active flag, and index.
    REQUIRE(bridge.post(engine::bridge::SwitchMsg {.op = engine::bridge::SwitchOp::SongMode, .flag = true}));
    for (int i = 0; i < 2; ++i)
        eng.processBlock();

    REQUIRE(eng.arranger().engaged());
    CHECK(eng.arranger().suspendsChain());
    CHECK(eng.chain().active());
    CHECK(eng.chain().index() == 1);
    CHECK(eng.chain().advances() == 1);

    // Cross a full pass boundary while song mode owns switching: ChainPlayer must not advance.
    for (int i = 0; i < passBlocks; ++i)
        eng.processBlock();

    CHECK(eng.arranger().engaged());
    CHECK(eng.arranger().playing().row == 0);
    CHECK(eng.chain().active());
    CHECK(eng.chain().index() == 1);
    CHECK(eng.chain().advances() == 1);
    CHECK(eng.switcher().state().pattern == 1);

    // Exit song mode: ChainPlayer remains intact and resumes advancing at the next pass end.
    REQUIRE(bridge.post(engine::bridge::SwitchMsg {.op = engine::bridge::SwitchOp::SongMode, .flag = false}));
    for (int i = 0; i < 2; ++i)
        eng.processBlock();

    CHECK_FALSE(eng.arranger().engaged());
    CHECK_FALSE(eng.arranger().suspendsChain());
    CHECK(eng.chain().active());
    CHECK(eng.chain().index() == 1);

    for (int i = 0; i < passBlocks; ++i)
        eng.processBlock();

    CHECK(eng.chain().active());
    CHECK(eng.chain().advances() == 2);
    CHECK(eng.chain().index() == 2);
    CHECK(eng.switcher().state().pattern == 2);
    bridge.collect();
}

TEST_CASE("DD-P1-03: EngineBridge::applySwitch rejects manual switch requests while arranger refusesSwitch (real Engine)",
          "[arrangement][dd-p1-03]")
{
    engine::Engine eng;
    engine::EngineConfig cfg;
    cfg.sampleRate = 48000.0;
    eng.prepare(cfg);
    engine::bridge::EngineBridge bridge(eng);

    auto arrPlan = std::make_unique<engine::seq::ArrangementPlan>();
    arrPlan->count = 2;
    arrPlan->rows[0] = {0, 0, 2, 0.0f, 1};
    arrPlan->rows[1] = {1, 1, 1, 0.0f, 2};
    arrPlan->startPpq16[0] = 0;
    arrPlan->startPpq16[1] = 32;
    arrPlan->startPpq16[2] = 48;

    REQUIRE(bridge.install(engine::bridge::InstallKind::Arrangement, 0, 0, std::move(arrPlan)));
    eng.processBlock();
    REQUIRE_FALSE(eng.arranger().engaged());
    REQUIRE_FALSE(eng.arranger().refusesSwitch(0.0f));

    // Before song mode: manual Request succeeds.
    REQUIRE(bridge.post(engine::bridge::SwitchMsg {.op = engine::bridge::SwitchOp::Request, .scene = 1, .pattern = 2}));
    eng.processBlock();
    CHECK(bridge.ignored() == 0);
    CHECK(eng.switcher().state().scene == 1);
    CHECK(eng.switcher().state().pattern == 2);

    // Engage song mode and let the stopped cue settle on row 0 (scene 0, pattern 0).
    REQUIRE(bridge.post(engine::bridge::SwitchMsg {.op = engine::bridge::SwitchOp::SongMode, .flag = true}));
    for (int i = 0; i < 2; ++i)
        eng.processBlock();

    REQUIRE(eng.arranger().engaged());
    REQUIRE(eng.arranger().refusesSwitch(0.0f));
    const auto stBefore = eng.switcher().state();
    const auto ignoredBefore = bridge.ignored();
    const auto switchSeqBefore = bridge.switchSeq();
    const auto transportSeqBefore = eng.transport().transport().transportSeq();

    // All manual switch ops are rejected without advancing switchSeq, transportSeq, or switcher state.
    REQUIRE(bridge.post(engine::bridge::SwitchMsg {.op = engine::bridge::SwitchOp::Request, .scene = 2, .pattern = 3}));
    REQUIRE(bridge.post(engine::bridge::SwitchMsg {.op = engine::bridge::SwitchOp::RequestAtPassEnd, .scene = 2, .pattern = 4}));
    REQUIRE(bridge.post(engine::bridge::SwitchMsg {.op = engine::bridge::SwitchOp::RequestForScope,
                                                   .scene = 2,
                                                   .pattern = 5,
                                                   .track = 0,
                                                   .scope = model::PatternScope::Track}));
    REQUIRE(bridge.post(engine::bridge::SwitchMsg {.op = engine::bridge::SwitchOp::Queue, .value = 17.0f}));
    for (int i = 0; i < 2; ++i)
        eng.processBlock();

    CHECK(bridge.ignored() == ignoredBefore + 4);
    CHECK(bridge.switchSeq() == switchSeqBefore);
    CHECK(eng.transport().transport().transportSeq() == transportSeqBefore);
    CHECK(eng.switcher().state().scene == stBefore.scene);
    CHECK(eng.switcher().state().pattern == stBefore.pattern);
    CHECK(eng.switcher().state().pendingScene == stBefore.pendingScene);
    CHECK(eng.switcher().state().pendingPattern == stBefore.pendingPattern);

    // Control queue values (< 0, e.g. cancel = -1) still pass.
    REQUIRE(bridge.post(engine::bridge::SwitchMsg {.op = engine::bridge::SwitchOp::Queue, .value = -1.0f}));
    eng.processBlock();
    CHECK(bridge.ignored() == ignoredBefore + 4);
    CHECK(bridge.switchSeq() == switchSeqBefore + 1);

    // Disabling song mode allows manual Request again.
    REQUIRE(bridge.post(engine::bridge::SwitchMsg {.op = engine::bridge::SwitchOp::SongMode, .flag = false}));
    eng.processBlock();
    REQUIRE_FALSE(eng.arranger().refusesSwitch(0.0f));
    REQUIRE(bridge.post(engine::bridge::SwitchMsg {.op = engine::bridge::SwitchOp::Request, .scene = 2, .pattern = 3}));
    eng.processBlock();
    CHECK(bridge.ignored() == ignoredBefore + 4);
    CHECK(eng.switcher().state().scene == 2);
    CHECK(eng.switcher().state().pattern == 3);
    bridge.collect();
}
