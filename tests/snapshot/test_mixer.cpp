// MIXER against v1's frame (tests/snapshot/v1/mixer.dl): the 16 ChannelStrips, the SEND / MASTER bus pair, the narrow
// rail (ANALOG FILTER, the FX SETTING card, OUTPUT SETTING) and the MIXER strip, opened from HOME.
#include "snapshot/Fixture.h"

#include "gui/core/Touch.h"
#include "gui/screens/mixer/GainDb.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/Meter.h"

#include <catch_amalgamated.hpp>

#include <cmath>

TEST_CASE("snapshot.mixer: MIXER is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("mixer"));
    const auto d = fx.against("mixer");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
}

namespace
{
// A touch down at canvas (x, y0) on the open screen, dragged to y1 and released there; then the volume of track t.
float dragVolume(snapshot::ShellFixture& fx, int t, float x, float y0, float y1)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    const auto at = [&e](float cx, float cy) {
        e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
    };
    at(x, y0);
    e.value = gui::touch::kDown;
    fx.shell->dispatch(e, fx.now);
    at(x, y1);
    e.value = gui::touch::kDrag;
    fx.shell->dispatch(e, fx.now);
    e.value = gui::touch::kUp;
    fx.shell->dispatch(e, fx.now);
    return fx.values.get("track.volume", fx.shell->state().trackScope(t));
}
} // namespace

TEST_CASE("snapshot.mixer: the touch fader covers the whole 0-127 volume range", "[snapshot]")
{
    snapshot::ShellFixture fx;
    for (const char* screen : {"mixer", "mixer.output"})
    {
        INFO(screen);
        REQUIRE(fx.shell->open(screen));
        fx.settle();
        const auto r = gui::ChannelStrip::meterRect(3);
        const float cx = r.x + r.w / 2;
        const float mid = r.y + r.h / 2;
        CHECK(dragVolume(fx, 3, cx, mid, r.y - 20) == 127); // the top was stuck at 113 (+3 dB, the bus meters' top)
        CHECK(dragVolume(fx, 3, cx, mid, r.y + r.h + 20) == 0);
    }
    // Every step from 10 up has its own place on the strip: its marker's y reads back as itself.
    for (int i = 10; i <= 127; ++i)
    {
        INFO(i);
        const float y = gui::meterY(gui::screens::volumeDb(static_cast<float>(i)), gui::ChannelStrip::kMeterTop,
                                    gui::ChannelStrip::kMeterBottom, gui::ChannelStrip::kMeterTopDb);
        CHECK(gui::screens::volumeIndexAtY(y) == i);
    }
}

TEST_CASE("snapshot.mixer: a tap on FX SETTING › TYPE opens the MASTER/SEND FX page", "[snapshot]")
{
    for (const float y : {400.0f, 450.0f}) // the SEND row, the MASTER row (FX MODE BOTH)
    {
        INFO(y);
        snapshot::ShellFixture fx;
        REQUIRE(fx.shell->open("mixer"));
        fx.settle();
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(80 / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        fx.shell->dispatch(e, fx.now);
        e.value = gui::touch::kUp;
        fx.shell->dispatch(e, fx.now);
        fx.settle();
        CHECK(fx.shell->current().id == "mixer.busFx"); // it was never registered: the tap did nothing
    }
}

TEST_CASE("snapshot.mixer.busFx: the MASTER/SEND FX page", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("mixer"));
    REQUIRE(fx.shell->open("mixer.busFx"));
    const auto d = fx.against("mixer_busFx");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
}
