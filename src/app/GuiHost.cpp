#include "app/GuiHost.h"

#include "app/EngineHost.h"
#include "app/PowerHost.h"
#include "app/SurfaceHost.h"
#include "app/UiSync.h"
#include "app/views/Areas.h"
#include "base/Log.h"
#include "edit/CommandBus.h"
#include "gui/core/Touch.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/render/GlesRenderer.h"
#include "gui/screens/Screens.h"
#include "model/Project.h"
#include "viewmodel/FeedsView.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace app
{
namespace
{
bool focusedModEqual(const viewmodel::FocusedModSnapshot& a, const viewmodel::FocusedModSnapshot& b) noexcept
{
    return a.rack == b.rack && a.track == b.track && a.valid == b.valid && a.fxMask == b.fxMask &&
           a.trackMask == b.trackMask && a.rackMask == b.rackMask && a.fxSlot == b.fxSlot &&
           a.trackVal01 == b.trackVal01 && a.rackVal01 == b.rackVal01 && a.fxVal01 == b.fxVal01;
}
} // namespace

// The renderer's pixels: an offscreen canvas-sized buffer (persistent, so damage tracking holds), copied centred into
// the surface's back buffer at present.
class GuiHost::Presenter final : public gui::PixelPresenter
{
public:
    Presenter(int w, int h) : w_(w), h_(h), px_(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0u) {}
    int width() const noexcept override { return w_; }
    int height() const noexcept override { return h_; }
    std::uint32_t* pixels() noexcept override { return px_.data(); }
    int stridePixels() const noexcept override { return w_; }
    bool present() override { return blit(); }
    std::string describe() const override { return "offscreen canvas → surface"; }
    void setSurface(hal::RenderSurface* s) noexcept { surface_ = s; }
    const std::vector<std::uint32_t>& canvas() const noexcept { return px_; }

private:
    bool blit()
    {
        if (surface_ == nullptr)
            return false;
        auto* fb = surface_->backBuffer();
        if (fb == nullptr || fb->pixels == nullptr || fb->format != hal::PixelFormat::Xrgb8888)
            return false;
        const int W = fb->size.width, H = fb->size.height;
        const int ox = (W - w_) / 2, oy = (H - h_) / 2;
        const std::uint32_t bg = px_.empty() ? 0u : px_[0]; // the canvas background fills the letterbox
        for (int y = 0; y < H; ++y)
        {
            auto* row = static_cast<std::uint32_t*>(static_cast<void*>(
                static_cast<std::uint8_t*>(fb->pixels) + static_cast<std::ptrdiff_t>(y) * fb->strideBytes));
            const int sy = y - oy;
            if (sy < 0 || sy >= h_)
            {
                std::fill(row, row + W, bg);
                continue;
            }
            const int x0 = std::max(0, ox), x1 = std::min(W, ox + w_);
            std::fill(row, row + x0, bg);
            if (x1 > x0)
                std::memcpy(row + x0,
                            px_.data() + static_cast<std::size_t>(sy) * static_cast<std::size_t>(w_) + (x0 - ox),
                            sizeof(std::uint32_t) * static_cast<std::size_t>(x1 - x0));
            std::fill(row + std::max(x1, x0), row + W, bg);
        }
        surface_->present({});
        return true;
    }
    int w_, h_;
    std::vector<std::uint32_t> px_;
    hal::RenderSurface* surface_ = nullptr;
};

GuiHost::GuiHost(edit::CommandBus& bus, EngineHost* engine, std::string atlasDir, std::filesystem::path settingsFile,
                 AppContext context)
    : bus_(bus), engine_(engine), atlasDir_(std::move(atlasDir)),
      settings_(std::move(settingsFile), /*deferWrites=*/true), context_(context),
      values_(bus,
              [this](int scene) noexcept
              {
                  const int sc = scene & (base::kScenes - 1);
                  const int uiScene = shell_ != nullptr ? shell_->state().activeScene() : sc;
                  const bool scoped = bus_.project().settings.patternScope != model::PatternScope::Global;
                  if (surface_ != nullptr && (engine_ != nullptr || sc != uiScene || scoped))
                  {
                      const int track =
                          shell_ != nullptr ? ((shell_->state().selectedTrack - 1) & (base::kTracks - 1)) : 0;
                      return surface_->performer().activePatternFor(sc, track);
                  }
                  return pattern_;
              })
{
    context_.bus = &bus;
    context_.engine = engine;
    if (context_.settings == nullptr) // the application's (shared with its subsystems), else the GUI's own
        context_.settings = &settings_;
    context_.settings->attachProject(&bus);
    values_.setFallback(&router_.values()); // the areas' keys (UiRouter::addValues), then the UTILITY settings
    router_.setValuesFallback(context_.settings);
    gui::screens::registerAll(screens_, bodies_);
    gui::screens::registerPopups(popups_);
    gui::ShellConfig cfg;
    cfg.popups = &popups_;
    cfg.screens = &screens_;
    cfg.bodies = &bodies_;
    cfg.values = &values_;
    cfg.measure = [this](gui::TextStyleId s, std::string_view t)
    {
        // Canvas lpx: the atlas measures surface pixels at its scale. Before the atlas exists: a rough width.
        return atlas_.loaded() ? atlas_.measure(s, t) / atlas_.scale() : 9.0f * static_cast<float>(t.size());
    };
    cfg.log = [](const std::string& line) { APP_LOG_DEBUG("gui", "%s", line.c_str()); };
    cfg.commands = [this](const gui::UiCommand& c)
    {
        if (router_.command(c))
            return true;
        if (! router_.hasCommand(c.id))
            APP_LOG_INFO("gui", "command %.*s (%d, %d, %d): not implemented yet", static_cast<int>(c.id.size()),
                         c.id.data(), c.a, c.b, c.c);
        return false;
    };
    cfg.views = [this](std::string_view name) { return router_.view(name); };
    shell_ = std::make_unique<gui::Shell>(std::move(cfg));
    context_.host = shell_.get();
    surface_ = std::make_unique<SurfaceHost>(*shell_, bus, engine, context_.settings, context_.platform);
    context_.surface = surface_.get();
    surface_->exitToBootmenu = context_.exitToBootmenu;
    router_.addView(viewmodel::kSurfaceStateView, [this] { return &surface_->hardwareState(); });
    router_.addView(viewmodel::kFocusedModView, [this] { return static_cast<const void*>(&focusedMod_); });
    context_.setParamInterceptor = [this](std::function<bool(std::string_view, std::uint16_t)> fn)
    { values_.setParamInterceptor(std::move(fn)); };
    registerAreas(router_, context_);
}

GuiHost::~GuiHost()
{
    if (context_.settings != nullptr)
        context_.settings->flush();
}

bool GuiHost::admit(const hal::ControlEvent& e, double nowMs)
{
    if (context_.power == nullptr)
        return true;
    using K = hal::ControlEvent::Kind;
    if (e.kind == K::Touch)
    {
        if (e.value == gui::touch::kDown)
        {
            swallowTouch_ = ! context_.power->operation(nowMs);
            return ! swallowTouch_;
        }
        if (swallowTouch_) // the rest of the touch that woke the screen
        {
            if (e.value == gui::touch::kUp)
                swallowTouch_ = false;
            return false;
        }
        return true;
    }
    if (e.kind == K::Release)
    {
        if (e.control == swallowControl_)
        {
            swallowControl_ = hal::Control::Count;
            return false; // the release of the press that woke the screen
        }
        return true;
    }
    if (e.kind == K::Pressure)
        return e.control != swallowControl_;
    if (! context_.power->operation(nowMs))
    {
        if (e.kind == K::Press)
            swallowControl_ = e.control;
        return false; // the operation that ends the screen saver does nothing else (manual p.43)
    }
    return true;
}

void GuiHost::control(const hal::ControlEvent& e, double nowMs)
{
    if (! admit(e, nowMs))
        return;
    surface_->control(e, nowMs); // the physical UI decides what reaches the engine and the shell
}

void GuiHost::touch(const hal::TouchEvent& t, double nowMs)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    e.value = t.kind == hal::TouchEvent::Kind::Down   ? gui::touch::kDown
              : t.kind == hal::TouchEvent::Kind::Move ? gui::touch::kDrag
                                                      : gui::touch::kUp;
    e.x = static_cast<std::int16_t>(t.x);
    e.y = static_cast<std::int16_t>(t.y);
    e.timeNs = t.timeNs;
    e.source = hal::kSourceVirtual;
    if (! admit(e, nowMs))
        return;
    shell_->dispatch(e, nowMs);
}

bool GuiHost::ensureRenderer(hal::RenderSurface& surface, std::string& error)
{
    if (renderer_ && surface.size() == surfaceSize_)
        return true;
    surfaceSize_ = surface.size();
    // The largest canvas scale with an offline atlas that fits the surface.
    const float scale = surfaceSize_.width >= 1280 && surfaceSize_.height >= 768 ? 1.0f : 0.625f;
    if (! atlas_.loaded() || atlas_.scale() != scale)
        if (! atlas_.loadFrom(atlasDir_, scale, error))
            return false;
    canvasW_ = static_cast<int>(1280 * scale + 0.5f); // lint-ok: the canvas size
    canvasH_ = static_cast<int>(768 * scale + 0.5f);  // lint-ok: the canvas size
    if (surface.backend() == hal::RenderBackend::Gles2)
    {
        presenter_ = nullptr;
        renderer_ = gui::makeGlesRenderer(surface, atlas_, error);
        if (! renderer_)
            return false;
        APP_LOG_INFO("gui", "%s", renderer_->describe().c_str());
        return true;
    }
    auto presenter = std::make_unique<Presenter>(canvasW_, canvasH_);
    presenter_ = presenter.get();
    renderer_ = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas_), std::move(presenter), &atlas_);
    if (! renderer_)
    {
        error = "no software renderer";
        return false;
    }
    renderer_->setDamageTracking(false); // the window copy is full anyway; skipping idle frames saves the CPU
    APP_LOG_INFO("gui", "canvas %d x %d (atlas %.3f) in a %d x %d surface", canvasW_, canvasH_,
                 static_cast<double>(scale), surfaceSize_.width, surfaceSize_.height);
    return true;
}

bool GuiHost::frame(hal::RenderSurface& surface, double nowMs)
{
    auto& state = shell_->state();
    const bool live = engine_ != nullptr;
    if (live)
    {
        const int track0 = (state.selectedTrack - 1) & (base::kTracks - 1);
        if (track0 != lastPostedFocusedTrack_)
        {
            if (engine_->bridge().control(engine::bridge::ControlId::SelectedTrack, 0.0f, false, track0))
                lastPostedFocusedTrack_ = track0;
        }
        engine_->collect();
        frameFeed_ = engine_->feed();
        frameMapFeed_ = engine_->patternFxMapFeed();
        context_.frameFeed = &frameFeed_;
        supplyFeeds(shell_->feeds(), frameFeed_, &focusedMod_);
    }
    else
    {
        frameFeed_ = {};
        frameMapFeed_ = {};
        context_.frameFeed = nullptr;
        focusedMod_ = {};
        lastPostedFocusedTrack_ = -1;
    }
    if (context_.settings != nullptr)
    {
        context_.settings->flushIfDue(nowMs);
        state.sequenceFollow = context_.settings->sequenceFollow();
        state.developerMode = context_.settings->developerMode();
        state.waveformStyle = context_.settings->waveformStyle();
        state.scrollNames = context_.settings->scrollNames();
        state.dark = true; // PR-D2 D-19: canonical TORAIZ PRO STUDIO dark palette
    }
    fillUiState(state, bus_.project(), live ? &frameFeed_ : nullptr,
                static_cast<const gui::popups::InputSourcesView*>(router_.view(params::RouteId::AudioInputs)),
                &uiSyncCache_, bus_.revision(), &bus_, live ? &frameMapFeed_ : nullptr);
    pattern_ = state.pattern - 1;
    const bool cpuChanged = state.cpu.view() != lastCpu_.view() || state.cpuHigh != lastCpuHigh_;
    const bool modChanged = ! focusedModEqual(focusedMod_, lastFocusedMod_);
    const bool input = surface_->frame(nowMs, live ? &frameFeed_ : nullptr);
    router_.frame(nowMs);
    if (context_.power != nullptr)
        context_.power->frame(nowMs, live ? &frameFeed_ : nullptr);
    // SCREEN SAVER: one dark frame, then nothing until an operation wakes the screen (redrawn in full).
    const bool blank = context_.power != nullptr && context_.power->dimmed();
    if (blank && blanked_)
    {
        idle_ = true;
        return false;
    }
    const bool unblank = ! blank && blanked_;
    const bool moving = live && frameFeed_.playing;
    if (! blank && ! unblank && ! shell_->dirty(nowMs) && ! moving && ! input && ! cpuChanged && ! modChanged &&
        drawn_ > 0)
    {
        idle_ = true;
        return false;
    }
    idle_ = false;
    std::string error;
    if (! ensureRenderer(surface, error))
    {
        if (! atlasFailed_)
            APP_LOG_ERROR("gui", "renderer: %s", error.c_str());
        atlasFailed_ = true;
        return false;
    }
    dl_.clear();
    if (blank)
        dl_.fill({0, 0, 1280, 768}, 0xFF000000u); // lint-ok: the canvas
    else
    {
        shell_->frame(dl_, nowMs);
    }
    if (unblank)
        renderer_->invalidate();
    blanked_ = blank;
    if (presenter_ != nullptr)
        presenter_->setSurface(&surface);
    gui::FrameTiming timing;
    renderer_->render(dl_, timing);
    lastCpu_ = state.cpu;
    lastCpuHigh_ = state.cpuHigh;
    lastFocusedMod_ = focusedMod_;
    ++drawn_;
    return true;
}

bool GuiHost::writeScreenshot(const std::string& path) const // rt-ok: message thread, on request
{
    if (! renderer_ || drawn_ == 0)
        return false;
    // Soft: the canvas; GLES2: the whole surface, read back from the GPU.
    std::vector<std::uint32_t> gpu;
    int w = canvasW_, h = canvasH_;
    const std::vector<std::uint32_t>* px = nullptr;
    if (presenter_ != nullptr)
        px = &presenter_->canvas();
    else
    {
        if (! renderer_->readPixels(gpu))
            return false;
        w = renderer_->width();
        h = renderer_->height();
        px = &gpu;
    }
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr)
        return false;
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    std::vector<unsigned char> row(static_cast<std::size_t>(w) * 3);
    bool ok = true;
    for (int y = 0; y < h && ok; ++y)
    {
        for (int x = 0; x < w; ++x)
        {
            const std::uint32_t c =
                (*px)[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)];
            row[static_cast<std::size_t>(x) * 3 + 0] = static_cast<unsigned char>(c >> 16);
            row[static_cast<std::size_t>(x) * 3 + 1] = static_cast<unsigned char>(c >> 8);
            row[static_cast<std::size_t>(x) * 3 + 2] = static_cast<unsigned char>(c);
        }
        ok = std::fwrite(row.data(), 1, row.size(), f) == row.size();
    }
    return std::fclose(f) == 0 && ok;
}
} // namespace app
