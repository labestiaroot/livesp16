// The encoders and the body screen of a PLUGIN track (plan §10.2): remote-controls pages (slots 1–6 on the
// encoders, 7–8 with SHIFT), the host's fallback pages of six, edit gestures that end after a pause, page changes
// and suggest_page; org.sixteen.screen/2 rendering only on request, dirty rectangles, throttling and input.
#include "PluginTestUtil.h"
#include "plugin/clap/PluginScreen.h"
#include "plugin/clap/RemoteControls.h"

#include "SynthCore.h"

#include <clap/ext/remote-controls.h>

#include <catch_amalgamated.hpp>

using plugin::clap::PluginScreen;
using plugin::clap::RemoteControls;
using plugintest::Hosted;

namespace
{
constexpr const char* kSynth = "org.freesp16.example-synth";
}

TEST_CASE("remote controls: the plug-in's page on the encoders, SHIFT for slots 7 and 8", "[plugin][remote]")
{
    Hosted h(plugintest::exampleSynth(), kSynth);
    RemoteControls rc(*h.inst);
    REQUIRE(rc.usesPluginPages());
    REQUIRE(rc.pageCount() == 1);
    CHECK(rc.page()->name == "Main");
    CHECK(rc.page()->section == "Synth");
    CHECK(rc.page()->pageId == 1);
    CHECK(rc.paramFor(0, false)->id == sp16example::Wave);
    CHECK(rc.paramFor(5, false)->id == sp16example::Volume);
    CHECK(rc.paramFor(0, true)->id == sp16example::Width);
    CHECK(rc.paramFor(1, true)->id == sp16example::Octave);
    CHECK(rc.paramFor(2, true) == nullptr);
    CHECK(RemoteControls::slotFor(base::kKnobs, false) == -1);

    // Cutoff: 1/100 of 100..16000 Hz per detent; Wave (stepped) one step per detent, clamped.
    REQUIRE(rc.turn(1, false, 5, 1000));
    CHECK(h.inst->value(sp16example::Cutoff) == Catch::Approx(4000.0 + 5 * 159.0));
    REQUIRE(rc.turn(1, false, -1, 1010, true));
    CHECK(h.inst->value(sp16example::Cutoff) == Catch::Approx(4795.0 - 15.9));
    REQUIRE(rc.turn(0, false, 5, 1020));
    CHECK(h.inst->value(sp16example::Wave) == 2.0);
    CHECK_FALSE(rc.turn(3, true, 1, 1030)); // no slot
    h.block();
    rc.idle(1100);
    CHECK(h.inst->editsPending() == false);
    CHECK_FALSE(rc.stepPage(1)); // only one page
}

TEST_CASE("remote controls: the host's pages of six without the extension; gestures end after a pause",
          "[plugin][remote]")
{
    Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
    auto& fx = plugintest::introspect(*h.inst);
    fx.reset();
    RemoteControls rc(*h.inst);
    CHECK_FALSE(rc.usesPluginPages());
    REQUIRE(rc.pageCount() == 1);       // Gain is the one automatable, writable, visible parameter
    CHECK(rc.paramFor(0, false)->id == 1);
    CHECK(rc.paramFor(1, false) == nullptr);
    CHECK(rc.paramFor(0, true) == nullptr); // fallback pages have six slots

    REQUIRE(rc.turn(0, false, 10, 0));
    REQUIRE(rc.turn(0, false, 10, 100));
    h.block();
    CHECK(fx.gestures == 1); // begun, not ended
    CHECK(fx.paramValues == 2);
    rc.idle(100 + RemoteControls::kGestureEndMs - 1);
    h.block();
    CHECK(fx.gestures == 1);
    rc.idle(100 + RemoteControls::kGestureEndMs);
    h.block();
    CHECK(fx.gestures == 2); // ended
    CHECK(h.inst->value(1) == Catch::Approx(1.4)); // the default 1 + 20 detents of 2/100
}

TEST_CASE("remote controls: changed and suggest_page from the plug-in", "[plugin][remote]")
{
    Hosted h(plugintest::exampleSynth(), kSynth);
    RemoteControls rc(*h.inst);
    const auto* host = static_cast<const clap_host_remote_controls_t*>(
        h.inst->host()->get_extension(h.inst->host(), CLAP_EXT_REMOTE_CONTROLS));
    REQUIRE(host != nullptr);
    host->changed(h.inst->host());
    rc.idle(0);
    CHECK(rc.pageCount() == 1);
    host->suggest_page(h.inst->host(), 1);
    rc.idle(1);
    CHECK(rc.pageIndex() == 0);
    host->suggest_page(h.inst->host(), 99); // unknown: ignored
    rc.idle(2);
    CHECK(rc.pageIndex() == 0);
}

TEST_CASE("plugin screen: renders on request, reports dirty rectangles, throttles", "[plugin][screen]")
{
    Hosted h(plugintest::exampleSynth(), kSynth);
    PluginScreen screen(*h.inst);
    REQUIRE(screen.available());
    REQUIRE(screen.open());
    CHECK(screen.width() == SIXTEEN_SCREEN_DEFAULT_WIDTH);
    CHECK(screen.height() == SIXTEEN_SCREEN_DEFAULT_HEIGHT);

    auto d = screen.frame(0); // first frame: everything
    REQUIRE(d.size() == 1);
    CHECK(d[0].width == screen.width());
    CHECK(d[0].height == screen.height());
    CHECK(screen.pixels()[0] == 0xff101418u);
    CHECK(screen.frame(100).empty()); // nothing asked for
    CHECK(screen.renders() == 1);

    // An edit: the plug-in asks for a redraw from process(); one bar is repainted.
    REQUIRE(h.inst->setValue(sp16example::Cutoff, 16000.0));
    h.block();
    d = screen.frame(200);
    REQUIRE(d.size() == 1);
    CHECK(d[0].x > 0);
    CHECK(d[0].width < screen.width() / 4);
    const std::uint64_t serial = screen.serial();

    // Throttled: a request within kMinFrameMs waits for the next frame after it.
    REQUIRE(h.inst->setValue(sp16example::Volume, 1.0));
    h.block();
    CHECK(screen.frame(200 + PluginScreen::kMinFrameMs - 1).empty());
    CHECK(screen.frame(200 + PluginScreen::kMinFrameMs).size() == 1);
    CHECK(screen.serial() == serial + 1);

    // Under audio load the interval is longer.
    REQUIRE(h.inst->setValue(sp16example::Volume, 0.2));
    h.block();
    const std::uint32_t t = 200 + PluginScreen::kMinFrameMs;
    CHECK(screen.frame(t + PluginScreen::kMinFrameMs, true).empty());
    CHECK(screen.frame(t + PluginScreen::kLoadedFrameMs, true).size() == 1);

    // Input: the selector moves the highlight (two bars change), touch selects a bar.
    REQUIRE(screen.selectorTurn(1));
    d = screen.frame(1000);
    CHECK(d.size() == 2);
    REQUIRE(screen.touch(SIXTEEN_TOUCH_DOWN, screen.width() - 1, 10));
    d = screen.frame(2000);
    CHECK(d.size() == 2);
    CHECK_FALSE(screen.selectorPush()); // not consumed
    CHECK(screen.frame(3000).empty());

    screen.invalidate();
    d = screen.frame(4000);
    REQUIRE(d.size() == 1);
    CHECK(d[0].width == screen.width());
    screen.close();
    CHECK(screen.frame(5000).empty());
}

TEST_CASE("plugin screen: a plug-in without the extension", "[plugin][screen]")
{
    Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
    PluginScreen screen(*h.inst);
    CHECK_FALSE(screen.available());
    CHECK_FALSE(screen.open());
    CHECK(screen.frame(0).empty());
}

TEST_CASE("remote controls: null-page safety when plug-in exposes zero parameters", "[plugin][remote]")
{
    Hosted h(plugintest::fixture("clap_delay_fixture.clap"), "test.delay");
    RemoteControls rc(*h.inst);
    CHECK_FALSE(rc.usesPluginPages());
    CHECK_FALSE(rc.usesScreenBank());
    CHECK(rc.pageCount() == 0);
    CHECK(rc.page() == nullptr);
    CHECK(rc.paramFor(0, false) == nullptr);
    CHECK(rc.paramFor(0, true) == nullptr);
    CHECK_FALSE(rc.turn(0, false, 1, 100));
    CHECK_FALSE(rc.selectPage(0));
    CHECK_FALSE(rc.stepPage(1));

    // Refresh & idle with current page() == nullptr must not dereference null.
    rc.refresh();
    rc.idle(200);
    CHECK(rc.pageCount() == 0);
    CHECK(rc.page() == nullptr);
}
