// PR-F1 forensic: UiSessionMemory instance isolation, typed navigation, typed MeterBusId.
#include "gui/core/ScreenHost.h"
#include "gui/core/Shell.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "params/Ids.h"

#include <catch_amalgamated.hpp>

#include <map>
#include <memory>
#include <string>
#include <utility>

namespace
{
class SimpleParamSource final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view) const override { return nullptr; }
    float get(std::string_view, std::uint16_t) const override { return 0.0f; }
    void set(std::string_view, std::uint16_t, float) override {}
};
} // namespace

TEST_CASE("pr_f1: UiSessionMemory instances do not share state", "[pr_f1][gui][session]")
{
    gui::UiState a;
    gui::UiState b;

    // Defaults on B before mutation.
    REQUIRE(b.sessionMemory.sceneManager.tab == 0);
    REQUIRE(b.sessionMemory.arrangerFocus == 0);
    REQUIRE(b.sessionMemory.effects.busPage == gui::screens::FxSlot::Send);
    REQUIRE_FALSE(b.sessionMemory.effects.sendB);
    REQUIRE(b.sessionMemory.project.lastRow == 0);
    REQUIRE(b.sessionMemory.render.mix == 1);
    REQUIRE(b.sessionMemory.settingsHub.empty());
    REQUIRE(b.sessionMemory.settingsBody.empty());

    // Mutate A extensively.
    a.sessionMemory.sceneManager.tab = 7;
    a.sessionMemory.sceneManager.includeSequence = false;
    a.sessionMemory.sceneManager.clip.kind = gui::UiSessionMemory::Clipboard::Kind::Track;
    a.sessionMemory.sceneManager.clip.scene = 3;
    a.sessionMemory.sceneManager.clip.pattern = 4;
    a.sessionMemory.sceneManager.clip.track = 5;
    a.sessionMemory.sceneManager.clip.trackMask = 0xABCD;
    a.sessionMemory.sceneManager.clip.firstStep = 2;
    a.sessionMemory.sceneManager.clip.steps = 8;
    a.sessionMemory.sceneManager.clip.withSequence = true;

    a.sessionMemory.arrangerFocus = 42;

    a.sessionMemory.effects.busPage = gui::screens::FxSlot::Master;
    a.sessionMemory.effects.sendB = true;

    a.sessionMemory.project.lastRow = 99;
    a.sessionMemory.project.sort = gui::screens::ProjectSort::Name;

    a.sessionMemory.render.mix = 2;
    a.sessionMemory.render.racks = 0x1234;
    a.sessionMemory.render.tracks = 0x5678;
    a.sessionMemory.render.layer = 1;
    a.sessionMemory.render.mode = 3;
    a.sessionMemory.render.destination = 4;
    a.sessionMemory.render.focus = 5;

    void* key = reinterpret_cast<void*>(0x1000);
    a.sessionMemory.settingsHub[key] = 123;
    a.sessionMemory.settingsBody[{key, std::string("body")}] = 456;

    // B remains untouched.
    REQUIRE(b.sessionMemory.sceneManager.tab == 0);
    REQUIRE(b.sessionMemory.sceneManager.includeSequence);
    REQUIRE(b.sessionMemory.sceneManager.clip.kind == gui::UiSessionMemory::Clipboard::Kind::None);
    REQUIRE(b.sessionMemory.sceneManager.clip.scene == 0);
    REQUIRE(b.sessionMemory.sceneManager.clip.pattern == 0);
    REQUIRE(b.sessionMemory.sceneManager.clip.track == 0);
    REQUIRE(b.sessionMemory.sceneManager.clip.trackMask == 0);
    REQUIRE(b.sessionMemory.sceneManager.clip.firstStep == 0);
    REQUIRE(b.sessionMemory.sceneManager.clip.steps == 0);
    REQUIRE_FALSE(b.sessionMemory.sceneManager.clip.withSequence);

    REQUIRE(b.sessionMemory.arrangerFocus == 0);

    REQUIRE(b.sessionMemory.effects.busPage == gui::screens::FxSlot::Send);
    REQUIRE_FALSE(b.sessionMemory.effects.sendB);

    REQUIRE(b.sessionMemory.project.lastRow == 0);
    // default sort is Modified; compare enum
    REQUIRE(b.sessionMemory.project.sort == gui::screens::ProjectSort::Modified);

    REQUIRE(b.sessionMemory.render.mix == 1);
    REQUIRE(b.sessionMemory.render.racks == 0);
    REQUIRE(b.sessionMemory.render.tracks == 0);
    REQUIRE(b.sessionMemory.render.layer == 0);
    REQUIRE(b.sessionMemory.render.mode == 0);
    REQUIRE(b.sessionMemory.render.destination == 0);
    REQUIRE(b.sessionMemory.render.focus == 0);

    REQUIRE(b.sessionMemory.settingsHub.empty());
    REQUIRE(b.sessionMemory.settingsBody.empty());

    // A retains its mutations (sanity).
    REQUIRE(a.sessionMemory.arrangerFocus == 42);
    REQUIRE(a.sessionMemory.settingsHub.size() == 1);
    REQUIRE(a.sessionMemory.settingsBody.size() == 1);
}

TEST_CASE("pr_f1: ScreenHost::open(RouteId) opens exact screen and matches string overload", "[pr_f1][gui][nav][typed]")
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    SimpleParamSource values;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    gui::Shell shellA([&] {
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        return cfg;
    }());
    gui::Shell shellB([&] {
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        return cfg;
    }());

    gui::ScreenHost* host = &shellA;
    const params::RouteId ids[] = {
        params::RouteId::Arranger,
        params::RouteId::SceneManager,
        params::RouteId::Mixer,
        params::RouteId::Project,
        params::RouteId::Utility,
    };
    for (const params::RouteId id : ids)
    {
        INFO(params::routeName(id));
        const bool typedResult = host->open(id);
        const bool strResult = shellB.open(params::routeName(id));

        REQUIRE(typedResult);
        REQUIRE(strResult);
        REQUIRE(typedResult == strResult);
        REQUIRE(shellA.current().id == params::routeName(id));
        REQUIRE(shellB.current().id == params::routeName(id));
        REQUIRE(shellA.current().id == shellB.current().id);
    }
}

TEST_CASE("pr_f1: ScreenSpec::meter is typed MeterBusId for Arranger and TrackSetting", "[pr_f1][gui][nav][meter]")
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);

    const gui::ScreenSpec* arranger = screens.find("arranger");
    REQUIRE(arranger != nullptr);
    CHECK(arranger->meter == params::MeterBusId::Master);

    const gui::ScreenSpec* trackSetting = screens.find("trackSetting");
    REQUIRE(trackSetting != nullptr);
    CHECK(trackSetting->meter == params::MeterBusId::Master);
}
