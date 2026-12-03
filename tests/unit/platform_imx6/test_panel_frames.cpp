// The panel's RX frames → hal::ControlEvents (ported from v1 tests/unit/panel/test_panel_frames.cpp): synthetic frames
// from the emulator's documented layout, every control the panel carries.
#include "PanelTestFrames.h"

#include "platform/imx6/io/PanelCodec.h"

#include <catch_amalgamated.hpp>

#include <utility>
#include <vector>

using namespace platform::imx6::io;
using Kind = hal::ControlEvent::Kind;

namespace
{
constexpr std::int64_t kMs = 1'000'000;

struct Sink final : hal::TriggerSink
{
    struct Hit
    {
        int pad, velocity;
        bool release;
    };
    std::vector<Hit> hits;
    void padHit(base::PadIndex p, int velocity, std::int64_t) noexcept override { hits.push_back({p.value(), velocity, false}); }
    void padRelease(base::PadIndex p, std::int64_t) noexcept override { hits.push_back({p.value(), 0, true}); }
};

std::vector<hal::ControlEvent> run(PanelDecoder& d, paneltest::RxFrame& f, std::int64_t t = 0)
{
    EventBatch batch;
    REQUIRE(rxFrameOk(f.finish()));
    d.decode(f.b.data(), t, batch);
    return {batch.events.begin(), batch.events.begin() + batch.count};
}

PanelDecoder primed(paneltest::RxFrame& f)
{
    PanelDecoder d;
    run(d, f);
    return d;
}
} // namespace

TEST_CASE("imx6 panel: CRC-16/X-25 and the header gate every frame")
{
    paneltest::RxFrame f;
    REQUIRE(rxFrameOk(f.finish()));
    f.b[10] ^= 1;
    CHECK_FALSE(rxFrameOk(f.b.data()));
    f.b[10] ^= 1;
    f.b[0] = 2;
    CHECK_FALSE(rxFrameOk(f.finish()));
    const std::uint8_t text[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    CHECK(crcX25(text, 9) == 0x906E); // the CRC-16/X-25 check value
}

TEST_CASE("imx6 panel: every button role produces Press and Release of its control")
{
    for (const auto& role : kButtons)
    {
        INFO(hal::nameOf(role.control) << " at byte " << int(role.byte) << " bit " << int(role.bit));
        paneltest::RxFrame f;
        auto d = primed(f);
        f.button(role.byte, role.bit, true);
        auto ev = run(d, f, 10 * kMs);
        REQUIRE(ev.size() == 1);
        CHECK(ev[0].kind == Kind::Press);
        CHECK(ev[0].control == role.control);
        CHECK(ev[0].source == hal::kSourcePanel);
        CHECK(ev[0].timeNs == 10 * kMs);
        CHECK(run(d, f).empty()); // levels: no repeat while held
        f.button(role.byte, role.bit, false);
        ev = run(d, f);
        REQUIRE(ev.size() == 1);
        CHECK(ev[0].kind == Kind::Release);
        CHECK(ev[0].control == role.control);
    }
}

TEST_CASE("imx6 panel: inert bits produce nothing")
{
    paneltest::RxFrame f;
    auto d = primed(f);
    for (auto [byte, bit] : {std::pair {1, 0}, {5, 7}})
        f.button(byte, bit, true);
    CHECK(run(d, f).empty());
}

TEST_CASE("imx6 panel: chords report every key in one frame")
{
    paneltest::RxFrame f;
    auto d = primed(f);
    f.button(2, 0, true); // shift
    f.button(2, 7, true); // pattern
    const auto ev = run(d, f);
    REQUIRE(ev.size() == 2);
    CHECK(ev[0].control == hal::Control::Shift);
    CHECK(ev[1].control == hal::Control::Pattern);
}

TEST_CASE("imx6 panel: pads hit with the emulator's velocities, reach the trigger sink first, then release")
{
    Sink sink;
    for (int velocity : {1, 2, 50, 100, 110, 126, 127})
        for (int n : {1, 5, 16})
        {
            INFO("pad " << n << " velocity " << velocity);
            paneltest::RxFrame f;
            auto d = primed(f);
            d.setTriggers(&sink);
            sink.hits.clear();
            f.pad(n, PadCurve::emulatorWord(velocity), 512);
            CHECK(run(d, f, 3 * kMs).empty()); // peakHoldFrames = 2 (frame 1 holds)
            CHECK(sink.hits.empty());
            auto ev = run(d, f, 6 * kMs); // frame 2 emits hit
            REQUIRE(ev.size() == 1);
            CHECK(ev[0].kind == Kind::Press);
            CHECK(ev[0].control == hal::pad(n));
            CHECK(ev[0].value == velocity);
            REQUIRE(sink.hits.size() == 1);
            CHECK(sink.hits[0].pad == n - 1);
            CHECK(sink.hits[0].velocity == velocity);
            CHECK(run(d, f, 9 * kMs).empty()); // held, same pressure
            f.pad(n, 0, 0);
            CHECK(run(d, f, 12 * kMs).empty()); // releaseHoldFrames = 2 (frame 1 holds)
            CHECK(sink.hits.size() == 1);
            ev = run(d, f, 15 * kMs); // frame 2 emits release
            REQUIRE(ev.size() == 1);
            CHECK(ev[0].kind == Kind::Release);
            CHECK(ev[0].control == hal::pad(n));
            REQUIRE(sink.hits.size() == 2);
            CHECK(sink.hits[1].release);
        }
}

TEST_CASE("imx6 panel: a pad needs contact and a pressure above the threshold")
{
    paneltest::RxFrame f;
    auto d = primed(f);
    f.pad(3, 800, 59); // no contact
    CHECK(run(d, f, 3 * kMs).empty());
    CHECK(run(d, f, 6 * kMs).empty());
    f.pad(3, 168, 512); // below the hit threshold (169)
    CHECK(run(d, f, 9 * kMs).empty());
    CHECK(run(d, f, 12 * kMs).empty());
    f.pad(3, 169, 512);
    CHECK(run(d, f, 15 * kMs).empty()); // peak-hold frame 1
    const auto ev = run(d, f, 18 * kMs); // peak-hold frame 2
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].value == 1);
}

TEST_CASE("imx6 panel: PAD THRESHOLD raises the hit threshold, PAD SENSITIVITY scales the velocity")
{
    DecoderConfig c;
    c.pads.thresholdStep = 3; // +16 words
    PanelDecoder d(c);
    paneltest::RxFrame f;
    run(d, f, 0);
    f.pad(1, 180, 512);
    CHECK(run(d, f, 3 * kMs).empty());
    CHECK(run(d, f, 6 * kMs).empty());
    f.pad(1, 185, 512);
    CHECK(run(d, f, 9 * kMs).empty()); // peak-hold frame 1
    CHECK(run(d, f, 12 * kMs).size() == 1); // peak-hold frame 2

    PadCalibration soft;
    soft.sensitivity = 16; // twice the word above the floor
    PadCurve neutral, hot(soft);
    const int word = PadCurve::emulatorWord(40);
    CHECK(neutral.velocity(word) == 40);
    CHECK(hot.velocity(word) > 70);
    CHECK(hot.velocity(1023) == 127);
}

TEST_CASE("imx6 panel: pressure while held is Pressure 0-127")
{
    paneltest::RxFrame f;
    auto d = primed(f);
    CHECK(d.padCurve(6).releaseWord() == 130); // 169 * 77 / 100
    f.pad(7, 300, 512);
    REQUIRE(run(d, f, 3 * kMs).empty()); // peak-hold frame 1
    REQUIRE(run(d, f, 6 * kMs).size() == 1); // peak-hold frame 2
    f.pad(7, 874, 512);
    auto ev = run(d, f, 9 * kMs);
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].kind == Kind::Pressure);
    CHECK(ev[0].control == hal::pad(7));
    CHECK(ev[0].value == 127);
    f.pad(7, 140, 512); // above the release word (130): stays held and updates aftertouch
    ev = run(d, f, 12 * kMs);
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].kind == Kind::Pressure);
    CHECK(ev[0].value == 0);
    f.pad(7, 100, 512); // below the release word (130): enters release hysteresis (2 frames)
    CHECK(run(d, f, 15 * kMs).empty());
    ev = run(d, f, 18 * kMs);
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].kind == Kind::Release);
    CHECK(ev[0].control == hal::pad(7));
}

TEST_CASE("imx6 panel: encoder and selector counters are cumulative int16 with wrap-around")
{
    paneltest::RxFrame f;
    f.counter(0x30 + 4, 0x7ffe); // knob 3 starts anywhere: the first frame is the reference
    f.counter(0x3c, 0xffff);
    auto d = primed(f);
    f.counter(0x30 + 4, 0x8001); // +3 across the int16 wrap
    f.counter(0x3c, 0x0001);     // +2 across zero
    auto ev = run(d, f);
    REQUIRE(ev.size() == 2);
    CHECK(ev[0].kind == Kind::Turn);
    CHECK(ev[0].control == hal::knob(3));
    CHECK(ev[0].value == 3);
    CHECK(ev[1].control == hal::Control::Selector);
    CHECK(ev[1].value == 2);
    for (int k = 1; k <= base::kKnobs; ++k)
    {
        f.counter(0x30 + 2 * (k - 1), (k == 3 ? 0x8001 : 0) - k);
        ev = run(d, f);
        REQUIRE(ev.size() == 1);
        CHECK(ev[0].control == hal::knob(k));
        CHECK(ev[0].value == -k);
    }
}

TEST_CASE("imx6 panel: analog pots are absolute 0-1023, clockwise more, with a deadband")
{
    paneltest::RxFrame f;
    PanelDecoder d;
    auto ev = run(d, f); // first frame: every pot reports its position
    REQUIRE(ev.size() == 3);
    CHECK(ev[0].control == hal::Control::AfsDrive);
    CHECK(ev[0].value == 0);
    CHECK(ev[1].control == hal::Control::MainVolume);
    CHECK(ev[1].value == 1023);
    CHECK(ev[2].control == hal::Control::AfsHpCutoff);
    CHECK(ev[2].value == 0);
    f.word(38, 1023 - 512);
    f.word(40, 1022); // 1 LSB: inside the deadband
    ev = run(d, f);
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].kind == Kind::Value);
    CHECK(ev[0].control == hal::Control::AfsDrive);
    CHECK(ev[0].value == 512);
    f.word(40, 1023);
    CHECK(run(d, f).empty());
    f.word(40, 500);
    f.word(42, 0); // HP CUTOFF full
    ev = run(d, f);
    REQUIRE(ev.size() == 2);
    CHECK(ev[0].value == 500);
    CHECK(ev[1].control == hal::Control::AfsHpCutoff);
    CHECK(ev[1].value == 1023);
}

TEST_CASE("imx6 panel: the first frame reports held buttons and pads but no counter motion")
{
    paneltest::RxFrame f;
    f.button(2, 3, true); // play held at start
    f.counter(0x30, 1234);
    f.pad(2, PadCurve::emulatorWord(64), 512);
    PanelDecoder d;
    int presses = 0, turns = 0;
    for (const std::int64_t t : {0 * kMs, 3 * kMs}) // 2 frames (6 ms) completes default peakHoldFrames
    {
        for (const auto& e : run(d, f, t))
        {
            presses += e.kind == Kind::Press;
            turns += e.kind == Kind::Turn;
        }
    }
    CHECK(presses == 2);
    CHECK(turns == 0);
}

TEST_CASE("imx6 panel: the power key (debounced) is Press / Release of Control::Power")
{
    for (const bool activeLow : {true, false}) // the hardware; the emulator (power_key=high)
    {
        INFO("active-low " << activeLow);
        paneltest::RxFrame f;
        auto key = [&](bool pressed) { f.button(kPowerKeyByte, kPowerKeyBit, pressed != activeLow); };
        DecoderConfig config;
        config.powerActiveLow = activeLow;
        PanelDecoder d(config);
        std::int64_t t = 0;
        auto frames = [&](int ms) { // one frame every 3 ms for `ms`; the power events seen
            std::vector<Kind> power;
            for (const std::int64_t end = t + ms * kMs; t < end; t += 3 * kMs)
                for (const auto& e : run(d, f, t))
                    if (e.control == hal::Control::Power)
                        power.push_back(e.kind);
            return power;
        };
        key(false);
        CHECK(frames(100).empty());
        CHECK(d.powerLevel() == (activeLow ? 1 : 0));
        key(true);
        CHECK(frames(30).empty()); // a 30 ms glitch: below the debounce
        key(false);
        CHECK(frames(100).empty());
        key(true);
        CHECK(frames(30).empty()); // not yet 50 ms down
        CHECK(frames(30) == std::vector {Kind::Press});
        CHECK(frames(300).empty()); // held: once
        key(false);
        CHECK(frames(100) == std::vector {Kind::Release});
        key(true);
        CHECK(frames(100) == std::vector {Kind::Press}); // the next press fires again
    }
}

TEST_CASE("imx6 panel: a power key that reads pressed when the link opens never fires; the next press does")
{
    paneltest::RxFrame f;
    PanelDecoder d;
    std::int64_t t = 0;
    int presses = 0;
    auto frames = [&](int ms) {
        for (const std::int64_t end = t + ms * kMs; t < end; t += 3 * kMs)
            for (const auto& e : run(d, f, t))
                presses += e.control == hal::Control::Power && e.kind == Kind::Press;
    };
    f.button(kPowerKeyByte, kPowerKeyBit, false); // reads "pressed"
    frames(200);
    CHECK(presses == 0);
    f.button(kPowerKeyByte, kPowerKeyBit, true); // idle
    frames(200);
    CHECK(presses == 0);
    f.button(kPowerKeyByte, kPowerKeyBit, false);
    frames(100);
    CHECK(presses == 1);
}

TEST_CASE("imx6 panel: parseStockPadCalibrationText parses INI and XML thresholds and differentiates per-pad curves",
          "[imx6][panel]")
{
    CHECK_FALSE(parseStockPadCalibrationText("").has_value());
    CHECK_FALSE(parseStockPadCalibrationText("CALIB_VALUE_PAD1=47\nCALIB_VALUE_PAD2=505\nCALIB_VALUE_PAD17=200\n").has_value());

    const std::string_view ini =
        "# stock padcalibration\n"
        "CALIB_VALUE_PAD1 = 96\n"
        "CALIB_VALUE_PAD2 = 400\n"
        "CALIB_VALUE_PAD3 = 47\n"  // below 48: ignored (falls back to 169)
        "CALIB_VALUE_PAD4 = 505\n" // above 504: ignored (falls back to 169)
        "CALIB_VALUE_PAD5: '250'\n"
        "XCALIB_VALUE_PAD6=120\n"; // word boundary guard: ignored
    const auto parsedIni = parseStockPadCalibrationText(ini);
    REQUIRE(parsedIni.has_value());
    CHECK((*parsedIni)[0] == 96);
    CHECK((*parsedIni)[1] == 400);
    CHECK((*parsedIni)[2] == 169);
    CHECK((*parsedIni)[3] == 169);
    CHECK((*parsedIni)[4] == 250);
    CHECK((*parsedIni)[5] == 169);

    const std::string_view xml =
        "<calib>\n"
        "  <CALIB_VALUE_PAD1>80</CALIB_VALUE_PAD1>\n"
        "  <CALIB_VALUE_PAD16 value=\"320\"/>\n"
        "</calib>\n";
    const auto parsedXml = parseStockPadCalibrationText(xml);
    REQUIRE(parsedXml.has_value());
    CHECK((*parsedXml)[0] == 80);
    CHECK((*parsedXml)[15] == 320);

    // Distinct per-pad thresholds produce distinct 10-bit PadCurve responses in PanelDecoder.
    DecoderConfig cfg;
    cfg.padThresholds = *parsedIni;
    cfg.fixedVelocity = true;
    PanelDecoder d(cfg);
    paneltest::RxFrame f;
    run(d, f, 0);
    f.pad(1, 220, 512); // above pad 1 threshold (96) -> triggers
    f.pad(2, 220, 512); // below pad 2 threshold (400) -> silent
    const auto ev = run(d, f, 3 * kMs);
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].control == hal::pad(1));
    CHECK(ev[0].kind == Kind::Press);
    CHECK(d.padCurve(0).velocity(220) > 0);
    CHECK(d.padCurve(1).velocity(220) == 0);
}

TEST_CASE("imx6 panel: 2-frame peak-hold captures peak velocity, early drop flushes peak, and fixedVelocity bypasses",
          "[imx6][panel]")
{
    // 1. Frame 1 modest hit (200), Frame 2 stronger hit (650) -> emits peak velocity from 650 on frame 2.
    {
        paneltest::RxFrame f;
        auto d = primed(f);
        f.pad(4, 200, 512);
        CHECK(run(d, f, 3 * kMs).empty());
        f.pad(4, 650, 512);
        const auto ev = run(d, f, 6 * kMs);
        REQUIRE(ev.size() == 1);
        CHECK(ev[0].kind == Kind::Press);
        CHECK(ev[0].control == hal::pad(4));
        CHECK(ev[0].value == d.padCurve(3).velocity(650));
    }

    // 2. Frame 1 hit (500), Frame 2 drops below threshold (100) -> immediately emits captured peak from 500.
    {
        paneltest::RxFrame f;
        auto d = primed(f);
        f.pad(4, 500, 512);
        CHECK(run(d, f, 3 * kMs).empty());
        f.pad(4, 100, 512);
        const auto ev = run(d, f, 6 * kMs);
        REQUIRE(ev.size() == 1);
        CHECK(ev[0].kind == Kind::Press);
        CHECK(ev[0].value == d.padCurve(3).velocity(500));
        // Frame 2 already counted as release hold frame 1 (< 130); frame 3 emits Release.
        const auto rel = run(d, f, 9 * kMs);
        REQUIRE(rel.size() == 1);
        CHECK(rel[0].kind == Kind::Release);
    }

    // 3. fixedVelocity = true bypasses peak-hold for immediate 0-lag Press on frame 1.
    {
        paneltest::RxFrame f;
        auto d = primed(f);
        d.setFixedVelocity(true);
        f.pad(4, 300, 512);
        const auto ev = run(d, f, 3 * kMs);
        REQUIRE(ev.size() == 1);
        CHECK(ev[0].kind == Kind::Press);
        CHECK(ev[0].value == d.padCurve(3).velocity(300));
    }
}

TEST_CASE("imx6 panel: 12 ms anti-retrigger and 2-frame 77 pct release hysteresis suppress bounce",
          "[imx6][panel]")
{
    paneltest::RxFrame f;
    auto d = primed(f);
    REQUIRE(d.padCurve(0).releaseWord() == 130);

    // Hit and release at t = 15 ms.
    f.pad(1, 400, 512);
    CHECK(run(d, f, 3 * kMs).empty());
    REQUIRE(run(d, f, 6 * kMs).size() == 1);

    // 1 transient frame below 130 followed by recovery above 130 does NOT release.
    f.pad(1, 100, 512);
    CHECK(run(d, f, 9 * kMs).empty());
    f.pad(1, 400, 512);
    CHECK(run(d, f, 12 * kMs).empty());

    // 2 consecutive frames below 130 emit Release at t = 18 ms.
    f.pad(1, 100, 512);
    CHECK(run(d, f, 15 * kMs).empty());
    auto rel = run(d, f, 18 * kMs);
    REQUIRE(rel.size() == 1);
    CHECK(rel[0].kind == Kind::Release);

    // Re-hit inside antiRetriggerNs (12 ms from t = 18 ms -> < 30 ms) is suppressed.
    f.pad(1, 500, 512);
    CHECK(run(d, f, 21 * kMs).empty());
    CHECK(run(d, f, 24 * kMs).empty());
    CHECK(run(d, f, 27 * kMs).empty());

    // At >= 12 ms after release (t = 30 ms, 33 ms), 2-frame peak-hold triggers normally.
    CHECK(run(d, f, 30 * kMs).empty());
    const auto rehit = run(d, f, 33 * kMs);
    REQUIRE(rehit.size() == 1);
    CHECK(rehit[0].kind == Kind::Press);
    CHECK(rehit[0].value == d.padCurve(0).velocity(500));
}
