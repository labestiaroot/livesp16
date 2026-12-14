// Ribbon::collectStripMods + StripPlugModSpsc/StripPlugModBus for ClapTrack & ClapFx
// (Track/Rack/Send/Master) with kStripModRelease on release/HOLD off/mode change/target change.
#include "base/rt/RealtimeContract.h"
#include "engine/fx/FxSlotState.h"
#include "engine/mod/Ribbon.h"
#include "engine/mod/StripPluginMod.h"

#include <catch_amalgamated.hpp>

#include <vector>

using engine::mod::Ribbon;
using engine::mod::StripPlugMod;
using engine::mod::StripPlugModBus;
using engine::mod::StripPlugModSpsc;
using Mode = engine::mod::RibbonMode;
using ApplyTo = engine::mod::RibbonApplyTo;

namespace
{
Ribbon makeRibbon()
{
    Ribbon r;
    r.prepare(44100.0);
    return r;
}

Ribbon::UserItem clapTrackItem(std::uint32_t clapId, float bottom = 0.0f, float top = 1.0f)
{
    Ribbon::UserItem it {};
    it.target = engine::mod::kNoDest;
    it.bottom01 = bottom;
    it.top01 = top;
    it.plugKind = engine::mod::RibbonPlugKind::ClapTrack;
    it.clapId = clapId;
    it.flags = 1u; // modulatable hint
    return it;
}

Ribbon::UserItem clapFxItem(std::uint32_t clapId, int slot, float bottom = 0.0f, float top = 1.0f)
{
    Ribbon::UserItem it {};
    it.target = engine::mod::kNoDest;
    it.bottom01 = bottom;
    it.top01 = top;
    it.plugKind = engine::mod::RibbonPlugKind::ClapFx;
    it.clapId = clapId;
    it.scope = static_cast<std::uint16_t>(slot);
    it.flags = 0u;
    return it;
}

struct Collected
{
    struct T
    {
        int rack, track;
        StripPlugMod ev;
    };
    struct F
    {
        int slot;
        StripPlugMod ev;
    };
    std::vector<T> tracks;
    std::vector<F> fxs;
    void pushTrack(int rack, int track, const StripPlugMod& ev) { tracks.push_back({rack, track, ev}); }
    void pushFx(int slot, const StripPlugMod& ev) { fxs.push_back({slot, ev}); }
    void clear()
    {
        tracks.clear();
        fxs.clear();
    }
};
} // namespace

TEST_CASE("strip.spsc: push/pop FIFO, full refusal and clear are RT-safe", "[strip][spsc][rt]")
{
    StripPlugModSpsc<4> q;
    StripPlugMod a {}, b {};
    a.clapId = 1;
    b.clapId = 2;
    const auto before = base::rt::violationCount();
    {
        base::rt::ScopedRealtimeThread rt;
        CHECK(q.push(a));
        CHECK(q.push(b));
        StripPlugMod out {};
        CHECK(q.pop(out));
        CHECK(out.clapId == 1);
        CHECK(q.pop(out));
        CHECK(out.clapId == 2);
        CHECK_FALSE(q.pop(out));
        // Fill to capacity 4, fifth refuses.
        for (int i = 0; i < 4; ++i)
        {
            StripPlugMod e {};
            e.clapId = static_cast<std::uint32_t>(10 + i);
            CHECK(q.push(e));
        }
        StripPlugMod extra {};
        CHECK_FALSE(q.push(extra));
        q.clear();
        CHECK_FALSE(q.pop(out));
    }
    CHECK(base::rt::violationCount() == before);
}

TEST_CASE("strip.bus: pushFx/popFx per slot with targetSceneFx and bounds", "[strip][bus]")
{
    StripPlugModBus bus;
    StripPlugMod ev {};
    ev.clapId = 7;
    ev.scene = 3;
    const int slot = engine::fxbank::insertSlot(2, 0);
    CHECK(bus.pushFx(slot, ev));
    CHECK(bus.targetSceneFx(slot) == 3);
    StripPlugMod out {};
    CHECK(bus.popFx(slot, out));
    CHECK(out.clapId == 7);
    CHECK_FALSE(bus.popFx(slot, out));
    CHECK_FALSE(bus.pushFx(-1, ev));
    CHECK_FALSE(bus.pushFx(9999, ev));
    CHECK_FALSE(bus.popFx(-1, out));
    CHECK(bus.targetSceneFx(-1) == 0xFFu);
}

TEST_CASE("strip.claptrack: active while touched, release on strip release", "[strip][claptrack]")
{
    auto r = makeRibbon();
    r.setMode(Mode::User1);
    r.setApplyTo(ApplyTo::AllTracks);
    r.setFocusedRack(0);
    r.setItem(0, 0, clapTrackItem(42));
    Collected c;
    auto pushT = [&](int rack, int track, const StripPlugMod& ev) { c.pushTrack(rack, track, ev); };
    auto pushF = [&](int slot, const StripPlugMod& ev) { c.pushFx(slot, ev); };

    r.onStrip(64, true);
    c.clear();
    r.collectStripMods(pushT, pushF, 0xFFFFu);
    REQUIRE_FALSE(c.tracks.empty());
    for (const auto& t : c.tracks)
    {
        CHECK(t.ev.clapId == 42);
        CHECK((t.ev.flags & engine::mod::kStripModRelease) == 0);
        CHECK((t.ev.flags & engine::mod::kStripModActive) != 0);
        CHECK(t.ev.scope == engine::mod::StripPlugScope::TrackInstrument);
    }

    // Release: spring-back release with value 0.0 and kStripModRelease.
    r.onStrip(64, false);
    c.clear();
    r.collectStripMods(pushT, pushF, 0xFFFFu);
    REQUIRE_FALSE(c.tracks.empty());
    for (const auto& t : c.tracks)
    {
        CHECK(t.ev.clapId == 42);
        CHECK(t.ev.value01 == Catch::Approx(0.0f));
        CHECK((t.ev.flags & engine::mod::kStripModRelease) != 0);
    }
    // Second frame: single release only.
    c.clear();
    r.collectStripMods(pushT, pushF, 0xFFFFu);
    CHECK(c.tracks.empty());
}

TEST_CASE("strip.claptrack: HOLD off, mode change and target change release", "[strip][release]")
{
    auto r = makeRibbon();
    r.setMode(Mode::User1);
    r.setApplyTo(ApplyTo::AllTracks);
    r.setFocusedRack(1);
    r.setItem(0, 0, clapTrackItem(11));
    Collected c;
    auto pushT = [&](int rack, int track, const StripPlugMod& ev) { c.pushTrack(rack, track, ev); };
    auto pushF = [&](int slot, const StripPlugMod& ev) { c.pushFx(slot, ev); };

    // HOLD on: latched after release, HOLD off releases.
    r.setHold(true);
    r.onStrip(100, true);
    c.clear();
    r.collectStripMods(pushT, pushF, 1u << 3);
    REQUIRE_FALSE(c.tracks.empty());
    r.onStrip(100, false); // latched at same position: hysteresis avoids redundant re-emission
    c.clear();
    r.collectStripMods(pushT, pushF, 1u << 3);
    CHECK(c.tracks.empty());
    r.setHold(false); // HOLD off releases everything
    c.clear();
    r.collectStripMods(pushT, pushF, 1u << 3);
    REQUIRE_FALSE(c.tracks.empty());
    CHECK((c.tracks.front().ev.flags & engine::mod::kStripModRelease) != 0);

    // Mode change releases.
    r.setHold(false);
    r.setMode(Mode::User1);
    r.onStrip(100, true);
    c.clear();
    r.collectStripMods(pushT, pushF, 1u << 3);
    REQUIRE_FALSE(c.tracks.empty());
    r.setMode(Mode::User2);
    c.clear();
    r.collectStripMods(pushT, pushF, 1u << 3);
    REQUIRE_FALSE(c.tracks.empty());
    CHECK((c.tracks.front().ev.flags & engine::mod::kStripModRelease) != 0);

    // Target change (clapId) releases old and starts new.
    r.setMode(Mode::User1);
    r.setItem(0, 0, clapTrackItem(11));
    r.onStrip(100, true);
    c.clear();
    r.collectStripMods(pushT, pushF, 1u << 3);
    REQUIRE_FALSE(c.tracks.empty());
    r.setItem(0, 0, clapTrackItem(99));
    c.clear();
    r.collectStripMods(pushT, pushF, 1u << 3);
    bool sawRelease11 = false, sawActive99 = false;
    for (const auto& t : c.tracks)
    {
        if (t.ev.clapId == 11 && (t.ev.flags & engine::mod::kStripModRelease) != 0)
            sawRelease11 = true;
        if (t.ev.clapId == 99 && (t.ev.flags & engine::mod::kStripModRelease) == 0)
            sawActive99 = true;
    }
    CHECK(sawRelease11);
    CHECK(sawActive99);
}

TEST_CASE("strip.clapfx: Track/Rack/Send/Master slots with release", "[strip][clapfx]")
{
    auto r = makeRibbon();
    r.setMode(Mode::User1);
    r.setApplyTo(ApplyTo::AllTracks);
    r.setFocusedRack(2);
    const int trackSlot = engine::fxbank::insertSlot(1, 0);
    const int rackSlot = engine::fxbank::rackSlot(2, 0);
    const int sendSlot = engine::fxbank::sendBusSlot(0, 0);
    const int masterSlot = engine::fxbank::masterSlot(0);
    // Use four USER items, one per tier.
    r.setItem(0, 0, clapFxItem(101, trackSlot));
    r.setItem(0, 1, clapFxItem(102, rackSlot));
    r.setItem(0, 2, clapFxItem(103, sendSlot));
    r.setItem(0, 3, clapFxItem(104, masterSlot));
    Collected c;
    auto pushT = [&](int rack, int track, const StripPlugMod& ev) { c.pushTrack(rack, track, ev); };
    auto pushF = [&](int slot, const StripPlugMod& ev) { c.pushFx(slot, ev); };

    r.onStrip(90, true);
    c.clear();
    r.collectStripMods(pushT, pushF, 0xFFFFu);
    CHECK(c.tracks.empty()); // no ClapTrack items engaged
    REQUIRE(c.fxs.size() == 4);
    for (const auto& f : c.fxs)
        CHECK((f.ev.flags & engine::mod::kStripModActive) != 0);

    // Release all four with kStripModRelease +0.0.
    r.onStrip(90, false);
    c.clear();
    r.collectStripMods(pushT, pushF, 0xFFFFu);
    REQUIRE(c.fxs.size() == 4);
    for (const auto& f : c.fxs)
    {
        CHECK(f.ev.value01 == Catch::Approx(0.0f));
        CHECK((f.ev.flags & engine::mod::kStripModRelease) != 0);
    }
    c.clear();
    r.collectStripMods(pushT, pushF, 0xFFFFu);
    CHECK(c.fxs.empty());

    // Target change on one slot releases only that slot.
    r.onStrip(90, true);
    c.clear();
    r.collectStripMods(pushT, pushF, 0xFFFFu);
    REQUIRE(c.fxs.size() == 4);
    r.setItem(0, 1, clapFxItem(999, rackSlot));
    c.clear();
    r.collectStripMods(pushT, pushF, 0xFFFFu);
    bool released102 = false;
    for (const auto& f : c.fxs)
        if (f.ev.clapId == 102 && (f.ev.flags & engine::mod::kStripModRelease) != 0)
            released102 = true;
    CHECK(released102);
}

TEST_CASE("strip.midicc: Ribbon::collectExpression emits NoteKind::Cc for 0..119 with hysteresis and mask",
          "[strip][midicc]")
{
    auto r = makeRibbon();
    r.setMode(Mode::User1);
    r.setApplyTo(ApplyTo::AllTracks);
    r.setFocusedRack(2);
    Ribbon::UserItem cc {};
    cc.target = engine::mod::kNoDest;
    cc.plugKind = engine::mod::RibbonPlugKind::MidiCc;
    cc.ccNo = 74;
    cc.channel = 3;
    cc.bottom01 = 0.0f;
    cc.top01 = 1.0f;
    r.setItem(0, 0, cc);
    Ribbon::UserItem badCc = cc;
    badCc.ccNo = 120; // > 119 must not emit
    r.setItem(0, 1, badCc);

    struct Sink
    {
        std::vector<engine::notes::NoteEvent> evs;
        bool push(const engine::notes::NoteEvent& e)
        {
            evs.push_back(e);
            return true;
        }
    } s;
    engine::BlockContext ctx {};
    ctx.sampleRate = 44100.0;
    ctx.frames = engine::kBlockFrames;

    r.onStrip(127, true);
    r.collectExpression(ctx, s, 1u << 4);
    REQUIRE(s.evs.size() == 1);
    CHECK(s.evs[0].kind == engine::notes::NoteKind::Cc);
    CHECK(s.evs[0].rack == 2);
    CHECK(s.evs[0].track == 4);
    CHECK(s.evs[0].key == 74);
    CHECK(s.evs[0].channel == 2); // 1-based channel 3 -> 0-based 2
    CHECK(s.evs[0].value == Catch::Approx(127.0f));

    // Same position: hysteresis prevents spam.
    s.evs.clear();
    r.collectExpression(ctx, s, 1u << 4);
    CHECK(s.evs.empty());

    // Position 0 emits CC value 0.
    r.onStrip(0, true);
    r.collectExpression(ctx, s, 1u << 4);
    REQUIRE(s.evs.size() == 1);
    CHECK(s.evs[0].key == 74);
    CHECK(s.evs[0].value == Catch::Approx(0.0f));
}
