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
    CHECK_FALSE(m.set(0, static_cast<ParamId>(engine::mod::kModDestsPerTrack), ModSource::Ribbon, ModKind::Override, 0.5f));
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
