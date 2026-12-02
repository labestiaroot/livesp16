// PLUGIN track instruments in the engine (engine/sources/InstrumentSource.h, plan §5.2 / §10.2): installed per
// (scene, track) through the bridge, taking the track's notes only while the track is PLUGIN, rendering into the
// track, the release tail after a type change, the fade of the outgoing scene's instrument at a scene switch, and the
// retirement of a replaced instrument (≥ 2 blocks, freed by collect, never on the audio thread).
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/sources/InstrumentSource.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <memory>
#include <vector>

using engine::Engine;
using engine::bridge::EngineBridge;
using engine::bridge::InstallKind;

namespace
{
// A test instrument: a constant level while a note is held, then `tailBlocks` blocks of half that level.
class MockInstrument final : public engine::sources::InstrumentSource
{
public:
    explicit MockInstrument(float level, int* destroyed = nullptr) : level_(level), destroyed_(destroyed) {}
    ~MockInstrument() override
    {
        if (destroyed_ != nullptr)
            ++*destroyed_;
    }
    void push(const engine::notes::NoteEvent& e) noexcept override
    {
        if (e.kind == engine::notes::NoteKind::On)
        {
            ++ons;
            held = true;
            lastKey = e.key;
            noteId = e.noteId;
        }
        else if (e.kind == engine::notes::NoteKind::Off && e.noteId == noteId)
        {
            ++offs;
            release();
        }
    }
    void allNotesOff(int) noexcept override
    {
        ++allOffs;
        if (held)
            release();
    }
    bool render(const engine::BlockContext& ctx, float* l, float* r) noexcept override
    {
        ++renders;
        lastBpm = ctx.bpm;
        if (! held && tail_ == 0)
            return false;
        const float v = held ? level_ : 0.5f * level_;
        for (int i = 0; i < engine::kBlockFrames; ++i)
            l[i] = r[i] = v;
        if (! held)
            --tail_;
        return true;
    }
    bool sounding() const noexcept override { return held || tail_ > 0; }
    void drop(const engine::BlockContext&) noexcept override
    {
        ++drops;
        held = false;
        tail_ = 0;
    }

    int drops = 0;
    int ons = 0, offs = 0, allOffs = 0, renders = 0, lastKey = -1, tailBlocks = 4;
    std::int32_t noteId = 0;
    bool held = false;
    double lastBpm = 0.0;

private:
    void release() noexcept
    {
        held = false;
        tail_ = tailBlocks;
    }
    float level_;
    int tail_ = 0;
    int* destroyed_;
};

void destroyMock(const void* p) noexcept { delete static_cast<const MockInstrument*>(p); }

struct Rig
{
    std::unique_ptr<Engine> e = std::make_unique<Engine>();
    std::unique_ptr<EngineBridge> bridge;
    std::vector<float> l = std::vector<float>(engine::kBlockFrames), r = std::vector<float>(engine::kBlockFrames);

    Rig()
    {
        e->prepare(engine::EngineConfig {});
        bridge = std::make_unique<EngineBridge>(*e);
    }
    // One block; the peak of MAIN L.
    float block()
    {
        std::array<float*, Engine::kOutputs> out {};
        out[0] = l.data();
        out[1] = r.data();
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        {
            base::rt::ScopedRealtimeThread rt;
            e->process(io);
        }
        float p = 0.0f;
        for (float v : l)
            p = std::max(p, std::fabs(v));
        return p;
    }
    void plugin(int track)
    {
        e->router().setTrackParam(0, track, engine::notes::TrackField::Type,
                                  static_cast<float>(model::TrackType::Plugin));
    }
    void note(int track, int velocity, int key = 60)
    {
        engine::notes::LiveNote n;
        n.track = static_cast<std::uint8_t>(track);
        n.velocity = static_cast<std::uint8_t>(velocity);
        n.key = static_cast<std::uint8_t>(key);
        REQUIRE(bridge->postNote(n));
    }
};
} // namespace

TEST_CASE("instrument: a PLUGIN track's instrument takes its notes and renders into the track", "[engine][plugin]")
{
    Rig rig;
    int destroyed = 0;
    auto* inst = new MockInstrument(0.25f, &destroyed);
    REQUIRE(rig.bridge->installRaw(InstallKind::Instrument, 0, 3, inst, &destroyMock));
    rig.block();
    CHECK(rig.e->instrument(0, 3) == inst);
    CHECK(rig.e->sources().instrument(3) == inst);

    // Not a PLUGIN track yet: the notes go elsewhere and the instrument is not rendered.
    rig.note(3, 100);
    CHECK(rig.block() == 0.0f);
    CHECK(inst->ons == 0);
    CHECK(inst->renders == 0);
    rig.note(3, 0);
    rig.block();

    rig.plugin(3);
    rig.note(3, 100, 64);
    rig.block();
    CHECK(inst->ons == 1);
    CHECK(inst->lastKey == 64);
    CHECK(inst->lastBpm > 0.0);
    CHECK(rig.block() > 0.01f);
    CHECK((rig.e->buffers().activeTracks & (1u << 3)) != 0);

    // A type change: all notes off, the release tail still renders, then the track is silent.
    rig.e->router().setTrackParam(0, 3, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Sample));
    rig.block();
    CHECK(inst->allOffs >= 1);
    CHECK_FALSE(inst->held);
    for (int k = 0; k < 8; ++k)
        rig.block();
    CHECK_FALSE(rig.e->sources().sounding(3));
    CHECK(rig.block() == 0.0f);
    const int renders = inst->renders;
    rig.block();
    CHECK(inst->renders == renders); // idle and not PLUGIN: no render call at all

    rig.bridge.reset(); // engine stopped: the bridge frees what it holds
    CHECK(destroyed == 1);
    CHECK(rig.e->instrument(0, 3) == nullptr);
}

TEST_CASE("instrument: a replaced instrument is retired, freed by collect ≥ 2 blocks later", "[engine][plugin]")
{
    Rig rig;
    int destroyed = 0;
    rig.plugin(0);
    auto* a = new MockInstrument(0.25f, &destroyed);
    auto* b = new MockInstrument(0.5f, &destroyed);
    REQUIRE(rig.bridge->installRaw(InstallKind::Instrument, 0, 0, a, &destroyMock));
    rig.note(0, 100);
    rig.block();
    CHECK(a->held);
    REQUIRE(rig.bridge->installRaw(InstallKind::Instrument, 0, 0, b, &destroyMock));
    rig.block();
    CHECK(rig.e->sources().instrument(0) == b);
    CHECK(rig.e->sources().fadingInstruments(0) == 0); // retired at once: it may not render again
    CHECK(rig.bridge->collect() == 0);                // the grace period
    rig.block();
    rig.block();
    CHECK(rig.bridge->collect() == 1);
    CHECK(destroyed == 1);

    // Invalid targets are retired, not installed.
    REQUIRE(rig.bridge->installRaw(InstallKind::Instrument, 0, 200, new MockInstrument(1.0f, &destroyed), &destroyMock));
    for (int k = 0; k < 3; ++k)
        rig.block();
    rig.bridge->collect();
    CHECK(destroyed == 2);
}

TEST_CASE("instrument: at a scene switch the outgoing scene's instrument fades instead of choking",
          "[engine][plugin][scene]")
{
    Rig rig;
    rig.plugin(0);
    rig.e->router().setTrackParam(1, 0, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Plugin));
    auto* a = new MockInstrument(0.25f);
    auto* b = new MockInstrument(0.5f);
    a->tailBlocks = 6;
    REQUIRE(rig.bridge->installRaw(InstallKind::Instrument, 0, 0, a, &destroyMock));
    REQUIRE(rig.bridge->installRaw(InstallKind::Instrument, 1, 0, b, &destroyMock));
    rig.note(0, 100);
    rig.block();
    CHECK(rig.e->sources().instrument(0) == a);
    CHECK(a->held);

    REQUIRE(rig.bridge->post(engine::bridge::SwitchMsg {engine::bridge::SwitchOp::Request, 1, 0}));
    for (int k = 0; k < 4 && rig.e->currentScene() != 1; ++k)
        rig.block();
    REQUIRE(rig.e->currentScene() == 1);
    CHECK(rig.e->sources().instrument(0) == b);
    CHECK(a->allOffs == 1);
    CHECK_FALSE(a->held);
    CHECK(rig.e->sources().fadingInstruments(0) == 1);
    CHECK(rig.block() > 0.0f); // the tail of `a` still sounds
    for (int k = 0; k < 8; ++k)
        rig.block();
    CHECK(rig.e->sources().fadingInstruments(0) == 0);
    CHECK(rig.block() == 0.0f);

    // Back to scene 1 with a note on `b`, then replace scene 1's `a` slot: removed from the fades too.
    rig.note(0, 100);
    rig.block();
    CHECK(b->held);
    CHECK(a->ons == 1);
}

TEST_CASE("instrument: a fade pushed out by newer ones is told it is dropped", "[engine][plugin][scene]")
{
    Rig rig;
    rig.plugin(0);
    std::array<MockInstrument*, 4> inst{};
    for (int s = 0; s < 4; ++s)
    {
        rig.e->router().setTrackParam(s, 0, engine::notes::TrackField::Type,
                                      static_cast<float>(model::TrackType::Plugin));
        inst[static_cast<std::size_t>(s)] = new MockInstrument(0.25f);
        inst[static_cast<std::size_t>(s)]->tailBlocks = 1000; // still ringing at every switch below
        REQUIRE(rig.bridge->installRaw(InstallKind::Instrument, s, 0, inst[static_cast<std::size_t>(s)], &destroyMock));
    }
    for (int s = 0; s < 4; ++s)
    {
        if (s > 0)
        {
            REQUIRE(rig.bridge->post(
                engine::bridge::SwitchMsg{engine::bridge::SwitchOp::Request, static_cast<std::uint8_t>(s), 0}));
            for (int k = 0; k < 4 && rig.e->currentScene() != s; ++k)
                rig.block();
            REQUIRE(rig.e->currentScene() == s);
        }
        rig.note(0, 100);
        rig.block();
        REQUIRE(inst[static_cast<std::size_t>(s)]->held);
    }
    // Scenes 1 and 2 still fade; scene 0's instrument, pushed out by the third switch, was told and renders no more.
    CHECK(rig.e->sources().fadingInstruments(0) == 2);
    CHECK(inst[0]->drops == 1);
    CHECK(inst[1]->drops == 0);
    CHECK(inst[2]->drops == 0);
    CHECK(inst[3]->drops == 0);
    const int renders = inst[0]->renders;
    for (int k = 0; k < 4; ++k)
        rig.block();
    CHECK(inst[0]->renders == renders);
}
