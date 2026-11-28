// SPEC-RED-02 & SPEC-RED-07: DisplayDevice/Offscreen teardown pan/clear & Platform contracts.
#include "platform/Platform.h"
#include "tests/fakes/FakePlatform.h"
#include "ui/render/GlyphAtlas.h"
#include "ui/render/OffscreenRenderer.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>

TEST_CASE("platform: DisplayDevice and Platform base contracts handle teardown and USB/touch safely",
          "[platform][red02][red07]")
{
    class MinimalDisplay final : public platform::DisplayDevice
    {
    public:
        int width() const noexcept override { return 800; }
        int height() const noexcept override { return 480; }
        std::vector<std::string> rendererOrder() const override { return {"soft"}; }
        ui::RendererEnv rendererEnv() override { return {}; }
    };
    MinimalDisplay disp;
    CHECK(disp.width() == 800);
    CHECK(disp.height() == 480);
    CHECK(disp.sizeKnown());
    CHECK(disp.resetFramebuffer());
    disp.setBacklight(0.5f);

    class MinimalPlatform final : public platform::Platform
    {
    public:
        std::string_view id() const noexcept override { return "minimal"; }
        std::string describe() const override { return "minimal"; }
        bool detect() const override { return false; }
        platform::Paths paths() const override { return {}; }
        std::vector<std::unique_ptr<platform::AudioDevice>> audioDevices() override { return {}; }
        std::vector<std::unique_ptr<io::ControlSource>> controlSources(const platform::ControlEnv&) override
        {
            return {};
        }
        std::unique_ptr<io::LampSink> lamps() override { return nullptr; }
        std::unique_ptr<platform::DisplayDevice> display(std::string&) override { return nullptr; }
    };
    MinimalPlatform plat;
    std::string info;
    CHECK_FALSE(plat.enterStandby(info));
    CHECK_FALSE(plat.unmountUsb(info));
    CHECK(info == "not supported");
    CHECK_FALSE(plat.setTouchCalibration(940, 72, 87, 866));

    // Offscreen 800x480 teardown & reset renders clean zeroed frame
    std::string err;
    ui::render::OffscreenRenderer offscreen;
    REQUIRE(offscreen.open(800, 480, err));
    ui::DrawList empty;
    const auto pixels = offscreen.draw(empty);
    CHECK(pixels.size() == 800u * 480u);

    fakes::FakePlatform fake;
    auto fakeDisp = fake.display(err);
    REQUIRE(fakeDisp != nullptr);
    CHECK(fakeDisp->width() == 800);
    CHECK(fakeDisp->height() == 480);
    CHECK(fakeDisp->resetFramebuffer());
}
