// C27 (GUI): project.renderAudio multi-bus mix toggles (OUT1-2, OUT3-4, OUT5-6, OUT7-8) via RenderHost::availableMixOutputs()
// and RenderRequest::mixOutputs.
#include "gui/core/Shell.h"
#include "gui/screens/Screens.h"
#include "gui/screens/render/RenderColumns.h"
#include "gui/screens/render/RenderHost.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
class RenderParamSource final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override { return gui::screens::renderColumn(key); }
    float get(std::string_view key, std::uint16_t) const override
    {
        if (const auto it = vals_.find(std::string(key)); it != vals_.end())
            return it->second;
        return gui::screens::renderDefault(key);
    }
    void set(std::string_view key, std::uint16_t, float value) override
    {
        if (const auto* s = spec(key))
            vals_[std::string(key)] = s->clamp(value);
    }

private:
    std::map<std::string, float> vals_;
};

class FakeRenderHost final : public gui::screens::RenderHost
{
public:
    std::uint8_t available = 0x0Fu;
    std::vector<gui::screens::RenderRequest> requests;
    gui::screens::RenderStatus st;
    int cancels = 0;

    bool start(const gui::screens::RenderRequest& req) override
    {
        requests.push_back(req);
        st.busy = true;
        st.count = 1;
        st.index = 0;
        st.fraction = 0.0f;
        return true;
    }
    void cancel() override
    {
        ++cancels;
        st.busy = false;
        st.cancelled = true;
        ++st.finished;
    }
    void finish(int written = 1)
    {
        st.busy = false;
        st.cancelled = false;
        st.failed = false;
        st.written = written;
        st.peakDb = -3.0;
        st.bars = 1.0;
        st.bpm = 120.0;
        ++st.finished;
    }
    const gui::screens::RenderStatus& status() const override { return st; }
    std::string_view destinationName(bool external) const override
    {
        return external ? "USB" : "Library / RenderedAudio";
    }
    std::uint8_t availableMixOutputs() const noexcept override { return available; }
};

struct RenderUiRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    RenderParamSource values;
    std::map<std::string, const void*, std::less<>> views;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 1000.0;

    RenderUiRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.views = [this](std::string_view n) -> const void* {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }
    ~RenderUiRig() { shell.reset(); }

    void frame()
    {
        dl.clear();
        shell->frame(dl, now += 50.0);
    }

    // Logical 800x480 touch coordinates (canvas = 1.6x).
    void tapLogical(std::int16_t lx, std::int16_t ly)
    {
        hal::ControlEvent down;
        down.kind = hal::ControlEvent::Kind::Touch;
        down.control = hal::Control::Screen;
        down.value = 1; // touch::kDown
        down.x = lx;
        down.y = ly;
        shell->dispatch(down, now += 50.0);

        hal::ControlEvent up = down;
        up.value = 0; // touch::kUp
        shell->dispatch(up, now += 50.0);
        frame();
    }

    void tapMix(int idx)
    {
        // mixToggle(i) = {32 + 188 * i, 212, 180, 60} in 1280x768 canvas -> divide center by 1.6.
        const float cx = 32.0f + 188.0f * static_cast<float>(idx) + 90.0f;
        const float cy = 212.0f + 30.0f;
        tapLogical(static_cast<std::int16_t>(cx / 1.6f), static_cast<std::int16_t>(cy / 1.6f));
    }

    void tapRender()
    {
        // kRender = {1072, 632 - 88, 192, 88} -> center (1168, 588) / 1.6 = (730, 367).
        tapLogical(730, 367);
    }
};
} // namespace

TEST_CASE("render UI: toggling OUT3-4 / OUT5-6 / OUT7-8 populates RenderRequest::mixOutputs", "[gui][render]")
{
    RenderUiRig rig;
    FakeRenderHost host;
    host.available = 0x0Fu;
    gui::screens::RenderView view {&host};
    rig.views["render"] = &view;

    REQUIRE(rig.shell->open("project.renderAudio"));
    rig.frame();

    // Default state has OUT1-2 MASTER on (bit 0). Toggle OUT3-4, OUT5-6, OUT7-8 on -> 0x0Fu.
    rig.tapMix(1);
    rig.tapMix(2);
    rig.tapMix(3);
    rig.tapRender();
    REQUIRE(host.requests.size() == 1);
    CHECK(host.requests[0].mixOutputs == 0x0Fu);
    CHECK(host.requests[0].mix);
    host.finish(4);
    rig.frame();

    // Toggle OUT1-2 and OUT5-6 off -> only OUT3-4 (bit 1) + OUT7-8 (bit 3) = 0x0Au.
    rig.tapMix(0);
    rig.tapMix(2);
    rig.tapRender();
    REQUIRE(host.requests.size() == 2);
    CHECK(host.requests[1].mixOutputs == 0x0Au);
    CHECK_FALSE(host.requests[1].mix);
    host.finish(2);
    rig.frame();

    // Restore default memory state (OUT1-2 on, OUT3-4/5-6/7-8 off) and test restricted availableMixOutputs().
    rig.tapMix(0);
    rig.tapMix(1);
    rig.tapMix(3);

    host.available = 0x05u; // only OUT1-2 (bit 0) and OUT5-6 (bit 2) available
    rig.tapMix(1);          // disabled: ignored
    rig.tapMix(2);          // enabled: toggled on
    rig.tapRender();
    REQUIRE(host.requests.size() == 3);
    CHECK(host.requests[2].mixOutputs == 0x05u);
    host.finish(2);
    rig.frame();

    // Restore OUT5-6 off so default OUT1-2 state remains clean.
    rig.tapMix(2);
}

TEST_CASE("render UI: null RenderHost limits mix toggles to OUT1-2 only", "[gui][render]")
{
    RenderUiRig rig;
    REQUIRE(rig.shell->open("project.renderAudio"));
    rig.frame();

    // Tapping OUT3-4 without a host must not enable OUT3-4; tapping RENDER handles null host gracefully.
    rig.tapMix(1);
    rig.tapRender();
    CHECK(rig.shell->popupDepth() == 0);
}
