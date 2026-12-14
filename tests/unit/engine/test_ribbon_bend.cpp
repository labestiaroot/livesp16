// engine::mod::Ribbon Mode::Pitch bend path on Plugin tracks (focusedRack, hysteresis,
// spring-back release, scopes, fuzz, RT 0-alloc, Repeat ordering and STOP).
#include "base/rt/RealtimeContract.h"
#include "engine/BlockContext.h"
#include "engine/mod/ModMatrix.h"
#include "engine/mod/Ribbon.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <limits>
#include <span>
#include <vector>

using engine::mod::Ribbon;
using Mode = engine::mod::RibbonMode;
using ApplyTo = engine::mod::RibbonApplyTo;
using engine::notes::NoteEvent;
using engine::notes::NoteKind;
using engine::notes::NoteSource;

namespace
{
Ribbon makeRibbon(double rate = 44100.0)
{
    Ribbon r;
    r.prepare(rate);
    return r;
}

engine::BlockContext block(long n, double bpm, bool playing, double rate = 44100.0)
{
    engine::BlockContext c {};
    c.sampleRate = rate;
    c.frames = engine::kBlockFrames;
    c.bpm = bpm;
    c.playing = playing;
    const double ppf = bpm / (60.0 * rate);
    c.ppqStart = playing ? static_cast<double>(n) * engine::kBlockFrames * ppf : 0.0;
    c.ppqEnd = playing ? static_cast<double>(n + 1) * engine::kBlockFrames * ppf : 0.0;
    return c;
}

NoteEvent padEvent(int track, bool press, int velocity = 100, int frame = 0, int rack = 0)
{
    NoteEvent e {};
    e.rack = static_cast<std::uint8_t>(rack);
    e.track = static_cast<std::uint8_t>(track);
    e.velocity = static_cast<std::uint8_t>(press ? velocity : 0);
    e.kind = press ? NoteKind::On : NoteKind::Off;
    e.source = NoteSource::Pad;
    e.frame = static_cast<std::uint8_t>(frame);
    return e;
}

struct Sink
{
    std::vector<NoteEvent> events;
    bool push(const NoteEvent& e) noexcept
    {
        events.push_back(e);
        return true;
    }
    void clear() { events.clear(); }
};

int bendEventsFor(const Sink& s, int track, int rack, float* outValue = nullptr)
{
    int n = 0;
    for (const auto& e : s.events)
    {
        if (e.kind == NoteKind::Bend && e.track == track && e.rack == rack)
        {
            ++n;
            if (outValue != nullptr)
                *outValue = e.value;
        }
    }
    return n;
}
} // namespace

TEST_CASE("ribbon.bend: Mode::Pitch maps 0/-2st 64/0st 127/+2st on Plugin", "[ribbon][bend][pitch]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Pitch);
    r.setApplyTo(ApplyTo::AllTracks);
    r.setFocusedRack(0);
    const std::uint16_t plugMask = 1u << 2;
    Sink s;
    engine::BlockContext ctx = block(0, 120.0, false);

    r.onStrip(0, true);
    s.clear();
    r.collectExpression(ctx, s, plugMask);
    float v = 99.0f;
    REQUIRE(bendEventsFor(s, 2, 0, &v) == 1);
    CHECK(v == Catch::Approx(-2.0f));

    r.onStrip(64, true);
    s.clear();
    r.collectExpression(ctx, s, plugMask);
    REQUIRE(bendEventsFor(s, 2, 0, &v) == 1);
    CHECK(v == Catch::Approx(0.0f));

    r.onStrip(127, true);
    s.clear();
    r.collectExpression(ctx, s, plugMask);
    REQUIRE(bendEventsFor(s, 2, 0, &v) == 1);
    CHECK(v == Catch::Approx(2.0f));
}

TEST_CASE("ribbon.bend: clamp +-2400c still +-2st and hysteresis suppresses spam", "[ribbon][bend][clamp]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Pitch);
    r.setApplyTo(ApplyTo::AllTracks);
    r.setFocusedRack(0);
    r.setPitchRange(-2400, 2400);
    const std::uint16_t plugMask = 1u << 1;
    Sink s;
    engine::BlockContext ctx = block(0, 120.0, false);

    r.onStrip(0, true);
    s.clear();
    r.collectExpression(ctx, s, plugMask);
    float v = 0.0f;
    REQUIRE(bendEventsFor(s, 1, 0, &v) == 1);
    CHECK(v == Catch::Approx(-2.0f));

    // Same position again: no new Bend (hysteresis).
    s.clear();
    r.collectExpression(ctx, s, plugMask);
    CHECK(bendEventsFor(s, 1, 0) == 0);

    r.onStrip(127, true);
    s.clear();
    r.collectExpression(ctx, s, plugMask);
    REQUIRE(bendEventsFor(s, 1, 0, &v) == 1);
    CHECK(v == Catch::Approx(2.0f));
    s.clear();
    r.collectExpression(ctx, s, plugMask);
    CHECK(bendEventsFor(s, 1, 0) == 0);
}

TEST_CASE("ribbon.bend: single spring-back Bend=0 on release, HOLD off and mode change", "[ribbon][bend][release]")
{
    auto runRelease = [](Mode switchTo, bool useHoldOff) {
        auto r = makeRibbon();
        r.setMode(Mode::Pitch);
        r.setApplyTo(ApplyTo::AllTracks);
        r.setFocusedRack(0);
        const std::uint16_t plugMask = 1u << 4;
        Sink s;
        engine::BlockContext ctx = block(0, 120.0, false);
        r.onStrip(0, true);
        s.clear();
        r.collectExpression(ctx, s, plugMask);
        REQUIRE(bendEventsFor(s, 4, 0) == 1);

        if (useHoldOff)
        {
            r.setHold(true);
            r.onStrip(0, false); // latched under HOLD: still engaged, no release yet
            s.clear();
            r.collectExpression(ctx, s, plugMask);
            // Latched value stays: either a held repeat of the same value (0 new) or the same bend;
            // crucially no 0.0 release while latched.
            for (const auto& e : s.events)
                if (e.kind == NoteKind::Bend && e.track == 4)
                    CHECK(e.value != Catch::Approx(0.0f));
            r.setHold(false); // HOLD off releases everything
        }
        else if (switchTo == Mode::Pitch)
        {
            r.onStrip(0, false); // Release without HOLD springs back
        }
        else
        {
            // Mode change cancels HOLD and springs back (Repeat/User1/Scratch).
            r.setMode(switchTo);
        }
        s.clear();
        r.collectExpression(ctx, s, plugMask);
        float v = 99.0f;
        REQUIRE(bendEventsFor(s, 4, 0, &v) == 1);
        CHECK(v == Catch::Approx(0.0f));
        // Mandatory single: a second frame emits nothing.
        s.clear();
        r.collectExpression(ctx, s, plugMask);
        CHECK(bendEventsFor(s, 4, 0) == 0);
    };

    runRelease(Mode::Pitch, false);
    runRelease(Mode::Pitch, true);
    runRelease(Mode::Repeat, false);
    runRelease(Mode::User1, false);
    runRelease(Mode::Scratch, false);
}

TEST_CASE("ribbon.bend: scopes HeldPads/Selected/All filter to Plugin on focusedRack", "[ribbon][bend][scopes]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Pitch);
    r.setFocusedRack(3);
    engine::notes::PadState pads {};
    pads.mode = engine::notes::PadMode::Play;
    pads.selected = 2;
    Sink s;
    engine::BlockContext ctx = block(0, 120.0, false);

    // HeldPads: hold pad on track 2 rack 3 only.
    r.setApplyTo(ApplyTo::HeldPads);
    {
        std::array<NoteEvent, 1> obs {padEvent(2, true, 100, 0, 3)};
        r.observe(obs, pads);
    }
    // Other rack's pad must not count (rack 0 ignored: focusedRack_==3).
    {
        std::array<NoteEvent, 1> obs {padEvent(5, true, 100, 0, 0)};
        r.observe(obs, pads);
    }
    const std::uint16_t plugMask = static_cast<std::uint16_t>((1u << 2) | (1u << 5));
    r.onStrip(0, true);
    s.clear();
    r.collectExpression(ctx, s, plugMask);
    CHECK(bendEventsFor(s, 2, 3) == 1);
    // Track 5 held on wrong rack: no bend for it.
    CHECK(bendEventsFor(s, 5, 0) == 0);
    CHECK(bendEventsFor(s, 5, 3) == 0);

    // Sample untouched: mask excludes track 7 even if held.
    {
        std::array<NoteEvent, 1> obs {padEvent(7, true, 100, 0, 3)};
        r.observe(obs, pads);
    }
    const std::uint16_t plugOnly2 = 1u << 2;
    s.clear();
    // Need a fresh bend value to force emission (move strip).
    r.onStrip(127, true);
    r.collectExpression(ctx, s, plugOnly2);
    CHECK(bendEventsFor(s, 2, 3) == 1);
    CHECK(bendEventsFor(s, 7, 3) == 0);

    // Selected: only selected track 2 even with All held.
    r.setApplyTo(ApplyTo::SelectedTrack);
    pads.selected = 2;
    {
        std::array<NoteEvent, 0> empty {};
        r.observe(empty, pads);
    }
    r.onStrip(0, true);
    s.clear();
    r.collectExpression(ctx, s, 0xFFFFu);
    CHECK(bendEventsFor(s, 2, 3) == 1);
    CHECK(bendEventsFor(s, 7, 3) == 0);

    // AllTracks with Plugin mask: only masked tracks.
    r.setApplyTo(ApplyTo::AllTracks);
    {
        std::array<NoteEvent, 0> empty {};
        r.observe(empty, pads);
    }
    r.onStrip(64, true); // centre 0.0: move to 127 (+2st) so both track 2 (was -2st) and track 4 (was 0) emit
    r.onStrip(127, true);
    s.clear();
    const std::uint16_t mask24 = static_cast<std::uint16_t>((1u << 2) | (1u << 4));
    r.collectExpression(ctx, s, mask24);
    CHECK(bendEventsFor(s, 2, 3) == 1);
    CHECK(bendEventsFor(s, 4, 3) == 1);
    CHECK(bendEventsFor(s, 3, 3) == 0);
}

TEST_CASE("ribbon.bend: boundary fuzzing and RT 0-alloc", "[ribbon][bend][fuzz][rt]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Pitch);
    r.setApplyTo(ApplyTo::AllTracks);
    r.setFocusedRack(0);
    Sink s;
    engine::BlockContext ctx = block(0, 120.0, false);

    // pos<0 clamps to 0 (-2st), pos>127 clamps to 127 (+2st).
    r.onStrip(-5, true);
    CHECK(r.position() == 0);
    s.clear();
    r.collectExpression(ctx, s, 1u << 0);
    float v = 0.0f;
    REQUIRE(bendEventsFor(s, 0, 0, &v) == 1);
    CHECK(v == Catch::Approx(-2.0f));

    r.onStrip(200, true);
    CHECK(r.position() == 127);
    s.clear();
    r.collectExpression(ctx, s, 1u << 0);
    REQUIRE(bendEventsFor(s, 0, 0, &v) == 1);
    CHECK(v == Catch::Approx(2.0f));

    // NaN/Inf item range clamps to 0 without crashing.
    engine::mod::Ribbon::UserItem nanItem {};
    nanItem.target = static_cast<params::ParamId>(1);
    nanItem.bottom01 = std::numeric_limits<float>::quiet_NaN();
    nanItem.top01 = std::numeric_limits<float>::infinity();
    r.setItem(0, 0, nanItem);
    CHECK(r.item(0, 0).bottom01 == Catch::Approx(0.0f));
    CHECK(r.item(0, 0).top01 == Catch::Approx(0.0f));
    engine::mod::Ribbon::UserItem infItem {};
    infItem.target = static_cast<params::ParamId>(1);
    infItem.bottom01 = -std::numeric_limits<float>::infinity();
    infItem.top01 = std::numeric_limits<float>::quiet_NaN();
    r.setItem(1, 3, infItem);
    CHECK(r.item(1, 3).bottom01 == Catch::Approx(0.0f));

    // track>=16 ignored cleanly.
    r.onPressure(16, 100);
    r.onPressure(99, 100);
    r.onPressure(-1, 100);
    r.onPitchBend(16, 8192);
    r.onPitchBend(99, 0);
    s.clear();
    r.collectExpression(ctx, s, 0xFFFFu);
    // No crash; existing track 0 bend still exactly one (hysteresis: already at +2 so none new).
    CHECK(bendEventsFor(s, 16, 0) == 0);

    // RT 0-alloc: strip + expression + mods + publish under realtime thread.
    struct RtSink
    {
        std::array<NoteEvent, 64> events {};
        int count = 0;
        bool push(const NoteEvent& e) noexcept
        {
            if (count >= static_cast<int>(events.size()))
                return false;
            events[static_cast<std::size_t>(count++)] = e;
            return true;
        }
    };
    const auto before = base::rt::violationCount();
    {
        base::rt::ScopedRealtimeThread rt;
        r.onStrip(10, true);
        RtSink rtSink;
        r.collectExpression(ctx, rtSink, 0xFFFFu);
        auto pushT = [&](int, int, const engine::mod::StripPlugMod&) noexcept {};
        auto pushF = [&](int, const engine::mod::StripPlugMod&) noexcept {};
        r.collectStripMods(pushT, pushF, 0xFFFFu);
        std::array<NoteEvent, Ribbon::kMaxHits> hits {};
        r.collectHits(ctx, hits);
    }
    CHECK(base::rt::violationCount() == before);
}

TEST_CASE("ribbon.bend: Mode::Repeat Off->On order in same frame and STOP->stopRepeats", "[ribbon][repeat][order]")
{
    auto r = makeRibbon();
    engine::notes::PadState pads {};
    pads.mode = engine::notes::PadMode::Play;
    pads.selected = 1;
    std::array<NoteEvent, Ribbon::kMaxHits> hits {};

    // Off->On in the same frame: end in Repeat engaged with contact.
    r.setMode(Mode::Pitch);
    r.setMode(Mode::Repeat);
    r.onStrip(96, true); // 1/32 zone
    {
        std::array<NoteEvent, 1> obs {padEvent(1, true, 100)};
        r.observe(obs, pads);
    }
    int n = r.collectHits(block(0, 120.0, true), hits);
    // Stopped transport free-runs: first hit one interval later, so block 0 may be 0;
    // run a few blocks and require at least one hit (engaged).
    int total = n;
    for (long b = 1; b < 50 && total == 0; ++b)
    {
        total += r.collectHits(block(b, 120.0, false), hits);
        r.observe({}, pads);
    }
    CHECK(total >= 1);

    // STOP: stopRepeats silences until a fresh strip press.
    r.stopRepeats();
    int after = 0;
    for (long b = 50; b < 120; ++b)
    {
        after += r.collectHits(block(b, 120.0, false), hits);
        r.observe({}, pads);
    }
    CHECK(after == 0);

    // Fresh touch re-arms.
    r.onStrip(96, false);
    r.onStrip(96, true);
    int rearmed = 0;
    for (long b = 120; b < 200; ++b)
    {
        rearmed += r.collectHits(block(b, 120.0, false), hits);
        r.observe({}, pads);
    }
    CHECK(rearmed >= 1);
}
