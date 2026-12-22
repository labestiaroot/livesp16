// PR-B1B Pass 2 QA: LFO PULSE12 reachability and BL-09 MixerScreen popup lifetime safety.
#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/render/DrawList.h"
#include "gui/render/Renderer.h"
#include "gui/screens/Screens.h"
#include "gui/screens/mixer/Afs.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/LfoGraph.h"
#include "params/Params.h"
#include "unit/gui/RenderFixtures.h"

#include <catch_amalgamated.hpp>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
using namespace gui;

struct MixerParamSource final : gui::ParamSource
{
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (key.rfind("afs.", 0) == 0)
            return gui::screens::afsColumn(key);
        if (const auto* c = gui::columns::find(key))
            return c;
        return nullptr;
    }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        const auto sc =
            (params::find(key) != nullptr && params::find(key)->scope == params::ParamScope::Project) ? 0u : scope;
        const auto it = vals_.find({std::string(key), sc});
        if (it != vals_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        if (key.rfind("afs.", 0) == 0)
        {
            const auto* ap = gui::screens::afsParam(key);
            return ap != nullptr ? ap->defaultValue : 0.0f;
        }
        return 0.0f;
    }
    void set(std::string_view key, std::uint16_t scope, float v) override
    {
        const auto sc =
            (params::find(key) != nullptr && params::find(key)->scope == params::ParamScope::Project) ? 0u : scope;
        vals_[{std::string(key), sc}] = v;
    }
};

struct CapturingHost final : gui::ScreenHost
{
    gui::Shell* shell = nullptr;
    std::function<void(int, const gui::ListItem&)> fxChoose;
    std::function<void()> fxCANCEL;
    std::function<void(int, int, float)> afsCommit;

    bool open(std::string_view id) override { return shell->open(id); }
    void back() override { shell->back(); }
    void home() override { shell->home(); }
    void selectTrack(int t) override { shell->selectTrack(t); }
    void bindStrip(const gui::StripSpec* s) override { shell->bindStrip(s); }
    void showToast(std::string_view t) override { shell->showToast(t); }
    void dragColumn(int c) override { shell->dragColumn(c); }
    bool command(const gui::UiCommand& c) override { return shell->command(c); }
    const void* view(std::string_view n) const override { return shell->view(n); }
    gui::UiState& state() override { return shell->state(); }
    const gui::EngineFeeds& feeds() const override { return shell->feeds(); }
    gui::ParamSource& values() override { return shell->values(); }
    const gui::ScreenSpec& current() const override { return shell->current(); }

    void showList(gui::ListRequest r) override
    {
        fxChoose = r.onChoose;
        fxCANCEL = r.onCancel;
        shell->showList(std::move(r));
    }
    void showSetting(gui::SettingRequest r) override
    {
        afsCommit = r.onCommit;
        shell->showSetting(std::move(r));
    }
    void showOptionList(std::string_view key) override { shell->showOptionList(key); }
    void showGrid(gui::GridRequest r) override { shell->showGrid(std::move(r)); }
    void showMessage(gui::MessageRequest r) override { shell->showMessage(std::move(r)); }
    void showDialog(gui::DialogRequest r) override { shell->showDialog(std::move(r)); }
    gui::Progress* showProgress(gui::ProgressRequest r) override { return shell->showProgress(std::move(r)); }
    gui::Toast* showToast(gui::ToastRequest r) override { return shell->showToast(std::move(r)); }
    gui::PopupWidget* showPopup(std::unique_ptr<gui::PopupWidget> p) override { return shell->showPopup(std::move(p)); }
    void setCaution(std::string_view id, std::string_view t) override { shell->setCaution(id, t); }
    void clearCaution(std::string_view id) override { shell->clearCaution(id); }
};

void tap(gui::Shell& shell, float cx, float cy, double now)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
    e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
    e.value = gui::touch::kDown;
    shell.dispatch(e, now);
    e.value = gui::touch::kUp;
    shell.dispatch(e, now);
}
} // namespace

TEST_CASE("LfoGraph PULSE12 reachable and drawn distinctly", "[gui][b1b]")
{
    const double bpm = 120.0;
    gui::LfoGraph g6, g7;
    g6.setShape(6, 0.5f, 0.0f, false, bpm, 1.0f, 1u, false);
    g7.setShape(7, 0.5f, 0.0f, false, bpm, 1.0f, 1u, false);
    CHECK(g6.view().shape == 6);
    CHECK(g7.view().shape == 7);

    gui::FocusState focus;
    gui::UiContext ctx{gui::theme::palette(), [](gui::TextStyleId, std::string_view) { return 0.0f; }, 100.0, focus};

    gui::DrawList dl6, dl7;
    g6.build(dl6, ctx);
    g7.build(dl7, ctx);

    auto r6 =
        gui::makeCpuRenderer(gui::makeSoftRasterizer(rendertest::atlas(1.0f)), gui::makeMemoryPresenter(1280, 768));
    auto r7 =
        gui::makeCpuRenderer(gui::makeSoftRasterizer(rendertest::atlas(1.0f)), gui::makeMemoryPresenter(1280, 768));
    gui::FrameTiming t{};
    REQUIRE(r6->render(dl6, t));
    REQUIRE(r7->render(dl7, t));
    std::vector<std::uint32_t> p6, p7;
    REQUIRE(r6->readPixels(p6));
    REQUIRE(r7->readPixels(p7));
    REQUIRE(p6.size() == p7.size());
    bool differs = false;
    for (std::size_t i = 0; i < p6.size(); ++i)
        if ((p6[i] & 0x00FFFFFFu) != (p7[i] & 0x00FFFFFFu))
        {
            differs = true;
            break;
        }
    CHECK(differs);

    // Out-of-range clamp behaves cleanly.
    gui::LfoGraph gHigh, gLow;
    gHigh.setShape(99, 0.5f, 0.0f, false, bpm, 1.0f, 1u, false);
    gLow.setShape(-1, 0.5f, 0.0f, false, bpm, 1.0f, 1u, false);
    CHECK(gHigh.view().shape == 7);
    CHECK(gLow.view().shape == 0);
    gui::DrawList dlHigh, dlLow;
    gHigh.build(dlHigh, ctx);
    gLow.build(dlLow, ctx);
}

TEST_CASE("BL-09 MixerScreen popup lifetime safety", "[gui][b1b]")
{
    auto runPopup = [&](auto trigger)
    {
        MixerParamSource values;
        gui::ScreenRegistry screens;
        gui::BodyRegistry bodies;
        gui::PopupRegistry popups;
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);

        CapturingHost host;
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = [](gui::TextStyleId, std::string_view) { return 0.0f; };

        auto shell = std::make_unique<gui::Shell>(std::move(cfg));
        host.shell = shell.get();

        gui::DrawList dl;
        double now = 5000.0;
        REQUIRE(shell->open("mixer"));
        shell->frame(dl, now);

        trigger(shell, host, now);

        REQUIRE(shell->topPopup() != nullptr);

        // Capture callbacks before destroying the screen.
        auto fxChoose = host.fxChoose;
        auto fxCANCEL = host.fxCANCEL;
        auto afsCommit = host.afsCommit;

        // Destroy MixerScreen (and the popup) while callbacks are outstanding.
        shell.reset();

        // Invoking them must not crash or UAF.
        if (fxChoose)
        {
            gui::ListItem it;
            it.value = 1;
            fxChoose(0, it);
        }
        if (fxCANCEL)
            fxCANCEL();
        if (afsCommit)
            afsCommit(0, 0, 0.0f);
    };

    // FX MODE popup.
    runPopup(
        [](std::unique_ptr<gui::Shell>& shell, CapturingHost& host, double now)
        {
            (void)host;
            tap(*shell, 632.0f + 90.0f, gui::layout::contentTop + 20.0f, now);
        });
    // Re-open a fresh shell for AFS.
    runPopup(
        [](std::unique_ptr<gui::Shell>& shell, CapturingHost& host, double now)
        {
            (void)host;
            tap(*shell, 820.0f + 86.0f, gui::layout::contentTop + 20.0f, now);
        });
}
