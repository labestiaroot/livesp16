// The TX lamp frame and its schedule, the LCD touch debounce and calibration, the strip codec.
#include "PanelTestFrames.h"

#include "platform/imx6/io/LampSchedule.h"
#include "platform/imx6/io/PanelMap.h"
#include "platform/imx6/io/StripCodec.h"
#include "platform/imx6/io/TouchDecoder.h"

#include <catch_amalgamated.hpp>

#include <set>

using namespace platform::imx6::io;

namespace
{
constexpr std::int64_t kMs = 1'000'000;
bool txOk(const TxFrame& f)
{
    const auto* b = f.data();
    return b[0] == kTxHeader && b[kTxMarkerOffset] == kTxMarker &&
           crcX25(b, kCrcOffset) == static_cast<std::uint16_t>(b[kCrcOffset] | b[kCrcOffset + 1] << 8);
}
} // namespace

TEST_CASE("imx6 lamps: every lamp control of the vocabulary that the panel has maps to one channel")
{
    std::set<int> rgb, mono;
    for (const auto& l : kLamps)
    {
        INFO(hal::nameOf(l.control));
        CHECK(hal::info(l.control).lamp != hal::LampKind::None);
        CHECK((l.rgb ? rgb : mono).insert(l.channel).second); // no channel twice
        CHECK(l.rgb == (hal::info(l.control).lamp == hal::LampKind::Rgb));
    }
    CHECK(rgb.size() == static_cast<std::size_t>(kRgbChannels));
    // The RGB channels' bytes never overlap the mono bytes, the flags or the trailer.
    std::set<int> bytes;
    for (int ch = 0; ch < kRgbChannels; ++ch)
        for (int k = 0; k < 3; ++k)
            CHECK(bytes.insert(rgbOffset(ch) + k).second);
    for (const auto& m : kMono)
    {
        CHECK(bytes.count(m.byte) == 0);
        CHECK(m.byte < kCrcOffset);
    }
}

TEST_CASE("imx6 lamps: colour x level is scaled to the panel's full scale, mono lamps light and dim")
{
    TxFrame f;
    REQUIRE(f.setLamp(hal::pad(1), {255, 128, 0}, 255));
    const auto* p = f.data() + rgbOffset(0x10);
    CHECK(p[0] == kRgbFullScale);
    CHECK(p[1] == 37);
    CHECK(p[2] == 0);
    REQUIRE(f.setLamp(hal::step(3), {1, 0, 0}, 1)); // a lit channel stays lit
    CHECK(f.data()[rgbOffset(2)] == 1);
    REQUIRE(f.setLamp(hal::Control::Play, {0, 255, 0}, 255));
    const auto& play = kMono[7];
    CHECK((f.data()[play.byte] >> play.bit & 1) == 1);
    CHECK((f.data()[play.flagByte] >> play.bit & 1) == 0);
    REQUIRE(f.setLamp(hal::Control::Play, {0, 255, 0}, 40)); // dim
    CHECK((f.data()[play.flagByte] >> play.bit & 1) == 1);
    REQUIRE(f.setLamp(hal::Control::Play, {0, 0, 0}, 255)); // black = off
    CHECK((f.data()[play.byte] >> play.bit & 1) == 0);
    CHECK_FALSE(f.setLamp(hal::Control::Knob1, {255, 255, 255}, 255)); // no lamp
    f.finish();
    CHECK(txOk(f));
    CHECK(f.data()[kTxBrightnessOffset] == 4);
}

TEST_CASE("audit-v1 M2: TxFrame::setRgb clamps raw RGB bytes to kRgbFullScale (74) and preserves sub-clamp values",
          "[audit-v1][imx6]")
{
    TxFrame f;
    f.setRgb(0x10, 255, 200, 75);
    const auto* p = f.data() + rgbOffset(0x10);
    CHECK(p[0] == kRgbFullScale);
    CHECK(p[1] == kRgbFullScale);
    CHECK(p[2] == kRgbFullScale);

    f.setRgb(0x11, 10, 40, 74);
    const auto* q = f.data() + rgbOffset(0x11);
    CHECK(q[0] == 10);
    CHECK(q[1] == 40);
    CHECK(q[2] == 74);

    // Out-of-range channels must be ignored cleanly without corrupting the TX frame.
    f.setRgb(-1, 255, 255, 255);
    f.setRgb(kRgbChannels, 255, 255, 255);
    f.finish();
    CHECK(txOk(f));
}

TEST_CASE("imx6 lamps: the schedule sends on change at most every 10 ms, else the 4 Hz heartbeat")
{
    LampSchedule s;
    TxFrame out;
    std::int64_t wait = 0;
    REQUIRE(s.take(0, out, wait)); // the first frame at once
    CHECK(txOk(out));
    CHECK_FALSE(s.take(5 * kMs, out, wait));
    CHECK(wait >= 240 * kMs);
    TxFrame lit;
    lit.setLamp(hal::Control::Rec, {255, 0, 0}, 255);
    lit.finish();
    s.publish(lit);
    CHECK_FALSE(s.take(6 * kMs, out, wait)); // within 10 ms of the last frame
    CHECK(wait <= 4 * kMs);
    REQUIRE(s.take(10 * kMs, out, wait));
    CHECK(out == lit);
    s.publish(lit); // the same frame again is no change
    CHECK_FALSE(s.take(30 * kMs, out, wait));
    CHECK_FALSE(s.take(259 * kMs, out, wait));
    REQUIRE(s.take(260 * kMs, out, wait)); // heartbeat
    CHECK(out == lit);
}

TEST_CASE("imx6 lamps: HardMute marks every frame at once; standby sends dark frames with the flag for good")
{
    LampSchedule s;
    TxFrame out, lit;
    std::int64_t wait = 0;
    REQUIRE(s.take(0, out, wait));
    lit.setLamp(hal::pad(2), {255, 255, 255}, 255);
    lit.finish();
    s.publish(lit);
    REQUIRE(s.take(20 * kMs, out, wait));
    CHECK_FALSE(out.hardMuted());
    s.setHardMute(true);
    REQUIRE(s.take(31 * kMs, out, wait));
    CHECK(out.hardMuted());
    CHECK(txOk(out));
    CHECK(out.data()[rgbOffset(0x11)] == kRgbFullScale); // the lamps stay
    s.enterStandby();
    REQUIRE(s.take(42 * kMs, out, wait));
    CHECK(out.standby());
    CHECK(out.hardMuted());
    CHECK(out.data()[rgbOffset(0x11)] == 0);
    CHECK(txOk(out));
    s.publish(lit);                        // ignored from now on
    REQUIRE(s.take(300 * kMs, out, wait)); // resent on the heartbeat
    CHECK(out.standby());
    CHECK(out.data()[rgbOffset(0x11)] == 0);
    s.setHardMute(false); // standby keeps it
    REQUIRE(s.take(310 * kMs, out, wait));
    CHECK(out.hardMuted());
}

TEST_CASE("imx6 touch: Down after 4 stable samples, Move, Up after 3 samples outside, in 800 x 480 points")
{
    paneltest::RxFrame f;
    TouchDecoder d;
    hal::TouchEvent e;
    auto [rx, ry] = paneltest::rawTouch(400, 240);
    f.touch(rx, ry);
    f.finish();
    for (int i = 0; i < 3; ++i)
        CHECK_FALSE(d.decode(f.b.data(), i, e));
    REQUIRE(d.decode(f.b.data(), 3, e));
    CHECK(e.kind == hal::TouchEvent::Kind::Down);
    CHECK(e.x == 400);
    CHECK(e.y == 240);
    CHECK(e.timeNs == 3);
    CHECK_FALSE(d.decode(f.b.data(), 4, e)); // no motion
    std::tie(rx, ry) = paneltest::rawTouch(410, 250);
    f.touch(rx, ry);
    f.finish();
    REQUIRE(d.decode(f.b.data(), 5, e));
    CHECK(e.kind == hal::TouchEvent::Kind::Move);
    CHECK(e.x == 410);
    CHECK(e.y == 250);
    f.touch(0, 0);
    f.finish();
    CHECK_FALSE(d.decode(f.b.data(), 6, e));
    CHECK_FALSE(d.decode(f.b.data(), 7, e));
    REQUIRE(d.decode(f.b.data(), 8, e));
    CHECK(e.kind == hal::TouchEvent::Kind::Up);
    CHECK(e.x == 410);
}

TEST_CASE("imx6 touch: jumps and single glitches never touch")
{
    paneltest::RxFrame f;
    TouchDecoder d;
    hal::TouchEvent e;
    int k = 0;
    for (int i = 0; i < 12; ++i) // every sample far from the last: never stable
    {
        f.touch(i % 2 ? 200 : 800, 500);
        f.finish();
        CHECK_FALSE(d.decode(f.b.data(), k++, e));
    }
    f.touch(500, 500); // three stable samples, then a lift
    f.finish();
    for (int i = 0; i < 3; ++i)
        CHECK_FALSE(d.decode(f.b.data(), k++, e));
    f.touch(0, 0);
    f.finish();
    CHECK_FALSE(d.decode(f.b.data(), k++, e));
    CHECK_FALSE(d.down());
}

TEST_CASE("imx6 touch: the factory map matches v1's, setCalibration's affine map replaces it")
{
    const auto c = factoryTouchCalibration();
    int x = 0, y = 0;
    touchToScreen(c, 940, 87, x, y);
    CHECK((x == 40 && y == 29));
    touchToScreen(c, 72, 866, x, y);
    CHECK((x == 760 && y == 434));
    touchToScreen(c, 1023, 1023, x, y);
    CHECK((x >= 0 && x < 800 && y >= 0 && y < 480)); // lint-ok: screen size, not a count

    // Three calibration targets → the affine map; it reproduces them and is used by the decoder.
    const int screen[3][2] = {{100, 100}, {700, 100}, {400, 400}};
    int raw[3][2];
    for (int i = 0; i < 3; ++i)
    {
        auto [rx, ry] = paneltest::rawTouch(screen[i][0] + 5, screen[i][1] - 3); // a slightly shifted panel
        raw[i][0] = rx;
        raw[i][1] = ry;
    }
    hal::TouchCalibration solved;
    REQUIRE(solveTouchCalibration(raw, screen, solved));
    for (int i = 0; i < 3; ++i)
    {
        touchToScreen(solved, raw[i][0], raw[i][1], x, y);
        CHECK(std::abs(x - screen[i][0]) <= 1);
        CHECK(std::abs(y - screen[i][1]) <= 1);
    }
    const int line[3][2] = {{0, 0}, {1, 1}, {2, 2}};
    CHECK_FALSE(solveTouchCalibration(line, screen, solved));

    TouchDecoder d;
    hal::TouchCalibration shift;
    shift.c = 10; // identity + 10 px right
    d.setCalibration(shift);
    paneltest::RxFrame f;
    f.touch(300, 200);
    f.finish();
    hal::TouchEvent e;
    for (int i = 0; i < 3; ++i)
        CHECK_FALSE(d.decode(f.b.data(), i, e));
    REQUIRE(d.decode(f.b.data(), 3, e));
    CHECK(e.x == 310);
    CHECK(e.y == 200);
}

TEST_CASE("imx6 strip: contact, moves and release from the 4-byte CDC frames")
{
    auto frame = [](int position, bool contact)
    {
        const unsigned word = static_cast<unsigned>(position) | (contact ? 0x8000u : 0u);
        return std::array<std::uint8_t, 4>{static_cast<std::uint8_t>(0x7f - (word & 0xff)),
                                           static_cast<std::uint8_t>(word >> 8), 0, 0};
    };
    for (int p : {0, 1, 64, 127})
    {
        const auto f = frame(p, true);
        const auto s = decodeStripFrame(f.data());
        CHECK(s.position == p);
        CHECK(s.contact);
    }
    StripDecoder d;
    hal::StripEvent e;
    CHECK_FALSE(d.decode(frame(10, false).data(), 0, e));
    REQUIRE(d.decode(frame(10, true).data(), 1, e));
    CHECK((e.contact && e.position == 10 && e.timeNs == 1));
    CHECK_FALSE(d.decode(frame(10, true).data(), 2, e));
    REQUIRE(d.decode(frame(90, true).data(), 3, e));
    CHECK((e.contact && e.position == 90));
    REQUIRE(d.decode(frame(0, false).data(), 4, e)); // default releaseFrames = 1 (immediate single-frame lift)
    CHECK((! e.contact && e.position == 90));
    CHECK_FALSE(d.decode(frame(0, false).data(), 5, e));
    CHECK_FALSE(d.decode(frame(0, false).data(), 6, e));
}

TEST_CASE("imx6 strip: wouldEmit tracks contact onset, steady repeat, movement, release and idle", "[imx6][strip]")
{
    auto frame = [](int position, bool contact)
    {
        const unsigned word = static_cast<unsigned>(position) | (contact ? 0x8000u : 0u);
        return std::array<std::uint8_t, 4>{static_cast<std::uint8_t>(0x7f - (word & 0xff)),
                                           static_cast<std::uint8_t>(word >> 8), 0, 0};
    };

    StripDecoder d;
    hal::StripEvent e{};

    // Inactive, no contact -> false.
    CHECK_FALSE(d.wouldEmit(frame(20, false).data()));

    // Initial contact -> true; decode consumes it, then repeated identical frame -> false.
    CHECK(d.wouldEmit(frame(25, true).data()));
    REQUIRE(d.decode(frame(25, true).data(), 1, e));
    CHECK((e.contact && e.position == 25));
    CHECK_FALSE(d.wouldEmit(frame(25, true).data()));
    CHECK_FALSE(d.decode(frame(25, true).data(), 2, e));

    // Move while maintaining contact -> true.
    CHECK(d.wouldEmit(frame(64, true).data()));
    REQUIRE(d.decode(frame(64, true).data(), 3, e));
    CHECK((e.contact && e.position == 64));
    CHECK_FALSE(d.wouldEmit(frame(64, true).data()));

    // Release (contact == false while previously touched): default releaseFrames = 1 emits on 1st lift frame, then idle
    // -> false.
    CHECK(d.wouldEmit(frame(0, false).data()));
    REQUIRE(d.decode(frame(0, false).data(), 4, e));
    CHECK((! e.contact && e.position == 64));
    CHECK_FALSE(d.wouldEmit(frame(0, false).data()));
    CHECK_FALSE(d.decode(frame(0, false).data(), 5, e));
    CHECK_FALSE(d.decode(frame(0, false).data(), 6, e));

    // reset() returns to inactive state without emitting on no-contact frames.
    REQUIRE(d.decode(frame(50, true).data(), 6, e));
    d.reset();
    CHECK_FALSE(d.wouldEmit(frame(50, false).data()));
    CHECK(d.wouldEmit(frame(50, true).data()));
}

TEST_CASE(
    "imx6 lamps: hasPending reflects initial state, quiet/same-frame publish, distinct publish, HardMute and Standby",
    "[imx6][lamps]")
{
    LampSchedule s;
    TxFrame out, lit, other;
    lit.setLamp(hal::Control::Rec, {255, 0, 0}, 255);
    lit.finish();
    other.setLamp(hal::Control::Play, {0, 255, 0}, 255);
    other.finish();

    std::int64_t wait = 0;

    // True initially (!sentOnce_), then false once take() emits the initial frame.
    CHECK(s.hasPending());
    REQUIRE(s.take(0, out, wait));
    CHECK_FALSE(s.hasPending());

    // Remains false in silence and after publishing the exact same frame already emitted.
    CHECK_FALSE(s.take(5 * kMs, out, wait));
    CHECK_FALSE(s.hasPending());
    s.publish(out);
    CHECK_FALSE(s.take(6 * kMs, out, wait));
    CHECK_FALSE(s.hasPending());

    // Distinct publish sets pending true until emitted after kMinGapNs.
    s.publish(lit);
    CHECK(s.hasPending());
    CHECK_FALSE(s.take(8 * kMs, out, wait));
    CHECK(s.hasPending());
    REQUIRE(s.take(15 * kMs, out, wait));
    CHECK_FALSE(s.hasPending());

    // setHardMute(true) sets pending true immediately, cleared by take().
    s.setHardMute(true);
    CHECK(s.hasPending());
    REQUIRE(s.take(26 * kMs, out, wait));
    CHECK_FALSE(s.hasPending());

    // enterStandby() sets pending true immediately, cleared by take(); subsequent publish() is ignored.
    s.enterStandby();
    CHECK(s.hasPending());
    REQUIRE(s.take(40 * kMs, out, wait));
    CHECK_FALSE(s.hasPending());
    s.publish(other);
    CHECK_FALSE(s.hasPending());
}

TEST_CASE("imx6 touch: spike rejection, screen deadband, 3-frame lift recovery, and sustained relocation",
          "[imx6][touch]")
{
    paneltest::RxFrame f;
    TouchDecoder d;
    hal::TouchEvent e{};
    std::int64_t t = 0;

    // 4 stable samples bring touch down at (400, 240).
    const auto [rx0, ry0] = paneltest::rawTouch(400, 240);
    f.touch(rx0, ry0);
    f.finish();
    for (int i = 0; i < 3; ++i)
        CHECK_FALSE(d.decode(f.b.data(), t++, e));
    REQUIRE(d.decode(f.b.data(), t++, e));
    REQUIRE(e.kind == hal::TouchEvent::Kind::Down);
    const int baseX = e.x, baseY = e.y;

    // Single-frame raw spike > jumpMax (48) while down is rejected without changing position.
    f.touch(rx0 + 80, ry0);
    f.finish();
    CHECK_FALSE(d.decode(f.b.data(), t++, e));
    CHECK(d.down());

    // Return to base and verify 1-raw-unit jitter (< 2 px deadband) is suppressed.
    f.touch(rx0 + 1, ry0);
    f.finish();
    CHECK_FALSE(d.decode(f.b.data(), t++, e));

    // 2 outside frames (< releaseFrames = 3) followed by recovery keep touch Down without emitting Up.
    f.touch(0, 0);
    f.finish();
    CHECK_FALSE(d.decode(f.b.data(), t++, e));
    CHECK_FALSE(d.decode(f.b.data(), t++, e));
    CHECK(d.down());
    f.touch(rx0, ry0);
    f.finish();
    CHECK_FALSE(d.decode(f.b.data(), t++, e));
    CHECK(d.down());

    // 4 consecutive samples in a relocated zone (> jumpMax away) cleanly relocate and emit Move.
    const auto [rx1, ry1] = paneltest::rawTouch(600, 240);
    REQUIRE(std::abs(rx1 - rx0) > 48);
    f.touch(rx1, ry1);
    f.finish();
    for (int i = 0; i < 3; ++i)
        CHECK_FALSE(d.decode(f.b.data(), t++, e));
    REQUIRE(d.decode(f.b.data(), t++, e));
    CHECK(e.kind == hal::TouchEvent::Kind::Move);
    CHECK(e.x == 600);
    CHECK(e.y == 240);
    CHECK(e.x != baseX);
    CHECK(e.y == baseY);

    // 3 consecutive outside frames emit Up.
    f.touch(0, 0);
    f.finish();
    CHECK_FALSE(d.decode(f.b.data(), t++, e));
    CHECK_FALSE(d.decode(f.b.data(), t++, e));
    REQUIRE(d.decode(f.b.data(), t++, e));
    CHECK(e.kind == hal::TouchEvent::Kind::Up);
    CHECK_FALSE(d.down());
}

TEST_CASE("imx6 strip: 1-frame dropout recovery, edge-glitch rejection, and monotonic extreme sweeps", "[imx6][strip]")
{
    auto frame = [](int position, bool contact)
    {
        const unsigned word = static_cast<unsigned>(position) | (contact ? 0x8000u : 0u);
        return std::array<std::uint8_t, 4>{static_cast<std::uint8_t>(0x7f - (word & 0xff)),
                                           static_cast<std::uint8_t>(word >> 8), 0, 0};
    };

    StripDecoder d;
    hal::StripEvent e{};
    std::int64_t t = 1;

    // Land at 64.
    REQUIRE(d.wouldEmit(frame(64, true).data()));
    REQUIRE(d.decode(frame(64, true).data(), t++, e));
    CHECK((e.contact && e.position == 64));

    // With default releaseFrames = 1, a contact=false frame emits release immediately and next contact=true re-engages.
    CHECK(d.wouldEmit(frame(0, false).data()));
    REQUIRE(d.decode(frame(0, false).data(), t++, e));
    CHECK((! e.contact && e.position == 64));
    CHECK(d.wouldEmit(frame(64, true).data()));
    REQUIRE(d.decode(frame(64, true).data(), t++, e));
    CHECK((e.contact && e.position == 64));

    // Single-frame edge glitch to 0 or 127 (>= edgeGlitchDelta = 24) is held/rejected; wouldEmit matches decode.
    CHECK_FALSE(d.wouldEmit(frame(0, true).data()));
    CHECK_FALSE(d.decode(frame(0, true).data(), t++, e));
    CHECK_FALSE(d.wouldEmit(frame(127, true).data()));
    CHECK_FALSE(d.decode(frame(127, true).data(), t++, e));
    CHECK_FALSE(d.wouldEmit(frame(64, true).data()));
    CHECK_FALSE(d.decode(frame(64, true).data(), t++, e));

    // Monotonic sweep down to 0 (steps < 24) emits smoothly including 0.
    for (int p : {45, 25, 10, 0})
    {
        CHECK(d.wouldEmit(frame(p, true).data()));
        REQUIRE(d.decode(frame(p, true).data(), t++, e));
        CHECK((e.contact && e.position == p));
    }

    // Monotonic sweep up to 127 (steps < 24) emits smoothly including 127.
    for (int p : {20, 40, 60, 80, 100, 115, 127})
    {
        CHECK(d.wouldEmit(frame(p, true).data()));
        REQUIRE(d.decode(frame(p, true).data(), t++, e));
        CHECK((e.contact && e.position == p));
    }
}

TEST_CASE("imx6 strip BUG3: default StripConfig releaseFrames == 1 and explicit StripConfig{.releaseFrames = 2} "
          "multi-frame release",
          "[imx6][strip][bug3]")
{
    auto frame = [](int position, bool contact)
    {
        const unsigned word = static_cast<unsigned>(position) | (contact ? 0x8000u : 0u);
        return std::array<std::uint8_t, 4>{static_cast<std::uint8_t>(0x7f - (word & 0xff)),
                                           static_cast<std::uint8_t>(word >> 8), 0, 0};
    };

    CHECK(StripConfig{}.releaseFrames == 1);

    StripDecoder d(StripConfig{.releaseFrames = 2});
    hal::StripEvent e{};
    std::int64_t t = 1;

    REQUIRE(d.decode(frame(72, true).data(), t++, e));
    CHECK((e.contact && e.position == 72));

    // 1st contact=false frame is held (1-frame dropout recovery).
    CHECK_FALSE(d.wouldEmit(frame(0, false).data()));
    CHECK_FALSE(d.decode(frame(0, false).data(), t++, e));
    CHECK_FALSE(d.wouldEmit(frame(72, true).data()));
    CHECK_FALSE(d.decode(frame(72, true).data(), t++, e));

    // 2 consecutive contact=false frames emit release with last touched position.
    CHECK_FALSE(d.wouldEmit(frame(0, false).data()));
    CHECK_FALSE(d.decode(frame(0, false).data(), t++, e));
    CHECK(d.wouldEmit(frame(0, false).data()));
    REQUIRE(d.decode(frame(0, false).data(), t++, e));
    CHECK((! e.contact && e.position == 72));
    CHECK_FALSE(d.wouldEmit(frame(0, false).data()));
    CHECK_FALSE(d.decode(frame(0, false).data(), t++, e));
}
