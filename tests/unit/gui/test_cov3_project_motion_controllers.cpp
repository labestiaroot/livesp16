// PR-COV-3 Pass 2 QA — Worker 2:
// Comprehensive headless GUI behavioral, edge-case, and P1 touch-guard regression coverage for:
//   - src/gui/screens/project/ProjectScreen.cpp (+ ProjectSource.cpp helpers & unavailable fallback)
//   - src/gui/screens/motion/MotionScreen.cpp
//   - src/gui/screens/controllers/ControllerPages.cpp
//
// NOTE on NaN touch coordinates: hal::ControlEvent::x and ::y are std::int16_t, so IEEE NaN/Inf floats
// cannot be represented inside ControlEvent. These tests verify extreme int16_t / negative-y / out-of-bounds
// coordinates through BOTH Shell::dispatch and direct Widget::handle (bypassing Shell::handleTouch clamping).

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Popup.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/controllers/ControllersView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/project/ProjectSource.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/Dialog.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/Message.h"
#include "gui/widgets/ParamColumn.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
namespace proj = gui::screens;
namespace ctrl = gui::screens::controllers;
using Kind = hal::ControlEvent::Kind;

// --- Shared helpers -------------------------------------------------------------------------------------------------

hal::ControlEvent makeRawTouch(std::int16_t rawX, std::int16_t rawY, std::int16_t value) noexcept
{
    hal::ControlEvent ev{};
    ev.kind = Kind::Touch;
    ev.control = hal::Control::Screen;
    ev.x = rawX;
    ev.y = rawY;
    ev.value = value;
    return ev;
}

std::int16_t toRaw(float canvasCoord) noexcept
{
    return static_cast<std::int16_t>(std::lround(canvasCoord / gui::touch::kToCanvas));
}

hal::ControlEvent makeCanvasTouch(float cx, float cy, std::int16_t value) noexcept
{
    return makeRawTouch(toRaw(cx), toRaw(cy), value);
}

bool hasText(const gui::DrawList& dl, std::string_view wanted)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == wanted)
            return true;
    return false;
}

bool hasTextContaining(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd).find(needle) != std::string_view::npos)
            return true;
    return false;
}

float fakeMeasure(gui::TextStyleId, std::string_view s)
{
    return static_cast<float>(s.size()) * 8.0f;
}

// The list pages draw their scrollbar as a 4 lpx fill at a fixed x when the rows overflow the window.
bool hasNarrowFillAt(const gui::DrawList& dl, float x)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Fill && cmd.rect.x > x - 1.0f && cmd.rect.x < x + 1.0f && cmd.rect.w < 8.0f)
            return true;
    return false;
}

bool hasListScrollbar(const gui::DrawList& dl)
{
    return hasNarrowFillAt(dl, 1256.0f);
}

// --- Test ParamSource -----------------------------------------------------------------------------------------------

class CovParamSource final : public gui::ParamSource
{
public:
    void addSpec(std::string_view key, gui::ColumnSpec sp) { specs_.insert_or_assign(std::string(key), sp); }

    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        const auto it = specs_.find(std::string(key));
        return it == specs_.end() ? nullptr : &it->second;
    }

    float get(std::string_view key, std::uint16_t scope) const override
    {
        const auto it = values_.find({std::string(key), scope});
        if (it != values_.end())
            return it->second;
        const auto sit = specs_.find(std::string(key));
        return sit != specs_.end() ? sit->second.minValue : 0.0f;
    }

    void set(std::string_view key, std::uint16_t scope, float value) override
    {
        const auto* sp = spec(key);
        values_[{std::string(key), scope}] = sp != nullptr ? sp->clamp(value) : value;
    }

    bool lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const override
    {
        const auto it = locks_.find({std::string(key), scope, step});
        if (it == locks_.end())
            return false;
        value = it->second;
        return true;
    }

    void setLock(std::string_view key, std::uint16_t scope, int step, float value) override
    {
        const auto* sp = spec(key);
        const float clamped = sp != nullptr ? sp->clamp(value) : value;
        locks_[{std::string(key), scope, step}] = clamped;
        lockWriteCount_ += 1;
    }

    void clearLock(std::string_view key, std::uint16_t scope, int step)
    {
        locks_.erase({std::string(key), scope, step});
    }

    void clearAllLocksForKey(std::string_view key)
    {
        for (auto it = locks_.begin(); it != locks_.end();)
        {
            if (std::get<0>(it->first) == key)
                it = locks_.erase(it);
            else
                ++it;
        }
    }

    void clearAllLocks() { locks_.clear(); }

    int lockWriteCount() const noexcept { return lockWriteCount_; }
    void resetLockWriteCount() noexcept { lockWriteCount_ = 0; }

private:
    std::map<std::string, gui::ColumnSpec> specs_;
    std::map<std::pair<std::string, std::uint16_t>, float> values_;
    std::map<std::tuple<std::string, std::uint16_t, int>, float> locks_;
    int lockWriteCount_ = 0;
};

// --- Fake ProjectSource ---------------------------------------------------------------------------------------------

class FakeProjectSource final : public proj::ProjectSource
{
public:
    std::vector<proj::ProjectEntry> entries;
    std::vector<proj::ProjectEntry> scenes;
    std::vector<std::string> usbPlaces;
    std::string usbWhy = "No USB stick inserted";
    std::string current = "Groove_03";
    std::string exportDefault = "SCENE 2";
    bool isDirty = false;
    bool hasSavedFile = true;
    std::uint32_t rev = 1;
    std::vector<std::string> existingNames;
    std::vector<std::string> existingUsbNames;

    bool createOk = true;
    std::string createErr = "Disk full";
    bool openOk = true;
    std::string openErr = "Corrupt project";
    std::vector<std::string> openMissing;
    bool deferOpen = false;
    bool saveOk = true;
    std::string saveErr = "Write failed";
    bool deferSave = false;
    bool removeOk = true;
    std::string removeErr = "Permission denied";
    bool renameOk = true;
    std::string renameErr = "Name taken";
    bool duplicateOk = true;
    std::string duplicateErr = "Copy failed";
    bool pkgOk = true;
    std::string pkgMsg = "Package saved";
    bool exportOk = true;
    std::string exportMsg = "Scene exported";
    bool importOk = true;
    std::string importMsg = "Scene imported";
    mutable int allowValidChecks = -1; // >= 0: succeed that many validateName calls, then fail
    std::string validationError;

    // Telemetry
    int createCalls = 0;
    int openCalls = 0;
    int saveCalls = 0;
    int removeCalls = 0;
    int renameCalls = 0;
    int duplicateCalls = 0;
    int pkgCalls = 0;
    int exportCalls = 0;
    int importCalls = 0;
    int cancelCalls = 0;
    int pollCalls = 0;
    int chosenUsbIndex = -1;
    proj::ProjectSort lastSort = proj::ProjectSort::Modified;
    proj::SaveTarget lastSaveTarget = proj::SaveTarget::Save;
    std::string lastCreatedName;
    std::string lastSavedName;
    std::string lastOpenedName;
    std::string lastRemovedName;
    std::string lastRenamedTo;
    std::string lastDuplicatedName;
    std::string lastPkgName;
    std::string lastExportName;
    std::string lastImportName;

    std::function<void()> pendingComplete;
    std::function<void(float)> pendingProgress;

    std::vector<proj::ProjectEntry> list(proj::ProjectSort sort) override
    {
        lastSort = sort;
        auto out = entries;
        if (sort == proj::ProjectSort::Name)
        {
            std::stable_sort(out.begin(), out.end(),
                             [](const proj::ProjectEntry& a, const proj::ProjectEntry& b) { return a.name < b.name; });
        }
        else
        {
            std::stable_sort(out.begin(), out.end(), [](const proj::ProjectEntry& a, const proj::ProjectEntry& b)
                             { return a.modifiedKey > b.modifiedKey; });
        }
        return out;
    }

    const std::string& currentName() const override { return current; }
    bool dirty() const override { return isDirty; }
    bool hasFile() const override { return hasSavedFile; }

    bool exists(std::string_view name) override
    {
        return std::find(existingNames.begin(), existingNames.end(), name) != existingNames.end();
    }

    bool existsAt(proj::SaveTarget target, std::string_view name) override
    {
        if (target == proj::SaveTarget::SaveTo)
            return std::find(existingUsbNames.begin(), existingUsbNames.end(), name) != existingUsbNames.end();
        return exists(name);
    }

    std::vector<std::string> usbTargets(std::string& why) override
    {
        if (usbPlaces.empty())
            why = usbWhy;
        return usbPlaces;
    }

    void chooseUsbTarget(int index) override { chosenUsbIndex = index; }

    std::string validateName(std::string_view utf8) const override
    {
        if (allowValidChecks >= 0)
        {
            if (allowValidChecks == 0)
                return validationError.empty() ? std::string("Invalid name") : validationError;
            allowValidChecks -= 1;
        }
        if (utf8.empty())
            return "Enter a name";
        if (utf8.find('/') != std::string_view::npos)
            return "Cannot contain /";
        return {};
    }

    void create(const std::string& name, std::function<void(bool, std::string)> done) override
    {
        createCalls += 1;
        lastCreatedName = name;
        if (createOk)
            current = name;
        done(createOk, createOk ? std::string() : createErr);
    }

    void open(const proj::ProjectEntry& e, std::function<void(float)> progress,
              std::function<void(bool, std::string, std::vector<std::string>)> done) override
    {
        openCalls += 1;
        lastOpenedName = e.name;
        if (deferOpen)
        {
            pendingProgress = std::move(progress);
            pendingComplete = [this, done = std::move(done)]
            { done(openOk, openOk ? std::string() : openErr, openMissing); };
            return;
        }
        if (progress)
            progress(0.5f);
        done(openOk, openOk ? std::string() : openErr, openMissing);
    }

    void save(proj::SaveTarget target, const std::string& name, std::function<void(float)> progress,
              std::function<void(bool, std::string)> done) override
    {
        saveCalls += 1;
        lastSaveTarget = target;
        lastSavedName = name;
        if (deferSave)
        {
            pendingProgress = std::move(progress);
            pendingComplete = [this, done = std::move(done)] { done(saveOk, saveOk ? std::string() : saveErr); };
            return;
        }
        if (progress)
            progress(0.75f);
        done(saveOk, saveOk ? std::string() : saveErr);
    }

    bool remove(const proj::ProjectEntry& e, std::string& error) override
    {
        removeCalls += 1;
        lastRemovedName = e.name;
        if (! removeOk)
        {
            error = removeErr;
            return false;
        }
        entries.erase(std::remove_if(entries.begin(), entries.end(),
                                     [&e](const proj::ProjectEntry& x) { return x.name == e.name; }),
                      entries.end());
        ++rev;
        return true;
    }

    bool rename(const proj::ProjectEntry& e, const std::string& name, std::string& error) override
    {
        renameCalls += 1;
        lastRenamedTo = name;
        if (! renameOk)
        {
            error = renameErr;
            return false;
        }
        for (auto& row : entries)
            if (row.name == e.name)
                row.name = name;
        ++rev;
        return true;
    }

    bool duplicate(const proj::ProjectEntry& e, std::string& error) override
    {
        duplicateCalls += 1;
        lastDuplicatedName = e.name;
        if (! duplicateOk)
        {
            error = duplicateErr;
            return false;
        }
        auto copy = e;
        copy.name = proj::nextName(e.name);
        copy.modifiedKey += 1;
        entries.push_back(std::move(copy));
        ++rev;
        return true;
    }

    void savePackage(const std::string& name, std::function<void(bool, std::string)> done) override
    {
        pkgCalls += 1;
        lastPkgName = name;
        done(pkgOk, pkgMsg);
    }

    std::string sceneExportName() const override { return exportDefault; }

    void exportScene(const std::string& name, std::function<void(bool, std::string)> done) override
    {
        exportCalls += 1;
        lastExportName = name;
        done(exportOk, exportMsg);
    }

    std::vector<proj::ProjectEntry> scenePacks() override { return scenes; }

    void importScene(const proj::ProjectEntry& e, std::function<void(bool, std::string)> done) override
    {
        importCalls += 1;
        lastImportName = e.name;
        done(importOk, importMsg);
    }

    void cancel() override { cancelCalls += 1; }

    void poll() override
    {
        pollCalls += 1;
        if (pendingProgress)
        {
            auto prog = std::move(pendingProgress);
            pendingProgress = nullptr;
            prog(0.4f);
        }
    }

    std::uint32_t revision() const override { return rev; }
};

// --- Shared test Rig ------------------------------------------------------------------------------------------------

struct Rig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    CovParamSource params;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<gui::UiCommand> commands;
    std::function<bool(const gui::UiCommand&)> commandHook;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 1000.0;

    explicit Rig(bool fullRegistry = true, gui::TextMeasure measure = {})
    {
        if (fullRegistry)
        {
            gui::screens::registerAll(screens, bodies);
            gui::screens::registerPopups(popups);
        }
        else
        {
            gui::screens::registerHome(screens, bodies);
            gui::screens::registerProject(screens, bodies);
        }
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &params;
        cfg.measure = std::move(measure);
        cfg.commands = [this](const gui::UiCommand& c)
        {
            commands.push_back(c);
            return commandHook ? commandHook(c) : true;
        };
        cfg.views = [this](std::string_view name) -> const void*
        {
            const auto it = views.find(std::string(name));
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }

    ~Rig() { shell.reset(); }
    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;

    void frame(int count = 2)
    {
        for (int i = 0; i < count; ++i)
        {
            now += 50.0;
            dl.clear();
            shell->frame(dl, now);
        }
    }

    void press(hal::Control c, std::int16_t value = 1)
    {
        hal::ControlEvent ev{};
        ev.kind = Kind::Press;
        ev.control = c;
        ev.value = value;
        shell->dispatch(ev, now);
        frame(1);
    }

    void release(hal::Control c)
    {
        hal::ControlEvent ev{};
        ev.kind = Kind::Release;
        ev.control = c;
        shell->dispatch(ev, now);
        frame(1);
    }

    void turn(hal::Control c, int detents)
    {
        hal::ControlEvent ev{};
        ev.kind = Kind::Turn;
        ev.control = c;
        ev.value = static_cast<std::int16_t>(detents);
        shell->dispatch(ev, now);
        frame(1);
    }

    void selTurn(int detents) { turn(hal::Control::Selector, detents); }
    void selPush()
    {
        press(hal::Control::SelectorPush);
        release(hal::Control::SelectorPush);
    }
    void shiftSelPush()
    {
        press(hal::Control::Shift);
        selPush();
        release(hal::Control::Shift);
    }

    void tap(float cx, float cy)
    {
        shell->dispatch(makeCanvasTouch(cx, cy, gui::touch::kDown), now);
        shell->dispatch(makeCanvasTouch(cx, cy, gui::touch::kUp), now);
        frame(1);
    }

    bool bodyHandleRaw(std::int16_t rawX, std::int16_t rawY, std::int16_t value = gui::touch::kDown)
    {
        REQUIRE(shell->body() != nullptr);
        gui::FocusState focus{};
        gui::TextMeasure measure{};
        gui::UiContext ctx{gui::theme::palette(), measure, now, focus};
        return shell->body()->handle(makeRawTouch(rawX, rawY, value), ctx);
    }

    bool bodyHandleCanvas(float cx, float cy, std::int16_t value = gui::touch::kDown)
    {
        return bodyHandleRaw(toRaw(cx), toRaw(cy), value);
    }

    void confirmMessage(int buttonIndex)
    {
        auto* msg = dynamic_cast<gui::Message*>(shell->topPopup());
        REQUIRE(msg != nullptr);
        msg->press(buttonIndex);
        frame(1);
    }

    void finishDialog(int buttonIndex, std::string_view text = {})
    {
        auto* dlg = dynamic_cast<gui::Dialog*>(shell->topPopup());
        REQUIRE(dlg != nullptr);
        if (! text.empty())
            dlg->text(text);
        dlg->finish(buttonIndex);
        frame(1);
    }

    void chooseListItem(int itemIndex)
    {
        auto* lst = dynamic_cast<gui::ListPopup*>(shell->topPopup());
        REQUIRE(lst != nullptr);
        int guard = 0;
        while (lst->focusedItem() != itemIndex && guard++ < 20)
        {
            const int dir = lst->focusedItem() < itemIndex ? 1 : -1;
            selTurn(dir);
        }
        REQUIRE(lst->focusedItem() == itemIndex);
        lst->choose();
        frame(1);
    }
};

proj::ProjectEntry makeEntry(std::string name, std::int64_t mtime, int scenes, bool external = false,
                             std::string location = {}, bool foreign = false, bool v1 = false)
{
    proj::ProjectEntry e;
    e.name = std::move(name);
    e.modified = "18 Nov 2026";
    e.modifiedKey = mtime;
    e.scenes = scenes;
    e.external = external;
    e.location = std::move(location);
    e.path = "/projects/" + e.name;
    e.foreign = foreign;
    e.v1 = v1;
    return e;
}

std::vector<proj::ProjectEntry> makeSampleProjects()
{
    std::vector<proj::ProjectEntry> list;
    list.push_back(makeEntry("Groove_03", 1000, 4, false, "", false, false)); // current open
    list.push_back(makeEntry("Alpha_USB", 950, 2, true, "", false, false));   // external empty location -> "USB"
    list.push_back(makeEntry("Beta_Stick", 900, 3, true, "USB2", false, false));
    list.push_back(makeEntry("Foreign_Ref", 850, 6, true, "FACTORY", true, false)); // foreign read-only
    list.push_back(makeEntry("Legacy_V1", 800, 5, false, "", false, true));         // v1 badge
    for (int i = 1; i <= 9; ++i)
        list.push_back(makeEntry("Track_" + std::to_string(i), 700 - i * 10, i % 8 + 1));
    return list;
}

constexpr float kProjectCardCenterX(int i) noexcept
{
    const int col = i < 5 ? 0 : 1;
    return 104.0f + 544.0f * static_cast<float>(col) + 264.0f;
}

constexpr float kProjectCardCenterY(int i) noexcept
{
    const int row = i < 5 ? i : (i - 5);
    return 200.0f + 96.0f * static_cast<float>(row) + 42.0f;
}

constexpr float kProjectTableRowY(int visibleRow) noexcept
{
    return 228.0f + 44.0f * static_cast<float>(visibleRow) + 22.0f;
}

void installMotionSpecs(CovParamSource& p)
{
    gui::ColumnSpec rec{};
    rec.label = "MOTION REC";
    rec.kind = gui::ColumnSpec::Kind::Bool;
    rec.minValue = 0.0f;
    rec.maxValue = 1.0f;
    rec.coarseStep = 1.0f;
    rec.fineStep = 1.0f;
    p.addSpec("track.motionRec", rec);

    gui::ColumnSpec col{};
    col.label = "COLOUR";
    col.kind = gui::ColumnSpec::Kind::Integer;
    col.minValue = 0.0f;
    col.maxValue = 15.0f;
    p.addSpec("track.colour", col);

    gui::ColumnSpec cut{};
    cut.label = "CUTOFF";
    cut.kind = gui::ColumnSpec::Kind::Continuous;
    cut.minValue = 0.0f;
    cut.maxValue = 100.0f;
    cut.coarseStep = 5.0f;
    cut.fineStep = 0.5f;
    cut.lockable = true;
    p.addSpec("filter.cutoff", cut);

    gui::ColumnSpec res{};
    res.label = "RESO";
    res.kind = gui::ColumnSpec::Kind::Integer;
    res.minValue = 0.0f;
    res.maxValue = 127.0f;
    res.coarseStep = 1.0f;
    res.fineStep = 1.0f;
    res.lockable = true;
    p.addSpec("filter.reso", res);

    gui::ColumnSpec mode{};
    mode.label = "MODE";
    mode.kind = gui::ColumnSpec::Kind::Enum;
    mode.minValue = 0.0f;
    mode.maxValue = 3.0f;
    mode.coarseStep = 1.0f;
    mode.fineStep = 1.0f;
    mode.lockable = true;
    mode.format = [](const void*, float v, char* buf, int size) noexcept
    {
        static constexpr const char* kNames[] = {"LP", "HP", "BP", "NF"};
        const int idx = std::clamp(static_cast<int>(std::lround(v)), 0, 3);
        return std::snprintf(buf, static_cast<std::size_t>(size), "%s", kNames[idx]);
    };
    p.addSpec("filter.mode", mode);

    for (int i = 3; i < 7; ++i)
    {
        gui::ColumnSpec extra{};
        extra.label = i == 3 ? "DRIVE" : (i == 4 ? "PAN" : (i == 5 ? "SEND A" : "SEND B"));
        extra.kind = gui::ColumnSpec::Kind::Continuous;
        extra.minValue = 0.0f;
        extra.maxValue = 100.0f;
        extra.coarseStep = 1.0f;
        extra.fineStep = 0.25f;
        extra.lockable = true;
        p.addSpec("extra.p" + std::to_string(i), extra);
    }
}

constexpr float kMotionListPlotX0 = 264.0f;
constexpr float kMotionListPlotW = 984.0f;
constexpr float kMotionListPlotPad = 8.0f;
constexpr float kMotionListPlotY0 = 184.0f;
constexpr float kMotionListPlotH = 76.0f;

float motionListStepX(int step, int length) noexcept
{
    const float w = kMotionListPlotW - 2.0f * kMotionListPlotPad;
    return kMotionListPlotX0 + kMotionListPlotPad + w * (static_cast<float>(step) + 0.5f) / static_cast<float>(length);
}

float motionListY(float y01) noexcept
{
    return kMotionListPlotY0 + (1.0f - y01) * kMotionListPlotH;
}

} // namespace

// ====================================================================================================================
// 1. ProjectScreen.cpp (+ ProjectSource.cpp)
// ====================================================================================================================

TEST_CASE("COV3 ProjectScreen: ProjectSource helpers and unavailable fallback", "[gui][cov3][project]")
{
    CHECK(proj::nextName("Groove_03") == "Groove_04");
    CHECK(proj::nextName("Project_009") == "Project_010");
    CHECK(proj::nextName("Beat") == "Beat_2");
    CHECK(proj::nextName("Huge_1234567890") == "Huge_1234567890_2");

    Rig rig; // no "project" view installed -> UnavailableProjectSource
    auto& unavail = proj::projectSource(nullptr);
    CHECK(unavail.currentName() == "Untitled");
    CHECK_FALSE(unavail.dirty());
    CHECK_FALSE(unavail.hasFile());
    CHECK_FALSE(unavail.exists("Project_001"));
    CHECK(unavail.list(proj::ProjectSort::Modified).empty());
    CHECK_FALSE(unavail.validateName("").empty());
    CHECK(unavail.validateName("Valid").empty());
    CHECK(proj::newProjectName(unavail) == "Project_001");

    std::string err;
    CHECK_FALSE(unavail.remove({}, err));
    CHECK_FALSE(unavail.rename({}, "X", err));
    CHECK_FALSE(unavail.duplicate({}, err));
    bool okFlag = true;
    unavail.create("X", [&](bool ok, std::string) { okFlag = ok; });
    CHECK_FALSE(okFlag);
    okFlag = true;
    unavail.open({}, nullptr, [&](bool ok, std::string, std::vector<std::string>) { okFlag = ok; });
    CHECK_FALSE(okFlag);
    okFlag = true;
    unavail.save(proj::SaveTarget::Save, "X", nullptr, [&](bool ok, std::string) { okFlag = ok; });
    CHECK_FALSE(okFlag);

    std::string usbWhy;
    CHECK(unavail.usbTargets(usbWhy).empty());
    CHECK_FALSE(usbWhy.empty());
    unavail.chooseUsbTarget(0);
    unavail.savePackage("Pkg", [&](bool ok, std::string) { okFlag = ok; });
    CHECK_FALSE(okFlag);
    CHECK(unavail.sceneExportName() == "RACK 1");
    unavail.exportScene("Scn", [&](bool ok, std::string) { okFlag = ok; });
    CHECK_FALSE(okFlag);
    CHECK(unavail.scenePacks().empty());
    unavail.importScene({}, [&](bool ok, std::string) { okFlag = ok; });
    CHECK_FALSE(okFlag);
    unavail.cancel();
    unavail.poll();
    CHECK(unavail.revision() == 0);

    // Opening "project" without view renders cleanly as Untitled.
    REQUIRE(rig.shell->open("project"));
    rig.frame();
    CHECK(hasText(rig.dl, "Untitled"));
}

TEST_CASE("COV3 ProjectScreen: ProjectList navigation, createNew, save, saveAs, USB, package, render, export",
          "[gui][cov3][project][list]")
{
    FakeProjectSource src;
    proj::ProjectView view{&src};
    Rig rig;
    rig.views["project"] = &view;

    REQUIRE(rig.shell->open("project"));
    rig.frame();
    CHECK(hasText(rig.dl, "CURRENT PROJECT"));
    CHECK(hasText(rig.dl, "Groove_03"));
    CHECK_FALSE(hasTextContaining(rig.dl, "edited")); // clean project: no dirty marker

    // Dirty indicator + rotary navigation including destructive DELETE card (index 4).
    src.isDirty = true;
    rig.selTurn(4);
    CHECK(rig.shell->state().sessionMemory.project.lastRow == 4);
    CHECK(hasTextContaining(rig.dl, "edited"));
    rig.selPush(); // the destructive card still runs
    CHECK(rig.shell->current().id == "project.delete");
    REQUIRE(rig.shell->open("project"));
    rig.selTurn(100);
    CHECK(rig.shell->state().sessionMemory.project.lastRow == 8);
    rig.selTurn(-100);
    CHECK(rig.shell->state().sessionMemory.project.lastRow == 0);

    // Touch miss returns false without changing row.
    CHECK_FALSE(rig.bodyHandleCanvas(500.0f, 150.0f));
    CHECK(rig.shell->state().sessionMemory.project.lastRow == 0);

    // 1. CREATE NEW (dirty -> caution CANCEL, then caution OK -> dialog CANCEL, dialog OK fail, dialog OK success).
    rig.selPush();
    REQUIRE(rig.shell->popupDepth() == 1);
    rig.confirmMessage(0); // cancel caution
    CHECK(src.createCalls == 0);

    rig.tap(kProjectCardCenterX(0), kProjectCardCenterY(0));
    rig.confirmMessage(1); // accept caution -> opens CREATE NEW name dialog
    rig.finishDialog(0);   // cancel dialog
    CHECK(src.createCalls == 0);

    src.isDirty = false;
    src.createOk = false;
    rig.tap(kProjectCardCenterX(0), kProjectCardCenterY(0));
    rig.finishDialog(1); // error message
    CHECK(src.createCalls == 1);
    CHECK(hasText(rig.dl, "ERROR"));
    rig.confirmMessage(0);

    src.createOk = true;
    src.existingNames = {"Project_001"};
    rig.tap(kProjectCardCenterX(0), kProjectCardCenterY(0));
    rig.finishDialog(1); // succeeds -> navigates home
    CHECK(src.createCalls == 2);
    CHECK(src.lastCreatedName == "Project_002");
    CHECK(rig.shell->current().id == "home");

    // 2. SAVE (unsaved file -> name dialog, saved file -> overwrite caution, deferred progress poll).
    REQUIRE(rig.shell->open("project"));
    rig.frame();
    src.hasSavedFile = false;
    src.deferSave = true;
    rig.tap(kProjectCardCenterX(2), kProjectCardCenterY(2));
    rig.finishDialog(0);
    CHECK(src.saveCalls == 0);

    rig.tap(kProjectCardCenterX(2), kProjectCardCenterY(2));
    rig.finishDialog(1);
    CHECK(src.saveCalls == 1);
    CHECK(src.lastSaveTarget == proj::SaveTarget::Save);
    rig.frame(); // triggers src.poll() -> progress callback
    CHECK(src.pollCalls > 0);
    REQUIRE(src.pendingComplete != nullptr);
    src.saveOk = true;
    src.pendingComplete();
    src.pendingComplete = nullptr;
    rig.frame();

    src.deferSave = false;
    src.hasSavedFile = true;
    src.saveOk = false;
    rig.tap(kProjectCardCenterX(2), kProjectCardCenterY(2));
    rig.confirmMessage(0); // cancel overwrite
    CHECK(src.saveCalls == 1);
    rig.tap(kProjectCardCenterX(2), kProjectCardCenterY(2));
    rig.confirmMessage(1); // overwrite -> error
    CHECK(src.saveCalls == 2);
    CHECK(hasText(rig.dl, "ERROR"));
    rig.confirmMessage(0);

    // 3. SAVE AS (replace prompt + USB: 0 targets, 1 target with replace, 2 targets picker).
    src.saveOk = true;
    src.current = "Beat_01";
    src.existingNames = {"Beat_02"};
    rig.tap(kProjectCardCenterX(3), kProjectCardCenterY(3));
    rig.finishDialog(1); // proposes Beat_02 which exists -> REPLACE caution
    CHECK(hasTextContaining(rig.dl, "Replace"));
    rig.confirmMessage(0);
    CHECK(src.saveCalls == 2);

    rig.tap(kProjectCardCenterX(3), kProjectCardCenterY(3));
    rig.finishDialog(1);
    rig.confirmMessage(1); // confirm replace
    CHECK(src.saveCalls == 3);
    CHECK(src.lastSaveTarget == proj::SaveTarget::SaveAs);
    CHECK(src.lastSavedName == "Beat_02");

    // USB: 0 targets -> ERROR
    src.usbPlaces.clear();
    rig.tap(kProjectCardCenterX(3), kProjectCardCenterY(3));
    rig.tap(904.0f, 328.0f); // button 2 ("SAVE TO USB")
    CHECK(hasText(rig.dl, "ERROR"));
    rig.confirmMessage(0);

    // USB: 1 target -> existsAt(SaveTo) triggers REPLACE
    src.usbPlaces = {"USB_ONE"};
    src.existingUsbNames = {"Beat_02"};
    rig.tap(kProjectCardCenterX(3), kProjectCardCenterY(3));
    rig.finishDialog(2);
    CHECK(src.chosenUsbIndex == 0);
    rig.confirmMessage(1);
    CHECK(src.saveCalls == 4);
    CHECK(src.lastSaveTarget == proj::SaveTarget::SaveTo);

    // USB: 2 targets -> ListPopup "SAVE TO", choose index 1
    src.usbPlaces = {"USB_A", "USB_B"};
    src.existingUsbNames.clear();
    rig.tap(kProjectCardCenterX(3), kProjectCardCenterY(3));
    rig.finishDialog(2);
    rig.chooseListItem(1);
    CHECK(src.chosenUsbIndex == 1);
    CHECK(src.saveCalls == 5);

    // 4. SAVE AS PACKAGE (cancel, callback validation failure, success).
    rig.tap(kProjectCardCenterX(5), kProjectCardCenterY(5));
    rig.finishDialog(0);
    CHECK(src.pkgCalls == 0);

    src.allowValidChecks = 1; // valid inside Dialog ctor, fails inside ProjectList callback
    rig.tap(kProjectCardCenterX(5), kProjectCardCenterY(5));
    rig.finishDialog(1);
    CHECK(src.pkgCalls == 0);
    src.allowValidChecks = -1;

    rig.tap(kProjectCardCenterX(5), kProjectCardCenterY(5));
    rig.finishDialog(1);
    CHECK(src.pkgCalls == 1);
    CHECK(src.lastPkgName == "Beat_01");
    CHECK(rig.shell->popupDepth() == 0); // toast, not a modal popup

    // 5. EXPORT SCENE (cancel, callback validation failure, success).
    rig.tap(kProjectCardCenterX(7), kProjectCardCenterY(7));
    rig.finishDialog(0);
    CHECK(src.exportCalls == 0);

    src.allowValidChecks = 1;
    rig.tap(kProjectCardCenterX(7), kProjectCardCenterY(7));
    rig.finishDialog(1);
    CHECK(src.exportCalls == 0);
    src.allowValidChecks = -1;

    rig.tap(kProjectCardCenterX(7), kProjectCardCenterY(7));
    rig.finishDialog(1);
    CHECK(src.exportCalls == 1);
    CHECK(src.lastExportName == "SCENE 2");

    // 6. Card navigation to open / delete / importScene / renderAudio.
    rig.tap(kProjectCardCenterX(1), kProjectCardCenterY(1));
    CHECK(rig.shell->current().id == "project.open");
    REQUIRE(rig.shell->open("project"));
    rig.tap(kProjectCardCenterX(4), kProjectCardCenterY(4));
    CHECK(rig.shell->current().id == "project.delete");
    REQUIRE(rig.shell->open("project"));
    rig.tap(kProjectCardCenterX(8), kProjectCardCenterY(8));
    CHECK(rig.shell->current().id == "project.importScene");
    REQUIRE(rig.shell->open("project"));
    rig.tap(kProjectCardCenterX(6), kProjectCardCenterY(6));
    CHECK(rig.shell->current().id == "project.renderAudio");

    // Minimal registry fallback when project.renderAudio is unregistered -> toast.
    Rig minimalRig(false);
    minimalRig.views["project"] = &view;
    REQUIRE(minimalRig.shell->open("project"));
    minimalRig.frame();
    minimalRig.tap(kProjectCardCenterX(6), kProjectCardCenterY(6));
    CHECK(minimalRig.shell->current().id == "project");
    CHECK(hasTextContaining(minimalRig.dl, "not available yet"));
}

TEST_CASE("COV3 ProjectScreen: ProjectTable rendering, sorting, scrolling, touch OOB/negative-y guards, actions",
          "[gui][cov3][project][table]")
{
    FakeProjectSource src;
    proj::ProjectView view{&src};
    Rig rig(true, &fakeMeasure);
    rig.views["project"] = &view;

    // Empty lists across open, delete, importScene + push toast on empty.
    for (std::string_view id : {"project.open", "project.delete", "project.importScene"})
    {
        REQUIRE(rig.shell->open(id));
        rig.frame();
        CHECK(hasTextContaining(rig.dl, "No "));
        rig.selPush();
        CHECK(rig.shell->popupDepth() == 0);
    }

    // Populated list: own, current open, foreign read-only, external (default USB & custom), v1 badge, >10 rows.
    src.entries = makeSampleProjects();
    src.scenes = {makeEntry("Scene_A", 500, 1), makeEntry("Scene_B", 400, 2)};
    src.current = "Groove_03";
    src.isDirty = true;

    REQUIRE(rig.shell->open("project.open"));
    rig.frame();
    CHECK(hasText(rig.dl, "OPEN PROJECT"));
    CHECK(hasText(rig.dl, "Groove_03"));
    CHECK(hasTextContaining(rig.dl, "open"));
    CHECK(hasText(rig.dl, "USB"));
    CHECK(hasText(rig.dl, "USB2"));
    CHECK(hasText(rig.dl, "FACTORY"));
    CHECK(hasText(rig.dl, "Internal"));
    CHECK(hasText(rig.dl, "Foreign_Ref"));
    CHECK(hasText(rig.dl, "Legacy_V1"));
    CHECK(hasNarrowFillAt(rig.dl, 1168.0f)); // 14 rows > kVisible (10): the table's scrollbar

    // Header sort: NAME, MODIFIED, and ignored RACKS column.
    rig.tap(200.0f, 208.0f);
    CHECK(rig.shell->state().sessionMemory.project.sort == proj::ProjectSort::Name);
    CHECK(src.lastSort == proj::ProjectSort::Name);
    CHECK(hasTextContaining(rig.dl, "sorted by name"));
    rig.tap(760.0f, 208.0f);
    CHECK(rig.shell->state().sessionMemory.project.sort == proj::ProjectSort::Modified);
    CHECK(src.lastSort == proj::ProjectSort::Modified);
    rig.tap(950.0f, 208.0f);
    CHECK(rig.shell->state().sessionMemory.project.sort == proj::ProjectSort::Modified);

    // P1 regression: extreme int16_t / negative-y / OOB touches do NOT crash, select a wrong row, or open a popup.
    // (Note: ControlEvent::x/y are int16_t, so float NaN cannot be injected through ControlEvent.)
    constexpr std::int16_t kMin = std::numeric_limits<std::int16_t>::min();
    constexpr std::int16_t kMax = std::numeric_limits<std::int16_t>::max();
    CHECK_FALSE(rig.bodyHandleRaw(kMin, kMin));
    CHECK_FALSE(rig.bodyHandleRaw(static_cast<std::int16_t>(200), kMin));
    CHECK_FALSE(rig.bodyHandleRaw(static_cast<std::int16_t>(200), static_cast<std::int16_t>(-100)));
    CHECK_FALSE(rig.bodyHandleRaw(static_cast<std::int16_t>(200), static_cast<std::int16_t>(0)));
    CHECK_FALSE(rig.bodyHandleCanvas(200.0f, 150.0f));                         // above header
    CHECK_FALSE(rig.bodyHandleCanvas(200.0f, 187.0f));                         // 1 lpx above header
    CHECK_FALSE(rig.bodyHandleCanvas(200.0f, 228.0f + 10.0f * 44.0f + 10.0f)); // row >= kVisible
    CHECK_FALSE(rig.bodyHandleRaw(kMax, kMax));
    CHECK(rig.shell->popupDepth() == 0);

    // Via Shell::dispatch too (outside modal closes safely via back(), no crash).
    rig.shell->dispatch(makeRawTouch(kMin, kMin, gui::touch::kDown), rig.now);
    rig.shell->dispatch(makeRawTouch(kMin, kMin, gui::touch::kUp), rig.now);
    rig.frame();
    REQUIRE(rig.shell->open("project.open"));
    rig.frame();

    // Scrolling past kVisible (10) down and back up.
    rig.selTurn(12);
    rig.selTurn(-12);
    rig.selTurn(2); // focus row 2

    // Touch selects row 3 (Foreign_Ref) on first tap, opens confirm popup on second tap.
    rig.tap(300.0f, kProjectTableRowY(3));
    CHECK(rig.shell->popupDepth() == 0);
    rig.tap(300.0f, kProjectTableRowY(3));
    REQUIRE(rig.shell->popupDepth() == 1);
    CHECK(hasTextContaining(rig.dl, "Import Foreign_Ref"));
    CHECK(hasTextContaining(rig.dl, "Unsaved changes"));
    rig.confirmMessage(0); // cancel

    // SHIFT + push on foreign row: RENAME/DUPLICATE/DELETE disabled.
    rig.shiftSelPush();
    auto* foreignMenu = dynamic_cast<gui::ListPopup*>(rig.shell->topPopup());
    REQUIRE(foreignMenu != nullptr);
    rig.selTurn(3);
    CHECK(foreignMenu->focusedItem() == 0); // only OPEN enabled
    foreignMenu->choose();
    rig.frame();
    rig.confirmMessage(0);

    // Legacy V1 row (row 4): deferred open with poll() + error completion.
    rig.tap(300.0f, kProjectTableRowY(4));
    rig.tap(300.0f, kProjectTableRowY(4));
    CHECK(hasTextContaining(rig.dl, "saved by freesp16 v1"));
    src.deferOpen = true;
    src.openOk = false;
    rig.confirmMessage(1);
    CHECK(src.openCalls == 1);
    rig.frame(); // triggers poll() -> progress
    REQUIRE(src.pendingComplete != nullptr);
    src.pendingComplete();
    src.pendingComplete = nullptr;
    rig.frame();
    CHECK(hasText(rig.dl, "ERROR"));
    rig.confirmMessage(0);

    // Cancel path on deferred open (do NOT invoke pendingComplete after Back — Progress* was freed by Shell).
    rig.tap(300.0f, kProjectTableRowY(4));
    rig.confirmMessage(1);
    CHECK(src.openCalls == 2);
    rig.press(hal::Control::Back);
    CHECK(src.cancelCalls == 1);
    src.pendingComplete = nullptr;
    src.pendingProgress = nullptr;

    // Immediate success with 8 missing samples -> home + MISSING SAMPLES (5 names + "and 3 more" fits kMaxLines=6).
    src.deferOpen = false;
    src.openOk = true;
    src.openMissing = {"k1.wav", "k2.wav", "k3.wav", "k4.wav", "k5.wav", "k6.wav", "k7.wav", "k8.wav"};
    rig.tap(300.0f, kProjectTableRowY(4));
    rig.confirmMessage(1);
    CHECK(rig.shell->current().id == "home");
    CHECK(hasText(rig.dl, "MISSING SAMPLES"));
    CHECK(hasText(rig.dl, "k1.wav"));
    CHECK(hasText(rig.dl, "k5.wav"));
    CHECK(! hasText(rig.dl, "k6.wav"));
    CHECK(hasText(rig.dl, "and 3 more"));
    rig.confirmMessage(0);

    // Revision bump refreshes table; SHIFT + push on writable non-current row exercises RENAME / DUPLICATE / DELETE.
    REQUIRE(rig.shell->open("project.open"));
    rig.frame();
    src.entries.push_back(makeEntry("Late_Arrival", 9999, 1));
    ++src.rev;
    rig.selTurn(0); // triggers revision check -> refresh()
    rig.frame();
    CHECK(hasText(rig.dl, "Late_Arrival"));

    // Select non-current writable row 2 (Alpha_USB after Late_Arrival & Groove_03).
    rig.tap(300.0f, kProjectTableRowY(2));
    rig.shiftSelPush();
    src.renameOk = false;
    rig.chooseListItem(1); // RENAME...
    rig.finishDialog(1, "_X");
    CHECK(src.renameCalls == 1);
    CHECK(hasText(rig.dl, "ERROR"));
    rig.confirmMessage(0);

    rig.shiftSelPush();
    src.renameOk = true;
    rig.chooseListItem(1);
    rig.finishDialog(1, "_REN");
    CHECK(src.renameCalls == 2);

    rig.shiftSelPush();
    src.duplicateOk = false;
    rig.chooseListItem(2); // DUPLICATE
    CHECK(src.duplicateCalls == 1);
    CHECK(hasText(rig.dl, "ERROR"));
    rig.confirmMessage(0);

    rig.shiftSelPush();
    src.duplicateOk = true;
    rig.chooseListItem(2);
    CHECK(src.duplicateCalls == 2);

    rig.shiftSelPush();
    src.removeOk = false;
    rig.chooseListItem(3); // DELETE...
    rig.confirmMessage(1);
    CHECK(src.removeCalls == 1);
    CHECK(hasText(rig.dl, "ERROR"));
    rig.confirmMessage(0);

    // DELETE mode: foreign filtered out, current open project disabled & skipped by move/refresh.
    src.entries = {makeEntry("Groove_03", 1000, 4), makeEntry("Deletable_1", 900, 2),
                   makeEntry("Foreign_RO", 850, 1, true, "USB", true), makeEntry("Deletable_2", 800, 3)};
    src.current = "Groove_03";
    REQUIRE(rig.shell->open("project.delete"));
    rig.frame();
    CHECK(hasText(rig.dl, "DELETE PROJECT"));
    CHECK_FALSE(hasText(rig.dl, "Foreign_RO"));
    CHECK(hasText(rig.dl, "Groove_03"));
    // Initial focus must have skipped disabled row 0 (Groove_03) onto row 1 (Deletable_1).
    rig.selTurn(-1); // tries to move onto disabled row 0 -> skips back to Deletable_1
    rig.selPush();
    CHECK(hasTextContaining(rig.dl, "Deletable_1"));
    src.removeOk = true;
    rig.confirmMessage(1);
    CHECK(src.lastRemovedName == "Deletable_1");

    // Current project in the middle is skipped in both directions; single current-only row cannot be deleted.
    src.entries = {makeEntry("Before", 1000, 1), makeEntry("Groove_03", 900, 1), makeEntry("After", 800, 1)};
    ++src.rev;
    rig.selTurn(0);
    rig.selTurn(1);  // skips Groove_03 -> lands on After
    rig.selTurn(-1); // skips Groove_03 -> lands on Before
    rig.selPush();
    CHECK(hasTextContaining(rig.dl, "Before"));
    rig.confirmMessage(0);

    // Tap empty row below rows_.size() when rows_.size() < kVisible returns false.
    CHECK_FALSE(rig.bodyHandleCanvas(300.0f, kProjectTableRowY(6)));

    src.entries = {makeEntry("Groove_03", 1000, 1)};
    ++src.rev;
    rig.selTurn(0);
    rig.selPush(); // disabled -> no popup
    CHECK(rig.shell->popupDepth() == 0);

    // IMPORT RACK populated table.
    REQUIRE(rig.shell->open("project.importScene"));
    rig.frame();
    CHECK(hasText(rig.dl, "IMPORT RACK"));
    CHECK(hasText(rig.dl, "Scene_A"));
    rig.tap(300.0f, kProjectTableRowY(1));
    rig.tap(300.0f, kProjectTableRowY(1));
    CHECK(hasTextContaining(rig.dl, "Import Scene_B"));
    rig.confirmMessage(0);
    CHECK(src.importCalls == 0);
    rig.selPush();
    rig.confirmMessage(1);
    CHECK(src.importCalls == 1);
    CHECK(src.lastImportName == "Scene_B");
}

// ====================================================================================================================
// 2. MotionScreen.cpp
// ====================================================================================================================

TEST_CASE("COV3 MotionScreen: empty NO LANES state, moveFocus skipping disabled buttons, REC toggle, addParam",
          "[gui][cov3][motion][empty]")
{
    proj::MotionView mv;
    mv.length = 16;
    Rig rig;
    installMotionSpecs(rig.params);
    rig.views["motion"] = &mv;

    REQUIRE(rig.shell->open("track.motion"));
    rig.frame();
    CHECK(hasText(rig.dl, "NO LANES"));
    CHECK(hasText(rig.dl, "NO MOTION ON THIS TRACK"));
    CHECK(hasText(rig.dl, "R01 T01 MOT"));
    CHECK(hasText(rig.dl, "TRK"));
    CHECK(hasText(rig.dl, "RCK"));
    CHECK(hasText(rig.dl, "SND"));

    // Initial focus is ADD PARAM (item 0 when laneCount_ == 0). Turning down must skip disabled CLR STEP/CLEAR/CLR ALL.
    rig.selTurn(3);
    rig.commands.clear();
    rig.selPush(); // must still trigger ADD PARAM (not clearStep/clear/confirmClearAll)
    CHECK(rig.commands.empty());
    CHECK(hasTextContaining(rig.dl, "EVERY PARAMETER HAS A LANE"));

    // Turning up goes to kRecItem; push toggles track.motionRec 0 -> 1 -> 0.
    rig.selTurn(-1);
    rig.selPush();
    CHECK(rig.params.get("track.motionRec", rig.shell->state().trackScope()) == Catch::Approx(1.0f));
    CHECK(hasTextContaining(rig.dl, "REC ON"));
    rig.tap(1194.0f, 148.0f); // kRecToggle center
    CHECK(rig.params.get("track.motionRec", rig.shell->state().trackScope()) == Catch::Approx(0.0f));

    // Provide an unlocked slot so ADD PARAM opens motion.addParameter popup.
    const std::array<proj::MotionSlot, 1> slots{{{0, "filter.cutoff", "FILTER"}}};
    mv.slots = slots;
    rig.frame();
    rig.tap(666.0f, 148.0f); // ADD PARAM button center
    CHECK(rig.shell->popupDepth() == 1);
    rig.press(hal::Control::Back);

    // Touching empty canvas area below toolbar returns true inside bounds(), false outside.
    CHECK(rig.bodyHandleCanvas(400.0f, 300.0f));
    CHECK_FALSE(rig.bodyHandleCanvas(400.0f, 100.0f));
    // Drag/up without prior down return false.
    CHECK_FALSE(rig.bodyHandleCanvas(400.0f, 300.0f, gui::touch::kDrag));
    CHECK_FALSE(rig.bodyHandleCanvas(400.0f, 300.0f, gui::touch::kUp));

    // dirty() reflects playing state.
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));
    rig.shell->state().playing = true;
    CHECK(rig.shell->body()->dirty(rig.now));
}

TEST_CASE("COV3 MotionScreen: multi-slot lanes, drawAt swipe/OOB, steep ramps, zoom, strip, clear/add/track switch",
          "[gui][cov3][motion]")
{
    const std::array<proj::MotionSlot, 7> slots{{
        {0, "filter.cutoff", "FILTER"},
        {1, "filter.reso", "FILTER"},
        {2, "filter.mode", "FILTER"},
        {3, "extra.p3", "FX1"},
        {4, "extra.p4", "FX1"},
        {5, "extra.p5", "FX2"},
        {6, "extra.p6", "FX2"},
    }};
    proj::MotionView mv;
    mv.length = 16;
    mv.lanes = 0b0111111u; // 6 active lanes (> kVisibleLanes == 5, slot 6 left free for ADD PARAM)
    mv.slots = slots;
    mv.playStep = 5;

    Rig rig;
    installMotionSpecs(rig.params);
    rig.views["motion"] = &mv;
    const auto scope = rig.shell->state().trackScope();
    rig.params.set("filter.cutoff", scope, 25.0f);
    rig.params.set("filter.reso", scope, 64.0f);
    rig.params.set("filter.mode", scope, 1.0f);
    rig.commandHook = [&](const gui::UiCommand& c)
    {
        if (c.id == "motion.clearStep" && c.b == 0)
            rig.params.clearLock("filter.cutoff", scope, c.c + 1);
        return true;
    };

    REQUIRE(rig.shell->open("track.motion"));
    rig.shell->state().playing = true;
    rig.shell->state().sequenceFollow = true;
    mv.playStep = 13;
    rig.frame();
    CHECK(hasText(rig.dl, "LANE 1/6"));
    CHECK(hasText(rig.dl, "CUTOFF"));
    CHECK(hasText(rig.dl, "RESO"));
    CHECK(hasText(rig.dl, "MODE"));

    // StripOwner checks (motion.step + lane parameter).
    auto* owner = dynamic_cast<gui::StripOwner*>(rig.shell->body());
    REQUIRE(owner != nullptr);
    const auto* stepSpec = owner->stripSpec("motion.step");
    REQUIRE(stepSpec != nullptr);
    CHECK(owner->stripSpec("unknown.key") == nullptr);
    CHECK(owner->stripSteps(0, *stepSpec, false) == 16);
    CHECK(owner->stripSteps(1, *stepSpec, false) == -1);
    gui::ParamColumnModel col0{};
    col0.spec = stepSpec;
    owner->stripColumn(0, col0);
    CHECK(col0.valueText == "1 / 16");
    rig.turn(hal::Control::Knob1, 3); // cursor step 0 -> 3
    rig.turn(hal::Control::Knob2, 2); // unlocked base 25 -> 35
    float lockVal = -1.0f;
    REQUIRE(rig.params.lockOf("filter.cutoff", scope, 4, lockVal));
    CHECK(lockVal == Catch::Approx(35.0f));
    rig.press(hal::Control::Shift);
    rig.turn(hal::Control::Knob2, 2); // fine +1.0 -> 36.0
    rig.release(hal::Control::Shift);
    REQUIRE(rig.params.lockOf("filter.cutoff", scope, 4, lockVal));
    CHECK(lockVal == Catch::Approx(36.0f));

    // Flat line & steep ramp rendering (both dy < 1 and multi-column dy interpolation).
    rig.params.clearAllLocks();
    rig.params.setLock("filter.cutoff", scope, 1, 0.0f);   // min
    rig.params.setLock("filter.cutoff", scope, 2, 100.0f); // max -> steep upward ramp
    rig.params.setLock("filter.cutoff", scope, 3, 100.0f); // flat high bar
    rig.params.setLock("filter.cutoff", scope, 4, 0.0f);   // steep downward ramp
    rig.frame();
    const float sx0 = motionListStepX(0, 16);
    const float sx1 = motionListStepX(1, 16);
    const float sx2 = motionListStepX(2, 16);
    const float sx3 = motionListStepX(3, 16);
    const float sx4 = motionListStepX(4, 16);
    // Interpolated segment columns are thin fills inside the plot; dots are 8 lpx tall and flat bars are wide.
    auto segmentFills = [&](float from, float to)
    {
        int n = 0;
        for (const auto& cmd : rig.dl.commands())
        {
            if (cmd.op == gui::DrawCmd::Op::Fill && cmd.rect.x >= from - 2.0f && cmd.rect.x < to &&
                cmd.rect.y >= kMotionListPlotY0 - 4.0f &&
                cmd.rect.bottom() <= kMotionListPlotY0 + kMotionListPlotH + 4.0f && cmd.rect.w < (sx1 - sx0) * 0.8f &&
                cmd.rect.h < 8.0f)
            {
                n += 1;
            }
        }
        return n;
    };
    CHECK(segmentFills(sx0, sx1) >= 4); // steep upward ramp
    CHECK(segmentFills(sx1, sx2) == 0); // flat high bar: one wide fill
    CHECK(segmentFills(sx3, sx4) >= 4); // steep downward ramp

    // Touch lane name selects without drawing.
    rig.params.resetLockWriteCount();
    rig.tap(100.0f, 220.0f); // row 0 name area (< kPlotX 264)
    CHECK(rig.params.lockWriteCount() == 0);

    // Zero-jump on kDown: clean tap selects lane/step without writing locks.
    rig.params.clearAllLocks();
    rig.params.resetLockWriteCount();
    rig.tap(motionListStepX(5, 16), motionListY(0.75f));
    CHECK(rig.params.lockWriteCount() == 0);
    CHECK_FALSE(rig.params.lockOf("filter.cutoff", scope, 6, lockVal));

    rig.tap(motionListStepX(2, 16), 280.0f + 0.5f * 76.0f); // lane 1 midpoint
    CHECK(rig.params.lockWriteCount() == 0);
    CHECK_FALSE(rig.params.lockOf("filter.reso", scope, 3, lockVal));

    // Relative drag (>= 10 lpx) on lane 0 (Continuous) and lane 1 (Integer rounding).
    rig.shell->dispatch(makeCanvasTouch(motionListStepX(5, 16), motionListY(0.25f), gui::touch::kDown), rig.now);
    CHECK_FALSE(rig.params.lockOf("filter.cutoff", scope, 6, lockVal));
    rig.shell->dispatch(makeCanvasTouch(motionListStepX(5, 16), motionListY(0.75f), gui::touch::kDrag), rig.now);
    rig.shell->dispatch(makeCanvasTouch(motionListStepX(5, 16), motionListY(0.75f), gui::touch::kUp), rig.now);
    REQUIRE(rig.params.lockOf("filter.cutoff", scope, 6, lockVal));
    CHECK(lockVal == Catch::Approx(75.0f).margin(3.0f));

    rig.shell->dispatch(makeCanvasTouch(motionListStepX(2, 16), 280.0f + 0.5f * 76.0f, gui::touch::kDown), rig.now);
    CHECK_FALSE(rig.params.lockOf("filter.reso", scope, 3, lockVal));
    rig.shell->dispatch(makeCanvasTouch(motionListStepX(2, 16), 280.0f + 0.25f * 76.0f, gui::touch::kDrag), rig.now);
    rig.shell->dispatch(makeCanvasTouch(motionListStepX(2, 16), 280.0f + 0.25f * 76.0f, gui::touch::kUp), rig.now);
    REQUIRE(rig.params.lockOf("filter.reso", scope, 3, lockVal));
    CHECK(lockVal == Catch::Approx(std::round(lockVal)));

    // SHIFT + multi-step drag swipe right (step 1 -> step 11, y01 0.05 -> 0.95) verifies brush interpolation.
    rig.params.clearAllLocksForKey("filter.cutoff");
    rig.press(hal::Control::Shift);
    rig.shell->dispatch(makeCanvasTouch(motionListStepX(1, 16), motionListY(0.05f), gui::touch::kDown), rig.now);
    rig.shell->dispatch(makeCanvasTouch(motionListStepX(11, 16), motionListY(0.95f), gui::touch::kDrag), rig.now);
    float prev = -1.0f;
    for (int s = 2; s <= 12; ++s)
    {
        float v = -1.0f;
        REQUIRE(rig.params.lockOf("filter.cutoff", scope, s, v));
        CHECK(v >= prev);
        prev = v;
    }
    // Continue swiping left (step 11 -> step 4, y01 0.95 -> 0.10) verifies reverse interpolation.
    rig.shell->dispatch(makeCanvasTouch(motionListStepX(4, 16), motionListY(0.10f), gui::touch::kDrag), rig.now);
    float high = -1.0f;
    float low = -1.0f;
    REQUIRE(rig.params.lockOf("filter.cutoff", scope, 11, high));
    REQUIRE(rig.params.lockOf("filter.cutoff", scope, 5, low));
    CHECK(high > low);
    rig.release(hal::Control::Shift);

    // P1 regression: extreme int16_t / negative-y / OOB drag coords must not crash, UB, or write outside 1..length.
    // (Note: ControlEvent::x/y are int16_t, so float NaN cannot be injected through ControlEvent.)
    constexpr std::int16_t kMin = std::numeric_limits<std::int16_t>::min();
    constexpr std::int16_t kMax = std::numeric_limits<std::int16_t>::max();
    CHECK(rig.bodyHandleRaw(kMin, kMin, gui::touch::kDrag));
    CHECK(rig.bodyHandleRaw(kMax, static_cast<std::int16_t>(-500), gui::touch::kDrag));
    CHECK(rig.bodyHandleRaw(toRaw(500.0f), kMax, gui::touch::kDrag));
    CHECK(rig.bodyHandleRaw(toRaw(500.0f), toRaw(220.0f), gui::touch::kUp));
    CHECK_FALSE(rig.bodyHandleRaw(kMin, kMin, gui::touch::kDown));
    CHECK_FALSE(rig.bodyHandleRaw(kMax, kMax, gui::touch::kDown));
    CHECK_FALSE(rig.params.lockOf("filter.cutoff", scope, 0, lockVal));
    CHECK_FALSE(rig.params.lockOf("filter.cutoff", scope, 17, lockVal));

    // Lane prev / next buttons wrap around 0..5.
    rig.tap(568.0f, 148.0f); // next (kLaneNext center)
    CHECK(hasText(rig.dl, "LANE 2/6"));
    rig.tap(404.0f, 148.0f); // prev (kLanePrev center)
    CHECK(hasText(rig.dl, "LANE 1/6"));
    rig.tap(404.0f, 148.0f); // wrap to 6/6
    CHECK(hasText(rig.dl, "LANE 6/6"));

    // Scroll focus across all lanes and toolbar buttons; test CLR STEP, CLEAR, CLR ALL commands.
    rig.selTurn(-10);
    rig.selTurn(8); // past lanes onto buttons (ADD PARAM = 6, CLR STEP = 7, CLEAR = 8, CLR ALL = 9)
    rig.commands.clear();
    rig.tap(808.0f, 148.0f);  // CLR STEP center
    rig.tap(936.0f, 148.0f);  // CLEAR center
    rig.tap(1058.0f, 148.0f); // CLR ALL center
    REQUIRE(rig.commands.size() == 3);
    CHECK(rig.commands[0].id == "motion.clearStep");
    CHECK(rig.commands[1].id == "motion.clear");
    CHECK(rig.commands[2].id == "motion.confirmClearAll");

    // ADD PARAMETER newly added bit jumps focus to new lane 6.
    mv.added = std::uint64_t{1} << 6;
    rig.frame();
    CHECK(hasText(rig.dl, "LANE 7/7"));

    // All slots now have lanes -> ADD PARAM toasts "EVERY PARAMETER HAS A LANE".
    rig.tap(666.0f, 148.0f); // ADD PARAM center
    CHECK(hasTextContaining(rig.dl, "EVERY PARAMETER"));

    // Zoom mode: enter with SelectorPush on lane 0, verify length 64 beat numbers & steep ramp.
    mv.length = 64;
    mv.playStep = 21;
    rig.selTurn(-10); // kRecItem (-1)
    rig.selTurn(1);   // lane 0
    rig.selPush();    // enters zoom mode on lane 0
    rig.frame();
    CHECK(hasText(rig.dl, "BACK: ALL PARAMETERS"));
    CHECK(hasText(rig.dl, "1"));
    CHECK(hasText(rig.dl, "5"));
    CHECK(hasText(rig.dl, "61"));

    // Physical Bar3 switches shownBar and cursor (disable sequenceFollow so playStep does not pull it back).
    rig.shell->state().sequenceFollow = false;
    rig.press(hal::Control::Bar3);
    CHECK(rig.shell->state().shownBar == 2);

    // Rotary moves cursor in zoom; push toggles point on/off.
    gui::ParamColumnModel zoomCol{};
    zoomCol.spec = owner->stripSpec("motion.step");
    rig.selTurn(-1000); // the cursor clamps to step 0
    owner->stripColumn(0, zoomCol);
    CHECK(zoomCol.valueText == "1 / 64");
    rig.selTurn(2);
    owner->stripColumn(0, zoomCol);
    CHECK(zoomCol.valueText == "3 / 64");
    rig.commands.clear();
    rig.params.clearAllLocksForKey("filter.cutoff");
    rig.selPush(); // unlocked -> write lock
    CHECK(rig.commands.empty());
    rig.selPush(); // locked -> motion.clearStep (commandHook clears lock)
    REQUIRE(rig.commands.size() == 1);
    CHECK(rig.commands[0].id == "motion.clearStep");

    // Zoom draw drag + inside-bounds-outside-zoomRect check.
    rig.shell->dispatch(makeCanvasTouch(300.0f, 400.0f, gui::touch::kDown), rig.now);
    rig.shell->dispatch(makeCanvasTouch(700.0f, 260.0f, gui::touch::kDrag), rig.now);
    rig.shell->dispatch(makeCanvasTouch(700.0f, 260.0f, gui::touch::kUp), rig.now);
    rig.frame();
    CHECK(rig.bodyHandleCanvas(300.0f, 170.0f, gui::touch::kDown)); // inside bounds, outside kZoomRect

    // BACK exits zoom via LeaveGuard without leaving track.motion.
    rig.press(hal::Control::Back);
    CHECK(rig.shell->current().id == "track.motion");
    CHECK_FALSE(hasText(rig.dl, "BACK: ALL PARAMETERS"));

    // Re-enter zoom and drop zoomed lane bit -> zoom exits cleanly; track switch resets top/fresh/zoom.
    rig.selPush();
    CHECK(hasText(rig.dl, "BACK: ALL PARAMETERS"));
    mv.lanes &= ~std::uint64_t{1};
    rig.frame();
    CHECK_FALSE(hasText(rig.dl, "BACK: ALL PARAMETERS"));

    mv.lanes |= std::uint64_t{1};
    rig.frame();
    rig.selTurn(-10);
    rig.selTurn(1);
    rig.selPush();
    rig.shell->selectTrack(3);
    rig.frame();
    CHECK(hasText(rig.dl, "R01 T03 MOT"));
    CHECK_FALSE(hasText(rig.dl, "BACK: ALL PARAMETERS"));

    // Home leaves even when zoomed (mayLeave("home") == true).
    rig.selPush();
    rig.press(hal::Control::Home);
    CHECK(rig.shell->current().id == "home");
}

// ====================================================================================================================
// 3. ControllerPages.cpp
// ====================================================================================================================

TEST_CASE("COV3 ControllerPages: empty view, multi-port nav/header skip, touch OOB/negative-y, value clamping",
          "[gui][cov3][controllers]")
{
    Rig rig;

    // 1. Null view -> "0 connected", "No MIDI input ports".
    REQUIRE(rig.shell->open("utility.controllers"));
    rig.frame();
    CHECK(hasText(rig.dl, "CONTROLLERS"));
    CHECK(hasText(rig.dl, "0 connected"));
    CHECK(hasText(rig.dl, "No MIDI input ports"));
    CHECK(rig.shell->body()->dirty(rig.now));

    // 2. Populated multi-port view (3 ports covering Auto/Controller/Instrument, curve clamp, velocity test).
    ctrl::ControllersView cv;
    cv.connected = 2;
    cv.selectedPort = 0;
    cv.profiles = {"APC Mini", "Launchpad"};
    cv.logicalControls = {"pad.1", "play"};

    ctrl::ControllerPort p0;
    p0.name = "SP16 PadBox";
    p0.connected = true;
    p0.controller = true;
    p0.role = ctrl::ControllerPort::Role::Auto;
    p0.profileName = "AutoPad";
    p0.profileAuto = true;
    p0.curve = 7; // FIXED (max)
    p0.threshold = 16;
    p0.sensitivity = 1;
    p0.fixedVelocity = 127;
    p0.lastVelocity = 96;
    p0.trim[0] = 20;
    p0.trim[15] = -20;

    ctrl::ControllerPort p1;
    p1.name = "Synth Keys";
    p1.connected = false;
    p1.controller = false;
    p1.role = ctrl::ControllerPort::Role::Controller;
    p1.profileName = "CustomKeys";
    p1.profileAuto = false;
    p1.curve = 99; // out of range -> clamped on render
    p1.threshold = 1;
    p1.sensitivity = 16;
    p1.fixedVelocity = 1;
    p1.lastVelocity = 0;

    ctrl::ControllerPort p2;
    p2.name = "Drum Box";
    p2.connected = true;
    p2.controller = false;
    p2.role = ctrl::ControllerPort::Role::Instrument;
    p2.profileName = "DrumMap";
    p2.profileAuto = true;
    p2.curve = 0;

    cv.ports = {p0, p1, p2};
    rig.views[std::string(ctrl::kControllersView)] = &cv;
    rig.frame();
    CHECK(hasText(rig.dl, "2 connected"));
    CHECK(hasText(rig.dl, "SP16 PadBox"));
    CHECK(hasText(rig.dl, "AUTO (CONTROLLER)"));
    CHECK(hasText(rig.dl, "AutoPad (AUTO)"));
    CHECK(hasText(rig.dl, "FIXED"));
    CHECK(hasText(rig.dl, "96"));
    CHECK(hasListScrollbar(rig.dl)); // 3 ports = 30 rows > kVisible (9)

    // P1 regression: negative-y, OOB, extreme int16_t, and header-row touch guards.
    // (Note: ControlEvent::x/y are int16_t, so float NaN cannot be injected through ControlEvent.)
    constexpr std::int16_t kMin = std::numeric_limits<std::int16_t>::min();
    constexpr std::int16_t kMax = std::numeric_limits<std::int16_t>::max();
    CHECK_FALSE(rig.bodyHandleRaw(kMin, kMin));
    CHECK_FALSE(rig.bodyHandleRaw(static_cast<std::int16_t>(400), kMin));
    CHECK_FALSE(rig.bodyHandleRaw(static_cast<std::int16_t>(400), static_cast<std::int16_t>(-50)));
    CHECK_FALSE(rig.bodyHandleRaw(static_cast<std::int16_t>(400), static_cast<std::int16_t>(0)));
    CHECK_FALSE(rig.bodyHandleCanvas(400.0f, 199.0f)); // above kListY (200)
    CHECK_FALSE(rig.bodyHandleCanvas(400.0f, 220.0f)); // row 0 is header
    CHECK_FALSE(rig.bodyHandleRaw(static_cast<std::int16_t>(400), kMax));
    CHECK(rig.commands.empty());

    // Initial focus skipped header row 0 onto ROLE (row 1). Push cycles role Auto -> Controller.
    rig.selPush();
    REQUIRE(rig.commands.size() == 1);
    CHECK(rig.commands[0].id == "controllers.setRole");
    CHECK(rig.commands[0].a == 0);
    CHECK(rig.commands[0].b == static_cast<int>(ctrl::ControllerPort::Role::Controller));

    // PROFILE (row 2) dispatches selectPort and opens popup.
    rig.selTurn(1);
    rig.commands.clear();
    rig.selPush();
    REQUIRE_FALSE(rig.commands.empty());
    CHECK(rig.commands[0].id == "controllers.selectPort");
    CHECK(rig.shell->popupDepth() == 1);
    rig.press(hal::Control::Back);

    // Edit PAD CURVE (row 3): clamped at max 7, steps down cleanly.
    rig.selTurn(1);
    rig.commands.clear();
    rig.selPush(); // enter edit
    rig.selTurn(5);
    REQUIRE(rig.commands.size() == 1);
    CHECK(rig.commands[0].id == "controllers.setCurve");
    CHECK(rig.commands[0].b == 7);
    rig.selTurn(-2);
    REQUIRE(rig.commands.size() == 2);
    CHECK(rig.commands[1].b == 5);
    cv.ports[0].curve = 0;
    rig.selTurn(-5);
    REQUIRE(rig.commands.size() == 3);
    CHECK(rig.commands[2].b == 0);
    rig.selPush(); // leave edit

    // Edit PAD THRESHOLD (row 4): clamped at 16 and at 1.
    rig.selTurn(1);
    rig.commands.clear();
    rig.selPush();
    rig.selTurn(10);
    REQUIRE(rig.commands.size() == 1);
    CHECK(rig.commands[0].id == "controllers.setThreshold");
    CHECK(rig.commands[0].b == 16);
    cv.ports[0].threshold = 1;
    rig.selTurn(-5);
    REQUIRE(rig.commands.size() == 2);
    CHECK(rig.commands[1].b == 1);
    rig.selPush();

    // Edit PAD SENSITIVITY (row 5): clamped at 1 and at 16.
    rig.selTurn(1);
    rig.commands.clear();
    rig.selPush();
    rig.selTurn(-10);
    REQUIRE(rig.commands.size() == 1);
    CHECK(rig.commands[0].id == "controllers.setSensitivity");
    CHECK(rig.commands[0].b == 1);
    cv.ports[0].sensitivity = 16;
    rig.selTurn(10);
    REQUIRE(rig.commands.size() == 2);
    CHECK(rig.commands[1].b == 16);
    rig.selPush();

    // Edit FIXED VELOCITY (row 6): clamped at 127 and at 1.
    rig.selTurn(1);
    rig.commands.clear();
    rig.selPush();
    rig.selTurn(10);
    REQUIRE(rig.commands.size() == 1);
    CHECK(rig.commands[0].id == "controllers.setFixedVelocity");
    CHECK(rig.commands[0].b == 127);
    cv.ports[0].fixedVelocity = 1;
    rig.selTurn(-10);
    REQUIRE(rig.commands.size() == 2);
    CHECK(rig.commands[1].b == 1);
    rig.selPush();

    // Scroll down past port 0 MIDI LEARN (row 9) -> skips port 1 header (row 10) -> port 1 ROLE (row 11).
    rig.selTurn(4);
    rig.commands.clear();
    rig.selPush();
    REQUIRE(rig.commands.size() == 1);
    CHECK(rig.commands[0].id == "controllers.setRole");
    CHECK(rig.commands[0].a == 1);
    CHECK(rig.commands[0].b == static_cast<int>(ctrl::ControllerPort::Role::Instrument));

    // Port 1 is on screen now: disconnected header, non-auto profile, and curve 99 clamped to the FIXED label.
    CHECK(hasText(rig.dl, "Synth Keys  (not connected)"));
    CHECK(hasText(rig.dl, "CustomKeys"));
    rig.selTurn(2); // port 1 PAD CURVE (row 13)
    CHECK(hasText(rig.dl, "FIXED"));

    // Port 2 ROLE (Instrument -> Auto) via scroll (7 non-header steps from port 1 PAD CURVE: 14..19, 21).
    rig.selTurn(7);
    rig.commands.clear();
    rig.selPush();
    REQUIRE(rig.commands.size() == 1);
    CHECK(rig.commands[0].id == "controllers.setRole");
    CHECK(rig.commands[0].a == 2);
    CHECK(rig.commands[0].b == static_cast<int>(ctrl::ControllerPort::Role::Auto));

    // Return to top (first_ == 0, focus_ == 1 ROLE); ExtClear activates with shift=true; touch focuses then edits.
    rig.selTurn(-30);
    rig.commands.clear();
    rig.press(hal::Control::ExtClear);
    REQUIRE(rig.commands.size() == 1);
    CHECK(rig.commands[0].id == "controllers.setRole");
    rig.tap(400.0f, 200.0f + 44.0f * 3.0f + 22.0f); // focus row 3 (PAD CURVE; first_ == 0)
    rig.tap(400.0f, 200.0f + 44.0f * 3.0f + 22.0f); // enter edit on row 3
    rig.selTurn(-1);
    CHECK(rig.commands.back().id == "controllers.setCurve");
}

TEST_CASE("COV3 ControllerPages: PAD TRIM, MIDI LEARN (refused/waiting/captured/cancel), and KEYBOARD MAP",
          "[gui][cov3][controllers][subpages]")
{
    ctrl::ControllersView cv;
    cv.connected = 1;
    cv.learnPort = "SP16 PadBox";
    cv.logicalControls = {"pad.1", "play"};
    ctrl::ControllerPort pt;
    pt.name = "SP16 PadBox";
    pt.connected = true;
    pt.controller = true;
    pt.trim[0] = 20;
    pt.trim[15] = -20;
    cv.ports = {pt};

    bool allowStartLearn = false;
    Rig rig;
    rig.commandHook = [&](const gui::UiCommand& c)
    {
        if (c.id == "controllers.startLearn")
            return allowStartLearn;
        return true;
    };
    rig.views[std::string(ctrl::kControllersView)] = &cv;

    REQUIRE(rig.shell->open("utility.controllers"));
    rig.frame();

    // 1. PAD TRIM sub-page: enter, edit PAD 1 (+20 clamp) and PAD 16 (-20 clamp), return.
    rig.selTurn(7); // row 8 = PAD TRIM
    rig.selPush();
    rig.frame();
    CHECK(hasTextContaining(rig.dl, "PAD TRIM"));
    CHECK(hasText(rig.dl, "PAD 1"));
    rig.commands.clear();
    rig.selPush(); // enter edit on PAD 1 (focus_ == 1)
    rig.selTurn(5);
    REQUIRE(rig.commands.size() == 1);
    CHECK(rig.commands[0].id == "controllers.setTrim");
    CHECK(rig.commands[0].b == 0);
    CHECK(rig.commands[0].c == 20);
    rig.selPush(); // leave edit

    rig.selTurn(15); // PAD 16
    rig.commands.clear();
    rig.selPush();
    rig.selTurn(-5);
    REQUIRE(rig.commands.size() == 1);
    CHECK(rig.commands[0].id == "controllers.setTrim");
    CHECK(rig.commands[0].b == 15);
    CHECK(rig.commands[0].c == -20);
    rig.selPush();

    rig.selTurn(-20); // row 0 = ‹ CONTROLLERS
    rig.selPush();
    rig.frame();
    CHECK(hasText(rig.dl, "1 connected"));

    // 2. MIDI LEARN: refused startLearn keeps Mode::List.
    rig.selTurn(8); // row 9 = MIDI LEARN
    rig.selPush();
    rig.frame();
    CHECK_FALSE(hasTextContaining(rig.dl, "Move a control"));

    // Accepted startLearn enters Mode::Learn (Waiting -> Captured empty -> Captured text -> learnControl popup).
    allowStartLearn = true;
    cv.learn = ctrl::ControllersView::Learn::Waiting;
    rig.selPush();
    rig.frame();
    CHECK(hasText(rig.dl, "Move a control\xE2\x80\xA6"));

    cv.learn = ctrl::ControllersView::Learn::Captured;
    cv.learnedText.clear();
    rig.frame();
    CHECK(hasText(rig.dl, "\xE2\x80\x94"));
    CHECK(hasText(rig.dl, "push to choose"));

    cv.learn = ctrl::ControllersView::Learn::Idle;
    rig.frame();
    cv.learn = ctrl::ControllersView::Learn::Captured;
    cv.learnedText = "CC 74  CH 1";
    rig.frame();
    CHECK(hasText(rig.dl, "CC 74  CH 1"));
    // Captured auto-moved focus to row 2 (LOGICAL CONTROL).
    rig.selPush();
    CHECK(rig.shell->popupDepth() == 1);
    rig.press(hal::Control::Back);

    // Return via ‹ CONTROLLERS sends controllers.cancelLearn.
    rig.commands.clear();
    rig.selTurn(-2);
    rig.selPush();
    REQUIRE_FALSE(rig.commands.empty());
    CHECK(rig.commands[0].id == "controllers.cancelLearn");

    // Destructor while still in Mode::Learn also emits controllers.cancelLearn.
    rig.selTurn(9);
    rig.selPush();
    rig.commands.clear();
    rig.shell->home();
    rig.frame();
    CHECK(std::any_of(rig.commands.begin(), rig.commands.end(),
                      [](const gui::UiCommand& c) { return c.id == "controllers.cancelLearn"; }));

    // 3. KEYBOARD MAP: null view, populated 12-row list + scrollbar, capture, reset (SHIFT & ExtClear), cancel on exit.
    REQUIRE(rig.shell->open("utility.keyboardMap"));
    rig.frame();
    CHECK(hasText(rig.dl, "KEYBOARD MAP"));
    CHECK(hasText(rig.dl, "0 changed"));

    std::vector<std::string> controlNames;
    controlNames.reserve(12);
    for (int i = 0; i < 12; ++i)
        controlNames.push_back("pad." + std::to_string(i + 1));

    ctrl::KeyboardMapView km;
    km.changed = 2;
    km.capturing = 1;
    for (int i = 0; i < 12; ++i)
    {
        ctrl::KeyboardMapView::Row row;
        row.control = controlNames[static_cast<std::size_t>(i)];
        row.key = "K" + std::to_string(i + 1);
        km.rows.push_back(std::move(row));
    }

    rig.views[std::string(ctrl::kKeyboardMapView)] = &km;
    rig.frame();
    CHECK(hasText(rig.dl, "2 changed"));
    CHECK(hasText(rig.dl, "Press a key\xE2\x80\xA6"));
    CHECK(hasListScrollbar(rig.dl)); // 12 rows > kVisible (9)

    // Negative-y / OOB touch guards.
    CHECK_FALSE(rig.bodyHandleCanvas(400.0f, -10.0f));
    CHECK_FALSE(rig.bodyHandleCanvas(400.0f, 199.0f));
    CHECK_FALSE(rig.bodyHandleCanvas(400.0f, 200.0f + 44.0f * 20.0f));

    rig.commands.clear();
    rig.selPush(); // capture row 0
    REQUIRE(rig.commands.size() == 1);
    CHECK(rig.commands[0].id == "keyboard.capture");
    CHECK(rig.commands[0].a == 0);

    rig.commands.clear();
    rig.shiftSelPush(); // reset row 0
    REQUIRE(rig.commands.size() == 1);
    CHECK(rig.commands[0].id == "keyboard.reset");
    CHECK(rig.commands[0].a == 0);

    rig.selTurn(2);
    rig.commands.clear();
    rig.press(hal::Control::ExtClear); // reset row 2
    REQUIRE(rig.commands.size() == 1);
    CHECK(rig.commands[0].id == "keyboard.reset");
    CHECK(rig.commands[0].a == 2);

    // Destructor while capturing >= 0 dispatches keyboard.cancel.
    rig.commands.clear();
    rig.shell->home();
    rig.frame();
    CHECK(std::any_of(rig.commands.begin(), rig.commands.end(),
                      [](const gui::UiCommand& c) { return c.id == "keyboard.cancel"; }));
}

// Regression: ProjectScreen.cpp caps MISSING SAMPLES at kMissingMaxLines = 6 (5 names + "and N more" when > 6).
TEST_CASE("COV3: ProjectTable MISSING SAMPLES shows 5 names and 'and 3 more' overflow summary", "[gui][cov3][project]")
{
    FakeProjectSource src;
    src.entries = {makeEntry("Legacy_V1", 800, 1, false, "", false, true)};
    src.current = "Groove_03";
    src.openOk = true;
    src.openMissing = {"k1.wav", "k2.wav", "k3.wav", "k4.wav", "k5.wav", "k6.wav", "k7.wav", "k8.wav"};
    proj::ProjectView view{&src};
    Rig rig(true, &fakeMeasure);
    rig.views["project"] = &view;

    REQUIRE(rig.shell->open("project.open"));
    rig.frame();
    rig.tap(300.0f, kProjectTableRowY(0));
    rig.tap(300.0f, kProjectTableRowY(0));
    rig.confirmMessage(1);
    CHECK(rig.shell->current().id == "home");
    CHECK(hasText(rig.dl, "MISSING SAMPLES"));
    CHECK(hasText(rig.dl, "k5.wav"));
    CHECK(! hasText(rig.dl, "k6.wav"));
    CHECK(hasText(rig.dl, "and 3 more"));
}
