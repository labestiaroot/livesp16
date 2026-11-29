// THRU SOURCE (gui/popups/SourcePopup.cpp, "track.source"): the GUI's copy of the input code space matches the
// model's; the popup lists INTERNAL's LINE IN and the chosen USB interface by name with its channels, the rotary walks
// devices and channels, a push chooses; TRACK MENU's SOURCE names the side, the device and the channel; the sampling
// screens' SOURCE chip opens the same popup for sampling.source (code 3 = RESAMPLE, MASTER OUT).
#include "snapshot/Fixture.h"

#include "gui/popups/InputSourcesView.h"
#include "gui/screens/utility/SettingsList.h"
#include "gui/screens/sampling/SamplingView.h"
#include "model/InputCodes.h"

#include "gui/core/Layout.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
using hal::Control;
using Kind = hal::ControlEvent::Kind;
namespace pp = gui::popups;
constexpr int kThruTrack = 11; // homeTracks' THRU

struct SourceFixture : snapshot::ShellFixture
{
    pp::InputSourcesView inputs;

    SourceFixture()
    {
        views[std::string(pp::kInputSourcesView)] = &inputs;
        shell->state().selectedTrack = kThruTrack;
        values.set("track.type", shell->state().trackScope(kThruTrack), 1); // THRU
        settle();
    }
    int source() { return static_cast<int>(std::lround(values.get("track.input", shell->state().trackScope()))); }
    void setSource(int code) { values.set("track.input", shell->state().trackScope(), static_cast<float>(code)); }
    void send(hal::ControlEvent e)
    {
        now += 1;
        shell->dispatch(e, now);
        settle();
    }
    void turn(int detents) { send({Kind::Turn, Control::Selector, static_cast<std::int16_t>(detents)}); }
    void push() { send({Kind::Press, Control::SelectorPush, 100}); }
    void back() { send({Kind::Press, Control::Back, 100}); }
    void shiftTurn(int detents)
    {
        shell->state().shift = true;
        turn(detents);
        shell->state().shift = false;
    }
    bool drewText(std::string_view t)
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return true;
        return false;
    }
};
} // namespace

TEST_CASE("source popup: the GUI's input codes are the model's", "[gui][popup][source]")
{
    for (int code = 0; code <= model::input::kCodeMax; ++code)
    {
        const auto m = model::input::decode(code);
        const auto g = pp::decodeSource(code);
        INFO("code " << code);
        CHECK(g.usb == m.usb);
        CHECK(g.mono == m.mono);
        CHECK(g.usbFirst == m.usbFirst);
        CHECK(g.usbLast == m.usbLast);
    }
    CHECK(pp::kSourceCodeMax == model::input::kCodeMax);
    for (int ch = 1; ch <= model::input::kMaxUsbInputs; ++ch)
    {
        CHECK(model::input::decode(pp::usbMonoCode(ch)).usbFirst == ch);
        CHECK(model::input::decode(pp::usbMonoCode(ch)).mono);
    }
}

TEST_CASE("source popup: the texts name the side, the channel and STEREO / MONO", "[gui][popup][source]")
{
    char b[32];
    CHECK(pp::sourceChannel(0, b, sizeof b) == "L/R STEREO");
    CHECK(pp::sourceChannel(3, b, sizeof b) == "L+R MONO");
    CHECK(pp::sourceChannel(pp::usbPairCode(3), b, sizeof b) == "IN 3/4 STEREO");
    CHECK(pp::sourceChannel(pp::usbMonoCode(6), b, sizeof b) == "IN 6 MONO");
    pp::sourceShort(2, b, sizeof b);
    CHECK(std::string(b) == "LINE IN R");
    pp::sourceShort(pp::usbPairCode(1), b, sizeof b);
    CHECK(std::string(b) == "USB 1/2");

    pp::InputSourcesView v;
    v.lineInputs = 1;
    CHECK(pp::sourcePresent(&v, 1));
    CHECK_FALSE(pp::sourcePresent(&v, 0));
    CHECK_FALSE(pp::sourcePresent(&v, pp::usbMonoCode(1)));
    v.state = pp::InputSourcesView::State::Running;
    v.usbInputs = 4;
    CHECK(pp::sourcePresent(&v, pp::usbPairCode(3)));
    CHECK_FALSE(pp::sourcePresent(&v, pp::usbMonoCode(5)));
    CHECK(pp::sourcePresent(nullptr, pp::usbMonoCode(32))); // unknown: nothing is marked
}

TEST_CASE("source popup: walk to the USB interface's pair and choose it", "[gui][popup][source]")
{
    SourceFixture fx;
    fx.inputs.interfaceName = "Scarlett 8i6 USB";
    fx.inputs.state = pp::InputSourcesView::State::Running;
    fx.inputs.usbInputs = 6;
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    CHECK(fx.drewText("SOURCE"));
    CHECK(fx.drewText("INT"));
    CHECK(fx.drewText("LINE IN"));
    CHECK(fx.drewText("L/R STEREO"));

    REQUIRE(fx.shell->open(pp::kSourcePopup));
    fx.settle();
    REQUIRE(fx.shell->popupDepth() == 1);
    CHECK(fx.drewText("THRU SOURCE \xC2\xB7 TRACK 11"));
    CHECK(fx.drewText("Scarlett 8i6 USB"));
    CHECK(fx.drewText("CONNECTED \xC2\xB7 6 INPUTS"));
    CHECK(fx.drewText("LINE IN L+R (SUMMED)"));

    fx.shiftTurn(1); // EXTERNAL: its channels on the right
    CHECK(fx.drewText("STEREO PAIRS"));
    CHECK(fx.drewText("IN 5/6"));
    CHECK_FALSE(fx.drewText("IN 7/8")); // the interface has 6 inputs
    fx.push();                          // into the channels: IN 1/2
    fx.turn(1);                         // IN 3/4
    fx.push();
    CHECK(fx.shell->popupDepth() == 0);
    CHECK(fx.source() == pp::usbPairCode(3));
    CHECK(fx.drewText("USB"));
    CHECK(fx.drewText("Scarlett 8i6 USB"));
    CHECK(fx.drewText("IN 3/4 STEREO"));
    char b[32];
    CHECK(fx.values.label("track.input", fx.shell->state().trackScope(), b, sizeof b) == "USB 3/4");
}

TEST_CASE("source popup: the rotary walks INTERNAL's channels, BACK changes nothing", "[gui][popup][source]")
{
    SourceFixture fx;
    REQUIRE(fx.shell->open(pp::kSourcePopup));
    fx.settle();
    fx.turn(2); // LINE IN L/R → L → R
    fx.back();
    CHECK(fx.shell->popupDepth() == 0);
    CHECK(fx.source() == 0);
    REQUIRE(fx.shell->open(pp::kSourcePopup));
    fx.settle();
    fx.turn(3); // … L+R
    fx.push();
    CHECK(fx.source() == 3);
}

TEST_CASE("source popup: an unplugged interface keeps its channels and marks the source", "[gui][popup][source]")
{
    SourceFixture fx;
    fx.inputs.interfaceName = "Scarlett 8i6 USB";
    fx.inputs.state = pp::InputSourcesView::State::NotConnected;
    fx.setSource(pp::usbMonoCode(10));
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    CHECK(fx.drewText("IN 10 MONO"));
    REQUIRE(fx.shell->open(pp::kSourcePopup));
    fx.settle();
    CHECK(fx.drewText("NOT CONNECTED"));
    CHECK(fx.drewText("IN 10")); // opened on the current channel, beyond the 8 offered offline
    fx.turn(-1);                 // IN 9
    fx.push();
    CHECK(fx.source() == pp::usbMonoCode(9));
}

TEST_CASE("source popup: no interface chosen says where to choose one", "[gui][popup][source]")
{
    SourceFixture fx;
    fx.inputs.lineInputs = 0;
    REQUIRE(fx.shell->open(pp::kSourcePopup));
    fx.settle();
    CHECK(fx.drewText("NO INPUT ON THIS DEVICE"));
    CHECK(fx.drewText("NOT AVAILABLE"));
    fx.shiftTurn(1);
    CHECK(fx.drewText("NO INTERFACE"));
    CHECK(fx.drewText("NO USB AUDIO INTERFACE CHOSEN"));
    fx.push(); // nothing to enter
    fx.push();
    CHECK(fx.shell->popupDepth() == 1);
    CHECK(fx.source() == 0);
}

namespace
{
// SAMPLING/EDIT and LIVE SAMPLING with a "sampling" view (the session's SOURCE) and the commands they send.
struct SamplingFixture
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    gui::screens::SamplingView sampling;
    pp::InputSourcesView inputs;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<std::string> sent; // "id a b c"
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;

    SamplingFixture()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        views["sampling"] = &sampling;
        views[std::string(pp::kInputSourcesView)] = &inputs;
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.commands = [this](const gui::UiCommand& c)
        {
            sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " +
                           std::to_string(c.c));
            return true;
        };
        cfg.views = [this](std::string_view n) -> const void*
        {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        snapshot::homeTracks(shell->state());
        settle();
    }
    ~SamplingFixture() { shell.reset(); }
    SamplingFixture(const SamplingFixture&) = delete;
    SamplingFixture& operator= (const SamplingFixture&) = delete;

    void settle()
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now);
        }
    }
    void send(hal::ControlEvent e)
    {
        now += 1;
        shell->dispatch(e, now);
        settle();
    }
    void turn(int detents) { send({Kind::Turn, Control::Selector, static_cast<std::int16_t>(detents)}); }
    void push() { send({Kind::Press, Control::SelectorPush, 100}); }
    void tap(float x, float y)
    {
        const auto lx = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        const auto ly = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        send({Kind::Touch, Control::Screen, gui::touch::kDown, 0, 0, lx, ly});
        send({Kind::Touch, Control::Screen, gui::touch::kUp, 0, 0, lx, ly});
    }
    bool drewText(std::string_view t) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return true;
        return false;
    }
    bool sentCommand(std::string_view s) const { return std::find(sent.begin(), sent.end(), s) != sent.end(); }
};
} // namespace

TEST_CASE("source popup: SAMPLING/EDIT's SOURCE chip opens SAMPLING SOURCE, RESAMPLE is MASTER OUT",
          "[gui][popup][source]")
{
    SamplingFixture fx;
    fx.inputs.interfaceName = "Scarlett 8i6 USB";
    fx.inputs.state = pp::InputSourcesView::State::Running;
    fx.inputs.usbInputs = 6;
    REQUIRE(fx.shell->open("sampling.edit"));
    fx.settle();
    CHECK(fx.drewText("LINE IN \xC2\xB7 L/R STEREO"));
    CHECK(fx.drewText("INTERNAL")); // the strip's SOURCE: its device under the value
    fx.tap(1120, 184);              // the chip (right-aligned at the editor's top right)
    REQUIRE(fx.shell->popupDepth() == 1);
    CHECK(fx.drewText("SAMPLING SOURCE"));
    CHECK(fx.drewText("MASTER OUT"));
    CHECK_FALSE(fx.drewText("LINE IN L+R (SUMMED)"));
    fx.turn(3); // LINE IN L/R → L → R → MASTER OUT
    fx.push();
    CHECK(fx.shell->popupDepth() == 0);
    CHECK(fx.sentCommand("sampling.set 0 3 0"));

    fx.sampling.settings[gui::screens::kSmpSource] = static_cast<float>(pp::usbPairCode(5));
    fx.settle();
    CHECK(fx.drewText("Scarlett 8i6 USB \xC2\xB7 IN 5/6 STEREO"));
    CHECK(fx.drewText("Scarlett 8i6 USB"));
}

TEST_CASE("source popup: LIVE SAMPLING's SOURCE rail button marks an unplugged interface's source and opens the "
          "picker", "[gui][popup][source]")
{
    SamplingFixture fx;
    fx.inputs.interfaceName = "Scarlett 8i6 USB";
    fx.inputs.state = pp::InputSourcesView::State::NotConnected;
    fx.sampling.settings[gui::screens::kSmpSource] = static_cast<float>(pp::usbMonoCode(3));
    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();
    CHECK(fx.drewText("SOURCE")); // the rail button: its caption and the short source
    CHECK(fx.drewText("USB 3"));
    CHECK(fx.drewText("/!\\ USB 3")); // the TRACK column's SOURCE sub-readout
    const auto r = gui::layout::railItem(1, true);
    fx.tap(r.x + r.w / 2, r.y + r.h / 2);
    REQUIRE(fx.shell->popupDepth() == 1);
    CHECK(fx.drewText("LIVE SAMPLING SOURCE"));
    CHECK(fx.drewText("NOT CONNECTED"));
    fx.turn(-1); // IN 3 → IN 2
    fx.push();
    CHECK(fx.sentCommand("sampling.set 0 " + std::to_string(pp::usbMonoCode(2)) + " 0"));
}

TEST_CASE("source popup: UTILITY › SYNC › AUDIO IN SOURCE picks the input tap's input, inputs only",
          "[gui][popup][source]")
{
    // AUDIO INPUT BPM and the AUDIO IN sync hear one input, set here; BPM/QUANTIZE no longer has a SOURCE button and
    // the sampler's SOURCE plays no part.
    gui::screens::utility::forgetUtilityFocus();
    SourceFixture fx;
    fx.inputs.interfaceName = "Scarlett 8i6 USB";
    fx.inputs.state = pp::InputSourcesView::State::Running;
    fx.inputs.usbInputs = 6;
    fx.values.set("sync.audioSource", 0, static_cast<float>(pp::usbPairCode(3)));
    REQUIRE(fx.shell->open("bpmQuantize"));
    fx.settle();
    CHECK_FALSE(fx.drewText("USB 3/4"));
    fx.back();
    REQUIRE(fx.shell->open("utility.sync"));
    fx.settle();
    CHECK(fx.drewText("USB 3/4 \xC2\xB7 Scarlett 8i6 USB"));
    fx.turn(1); // SYNC SOURCE SELECT → AUDIO IN SOURCE
    fx.push();
    REQUIRE(fx.shell->popupDepth() == 1);
    CHECK(fx.drewText("AUDIO IN SOURCE"));
    CHECK_FALSE(fx.drewText("L+R MONO")); // an input tap hears the inputs only
    fx.turn(1); // IN 3/4 → IN 5/6
    fx.push();
    CHECK(fx.shell->popupDepth() == 0);
    CHECK(fx.values.get("sync.audioSource", 0) == static_cast<float>(pp::usbPairCode(5)));
    CHECK(fx.drewText("USB 5/6 \xC2\xB7 Scarlett 8i6 USB"));
    fx.inputs.usbInputs = 4; // 5/6 gone
    fx.settle();
    CHECK(fx.drewText("USB 5/6 \xC2\xB7 Scarlett 8i6 USB (NOT CONNECTED)"));
}
