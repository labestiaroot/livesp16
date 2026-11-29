// Helpers of the sequencer tests: the step-5/6 stages on the scene tests' drift-free clock — ScenePatternSwitcher →
// Sequencer → a real NoteRouter (no sinks, no mixer) — recording every event the sequencer pushed with its absolute
// frame, and the EngineEvents. Patterns are model::Pattern values built with buildPattern, owned by the rig.
#pragma once

#include "SceneTestUtil.h"
#include "engine/EngineEvent.h"
#include "engine/notes/NoteRouter.h"
#include "engine/seq/PatternData.h"
#include "engine/seq/PerfStage.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "engine/seq/Sequencer.h"
#include "model/Pattern.h"

#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace seqtest
{
using engine::notes::NoteEvent;
using engine::notes::NoteKind;
using engine::notes::NoteSource;

struct Events final : engine::EventSink
{
    std::vector<engine::EngineEvent> events;
    bool pushEvent(const engine::EngineEvent& e) noexcept override
    {
        events.push_back(e);
        return true;
    }
    std::vector<engine::EngineEvent> of(engine::EngineEvent::Kind k) const
    {
        std::vector<engine::EngineEvent> out;
        for (const auto& e : events)
            if (e.kind == k)
                out.push_back(e);
        return out;
    }
};

struct Hit
{
    std::int64_t frame; // absolute
    NoteEvent e;
};

struct Rig
{
    engine::seq::ScenePatternSwitcher sw;
    engine::seq::Sequencer seq;
    scenetest::Clock clock;
    engine::BlockBuffers::Timing timing {};
    scenetest::FakeTransport transport;
    scenetest::FakeMixer mixer;
    scenetest::FakeEvents switchEvents;
    Events events;
    engine::notes::NoteRouter router;
    std::vector<Hit> hits;
    std::vector<const engine::seq::PatternData*> owned;
    engine::seq::PerfStage* perf = nullptr; // the ratchets between the sequencer and the router (null = none)
    std::int64_t lastBlockStart = 0;

    Rig()
    {
        router.prepare();
        seq.prepare(clock.sampleRate);
        seq.setEventSink(&events);
        router.setLiveHitSink(&seq);
    }
    ~Rig()
    {
        for (const auto* p : owned)
            engine::seq::destroyPattern(p);
    }
    Rig(const Rig&) = delete;
    Rig& operator= (const Rig&) = delete;

    void setPattern(int scene, int pattern, const model::Pattern& p)
    {
        const auto* d = engine::seq::buildPattern(p);
        owned.push_back(d);
        seq.install(scene, pattern, d);
        sw.setPatternLength(scene, pattern, p.length);
    }
    // One block: switcher, sequencer, live notes (pushLive before the router runs), ratchets, router.
    void step(const std::vector<engine::notes::LiveNote>& live = {})
    {
        lastBlockStart = clock.block * engine::kBlockFrames;
        timing.preCount = clock.preCount;
        const auto ctx = clock.next();
        sw.process(ctx, timing, transport, mixer, switchEvents);
        seq.collect(ctx, timing, router);
        for (const auto& l : live)
            router.pushLive(l);
        if (perf != nullptr)
            perf->process(ctx, timing, router);
        for (const auto& e : router.pendingEvents()) // the sequencer's, the live notes, then the repeats
            hits.push_back({lastBlockStart + e.frame, e});
        router.process();
        if (perf != nullptr)
            perf->afterRouter(router);
    }
    void run(int blocks)
    {
        for (int i = 0; i < blocks; ++i)
            step();
    }
    void runUntilPpq(double ppq)
    {
        while (clock.ppqAt(clock.block) < ppq)
            step();
    }
    std::vector<Hit> of(NoteKind k, int track = -1) const
    {
        std::vector<Hit> out;
        for (const auto& h : hits)
            if (h.e.kind == k && (track < 0 || h.e.track == track))
                out.push_back(h);
        return out;
    }
};

// A pattern with FULL triggers on `steps` of `track`.
inline model::Pattern pattern(int length, int track, std::initializer_list<int> steps, int velocity = 100)
{
    model::Pattern p;
    p.length = length;
    for (const int s : steps)
    {
        auto& c = p.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(s)];
        c.trig = model::Trig::Full;
        c.velocity = static_cast<std::uint8_t>(velocity);
    }
    return p;
}

// The frame of PPQ q from a start at PPQ 0 (the boundary contract: ⌊q / ppqPerFrame + 1e-6⌋).
inline std::int64_t frameOf(double q, double bpm = 120.0, double rate = 44100.0)
{
    return static_cast<std::int64_t>(q / (bpm / (60.0 * rate)) + 1e-6);
}
} // namespace seqtest
