// The modulation matrix (LFO-003/005/006/013, FX-083…085; ported from v1 test_lfo_matrix): the sum and the clamp,
// Override, release, dirty flags, and the insert-FX destinations through FxSlotBank::setModulation (v2: a knob
// destination follows the effect the slot holds; an empty slot waits).
#include "FxBankTestUtil.h"

#include "base/rt/RealtimeContract.h"
#include "engine/mod/ModMatrix.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <vector>

using engine::fxbank::FxSlotBank;
using engine::fxbank::insertSlot;
using engine::mod::ModKind;
using engine::mod::ModMatrix;
using engine::mod::ModSource;
using engine::mod::ModValue;
using params::ParamId;

namespace
{
struct Call
{
    int track;
    ParamId dest;
    ModValue v;
    bool release;
};
struct RecordingSink final : engine::mod::ParamStateSink
{
    std::vector<Call> calls;
    bool known = true;
    RecordingSink() { calls.reserve(256); } // no allocation inside the real-time scopes
    bool modulate(int track, ParamId dest, const ModValue& v) noexcept override
    {
        calls.push_back({track, dest, v, false});
        return known;
    }
    void release(int track, ParamId dest) noexcept override { calls.push_back({track, dest, {}, true}); }
};

int typeOf(const FxSlotBank& bank, std::string_view effect)
{
    return fx::typeIndexOf(bank.types(fx::SlotKind::Insert), effect);
}
} // namespace

TEST_CASE("mod.matrix: offsets sum, Override replaces the base, the clamp holds (FX-084)", "[mod]")
{
    ModValue v;
    v.offset01 = 1.0f; // depth 127, lfoOut +1
    CHECK(v.apply(0.9f) == 1.0f);
    v.offset01 = -1.0f;
    CHECK(v.apply(0.9f) == 0.0f);
    v.offset01 = 0.05f;
    CHECK(std::fabs(v.apply(0.9f) - 0.95f) < 1e-7f);
    v.hasOverride = true;
    v.override01 = 0.2f;
    CHECK(std::fabs(v.apply(0.9f) - 0.25f) < 1e-7f);

    ModMatrix m;
    m.prepare();
    RecordingSink sink;
    FxSlotBank bank;
    banktest::build(bank);
    const auto pitch = ParamId::PlaybackPitch;
    REQUIRE(m.set(3, pitch, ModSource::Lfo, ModKind::Offset, 0.25f));
    REQUIRE(m.set(3, pitch, ModSource::Ribbon, ModKind::Offset, -0.125f));
    REQUIRE(m.set(3, pitch, ModSource::Lfo, ModKind::Offset, 0.5f)); // replaces the LFO's own value
    CHECK(m.contribution(3, pitch, ModSource::Lfo) == 0.5f);
    CHECK(m.value(3, pitch).offset01 == 0.375f);
    CHECK(m.activeDestinations(3) == 1);
    {
        base::rt::ScopedRealtimeThread rt; // applyBlock allocates nothing (the test sink reserved its storage)
        m.applyBlock(bank, sink);
    }
    REQUIRE(sink.calls.size() == 1);
    CHECK(sink.calls[0].track == 3);
    CHECK(sink.calls[0].v.offset01 == 0.375f);
    CHECK_FALSE(sink.calls[0].v.hasOverride);
    // Untouched: nothing is applied again (dirty flags); touch() re-applies.
    m.applyBlock(bank, sink);
    CHECK(sink.calls.size() == 1);
    m.set(3, pitch, ModSource::Lfo, ModKind::Offset, 0.5f); // the same value: still clean
    m.applyBlock(bank, sink);
    CHECK(sink.calls.size() == 1);
    m.touch(3);
    m.applyBlock(bank, sink);
    CHECK(sink.calls.size() == 2);
    // The strip's Override wins over the motion lane's (the highest overriding source wins).
    m.set(3, pitch, ModSource::Ribbon, ModKind::Override, 0.75f);
    m.set(3, pitch, ModSource::Motion, ModKind::Override, 0.1f);
    const auto o = m.value(3, pitch);
    CHECK(o.hasOverride);
    CHECK(o.override01 == 0.75f);
    CHECK(o.offset01 == 0.5f);
    // Clearing every source releases the destination once and frees the slot.
    m.clear(3, ModSource::Lfo);
    m.clear(3, ModSource::Motion);
    m.clear(3, pitch, ModSource::Ribbon);
    sink.calls.clear();
    m.applyBlock(bank, sink);
    REQUIRE(sink.calls.size() == 1);
    CHECK(sink.calls[0].release);
    CHECK(m.activeDestinations(3) == 0);
    m.applyBlock(bank, sink);
    CHECK(sink.calls.size() == 1);
    // Fixed slots: 8 destinations per track, the 9th is refused; invalid input is refused.
    for (int i = 0; i < engine::mod::kModDestsPerTrack; ++i)
        CHECK(m.set(0, static_cast<ParamId>(i), ModSource::Ribbon, ModKind::Override, 0.5f));
    CHECK_FALSE(
        m.set(0, static_cast<ParamId>(engine::mod::kModDestsPerTrack), ModSource::Ribbon, ModKind::Override, 0.5f));
    CHECK_FALSE(m.set(engine::kTracks, pitch, ModSource::Lfo, ModKind::Offset, 0.1f));
    CHECK_FALSE(m.set(1, engine::mod::kNoDest, ModSource::Lfo, ModKind::Offset, 0.1f));
    CHECK(m.set(1, pitch, ModSource::Lfo, ModKind::Offset, std::nanf(""))); // NaN becomes 0
    CHECK(m.contribution(1, pitch, ModSource::Lfo) == 0.0f);
    m.clear(1, ModSource::Lfo);
    m.clearAll(ModSource::Ribbon);
    m.applyBlock(bank, sink);
    CHECK(m.activeDestinations(0) == 0);
    // A destination the sink does not know is kept (nothing applied) and never released.
    sink.known = false;
    sink.calls.clear();
    m.set(5, ParamId::MidiNote, ModSource::Lfo, ModKind::Offset, 0.3f);
    m.applyBlock(bank, sink);
    m.clear(5, ModSource::Lfo);
    m.applyBlock(bank, sink);
    REQUIRE(sink.calls.size() == 1);
    CHECK_FALSE(sink.calls[0].release);
}

TEST_CASE("mod.fx: FX knob destinations reach FxSlotBank::setModulation; the clamp holds at depth 127 / base 0.9",
          "[mod][fx]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int gt = typeOf(bank, "gainTest");
    REQUIRE(gt >= 0);
    const int track = 4, s = insertSlot(track, 0);
    REQUIRE(banktest::post(bank, "fx1.type", static_cast<float>(gt + 1), track));
    REQUIRE(banktest::post(bank, "fx1.gainTest.gain", 0.9f, track));
    ModMatrix m;
    m.prepare();
    RecordingSink sink;
    const auto dest = ParamId::Fx1P1; // knob k0 = gainTest's gain
    CHECK(engine::mod::fxKnobOf(dest).unit == 0);
    CHECK(engine::mod::fxKnobOf(ParamId::Fx2P6).unit == 1);
    CHECK(engine::mod::fxKnobOf(ParamId::Fx2P6).k == 5);
    CHECK(engine::mod::fxKnobOf(ParamId::PlaybackPitch).unit == -1);
    m.set(track, dest, ModSource::Lfo, ModKind::Offset, 1.0f); // lfoOut +1 · depth 127/127
    {
        base::rt::ScopedRealtimeThread rt;
        m.applyBlock(bank, sink);
    }
    CHECK(sink.calls.empty()); // FX ids never reach the track sink
    CHECK(bank.slot(s).shell(gt)->param(0) == 1.0f);
    m.set(track, dest, ModSource::Lfo, ModKind::Offset, -0.3f);
    m.applyBlock(bank, sink);
    CHECK(std::fabs(bank.slot(s).shell(gt)->param(0) - 0.6f) < 1e-6f);
    m.set(track, dest, ModSource::Lfo, ModKind::Offset, -1.0f);
    m.applyBlock(bank, sink);
    CHECK(bank.slot(s).shell(gt)->param(0) == 0.0f);
    // Override (strip USER): the absolute value, plus the offsets.
    m.set(track, dest, ModSource::Ribbon, ModKind::Override, 0.3f);
    m.set(track, dest, ModSource::Lfo, ModKind::Offset, 0.1f);
    m.applyBlock(bank, sink);
    CHECK(std::fabs(bank.slot(s).shell(gt)->param(0) - 0.4f) < 1e-6f);
    // Released: the stored value returns.
    m.clear(track, ModSource::Lfo);
    m.clear(track, ModSource::Ribbon);
    m.applyBlock(bank, sink);
    CHECK(std::fabs(bank.slot(s).shell(gt)->param(0) - 0.9f) < 1e-6f);
    CHECK_FALSE(m.modulated(track, dest));
}

TEST_CASE("mod.fx: an empty FX slot waits (stale); the knob follows the effect the slot holds", "[mod][fx]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int gt = typeOf(bank, "gainTest"), none = typeOf(bank, "none");
    REQUIRE(none >= 0);
    const int track = 2, s = insertSlot(track, 1);
    ModMatrix m;
    m.prepare();
    RecordingSink sink;
    const auto dest = ParamId::Fx2P1;
    m.set(track, dest, ModSource::Lfo, ModKind::Offset, 0.25f);
    m.applyBlock(bank, sink);
    CHECK(m.stale(track, dest)); // FX2 is Off
    CHECK(sink.calls.empty());
    REQUIRE(banktest::post(bank, "fx2.type", static_cast<float>(gt + 1), track));
    REQUIRE(banktest::post(bank, "fx2.gainTest.gain", 0.5f, track));
    m.applyBlock(bank, sink); // applied as soon as an effect is there
    CHECK_FALSE(m.stale(track, dest));
    CHECK(std::fabs(bank.slot(s).shell(gt)->param(0) - 0.75f) < 1e-6f);
    // Another effect in the slot: the amount moves to it at the next block.
    REQUIRE(banktest::post(bank, "fx2.type", static_cast<float>(none + 1), track));
    m.applyBlock(bank, sink);
    CHECK(std::fabs(bank.slot(s).shell(none)->param(0) - std::fmin(1.0f, bank.effective(s, 0) + 0.25f)) < 1e-6f);
    CHECK(sink.calls.empty());
}

namespace
{
struct RackCall
{
    int rack;
    int track;
    ParamId dest;
    ModValue v;
    bool release;
    bool viaRackApi;
};

struct LegacyOnlySink final : engine::mod::ParamStateSink
{
    std::vector<Call> calls;
    bool known = true;
    LegacyOnlySink() { calls.reserve(64); }
    bool modulate(int track, ParamId dest, const ModValue& v) noexcept override
    {
        calls.push_back({track, dest, v, false});
        return known;
    }
    void release(int track, ParamId dest) noexcept override { calls.push_back({track, dest, {}, true}); }
};

struct RackAwareSink final : engine::mod::ParamStateSink
{
    std::vector<RackCall> calls;
    bool known = true;
    RackAwareSink() { calls.reserve(64); }
    bool modulate(int track, ParamId dest, const ModValue& v) noexcept override
    {
        calls.push_back({-1, track, dest, v, false, false});
        return known;
    }
    void release(int track, ParamId dest) noexcept override { calls.push_back({-1, track, dest, {}, true, false}); }
    bool modulateRack(int rack, int track, ParamId dest, const ModValue& v) noexcept override
    {
        calls.push_back({rack, track, dest, v, false, true});
        return known;
    }
    void releaseRack(int rack, int track, ParamId dest) noexcept override
    {
        calls.push_back({rack, track, dest, {}, true, true});
    }
};
} // namespace

TEST_CASE("mod.matrix: ParamStateSink legacy fallback and rack-explicit routing", "[mod][rack]")
{
    CHECK(engine::mod::fxKnobOf(ParamId::Fx3P1).scope == engine::mod::FxKnobScope::Track);
    CHECK(engine::mod::fxKnobOf(ParamId::Fx3P1).unit == 2);
    CHECK(engine::mod::fxKnobOf(ParamId::Fx3P6).k == 5);
    CHECK(engine::mod::fxKnobOf(ParamId::RackFx1P1).scope == engine::mod::FxKnobScope::Rack);
    CHECK(engine::mod::fxKnobOf(ParamId::RackFx1P1).unit == 0);
    CHECK(engine::mod::fxKnobOf(ParamId::RackFx3P6).unit == 2);
    CHECK(engine::mod::fxKnobOf(ParamId::RackFx3P6).k == 5);
    CHECK(engine::mod::fxKnobOf(ParamId::SendAFx1P1).scope == engine::mod::FxKnobScope::SendA);
    CHECK(engine::mod::fxKnobOf(ParamId::SendAFx2P6).unit == 1);
    CHECK(engine::mod::fxKnobOf(ParamId::SendAFx2P6).k == 5);
    CHECK(engine::mod::fxKnobOf(ParamId::SendBFx1P1).scope == engine::mod::FxKnobScope::SendB);
    CHECK(engine::mod::fxKnobOf(ParamId::SendBFx2P6).unit == 1);
    CHECK(engine::mod::fxKnobOf(ParamId::SendBFx2P6).k == 5);
    REQUIRE(engine::mod::fxKnobOf(ParamId::PlaybackPitch).unit == -1);

    FxSlotBank bank;
    banktest::build(bank);
    ModMatrix m;
    m.prepare();

    // Default ParamStateSink overloads forward rack-explicit calls to legacy modulate()/release().
    LegacyOnlySink legacy;
    REQUIRE(m.set(3, ParamId::PlaybackPitch, ModSource::Lfo, ModKind::Offset, 0.25f));
    {
        base::rt::ScopedRealtimeThread rt;
        m.applyBlock(bank, legacy, /*rack=*/2);
    }
    REQUIRE(legacy.calls.size() == 1);
    CHECK_FALSE(legacy.calls[0].release);
    CHECK(legacy.calls[0].track == 3);
    CHECK(legacy.calls[0].dest == ParamId::PlaybackPitch);
    CHECK(legacy.calls[0].v.offset01 == 0.25f);

    m.clear(3, ParamId::PlaybackPitch, ModSource::Lfo);
    legacy.calls.clear();
    m.applyBlock(bank, legacy, /*rack=*/2);
    REQUIRE(legacy.calls.size() == 1);
    CHECK(legacy.calls[0].release);
    CHECK(legacy.calls[0].track == 3);
    CHECK(legacy.calls[0].dest == ParamId::PlaybackPitch);
    CHECK(m.activeDestinations(3) == 0);

    // Rack-aware sink receives modulateRack/releaseRack when rack >= 0, and legacy modulate/release when rack == -1.
    RackAwareSink rackSink;
    REQUIRE(m.set(2, ParamId::PlaybackPitch, ModSource::Lfo, ModKind::Offset, 0.5f));
    {
        base::rt::ScopedRealtimeThread rt;
        m.applyBlock(bank, rackSink, /*rack=*/2);
    }
    REQUIRE(rackSink.calls.size() == 1);
    CHECK(rackSink.calls[0].viaRackApi);
    CHECK_FALSE(rackSink.calls[0].release);
    CHECK(rackSink.calls[0].rack == 2);
    CHECK(rackSink.calls[0].track == 2);
    CHECK(rackSink.calls[0].v.offset01 == 0.5f);

    m.clear(2, ModSource::Lfo);
    rackSink.calls.clear();
    m.applyBlock(bank, rackSink, /*rack=*/2);
    REQUIRE(rackSink.calls.size() == 1);
    CHECK(rackSink.calls[0].viaRackApi);
    CHECK(rackSink.calls[0].release);
    CHECK(rackSink.calls[0].rack == 2);
    CHECK(rackSink.calls[0].track == 2);

    rackSink.calls.clear();
    REQUIRE(m.set(4, ParamId::PlaybackPitch, ModSource::Lfo, ModKind::Offset, -0.25f));
    m.applyBlock(bank, rackSink, /*rack=*/-1);
    REQUIRE(rackSink.calls.size() == 1);
    CHECK_FALSE(rackSink.calls[0].viaRackApi);
    CHECK_FALSE(rackSink.calls[0].release);
    CHECK(rackSink.calls[0].track == 4);
    CHECK(rackSink.calls[0].v.offset01 == -0.25f);

    m.clear(4, ModSource::Lfo);
    rackSink.calls.clear();
    m.applyBlock(bank, rackSink, /*rack=*/-1);
    REQUIRE(rackSink.calls.size() == 1);
    CHECK_FALSE(rackSink.calls[0].viaRackApi);
    CHECK(rackSink.calls[0].release);
    CHECK(rackSink.calls[0].track == 4);

    // modulateRack returning false leaves applied unset so clearing skips releaseRack cleanly.
    rackSink.known = false;
    rackSink.calls.clear();
    REQUIRE(m.set(6, ParamId::MidiNote, ModSource::Lfo, ModKind::Offset, 0.3f));
    m.applyBlock(bank, rackSink, /*rack=*/2);
    m.clear(6, ModSource::Lfo);
    m.applyBlock(bank, rackSink, /*rack=*/2);
    REQUIRE(rackSink.calls.size() == 1);
    CHECK(rackSink.calls[0].viaRackApi);
    CHECK_FALSE(rackSink.calls[0].release);
    CHECK(m.activeDestinations(6) == 0);

    // A later true return sets applied so subsequent clear emits releaseRack once.
    rackSink.calls.clear();
    REQUIRE(m.set(6, ParamId::MidiNote, ModSource::Lfo, ModKind::Offset, 0.3f));
    m.applyBlock(bank, rackSink, /*rack=*/2);
    rackSink.known = true;
    m.touch(6);
    m.applyBlock(bank, rackSink, /*rack=*/2);
    m.clear(6, ModSource::Lfo);
    m.applyBlock(bank, rackSink, /*rack=*/2);
    REQUIRE(rackSink.calls.size() == 3);
    CHECK_FALSE(rackSink.calls[0].release);
    CHECK_FALSE(rackSink.calls[1].release);
    CHECK(rackSink.calls[2].viaRackApi);
    CHECK(rackSink.calls[2].release);
    CHECK(rackSink.calls[2].rack == 2);
}

TEST_CASE(
    "mod.fx: rack-explicit Track FX isolates background racks, handles stale, override, retype, moves, and releases",
    "[mod][fx][rack]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int gt = typeOf(bank, "gainTest");
    const int none = typeOf(bank, "none");
    REQUIRE(gt >= 0);
    REQUIRE(none >= 0);
    REQUIRE(bank.focusedRack() == 0);

    // Track 5 keeps logical insertSlot(5, 0) = 15 distinct from sparse chain 0 on background racks.
    const int track = 5;
    const int s0 = insertSlot(track, 0);
    REQUIRE(bank.setTrackType(0, track, 0, gt));
    REQUIRE(bank.setTrackKnob(0, track, 0, gt, 0, 0.4f));

    ModMatrix m;
    m.prepare();
    RackAwareSink sink;

    // Unleased chain (p < 0) stays stale & dirty until rack 2 leases a chain and assigns a type.
    REQUIRE(m.set(track, ParamId::Fx1P1, ModSource::Lfo, ModKind::Offset, 0.25f));
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(m.stale(track, ParamId::Fx1P1));
    CHECK(sink.calls.empty());
    CHECK(std::fabs(bank.slot(s0).shell(gt)->param(0) - 0.4f) < 1e-6f);

    // Leased chain with FX1 populated and FX2 Off exercises both applied and (p >= 0 && type < 0) stale guard.
    REQUIRE(bank.setTrackType(2, track, 0, gt));
    REQUIRE(bank.setTrackKnob(2, track, 0, gt, 0, 0.3f));
    const int p2u0 = bank.insertSlotForRack(2, track, 0);
    const int p2u1 = bank.insertSlotForRack(2, track, 1);
    REQUIRE(p2u0 >= 0);
    REQUIRE(p2u0 != s0);
    REQUIRE(p2u1 >= 0);
    REQUIRE(m.set(track, ParamId::Fx2P1, ModSource::Lfo, ModKind::Offset, 0.2f));
    {
        base::rt::ScopedRealtimeThread rt;
        m.applyBlock(bank, sink, /*rack=*/2);
    }
    CHECK_FALSE(m.stale(track, ParamId::Fx1P1));
    CHECK(m.stale(track, ParamId::Fx2P1));
    CHECK(std::fabs(bank.physicalSlot(p2u0).shell(gt)->param(0) - 0.55f) < 1e-6f);
    CHECK(std::fabs(bank.slot(s0).shell(gt)->param(0) - 0.4f) < 1e-6f);

    // Assigning unit 1 applies the latched Fx2P1 modulation on the very next block.
    REQUIRE(bank.setTrackType(2, track, 1, gt));
    REQUIRE(bank.setTrackKnob(2, track, 1, gt, 0, 0.2f));
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK_FALSE(m.stale(track, ParamId::Fx2P1));
    CHECK(std::fabs(bank.physicalSlot(p2u1).shell(gt)->param(0) - 0.4f) < 1e-6f);
    m.clear(track, ParamId::Fx2P1, ModSource::Lfo);
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.physicalSlot(p2u1).shell(gt)->param(0) - 0.2f) < 1e-6f);

    // Fx3P1 (unit 2) on rack 2.
    REQUIRE(bank.setTrackType(2, track, 2, gt));
    REQUIRE(bank.setTrackKnob(2, track, 2, gt, 0, 0.25f));
    const int p2u2 = bank.insertSlotForRack(2, track, 2);
    REQUIRE(p2u2 >= 0);
    REQUIRE(m.set(track, ParamId::Fx3P1, ModSource::Lfo, ModKind::Offset, 0.2f));
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.physicalSlot(p2u2).shell(gt)->param(0) - 0.45f) < 1e-6f);
    m.clear(track, ParamId::Fx3P1, ModSource::Lfo);
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.physicalSlot(p2u2).shell(gt)->param(0) - 0.25f) < 1e-6f);

    // Unchanged state hits !slot.dirty skip.
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.physicalSlot(p2u0).shell(gt)->param(0) - 0.55f) < 1e-6f);

    // Override keeps slot.dirty set so subsequent base changes stay overridden on rack 2 while rack 0 stays untouched.
    REQUIRE(m.set(track, ParamId::Fx1P1, ModSource::Ribbon, ModKind::Override, 0.7f));
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.physicalSlot(p2u0).shell(gt)->param(0) - 0.95f) < 1e-6f);
    REQUIRE(bank.setTrackKnob(2, track, 0, gt, 0, 0.1f));
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.physicalSlot(p2u0).shell(gt)->param(0) - 0.95f) < 1e-6f);
    CHECK(std::fabs(bank.slot(s0).shell(gt)->param(0) - 0.4f) < 1e-6f);
    m.clear(track, ParamId::Fx1P1, ModSource::Ribbon);
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.physicalSlot(p2u0).shell(gt)->param(0) - 0.35f) < 1e-6f);

    // Pending FX type change on rack 2 is detected inside applyBlock() and moves modulation cleanly.
    REQUIRE(bank.setTrackType(2, track, 0, none));
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.physicalSlot(p2u0).shell(none)->param(0) -
                    std::fmin(1.0f, bank.effectiveTrack(2, track, 0, 0) + 0.25f)) < 1e-6f);
    // Note: existing ModMatrix::applyFx only zeroes the old type on slot/rack change or empty (see test line 201).
    REQUIRE(bank.setTrackType(2, track, 0, gt));
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.physicalSlot(p2u0).shell(gt)->param(0) - 0.35f) < 1e-6f);

    // Move Track FX across explicit racks: rack 2 -> rack 3 releases rack 2 and applies rack 3.
    REQUIRE(bank.setTrackType(3, track, 0, gt));
    REQUIRE(bank.setTrackKnob(3, track, 0, gt, 0, 0.2f));
    const int p3u0 = bank.insertSlotForRack(3, track, 0);
    REQUIRE(p3u0 >= 0);
    m.applyBlock(bank, sink, /*rack=*/3);
    CHECK(std::fabs(bank.physicalSlot(p2u0).shell(gt)->param(0) - 0.1f) < 1e-6f);
    CHECK(std::fabs(bank.physicalSlot(p3u0).shell(gt)->param(0) - 0.45f) < 1e-6f);
    CHECK(std::fabs(bank.slot(s0).shell(gt)->param(0) - 0.4f) < 1e-6f);

    // Release explicit Track FX on rack 3 (empty && fxRack >= 0).
    m.clear(track, ParamId::Fx1P1, ModSource::Lfo);
    m.applyBlock(bank, sink, /*rack=*/3);
    CHECK(std::fabs(bank.physicalSlot(p3u0).shell(gt)->param(0) - 0.2f) < 1e-6f);

    // Release explicit Track FX (fxRack == 2) from legacy applyBlock(..., rack = -1).
    REQUIRE(m.set(track, ParamId::Fx1P1, ModSource::Lfo, ModKind::Offset, 0.25f));
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.physicalSlot(p2u0).shell(gt)->param(0) - 0.35f) < 1e-6f);
    m.clear(track, ParamId::Fx1P1, ModSource::Lfo);
    m.applyBlock(bank, sink, /*rack=*/-1);
    CHECK(std::fabs(bank.physicalSlot(p2u0).shell(gt)->param(0) - 0.1f) < 1e-6f);
    CHECK(std::fabs(bank.slot(s0).shell(gt)->param(0) - 0.4f) < 1e-6f);

    // Move explicit Track FX (fxRack == 2, fxSlot == p2u0 != s0) to legacy focused rack (rack = -1).
    REQUIRE(m.set(track, ParamId::Fx1P1, ModSource::Lfo, ModKind::Offset, 0.25f));
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.physicalSlot(p2u0).shell(gt)->param(0) - 0.35f) < 1e-6f);
    m.applyBlock(bank, sink, /*rack=*/-1);
    CHECK(std::fabs(bank.physicalSlot(p2u0).shell(gt)->param(0) - 0.1f) < 1e-6f);
    CHECK(std::fabs(bank.slot(s0).shell(gt)->param(0) - 0.65f) < 1e-6f);

    // Release legacy Track FX (fxRack < 0 && fxSlot >= 0) from explicit applyBlock(..., rack = 2).
    m.clear(track, ParamId::Fx1P1, ModSource::Lfo);
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.slot(s0).shell(gt)->param(0) - 0.4f) < 1e-6f);
    CHECK(std::fabs(bank.physicalSlot(p2u0).shell(gt)->param(0) - 0.1f) < 1e-6f);

    // Move legacy Track FX (fxRack < 0 && fxSlot >= 0) to explicit applyBlock(..., rack = 2).
    REQUIRE(m.set(track, ParamId::Fx1P1, ModSource::Lfo, ModKind::Offset, 0.25f));
    m.applyBlock(bank, sink, /*rack=*/-1);
    CHECK(std::fabs(bank.slot(s0).shell(gt)->param(0) - 0.65f) < 1e-6f);
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.slot(s0).shell(gt)->param(0) - 0.4f) < 1e-6f);
    CHECK(std::fabs(bank.physicalSlot(p2u0).shell(gt)->param(0) - 0.35f) < 1e-6f);

    // Clearing all three insert units on rack 2 while modulated marks slot stale again.
    REQUIRE(bank.setTrackType(2, track, 0, -1));
    REQUIRE(bank.setTrackType(2, track, 1, -1));
    REQUIRE(bank.setTrackType(2, track, 2, -1));
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(m.stale(track, ParamId::Fx1P1));
    m.clear(track, ParamId::Fx1P1, ModSource::Lfo);
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK_FALSE(m.stale(track, ParamId::Fx1P1));
    CHECK(m.activeDestinations(track) == 0);
    CHECK(sink.calls.empty());
}

TEST_CASE("mod.fx: rack-explicit Rack/SendA/SendB scopes and legacy rack=-1 routing", "[mod][fx][rack]")
{
    FxSlotBank bank;
    banktest::build(bank);
    const int gtInsert = typeOf(bank, "gainTest");
    const int noneInsert = typeOf(bank, "none");
    const int gtSend = fx::typeIndexOf(bank.types(fx::SlotKind::Send), "gainTest");
    const int noneSend = fx::typeIndexOf(bank.types(fx::SlotKind::Send), "none");
    REQUIRE(gtInsert >= 0);
    REQUIRE(noneInsert >= 0);
    REQUIRE(gtSend >= 0);
    REQUIRE(noneSend >= 0);
    REQUIRE(bank.focusedRack() == 0);

    const int track = 1;
    const int rack0 = engine::fxbank::rackSlot(0, 0);
    const int rack2 = engine::fxbank::rackSlot(2, 0);
    const int rack3 = engine::fxbank::rackSlot(3, 0);
    const int sendA0 = engine::fxbank::sendASlot(0);
    const int sendB0 = engine::fxbank::sendBSlot(0);
    bank.setType(rack0, gtInsert);
    bank.setKnob(rack0, gtInsert, 0, 0.5f);

    ModMatrix m;
    m.prepare();
    RackAwareSink sink;

    // Rack scope: empty slot waits (stale), then applies only to rack 2 while rack 0 stays untouched.
    REQUIRE(m.set(track, ParamId::RackFx1P1, ModSource::Lfo, ModKind::Offset, 0.2f));
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(m.stale(track, ParamId::RackFx1P1));
    CHECK(std::fabs(bank.slot(rack0).shell(gtInsert)->param(0) - 0.5f) < 1e-6f);

    bank.setType(rack2, gtInsert);
    bank.setKnob(rack2, gtInsert, 0, 0.3f);
    {
        base::rt::ScopedRealtimeThread rt;
        m.applyBlock(bank, sink, /*rack=*/2);
    }
    CHECK_FALSE(m.stale(track, ParamId::RackFx1P1));
    CHECK(std::fabs(bank.slot(rack2).shell(gtInsert)->param(0) - 0.5f) < 1e-6f);
    CHECK(std::fabs(bank.slot(rack0).shell(gtInsert)->param(0) - 0.5f) < 1e-6f);

    // Unchanged state skips cleanly; Override tracks effective base changes.
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.slot(rack2).shell(gtInsert)->param(0) - 0.5f) < 1e-6f);
    REQUIRE(m.set(track, ParamId::RackFx1P1, ModSource::Ribbon, ModKind::Override, 0.65f));
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.slot(rack2).shell(gtInsert)->param(0) - 0.85f) < 1e-6f);
    bank.setKnob(rack2, gtInsert, 0, 0.1f);
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.slot(rack2).shell(gtInsert)->param(0) - 0.85f) < 1e-6f);
    m.clear(track, ParamId::RackFx1P1, ModSource::Ribbon);
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.slot(rack2).shell(gtInsert)->param(0) - 0.3f) < 1e-6f);

    // Move Rack scope from rack 2 to rack 3 (releases rack 2 via setSlotModulation and applies rack 3).
    bank.setType(rack3, gtInsert);
    bank.setKnob(rack3, gtInsert, 0, 0.2f);
    m.applyBlock(bank, sink, /*rack=*/3);
    CHECK(std::fabs(bank.slot(rack2).shell(gtInsert)->param(0) - 0.1f) < 1e-6f);
    CHECK(std::fabs(bank.slot(rack3).shell(gtInsert)->param(0) - 0.4f) < 1e-6f);
    CHECK(std::fabs(bank.slot(rack0).shell(gtInsert)->param(0) - 0.5f) < 1e-6f);

    // Pending FX type change on rack 3 moves modulation to the new effect (matching line 201).
    bank.setType(rack3, noneInsert);
    m.applyBlock(bank, sink, /*rack=*/3);
    CHECK(std::fabs(bank.slot(rack3).shell(noneInsert)->param(0) - std::fmin(1.0f, bank.effective(rack3, 0) + 0.2f)) <
          1e-6f);
    // Note: existing ModMatrix::applyFx only zeroes the old type on slot/rack change or empty (see test line 201).
    m.clear(track, ParamId::RackFx1P1, ModSource::Lfo);
    m.applyBlock(bank, sink, /*rack=*/3);
    CHECK(std::fabs(bank.slot(rack3).shell(noneInsert)->param(0) - bank.stored(rack3, noneInsert, 0)) < 1e-6f);

    // SendA scope with rack = 2: empty wait, offset, override across base change, pending retype, release.
    REQUIRE(m.set(track, ParamId::SendAFx1P1, ModSource::Lfo, ModKind::Offset, 0.15f));
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(m.stale(track, ParamId::SendAFx1P1));
    bank.setType(sendA0, gtSend);
    bank.setKnob(sendA0, gtSend, 0, 0.4f);
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK_FALSE(m.stale(track, ParamId::SendAFx1P1));
    CHECK(std::fabs(bank.slot(sendA0).shell(gtSend)->param(0) - 0.55f) < 1e-6f);
    REQUIRE(m.set(track, ParamId::SendAFx1P1, ModSource::Ribbon, ModKind::Override, 0.7f));
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.slot(sendA0).shell(gtSend)->param(0) - 0.85f) < 1e-6f);
    bank.setKnob(sendA0, gtSend, 0, 0.1f);
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.slot(sendA0).shell(gtSend)->param(0) - 0.85f) < 1e-6f);
    bank.setType(sendA0, noneSend);
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.slot(sendA0).shell(noneSend)->param(0) - 0.85f) < 1e-6f);
    m.clear(track, ParamId::SendAFx1P1, ModSource::Ribbon);
    m.clear(track, ParamId::SendAFx1P1, ModSource::Lfo);
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.slot(sendA0).shell(noneSend)->param(0) - bank.stored(sendA0, noneSend, 0)) < 1e-6f);

    // SendB scope with rack = 2: offset and release.
    bank.setType(sendB0, gtSend);
    bank.setKnob(sendB0, gtSend, 0, 0.25f);
    REQUIRE(m.set(track, ParamId::SendBFx1P1, ModSource::Lfo, ModKind::Offset, 0.3f));
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.slot(sendB0).shell(gtSend)->param(0) - 0.55f) < 1e-6f);
    m.clear(track, ParamId::SendBFx1P1, ModSource::Lfo);
    m.applyBlock(bank, sink, /*rack=*/2);
    CHECK(std::fabs(bank.slot(sendB0).shell(gtSend)->param(0) - 0.25f) < 1e-6f);

    // Legacy rack = -1 routing exercises logicalFxSlotOf() for Rack, SendA, and SendB.
    bank.setType(sendA0, gtSend);
    bank.setKnob(sendA0, gtSend, 0, 0.3f);
    REQUIRE(m.set(track, ParamId::RackFx1P1, ModSource::Lfo, ModKind::Offset, 0.2f));
    REQUIRE(m.set(track, ParamId::SendAFx1P1, ModSource::Lfo, ModKind::Offset, 0.1f));
    REQUIRE(m.set(track, ParamId::SendBFx1P1, ModSource::Lfo, ModKind::Offset, 0.15f));
    m.applyBlock(bank, sink, /*rack=*/-1);
    CHECK(std::fabs(bank.slot(rack0).shell(gtInsert)->param(0) - 0.7f) < 1e-6f);
    CHECK(std::fabs(bank.slot(rack2).shell(gtInsert)->param(0) - 0.1f) < 1e-6f);
    CHECK(std::fabs(bank.slot(sendA0).shell(gtSend)->param(0) - 0.4f) < 1e-6f);
    CHECK(std::fabs(bank.slot(sendB0).shell(gtSend)->param(0) - 0.4f) < 1e-6f);
    m.clear(track, ModSource::Lfo);
    m.applyBlock(bank, sink, /*rack=*/-1);
    CHECK(std::fabs(bank.slot(rack0).shell(gtInsert)->param(0) - 0.5f) < 1e-6f);
    CHECK(std::fabs(bank.slot(sendA0).shell(gtSend)->param(0) - 0.3f) < 1e-6f);
    CHECK(std::fabs(bank.slot(sendB0).shell(gtSend)->param(0) - 0.25f) < 1e-6f);
    CHECK(m.activeDestinations(track) == 0);
    CHECK(sink.calls.empty());
}
