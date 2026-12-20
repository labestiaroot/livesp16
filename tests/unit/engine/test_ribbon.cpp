// engine::mod::Ribbon (RIB-001…007/010; ported from v1 test_ribbon_engine): the laws, PITCH / USER through the
// matrix's set / clear, HOLD, the pad rule, REPEAT on the transport grid and free-running, pressure, the LED mask.
#include "base/rt/RealtimeContract.h"
#include "engine/mod/ModMatrix.h"
#include "engine/mod/Ribbon.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <map>
#include <tuple>
#include <vector>

using engine::mod::ModKind;
using engine::mod::ModSource;
using engine::mod::Ribbon;
using Mode = engine::mod::RibbonMode;
using ApplyTo = engine::mod::RibbonApplyTo;
using params::ParamId;
using engine::notes::NoteEvent;
using engine::notes::NoteKind;
using engine::notes::NoteSource;

namespace
{
// A ModMatrix stand-in with the set / clear signatures Ribbon::publish uses.
struct FakeMatrix
{
    struct Entry
    {
        ModKind kind;
        float value;
    };
    std::map<std::tuple<int, int, int>, Entry> live; // (track, dest, source)
    int sets = 0, clears = 0;
    int capacity = 1000; // set() refuses beyond this many live entries
    bool set(int track, ParamId dest, ModSource src, ModKind kind, float value) noexcept
    {
        const auto key = std::make_tuple(track, static_cast<int>(dest), static_cast<int>(src));
        if (! live.count(key) && static_cast<int>(live.size()) >= capacity)
            return false;
        live[key] = {kind, value};
        ++sets;
        return true;
    }
    void clear(int track, ParamId dest, ModSource src) noexcept
    {
        live.erase(std::make_tuple(track, static_cast<int>(dest), static_cast<int>(src)));
        ++clears;
    }
    const Entry* at(int track, ParamId dest, ModSource src = ModSource::Ribbon) const
    {
        const auto it = live.find(std::make_tuple(track, static_cast<int>(dest), static_cast<int>(src)));
        return it == live.end() ? nullptr : &it->second;
    }
    int count(ModSource src = ModSource::Ribbon) const
    {
        int n = 0;
        for (const auto& [k, v] : live)
            n += std::get<2>(k) == static_cast<int>(src) ? 1 : 0;
        return n;
    }
};

struct Hits
{
    std::vector<NoteEvent> events;
    bool push(const NoteEvent& e) noexcept
    {
        events.push_back(e);
        return true;
    }
};

Ribbon makeRibbon(double rate = 44100.0)
{
    Ribbon r;
    r.prepare(rate);
    return r;
}

// A pad event as the router applies it (source Pad; a lift is the Off of the press).
NoteEvent padEvent(int track, bool press, int velocity = 100, int frame = 0)
{
    NoteEvent e {};
    e.track = static_cast<std::uint8_t>(track);
    e.velocity = static_cast<std::uint8_t>(press ? velocity : 0);
    e.kind = press ? NoteKind::On : NoteKind::Off;
    e.source = NoteSource::Pad;
    e.frame = static_cast<std::uint8_t>(frame);
    return e;
}

void press(Ribbon& r, int track, bool down, int velocity = 100)
{
    const auto e = padEvent(track, down, velocity);
    r.observe(std::span<const NoteEvent>(&e, 1), {});
}

void idle(Ribbon& r) { r.observe({}, {}); }

// Block n of a transport running from PPQ 0 at `bpm` (stopped: ppq stays put).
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

// The router's pending events as Ribbon::quantizePadHits sees them (NoteRouter::takePending).
struct Pending
{
    std::vector<NoteEvent> events;
    template <class Take>
    int takePending(Take&& take)
    {
        std::vector<NoteEvent> kept;
        for (const auto& e : events)
            if (! take(e))
                kept.push_back(e);
        const int n = static_cast<int>(events.size() - kept.size());
        events = std::move(kept);
        return n;
    }
};

// A hit's absolute frame (block n of the run).
long at(long n, const NoteEvent& e) { return n * engine::kBlockFrames + e.frame; }

// Compile check against the real ModMatrix.
[[maybe_unused]] void publishesToTheRealMatrix(Ribbon& r, engine::mod::ModMatrix& m) { r.publish(m); }

float cents(const FakeMatrix& m, int track)
{
    const auto* e = m.at(track, ParamId::PlaybackPitch);
    return e == nullptr ? 0.0f : engine::mod::pitchOffsetCents(e->value);
}

void assign(Ribbon& r, int set, int item, ParamId target, float bottom, float top)
{
    r.setItem(set, item, {target, bottom, top});
}
} // namespace

TEST_CASE("ribbon.laws: PITCH, REPEAT zones, USER interpolation and the LED mask", "[ribbon]")
{
    namespace rb = model::ribbon;
    CHECK(rb::pitchCents(127, -200, 200) == 200.0f); // exactly +200 cents at the top (RIB-002)
    CHECK(rb::pitchCents(0, -200, 200) == -200.0f);
    CHECK(rb::pitchCents(64, -200, 200) == 0.0f);
    CHECK(rb::pitchCents(96, -200, 200) == Catch::Approx(200.0 * 32 / 63));
    CHECK(rb::bendCents(16383, -200, 200) == 200.0f);
    CHECK(rb::bendCents(0, -200, 200) == -200.0f);
    CHECK(rb::bendCents(8192, -200, 200) == 0.0f);
    for (int p = 0; p < 128; ++p)
    {
        CHECK(rb::repeatZone(p) == p / 32);
        CHECK(rb::userValue(p, 0.25f, 0.75f) == Catch::Approx(0.25 + 0.5 * p / 127.0));
        // PITCH / USER: lit up to the segment (UI-157); REPEAT: the zone's two LEDs (RIB-006)
        CHECK(rb::ledMask(Mode::Pitch, p, true) == static_cast<std::uint8_t>((2u << (p / 16)) - 1u));
        CHECK(rb::ledMask(Mode::Repeat, p, true) == static_cast<std::uint8_t>(3u << (2 * (p / 32))));
        CHECK(rb::ledMask(Mode::User1, p, false) == 0);
    }
    CHECK(rb::repeatQuarters(0) == 1.0);
    CHECK(rb::repeatQuarters(3) == 0.125);
    CHECK(rb::nextMode(Mode::User2) == Mode::Pitch);
}

TEST_CASE("ribbon.pitch: the held pad's track bends to exactly +200 cents at the top and springs back", "[ribbon]")
{
    auto r = makeRibbon();
    FakeMatrix m;
    press(r, 2, true);
    r.onStrip(127, true);
    idle(r);
    r.publish(m);
    CHECK(cents(m, 2) == Catch::Approx(200.0).margin(1e-3)); // ± 1 cent required; float exact to 1e-3
    CHECK(m.at(2, ParamId::PlaybackPitch)->kind == ModKind::Offset);
    CHECK(m.count() == 1); // only the held pad's track
    r.onStrip(0, true);
    idle(r);
    r.publish(m);
    CHECK(cents(m, 2) == Catch::Approx(-200.0).margin(1e-3));
    r.onStrip(64, true);
    idle(r);
    r.publish(m);
    CHECK(cents(m, 2) == 0.0f);
    r.onStrip(100, false); // release: spring back (RIB-002), the contribution is cleared
    idle(r);
    r.publish(m);
    CHECK(m.count() == 0);
    CHECK(r.ledMask() == 0);
}

TEST_CASE("ribbon.pitch: the range follows ribbon.pitchTop / pitchBottom; nothing without a held pad", "[ribbon]")
{
    auto r = makeRibbon();
    FakeMatrix m;
    r.setPitchRange(-700, 1200);
    r.onStrip(127, true);
    idle(r);
    r.publish(m);
    CHECK(m.count() == 0); // RIB-010: no pad held
    press(r, 0, true);     // strip first, then the pad: applies too
    r.publish(m);
    CHECK(cents(m, 0) == Catch::Approx(1200.0).margin(1e-2));
    r.onStrip(0, true);
    idle(r);
    r.publish(m);
    CHECK(cents(m, 0) == Catch::Approx(-700.0).margin(1e-2));
    press(r, 0, false); // the pad released while the strip is touched: its track returns to base
    r.publish(m);
    CHECK(m.count() == 0);
}

TEST_CASE("ribbon.hold: HOLD keeps the last value and LED, a second press releases, MODE cancels it", "[ribbon]")
{
    auto r = makeRibbon();
    FakeMatrix m;
    press(r, 5, true);
    r.setHold(true);
    r.onStrip(110, true);
    idle(r);
    r.onStrip(110, false);
    press(r, 5, false); // the pad released too: the held value stays on its track (holdParameters)
    r.publish(m);
    const float held = model::ribbon::pitchCents(110, -200, 200);
    CHECK(cents(m, 5) == Catch::Approx(held).margin(1e-3));
    CHECK(r.ledMask() == model::ribbon::ledMask(Mode::Pitch, 110, true)); // the LED stays (RIB-005)
    press(r, 7, true); // a pad pressed later receives the held value too
    r.publish(m);
    CHECK(cents(m, 7) == Catch::Approx(held).margin(1e-3));
    r.setHold(false); // second press: releaseParameters
    idle(r);
    r.publish(m);
    CHECK(cents(m, 5) == 0.0f);
    CHECK(cents(m, 7) == Catch::Approx(0.0)); // still held but the strip is not touched: base
    CHECK(m.count() == 0);
    CHECK(r.ledMask() == 0);

    // MODE change cancels HOLD (RIB-005)
    r.setHold(true);
    r.onStrip(30, true);
    idle(r);
    r.onStrip(30, false);
    idle(r);
    r.publish(m);
    CHECK(m.count() == 1);
    CHECK(r.hold());
    r.setMode(Mode::Repeat);
    CHECK_FALSE(r.hold());
    CHECK(r.effectivePosition() == -1);
    idle(r);
    r.publish(m);
    CHECK(m.count() == 0);
    CHECK(r.ledMask() == 0);
}

TEST_CASE("ribbon.user: up to 8 items move together bottom → top as Overrides and release to base", "[ribbon]")
{
    auto r = makeRibbon();
    FakeMatrix m;
    assign(r, 0, 0, ParamId::EnvVelocity, 0.0f, 1.0f);
    assign(r, 0, 1, ParamId::Fx1P1, 0.8f, 0.2f); // a falling item
    assign(r, 1, 0, ParamId::TrackPan, 0.5f, 0.5f);         // USER2: not used in USER1
    r.setMode(Mode::User1);
    press(r, 3, true);
    press(r, 9, true);
    for (int p : {0, 31, 64, 100, 127})
    {
        r.onStrip(p, true);
        idle(r);
        r.publish(m);
        for (int t : {3, 9})
        {
            const auto* a = m.at(t, ParamId::EnvVelocity);
            const auto* c = m.at(t, ParamId::Fx1P1);
            REQUIRE(a != nullptr);
            REQUIRE(c != nullptr);
            CHECK(a->kind == ModKind::Override);
            CHECK(a->value == Catch::Approx(p / 127.0).margin(1e-6));
            CHECK(c->value == Catch::Approx(0.8 - 0.6 * p / 127.0).margin(1e-6));
        }
        CHECK(m.at(3, ParamId::TrackPan) == nullptr);
        CHECK(m.count() == 4);
    }
    r.onStrip(127, false);
    idle(r);
    r.publish(m);
    CHECK(m.count() == 0); // released: every target back to its base
    // An item deleted while touched is cleared, the others stay.
    r.onStrip(64, true);
    idle(r);
    r.publish(m);
    r.setItem(0, 1, {engine::mod::kNoDest, 0.0f, 1.0f});
    r.publish(m);
    CHECK(m.at(3, ParamId::Fx1P1) == nullptr);
    CHECK(m.at(3, ParamId::EnvVelocity) != nullptr);
}

TEST_CASE("ribbon.apply: the preference picks the selected track or every track", "[ribbon]")
{
    auto r = makeRibbon();
    FakeMatrix m;
    r.setApplyTo(ApplyTo::SelectedTrack);
    r.onStrip(127, true);
    engine::notes::PadState pads;
    pads.selected = 11;
    r.observe({}, pads);
    r.publish(m);
    CHECK(m.count() == 1);
    CHECK(cents(m, 11) == Catch::Approx(200.0).margin(1e-3));
    r.setApplyTo(ApplyTo::AllTracks);
    r.observe({}, pads);
    r.publish(m);
    CHECK(m.count() == engine::kTracks);
}

TEST_CASE("ribbon.bend: incoming pitch bend drives PITCH mode only (RIB-007)", "[ribbon]")
{
    auto r = makeRibbon();
    FakeMatrix m;
    r.onPitchBend(4, 16383);
    r.publish(m);
    const auto* e = m.at(4, ParamId::PlaybackPitch, ModSource::PitchBend);
    REQUIRE(e != nullptr);
    CHECK(engine::mod::pitchOffsetCents(e->value) == Catch::Approx(200.0).margin(1e-3));
    r.setMode(Mode::Repeat);
    r.publish(m);
    CHECK(m.at(4, ParamId::PlaybackPitch, ModSource::PitchBend) == nullptr); // leaving PITCH releases the bend
    r.onPitchBend(4, 0);
    r.publish(m);
    CHECK(m.count(ModSource::PitchBend) == 0); // ignored outside PITCH
}

TEST_CASE("ribbon.publish: unchanged output costs no matrix call; a refused set is retried", "[ribbon]")
{
    auto r = makeRibbon();
    FakeMatrix m;
    press(r, 1, true);
    r.onStrip(90, true);
    idle(r);
    r.publish(m);
    const int sets = m.sets;
    for (int i = 0; i < 10; ++i)
    {
        idle(r);
        r.publish(m);
    }
    CHECK(m.sets == sets);
    m.capacity = 1;
    press(r, 2, true);
    r.publish(m);
    CHECK(r.matrixRefusals() >= 1);
    m.capacity = 100;
    idle(r);
    r.publish(m);
    CHECK(m.count() == 2);
}

TEST_CASE("ribbon.repeat: hits sit on the 1/4 … 1/32 transport grid sample-accurately", "[ribbon]")
{
    for (double bpm : {120.0, 133.37, 87.5})
        for (int zone = 0; zone < 4; ++zone)
        {
            INFO("bpm " << bpm << " zone " << zone);
            auto r = makeRibbon();
            r.setMode(Mode::Repeat);
            r.onStrip(zone * 32 + 10, true);
            press(r, 6, true, 90);
            const double q = model::ribbon::repeatQuarters(zone);
            const double ppf = bpm / (60.0 * 44100.0);
            int hits = 0, expected = 0;
            for (long n = 0; n < 4000; ++n) // ≈ 5.8 s
            {
                const auto ctx = block(n, bpm, true);
                Hits h;
                r.collect(ctx, h);
                idle(r);
                // the grid lines in [p0, p1) and their frames (the sequencer's rounding)
                const long k0 = static_cast<long>(std::ceil((ctx.ppqStart - 1e-9) / q));
                for (long k = k0; k * q < ctx.ppqEnd - 1e-9; ++k)
                {
                    if (n == 0)
                        continue; // the pad's own hit is that note (pressed in block 0)
                    ++expected;
                    const double f = (k * q - ctx.ppqStart) / ppf + 1e-6;
                    REQUIRE(h.events.size() == 1);
                    CHECK(h.events[0].frame == static_cast<int>(f));
                    CHECK(h.events[0].track == 6);
                    CHECK(h.events[0].velocity == 90);
                    CHECK(h.events[0].source == NoteSource::Repeat);
                    CHECK(h.events[0].kind == NoteKind::On);
                }
                hits += static_cast<int>(h.events.size());
            }
            CHECK(hits == expected);
            CHECK(expected >= static_cast<int>(5.8 * bpm / 60.0 / q) - 2);
        }
}

TEST_CASE("ribbon.repeat: stopped, it free-runs from the touch; pressure sets the volume; release stops", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    press(r, 0, true, 100);
    for (int i = 0; i < 100; ++i) // the pad held long before the touch
    {
        Hits h;
        r.collect(block(i, 120.0, false), h);
        idle(r);
        CHECK(h.events.empty());
    }
    r.onStrip(40, true); // 1/8 at 120 BPM = 11025 frames
    std::vector<double> at;
    for (long n = 0; n < 2000; ++n)
    {
        if (n == 700)
            r.onPressure(0, 30); // the repeat volume follows the pad's pressure (RIB-003)
        Hits h;
        r.collect(block(n, 120.0, false), h);
        idle(r);
        for (const auto& e : h.events)
        {
            at.push_back(static_cast<double>(n * engine::kBlockFrames + e.frame));
            CHECK(e.velocity == (n > 700 ? 30 : 100));
        }
    }
    REQUIRE(at.size() >= 10);
    CHECK(at[0] == 11025.0); // one interval after the touch
    for (std::size_t i = 1; i < at.size(); ++i)
        CHECK(std::fabs(at[i] - at[i - 1] - 11025.0) <= 1.0);
    // a tempo with a fractional interval does not drift (the phase keeps the fraction)
    auto s = makeRibbon();
    s.setMode(Mode::Repeat);
    press(s, 0, true);
    s.onStrip(127, true); // 1/32
    const double interval = 0.125 * 60.0 / 133.37 * 44100.0;
    std::vector<double> t2;
    for (long n = 0; n < 20000; ++n)
    {
        Hits h;
        s.collect(block(n, 133.37, false), h);
        idle(s);
        for (const auto& e : h.events)
            t2.push_back(static_cast<double>(n * engine::kBlockFrames + e.frame));
    }
    REQUIRE(t2.size() > 100);
    for (std::size_t i = 0; i < t2.size(); ++i)
        CHECK(std::fabs(t2[i] - std::floor(interval * static_cast<double>(i + 1))) <= 1.0);
    // release: nothing more (no HOLD)
    s.onStrip(127, false);
    Hits h;
    for (long n = 0; n < 1000; ++n)
        s.collect(block(n, 133.37, false), h);
    CHECK(h.events.empty());
    CHECK_FALSE(s.repeating());
}

TEST_CASE("ribbon.repeat: HOLD keeps the rate after the release while a pad is held; pad release stops", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.setHold(true);
    press(r, 4, true);
    r.onStrip(80, true); // 1/16
    Hits h;
    r.collect(block(0, 120.0, false), h);
    r.onStrip(80, false);
    for (long n = 1; n < 1000; ++n)
    {
        r.collect(block(n, 120.0, false), h);
        idle(r);
    }
    CHECK(h.events.size() >= 10);
    CHECK(r.ledMask() == 0x30); // the 1/16 zone's two LEDs stay lit (RIB-005/006)
    press(r, 4, false);
    const auto before = h.events.size();
    for (long n = 0; n < 1000; ++n)
        r.collect(block(n, 120.0, false), h);
    CHECK(h.events.size() == before); // RIB-003: only while a pad is held
}

TEST_CASE("ribbon.repeat: a repeat replays the held pad's scale note (SCALE pad mode)", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.onStrip(80, true); // 1/16
    auto e = padEvent(2, true, 100);
    e.semitones = 7; // SCALE: the pad's note, a fifth up
    r.observe(std::span<const NoteEvent>(&e, 1), {});
    Hits h;
    for (long n = 0; n < 1000; ++n) // ≈ 11 16ths
    {
        r.collect(block(n, 120.0, true), h);
        idle(r);
    }
    REQUIRE(h.events.size() >= 5);
    for (const auto& ev : h.events)
        CHECK(ev.semitones == 7);
    // Another hit of the same track (PLAY: no offset) → the repeats follow it.
    e.semitones = 0;
    r.observe(std::span<const NoteEvent>(&e, 1), {});
    Hits after;
    for (long n = 1000; n < 2000; ++n)
    {
        r.collect(block(n, 120.0, true), after);
        idle(r);
    }
    REQUIRE_FALSE(after.events.empty());
    CHECK(after.events.back().semitones == 0);
}

TEST_CASE("ribbon.input: the strip stream and pad pressure, routed like a press", "[ribbon]")
{
    auto r = makeRibbon();
    engine::notes::PadState pads;
    r.onStrip(100, true);
    CHECK(r.contact());
    CHECK(r.position() == 100);
    CHECK(r.ledMask() == model::ribbon::ledMask(Mode::Pitch, 100, true));
    r.onStrip(0, false);
    CHECK_FALSE(r.contact());
    CHECK(r.position() == 100); // a release keeps the last position
    r.onStrip(300, true);
    CHECK(r.position() == 127); // clamped
    // Pressure: PLAY = the pad's track; SCALE = the selected track; MUTE = nothing.
    r.setMode(Mode::Repeat);
    press(r, 3, true, 100);
    press(r, 9, true, 100);
    r.onPadPressure(3, 50, pads);
    pads.mode = engine::notes::PadMode::Scale;
    pads.selected = 9;
    r.onPadPressure(0, 20, pads);
    pads.mode = engine::notes::PadMode::Mute;
    r.onPadPressure(9, 99, pads);
    Hits h;
    for (long n = 1; n < 200; ++n)
        r.collect(block(n, 120.0, true), h);
    REQUIRE_FALSE(h.events.empty());
    for (const auto& e : h.events)
        CHECK(e.velocity == (e.track == 3 ? 50 : 20));
}

TEST_CASE("ribbon.repeat: STOP silences held repeats and a fresh pad can still repeat", "[ribbon][stop-audio]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.onStrip(127, true);
    press(r, 0, true);
    Hits before;
    for (int i = 0; i < 100; ++i)
        r.collect(block(i, 120.0, true), before);
    REQUIRE_FALSE(before.events.empty());
    r.stopRepeats();
    Hits after;
    for (int i = 100; i < 200; ++i)
        r.collect(block(i, 120.0, false), after);
    REQUIRE(after.events.empty());
    press(r, 1, true);
    for (int i = 200; i < 300; ++i)
        r.collect(block(i, 120.0, false), after);
    REQUIRE_FALSE(after.events.empty());
    for (const auto& event : after.events)
        CHECK(event.track == 1);
}

TEST_CASE("ribbon.repeat: running, a pad press plays on the next grid line, not at once", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.onStrip(10, true); // 1/4 = 22050 frames at 120 BPM
    std::vector<std::pair<long, NoteEvent>> hits;
    for (long n = 0; n < 1100; ++n)
    {
        const auto ctx = block(n, 120.0, true);
        Pending router;
        if (n == 100) // pressed 0.145 s into the bar
            router.events.push_back(padEvent(4, true, 90));
        if (n == 101)
            router.events.push_back(padEvent(4, true, 70)); // pressed again before its line: still one note
        r.quantizePadHits(ctx, router);
        if (n == 100)
            CHECK(router.events.empty()); // the press does not sound itself
        Hits h;
        r.collect(ctx, h);
        idle(r);
        for (const auto& e : h.events)
            hits.emplace_back(n, e);
    }
    REQUIRE(hits.size() == 3); // PPQ 1, 2, 3
    for (std::size_t i = 0; i < hits.size(); ++i)
    {
        CHECK(at(hits[i].first, hits[i].second) == 22050 * static_cast<long>(i + 1));
        CHECK(hits[i].second.track == 4);
        CHECK(hits[i].second.source == NoteSource::Repeat);
        CHECK(hits[i].second.recordFrames == 0);
    }
    CHECK(hits[0].second.velocity == 70); // the last press's velocity
}

TEST_CASE("ribbon.repeat: a press just after a line never plays at once: its first note is the next line", "[ribbon]")
{
    for (const int lateFrames : {0, 441, 4410}) // heard on the line, 10 ms and 100 ms after it
    {
        INFO("late " << lateFrames);
        auto r = makeRibbon();
        r.setMode(Mode::Repeat);
        r.onStrip(10, true); // 1/4
        std::vector<std::pair<long, NoteEvent>> hits;
        const long heard = 22050 + lateFrames;
        const long taken = heard / engine::kBlockFrames + 2; // the engine takes it a little later
        for (long n = 0; n < 1100; ++n)
        {
            const auto ctx = block(n, 120.0, true);
            Pending router;
            if (n == taken)
            {
                auto e = padEvent(2, true, 100);
                e.recordFrames = static_cast<std::int32_t>(heard - n * engine::kBlockFrames); // < 0: heard earlier
                router.events.push_back(e);
            }
            r.quantizePadHits(ctx, router);
            if (n == taken)
                CHECK(router.events.empty()); // the press does not sound itself
            Hits h;
            r.collect(ctx, h);
            idle(r);
            for (const auto& e : h.events)
                hits.emplace_back(n, e);
        }
        REQUIRE(hits.size() == 2); // PPQ 2 and 3
        CHECK(at(hits[0].first, hits[0].second) == 44100);
        CHECK(hits[0].second.recordFrames == 0);
        CHECK(at(hits[1].first, hits[1].second) == 66150);
    }
}

TEST_CASE("ribbon.repeat: the grid follows the pattern's passes (odd length)", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.onStrip(10, true); // 1/4
    press(r, 0, true);
    const double len = 13 * 0.25; // a 13-step pattern: every pass starts off the beat
    std::vector<double> ppq;
    for (long n = 1; n < 3000; ++n) // ≈ 8.7 quarters
    {
        const auto ctx = block(n, 120.0, true);
        r.setGrid(std::floor(ctx.ppqStart / len + 1e-9) * len, len, false, 0.0, false);
        Hits h;
        r.collect(ctx, h);
        idle(r);
        for (const auto& e : h.events)
            ppq.push_back(static_cast<double>(at(n, e)) / 22050.0);
    }
    const std::vector<double> want {1, 2, 3, 3.25, 4.25, 5.25, 6.25, 6.5, 7.5, 8.5};
    REQUIRE(ppq.size() == want.size());
    for (std::size_t i = 0; i < want.size(); ++i)
        CHECK(ppq[i] == Catch::Approx(want[i]).margin(1.0 / 22050.0));
}

TEST_CASE("ribbon.repeat: a quantised tap lifted before its line still plays once; stopped, pads play at once",
          "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.onStrip(10, true);
    int count = 0;
    for (long n = 0; n < 1100; ++n)
    {
        const auto ctx = block(n, 120.0, true);
        Pending router;
        if (n == 100)
            router.events.push_back(padEvent(5, true));
        r.quantizePadHits(ctx, router);
        Hits h;
        r.collect(ctx, h);
        if (n == 102)
            press(r, 5, false); // lifted 2 blocks later
        else
            idle(r);
        for (const auto& e : h.events)
        {
            CHECK(at(n, e) == 22050);
            ++count;
        }
    }
    CHECK(count == 1);

    Pending router; // stopped: the press stays the router's (it sounds at once)
    router.events.push_back(padEvent(5, true));
    r.quantizePadHits(block(0, 120.0, false), router);
    CHECK(router.events.size() == 1);
}

TEST_CASE("ribbon.repeat: a quantised SLICE press carries its slice to its repeats", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.onStrip(80, true); // 1/16
    constexpr int slot = static_cast<int>(model::LockSlot::Slice);
    std::array<float, model::kLockSlotCount> values {};
    const engine::notes::LockSet lock {std::uint64_t {1} << slot, values.data(), nullptr};
    std::vector<NoteEvent> hits;
    for (long n = 0; n < 500; ++n)
    {
        const auto ctx = block(n, 120.0, true);
        Pending router;
        if (n == 100)
        {
            values[slot] = 9;
            auto e = padEvent(1, true);
            e.locks = &lock;
            router.events.push_back(e);
        }
        r.quantizePadHits(ctx, router);
        values[slot] = 0; // the slice-pad bank is reused: the ribbon kept its own copy
        Hits h;
        r.collect(ctx, h);
        idle(r);
        hits.insert(hits.end(), h.events.begin(), h.events.end());
    }
    REQUIRE(hits.size() >= 3);
    for (const auto& e : hits)
    {
        float v = -1;
        REQUIRE(e.locks != nullptr);
        CHECK(e.locks->get(slot, v));
        CHECK(v == 9.0f);
    }
}

TEST_CASE("ribbon.repeat: ApplyTo::SelectedTrack with no pad held fires nominal 100 and re-arms after stopRepeats",
          "[ribbon]")
{
    // Running (transport grid).
    {
        auto r = makeRibbon();
        r.setMode(Mode::Repeat);
        r.setApplyTo(ApplyTo::SelectedTrack);
        engine::notes::PadState pads;
        pads.selected = 7;
        r.observe({}, pads);
        r.onStrip(80, true); // 1/16

        Hits running;
        for (long n = 0; n < 500; ++n)
        {
            r.collect(block(n, 120.0, true), running);
            r.observe({}, pads);
        }
        REQUIRE(r.heldTracks() == 0);
        REQUIRE(running.events.size() >= 4);
        for (const auto& e : running.events)
        {
            CHECK(e.track == 7);
            CHECK(e.velocity == 100);
            CHECK(e.semitones == 0);
            CHECK(e.locks == nullptr);
            CHECK(e.source == NoteSource::Repeat);
            CHECK(e.kind == NoteKind::On);
        }

        // stopRepeats() silences while finger remains on strip.
        r.stopRepeats();
        CHECK(r.contact());
        Hits silenced;
        for (long n = 500; n < 700; ++n)
        {
            r.collect(block(n, 120.0, true), silenced);
            r.observe({}, pads);
        }
        CHECK(silenced.events.empty());

        // Releasing contact and touching again re-arms REPEAT.
        r.onStrip(80, false);
        r.onStrip(80, true);
        Hits rearmed;
        for (long n = 700; n < 1200; ++n)
        {
            r.collect(block(n, 120.0, true), rearmed);
            r.observe({}, pads);
        }
        REQUIRE(rearmed.events.size() >= 4);
        for (const auto& e : rearmed.events)
        {
            CHECK(e.track == 7);
            CHECK(e.velocity == 100);
            CHECK(e.semitones == 0);
            CHECK(e.locks == nullptr);
        }
    }

    // Stopped (free-running).
    {
        auto r = makeRibbon();
        r.setMode(Mode::Repeat);
        r.setApplyTo(ApplyTo::SelectedTrack);
        engine::notes::PadState pads;
        pads.selected = 13;
        r.observe({}, pads);
        r.onStrip(40, true); // 1/8 at 120 BPM = 11025 frames

        std::vector<double> hitFrames;
        Hits freeRun;
        for (long n = 0; n < 1000; ++n)
        {
            Hits h;
            r.collect(block(n, 120.0, false), h);
            r.observe({}, pads);
            for (const auto& e : h.events)
            {
                hitFrames.push_back(static_cast<double>(at(n, e)));
                freeRun.events.push_back(e);
            }
        }
        REQUIRE(freeRun.events.size() >= 5);
        CHECK(hitFrames[0] == 11025.0);
        for (std::size_t i = 1; i < hitFrames.size(); ++i)
            CHECK(std::fabs(hitFrames[i] - hitFrames[i - 1] - 11025.0) <= 1.0);
        for (const auto& e : freeRun.events)
        {
            CHECK(e.track == 13);
            CHECK(e.velocity == 100);
            CHECK(e.semitones == 0);
            CHECK(e.locks == nullptr);
            CHECK(e.source == NoteSource::Repeat);
            CHECK(e.kind == NoteKind::On);
        }

        // stopRepeats() silences while finger remains on strip; release + re-touch re-arms.
        r.stopRepeats();
        CHECK(r.contact());
        Hits silenced;
        for (long n = 1000; n < 1500; ++n)
        {
            r.collect(block(n, 120.0, false), silenced);
            r.observe({}, pads);
        }
        CHECK(silenced.events.empty());

        r.onStrip(40, false);
        r.onStrip(40, true);
        Hits rearmed;
        for (long n = 1500; n < 2500; ++n)
        {
            r.collect(block(n, 120.0, false), rearmed);
            r.observe({}, pads);
        }
        REQUIRE(rearmed.events.size() >= 5);
        for (const auto& e : rearmed.events)
        {
            CHECK(e.track == 13);
            CHECK(e.velocity == 100);
            CHECK(e.semitones == 0);
            CHECK(e.locks == nullptr);
        }
    }
}

TEST_CASE("ribbon.repeat: ApplyTo::SelectedTrack gives priority to held pad over unheld selected track", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.setApplyTo(ApplyTo::SelectedTrack);
    engine::notes::PadState pads;
    pads.selected = 12;

    auto on = padEvent(3, true, 85);
    on.semitones = 7; // SCALE pad mode note
    r.observe(std::span<const NoteEvent>(&on, 1), pads);
    r.onPadPressure(3, 64, pads);
    REQUIRE(r.heldTracks() == (1u << 3));

    r.onStrip(80, true); // 1/16
    Hits heldHits;
    for (long n = 0; n < 500; ++n)
    {
        r.collect(block(n, 120.0, true), heldHits);
        r.observe({}, pads);
    }
    REQUIRE(heldHits.events.size() >= 4);
    for (const auto& e : heldHits.events)
    {
        CHECK(e.track == 3);
        CHECK(e.velocity == 64);
        CHECK(e.semitones == 7);
        CHECK(e.track != 12);
    }

    // Releasing the held pad falls back to the unheld selected track at nominal velocity 100.
    const auto off = padEvent(3, false);
    r.observe(std::span<const NoteEvent>(&off, 1), pads);
    REQUIRE(r.heldTracks() == 0);
    Hits fallbackHits;
    for (long n = 500; n < 1000; ++n)
    {
        r.collect(block(n, 120.0, true), fallbackHits);
        r.observe({}, pads);
    }
    REQUIRE(fallbackHits.events.size() >= 4);
    for (const auto& e : fallbackHits.events)
    {
        CHECK(e.track == 12);
        CHECK(e.velocity == 100);
        CHECK(e.semitones == 0);
        CHECK(e.locks == nullptr);
    }
}

TEST_CASE("ribbon.repeat: ApplyTo::AllTracks with no pad held fires across all 16 tracks at velocity 100", "[ribbon]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.setApplyTo(ApplyTo::AllTracks);
    r.observe({}, {});
    r.onStrip(80, true); // 1/16

    int bursts = 0;
    for (long n = 0; n < 500; ++n)
    {
        Hits h;
        r.collect(block(n, 120.0, true), h);
        idle(r);
        if (h.events.empty())
            continue;
        ++bursts;
        REQUIRE(h.events.size() == engine::kTracks);
        std::uint16_t mask = 0;
        for (const auto& e : h.events)
        {
            mask = static_cast<std::uint16_t>(mask | (1u << e.track));
            CHECK(e.velocity == 100);
            CHECK(e.semitones == 0);
            CHECK(e.locks == nullptr);
            CHECK(e.source == NoteSource::Repeat);
            CHECK(e.kind == NoteKind::On);
        }
        CHECK(mask == 0xFFFFu);
    }
    CHECK(bursts >= 4);
    CHECK(r.droppedHits() == 0);
}

TEST_CASE("ribbon.repeat: RepeatZones::Four, Six (with 1/8T, 1/16T) and Eight (1/2..1/64) and ledMask", "[ribbon]")
{
    using Zones = model::ribbon::RepeatZones;
    using namespace model::ribbon;

    // Law checks for Four / Six / Eight zones, intervals, names and ledMask.
    {
        const int pos4[] = {0, 32, 64, 96};
        const std::uint8_t mask4[] = {0x03u, 0x0Cu, 0x30u, 0xC0u};
        const double q4[] = {1.0, 0.5, 0.25, 0.125};
        for (int z = 0; z < 4; ++z)
        {
            CHECK(repeatZone(pos4[z], Zones::Four) == z);
            CHECK(repeatQuarters(z, Zones::Four) == Catch::Approx(q4[z]));
            CHECK(ledMask(Mode::Repeat, pos4[z], true, Zones::Four) == mask4[z]);
        }

        const int pos6[] = {0, 22, 43, 64, 86, 107};
        const std::uint8_t mask6[] = {0x01u, 0x02u, 0x0Cu, 0x30u, 0x40u, 0x80u};
        const double q6[] = {1.0, 0.5, 1.0 / 3.0, 0.25, 1.0 / 6.0, 0.125};
        const char* names6[] = {"1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32"};
        for (int z = 0; z < 6; ++z)
        {
            CHECK(repeatZone(pos6[z], Zones::Six) == z);
            CHECK(repeatQuarters(z, Zones::Six) == Catch::Approx(q6[z]));
            CHECK(std::string_view(repeatName(z, Zones::Six)) == names6[z]);
            CHECK(ledMask(Mode::Repeat, pos6[z], true, Zones::Six) == mask6[z]);
        }

        const double q8[] = {2.0, 1.0, 0.5, 1.0 / 3.0, 0.25, 1.0 / 6.0, 0.125, 0.0625};
        const char* names8[] = {"1/2", "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32", "1/64"};
        for (int z = 0; z < 8; ++z)
        {
            const int p = z * 16 + 8;
            CHECK(repeatZone(p, Zones::Eight) == z);
            CHECK(repeatQuarters(z, Zones::Eight) == Catch::Approx(q8[z]));
            CHECK(std::string_view(repeatName(z, Zones::Eight)) == names8[z]);
            CHECK(ledMask(Mode::Repeat, p, true, Zones::Eight) == static_cast<std::uint8_t>(1u << z));
        }
    }

    // Engine Ribbon integration: interval frames, ledMask, and actual hit spacing for Six (1/8T, 1/16T) and Eight (1/2, 1/64).
    {
        auto r = makeRibbon(44100.0);
        r.setMode(Mode::Repeat);
        r.setApplyTo(ApplyTo::SelectedTrack);
        engine::notes::PadState pads;
        pads.selected = 1;
        r.observe({}, pads);

        r.setRepeatZones(Zones::Six);
        CHECK(r.repeatZones() == Zones::Six);
        r.onStrip(43, true); // zone 2 = 1/8T (1/3 quarter = 7350 frames at 120 BPM)
        CHECK(r.ledMask() == 0x0Cu);
        CHECK(r.repeatIntervalFrames(120.0) == Catch::Approx(22050.0 / 3.0));

        std::vector<double> hitFrames;
        for (long n = 0; n < 600; ++n)
        {
            Hits h;
            r.collect(block(n, 120.0, true), h);
            r.observe({}, pads);
            for (const auto& e : h.events)
                hitFrames.push_back(static_cast<double>(at(n, e)));
        }
        REQUIRE(hitFrames.size() >= 4);
        for (std::size_t i = 1; i < hitFrames.size(); ++i)
            CHECK(std::fabs(hitFrames[i] - hitFrames[i - 1] - 7350.0) <= 1.0);

        // 1/16T in Six zones.
        r.onStrip(86, true);
        CHECK(r.ledMask() == 0x40u);
        CHECK(r.repeatIntervalFrames(120.0) == Catch::Approx(22050.0 / 6.0));

        // Eight zones: 1/2 (zone 0) and 1/64 (zone 7).
        r.setRepeatZones(Zones::Eight);
        CHECK(r.repeatZones() == Zones::Eight);
        r.onStrip(0, true);
        CHECK(r.ledMask() == 0x01u);
        CHECK(r.repeatIntervalFrames(120.0) == Catch::Approx(44100.0));
        r.onStrip(127, true);
        CHECK(r.ledMask() == 0x80u);
        CHECK(r.repeatIntervalFrames(120.0) == Catch::Approx(22050.0 / 16.0));
    }
}

TEST_CASE("ribbon.repeat: RepeatPriority::HeldFirst vs ModeOnly across HeldPads, SelectedTrack and AllTracks",
          "[ribbon]")
{
    using Priority = model::ribbon::RepeatPriority;

    std::array<float, model::kLockSlotCount> lockVals {};
    const int sliceSlot = static_cast<int>(model::LockSlot::Slice);
    lockVals[static_cast<std::size_t>(sliceSlot)] = 5.0f;
    const engine::notes::LockSet heldLocks {std::uint64_t {1} << sliceSlot, lockVals.data(), nullptr};

    auto initHeldRibbon = [&](Ribbon& r, engine::notes::PadState& pads, ApplyTo apply, Priority prio) {
        r.prepare(44100.0);
        r.setMode(Mode::Repeat);
        r.setApplyTo(apply);
        r.setRepeatPriority(prio);
        pads = {};
        pads.selected = 9;
        r.observe({}, pads);
        r.onStrip(80, true); // 1/16
        auto on = padEvent(2, true, 72);
        on.semitones = 5;
        on.locks = &heldLocks;
        Pending router;
        router.events.push_back(on);
        const auto ctx = block(10, 120.0, true);
        r.quantizePadHits(ctx, router);
        Hits h;
        r.collect(ctx, h);
        r.observe({}, pads);
    };

    auto checkHeldLock = [&](const NoteEvent& e) {
        REQUIRE(e.locks != nullptr);
        float v = -1.0f;
        CHECK(e.locks->get(sliceSlot, v));
        CHECK(v == 5.0f);
    };

    // 1. HeldPads: both HeldFirst and ModeOnly fire held pad 2 only.
    for (Priority prio : {Priority::HeldFirst, Priority::ModeOnly})
    {
        Ribbon r;
        engine::notes::PadState pads;
        initHeldRibbon(r, pads, ApplyTo::HeldPads, prio);
        Hits h;
        for (long n = 11; n < 400; ++n)
        {
            r.collect(block(n, 120.0, true), h);
            r.observe({}, pads);
        }
        REQUIRE(h.events.size() >= 2);
        for (const auto& e : h.events)
        {
            CHECK(e.track == 2);
            CHECK(e.velocity == 72);
            CHECK(e.semitones == 5);
            checkHeldLock(e);
        }
    }

    // 2. SelectedTrack (selected = 9, pad 2 held): HeldFirst fires track 2; ModeOnly fires track 9 at velocity 100.
    {
        Ribbon r;
        engine::notes::PadState pads;
        initHeldRibbon(r, pads, ApplyTo::SelectedTrack, Priority::HeldFirst);
        Hits h;
        for (long n = 11; n < 400; ++n)
        {
            r.collect(block(n, 120.0, true), h);
            r.observe({}, pads);
        }
        REQUIRE(h.events.size() >= 2);
        for (const auto& e : h.events)
        {
            CHECK(e.track == 2);
            CHECK(e.velocity == 72);
            CHECK(e.semitones == 5);
            checkHeldLock(e);
        }
    }
    {
        Ribbon r;
        engine::notes::PadState pads;
        initHeldRibbon(r, pads, ApplyTo::SelectedTrack, Priority::ModeOnly);
        Hits h;
        for (long n = 11; n < 400; ++n)
        {
            r.collect(block(n, 120.0, true), h);
            r.observe({}, pads);
        }
        int pad2Count = 0;
        int track9Count = 0;
        for (const auto& e : h.events)
        {
            if (e.track == 2)
            {
                ++pad2Count;
                CHECK(e.velocity == 72);
                CHECK(e.semitones == 5);
                checkHeldLock(e);
            }
            else
            {
                CHECK(e.track == 9);
                CHECK(e.velocity == 100);
                CHECK(e.semitones == 0);
                CHECK(e.locks == nullptr);
                ++track9Count;
            }
        }
        CHECK(pad2Count == 1);
        CHECK(track9Count >= 2);
    }

    // 3. AllTracks (pad 2 held): HeldFirst fires track 2 only; ModeOnly fires all 16 tracks with track 2 carrying
    // held velocity/locks and others nominal velocity 100.
    {
        Ribbon r;
        engine::notes::PadState pads;
        initHeldRibbon(r, pads, ApplyTo::AllTracks, Priority::HeldFirst);
        Hits h;
        for (long n = 11; n < 400; ++n)
        {
            r.collect(block(n, 120.0, true), h);
            r.observe({}, pads);
        }
        REQUIRE(h.events.size() >= 2);
        for (const auto& e : h.events)
        {
            CHECK(e.track == 2);
            CHECK(e.velocity == 72);
            CHECK(e.semitones == 5);
            checkHeldLock(e);
        }
    }
    {
        Ribbon r;
        engine::notes::PadState pads;
        initHeldRibbon(r, pads, ApplyTo::AllTracks, Priority::ModeOnly);
        int bursts = 0;
        for (long n = 11; n < 400; ++n)
        {
            Hits h;
            r.collect(block(n, 120.0, true), h);
            r.observe({}, pads);
            if (h.events.empty())
                continue;
            ++bursts;
            REQUIRE(h.events.size() == engine::kTracks);
            std::uint16_t mask = 0;
            for (const auto& e : h.events)
            {
                mask = static_cast<std::uint16_t>(mask | (1u << e.track));
                if (e.track == 2)
                {
                    CHECK(e.velocity == 72);
                    CHECK(e.semitones == 5);
                    checkHeldLock(e);
                }
                else
                {
                    CHECK(e.velocity == 100);
                    CHECK(e.semitones == 0);
                    CHECK(e.locks == nullptr);
                }
            }
            CHECK(mask == 0xFFFFu);
        }
        CHECK(bursts >= 2);
    }
}

TEST_CASE("ribbon.repeat: onPadPressure modulates repeat velocity per pad mode with zero RT allocation",
          "[ribbon][pressure]")
{
    auto r = makeRibbon();
    r.setMode(Mode::Repeat);
    r.onStrip(80, true); // 1/16

    // PLAY mode: pad 2 -> track 2; initial hit velocity 100, then onPadPressure updates repeat velocity to 42.
    engine::notes::PadState pads {};
    pads.mode = engine::notes::PadMode::Play;
    pads.selected = 7;

    std::array<NoteEvent, Ribbon::kMaxHits> hits {};
    std::array<NoteEvent, 1> obs {};
    {
        base::rt::ScopedRealtimeThread rt;
        obs[0] = padEvent(2, true, 100);
        r.observe(obs, pads);
        r.onPadPressure(2, 42, pads);
        int count = 0;
        for (long n = 0; n < 300; ++n)
        {
            const int k = r.collectHits(block(n, 120.0, true), hits);
            for (int i = 0; i < k; ++i)
            {
                CHECK(hits[static_cast<std::size_t>(i)].track == 2);
                CHECK(hits[static_cast<std::size_t>(i)].velocity == 42);
                ++count;
            }
            r.observe({}, pads);
        }
        CHECK(count >= 2);

        // SLICE mode routes pad pressure to pads.selected (track 7); MUTE mode ignores pressure.
        obs[0] = padEvent(7, true, 95);
        pads.mode = engine::notes::PadMode::Slice;
        r.observe(obs, pads);
        r.onPadPressure(1, 33, pads);
        pads.mode = engine::notes::PadMode::Mute;
        r.onPadPressure(1, 111, pads);

        int sliceCount = 0;
        for (long n = 300; n < 600; ++n)
        {
            const int k = r.collectHits(block(n, 120.0, true), hits);
            for (int i = 0; i < k; ++i)
            {
                if (hits[static_cast<std::size_t>(i)].track == 7)
                {
                    CHECK(hits[static_cast<std::size_t>(i)].velocity == 33);
                    ++sliceCount;
                }
            }
            r.observe({}, pads);
        }
        CHECK(sliceCount >= 2);
    }
}

TEST_CASE("ribbon.repeat BUG3: stopRepeats suppresses repeats across selectTrack until a new strip touch",
          "[ribbon][bug3]")
{
    auto runWithHold = [](bool useHold) {
        auto r = makeRibbon();
        r.setMode(Mode::Repeat);
        r.setApplyTo(ApplyTo::SelectedTrack);
        r.setHold(useHold);

        engine::notes::PadState pads {};
        pads.mode = engine::notes::PadMode::Play;
        pads.selected = 2;

        r.onStrip(80, true);
        if (useHold)
            r.onStrip(80, false); // latched via HOLD

        std::array<NoteEvent, Ribbon::kMaxHits> hits {};
        std::array<NoteEvent, 1> obs {padEvent(2, true, 100)};
        r.observe(obs, pads);
        obs[0] = padEvent(2, false, 0);
        r.observe(obs, pads); // release pad so repeatTargets() tracks pads.selected

        int initialHits = 0;
        for (long n = 0; n < 200; ++n)
        {
            initialHits += r.collectHits(block(n, 120.0, true), hits);
            r.observe({}, pads);
        }
        REQUIRE(initialHits >= 2);

        // Stop repeats, then change selected track via pads.selected -> 0 hits even though contact/HOLD remains active.
        r.stopRepeats();
        pads.selected = 5;
        r.observe({}, pads);
        int afterStopHits = 0;
        for (long n = 200; n < 500; ++n)
        {
            afterStopHits += r.collectHits(block(n, 120.0, true), hits);
            r.observe({}, pads);
        }
        CHECK(afterStopHits == 0);

        // New strip touch (after lifting if still held down) re-arms repeat on the newly selected track 5.
        if (! useHold)
            r.onStrip(80, false);
        r.onStrip(80, true);
        int rearmedHits = 0;
        for (long n = 500; n < 700; ++n)
        {
            const int k = r.collectHits(block(n, 120.0, true), hits);
            for (int i = 0; i < k; ++i)
                CHECK(hits[static_cast<std::size_t>(i)].track == 5);
            rearmedHits += k;
            r.observe({}, pads);
        }
        CHECK(rearmedHits >= 2);
    };

    runWithHold(false);
    runWithHold(true);
}
