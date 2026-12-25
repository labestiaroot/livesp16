// The GUI in the application (plan §12): the screens, the shell, the ParamSource over the document, the view state from
// the model and the engine feeds, and the software renderer into the platform's surface. Input: the panel / keyboard
// controls go through the physical UI (app/SurfaceHost: surface/ input router → domain::Performer, the rest to the
// shell); the touch screen (the desktop pointer) goes to the shell.
//
// The canvas (1280 × 768 lpx) is drawn at a scale an offline atlas exists for (1.0, else 0.625 = the unit's panel) into
// an offscreen buffer and copied centred into the window; frames in which nothing changed are not drawn (idle CPU).
// UI thread only.
#pragma once

#include "app/ModelParamSource.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/UiSync.h"
#include "gui/core/Shell.h"
#include "gui/render/GlyphAtlas.h"
#include "gui/render/Renderer.h"
#include "hal/Display.h"
#include "hal/Input.h"
#include "viewmodel/FeedsView.h"

#include <memory>
#include <string>
#include <vector>

namespace edit
{
class CommandBus;
}

namespace app
{
class EngineHost;
class SurfaceHost;

class GuiHost
{
public:
    // `settingsFile`: where the UTILITY settings are kept (empty: not kept). `context`: what the screens' view and
    // command providers may reach (app/UiRouter.h); its bus and engine are filled in here, and its settings when the
    // application has none of its own (then the GUI keeps them in `settingsFile`).
    GuiHost(edit::CommandBus& bus, EngineHost* engine, std::string atlasDir, std::filesystem::path settingsFile = {},
            AppContext context = {});
    ~GuiHost();

    void control(const hal::ControlEvent& e, double nowMs);
    void touch(const hal::TouchEvent& e, double nowMs);
    // Builds and, when something changed, draws and presents one frame. False: no frame was drawn.
    bool frame(hal::RenderSurface& surface, double nowMs);

    gui::Shell& shell() noexcept { return *shell_; }
    UiRouter& router() noexcept { return router_; }
    // The registered screen / popup descriptors (tools/media/capture-media.cpp's `catalog` verb dumps them).
    const gui::ScreenRegistry& screens() const noexcept { return screens_; }
    const gui::PopupRegistry& popups() const noexcept { return popups_; }
    SurfaceHost& surface() noexcept { return *surface_; }
    AppContext& context() noexcept { return context_; }
    std::uint64_t framesDrawn() const noexcept { return drawn_; }
    bool idle() const noexcept { return drawn_ > 0 && idle_; }
    // The last drawn canvas as a binary PPM (screenshot=<file> at quit; the console's "shot").
    bool writeScreenshot(const std::string& path) const;

private:
    bool ensureRenderer(hal::RenderSurface& surface, std::string& error);
    // False when the event only ends the screen saver (it, and the rest of its press or touch, go nowhere).
    bool admit(const hal::ControlEvent& e, double nowMs);

    edit::CommandBus& bus_;
    EngineHost* engine_;
    std::string atlasDir_;
    gui::ScreenRegistry screens_;
    gui::BodyRegistry bodies_;
    gui::PopupRegistry popups_;
    int pattern_ = 0;
    SettingsValues settings_;
    AppContext context_;
    UiRouter router_;
    ModelParamSource values_;
    std::unique_ptr<gui::Shell> shell_;
    std::unique_ptr<SurfaceHost> surface_;
    gui::GlyphAtlas atlas_;
    std::unique_ptr<gui::Renderer> renderer_;
    class Presenter;
    Presenter* presenter_ = nullptr; // owned by renderer_
    gui::DrawList dl_;
    int canvasW_ = 0, canvasH_ = 0;
    hal::Size surfaceSize_{};
    bool blanked_ = false;                              // the screen saver's dark frame is on screen
    bool swallowTouch_ = false;                         // the touch that woke the screen, until it lifts
    hal::Control swallowControl_ = hal::Control::Count; // the press that woke the screen, until its release
    std::uint64_t drawn_ = 0;
    bool idle_ = false;
    bool atlasFailed_ = false;
    gui::FixedText<20> lastCpu_{};
    bool lastCpuHigh_ = false;
    UiSyncCache uiSyncCache_{};
    engine::UiFeed frameFeed_{};
    engine::PatternFxMapFeed frameMapFeed_{};
    viewmodel::FocusedModSnapshot focusedMod_{};
    viewmodel::FocusedModSnapshot lastFocusedMod_{};
    int lastPostedFocusedTrack_ = -1;
};
} // namespace app
