// MIXER v2 (Two-Layer Layer 1 Racks <-> Layer 2 Tracks, compact 5-item rail, GR bar) and mixer.busFx.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/mixer/GainDb.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/Meter.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

TEST_CASE("snapshot.mixer: MIXER v2 renders Layer 1 (Racks + GR) and Layer 2 (Tracks) deterministically", "[snapshot]")
{
    snapshot::ShellFixture fx;
    fx.shell->state().racks[0].name.set("DRUMS");
    fx.shell->state().racks[0].hasContent = true;
    fx.shell->state().racks[0].grDb = -6.0f;
    REQUIRE(fx.shell->open("mixer"));
    const auto& dlL1 = fx.settle();
    std::vector<std::string> textsL1;
    for (const auto& c : dlL1.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            textsL1.emplace_back(dlL1.textOf(c));
    const auto has1 = [&](std::string_view t) { return std::find(textsL1.begin(), textsL1.end(), t) != textsL1.end(); };
    CHECK(has1("RACKS"));
    CHECK(has1("R01"));
    CHECK(has1("SEND"));
    CHECK(has1("MASTER"));
    CHECK(has1("DEVICES (0)"));

    const auto imgL1_1280 = snapshot::render(dlL1, 1280, 768);
    const auto imgL1_800 = snapshot::render(dlL1, 800, 480);
    REQUIRE(imgL1_1280.px.size() == 1280u * 768u);
    REQUIRE(imgL1_800.px.size() == 800u * 480u);
    CHECK(snapshot::compare(imgL1_800, snapshot::render(dlL1, 800, 480), "mixer-l1-800").same());

    // Toggle to Layer 2 (Tracks).
    fx.shell->state().mixerLayer = 1;
    const auto& dlL2 = fx.settle();
    std::vector<std::string> textsL2;
    for (const auto& c : dlL2.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            textsL2.emplace_back(dlL2.textOf(c));
    const auto has2 = [&](std::string_view t) { return std::find(textsL2.begin(), textsL2.end(), t) != textsL2.end(); };
    CHECK(has2("TRACKS"));
    const auto imgL2_1280 = snapshot::render(dlL2, 1280, 768);
    const auto diff = snapshot::compare(imgL1_1280, imgL2_1280, "mixer-l1-l2");
    CHECK(diff.differing > 0);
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
    // Layer 1 (Racks): dragging fader 3 updates rack[2].volume to 127 and 0.
    REQUIRE(fx.shell->open("mixer"));
    fx.settle();
    REQUIRE(fx.shell->state().mixerLayer == 0);
    {
        const auto r = gui::ChannelStrip::meterRect(3);
        const float cx = r.x + r.w / 2;
        const float mid = r.y + r.h / 2;
        dragVolume(fx, 3, cx, mid, r.y - 20);
        CHECK(fx.shell->state().racks[2].volume == 127);
        dragVolume(fx, 3, cx, mid, r.y + r.h + 20);
        CHECK(fx.shell->state().racks[2].volume == 0);
    }
    // Layer 2 (Tracks) and mixer.output: dragging fader 3 updates track.volume to 127 and 0.
    fx.shell->state().mixerLayer = 1;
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
    const auto fxTypeRect = gui::layout::railItemOf(2, gui::layout::railCompactMax, gui::layout::railNarrowW);
    for (const float y : {fxTypeRect.y + 38.0f, fxTypeRect.y + 64.0f}) // the SEND row, the MASTER row (FX MODE BOTH)
    {
        INFO(y);
        snapshot::ShellFixture fx;
        REQUIRE(fx.shell->open("mixer"));
        fx.settle();
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround((fxTypeRect.x + fxTypeRect.w / 2) / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        fx.shell->dispatch(e, fx.now);
        e.value = gui::touch::kUp;
        fx.shell->dispatch(e, fx.now);
        fx.settle();
        CHECK(fx.shell->current().id == "mixer.busFx");
    }
}

TEST_CASE("snapshot.mixer.busFx: the MASTER/SEND FX page", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("mixer"));
    REQUIRE(fx.shell->open("mixer.busFx"));
    const auto d = fx.against("mixer_busFx");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.sameBelowContextBar());
}

TEST_CASE("snapshot.mixer: Send B chips, SND B strip, SNB row & EffectScreens SEND B FX render deterministically",
          "[snapshot][sendb]")
{
    snapshot::ShellFixture fx;
    gui::screens::MixerView mv;
    mv.sendFx = "DELAY";
    mv.sendBFx = "CHORUS";
    mv.masterFx = "DIST";
    mv.sendADevices = 1;
    mv.sendBDevices = 1;
    mv.masterDevices = 1;
    mv.busPage = 2;
    fx.views["mixer"] = &mv;

    gui::screens::FxSlotsView fv;
    fv.busPage = 2;
    fv.slots[2].effect = "delay";
    fv.slots[2].name = "DELAY";
    fv.slots[3].effect = "dist";
    fv.slots[3].name = "DIST";
    fv.sendB.effect = "chorus";
    fv.sendB.name = "CHORUS";
    fv.sendB.visual = "lfoCurve";
    fv.sendB.columns = {"fx.chorus.rate", "fx.chorus.depth", "", "", "", "fx.chorus.mix"};
    fx.views["fx.slots"] = &fv;

    fx.shell->state().racks[0].name.set("DRUMS");
    fx.shell->state().racks[0].hasContent = true;
    fx.shell->state().racks[0].sendB = 96;
    fx.values.set("project.sendBVolume", 0, 84.0f);

    const auto collectTexts = [](const gui::DrawList& dl) {
        std::vector<std::string> out;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text)
                out.emplace_back(dl.textOf(c));
        return out;
    };
    const auto has = [](const std::vector<std::string>& v, std::string_view t) {
        return std::find(v.begin(), v.end(), t) != v.end();
    };

    REQUIRE(fx.shell->open("mixer"));
    const auto& dlMixer = fx.settle();
    const auto mixerTexts = collectTexts(dlMixer);
    CHECK(has(mixerTexts, "FX B"));
    CHECK(has(mixerTexts, "SND B"));
    CHECK(has(mixerTexts, "SNB"));
    CHECK(has(mixerTexts, "CHORUS"));
    const auto imgMixer = snapshot::render(dlMixer, 1280, 768);
    CHECK(snapshot::compare(imgMixer, snapshot::render(dlMixer, 1280, 768), "mixer-sendb-l1").same());

    // Tap kSendBChip (center 1242, 566) -> opens mixer.busFx with EffectScreens::busSendB() active.
    hal::ControlEvent tap {};
    tap.kind = hal::ControlEvent::Kind::Touch;
    tap.control = hal::Control::Screen;
    tap.x = static_cast<std::int16_t>(std::lround(1242.0f / gui::touch::kToCanvas));
    tap.y = static_cast<std::int16_t>(std::lround(566.0f / gui::touch::kToCanvas));
    tap.value = gui::touch::kDown;
    fx.shell->dispatch(tap, fx.now);
    tap.value = gui::touch::kUp;
    fx.shell->dispatch(tap, fx.now);
    REQUIRE(fx.shell->current().id == "mixer.busFx");

    const auto& dlSendBFx = fx.settle();
    const auto busTexts = collectTexts(dlSendBFx);
    CHECK(has(busTexts, "SEND B FX"));
    CHECK(has(busTexts, "SEND B"));
    CHECK(has(busTexts, "MASTER"));
    CHECK(has(busTexts, "CHORUS"));
    const auto imgSendBFx = snapshot::render(dlSendBFx, 1280, 768);
    CHECK(snapshot::compare(imgSendBFx, snapshot::render(dlSendBFx, 1280, 768), "mixer-sendb-fx").same());
    CHECK(snapshot::compare(imgMixer, imgSendBFx, "mixer-vs-sendb-fx").differing > 0);
}
