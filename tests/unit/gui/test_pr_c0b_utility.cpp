// PR-C0b: UTILITY rearrangement (Pase 1, commit 1c4c3a6e) is visible and editable through the real SettingsList:
// AUDIO groups MASTER LIMITER / SOFT LIMITER / ANALOG INPUT LIMITER with musician names and promotes INPUT
// LATENCY out of Developer Mode; PLAYBACK gains NUDGE AMOUNT and loses MASTER LIMITER; SYNC gains ALLOW ALL
// PLAYERS; MIDI gains CC RESEND. The honestly disabled rows stay visible in the list but available()==false, so
// touch taps, rotary push and encoder turns never focus, edit or activate them (observed through value changes
// on the ParamSource and the drawn list, never through file text).
#include "gui/core/Columns.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/screens/utility/SettingsList.h"
#include "gui/screens/utility/UtilityView.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace
{
namespace u = gui::screens::utility;

// A ParamSource over the catalogue + the UTILITY settings table (the snapshot fixture's semantics): unset keys
// read their defaults, writes clamp through the compiled spec.
class TableSource final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto* found = gui::columns::find(key))
            return found;
        const auto* setting = u::findSetting(key);
        return setting != nullptr ? &setting->column : nullptr;
    }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        const auto* param = params::find(key);
        if (param == nullptr)
        {
            const auto* setting = u::findSetting(key);
            if (setting == nullptr)
                return 0.0f;
            if (const auto it = store_.find({std::string(key), scope}); it != store_.end())
                return it->second;
            return setting->defaultAt(scope);
        }
        if (const auto it = store_.find({std::string(key), scopeOf(*param, scope)}); it != store_.end())
            return it->second;
        return static_cast<float>(param->defaultValue);
    }
    void set(std::string_view key, std::uint16_t scope, float v) override
    {
        if (const auto* param = params::find(key))
            store_[{std::string(key), scopeOf(*param, scope)}] = static_cast<float>(param->clamp(static_cast<double>(v)));
        else if (const auto* setting = u::findSetting(key))
            store_[{std::string(key), scope}] = setting->column.clamp(v);
    }

private:
    static std::uint16_t scopeOf(const params::ParamSpec& param, std::uint16_t scope) noexcept
    {
        switch (param.scope)
        {
        case params::ParamScope::Track:
            return scope;
        case params::ParamScope::Project:
            return 0;
        default:
            return static_cast<std::uint16_t>(scope & 0xf0); // the scene bits
        }
    }
    std::map<std::pair<std::string, std::uint16_t>, float> store_;
};

struct Rig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    TableSource source;
    std::map<std::string, const void*, std::less<>> views;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    Rig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &source;
        cfg.views = [this](std::string_view name) -> const void* {
            const auto it = views.find(std::string(name));
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }
    ~Rig() { shell.reset(); }
    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;

    void settle(int frames = 2)
    {
        for (int i = 0; i < frames; ++i)
        {
            now += 500.0;
            dl.clear();
            shell->frame(dl, now);
        }
    }
    bool openPage(std::string_view pageId)
    {
        const bool opened = shell->open(pageId);
        settle();
        return opened;
    }
    void developer(bool on)
    {
        shell->state().developerMode = on;
        source.set("system.developerMode", 0, on ? 1.0f : 0.0f);
    }
    bool hasText(std::string_view text) const
    {
        for (const auto& cmd : dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == text)
                return true;
        return false;
    }
    // The drawn centre-y of a row label (the list is drawn, so a visible row has one); -1 when not drawn.
    float labelY(std::string_view label) const
    {
        for (const auto& cmd : dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == label)
                return cmd.rect.y;
        return -1.0f;
    }
};

using Kind = hal::ControlEvent::Kind;

void send(Rig& rig, Kind kind, hal::Control control, int value = 0)
{
    hal::ControlEvent event;
    event.kind = kind;
    event.control = control;
    event.value = static_cast<std::int16_t>(value);
    rig.shell->dispatch(event, rig.now);
    rig.settle();
}
void turn(Rig& rig, int detents)
{
    send(rig, Kind::Turn, hal::Control::Selector, detents);
}
void push(Rig& rig)
{
    send(rig, Kind::Press, hal::Control::SelectorPush);
    send(rig, Kind::Release, hal::Control::SelectorPush);
}
void tapCanvas(Rig& rig, float canvasX, float canvasY)
{
    hal::ControlEvent event;
    event.kind = Kind::Touch;
    event.control = hal::Control::Screen;
    event.x = static_cast<std::int16_t>(canvasX / gui::touch::kToCanvas);
    event.y = static_cast<std::int16_t>(canvasY / gui::touch::kToCanvas);
    event.value = gui::touch::kDown;
    rig.shell->dispatch(event, rig.now);
    event.value = gui::touch::kUp;
    rig.shell->dispatch(event, rig.now);
    rig.settle();
}
// Tap a drawn row label: the first tap focuses the row, a second tap on the focused row pushes it. A row
// below the first screenful (e.g. CC RESEND deep in MIDI) is scrolled into view by turning the focus down to it.
void tapLabel(Rig& rig, std::string_view label)
{
    rig.settle();
    float yCentre = rig.labelY(label);
    for (int step = 0; yCentre < 0.0f && step < 80; ++step)
    {
        turn(rig, 1); // move the focus (and with it the scroll window) down one row
        yCentre = rig.labelY(label);
    }
    REQUIRE(yCentre >= 0.0f);
    tapCanvas(rig, 500.0f, yCentre);
}
// Focus a row by tapping it twice (focus + push into editing), turn, and commit with a push.
void editByTap(Rig& rig, std::string_view label, int detents)
{
    tapLabel(rig, label);
    tapLabel(rig, label);
    turn(rig, detents);
    push(rig);
}
// Probe an honestly disabled row: two taps on its label (focus+push if it were enabled) plus an encoder turn
// (a live edit if editing had started) must leave its value untouched and stay on the page.
void tapDisabled(Rig& rig, std::string_view label, std::string_view key, std::string_view pageId)
{
    const float before = rig.source.get(key, 0);
    tapLabel(rig, label); // also proves the row is drawn (visible)
    tapLabel(rig, label);
    turn(rig, 1);
    CHECK(rig.source.get(key, 0) == before);
    CHECK(rig.shell->current().id == pageId);
    CHECK(rig.shell->popupDepth() == 0);
}

int indexOf(const std::vector<std::string>& labels, std::string_view wanted)
{
    const auto it = std::find(labels.begin(), labels.end(), wanted);
    return it == labels.end() ? -1 : static_cast<int>(it - labels.begin());
}
bool contains(const std::vector<std::string>& labels, std::string_view wanted)
{
    return indexOf(labels, wanted) >= 0;
}
std::string formatted(const gui::ColumnSpec& column, float value)
{
    char buf[64] = {};
    const int len = column.formatValue(value, buf, static_cast<int>(sizeof buf));
    return len > 0 ? std::string(buf, static_cast<std::size_t>(len)) : std::string();
}

} // namespace

TEST_CASE("PR-C0b: AUDIO groups the three limiters with musician names and promotes INPUT LATENCY",
          "[gui][pr-c0b][utility][audio]")
{
    SECTION("rows: MASTER/SOFT together, ANALOG INPUT LIMITER only with the analog loop, no developer gate")
    {
        Rig rig;
        const u::UtilityView desktop {}; // no analog filter loop
        u::UtilityView unitAnalog;
        unitAnalog.filter = "ANALOG (filter loop)";

        const auto audioNoLoop = u::rowLabels("utility.audio", rig.source, &desktop);
        CHECK(contains(audioNoLoop, "MASTER LIMITER"));
        CHECK(contains(audioNoLoop, "SOFT LIMITER"));
        CHECK(contains(audioNoLoop, "INPUT LATENCY")); // promoted: present with developerMode == false
        CHECK(indexOf(audioNoLoop, "MASTER LIMITER") + 1 == indexOf(audioNoLoop, "SOFT LIMITER"));
        CHECK(indexOf(audioNoLoop, "INPUT LATENCY") < indexOf(audioNoLoop, "MASTER LIMITER")); // ENGINE before LIMITERS
        CHECK_FALSE(contains(audioNoLoop, "ANALOG INPUT LIMITER"));
        CHECK_FALSE(contains(audioNoLoop, "ANALOG LIMITER"));
        CHECK_FALSE(contains(audioNoLoop, "HW LIMITER (IC5202)"));

        const auto audioAnalog = u::rowLabels("utility.audio", rig.source, &unitAnalog);
        CHECK(contains(audioAnalog, "ANALOG INPUT LIMITER")); // visible without developerMode
        CHECK(indexOf(audioAnalog, "SOFT LIMITER") + 1 == indexOf(audioAnalog, "ANALOG INPUT LIMITER"));

        const auto deviceAnalog = u::rowLabels("utility.audioDevice", rig.source, &unitAnalog);
        CHECK(contains(deviceAnalog, "MASTER LIMITER"));
        CHECK(contains(deviceAnalog, "SOFT LIMITER"));
        CHECK(contains(deviceAnalog, "ANALOG INPUT LIMITER"));
        CHECK(indexOf(deviceAnalog, "MASTER LIMITER") + 1 == indexOf(deviceAnalog, "SOFT LIMITER"));
        CHECK(indexOf(deviceAnalog, "SOFT LIMITER") + 1 == indexOf(deviceAnalog, "ANALOG INPUT LIMITER"));

        const auto deviceNoLoop = u::rowLabels("utility.audioDevice", rig.source, &desktop);
        CHECK_FALSE(contains(deviceNoLoop, "ANALOG INPUT LIMITER"));

        REQUIRE(u::findSetting("audio.masterLimiter") != nullptr);
        CHECK(u::findSetting("audio.masterLimiter")->column.label == "MASTER LIMITER");
        REQUIRE(u::findSetting("audio.hwLimiter") != nullptr);
        CHECK(u::findSetting("audio.hwLimiter")->column.label == "ANALOG INPUT LIMITER");
        REQUIRE(u::findSetting("live.inputLatency") != nullptr);
        CHECK(u::findSetting("live.inputLatency")->column.label == "INPUT LATENCY");
        CHECK(params::find("project.softLimiter") != nullptr); // SOFT LIMITER's binding exists in the catalogue
    }
    SECTION("editing MASTER LIMITER writes audio.masterLimiter")
    {
        u::forgetUtilityFocus();
        Rig rig;
        REQUIRE(rig.openPage("utility.audio"));
        CHECK(rig.source.get("audio.masterLimiter", 0) == 0.0f);
        editByTap(rig, "MASTER LIMITER", 1);
        CHECK(rig.source.get("audio.masterLimiter", 0) == 1.0f);
    }
    SECTION("editing SOFT LIMITER writes project.softLimiter")
    {
        u::forgetUtilityFocus();
        Rig rig;
        REQUIRE(rig.openPage("utility.audio"));
        CHECK(rig.source.get("project.softLimiter", 0) == 0.0f);
        editByTap(rig, "SOFT LIMITER", 1);
        CHECK(rig.source.get("project.softLimiter", 0) == 1.0f);
    }
    SECTION("editing ANALOG INPUT LIMITER writes audio.hwLimiter")
    {
        u::forgetUtilityFocus();
        Rig rig;
        u::UtilityView unitAnalog;
        unitAnalog.filter = "ANALOG (filter loop)";
        rig.views[std::string(u::kUtilityView)] = &unitAnalog;
        REQUIRE(rig.openPage("utility.audio"));
        CHECK(rig.source.get("audio.hwLimiter", 0) == 1.0f); // default ON
        editByTap(rig, "ANALOG INPUT LIMITER", -1);
        CHECK(rig.source.get("audio.hwLimiter", 0) == 0.0f);
    }
    SECTION("editing INPUT LATENCY writes live.inputLatency without developerMode")
    {
        u::forgetUtilityFocus();
        Rig rig;
        REQUIRE(rig.openPage("utility.audio"));
        CHECK(rig.source.get("live.inputLatency", 0) == 0.0f);
        editByTap(rig, "INPUT LATENCY", 1);
        CHECK(rig.source.get("live.inputLatency", 0) == 1.0f);
    }
}

TEST_CASE("PR-C0b: PLAYBACK holds NUDGE AMOUNT (1..10%, default 3%) and no longer holds MASTER LIMITER",
          "[gui][pr-c0b][utility][playback]")
{
    SECTION("rows and setting range")
    {
        Rig rig;
        const auto playback = u::rowLabels("utility.playback", rig.source, nullptr);
        CHECK(contains(playback, "NUDGE AMOUNT"));
        CHECK(indexOf(playback, "RESTART FX LFOS ON PLAY") + 1 == indexOf(playback, "NUDGE AMOUNT"));
        CHECK_FALSE(contains(playback, "MASTER LIMITER"));

        const auto* nudge = u::findSetting("transport.nudgeAmount");
        REQUIRE(nudge != nullptr);
        CHECK(nudge->column.label == "NUDGE AMOUNT");
        CHECK(nudge->column.minValue == 1.0f);
        CHECK(nudge->column.maxValue == 10.0f);
        CHECK(nudge->defaultValue == 3.0f);
        CHECK(nudge->column.clamp(99.0f) == 10.0f);
        CHECK(nudge->column.clamp(0.0f) == 1.0f);
        CHECK(formatted(nudge->column, 3.0f) == "3%");
        CHECK(formatted(nudge->column, 7.0f) == "7%");
    }
    SECTION("editing NUDGE AMOUNT steps the percent value live")
    {
        u::forgetUtilityFocus();
        Rig rig;
        REQUIRE(rig.openPage("utility.playback"));
        CHECK(rig.source.get("transport.nudgeAmount", 0) == 3.0f);
        editByTap(rig, "NUDGE AMOUNT", 2);
        CHECK(rig.source.get("transport.nudgeAmount", 0) == 5.0f);
        CHECK(rig.hasText("5%"));
    }
}

TEST_CASE("PR-C0b: SYNC holds ALLOW ALL PLAYERS under PRO DJ LINK; LINK SETTING stays visible",
          "[gui][pr-c0b][utility][sync]")
{
    SECTION("rows follow the sync source")
    {
        Rig rig;
        const auto internal = u::rowLabels("utility.sync", rig.source, nullptr);
        CHECK(contains(internal, "LINK SETTING"));
        CHECK_FALSE(contains(internal, "ALLOW ALL PLAYERS"));

        rig.source.set("midi.syncSource", 0, 2.0f); // PRO DJ LINK
        const auto pdjl = u::rowLabels("utility.sync", rig.source, nullptr);
        CHECK(contains(pdjl, "ALLOW ALL PLAYERS"));
        CHECK(indexOf(pdjl, "PRO DJ LINK SYNC SETTING") + 1 == indexOf(pdjl, "ALLOW ALL PLAYERS"));
        CHECK(indexOf(pdjl, "ALLOW ALL PLAYERS") < indexOf(pdjl, "AUDIO IN SOURCE"));
        CHECK(contains(pdjl, "LINK SETTING"));

        const auto* allow = u::findSetting("pdjl.allowAllPlayers");
        REQUIRE(allow != nullptr);
        CHECK(allow->column.label == "ALLOW ALL PLAYERS");
        CHECK(allow->column.kind == gui::ColumnSpec::Kind::Bool);
        CHECK(allow->defaultValue == 0.0f);
        CHECK(formatted(allow->column, 0.0f) == "OFF");
        CHECK(formatted(allow->column, 1.0f) == "ON");
    }
    SECTION("editing ALLOW ALL PLAYERS writes pdjl.allowAllPlayers")
    {
        u::forgetUtilityFocus();
        Rig rig;
        rig.source.set("midi.syncSource", 0, 2.0f); // PRO DJ LINK: the row is on the page
        REQUIRE(rig.openPage("utility.sync"));
        CHECK(rig.source.get("pdjl.allowAllPlayers", 0) == 0.0f);
        editByTap(rig, "ALLOW ALL PLAYERS", 1);
        CHECK(rig.source.get("pdjl.allowAllPlayers", 0) == 1.0f);
    }
}

TEST_CASE("PR-C0b: MIDI holds CC RESEND (EVERY TRIGGER / ON CHANGE)", "[gui][pr-c0b][utility][midi]")
{
    SECTION("rows and setting labels")
    {
        Rig rig;
        const auto midi = u::rowLabels("utility.midi", rig.source, nullptr);
        CHECK(contains(midi, "CC RESEND"));
        CHECK(indexOf(midi, "MIDI OUT MODE (USB)") + 1 == indexOf(midi, "CC RESEND"));
        CHECK(indexOf(midi, "CC RESEND") < indexOf(midi, "MIDI PORTS"));

        const auto* resend = u::findSetting("midi.ccResend");
        REQUIRE(resend != nullptr);
        CHECK(resend->column.label == "CC RESEND");
        CHECK(resend->defaultValue == 0.0f);
        CHECK(formatted(resend->column, 0.0f) == "EVERY TRIGGER");
        CHECK(formatted(resend->column, 1.0f) == "ON CHANGE");

        const auto ports = u::rowLabels("utility.midiPorts", rig.source, nullptr);
        CHECK(contains(ports, "OUTPUT LATENCY")); // visible on MIDI PORTS (disabled: see below)
    }
    SECTION("editing CC RESEND writes midi.ccResend and redraws ON CHANGE")
    {
        u::forgetUtilityFocus();
        Rig rig;
        REQUIRE(rig.openPage("utility.midi"));
        CHECK(rig.source.get("midi.ccResend", 0) == 0.0f);
        // CC RESEND sits below the first screenful: walk the focus to it (it is the 15th focusable row:
        // 6 MIDI IN + 6 MIDI OUT + MIDI OUT MODE (DIN), (USB), then CC RESEND) and edit with the rotary.
        turn(rig, 14);
        CHECK(rig.hasText("EVERY TRIGGER")); // the focused row is drawn with its current value
        push(rig);                           // enter editing
        turn(rig, 1);                        // EVERY TRIGGER -> ON CHANGE
        push(rig);                           // commit
        CHECK(rig.source.get("midi.ccResend", 0) == 1.0f);
        CHECK(rig.hasText("ON CHANGE"));
    }
}

TEST_CASE("PR-C0b: honestly disabled rows stay visible but touch, push and turns never edit them",
          "[gui][pr-c0b][utility][disabled]")
{
    SECTION("SYSTEM: RESUME and AUTOSAVE")
    {
        u::forgetUtilityFocus();
        Rig rig;
        REQUIRE(rig.openPage("utility.system"));
        tapDisabled(rig, "RESUME", "project.resume", "utility.system");
        tapDisabled(rig, "AUTOSAVE", "settings.autosave", "utility.system");
    }
    SECTION("DISPLAY: THEME, and UI SCALE under DEVELOPER")
    {
        u::forgetUtilityFocus();
        Rig rig;
        rig.developer(true);
        REQUIRE(rig.openPage("utility.display"));
        tapDisabled(rig, "THEME", "ui.theme", "utility.display");
        tapDisabled(rig, "UI SCALE", "ui.scale", "utility.display");
    }
    SECTION("SYNC: LINK SETTING")
    {
        u::forgetUtilityFocus();
        Rig rig;
        REQUIRE(rig.openPage("utility.sync"));
        tapDisabled(rig, "LINK SETTING", "settings.linkStartStop", "utility.sync");
    }
    SECTION("MIDI PORTS: OUTPUT LATENCY")
    {
        u::forgetUtilityFocus();
        Rig rig;
        REQUIRE(rig.openPage("utility.midiPorts"));
        tapDisabled(rig, "OUTPUT LATENCY", "midi.outLatency", "utility.midiPorts");
    }
    SECTION("PADS: SENSITIVITY")
    {
        u::forgetUtilityFocus();
        Rig rig;
        REQUIRE(rig.openPage("utility.pads"));
        tapDisabled(rig, "SENSITIVITY", "pads.sensitivity", "utility.pads");
    }
    SECTION("OUTPUT CHANNEL MAP: MAIN, ASSIGN 3/4, ASSIGN 5/6, ASSIGN 7/8, HEADPHONES")
    {
        u::forgetUtilityFocus();
        Rig rig;
        REQUIRE(rig.openPage("utility.outputMap"));
        tapDisabled(rig, "MAIN", "audio.out.main", "utility.outputMap");
        tapDisabled(rig, "ASSIGN 3/4", "audio.out.assign34", "utility.outputMap");
        tapDisabled(rig, "ASSIGN 5/6", "audio.out.assign56", "utility.outputMap");
        tapDisabled(rig, "ASSIGN 7/8", "audio.out.assign78", "utility.outputMap");
        tapDisabled(rig, "HEADPHONES", "audio.out.phones", "utility.outputMap");
    }
    SECTION("OUTPUT CHANNEL MAP: turning past the last enabled row edits AFS RETURN, never the disabled ports")
    {
        u::forgetUtilityFocus();
        Rig rig;
        REQUIRE(rig.openPage("utility.outputMap"));
        const float mainBefore = rig.source.get("audio.out.main", 0);
        const float assign34Before = rig.source.get("audio.out.assign34", 0);
        const float assign56Before = rig.source.get("audio.out.assign56", 0);
        const float assign78Before = rig.source.get("audio.out.assign78", 0);
        const float phonesBefore = rig.source.get("audio.out.phones", 0);
        turn(rig, 100); // to AFS RETURN, the last focusable row (the ports below it are disabled)
        turn(rig, 5);   // would walk into MAIN..HEADPHONES if they were focusable
        push(rig);      // edits the focused row: AFS RETURN in the correct build
        turn(rig, 1);
        push(rig);      // commit
        CHECK(rig.source.get("audio.in.afsReturn", 0) == 1.0f); // positive control: the enabled row took the edit
        CHECK(rig.source.get("audio.out.main", 0) == mainBefore);
        CHECK(rig.source.get("audio.out.assign34", 0) == assign34Before);
        CHECK(rig.source.get("audio.out.assign56", 0) == assign56Before);
        CHECK(rig.source.get("audio.out.assign78", 0) == assign78Before);
        CHECK(rig.source.get("audio.out.phones", 0) == phonesBefore);
    }
    SECTION("AUDIO DEVICE DEVELOPER: HYBRID and PARITY MODE are listed only under DEVELOPER and never edit")
    {
        u::forgetUtilityFocus();
        Rig rig;
        const auto noDev = u::rowLabels("utility.audioDevice", rig.source, nullptr);
        CHECK_FALSE(contains(noDev, "HYBRID"));
        CHECK_FALSE(contains(noDev, "PARITY MODE"));
        rig.developer(true);
        const auto dev = u::rowLabels("utility.audioDevice", rig.source, nullptr);
        CHECK(contains(dev, "HYBRID"));
        CHECK(contains(dev, "PARITY MODE"));

        REQUIRE(rig.openPage("utility.audioDevice"));
        const float hybridBefore = rig.source.get("audio.hybrid", 0);
        const float parityBefore = rig.source.get("audio.parityMode", 0);
        turn(rig, 100); // to FILTER, the last focusable DEVELOPER row (HYBRID/PARITY below it are disabled)
        turn(rig, 1);   // would focus HYBRID if it were enabled
        push(rig);
        turn(rig, 1);
        push(rig);
        CHECK(rig.source.get("audio.hybrid", 0) == hybridBefore);
        turn(rig, 1); // would focus PARITY MODE if HYBRID+PARITY were enabled
        push(rig);
        turn(rig, 1);
        push(rig);
        CHECK(rig.source.get("audio.parityMode", 0) == parityBefore);
        CHECK(rig.shell->current().id == "utility.audioDevice");
    }
}
