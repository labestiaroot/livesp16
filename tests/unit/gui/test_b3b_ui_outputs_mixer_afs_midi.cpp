// PR-B3B Pass 2 QA: Executable GUI behavioral tests for MixerScreen Sends Pre/Post, AfsProcessorScreen Two-Layer
// direct selector, DeviceMatrixOutputs (analog-only vs USB, RACKS/TRACKS/BUSES sub-tabs, live meters, click-to-assign),
// and SettingsListRows / SettingsBody Two-Layer MIDI Channel Mapping UI.
#include "gui/core/Columns.h"
#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/mixer/Afs.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/screens/utility/SettingsBody.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/screens/utility/SettingsList.h"
#include "gui/screens/utility/UtilityView.h"
#include "hal/Controls.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace
{
using Kind = hal::ControlEvent::Kind;

class B3bParamSource final : public gui::ParamSource
{
public:
    bool exposeSendOutputSpecs = true;
    bool exposeRackPreSpecs = true;

    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (! exposeSendOutputSpecs && (key == "project.sendAOutput" || key == "project.sendBOutput"))
            return nullptr;
        if (! exposeRackPreSpecs && (key == "rack.sendAPreFader" || key == "rack.sendBPreFader"))
            return nullptr;
        if (const auto* c = gui::columns::find(key))
            return c;
        if (const auto* s = gui::screens::utility::findSetting(key))
            return &s->column;
        if (const auto* a = gui::screens::afsColumn(key))
            return a;
        return nullptr;
    }

    static std::uint16_t normalizeScope(std::string_view key, std::uint16_t scope) noexcept
    {
        if (key.starts_with("afs."))
            return 0;
        if (const auto* p = params::find(key))
            if (p->scope == params::ParamScope::Project)
                return 0;
        return scope;
    }

    float get(std::string_view key, std::uint16_t scope) const override
    {
        const auto sc = normalizeScope(key, scope);
        if (const auto it = vals_.find({std::string(key), sc}); it != vals_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        if (const auto* s = gui::screens::utility::findSetting(key))
            return s->defaultAt(sc);
        if (const auto* a = gui::screens::afsParam(key))
            return a->defaultValue;
        return 0.0f;
    }

    void set(std::string_view key, std::uint16_t scope, float v) override
    {
        const auto sc = normalizeScope(key, scope);
        if (const auto* p = params::find(key))
            vals_[{std::string(key), sc}] = static_cast<float>(p->clamp(static_cast<double>(v)));
        else if (const auto* sp = spec(key))
            vals_[{std::string(key), sc}] = sp->clamp(v);
        else
            vals_[{std::string(key), sc}] = v;
    }

private:
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
};

struct UiRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    B3bParamSource values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<gui::UiCommand> cmds;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 1000.0;

    UiRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.views = [this](std::string_view n) -> const void*
        {
            const auto it = views.find(n);
            return it != views.end() ? it->second : nullptr;
        };
        cfg.commands = [this](const gui::UiCommand& c)
        {
            cmds.push_back(c);
            if (c.id == "scene.focus" && shell)
                shell->state().focusedScene = c.a;
            else if (c.id == "mixer.toggleLayer" && shell)
                shell->state().mixerLayer = (c.a != 0) ? 1 : 0;
            return true;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }

    void frame(int n = 1)
    {
        for (int i = 0; i < n; ++i)
        {
            now += 250.0;
            dl.clear();
            shell->frame(dl, now);
        }
    }

    void tap(float x, float y)
    {
        hal::ControlEvent e{};
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        shell->dispatch(e, now);
        e.value = gui::touch::kUp;
        shell->dispatch(e, now);
        frame();
    }

    void press(hal::Control c, std::int16_t val = 127)
    {
        hal::ControlEvent e{};
        e.kind = Kind::Press;
        e.control = c;
        e.value = val;
        shell->dispatch(e, now);
        frame();
    }

    void turn(hal::Control c, std::int16_t detents)
    {
        hal::ControlEvent e{};
        e.kind = Kind::Turn;
        e.control = c;
        e.value = detents;
        shell->dispatch(e, now);
        frame();
    }

    bool hasText(std::string_view needle) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == needle)
                return true;
        return false;
    }

    bool hasCmd(std::string_view id, int a, int b = 0, int cc = 0) const
    {
        return std::any_of(cmds.begin(), cmds.end(), [&](const gui::UiCommand& cmd)
                           { return cmd.id == id && cmd.a == a && cmd.b == b && cmd.c == cc; });
    }
};
} // namespace

TEST_CASE("b3b gui: MixerScreen renders and toggles SND A/B PRE/POST in Rack and Track layers", "[gui][mixer][b3b]")
{
    UiRig rig;
    gui::screens::MixerView mv{};
    rig.views["mixer"] = &mv;
    rig.values.exposeRackPreSpecs = false; // exercise MixerView + command toggle path on Rack layer too

    REQUIRE(rig.shell->open("mixer"));
    rig.shell->state().mixerLayer = 0; // RACKS
    rig.shell->state().focusedScene = 2;
    rig.frame(2);

    // Defaults are Post-Fader.
    CHECK(rig.hasText("R03 SND A: POST"));
    CHECK(rig.hasText("R03 SND B: POST"));

    // Tap SND A button (kSendAPreBtn {552, 128, 152, 40} center 628, 148) -> emits rack.toggleSendAPreFader for Rack 2.
    rig.cmds.clear();
    rig.tap(628.0f, 148.0f);
    CHECK(rig.hasCmd("rack.toggleSendAPreFader", 2, 0, 0));
    mv.rackSendAPre[2] = true;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    CHECK(rig.hasText("R03 SND A: PRE"));

    // Tap SND B button (kSendBPreBtn {712, 128, 152, 40} center 788, 148) -> emits rack.toggleSendBPreFader for Rack 2.
    rig.cmds.clear();
    rig.tap(788.0f, 148.0f);
    CHECK(rig.hasCmd("rack.toggleSendBPreFader", 2, 0, 0));
    mv.rackSendBPre[2] = true;
    rig.frame();
    CHECK(rig.hasText("R03 SND B: PRE"));

    // Switch to TRACKS layer (tab 1 center 260, 150).
    rig.tap(260.0f, 150.0f);
    rig.shell->state().selectedTrack = 4;
    rig.frame();
    CHECK(rig.hasText("T04 SND A: POST"));
    CHECK(rig.hasText("T04 SND B: POST"));

    const auto scopeT4 = rig.shell->state().trackScope(4);
    rig.tap(628.0f, 148.0f);
    CHECK(rig.values.get("send.preFader", scopeT4) == Catch::Approx(1.0f));
    CHECK(rig.hasText("T04 SND A: PRE"));

    rig.tap(788.0f, 148.0f);
    CHECK(rig.values.get("send.preFaderB", scopeT4) == Catch::Approx(1.0f));
    CHECK(rig.hasText("T04 SND B: PRE"));

    rig.tap(628.0f, 148.0f);
    CHECK(rig.values.get("send.preFader", scopeT4) == Catch::Approx(0.0f));
    CHECK(rig.hasText("T04 SND A: POST"));
}

TEST_CASE("b3b gui: AfsProcessorScreen direct MASTER/RACK/TRACK pills, bypass, PRE/POST FX, MOVE HERE & MEASURE",
          "[gui][afs][b3b]")
{
    UiRig rig;
    rig.values.set("afs.loop", 0, 1.0f);
    rig.values.set("afs.latency", 0, 36.0f);
    rig.shell->state().focusedScene = 3;  // R04
    rig.shell->state().selectedTrack = 7; // T07

    REQUIRE(rig.shell->open("mixer.afs"));
    rig.frame(2);
    CHECK(rig.hasText("BYPASSED"));
    CHECK(rig.hasText("CONNECTED"));
    CHECK(rig.hasText("MASTER"));

    // Toggle bypass (kBypassBtn center 1120, 220).
    rig.tap(1120.0f, 220.0f);
    CHECK(rig.values.get("afs.active", 0) == Catch::Approx(1.0f));
    CHECK(rig.hasText("ACTIVE"));

    // Select RACK layer (kLayerRack center 492, 300) -> focuses activeScene (R04).
    rig.tap(492.0f, 300.0f);
    CHECK(rig.values.get("afs.targetKind", 0) == Catch::Approx(1.0f));
    CHECK(rig.values.get("afs.targetRack", 0) == Catch::Approx(3.0f));
    CHECK(rig.hasText("R04"));

    // Direct Rack pill R08 (index 7: x = 240 + 60*7 + 28 = 688, y = 358).
    rig.tap(688.0f, 358.0f);
    CHECK(rig.values.get("afs.targetKind", 0) == Catch::Approx(1.0f));
    CHECK(rig.values.get("afs.targetRack", 0) == Catch::Approx(7.0f));
    CHECK(rig.hasText("R08"));

    // Toggle PRE/POST FX (kOrderBtn center 896, 300).
    rig.tap(896.0f, 300.0f);
    CHECK(rig.values.get("afs.insertOrder", 0) == Catch::Approx(1.0f));
    CHECK(rig.hasText("POST FX"));
    rig.tap(896.0f, 300.0f);
    CHECK(rig.values.get("afs.insertOrder", 0) == Catch::Approx(0.0f));
    CHECK(rig.hasText("PRE FX"));

    // Direct Track pill T12 (index 11: x = 240 + 60*11 + 28 = 928, y = 414) -> assigns R08>T12.
    rig.tap(928.0f, 414.0f);
    CHECK(rig.values.get("afs.targetKind", 0) == Catch::Approx(2.0f));
    CHECK(rig.values.get("afs.targetRack", 0) == Catch::Approx(7.0f));
    CHECK(rig.values.get("afs.insertTrack", 0) == Catch::Approx(12.0f));
    CHECK(rig.hasText("R08>T12"));

    // Switch to R03 while in Track mode (index 2: x = 240 + 60*2 + 28 = 388, y = 358) -> preserves T12.
    rig.tap(388.0f, 358.0f);
    CHECK(rig.values.get("afs.targetKind", 0) == Catch::Approx(2.0f));
    CHECK(rig.values.get("afs.targetRack", 0) == Catch::Approx(2.0f));
    CHECK(rig.values.get("afs.insertTrack", 0) == Catch::Approx(12.0f));

    // MEASURE button increments afs.ping when loop is connected (kMeasure center 872, 488).
    rig.tap(872.0f, 488.0f);
    CHECK(rig.values.get("afs.ping", 0) == Catch::Approx(1.0f));

    // MASTER button resets owner to Master (kLayerMaster center 320, 300).
    rig.tap(320.0f, 300.0f);
    CHECK(rig.values.get("afs.targetKind", 0) == Catch::Approx(0.0f));
    CHECK(rig.values.get("afs.insertTrack", 0) == Catch::Approx(0.0f));
}

TEST_CASE("b3b gui: DeviceMatrixOutputs analog-only vs USB, RACKS/TRACKS/BUSES sub-tabs & click-to-assign",
          "[gui][device-matrix][b3b]")
{
    UiRig rig;
    gui::screens::DeviceMatrixView mv{};
    mv.hasUsbOutputs = false;
    mv.rackOutputs[0].output = 1; // Out12 folds into MST col 0
    mv.rackOutputs[0].name.set("DRUMS");
    mv.trackOutputs[0].output = 2; // Out34
    mv.trackOutputs[0].name.set("KICK");
    mv.afs.active = true;
    mv.afs.targetKind = 1;
    mv.afs.rack = 4; // R05
    mv.changes = 1;
    rig.views["device.matrix"] = &mv;

    REQUIRE(rig.shell->open("device.matrix"));
    rig.shell->state().deviceMatrixTab = 3; // OUTPUTS
    rig.frame(2);

    // Analog-only mode hides USB columns and shows 4 analog columns.
    CHECK(rig.hasText("MST"));
    CHECK(rig.hasText("3-4"));
    CHECK(rig.hasText("5-6"));
    CHECK(rig.hasText("7-8"));
    CHECK_FALSE(rig.hasText("U1-2"));
    CHECK_FALSE(rig.hasText("U15-16"));

    // Live rack meters report dirty().
    gui::MeterSnapshot snap{};
    snap.rackPeak[0] = {0.5f, 0.4f};
    snap.sendPeak = {0.3f, 0.3f};
    snap.sendBPeak = {0.2f, 0.2f};
    snap.masterPeak = {0.6f, 0.6f};
    rig.shell->feeds().supply(snap, {});
    rig.shell->feeds().poll(rig.now + 20.0, &rig.shell->state());
    CHECK(rig.shell->body()->dirty(rig.now + 20.0));

    // USB outputs enabled reveals USB columns and allows assigning U1-2 (col 4 = value 5).
    mv.hasUsbOutputs = true;
    ++mv.changes;
    rig.frame();
    CHECK(rig.hasText("U1-2"));
    CHECK(rig.hasText("U15-16"));
    rig.cmds.clear();
    rig.tap(596.0f, 272.0f); // col 4 center: 256 + 76*4 + 36 = 596
    CHECK(rig.hasCmd("device.matrix.setOutput", 0, 0, 5));

    // Switch back to analog-only, TRACKS sub-tab (center 650, 202), verify rack selector & click col 2 (5-6 -> 3).
    mv.hasUsbOutputs = false;
    ++mv.changes;
    rig.tap(650.0f, 202.0f);
    CHECK(rig.hasText("RACK"));
    rig.cmds.clear();
    rig.tap(424.0f + 188.0f * 2.0f + 90.0f, 272.0f);
    CHECK(rig.hasCmd("device.matrix.setOutput", 1, 0, 3));

    // BUSES sub-tab (center 770, 202): SEND A, SEND B, MASTER fixed OUT 1-2, PROPHET-6 AFS owner readout.
    rig.tap(770.0f, 202.0f);
    CHECK(rig.hasText("SEND A"));
    CHECK(rig.hasText("SEND B"));
    CHECK(rig.hasText("MASTER"));
    CHECK(rig.hasText("OUT 1-2"));
    CHECK(rig.hasText("PROPHET-6 AFS"));
    CHECK(rig.hasText("OWNER: R05"));

    // Click SEND A col 1 (3-4 -> value 2) via ParamSource spec path.
    rig.tap(424.0f + 208.0f * 1.0f + 100.0f, 280.0f);
    CHECK(rig.values.get("project.sendAOutput", 0) == Catch::Approx(2.0f));

    // Click SEND B col 3 (7-8 -> value 4) via command fallback when specs are absent.
    rig.values.exposeSendOutputSpecs = false;
    rig.cmds.clear();
    rig.tap(424.0f + 208.0f * 3.0f + 100.0f, 376.0f);
    CHECK(rig.hasCmd("device.matrix.setOutput", 2, 1, 4));
    rig.values.exposeSendOutputSpecs = true;

    // Click PROPHET-6 AFS card (row 3 center y 568) opens mixer.afs.
    rig.tap(600.0f, 568.0f);
    CHECK(rig.shell->current().id == "mixer.afs");
}

TEST_CASE(
    "b3b gui: SettingsListRows & SettingsBody Two-Layer MIDI Channel Map (BY RACK/BY TRACK, RACK SELECTOR, RESET)",
    "[gui][utility][midi][b3b]")
{
    UiRig rig;
    gui::screens::utility::forgetUtilityFocus();
    gui::screens::utility::UtilityView uv{};
    rig.views[std::string(gui::screens::utility::kUtilityView)] = &uv;

    // Verify buildRows() directly in both BY TRACK and BY RACK modes.
    auto rowsByTrack = gui::screens::utility::buildRows("utility.channelMapIn", rig.values, &uv, false, 3);
    REQUIRE(rowsByTrack.size() == 19); // MAPPING MODE + RACK SELECTOR + R04 T01..T16 + RESET
    CHECK(rowsByTrack[0].label == "MAPPING MODE");
    CHECK(rowsByTrack[1].label == "RACK SELECTOR");
    CHECK(rowsByTrack[1].bind.store == gui::screens::utility::Binding::Store::MidiRack);
    CHECK(rowsByTrack[2].label == "R04 T01");
    CHECK(rowsByTrack[2].bind.scope == 3 * base::kTracks);
    CHECK(rowsByTrack[17].label == "R04 T16");
    CHECK(rowsByTrack[18].label == "RESET");
    CHECK(rowsByTrack[18].info == "=R04");

    rig.values.set("midi.in.mapMode", 0, 1.0f);
    auto rowsByRack = gui::screens::utility::buildRows("utility.channelMapIn", rig.values, &uv, false, 3);
    REQUIRE(rowsByRack.size() == 18); // MAPPING MODE + RACK 01..16 + RESET
    CHECK(rowsByRack[1].label == "RACK 01");
    CHECK(rowsByRack[16].label == "RACK 16");
    CHECK(rowsByRack[17].label == "RESET");
    CHECK(rowsByRack[17].info == "=RACKS");

    // Interactive SettingsBody: start in BY TRACK on Rack 0, switch RACK SELECTOR to R03, hit pane header RESET.
    rig.values.set("midi.in.mapMode", 0, 0.0f);
    rig.shell->state().focusedScene = 0;
    REQUIRE(rig.shell->open("utility.channelMapIn"));
    rig.frame(2);
    CHECK(rig.hasText("MAPPING MODE"));
    CHECK(rig.hasText("RACK SELECTOR"));

    // Move focus to RACK SELECTOR (row 1), enter edit, +2 detents -> R03 (rack 2), commit.
    rig.turn(hal::Control::Selector, 1);
    rig.press(hal::Control::SelectorPush);
    rig.turn(hal::Control::Selector, 2);
    rig.press(hal::Control::SelectorPush);
    CHECK(rig.hasText("R03"));

    // Tap pane header RESET button (kPaneResetBtn center 1116, 158) -> scoped reset rackArg = 2.
    rig.cmds.clear();
    rig.tap(1116.0f, 158.0f);
    CHECK(rig.hasCmd("midi.resetChannels", 0, 1, 2));
    CHECK(rig.hasText("MIDI IN R03 TRACKS RESET"));

    // Switch MAPPING MODE (row 0) to BY RACK (value 1) and commit -> rows rebuild to RACK 01..16; RESET sends -1.
    rig.turn(hal::Control::Selector, -1);
    rig.press(hal::Control::SelectorPush);
    rig.turn(hal::Control::Selector, 1);
    rig.press(hal::Control::SelectorPush);
    CHECK(rig.values.get("midi.in.mapMode", 0) == Catch::Approx(1.0f));
    CHECK(rig.hasText("RACK 01"));

    rig.cmds.clear();
    rig.tap(1116.0f, 158.0f);
    CHECK(rig.hasCmd("midi.resetChannels", 0, 1, -1));
}
