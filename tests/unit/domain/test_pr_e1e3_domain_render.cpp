// PR-E1E-3 focused regression tests: Render scene BPM, Performer invalidation,
// SceneOps swap/wrap. Compiled Catch2 against production APIs (no source-text inspection).
#include "domain/Performer.h"
#include "domain/Render.h"
#include "domain/SceneOps.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using namespace domain::render;

namespace
{
struct PrBurst
{
    explicit PrBurst(std::int64_t frames)
    {
        buffer = dsp::allocateSampleBuffer(frames, 1, 44100.0);
        float* c = dsp::writableChannel(buffer, 0);
        for (std::int64_t i = 0; i < frames; ++i)
            c[static_cast<std::size_t>(i)] = 0.5f;
    }
    ~PrBurst() { dsp::freeSampleBuffer(buffer); }
    dsp::SampleBuffer* buffer = nullptr;
};

std::unique_ptr<model::Project> prProject()
{
    auto p = model::newProject();
    p->settings.tempo = 120.0;
    auto& pat = p->scenes[0].patterns[0];
    pat.length = 16;
    for (int s = 0; s < 16; s += 4)
        pat.cells[0][static_cast<std::size_t>(s)].trig = model::Trig::Full;
    return p;
}

Rendered prRun(const model::Project& p, const Job& job, const PrBurst& b)
{
    OfflineRender r(p, job, [&](int s, int t) { return (s == 0 && t == 0) ? b.buffer : nullptr; });
    int guard = 0;
    while (r.step(256) && ++guard < 100000)
    {
    }
    REQUIRE(r.done());
    return r.take();
}

bool runSwap(edit::CommandBus& bus, std::unique_ptr<edit::Command> c)
{
    if (!c)
        return false;
    return bus.execute(std::move(c)); // false when the guard refused: the test must hear it
}
} // namespace

TEST_CASE("pr-e1e3 render: Exclusive launchMode uses scene bpm, Layered uses project tempo", "[pr-e1e3][render]")
{
    PrBurst b(2000);
    Job job;
    job.repeats = 1;

    auto slow = prProject();
    slow->settings.tempo = 120.0;
    slow->scenes[0].bus.launchMode = model::LaunchMode::Exclusive;
    slow->scenes[0].bpm = 120.0;
    const auto slowR = prRun(*slow, job, b);
    CHECK(slowR.nominalFrames == 88200);

    auto fast = prProject();
    fast->settings.tempo = 120.0;
    fast->scenes[0].bus.launchMode = model::LaunchMode::Exclusive;
    fast->scenes[0].bpm = 240.0;
    const auto fastR = prRun(*fast, job, b);
    CHECK(fastR.nominalFrames == 44100);
    CHECK(fastR.nominalFrames * 2 == slowR.nominalFrames);

    auto layered = prProject();
    layered->settings.tempo = 120.0;
    layered->scenes[0].bus.launchMode = model::LaunchMode::Layered;
    layered->scenes[0].bpm = 240.0;
    const auto layeredR = prRun(*layered, job, b);
    CHECK(layeredR.nominalFrames == 88200);
}

TEST_CASE("pr-e1e3 render: encodeWav and writeWav reject invalid bitDepth", "[pr-e1e3][render]")
{
    Rendered r;
    r.left = {0.5f, -0.25f};
    r.right = {0.0f, 1.0f};

    for (const auto bad : {8, 12, 0})
    {
        double peakDb = 0.0;
        const auto wav = encodeWav(r, bad, false, peakDb);
        CHECK(wav.empty());
        CHECK(peakDb == Catch::Approx(-120.0));
    }

    const fs::path dir = fs::path(APP_ARTIFACT_DIR) / "domain" / "pr-e1e3-render";
    fs::remove_all(dir);
    fs::create_directories(dir);
    for (const auto bad : {8, 12, 0})
    {
        double peakDb = 0.0;
        const auto file = dir / ("bad_" + std::to_string(bad) + ".wav");
        if (fs::exists(file))
            fs::remove(file);
        CHECK_FALSE(writeWav(file, r, bad, false, peakDb));
        CHECK(peakDb == Catch::Approx(-120.0));
        CHECK_FALSE(fs::exists(file));
    }
    {
        double peakDb = 0.0;
        const auto file = dir / "ok_16.wav";
        REQUIRE(writeWav(file, r, 16, false, peakDb));
        CHECK(fs::exists(file));
    }
    fs::remove_all(dir);
}

TEST_CASE("pr-e1e3 render: fileFor is bounded at n < 1000", "[pr-e1e3][render]")
{
    const fs::path dir = fs::path(APP_ARTIFACT_DIR) / "domain" / "pr-e1e3-filefor";
    fs::remove_all(dir);
    fs::create_directories(dir);
    Job job;
    job.scene = 0;
    job.pattern = 0;

    const auto first = fileFor(dir, "Bounded", job);
    CHECK(first.filename() == "Bounded_01_01_1.wav");
    for (int i = 0; i < 999; ++i)
    {
        const auto f = fileFor(dir, "Bounded", job);
        std::ofstream out(f, std::ios::binary);
        out.put('x');
    }
    const auto capped = fileFor(dir, "Bounded", job);
    CHECK(capped.filename() == "Bounded_01_01_1000.wav");
    fs::remove_all(dir);
}

TEST_CASE("pr-e1e3 performer: SetScopedPatternQuiet emits TrackPattern even when !playing", "[pr-e1e3][performer]")
{
    edit::CommandBus bus;
    domain::Performer perf{bus, nullptr};
    CHECK_FALSE(perf.playing());

    edit::ChangeSet seen;
    int hookCalls = 0;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project&) {
        seen = c;
        ++hookCalls;
    });

    perf.requestScopedPattern(model::PatternScope::Track, 2, 5, 7);
    CHECK(bus.project().scenes[2].trackPatterns[5] == 7);
    REQUIRE(hookCalls == 1);
    CHECK(seen.touches(edit::Structure::TrackPattern));
    bool found = false;
    for (const auto& s : seen.structural())
    {
        if (s.kind == edit::Structure::TrackPattern &&
            s.scope == base::Scope::ofTrack(base::SceneIndex{2}, base::TrackIndex{5}))
            found = true;
    }
    CHECK(found);
}

TEST_CASE("pr-e1e3 performer: stripLeds returns 0 when p < 0", "[pr-e1e3][performer]")
{
    edit::CommandBus bus;
    domain::Performer perf{bus, nullptr};
    CHECK(perf.stripPosition() == -1);
    CHECK(perf.stripLeds() == 0); // dark while nothing is shown, whatever the mode
    perf.nextStripMode();
    CHECK(perf.stripPosition() == -1);
    CHECK(perf.stripLeds() == 0);
    perf.nextStripMode();
    CHECK(perf.stripLeds() == 0);

    // Contrast: touched at the centre the ladder lights (segment 4: LEDs 0..4, (2 << 4) - 1), so the 0s
    // above are the p < 0 guard, not an always-dark strip.
    perf.strip(64, true);
    CHECK(perf.stripPosition() == 64);
    CHECK(perf.stripLeds() == 31);
    perf.strip(0, false);
    CHECK(perf.stripPosition() == -1);
    CHECK(perf.stripLeds() == 0);
}

TEST_CASE("pr-e1e3 sceneops: swapScenes sanitizes sidechains and remaps AFS with undo/redo", "[pr-e1e3][sceneops]")
{
    auto p = model::newProject();
    p->scenes[2].name = "AAA";
    p->scenes[2].tracks[0].volume = 11;
    p->scenes[5].name = "BBB";
    p->scenes[5].tracks[0].volume = 22;

    model::SidechainSource invalidTrack;
    invalidTrack.kind = model::BusKind::Track;
    invalidTrack.index = 99;
    invalidTrack.tap = model::SidechainTap::PostFader;
    invalidTrack.rack = -1;
    p->scenes[2].tracks[0].chainSlot(0).sidechain = invalidTrack;

    model::SidechainSource selfRef;
    selfRef.kind = model::BusKind::Track;
    selfRef.index = 3;
    selfRef.tap = model::SidechainTap::PostFader;
    selfRef.rack = -1;
    p->scenes[5].tracks[3].chainSlot(0).sidechain = selfRef;

    model::SidechainSource invalidSend;
    invalidSend.kind = model::BusKind::Send;
    invalidSend.index = 5;
    invalidSend.tap = model::SidechainTap::PostFader;
    invalidSend.rack = -1;
    p->scenes[2].bus.chainSlot(0).sidechain = invalidSend;

    // Keys rack 5 — the swap lands this scene ON rack 5, so the key becomes a self-cycle and must be dropped.
    model::SidechainSource selfCycle;
    selfCycle.kind = model::BusKind::Rack;
    selfCycle.index = 5;
    selfCycle.tap = model::SidechainTap::PostFader;
    selfCycle.rack = -1;
    p->scenes[2].bus.chainSlot(1).sidechain = selfCycle;

    // Keys rack 7 from the scene that lands on rack 2 — a real cross-rack key that must survive the swap.
    model::SidechainSource validKey;
    validKey.kind = model::BusKind::Rack;
    validKey.index = 7;
    validKey.tap = model::SidechainTap::PostFader;
    validKey.rack = -1;
    p->scenes[5].bus.chainSlot(1).sidechain = validKey;

    p->settings.afs.enabled = true;
    p->settings.afs.routeMode = model::AfsRouteMode::Pre;
    p->settings.afs.sendMode = 0;
    p->settings.afs.sendTrack = -1;
    p->settings.afs.targetKind = model::AfsTargetKind::Rack;
    p->settings.afs.targetRack = 2;

    edit::CommandBus bus(std::move(p));
    const auto original = std::make_unique<model::Project>(bus.project());

    auto cmd = domain::scenes::swapScenes(bus.project(), 2, 5);
    REQUIRE(cmd);
    REQUIRE(runSwap(bus, std::move(cmd)));

    CHECK(bus.project().scenes[2].name == "BBB");
    CHECK(bus.project().scenes[5].name == "AAA");
    CHECK(bus.project().scenes[5].tracks[0].chainSlot(0).sidechain == model::SidechainSource{});
    CHECK(bus.project().scenes[2].tracks[3].chainSlot(0).sidechain == model::SidechainSource{});
    // The old rack 2 landed on rack 5: its invalid send index and its self-cycle key are cleared there,
    // and the valid cross-rack key that travelled with the old rack 5 survives on rack 2.
    CHECK(bus.project().scenes[5].bus.chainSlot(0).sidechain == model::SidechainSource{});
    CHECK(bus.project().scenes[5].bus.chainSlot(1).sidechain == model::SidechainSource{});
    CHECK(bus.project().scenes[2].bus.chainSlot(1).sidechain == validKey);
    CHECK(bus.project().settings.afs.targetRack == 5);

    REQUIRE(bus.undo());
    CHECK(bus.project() == *original);
    REQUIRE(bus.redo());
    CHECK(bus.project().scenes[2].name == "BBB");
    CHECK(bus.project().settings.afs.targetRack == 5);
    CHECK(bus.project().scenes[5].tracks[0].chainSlot(0).sidechain == model::SidechainSource{});
    CHECK(bus.project().scenes[5].bus.chainSlot(1).sidechain == model::SidechainSource{});
    CHECK(bus.project().scenes[2].bus.chainSlot(1).sidechain == validKey);
}

TEST_CASE("pr-e1e3 sceneops: pasteSteps wraps for non-power-of-two length 12", "[pr-e1e3][sceneops]")
{
    auto p = model::newProject();
    auto& src = p->scenes[0].patterns[0];
    src.length = 16;
    for (const auto s : {0, 1, 2})
        src.cells[0][static_cast<std::size_t>(s)].trig = model::Trig::Full;
    p->scenes[0].patterns[1].length = 12;

    edit::CommandBus bus(std::move(p));
    domain::scenes::Clipboard clip;
    REQUIRE(clip.copySteps(bus.project(), 0, 0, 0, 0, 3));
    REQUIRE(runSwap(bus, clip.pasteSteps(bus.project(), 0, 1, 0, 10)));

    const auto& dst = bus.project().scenes[0].patterns[1];
    CHECK(dst.cells[0][10].trig == model::Trig::Full);
    CHECK(dst.cells[0][11].trig == model::Trig::Full);
    CHECK(dst.cells[0][0].trig == model::Trig::Full);
    CHECK(dst.cells[0][1].empty());
    CHECK(dst.cells[0][2].empty());
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[0].patterns[1].cells[0][10].empty());
}
