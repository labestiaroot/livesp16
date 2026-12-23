// PR-B4B forensic GUI verification:
//   1. None of the 8 purged screens nor scene.bpmPrompt are registered in Shell.
//   2. UTILITY -> INFO renders all 7 rows fed by viewmodel::SystemInfoTelemetry ("system.info"),
//      including mounted/unmounted USB storage, real RAM and 0 -> em-dash, DSP load, active voices / 64,
//      and active FX chains / 128.
//   3. MixerScreen right bar omits [FX MODE], [BUS FX], [OUTPUTS]; [CLR M:x S:y] is disabled at 0/0
//      and dispatches "mixer.clearMuteSolo" when any mute or solo is active.
//   4. The 3 "Not available here." triggers (utility.library.remove, utility.touchStrip.delete,
//      utility.controllers.profile) cannot fire when no valid element is selected.
//   5. UTILITY omits THEME, SCENE BPM, the 5 dead AUDIO -> ROUTING rows, and loose CHANNEL MAPPING RESET rows.
//   6. Visible RACK / R01..R16 wording (zero user-visible SCENE/SCENES/SCN) across CopyTargetPopup,
//      TrackPopups, TrackMenu, Arranger, Project, Home, and BpmQuantize.
#include "base/Limits.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/arranger/ArrangerColumns.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "gui/screens/controllers/ControllersView.h"
#include "gui/screens/project/ProjectSource.h"
#include "gui/screens/touchstrip/TouchStripView.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/screens/utility/SettingsList.h"
#include "gui/screens/utility/UtilityView.h"
#include "gui/theme/Theme.h"
#include "viewmodel/FeedsView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace
{
using Kind = hal::ControlEvent::Kind;
namespace L = gui::layout;

class TestParamSource final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto* s = gui::screens::utility::findSetting(key))
            return &s->column;
        if (const auto* a = gui::screens::arrangerColumn(key))
            return a;
        if (key == "midi.bankMsb" || key == "midi.bankLsb" || key == "midi.program")
        {
            static const gui::ColumnSpec kByteSpec = {
                "BYTE", gui::ColumnSpec::Kind::Integer, 0.0f, 127.0f, false, false, 1.0f, 1.0f};
            return &kByteSpec;
        }
        return nullptr;
    }

    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (const auto it = vals_.find({std::string(key), scope}); it != vals_.end())
            return it->second;
        if (const auto* s = gui::screens::utility::findSetting(key))
            return s->defaultAt(scope);
        return 0.0f;
    }

    void set(std::string_view key, std::uint16_t scope, float value) override
    {
        vals_[{std::string(key), scope}] = value;
    }

private:
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
};

struct GuiRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    TestParamSource values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<std::string> cmds;
    bool commandReturn = true;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    GuiRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = [](gui::TextStyleId, std::string_view s) { return static_cast<float>(s.size()) * 7.0f; };
        cfg.views = [this](std::string_view n) -> const void*
        {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        cfg.commands = [this](const gui::UiCommand& c)
        {
            cmds.emplace_back(c.id);
            return commandReturn;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        shell->state().focusedScene = -1;
        shell->state().selectedTrack = 1;
        settle();
    }

    ~GuiRig() { shell.reset(); }

    const gui::DrawList& settle(int frames = 2)
    {
        for (int i = 0; i < frames; ++i)
        {
            now += 1000.0;
            dl.clear();
            shell->frame(dl, now);
        }
        return dl;
    }

    void tap(float cx, float cy)
    {
        hal::ControlEvent e{};
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        shell->dispatch(e, now);
        e.value = gui::touch::kUp;
        shell->dispatch(e, now);
        settle();
    }

    void turn(int detents)
    {
        shell->dispatch({Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(detents)}, now += 20.0);
        settle();
    }

    void push()
    {
        shell->dispatch({Kind::Press, hal::Control::SelectorPush, 1}, now += 20.0);
        shell->dispatch({Kind::Release, hal::Control::SelectorPush, 0}, now += 20.0);
        settle();
    }

    bool hasText(std::string_view needle) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == needle)
                return true;
        return false;
    }

    bool hasTextPrefix(std::string_view prefix) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c).starts_with(prefix))
                return true;
        return false;
    }

    bool hasTextSubstr(std::string_view sub) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c).find(sub) != std::string_view::npos)
                return true;
        return false;
    }

    const gui::DrawCmd* findText(std::string_view needle) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == needle)
                return &c;
        return nullptr;
    }
};

bool isWordChar(char ch) noexcept
{
    return std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_';
}

bool containsSceneTokenCI(std::string_view text)
{
    std::string lower;
    lower.reserve(text.size());
    for (char ch : text)
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));

    for (const std::string_view tok : {"scene", "scenes", "scn"})
    {
        std::size_t pos = 0;
        while ((pos = lower.find(tok, pos)) != std::string::npos)
        {
            const bool leftOk = (pos == 0) || ! isWordChar(lower[pos - 1]);
            const std::size_t end = pos + tok.size();
            const bool rightOk = (end == lower.size()) || ! isWordChar(lower[end]);
            if (leftOk && rightOk)
                return true;
            pos = end;
        }
    }
    return false;
}

bool hasAnySceneText(const gui::DrawList& dl, std::string& offending)
{
    for (const auto& c : dl.commands())
    {
        if (c.op != gui::DrawCmd::Op::Text)
            continue;
        const auto t = dl.textOf(c);
        if (containsSceneTokenCI(t))
        {
            offending = std::string(t);
            return true;
        }
    }
    return false;
}

class StubProjectSource final : public gui::screens::ProjectSource
{
public:
    std::string name_ = "TestProj";
    std::vector<gui::screens::ProjectEntry> list(gui::screens::ProjectSort) override { return {}; }
    const std::string& currentName() const override { return name_; }
    bool dirty() const override { return false; }
    bool hasFile() const override { return false; }
    bool exists(std::string_view) override { return false; }
    std::string validateName(std::string_view) const override { return {}; }
    void create(const std::string&, std::function<void(bool, std::string)>) override {}
    void open(const gui::screens::ProjectEntry&, std::function<void(float)>,
              std::function<void(bool, std::string, std::vector<std::string>)>) override
    {
    }
    void save(gui::screens::SaveTarget, const std::string&, std::function<void(float)>,
              std::function<void(bool, std::string)>) override
    {
    }
    bool remove(const gui::screens::ProjectEntry&, std::string&) override { return false; }
    bool rename(const gui::screens::ProjectEntry&, const std::string&, std::string&) override { return false; }
    bool duplicate(const gui::screens::ProjectEntry&, std::string&) override { return false; }
};
} // namespace

TEST_CASE("PR-B4B: 8 purged screens and scene.bpmPrompt are not registered in Shell", "[gui][b4b][purge]")
{
    GuiRig rig;
    constexpr std::array<std::string_view, 8> kPurgedScreens = {
        "track.fx1",           "track.fx2",         "mixer.busFx",  "mixer.output",
        "utility.audioDevice", "utility.outputMap", "trackSetting", "sceneManager",
    };
    for (const auto id : kPurgedScreens)
    {
        CAPTURE(id);
        CHECK(rig.screens.find(id) == nullptr);
        CHECK_FALSE(rig.shell->open(id));
    }
    CHECK(rig.popups.find("scene.bpmPrompt") == nullptr);
    CHECK_FALSE(rig.shell->open("scene.bpmPrompt"));
    CHECK(rig.screens.find("device.fx") != nullptr);
    CHECK(rig.shell->open("device.fx"));
}

TEST_CASE("PR-B4B: UTILITY INFO renders all 7 SystemInfoTelemetry rows with mounted/unmounted USB and 0->dash",
          "[gui][b4b][info]")
{
    namespace u = gui::screens::utility;
    u::forgetUtilityFocus();
    GuiRig rig;

    u::UtilityView uv;
    uv.version = "0.2.0-b4b";
    rig.views[std::string(u::kUtilityView)] = &uv;

    const auto expectedLabels = std::vector<std::string>{
        "VERSION", "INTERNAL STORAGE", "USB STORAGE", "MEMORY (RAM)", "DSP LOAD", "ACTIVE VOICES", "ACTIVE FX CHAINS"};
    CHECK(u::rowLabels("utility.info", rig.values, &uv) == expectedLabels);

    // 1. Missing system.info feed: safe dashes and NOT MOUNTED.
    REQUIRE(rig.shell->open("utility.info"));
    rig.settle();
    for (const auto& lbl : expectedLabels)
        CHECK(rig.hasText(lbl));
    CHECK(rig.hasText("0.2.0-b4b"));
    CHECK(rig.hasText("NOT MOUNTED"));
    CHECK(rig.hasText("\xE2\x80\x94"));

    // 2. Populated telemetry including mounted USB, real RAM, DSP load, voices / 64, FX chains / 128.
    constexpr std::uint64_t kMiB = 1024ULL * 1024ULL;
    constexpr std::uint64_t kGiB = 1024ULL * kMiB;
    viewmodel::SystemInfoTelemetry info{};
    info.activeVoices = 12;
    info.maxVoices = static_cast<std::uint16_t>(base::kGlobalVoices);
    info.activeChains = 7;
    info.maxChains = static_cast<std::uint16_t>(base::kMaxActiveTrackChains);
    info.dspLoadPct = 23.4f;
    info.internalFreeBytes = 20ULL * kGiB;
    info.internalTotalBytes = 32ULL * kGiB;
    info.usbMounted = true;
    info.usbFreeBytes = 512ULL * kMiB;
    info.usbTotalBytes = 800ULL * kMiB;
    info.ramFreeBytes = 1024ULL * kMiB;
    info.ramTotalBytes = 4096ULL * kMiB;
    rig.views[std::string(viewmodel::kSystemInfoView)] = &info;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.settle();

    CHECK(rig.hasText("20.0 GB FREE / 32.0 GB"));
    CHECK(rig.hasText("512 MB FREE / 800 MB"));
    CHECK(rig.hasText("1024 / 4096 MiB"));
    CHECK(rig.hasText("23.4%"));
    CHECK(rig.hasText("12 / 64"));
    CHECK(rig.hasText("7 / 128"));
    CHECK_FALSE(rig.hasText("NOT MOUNTED"));

    // 3. Unmounted USB + 0 RAM / 0 internal storage -> "NOT MOUNTED" and em-dash; NaN DSP -> "0.0%".
    info.usbMounted = false;
    info.usbFreeBytes = 0;
    info.usbTotalBytes = 0;
    info.internalTotalBytes = 0;
    info.ramTotalBytes = 0;
    info.dspLoadPct = std::numeric_limits<float>::quiet_NaN();
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.settle();

    CHECK(rig.hasText("NOT MOUNTED"));
    CHECK(rig.hasText("0.0%"));
    CHECK(rig.hasText("12 / 64"));
    CHECK(rig.hasText("7 / 128"));
    int dashCount = 0;
    for (const auto& c : rig.dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && rig.dl.textOf(c) == "\xE2\x80\x94")
            ++dashCount;
    CHECK(dashCount == 2); // INTERNAL STORAGE and MEMORY (RAM)
}

TEST_CASE("PR-B4B: MixerScreen right bar omits purged buttons and CLR M:x S:y gates mixer.clearMuteSolo",
          "[gui][b4b][mixer]")
{
    GuiRig rig;
    REQUIRE(rig.shell->open("mixer"));
    rig.settle();

    CHECK_FALSE(rig.hasTextPrefix("FX MODE"));
    CHECK_FALSE(rig.hasTextPrefix("BUS FX"));
    CHECK_FALSE(rig.hasText("OUTPUTS"));

    const auto* idleBtn = rig.findText("CLR M:0 S:0");
    REQUIRE(idleBtn != nullptr);
    CHECK(idleBtn->argb == gui::tokens::dark.text3); // disabled style
    rig.tap(1172.0f, L::contentTop + 20.0f);
    CHECK(rig.cmds.empty());

    // Activate rack mute + track solo + second rack mute -> M:2 S:1 enabled destructive style.
    rig.shell->state().racks[0].mute = true;
    rig.shell->state().racks[5].mute = true;
    rig.shell->state().tracks[2].soloed = true;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.settle();

    const auto* activeBtn = rig.findText("CLR M:2 S:1");
    REQUIRE(activeBtn != nullptr);
    CHECK(activeBtn->argb == gui::tokens::dark.rec); // destructive active style
    rig.tap(1172.0f, L::contentTop + 20.0f);
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0] == "mixer.clearMuteSolo");
}

TEST_CASE("PR-B4B: 3 'Not available here.' triggers stay disabled/no-op without valid selection",
          "[gui][b4b][utility][guard]")
{
    // 1. utility.library.remove: removable row not present in savedLocations is disabled and ignores taps/pushes.
    {
        gui::screens::utility::forgetUtilityFocus();
        GuiRig rig;
        gui::screens::utility::UtilityView uv;
        uv.libraryLocations = {{"EXTRA", "/media/orphan", true}};
        uv.savedLocations = {};
        uv.selectedLocation = -1;
        rig.views[std::string(gui::screens::utility::kUtilityView)] = &uv;

        REQUIRE(rig.shell->open("utility.library"));
        rig.settle();
        // Double-tap row 0 (orphan removable path at kListY = 184, kRowH = 44 -> center y = 206): ignored because
        // disabled.
        rig.tap(600.0f, 206.0f);
        rig.tap(600.0f, 206.0f);
        CHECK(rig.shell->popupDepth() == 0);
        CHECK_FALSE(rig.hasText("Not available here."));
        CHECK(std::find(rig.cmds.begin(), rig.cmds.end(), "library.selectLocation") == rig.cmds.end());
    }

    // 2. utility.touchStrip.delete: empty slot disables DELETE rail item and railActivate ignores it.
    {
        GuiRig rig;
        gui::screens::touchstrip::TouchStripView tv;
        tv.selectedSet = 0;
        tv.selectedPlace = 0;
        rig.views[std::string(gui::screens::touchstrip::kTouchStripView)] = &tv;

        REQUIRE(rig.shell->open("utility.touchStrip.user1"));
        rig.settle();
        auto* rail = dynamic_cast<gui::RailOwner*>(rig.shell->body());
        REQUIRE(rail != nullptr);
        gui::RailItemSpec spec{};
        gui::RailItemState st{};
        rail->railState(0, spec, st);
        CHECK(st.disabled);
        CHECK(rail->railActivate(0, spec, -1.0f, -1.0f));
        rig.settle();
        CHECK(rig.shell->popupDepth() == 0);
        CHECK_FALSE(rig.hasText("Not available here."));
    }

    // 3. utility.controllers.profile: empty ports disables rows; invalid selectedPort blocks popup open.
    {
        GuiRig rig;
        gui::screens::controllers::ControllersView cv;
        rig.views[std::string(gui::screens::controllers::kControllersView)] = &cv;

        REQUIRE(rig.shell->open("utility.controllers"));
        rig.settle();
        rig.tap(400.0f, 222.0f);
        rig.push();
        CHECK(rig.shell->popupDepth() == 0);
        CHECK_FALSE(rig.hasText("Not available here."));

        // Port present, but command leaves selectedPort = -1 -> PROFILE refuses to open unavailable modal.
        cv.ports.resize(1);
        cv.ports[0].name = "PadCtrl";
        cv.ports[0].connected = true;
        cv.selectedPort = -1;
        rig.settle();
        rig.turn(1); // skip ROLE (row 1) -> PROFILE (row 2)
        rig.push();
        CHECK(rig.shell->popupDepth() == 0);
        CHECK_FALSE(rig.hasText("Not available here."));
    }
}

TEST_CASE("PR-B4B: UTILITY omits THEME, SCENE BPM, 5 dead AUDIO ROUTING rows and loose CHANNEL MAPPING RESET rows",
          "[gui][b4b][utility][purge]")
{
    namespace u = gui::screens::utility;
    TestParamSource values;
    u::UtilityView uv;
    uv.backlight = uv.standby = uv.touchCalibration = true;

    const auto has = [](const std::vector<std::string>& v, std::string_view key)
    { return std::find(v.begin(), v.end(), key) != v.end(); };

    const auto display = u::rowLabels("utility.display", values, &uv);
    CHECK_FALSE(has(display, "THEME"));

    const auto playback = u::rowLabels("utility.playback", values, &uv);
    CHECK_FALSE(has(playback, "SCENE BPM"));

    const auto midi = u::rowLabels("utility.midi", values, &uv);
    CHECK_FALSE(has(midi, "CHANNEL MAPPING RESET"));

    const auto audio = u::rowLabels("utility.audio", values, &uv);
    for (const std::string_view deadRow : {"MAIN", "ASSIGN 3/4", "ASSIGN 5/6", "ASSIGN 7/8", "HEADPHONES"})
        CHECK_FALSE(has(audio, deadRow));
    CHECK(has(audio, "AFS SEND"));
    CHECK(has(audio, "AFS RETURN"));
    CHECK(has(audio, "OUTPUTS MATRIX"));
}

TEST_CASE("PR-B4B: user-visible UI strings unify to RACK / R01..R16 with zero SCENE/SCN tokens", "[gui][b4b][rack]")
{
    GuiRig rig;
    std::string bad;

    const auto checkNoScene = [&](std::string_view screenTag)
    {
        std::string offending;
        const bool found = hasAnySceneText(rig.dl, offending);
        INFO(screenTag << " offending=" << offending);
        CHECK_FALSE(found);
    };

    // Home
    REQUIRE(rig.shell->open("home"));
    rig.settle();
    CHECK(rig.hasTextSubstr("RACK"));
    CHECK(rig.hasText("R01"));
    CHECK(rig.hasText("R16"));
    checkNoScene("home");

    // CopyTargetPopup variants
    REQUIRE(rig.shell->open("track.copyToTrack"));
    rig.settle();
    CHECK(rig.hasText("RACK (R01-R16)"));
    checkNoScene("track.copyToTrack");
    rig.shell->back();
    rig.settle();

    REQUIRE(rig.shell->open("track.copyToScene"));
    rig.settle();
    CHECK(rig.hasText("COPY TRACK TO RACKS"));
    CHECK(rig.hasText("ALL RACKS"));
    checkNoScene("track.copyToScene");
    rig.shell->back();
    rig.settle();

    REQUIRE(rig.shell->open("scene.copyToScene"));
    rig.settle();
    CHECK(rig.hasText("COPY RACK TO"));
    CHECK(rig.hasText("SOURCE: RACK 01"));
    CHECK(rig.hasText("TARGET: RACK 02"));
    checkNoScene("scene.copyToScene");
    rig.shell->back();
    rig.settle();

    REQUIRE(rig.shell->open("confirm.deleteScene"));
    rig.settle();
    CHECK(rig.hasText("DELETE RACK"));
    CHECK(rig.hasTextSubstr("Delete RACK 01"));
    checkNoScene("confirm.deleteScene");
    rig.shell->back();
    rig.settle();

    // TrackPopups (MIDI BANK SELECT / PROG CHANGE)
    REQUIRE(rig.shell->open("midi.bankSelect"));
    rig.settle();
    CHECK(rig.hasText("BANK SELECT \xC2\xB7 RACK 01"));
    checkNoScene("midi.bankSelect");
    rig.shell->back();
    rig.settle();

    REQUIRE(rig.shell->open("midi.progChange"));
    rig.settle();
    CHECK(rig.hasText("PROG CHANGE \xC2\xB7 RACK 01"));
    checkNoScene("midi.progChange");
    rig.shell->back();
    rig.settle();

    // TrackMenu SHIFT bar
    REQUIRE(rig.shell->open("track.menu"));
    rig.shell->state().shift = true;
    rig.settle();
    CHECK(rig.hasText("COPY TO RACK"));
    checkNoScene("track.menu");
    rig.shell->state().shift = false;

    // Arranger header + ROW RACKS popup
    const std::array<gui::screens::ArrangerRow, 1> arrRows{{{0, 0, 4, 120.0f, 64, 0x0001u}}};
    const gui::screens::ArrangerView arrView{arrRows, 0, 1, false};
    rig.views["arranger"] = &arrView;
    REQUIRE(rig.shell->open("arranger"));
    rig.settle();
    CHECK(rig.hasText("RACK"));
    checkNoScene("arranger");
    rig.tap(676.0f, L::contentTop + 48.0f + 22.0f);
    rig.tap(676.0f, L::contentTop + 48.0f + 22.0f);
    REQUIRE(rig.shell->popupDepth() == 1);
    CHECK(rig.hasText("SINGLE RACK"));
    CHECK(rig.hasText("ALL RACKS"));
    checkNoScene("arranger.rowRacks");
    rig.shell->back();
    rig.settle();

    // Project & Import Rack
    StubProjectSource projSrc;
    gui::screens::ProjectView projView{&projSrc};
    rig.views["project"] = &projView;
    REQUIRE(rig.shell->open("project"));
    rig.settle();
    CHECK(rig.hasText("EXPORT RACK"));
    CHECK(rig.hasText("IMPORT RACK"));
    checkNoScene("project");

    REQUIRE(rig.shell->open("project.importScene"));
    rig.settle();
    CHECK(rig.hasText("IMPORT RACK"));
    CHECK(rig.hasText("RACKS"));
    CHECK(rig.hasText("No rack files yet. EXPORT RACK makes one."));
    checkNoScene("project.importScene");

    // BpmQuantize
    REQUIRE(rig.shell->open("bpmQuantize"));
    rig.settle();
    CHECK(rig.hasText("RACK LAUNCH"));
    checkNoScene("bpmQuantize");
}
