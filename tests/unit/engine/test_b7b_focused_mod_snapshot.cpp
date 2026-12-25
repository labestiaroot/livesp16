// Focused modulation snapshot (engine::mod::FocusedModFeed, mirrored by viewmodel::FocusedModSnapshot): the
// viewmodel contract, ModMatrix::fillFocusedSnapshot across track/rack/FX scopes, TrackModSink::liveValue01, and
// the EngineBridge/Engine::publishFeed end-to-end path. All assertions execute the real stage code.
#include "FxBankTestUtil.h"
#include "NoteRig.h"

#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/bridge/EngineMsg.h"
#include "engine/mod/FocusedModFeed.h"
#include "engine/mod/LfoStage.h"
#include "engine/mod/ModMatrix.h"
#include "engine/voice/GlobalVoicePool.h"
#include "viewmodel/FeedsView.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <thread>
#include <type_traits>
#include <vector>

using engine::Engine;
using engine::bridge::ControlId;
using engine::bridge::EngineBridge;
using engine::fxbank::FxSlotBank;
using engine::mod::ModKind;
using engine::mod::ModMatrix;
using engine::mod::ModSource;
using engine::mod::ModValue;
using engine::mod::TrackModSink;
using params::ParamId;

static_assert(std::is_trivially_copyable_v<engine::mod::FocusedModFeed>);
static_assert(std::is_standard_layout_v<engine::mod::FocusedModFeed>);
static_assert(sizeof(engine::mod::FocusedModFeed) <= 128);
static_assert(std::is_trivially_copyable_v<viewmodel::FocusedModSnapshot>);
static_assert(std::is_standard_layout_v<viewmodel::FocusedModSnapshot>);
static_assert(sizeof(viewmodel::FocusedModSnapshot) <= 128);
static_assert(sizeof(engine::mod::FocusedModFeed) == sizeof(viewmodel::FocusedModSnapshot));
static_assert(std::is_trivially_copyable_v<engine::bridge::EngineMsg>);
static_assert(sizeof(engine::bridge::EngineMsg) <= 32);
static_assert(offsetof(engine::mod::FocusedModFeed, rack) == offsetof(viewmodel::FocusedModSnapshot, rack));
static_assert(offsetof(engine::mod::FocusedModFeed, track) == offsetof(viewmodel::FocusedModSnapshot, track));
static_assert(offsetof(engine::mod::FocusedModFeed, valid) == offsetof(viewmodel::FocusedModSnapshot, valid));
static_assert(offsetof(engine::mod::FocusedModFeed, fxMask) == offsetof(viewmodel::FocusedModSnapshot, fxMask));
static_assert(offsetof(engine::mod::FocusedModFeed, trackMask) == offsetof(viewmodel::FocusedModSnapshot, trackMask));
static_assert(offsetof(engine::mod::FocusedModFeed, rackMask) == offsetof(viewmodel::FocusedModSnapshot, rackMask));
static_assert(offsetof(engine::mod::FocusedModFeed, pad_) == offsetof(viewmodel::FocusedModSnapshot, pad_));
static_assert(offsetof(engine::mod::FocusedModFeed, fxSlot) == offsetof(viewmodel::FocusedModSnapshot, fxSlot));
static_assert(offsetof(engine::mod::FocusedModFeed, trackVal01) == offsetof(viewmodel::FocusedModSnapshot, trackVal01));
static_assert(offsetof(engine::mod::FocusedModFeed, rackVal01) == offsetof(viewmodel::FocusedModSnapshot, rackVal01));
static_assert(offsetof(engine::mod::FocusedModFeed, fxVal01) == offsetof(viewmodel::FocusedModSnapshot, fxVal01));
static_assert(static_cast<int>(engine::mod::ModTickSlot::Level) == static_cast<int>(viewmodel::ModTickSlot::Level));
static_assert(static_cast<int>(engine::mod::ModTickSlot::Pan) == static_cast<int>(viewmodel::ModTickSlot::Pan));
static_assert(static_cast<int>(engine::mod::ModTickSlot::SendA) == static_cast<int>(viewmodel::ModTickSlot::SendA));
static_assert(static_cast<int>(engine::mod::ModTickSlot::SendB) == static_cast<int>(viewmodel::ModTickSlot::SendB));
static_assert(static_cast<int>(engine::mod::ModTickSlot::Pitch) == static_cast<int>(viewmodel::ModTickSlot::Pitch));
static_assert(static_cast<int>(engine::mod::ModTickSlot::FilterCutoff) ==
              static_cast<int>(viewmodel::ModTickSlot::FilterCutoff));
static_assert(static_cast<int>(engine::mod::ModTickSlot::FilterReso) ==
              static_cast<int>(viewmodel::ModTickSlot::FilterReso));
static_assert(static_cast<int>(engine::mod::ModTickSlot::AmpAttack) ==
              static_cast<int>(viewmodel::ModTickSlot::AmpAttack));
static_assert(static_cast<int>(engine::mod::ModTickSlot::AmpHold) == static_cast<int>(viewmodel::ModTickSlot::AmpHold));
static_assert(static_cast<int>(engine::mod::ModTickSlot::AmpDecay) ==
              static_cast<int>(viewmodel::ModTickSlot::AmpDecay));
static_assert(static_cast<int>(engine::mod::ModTickSlot::AmpSustain) ==
              static_cast<int>(viewmodel::ModTickSlot::AmpSustain));
static_assert(static_cast<int>(engine::mod::ModTickSlot::AmpRelease) ==
              static_cast<int>(viewmodel::ModTickSlot::AmpRelease));
static_assert(static_cast<int>(engine::mod::ModTickSlot::SampleStart) ==
              static_cast<int>(viewmodel::ModTickSlot::SampleStart));
static_assert(static_cast<int>(engine::mod::ModTickSlot::SampleEnd) ==
              static_cast<int>(viewmodel::ModTickSlot::SampleEnd));
static_assert(static_cast<int>(engine::mod::ModTickSlot::Slice) == static_cast<int>(viewmodel::ModTickSlot::Slice));
static_assert(static_cast<int>(engine::mod::ModTickSlot::StepProb) ==
              static_cast<int>(viewmodel::ModTickSlot::StepProb));
static_assert(static_cast<int>(engine::mod::ModTickSlot::StepMute) ==
              static_cast<int>(viewmodel::ModTickSlot::StepMute));
static_assert(static_cast<int>(engine::mod::ModTickSlot::AmpVelocity) ==
              static_cast<int>(viewmodel::ModTickSlot::AmpVelocity));
static_assert(static_cast<int>(engine::mod::ModTickSlot::Count) == static_cast<int>(viewmodel::ModTickSlot::Count));
static_assert(engine::mod::kModTickTrackSlots == viewmodel::kModTickTrackSlots);
static_assert(static_cast<int>(engine::mod::RackModTickSlot::Volume) ==
              static_cast<int>(viewmodel::RackModTickSlot::Volume));
static_assert(static_cast<int>(engine::mod::RackModTickSlot::Pan) == static_cast<int>(viewmodel::RackModTickSlot::Pan));
static_assert(static_cast<int>(engine::mod::RackModTickSlot::SendA) ==
              static_cast<int>(viewmodel::RackModTickSlot::SendA));
static_assert(static_cast<int>(engine::mod::RackModTickSlot::SendB) ==
              static_cast<int>(viewmodel::RackModTickSlot::SendB));
static_assert(static_cast<int>(engine::mod::RackModTickSlot::Count) ==
              static_cast<int>(viewmodel::RackModTickSlot::Count));

namespace
{
bool near(float a, float b) noexcept
{
    return std::fabs(a - b) < 1e-6f;
}

ModValue offsetValue(float offset) noexcept
{
    ModValue v{};
    v.offset01 = offset;
    return v;
}

bool live01(const engine::mod::ParamStateSink& sink, int rack, int track, ParamId dest, const ModValue& v,
            float& out01) noexcept
{
    out01 = -123.0f;
    return sink.liveValue01(rack, track, dest, v, out01);
}

void runBlocks(Engine& e, int blocks)
{
    std::vector<float> left(static_cast<std::size_t>(engine::kBlockFrames), 0.0f);
    std::vector<float> right(static_cast<std::size_t>(engine::kBlockFrames), 0.0f);
    std::vector<std::vector<float>> bufs(static_cast<std::size_t>(Engine::kOutputs),
                                         std::vector<float>(static_cast<std::size_t>(engine::kBlockFrames), 0.0f));
    std::array<float*, Engine::kOutputs> out{};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    const std::array<const float*, 2> in{left.data(), right.data()};
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    }
}

int gainType(const FxSlotBank& bank, ::fx::SlotKind kind) noexcept
{
    return ::fx::typeIndexOf(bank.types(kind), "gainTest");
}

struct CountingSink final : engine::mod::ParamStateSink
{
    int modulateCalls = 0;
    int releaseCalls = 0;

    bool modulate(int, ParamId, const ModValue&) noexcept override
    {
        ++modulateCalls;
        return true;
    }
    void release(int, ParamId) noexcept override { ++releaseCalls; }
};

struct StubSink final : engine::mod::ParamStateSink
{
    bool liveOk = true;
    float liveValue = 0.0f;
    int modulateCalls = 0;
    int releaseCalls = 0;

    bool modulate(int, ParamId, const ModValue&) noexcept override
    {
        ++modulateCalls;
        return true;
    }
    void release(int, ParamId) noexcept override { ++releaseCalls; }
    bool liveValue01(int, int, ParamId, const ModValue&, float& out01) const noexcept override
    {
        if (! liveOk)
            return false;
        out01 = liveValue;
        return true;
    }
};
} // namespace

TEST_CASE("b7b.mod: FocusedModSnapshot viewmodel contract and accessor bounds", "[b7b]")
{
    CHECK(viewmodel::kFocusedModView == "mod.focused");

    viewmodel::FocusedModSnapshot snap{};
    CHECK(snap.valid == 0);
    CHECK(snap.fxSlot == 0xFFFFu);
    snap.rack = 2;
    snap.track = 3;
    snap.fxSlot = 9;
    snap.trackMask = 0xFFFFFFFFu;
    snap.rackMask = 0x0Fu;
    snap.fxMask = 0x3Fu;
    snap.trackVal01[static_cast<std::size_t>(viewmodel::ModTickSlot::Level)] = 0.125f;
    snap.trackVal01[static_cast<std::size_t>(viewmodel::ModTickSlot::Pan)] = 0.25f;
    snap.trackVal01[static_cast<std::size_t>(viewmodel::ModTickSlot::StepProb)] = 0.625f;
    snap.trackVal01[static_cast<std::size_t>(viewmodel::ModTickSlot::AmpVelocity)] = 0.875f;
    snap.rackVal01[static_cast<std::size_t>(viewmodel::RackModTickSlot::Volume)] = 0.375f;
    snap.rackVal01[static_cast<std::size_t>(viewmodel::RackModTickSlot::SendA)] = 0.625f;
    snap.fxVal01[0] = 0.125f;
    snap.fxVal01[5] = 0.875f;

    // valid == 0 forces every accessor inactive even with all mask bits set.
    CHECK_FALSE(snap.trackActive(viewmodel::ModTickSlot::Level));
    CHECK_FALSE(snap.trackActive(viewmodel::ModTickSlot::Pan));
    CHECK_FALSE(snap.trackActive(viewmodel::ModTickSlot::StepProb));
    CHECK_FALSE(snap.rackActive(viewmodel::RackModTickSlot::Volume));
    CHECK_FALSE(snap.rackActive(viewmodel::RackModTickSlot::SendA));
    CHECK_FALSE(snap.fxKnobActive(0));
    CHECK_FALSE(snap.fxKnobActive(5));

    snap.valid = 1;
    CHECK(snap.trackActive(viewmodel::ModTickSlot::Level));
    CHECK(near(snap.trackValue(viewmodel::ModTickSlot::Level), 0.125f));
    CHECK(snap.trackActive(viewmodel::ModTickSlot::Pan));
    CHECK(near(snap.trackValue(viewmodel::ModTickSlot::Pan), 0.25f));
    CHECK(snap.trackActive(viewmodel::ModTickSlot::StepProb));
    CHECK(near(snap.trackValue(viewmodel::ModTickSlot::StepProb), 0.625f));
    CHECK(snap.trackActive(viewmodel::ModTickSlot::AmpVelocity));
    CHECK(near(snap.trackValue(viewmodel::ModTickSlot::AmpVelocity), 0.875f));
    CHECK(snap.rackActive(viewmodel::RackModTickSlot::Volume));
    CHECK(near(snap.rackValue(viewmodel::RackModTickSlot::Volume), 0.375f));
    CHECK(snap.rackActive(viewmodel::RackModTickSlot::SendA));
    CHECK(near(snap.rackValue(viewmodel::RackModTickSlot::SendA), 0.625f));
    CHECK(snap.fxKnobActive(0));
    CHECK(near(snap.fxKnobValue(0), 0.125f));
    CHECK(snap.fxKnobActive(5));
    CHECK(near(snap.fxKnobValue(5), 0.875f));

    CHECK_FALSE(snap.trackActive(viewmodel::ModTickSlot::Count));
    CHECK(snap.trackValue(viewmodel::ModTickSlot::Count) == 0.0f);
    const auto tick255 = static_cast<viewmodel::ModTickSlot>(255);
    CHECK_FALSE(snap.trackActive(tick255));
    CHECK(snap.trackValue(tick255) == 0.0f);
    CHECK_FALSE(snap.rackActive(viewmodel::RackModTickSlot::Count));
    CHECK(snap.rackValue(viewmodel::RackModTickSlot::Count) == 0.0f);
    const auto rack255 = static_cast<viewmodel::RackModTickSlot>(255);
    CHECK_FALSE(snap.rackActive(rack255));
    CHECK(snap.rackValue(rack255) == 0.0f);
    CHECK_FALSE(snap.fxKnobActive(-1));
    CHECK(snap.fxKnobValue(-1) == 0.0f);
    CHECK_FALSE(snap.fxKnobActive(6));
    CHECK(snap.fxKnobValue(6) == 0.0f);
}

TEST_CASE("b7b.mod: ModMatrix::fillFocusedSnapshot idle early-out, slot bounds, clamping, and cleared-slot skip",
          "[b7b]")
{
    FxSlotBank bank;
    banktest::build(bank);
    CountingSink sink;

    {
        ModMatrix matrix;
        matrix.prepare();
        engine::mod::FocusedModFeed out{};
        out.rack = 99;
        out.track = 88;
        out.valid = 7;
        out.fxMask = 0xFF;
        out.trackMask = 0xFFFFFFFFu;
        out.rackMask = 0xFF;
        out.pad_ = 0xEE;
        out.fxSlot = 123;
        out.trackVal01.fill(9.0f);
        out.rackVal01.fill(8.0f);
        out.fxVal01.fill(7.0f);
        {
            base::rt::ScopedRealtimeThread rt;
            matrix.fillFocusedSnapshot(2, 3, sink, bank, -1, out);
        }
        CHECK(out.rack == 2);
        CHECK(out.track == 3);
        CHECK(out.valid == 1);
        CHECK(out.fxMask == 0);
        CHECK(out.trackMask == 0u);
        CHECK(out.rackMask == 0);
        CHECK(out.pad_ == 0);
        CHECK(out.fxSlot == 0xFFFFu);
        for (const float v : out.trackVal01)
            CHECK(v == 0.0f);
        for (const float v : out.rackVal01)
            CHECK(v == 0.0f);
        for (const float v : out.fxVal01)
            CHECK(v == 0.0f);

        {
            base::rt::ScopedRealtimeThread rt;
            matrix.fillFocusedSnapshot(-1, -1, sink, bank, -1, out);
        }
        CHECK(out.rack == 15);
        CHECK(out.track == 15);
        CHECK(out.fxSlot == 0xFFFFu);
        {
            base::rt::ScopedRealtimeThread rt;
            matrix.fillFocusedSnapshot(19, 16, sink, bank, -1, out);
        }
        CHECK(out.rack == 3);
        CHECK(out.track == 0);
        {
            base::rt::ScopedRealtimeThread rt;
            matrix.fillFocusedSnapshot(16, -2, sink, bank, engine::fxbank::kFxSlots, out);
        }
        CHECK(out.rack == 0);
        CHECK(out.track == 14);
        CHECK(out.fxSlot == 0xFFFFu);
        {
            base::rt::ScopedRealtimeThread rt;
            matrix.fillFocusedSnapshot(0, 0, sink, bank, 0, out);
        }
        CHECK(out.fxSlot == 0);
        {
            base::rt::ScopedRealtimeThread rt;
            matrix.fillFocusedSnapshot(0, 0, sink, bank, engine::fxbank::kFxSlots - 1, out);
        }
        CHECK(out.fxSlot == static_cast<std::uint16_t>(engine::fxbank::kFxSlots - 1));
    }

    {
        // The base ParamStateSink::liveValue01 default applies the ModValue to a 0.5 base.
        float live = -123.0f;
        CHECK(sink.liveValue01(9, -4, ParamId::MidiNote, offsetValue(0.25f), live));
        CHECK(near(live, 0.75f));
        ModValue ovr{};
        ovr.offset01 = 0.1f;
        ovr.override01 = 0.3f;
        ovr.hasOverride = true;
        CHECK(sink.liveValue01(0, 0, ParamId::TrackVolume, ovr, live));
        CHECK(near(live, 0.4f));
        CHECK(sink.liveValue01(0, 0, ParamId::TrackVolume, offsetValue(2.0f), live));
        CHECK(near(live, 1.0f));
        CHECK(sink.liveValue01(0, 0, ParamId::TrackVolume, offsetValue(-2.0f), live));
        CHECK(near(live, 0.0f));
    }

    {
        ModMatrix matrix;
        matrix.prepare();
        REQUIRE(matrix.set(1, ParamId::MidiNote, ModSource::Lfo, ModKind::Offset, 0.3f));
        CHECK(matrix.modulated(1, ParamId::MidiNote));
        engine::mod::FocusedModFeed out{};
        {
            base::rt::ScopedRealtimeThread rt;
            matrix.fillFocusedSnapshot(0, 1, sink, bank, -1, out);
        }
        CHECK(out.trackMask == 0u);
        CHECK(out.rackMask == 0);
        CHECK(out.fxMask == 0);
    }

    {
        ModMatrix matrix;
        matrix.prepare();
        REQUIRE(matrix.set(2, ParamId::TrackVolume, ModSource::Lfo, ModKind::Offset, 0.25f));
        matrix.clear(2, ParamId::TrackVolume, ModSource::Lfo);
        engine::mod::FocusedModFeed out{};
        {
            base::rt::ScopedRealtimeThread rt;
            matrix.fillFocusedSnapshot(0, 2, sink, bank, -1, out);
            matrix.applyBlock(bank, sink);
        }
        CHECK(out.trackMask == 0u);
        CHECK(sink.modulateCalls == 0);
        CHECK(sink.releaseCalls == 0);
        CHECK(matrix.activeDestinations(2) == 0);
    }

    {
        ModMatrix matrix;
        matrix.prepare();
        REQUIRE(matrix.set(4, ParamId::TrackVolume, ModSource::Lfo, ModKind::Offset, 0.25f));
        {
            base::rt::ScopedRealtimeThread rt;
            matrix.applyBlock(bank, sink);
        }
        CHECK(sink.modulateCalls == 1);
        CHECK(matrix.modulated(4, ParamId::TrackVolume));
        matrix.clear(4, ParamId::TrackVolume, ModSource::Lfo);
        {
            base::rt::ScopedRealtimeThread rt;
            matrix.applyBlock(bank, sink);
        }
        CHECK(sink.releaseCalls == 1);
        CHECK_FALSE(matrix.modulated(4, ParamId::TrackVolume));
        CHECK(matrix.activeDestinations(4) == 0);
        engine::mod::FocusedModFeed out{};
        {
            base::rt::ScopedRealtimeThread rt;
            matrix.fillFocusedSnapshot(0, 4, sink, bank, -1, out);
            matrix.applyBlock(bank, sink);
        }
        CHECK(out.trackMask == 0u);
        CHECK(sink.modulateCalls == 1);
        CHECK(sink.releaseCalls == 1);
    }

    {
        ModMatrix matrix;
        matrix.prepare();
        StubSink stub;
        REQUIRE(matrix.set(3, ParamId::TrackVolume, ModSource::Lfo, ModKind::Offset, 0.25f));
        REQUIRE(matrix.set(3, ParamId::RackVolume, ModSource::Lfo, ModKind::Offset, 0.25f));
        engine::mod::FocusedModFeed out{};
        stub.liveOk = false;
        {
            base::rt::ScopedRealtimeThread rt;
            matrix.fillFocusedSnapshot(1, 3, stub, bank, -1, out);
        }
        CHECK(out.trackMask == 0u);
        CHECK(out.rackMask == 0);
        CHECK(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::Level)] == 0.0f);
        CHECK(out.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::Volume)] == 0.0f);

        stub.liveOk = true;
        stub.liveValue = -0.5f;
        {
            base::rt::ScopedRealtimeThread rt;
            matrix.fillFocusedSnapshot(1, 3, stub, bank, -1, out);
        }
        CHECK((out.trackMask & (1u << static_cast<unsigned>(engine::mod::ModTickSlot::Level))) != 0u);
        CHECK(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::Level)] == 0.0f);
        CHECK(out.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::Volume)] == 0.0f);

        stub.liveValue = 1.75f;
        {
            base::rt::ScopedRealtimeThread rt;
            matrix.fillFocusedSnapshot(1, 3, stub, bank, -1, out);
        }
        CHECK(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::Level)] == 1.0f);
        CHECK(out.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::Volume)] == 1.0f);

        stub.liveValue = std::numeric_limits<float>::quiet_NaN();
        {
            base::rt::ScopedRealtimeThread rt;
            matrix.fillFocusedSnapshot(1, 3, stub, bank, -1, out);
        }
        CHECK(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::Level)] == 0.0f);
        CHECK(out.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::Volume)] == 0.0f);

        matrix.prepare();
        CHECK_FALSE(matrix.modulated(3, ParamId::TrackVolume));
        CHECK(matrix.activeDestinations(3) == 0);
        {
            base::rt::ScopedRealtimeThread rt;
            matrix.fillFocusedSnapshot(1, 3, stub, bank, -1, out);
            matrix.applyBlock(bank, stub);
        }
        CHECK(out.trackMask == 0u);
        CHECK(out.rackMask == 0);
        CHECK(stub.modulateCalls == 0);
    }
}

TEST_CASE("b7b.mod: ModMatrix::fillFocusedSnapshot maps all 16 active ModTickSlots across LFO/Motion/Ribbon "
          "and isolates tracks",
          "[b7b]")
{
    auto rig = notetest::makeRig();
    TrackModSink sink;
    sink.attach(&rig->sources, &rig->mixer);
    FxSlotBank bank;
    banktest::build(bank);
    ModMatrix matrix;
    matrix.prepare();

    constexpr int rack = 2;
    constexpr int track = 3;
    REQUIRE(matrix.set(track, ParamId::TrackVolume, ModSource::Lfo, ModKind::Offset, -0.25f));
    REQUIRE(matrix.set(track, ParamId::TrackPan, ModSource::Motion, ModKind::Override, 0.25f));
    REQUIRE(matrix.set(track, ParamId::TrackPan, ModSource::Ribbon, ModKind::Override, 0.75f));
    REQUIRE(matrix.set(track, ParamId::SendAmount, ModSource::Lfo, ModKind::Offset, 0.25f));
    REQUIRE(matrix.set(track, ParamId::SendAmountB, ModSource::Lfo, ModKind::Offset, 0.5f));
    REQUIRE(matrix.set(track, ParamId::PlaybackPitch, ModSource::Lfo, ModKind::Offset, 0.25f));
    REQUIRE(matrix.set(track, ParamId::EnvAttack, ModSource::Lfo, ModKind::Offset, 0.25f));
    REQUIRE(matrix.set(track, ParamId::EnvHold, ModSource::Lfo, ModKind::Offset, -0.25f));
    REQUIRE(matrix.set(track, ParamId::EnvDecay, ModSource::Lfo, ModKind::Offset, 1.75f));
    REQUIRE(matrix.set(track, ParamId::EnvSustain, ModSource::Lfo, ModKind::Offset, -1.75f));
    REQUIRE(matrix.set(track, ParamId::EnvRelease, ModSource::Lfo, ModKind::Offset, 0.5f));
    REQUIRE(matrix.set(track, ParamId::EnvVelocity, ModSource::Lfo, ModKind::Offset, -0.5f));
    REQUIRE(matrix.set(track, ParamId::PlaybackStart, ModSource::Lfo, ModKind::Offset, 0.125f));
    REQUIRE(matrix.set(track, ParamId::PlaybackLength, ModSource::Lfo, ModKind::Offset, -0.25f));
    REQUIRE(matrix.set(track, ParamId::SliceNumber, ModSource::Lfo, ModKind::Offset, 0.375f));
    REQUIRE(matrix.set(track, ParamId::SeqStepProb, ModSource::Lfo, ModKind::Offset, -0.25f));
    REQUIRE(matrix.set(track, ParamId::SeqStepMute, ModSource::Lfo, ModKind::Offset, 0.25f));
    CHECK(matrix.activeDestinations(track) == 16);
    REQUIRE(matrix.set(5, ParamId::TrackVolume, ModSource::Lfo, ModKind::Offset, 0.25f));

    engine::mod::FocusedModFeed out{};
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.applyBlock(bank, sink, rack);
        matrix.fillFocusedSnapshot(rack, track, sink, bank, -1, out);
    }
    CHECK(out.rack == 2);
    CHECK(out.track == 3);
    CHECK(out.valid == 1);
    CHECK(out.fxSlot == 0xFFFFu);
    CHECK(out.fxMask == 0);
    CHECK(out.rackMask == 0);
    // FilterCutoff (5) and FilterReso (6) are unmapped reserved slots: every other bit is set.
    CHECK(out.trackMask == 0x3FF9Fu);
    CHECK(near(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::Level)], 68.0f / 127.0f));
    CHECK(near(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::Pan)], 0.75f));
    CHECK(near(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::SendA)], 32.0f / 127.0f));
    CHECK(near(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::SendB)], 64.0f / 127.0f));
    CHECK(near(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::Pitch)], 0.75f));
    CHECK(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::FilterCutoff)] == 0.0f);
    CHECK(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::FilterReso)] == 0.0f);
    CHECK(near(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::AmpAttack)], 0.25f));
    CHECK(near(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::AmpHold)], 0.75f));
    CHECK(near(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::AmpDecay)], 1.0f));
    CHECK(near(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::AmpSustain)], 0.0f));
    CHECK(near(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::AmpRelease)], 0.5f));
    CHECK(near(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::SampleStart)], 0.625f));
    CHECK(near(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::SampleEnd)], 0.25f));
    CHECK(near(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::Slice)], 0.875f));
    CHECK(near(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::StepProb)], 0.75f));
    CHECK(near(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::StepMute)], 0.25f));
    CHECK(near(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::AmpVelocity)], 0.5f));

    for (int t = 0; t < engine::kTracks; ++t)
    {
        engine::mod::FocusedModFeed sweep{};
        {
            base::rt::ScopedRealtimeThread rt;
            matrix.fillFocusedSnapshot(rack, t, sink, bank, -1, sweep);
        }
        if (t == track)
        {
            CHECK(sweep.trackMask == 0x3FF9Fu);
        }
        else if (t == 5)
        {
            CHECK(sweep.trackMask == (1u << static_cast<unsigned>(engine::mod::ModTickSlot::Level)));
            CHECK(near(sweep.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::Level)], 1.0f));
        }
        else
        {
            CHECK(sweep.trackMask == 0u);
        }
    }

    matrix.clear(track, ParamId::SeqStepMute, ModSource::Lfo);
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.fillFocusedSnapshot(rack, track, sink, bank, -1, out);
    }
    CHECK(out.trackMask == (0x3FF9Fu ^ (1u << static_cast<unsigned>(engine::mod::ModTickSlot::StepMute))));
    CHECK(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::StepMute)] == 0.0f);

    matrix.clear(track, ModSource::Lfo);
    matrix.clear(track, ModSource::Motion);
    matrix.clear(track, ModSource::Ribbon);
    matrix.clear(5, ModSource::Lfo);
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.applyBlock(bank, sink, rack);
        matrix.fillFocusedSnapshot(rack, track, sink, bank, -1, out);
    }
    CHECK(out.trackMask == 0u);
    CHECK(out.rackMask == 0);
    CHECK(out.fxMask == 0);
    CHECK(matrix.activeDestinations(track) == 0);
    CHECK(matrix.activeDestinations(5) == 0);
}

TEST_CASE("b7b.mod: ModMatrix::fillFocusedSnapshot covers all 4 RackModTickSlot entries and rack isolation", "[b7b]")
{
    auto rig = notetest::makeRig();
    TrackModSink sink;
    sink.attach(&rig->sources, &rig->mixer);
    FxSlotBank bank;
    banktest::build(bank);
    ModMatrix matrix;
    matrix.prepare();

    engine::mix::RackBusParams bus1{};
    bus1.volume = 100;
    bus1.pan = 0;
    bus1.send = 0;
    bus1.sendB = 0;
    rig->mixer.setRackBus(1, 1, bus1);
    engine::mix::RackBusParams bus4{};
    bus4.volume = 64;
    bus4.pan = -32;
    bus4.send = 32;
    bus4.sendB = 96;
    rig->mixer.setRackBus(4, 4, bus4);

    constexpr int track = 6;
    REQUIRE(matrix.set(track, ParamId::RackVolume, ModSource::Lfo, ModKind::Offset, -0.25f));
    REQUIRE(matrix.set(track, ParamId::RackPan, ModSource::Lfo, ModKind::Offset, 0.25f));
    REQUIRE(matrix.set(track, ParamId::RackSendA, ModSource::Lfo, ModKind::Offset, 0.5f));
    REQUIRE(matrix.set(track, ParamId::RackSendB, ModSource::Lfo, ModKind::Offset, 0.25f));

    engine::mod::FocusedModFeed out{};
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.applyBlock(bank, sink, 1);
        matrix.fillFocusedSnapshot(1, track, sink, bank, -1, out);
    }
    CHECK(out.rackMask == 0x0F);
    CHECK(out.trackMask == 0u);
    CHECK(near(out.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::Volume)], 68.0f / 127.0f));
    CHECK(near(out.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::Pan)], 0.75f));
    CHECK(near(out.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::SendA)], 64.0f / 127.0f));
    CHECK(near(out.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::SendB)], 32.0f / 127.0f));

    {
        base::rt::ScopedRealtimeThread rt;
        matrix.fillFocusedSnapshot(4, track, sink, bank, -1, out);
    }
    CHECK(out.rackMask == 0x0F);
    CHECK(near(out.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::Volume)], 64.0f / 127.0f));
    CHECK(near(out.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::Pan)], 0.25f));
    CHECK(near(out.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::SendA)], 32.0f / 127.0f));
    CHECK(near(out.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::SendB)], 96.0f / 127.0f));

    for (int r = 0; r < engine::kScenes; ++r)
    {
        engine::mod::FocusedModFeed sweep{};
        {
            base::rt::ScopedRealtimeThread rt;
            matrix.fillFocusedSnapshot(r, track, sink, bank, -1, sweep);
        }
        CHECK(sweep.rackMask == 0x0F);
        if (r == 1)
        {
            CHECK(
                near(sweep.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::Volume)], 68.0f / 127.0f));
            CHECK(near(sweep.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::Pan)], 0.75f));
            CHECK(near(sweep.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::SendA)], 64.0f / 127.0f));
            CHECK(near(sweep.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::SendB)], 32.0f / 127.0f));
        }
        else if (r == 4)
        {
            CHECK(
                near(sweep.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::Volume)], 64.0f / 127.0f));
            CHECK(near(sweep.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::Pan)], 0.25f));
            CHECK(near(sweep.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::SendA)], 32.0f / 127.0f));
            CHECK(near(sweep.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::SendB)], 96.0f / 127.0f));
        }
        else
        {
            CHECK(
                near(sweep.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::Volume)], 100.0f / 127.0f));
            CHECK(near(sweep.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::Pan)], 0.5f));
            CHECK(sweep.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::SendA)] == 0.0f);
            CHECK(sweep.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::SendB)] == 0.0f);
        }
    }

    matrix.clear(track, ParamId::RackSendB, ModSource::Lfo);
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.fillFocusedSnapshot(1, track, sink, bank, -1, out);
    }
    CHECK(out.rackMask == 0x07);
    CHECK(out.rackVal01[static_cast<std::size_t>(engine::mod::RackModTickSlot::SendB)] == 0.0f);

    matrix.clear(track, ModSource::Lfo);
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.applyBlock(bank, sink, 1);
        matrix.fillFocusedSnapshot(1, track, sink, bank, -1, out);
    }
    CHECK(out.rackMask == 0);
    CHECK(matrix.activeDestinations(track) == 0);
}

TEST_CASE("b7b.mod: ModMatrix::fillFocusedSnapshot covers FX scopes (Track/Rack/SendA/SendB), knobs 0..5, and "
          "stale skip",
          "[b7b]")
{
    auto rig = notetest::makeRig();
    TrackModSink sink;
    sink.attach(&rig->sources, &rig->mixer);
    FxSlotBank fx;
    banktest::build(fx);
    const int gtInsert = gainType(fx, ::fx::SlotKind::Insert);
    const int gtSend = gainType(fx, ::fx::SlotKind::Send);
    REQUIRE(gtInsert >= 0);
    REQUIRE(gtSend >= 0);
    ModMatrix matrix;
    matrix.prepare();

    const int insert2 = engine::fxbank::insertSlot(2, 0);
    REQUIRE(matrix.set(2, ParamId::Fx1P1, ModSource::Lfo, ModKind::Offset, 0.25f));
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.applyBlock(fx, sink);
    }
    CHECK(matrix.stale(2, ParamId::Fx1P1));
    engine::mod::FocusedModFeed out{};
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.fillFocusedSnapshot(0, 2, sink, fx, insert2, out);
    }
    CHECK(out.fxMask == 0);
    CHECK(out.fxSlot == static_cast<std::uint16_t>(insert2));

    fx.setType(insert2, gtInsert);
    for (int k = 0; k < 6; ++k)
        fx.setKnob(insert2, gtInsert, k, 0.5f);
    const std::array<ParamId, 6> fxIds{
        {ParamId::Fx1P1, ParamId::Fx1P2, ParamId::Fx1P3, ParamId::Fx1P4, ParamId::Fx1P5, ParamId::Fx1P6}};
    const std::array<float, 6> fxOffsets{{0.25f, -0.25f, 1.75f, -1.75f, 0.125f, -0.125f}};
    const std::array<float, 6> fxExpected{{0.75f, 0.25f, 1.0f, 0.0f, 0.625f, 0.375f}};
    for (int k = 1; k < 6; ++k)
        REQUIRE(matrix.set(2, fxIds[static_cast<std::size_t>(k)], ModSource::Lfo, ModKind::Offset,
                           fxOffsets[static_cast<std::size_t>(k)]));
    REQUIRE(matrix.set(2, ParamId::TrackVolume, ModSource::Lfo, ModKind::Offset, -0.25f));
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.applyBlock(fx, sink);
        matrix.fillFocusedSnapshot(0, 2, sink, fx, insert2, out);
    }
    CHECK_FALSE(matrix.stale(2, ParamId::Fx1P1));
    CHECK(out.fxMask == 0x3F);
    CHECK(out.fxSlot == static_cast<std::uint16_t>(insert2));
    for (int k = 0; k < 6; ++k)
        CHECK(near(out.fxVal01[static_cast<std::size_t>(k)], fxExpected[static_cast<std::size_t>(k)]));
    CHECK((out.trackMask & (1u << static_cast<unsigned>(engine::mod::ModTickSlot::Level))) != 0u);
    CHECK(near(out.trackVal01[static_cast<std::size_t>(engine::mod::ModTickSlot::Level)], 68.0f / 127.0f));

    matrix.clear(2, ModSource::Lfo);
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.applyBlock(fx, sink);
    }
    const int insert3 = engine::fxbank::insertSlot(3, 0);
    fx.setType(insert3, gtInsert);
    fx.setKnob(insert3, gtInsert, 0, 0.5f);
    REQUIRE(matrix.set(3, ParamId::Fx1P1, ModSource::Lfo, ModKind::Offset, 0.25f));
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.applyBlock(fx, sink);
        matrix.fillFocusedSnapshot(0, 3, sink, fx, insert2, out);
    }
    CHECK(out.fxMask == 0);
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.fillFocusedSnapshot(0, 3, sink, fx, insert3, out);
    }
    CHECK(out.fxMask == 0x01);
    CHECK(near(out.fxVal01[0], 0.75f));

    matrix.clear(3, ModSource::Lfo);
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.applyBlock(fx, sink);
    }
    const int rack2Slot = engine::fxbank::rackSlot(2, 0);
    const int rack5Slot = engine::fxbank::rackSlot(5, 0);
    fx.setType(rack2Slot, gtInsert);
    fx.setKnob(rack2Slot, gtInsert, 0, 0.25f);
    fx.setType(rack5Slot, gtInsert);
    fx.setKnob(rack5Slot, gtInsert, 0, 0.75f);
    REQUIRE(matrix.set(2, ParamId::RackFx1P1, ModSource::Lfo, ModKind::Offset, 0.5f));
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.applyBlock(fx, sink, 2);
        matrix.fillFocusedSnapshot(2, 2, sink, fx, rack2Slot, out);
    }
    CHECK(out.fxMask == 0x01);
    CHECK(near(out.fxVal01[0], 0.75f));
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.fillFocusedSnapshot(5, 2, sink, fx, rack2Slot, out);
    }
    CHECK(out.fxMask == 0);
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.fillFocusedSnapshot(2, 2, sink, fx, rack5Slot, out);
    }
    CHECK(out.fxMask == 0);

    matrix.clear(2, ModSource::Lfo);
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.applyBlock(fx, sink, 2);
    }
    const int sendA = engine::fxbank::sendASlot(0);
    const int sendB = engine::fxbank::sendBSlot(0);
    fx.setType(sendA, gtSend);
    fx.setKnob(sendA, gtSend, 0, 0.25f);
    fx.setType(sendB, gtSend);
    fx.setKnob(sendB, gtSend, 0, 0.75f);
    REQUIRE(matrix.set(2, ParamId::SendAFx1P1, ModSource::Lfo, ModKind::Offset, 0.25f));
    REQUIRE(matrix.set(2, ParamId::SendBFx1P1, ModSource::Lfo, ModKind::Offset, -0.5f));
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.applyBlock(fx, sink);
        matrix.fillFocusedSnapshot(0, 2, sink, fx, sendA, out);
    }
    CHECK(out.fxMask == 0x01);
    CHECK(out.fxSlot == static_cast<std::uint16_t>(sendA));
    CHECK(near(out.fxVal01[0], 0.5f));
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.fillFocusedSnapshot(0, 2, sink, fx, sendB, out);
    }
    CHECK(out.fxMask == 0x01);
    CHECK(out.fxSlot == static_cast<std::uint16_t>(sendB));
    CHECK(near(out.fxVal01[0], 0.25f));

    matrix.clear(2, ModSource::Lfo);
    {
        base::rt::ScopedRealtimeThread rt;
        matrix.applyBlock(fx, sink);
        matrix.fillFocusedSnapshot(0, 2, sink, fx, sendA, out);
    }
    CHECK(out.fxMask == 0);
    CHECK(out.trackMask == 0u);
    CHECK(matrix.activeDestinations(2) == 0);
}

TEST_CASE("b7b.sink: TrackModSink::liveValue01 covers every switch branch, null/bounds guards, and voicePool path",
          "[b7b]")
{
    const ModValue zeroV{};
    float out = -123.0f;

    {
        TrackModSink detached;
        CHECK(detached.rack() == -1);
        const std::array<ParamId, 8> mixerIds{{ParamId::TrackVolume, ParamId::TrackPan, ParamId::SendAmount,
                                               ParamId::SendAmountB, ParamId::RackVolume, ParamId::RackPan,
                                               ParamId::RackSendA, ParamId::RackSendB}};
        for (const ParamId id : mixerIds)
        {
            CHECK_FALSE(live01(detached, 0, 0, id, zeroV, out));
            CHECK(out == -123.0f);
        }
        const std::array<ParamId, 7> sourceIds{{ParamId::PlaybackPitch, ParamId::EnvAttack, ParamId::EnvHold,
                                                ParamId::EnvDecay, ParamId::EnvSustain, ParamId::EnvRelease,
                                                ParamId::EnvVelocity}};
        for (const ParamId id : sourceIds)
        {
            CHECK_FALSE(live01(detached, 0, 0, id, zeroV, out));
            CHECK(out == -123.0f);
        }
        const std::array<ParamId, 3> otherIds{{ParamId::MidiNote, ParamId::TrackType, ParamId::SceneBpm}};
        for (const ParamId id : otherIds)
        {
            CHECK_FALSE(live01(detached, 0, 0, id, zeroV, out));
            CHECK(out == -123.0f);
        }
        CHECK(live01(detached, 3, 4, ParamId::SeqStepProb, zeroV, out));
        CHECK(near(out, 1.0f));
        CHECK(live01(detached, 3, 4, ParamId::SeqStepMute, zeroV, out));
        CHECK(near(out, 0.0f));
        CHECK(live01(detached, 3, 4, ParamId::PlaybackStart, zeroV, out));
        CHECK(near(out, 0.5f));
        CHECK(live01(detached, 3, 4, ParamId::PlaybackLength, zeroV, out));
        CHECK(near(out, 0.5f));
        CHECK(live01(detached, 3, 4, ParamId::SliceNumber, zeroV, out));
        CHECK(near(out, 0.5f));
    }

    auto rig = notetest::makeRig();
    TrackModSink sink;
    sink.attach(&rig->sources, &rig->mixer);
    CHECK(sink.rack() == -1);

    engine::mix::StripParams strip2{};
    strip2.volume = 64;
    strip2.pan = -32;
    strip2.send = 32;
    strip2.sendB = 96;
    rig->mixer.setStrip(2, 3, strip2, 0);
    engine::mix::RackBusParams bus2{};
    bus2.volume = 32;
    bus2.pan = 32;
    bus2.send = 64;
    bus2.sendB = 16;
    rig->mixer.setRackBus(2, 2, bus2);

    const ModValue ignored = offsetValue(0.5f);
    CHECK(live01(sink, 2, 3, ParamId::TrackVolume, ignored, out));
    CHECK(near(out, 64.0f / 127.0f));
    CHECK(live01(sink, 2, 3, ParamId::TrackPan, ignored, out));
    CHECK(near(out, 0.25f));
    CHECK(live01(sink, 2, 3, ParamId::SendAmount, ignored, out));
    CHECK(near(out, 32.0f / 127.0f));
    CHECK(live01(sink, 2, 3, ParamId::SendAmountB, ignored, out));
    CHECK(near(out, 96.0f / 127.0f));
    CHECK(live01(sink, 2, 3, ParamId::RackVolume, ignored, out));
    CHECK(near(out, 32.0f / 127.0f));
    CHECK(live01(sink, 2, 3, ParamId::RackPan, ignored, out));
    CHECK(near(out, 0.75f));
    CHECK(live01(sink, 2, 3, ParamId::RackSendA, ignored, out));
    CHECK(near(out, 64.0f / 127.0f));
    CHECK(live01(sink, 2, 3, ParamId::RackSendB, ignored, out));
    CHECK(near(out, 16.0f / 127.0f));

    const std::array<ParamId, 11> trackIndexed{{ParamId::TrackVolume, ParamId::TrackPan, ParamId::SendAmount,
                                                ParamId::SendAmountB, ParamId::PlaybackPitch, ParamId::EnvAttack,
                                                ParamId::EnvHold, ParamId::EnvDecay, ParamId::EnvSustain,
                                                ParamId::EnvRelease, ParamId::EnvVelocity}};
    const std::array<int, 2> invalidTracks{{-1, engine::kTracks}};
    for (const int invalidTrack : invalidTracks)
        for (const ParamId id : trackIndexed)
            CHECK_FALSE(live01(sink, 2, invalidTrack, id, zeroV, out));

    rig->src(2).setPlayback(voicetest::playback(0, engine::voice::kWholeSample, false, 0, false, 1200.0f));
    CHECK(near(rig->sources.sample(2).basePitchCents(), 1200.0f));
    CHECK(live01(sink, 2, 2, ParamId::PlaybackPitch, zeroV, out));
    CHECK(near(out, 0.75f));
    CHECK(live01(sink, 2, 2, ParamId::PlaybackPitch, offsetValue(-0.25f), out));
    CHECK(near(out, 0.5f));

    engine::mod::AmpEnvParams env{};
    env.attack = 127;
    env.hold = 128;
    env.decay = 0;
    env.sustain = 127;
    env.release = 64;
    env.velocity = 127;
    rig->env(2, env);
    struct EnvCase
    {
        ParamId id;
        float offset;
        float expected;
    };
    const std::array<EnvCase, 6> envCases{{
        {ParamId::EnvAttack, -0.625f, 0.375f},
        {ParamId::EnvHold, -0.25f, 0.75f},
        {ParamId::EnvDecay, 0.625f, 0.625f},
        {ParamId::EnvSustain, -0.5f, 0.5f},
        {ParamId::EnvRelease, 0.25f, 0.75f},
        {ParamId::EnvVelocity, -0.125f, 0.875f},
    }};
    for (const auto& ec : envCases)
    {
        CHECK(live01(sink, 0, 2, ec.id, offsetValue(ec.offset), out));
        CHECK(near(out, ec.expected));
    }
    ModValue envOvr{};
    envOvr.offset01 = 0.5f;
    envOvr.override01 = 0.25f;
    envOvr.hasOverride = true;
    CHECK(live01(sink, 0, 2, ParamId::EnvDecay, envOvr, out));
    CHECK(near(out, 0.75f));

    engine::mix::StripParams strip4{};
    strip4.volume = 127;
    strip4.pan = 64;
    strip4.send = 127;
    strip4.sendB = 0;
    rig->mixer.setStrip(4, 3, strip4, 0);
    engine::mix::RackBusParams bus4{};
    bus4.volume = 127;
    bus4.pan = 64;
    bus4.send = 0;
    bus4.sendB = 127;
    rig->mixer.setRackBus(4, 4, bus4);
    rig->sources.setFocusedRack(4);
    CHECK(rig->sources.focusedRack() == 4);
    const std::array<int, 2> invalidRacks{{-1, engine::kScenes}};
    for (const int invalidRack : invalidRacks)
    {
        CHECK(live01(sink, invalidRack, 3, ParamId::TrackVolume, zeroV, out));
        CHECK(near(out, 1.0f));
        CHECK(live01(sink, invalidRack, 3, ParamId::TrackPan, zeroV, out));
        CHECK(near(out, 1.0f));
        CHECK(live01(sink, invalidRack, 3, ParamId::SendAmount, zeroV, out));
        CHECK(near(out, 1.0f));
        CHECK(live01(sink, invalidRack, 3, ParamId::SendAmountB, zeroV, out));
        CHECK(near(out, 0.0f));
        CHECK(live01(sink, invalidRack, 3, ParamId::RackVolume, zeroV, out));
        CHECK(near(out, 1.0f));
        CHECK(live01(sink, invalidRack, 3, ParamId::RackPan, zeroV, out));
        CHECK(near(out, 1.0f));
        CHECK(live01(sink, invalidRack, 3, ParamId::RackSendA, zeroV, out));
        CHECK(near(out, 0.0f));
        CHECK(live01(sink, invalidRack, 3, ParamId::RackSendB, zeroV, out));
        CHECK(near(out, 1.0f));
    }

    struct ClampCase
    {
        ParamId id;
        float offset;
        float expected;
    };
    const std::array<ClampCase, 10> clampCases{{
        {ParamId::EnvAttack, 2.0f, 1.0f},
        {ParamId::EnvAttack, -2.0f, 0.0f},
        {ParamId::SeqStepProb, 2.0f, 1.0f},
        {ParamId::SeqStepProb, -2.0f, 0.0f},
        {ParamId::SeqStepMute, 2.0f, 1.0f},
        {ParamId::SeqStepMute, -2.0f, 0.0f},
        {ParamId::PlaybackStart, 2.0f, 1.0f},
        {ParamId::PlaybackStart, -2.0f, 0.0f},
        {ParamId::PlaybackLength, 2.0f, 1.0f},
        {ParamId::SliceNumber, -2.0f, 0.0f},
    }};
    for (const auto& cc : clampCases)
    {
        CHECK(live01(sink, 0, 2, cc.id, offsetValue(cc.offset), out));
        CHECK(near(out, cc.expected));
    }

    auto pool = std::make_unique<engine::voice::GlobalVoicePool>();
    pool->prepare(voicetest::kRate, engine::kBlockFrames);
    rig->sources.setVoicePool(pool.get());
    CHECK(rig->sources.voicePool() == pool.get());
    rig->sources.setPlayback(1, 2, voicetest::playback(0, engine::voice::kWholeSample, false, 0, false, 1200.0f));
    rig->sources.setPlayback(4, 2, voicetest::playback(0, engine::voice::kWholeSample, false, 0, false, -1200.0f));
    CHECK(near(rig->sources.basePitchCents(1, 2), 1200.0f));
    CHECK(near(rig->sources.basePitchCents(4, 2), -1200.0f));
    CHECK(live01(sink, 1, 2, ParamId::PlaybackPitch, zeroV, out));
    CHECK(near(out, 0.75f));
    CHECK(live01(sink, 4, 2, ParamId::PlaybackPitch, zeroV, out));
    CHECK(near(out, 0.25f));
    CHECK(live01(sink, 1, 2, ParamId::PlaybackPitch, offsetValue(0.25f), out));
    CHECK(near(out, 1.0f));
    CHECK(live01(sink, 4, 2, ParamId::PlaybackPitch, offsetValue(0.25f), out));
    CHECK(near(out, 0.5f));
    CHECK(live01(sink, -1, 2, ParamId::PlaybackPitch, zeroV, out));
    CHECK(near(out, 0.25f));
    CHECK(live01(sink, engine::kScenes, 2, ParamId::PlaybackPitch, zeroV, out));
    CHECK(near(out, 0.25f));

    rig->sources.setVoicePool(nullptr);
    CHECK(rig->sources.voicePool() == nullptr);
    rig->src(2).setPlayback(voicetest::playback(0, engine::voice::kWholeSample, false, 0, false, 0.0f));
    CHECK(live01(sink, 1, 2, ParamId::PlaybackPitch, zeroV, out));
    CHECK(near(out, 0.5f));
}

TEST_CASE("b7b.engine: EngineBridge::setFocusedTrack, ControlId::SelectedTrack, and Engine::publishFeed "
          "end-to-end",
          "[b7b]")
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig{});
    EngineBridge bridge(*e);

    bridge.setFocusedTrack(5);
    CHECK(e->focusedTrack() == 5);
    bridge.setFocusedTrack(-1);
    CHECK(e->focusedTrack() == 15);
    bridge.setFocusedTrack(19);
    CHECK(e->focusedTrack() == 3);
    e->setFocusedTrack(5);
    CHECK(e->focusedTrack() == 5);

    CHECK(bridge.control(ControlId::SelectedTrack, 0.0f, false, 7, 0));
    runBlocks(*e, 1);
    CHECK(e->focusedTrack() == 7);
    CHECK(e->uiFeed().focusedMod.track == 7);

    const int metered = engine::fxbank::insertSlot(7, 0);
    CHECK(bridge.control(ControlId::FxMeteredSlot, static_cast<float>(metered)));
    runBlocks(*e, 1);
    CHECK(e->fx().meteredLogicalSlot() == metered);
    CHECK(e->uiFeed().focusedMod.fxSlot == static_cast<std::uint16_t>(metered));
    CHECK(bridge.control(ControlId::FxMeteredSlot, -1.0f));
    runBlocks(*e, 1);
    CHECK(e->fx().meteredLogicalSlot() == -1);
    CHECK(e->uiFeed().focusedMod.fxSlot == 0xFFFFu);

    CHECK(bridge.control(ControlId::FocusedRack, 0.0f, false, 2, 0));
    runBlocks(*e, 1);
    CHECK(e->focusedRack() == 2);
    CHECK(e->uiFeed().focusedMod.rack == 2);
    CHECK(bridge.control(ControlId::FocusedRack, 0.0f, false, 0, 0));
    runBlocks(*e, 1);
    CHECK(e->focusedRack() == 0);
    CHECK(e->uiFeed().focusedMod.rack == 0);

    engine::mod::LfoParams lp{};
    lp.destination = ParamId::TrackVolume;
    lp.shape = engine::mod::LfoShape::SawDown;
    lp.depth = 127;
    lp.speed = 127.0f;
    lp.bypass = false;
    e->lfos().setParams(0, 7, lp);
    REQUIRE(e->matrix().set(7, ParamId::SeqStepProb, ModSource::PitchBend, ModKind::Offset, -0.35f));
    runBlocks(*e, 2);
    const auto snap = std::bit_cast<viewmodel::FocusedModSnapshot>(e->uiFeed().focusedMod);
    CHECK(snap.valid == 1);
    CHECK(snap.rack == 0);
    CHECK(snap.track == 7);
    CHECK(snap.trackActive(viewmodel::ModTickSlot::Level));
    CHECK(snap.trackActive(viewmodel::ModTickSlot::StepProb));
    CHECK(near(snap.trackValue(viewmodel::ModTickSlot::StepProb), 0.65f));
    CHECK(std::isfinite(snap.trackValue(viewmodel::ModTickSlot::Level)));
    CHECK(snap.trackValue(viewmodel::ModTickSlot::Level) >= 0.0f);
    CHECK(snap.trackValue(viewmodel::ModTickSlot::Level) <= 1.0f);

    bridge.setFocusedTrack(4);
    CHECK(e->focusedTrack() == 4);
    runBlocks(*e, 1);
    const auto snap4 = std::bit_cast<viewmodel::FocusedModSnapshot>(e->uiFeed().focusedMod);
    CHECK(snap4.track == 4);
    CHECK(snap4.trackMask == 0u);
    CHECK_FALSE(snap4.trackActive(viewmodel::ModTickSlot::Level));
    CHECK_FALSE(snap4.trackActive(viewmodel::ModTickSlot::StepProb));

    // Concurrent stress uses a dedicated Engine/EngineBridge so SpscQueue keeps strict single-consumer ownership
    // (audioThread owns all process() calls; main thread only calls setFocusedTrack() and reads uiFeed()).
    {
        auto stressEngine = std::make_unique<Engine>();
        stressEngine->prepare(engine::EngineConfig{});
        EngineBridge stressBridge(*stressEngine);
        stressEngine->lfos().setParams(0, 7, lp);
        REQUIRE(stressEngine->matrix().set(7, ParamId::SeqStepProb, ModSource::PitchBend, ModKind::Offset, -0.35f));

        std::atomic<bool> audioDone{false};
        std::thread audioThread(
            [&]()
            {
                runBlocks(*stressEngine, 64);
                audioDone.store(true, std::memory_order_release);
            });
        int toggle = 0;
        int guard = 0;
        bool allValid = true;
        while (! audioDone.load(std::memory_order_acquire) || toggle < 32)
        {
            stressBridge.setFocusedTrack(toggle & (engine::kTracks - 1));
            ++toggle;
            const auto liveSnap = std::bit_cast<viewmodel::FocusedModSnapshot>(stressEngine->uiFeed().focusedMod);
            if (liveSnap.rack >= engine::kScenes || liveSnap.track >= engine::kTracks)
                allValid = false;
            for (const float v : liveSnap.trackVal01)
                if (! std::isfinite(v) || v < 0.0f || v > 1.0f)
                    allValid = false;
            for (const float v : liveSnap.rackVal01)
                if (! std::isfinite(v) || v < 0.0f || v > 1.0f)
                    allValid = false;
            for (const float v : liveSnap.fxVal01)
                if (! std::isfinite(v) || v < 0.0f || v > 1.0f)
                    allValid = false;
            ++guard;
            if (guard >= 1000000)
                break;
        }
        audioThread.join();
        CHECK(audioDone.load(std::memory_order_acquire));
        CHECK(toggle >= 32);
        CHECK(allValid);

        const auto finalSnap = std::bit_cast<viewmodel::FocusedModSnapshot>(stressEngine->uiFeed().focusedMod);
        CHECK(finalSnap.valid == 1);
        for (const float v : finalSnap.trackVal01)
        {
            CHECK(std::isfinite(v));
            CHECK(v >= 0.0f);
            CHECK(v <= 1.0f);
        }
        for (const float v : finalSnap.rackVal01)
        {
            CHECK(std::isfinite(v));
            CHECK(v >= 0.0f);
            CHECK(v <= 1.0f);
        }
        for (const float v : finalSnap.fxVal01)
        {
            CHECK(std::isfinite(v));
            CHECK(v >= 0.0f);
            CHECK(v <= 1.0f);
        }
    }
}
