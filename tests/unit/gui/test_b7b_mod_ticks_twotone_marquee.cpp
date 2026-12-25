// PR-B7B Forensic GUI QA (app::gui — tests_gui):
//   - gui::marquee (toTimeMs, offsetX, drawMarqueeText) including hold/ramp/wrap/motion/NaN/Inf edges.
//   - DrawList clip stack (pushClip/popClip, nesting, empty intersection, depth cap, clear),
//     SoftRasterizer pixel-level clipping, FrameDiff hash/bounds clip clamping, and mock GlesRenderer glyph clipping.
//   - ParamColumn & KnobStrip live mod ticks (unipolar, bipolar, enum/stepped, clamping) and scrolling captions.
//   - ShellStrip::updateStripModel (all 16 track slots, 5 rack mappings incl. "rack.sendA", 10 FX prefixes)
//     and ShellRender focusedModChanged + clipped slide transition across Fill/Stroke/Image/Text.
//   - MixerHelpers (applyTrackModTicks, applyRackModTicks, snapshotFocusedMod, focusedModChanged),
//     ChannelStrip (level/pan/sendA/sendB ticks, MIDI gating, faderVolumeDb branches), and MixerScreen Layers 1 & 2.
//   - EffectPanel (currentLogicalSlot, stripColumn, snapshotPaintedFxMod, dirty, radial knob mod ticks).
//   - WaveformEditor::drawColumns (float, int16, pyramid-only, twoTone vs standard, raw missing channel, zoom),
//     ModuleCard Wave thumbnail, RingView twoTone vs standard, and playback/setSlice/sampling screens' waveformStyle.
//   - HomeScreen/TrackGrid and TrackMenu (Band 1, playback card, plugin card, device chain) marquee & twoTone wiring.
//   - UTILITY -> DISPLAY rows WAVEFORM STYLE (display.waveformStyle) and SCROLL NAMES (display.scrollNames).
#include "base/Limits.h"
#include "base/rt/CaptureHub.h"
#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/Marquee.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/popups/PluginSelectView.h"
#include "gui/render/Damage.h"
#include "gui/render/DrawList.h"
#include "gui/render/GlesRenderer.h"
#include "gui/render/Renderer.h"
#include "gui/screens/Screens.h"
#include "gui/screens/effects/EffectPanel.h"
#include "gui/screens/effects/EffectScreensGeometry.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/mixer/MixerHelpers.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/sampling/SamplingView.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/screens/utility/SettingsList.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/KnobStrip.h"
#include "gui/widgets/ModuleCard.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/RingView.h"
#include "gui/widgets/WaveformEditor.h"
#include "hal/Controls.h"
#include "hal/Display.h"
#include "hal/Gles2.h"
#include "params/Params.h"
#include "unit/gui/RenderFixtures.h"
#include "viewmodel/FeedsView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
namespace L = gui::layout;
namespace tk = gui::tokens;
namespace u = gui::screens::utility;
using Kind = hal::ControlEvent::Kind;

float fixedMeasure(gui::TextStyleId style, std::string_view text) noexcept
{
    const float w = style == gui::TextStyleId::Title ? 10.0f : (style == gui::TextStyleId::Caption ? 7.0f : 8.0f);
    return w * static_cast<float>(text.size());
}

bool approx(float a, float b, float eps = 1e-3f) noexcept
{
    return std::fabs(a - b) <= eps;
}

bool rectNear(const gui::RectF& a, const gui::RectF& b, float eps = 0.05f) noexcept
{
    return approx(a.x, b.x, eps) && approx(a.y, b.y, eps) && approx(a.w, b.w, eps) && approx(a.h, b.h, eps);
}

bool hasText(const gui::DrawList& dl, std::string_view text) noexcept
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
            return true;
    return false;
}

const gui::DrawCmd* findTextContaining(const gui::DrawList& dl, std::string_view needle) noexcept
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c).find(needle) != std::string_view::npos)
            return &c;
    return nullptr;
}

const gui::DrawCmd* findFillSize(const gui::DrawList& dl, float w, float h, std::uint32_t argb) noexcept
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.argb == argb && approx(c.rect.w, w, 0.05f) &&
            approx(c.rect.h, h, 0.05f))
            return &c;
    return nullptr;
}

int countFillSize(const gui::DrawList& dl, float w, float h, std::uint32_t argb) noexcept
{
    int count = 0;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.argb == argb && approx(c.rect.w, w, 0.05f) &&
            approx(c.rect.h, h, 0.05f))
            ++count;
    return count;
}

int countFillWithColour(const gui::DrawList& dl, std::uint32_t argb) noexcept
{
    int count = 0;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.argb == argb)
            ++count;
    return count;
}

int formatPercent(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld", std::lround(v));
}

gui::ColumnSpec makeContSpec(std::string_view label, float lo = 0.0f, float hi = 1.0f, bool bipolar = false,
                             bool lockable = true) noexcept
{
    gui::ColumnSpec s;
    s.label = label;
    s.kind = gui::ColumnSpec::Kind::Continuous;
    s.minValue = lo;
    s.maxValue = hi;
    s.lockable = lockable;
    s.bipolar = bipolar;
    s.coarseStep = 0.1f;
    s.fineStep = 0.01f;
    s.format = &formatPercent;
    return s;
}

gui::ColumnSpec makeEnumSpec(std::string_view label) noexcept
{
    gui::ColumnSpec s;
    s.label = label;
    s.kind = gui::ColumnSpec::Kind::Enum;
    s.minValue = 0.0f;
    s.maxValue = 3.0f;
    s.lockable = true;
    s.format = &formatPercent;
    return s;
}

gui::UiContext makeCtx(double nowMs = 0.0) noexcept
{
    static const gui::TextMeasure measure = &fixedMeasure;
    static gui::FocusState focus{};
    static const gui::ThemeStyle style{};
    return gui::UiContext{gui::theme::palette(), measure, nowMs, focus, style};
}

// --- ParamSource for Shell & direct ScreenHost tests ---------------------------------------------------------------
class B7bParamSource final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (key == "rack.sendA" || key.starts_with("fx1.") || key.starts_with("fx2.") || key.starts_with("fx3.") ||
            key.starts_with("rack.fx1.") || key.starts_with("rack.fx2.") || key.starts_with("rack.fx3.") ||
            key.starts_with("sendA.fx1.") || key.starts_with("sendA.fx2.") || key.starts_with("sendB.fx1.") ||
            key.starts_with("sendB.fx2.") || key == "unknown.foo")
            return &genericSpec_;
        if (const auto* c = gui::columns::find(key))
            return c;
        if (const auto* s = u::findSetting(key))
            return &s->column;
        return nullptr;
    }

    static std::uint16_t normalizeScope(std::string_view key, std::uint16_t scope) noexcept
    {
        if (key.starts_with("ui.") || key.starts_with("display.") || key.starts_with("sampling.") ||
            key.starts_with("live."))
            return 0u;
        if (const auto* p = params::find(key))
            if (p->scope == params::ParamScope::Project)
                return 0u;
        return scope;
    }

    float get(std::string_view key, std::uint16_t scope) const override
    {
        const auto sc = normalizeScope(key, scope);
        if (const auto it = vals_.find({std::string(key), sc}); it != vals_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        if (const auto* s = u::findSetting(key))
            return s->defaultAt(sc);
        return 0.5f;
    }

    void set(std::string_view key, std::uint16_t scope, float value) override
    {
        const auto sc = normalizeScope(key, scope);
        if (const auto* p = params::find(key))
        {
            vals_[{std::string(key), sc}] = static_cast<float>(p->clamp(static_cast<double>(value)));
            return;
        }
        if (const auto* s = u::findSetting(key))
        {
            vals_[{std::string(key), sc}] = s->column.clamp(value);
            return;
        }
        vals_[{std::string(key), sc}] = value;
    }

private:
    using Key = std::pair<std::string, std::uint16_t>;
    gui::ColumnSpec genericSpec_ = makeContSpec("PARAM", 0.0f, 1.0f, false, true);
    std::map<Key, float> vals_;
};

// Custom widget used to bind arbitrary StripSpecs (track / rack / FX keys) inside a real Shell.
const gui::StripSpec* g_customStrip = nullptr;
const gui::Image* g_slideImage = nullptr;

class CustomStripBody final : public gui::Widget
{
public:
    explicit CustomStripBody(const gui::BodyArgs& a) noexcept : host_(a.host) {}
    gui::RectF bounds() const noexcept override { return L::body; }
    void build(gui::DrawList&, const gui::UiContext&) const override
    {
        if (host_ != nullptr)
            host_->bindStrip(g_customStrip);
    }

private:
    gui::ScreenHost* host_;
};

class ClipSlideBody final : public gui::Widget
{
public:
    gui::RectF bounds() const noexcept override { return L::body; }
    void build(gui::DrawList& dl, const gui::UiContext&) const override
    {
        dl.fill({40.0f, 140.0f, 60.0f, 20.0f}, 0xFF112233u);
        dl.pushClip({100.0f, 200.0f, 120.0f, 80.0f});
        dl.fill({80.0f, 180.0f, 160.0f, 100.0f}, 0xFFFF0000u, 2.0f);
        dl.stroke({90.0f, 190.0f, 150.0f, 90.0f}, 0xFF00FF00u, 2.0f, 1.0f);
        if (g_slideImage != nullptr)
            dl.image({95.0f, 195.0f, 140.0f, 85.0f}, *g_slideImage, 0xCCFFFFFFu);
        dl.text(105.0f, 240.0f, gui::Align::Left, gui::TextStyleId::Label, 0xFFFFFFFFu, "CLIPPED SLIDE");
        dl.popClip();
    }
};

std::unique_ptr<gui::Widget> makeCustomStripBody(const gui::ScreenSpec&, const gui::BodyArgs& a)
{
    return std::make_unique<CustomStripBody>(a);
}

std::unique_ptr<gui::Widget> makeClipSlideBody(const gui::ScreenSpec&, const gui::BodyArgs&)
{
    return std::make_unique<ClipSlideBody>();
}

struct B7bRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    B7bParamSource values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<gui::UiCommand> cmds;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 5000.0;

    B7bRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        bodies.add("B7bCustomStrip", &makeCustomStripBody);
        bodies.add("B7bClipSlide", &makeClipSlideBody);
        gui::ScreenSpec customSpec;
        customSpec.id = "b7b.strip";
        customSpec.title = "B7B STRIP";
        customSpec.parent = "home";
        customSpec.body = gui::BodyTemplate::Full;
        customSpec.contextBar = gui::ContextBarKind::Menu;
        customSpec.bodyComponent = "B7bCustomStrip";
        screens.add(customSpec);

        gui::ScreenSpec slideSpec;
        slideSpec.id = "b7b.clipslide";
        slideSpec.title = "B7B SLIDE";
        slideSpec.parent = "home";
        slideSpec.body = gui::BodyTemplate::Full;
        slideSpec.contextBar = gui::ContextBarKind::Menu;
        slideSpec.bodyComponent = "B7bClipSlide";
        screens.add(slideSpec);

        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &fixedMeasure;
        cfg.views = [this](std::string_view name) -> const void*
        {
            const auto it = views.find(name);
            return it == views.end() ? nullptr : it->second;
        };
        cfg.commands = [this](const gui::UiCommand& c)
        {
            cmds.push_back(c);
            if (c.id == "mixer.toggleLayer" && shell)
                shell->state().mixerLayer = (c.a != 0) ? 1 : 0;
            return true;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }

    ~B7bRig() { shell.reset(); }
    B7bRig(const B7bRig&) = delete;
    B7bRig& operator=(const B7bRig&) = delete;

    void frame(int count = 1, double dtMs = 500.0)
    {
        for (int i = 0; i < count; ++i)
        {
            now += dtMs;
            dl.clear();
            shell->frame(dl, now);
        }
    }

    void openPage(std::string_view id, int settleFrames = 2)
    {
        REQUIRE(shell->open(id));
        frame(settleFrames);
    }

    void send(Kind kind, hal::Control ctrl, int val = 0)
    {
        hal::ControlEvent ev;
        ev.kind = kind;
        ev.control = ctrl;
        ev.value = static_cast<std::int16_t>(val);
        shell->dispatch(ev, now);
        frame(1);
    }

    void tap(float cx, float cy)
    {
        hal::ControlEvent ev;
        ev.kind = Kind::Touch;
        ev.control = hal::Control::Screen;
        ev.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
        ev.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
        ev.value = gui::touch::kDown;
        shell->dispatch(ev, now);
        ev.value = gui::touch::kUp;
        shell->dispatch(ev, now);
        frame(1);
    }

    float labelY(std::string_view label) const noexcept
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == label)
                return c.rect.y;
        return -1.0f;
    }
};

// Minimal ScreenHost stub for directly exercising non-device EffectPanel slots (Fx1/Fx2/Send/SendB/Master).
class MiniScreenHost final : public gui::ScreenHost
{
public:
    B7bParamSource params;
    gui::UiState uiState;
    gui::EngineFeeds engineFeeds;
    gui::ScreenSpec spec{};
    std::map<std::string, const void*, std::less<>> views;
    const gui::StripSpec* lastStrip = nullptr;
    std::vector<gui::UiCommand> commands;

    MiniScreenHost()
    {
        spec.id = "fx.panel";
        spec.title = "FX";
    }

    using gui::ScreenHost::showToast;
    bool open(std::string_view) override { return false; }
    void back() override {}
    void home() override {}
    void selectTrack(int t) override { uiState.selectedTrack = t; }
    void bindStrip(const gui::StripSpec* s) override { lastStrip = s; }
    void showToast(std::string_view) override {}
    void dragColumn(int) override {}
    bool command(const gui::UiCommand& c) override
    {
        commands.push_back(c);
        return true;
    }
    const void* view(std::string_view name) const override
    {
        const auto it = views.find(name);
        return it == views.end() ? nullptr : it->second;
    }
    gui::UiState& state() override { return uiState; }
    const gui::EngineFeeds& feeds() const override { return engineFeeds; }
    gui::ParamSource& values() override { return params; }
    const gui::ScreenSpec& current() const override { return spec; }
};

// --- WaveOverview fixtures (float raw, int16 raw, pyramid-only, missing second channel) ----------------------------
struct WaveFixture
{
    static constexpr std::int64_t kFrames = 1024;
    static constexpr int kFineFpb = 16;
    static constexpr int kCoarseFpb = 64;
    std::vector<float> ch0F, ch1F;
    std::vector<std::int16_t> ch0I, ch1I;
    std::vector<float> fineMin, fineMax, coarseMin, coarseMax;
    std::array<gui::WaveOverview::Level, 2> levels{};
    std::array<gui::WaveOverview::Level, 1> nonPyramidLevels{};
    std::array<const float*, 2> floatPtrs{};
    std::array<const float*, 2> partialFloatPtrs{};
    std::array<const std::int16_t*, 2> i16Ptrs{};

    WaveFixture()
    {
        ch0F.resize(static_cast<std::size_t>(kFrames), 0.15f);
        ch1F.resize(static_cast<std::size_t>(kFrames), -0.15f);
        ch0I.resize(static_cast<std::size_t>(kFrames), 4915);
        ch1I.resize(static_cast<std::size_t>(kFrames), -4915);
        // Sparse full-scale transients so peak (1.0) is much higher than RMS (~0.25).
        for (std::int64_t i = 0; i < kFrames; i += 64)
        {
            ch0F[static_cast<std::size_t>(i)] = 1.0f;
            ch1F[static_cast<std::size_t>(i)] = -1.0f;
            ch0I[static_cast<std::size_t>(i)] = 32767;
            ch1I[static_cast<std::size_t>(i)] = -32767;
        }
        const int fineBins = static_cast<int>(kFrames / kFineFpb);
        const int coarseBins = static_cast<int>(kFrames / kCoarseFpb);
        fineMin.assign(static_cast<std::size_t>(fineBins), -1.0f);
        fineMax.assign(static_cast<std::size_t>(fineBins), 1.0f);
        coarseMin.assign(static_cast<std::size_t>(coarseBins), -1.0f);
        coarseMax.assign(static_cast<std::size_t>(coarseBins), 1.0f);
        levels[0] = {fineMin.data(), fineMax.data(), fineBins, static_cast<double>(kFineFpb)};
        levels[1] = {coarseMin.data(), coarseMax.data(), coarseBins, static_cast<double>(kCoarseFpb)};
        // Deliberately mismatched framesPerBin so pyramidOf() returns false and drawColumns exercises the raw-RMS
        // missing-channel continue guard without triggering pre-existing sampleAt() null deref at
        // WaveformEditor.cpp:113.
        nonPyramidLevels[0] = {fineMin.data(), fineMax.data(), fineBins, static_cast<double>(kFineFpb + 1)};
        floatPtrs = {ch0F.data(), ch1F.data()};
        partialFloatPtrs = {ch0F.data(), nullptr};
        i16Ptrs = {ch0I.data(), ch1I.data()};
    }

    gui::WaveOverview floatOverview() const noexcept
    {
        gui::WaveOverview o;
        o.levels = levels;
        o.frames = kFrames;
        o.ch = floatPtrs.data();
        o.channels = 2;
        return o;
    }

    gui::WaveOverview partialFloatOverview() const noexcept
    {
        gui::WaveOverview o;
        o.levels = nonPyramidLevels;
        o.frames = kFrames;
        o.ch = partialFloatPtrs.data();
        o.channels = 2;
        return o;
    }

    gui::WaveOverview int16Overview() const noexcept
    {
        gui::WaveOverview o;
        o.levels = levels;
        o.frames = kFrames;
        o.ch16 = i16Ptrs.data();
        o.channels = 2;
        return o;
    }

    gui::WaveOverview pyramidOnlyOverview() const noexcept
    {
        gui::WaveOverview o;
        o.levels = levels;
        o.frames = kFrames;
        o.channels = 0;
        return o;
    }
};

// --- Minimal mock GLES2 API for verifying GlesRenderer glyph clipping ---------------------------------------------
struct MockGlState
{
    unsigned nextShader = 1;
    unsigned nextProgram = 10;
    unsigned nextTex = 50;
    unsigned nextBuf = 100;
    std::vector<int> drawCounts;
    std::size_t subDataBytes = 0;
};

MockGlState* g_gl = nullptr;

struct ScopedGl
{
    explicit ScopedGl(MockGlState& s) noexcept { g_gl = &s; }
    ~ScopedGl() { g_gl = nullptr; }
    ScopedGl(const ScopedGl&) = delete;
    ScopedGl& operator=(const ScopedGl&) = delete;
};

void glActiveTexture(unsigned) {}
void glAttachShader(unsigned, unsigned) {}
void glBindAttribLocation(unsigned, unsigned, const char*) {}
void glBindBuffer(unsigned, unsigned) {}
void glBindFramebuffer(unsigned, unsigned) {}
void glBindTexture(unsigned, unsigned) {}
void glBlendFunc(unsigned, unsigned) {}
void glBufferData(unsigned, std::ptrdiff_t, const void*, unsigned) {}
void glBufferSubData(unsigned, std::ptrdiff_t, std::ptrdiff_t size, const void*)
{
    if (g_gl != nullptr && size > 0)
        g_gl->subDataBytes += static_cast<std::size_t>(size);
}
void glClear(unsigned) {}
void glClearColor(float, float, float, float) {}
void glCompileShader(unsigned) {}
unsigned glCreateProgram()
{
    return g_gl != nullptr ? g_gl->nextProgram++ : 1u;
}
unsigned glCreateShader(unsigned)
{
    return g_gl != nullptr ? g_gl->nextShader++ : 1u;
}
void glDeleteBuffers(int, const unsigned*) {}
void glDeleteFramebuffers(int, const unsigned*) {}
void glDeleteProgram(unsigned) {}
void glDeleteShader(unsigned) {}
void glDeleteTextures(int, const unsigned*) {}
void glDisable(unsigned) {}
void glDisableVertexAttribArray(unsigned) {}
void glDrawArrays(unsigned, int, int count)
{
    if (g_gl != nullptr)
        g_gl->drawCounts.push_back(count);
}
void glDrawElements(unsigned, int count, unsigned, const void*)
{
    if (g_gl != nullptr)
        g_gl->drawCounts.push_back(count);
}
void glEnable(unsigned) {}
void glEnableVertexAttribArray(unsigned) {}
void glFinish() {}
void glFlush() {}
void glFramebufferTexture2D(unsigned, unsigned, unsigned, unsigned, int) {}
void glGenBuffers(int n, unsigned* out)
{
    if (g_gl == nullptr)
        return;
    for (int i = 0; i < n; ++i)
        out[i] = g_gl->nextBuf++;
}
void glGenFramebuffers(int, unsigned*) {}
void glGenTextures(int n, unsigned* out)
{
    if (g_gl == nullptr)
        return;
    for (int i = 0; i < n; ++i)
        out[i] = g_gl->nextTex++;
}
int glGetAttribLocation(unsigned, const char*)
{
    return 0;
}
unsigned glGetError()
{
    return hal::gl::kNoError;
}
void glGetIntegerv(unsigned, int* data)
{
    if (data != nullptr)
        *data = 0;
}
void glGetProgramInfoLog(unsigned, int, int* len, char* log)
{
    if (len != nullptr)
        *len = 0;
    if (log != nullptr)
        log[0] = '\0';
}
void glGetProgramiv(unsigned, unsigned pname, int* params)
{
    if (params != nullptr && pname == hal::gl::kLinkStatus)
        *params = 1;
}
void glGetShaderInfoLog(unsigned, int, int* len, char* log)
{
    if (len != nullptr)
        *len = 0;
    if (log != nullptr)
        log[0] = '\0';
}
void glGetShaderiv(unsigned, unsigned pname, int* params)
{
    if (params != nullptr && pname == hal::gl::kCompileStatus)
        *params = 1;
}
const unsigned char* glGetString(unsigned name)
{
    if (name == hal::gl::kRenderer)
        return reinterpret_cast<const unsigned char*>("Mock-GLES2");
    if (name == hal::gl::kVersion)
        return reinterpret_cast<const unsigned char*>("OpenGL ES 2.0 Mock");
    return reinterpret_cast<const unsigned char*>("Mock");
}
int glGetUniformLocation(unsigned, const char*)
{
    return 1;
}
void glLinkProgram(unsigned) {}
void glPixelStorei(unsigned, int) {}
void glReadPixels(int, int, int, int, unsigned, unsigned, void*) {}
void glScissor(int, int, int, int) {}
void glShaderSource(unsigned, int, const char* const*, const int*) {}
void glTexImage2D(unsigned, int, int, int, int, int, unsigned, unsigned, const void*) {}
void glTexParameteri(unsigned, unsigned, int) {}
void glTexSubImage2D(unsigned, int, int, int, int, int, unsigned, unsigned, const void*) {}
void glUniform1f(int, float) {}
void glUniform1i(int, int) {}
void glUniform2f(int, float, float) {}
void glUniform4f(int, float, float, float, float) {}
void glUniformMatrix4fv(int, int, unsigned char, const float*) {}
void glUseProgram(unsigned) {}
void glVertexAttribPointer(unsigned, int, unsigned, unsigned char, int, const void*) {}
void glViewport(int, int, int, int) {}

hal::Gles2Api makeMockGlesApi() noexcept
{
    hal::Gles2Api api{};
    api.activeTexture = &glActiveTexture;
    api.attachShader = &glAttachShader;
    api.bindAttribLocation = &glBindAttribLocation;
    api.bindBuffer = &glBindBuffer;
    api.bindFramebuffer = &glBindFramebuffer;
    api.bindTexture = &glBindTexture;
    api.blendFunc = &glBlendFunc;
    api.bufferData = &glBufferData;
    api.bufferSubData = &glBufferSubData;
    api.clear = &glClear;
    api.clearColor = &glClearColor;
    api.compileShader = &glCompileShader;
    api.createProgram = &glCreateProgram;
    api.createShader = &glCreateShader;
    api.deleteBuffers = &glDeleteBuffers;
    api.deleteFramebuffers = &glDeleteFramebuffers;
    api.deleteProgram = &glDeleteProgram;
    api.deleteShader = &glDeleteShader;
    api.deleteTextures = &glDeleteTextures;
    api.disable = &glDisable;
    api.disableVertexAttribArray = &glDisableVertexAttribArray;
    api.drawArrays = &glDrawArrays;
    api.drawElements = &glDrawElements;
    api.enable = &glEnable;
    api.enableVertexAttribArray = &glEnableVertexAttribArray;
    api.finish = &glFinish;
    api.flush = &glFlush;
    api.framebufferTexture2D = &glFramebufferTexture2D;
    api.genBuffers = &glGenBuffers;
    api.genFramebuffers = &glGenFramebuffers;
    api.genTextures = &glGenTextures;
    api.getAttribLocation = &glGetAttribLocation;
    api.getError = &glGetError;
    api.getIntegerv = &glGetIntegerv;
    api.getProgramInfoLog = &glGetProgramInfoLog;
    api.getProgramiv = &glGetProgramiv;
    api.getShaderInfoLog = &glGetShaderInfoLog;
    api.getShaderiv = &glGetShaderiv;
    api.getString = &glGetString;
    api.getUniformLocation = &glGetUniformLocation;
    api.linkProgram = &glLinkProgram;
    api.pixelStorei = &glPixelStorei;
    api.readPixels = &glReadPixels;
    api.scissor = &glScissor;
    api.shaderSource = &glShaderSource;
    api.texImage2D = &glTexImage2D;
    api.texParameteri = &glTexParameteri;
    api.texSubImage2D = &glTexSubImage2D;
    api.uniform1f = &glUniform1f;
    api.uniform1i = &glUniform1i;
    api.uniform2f = &glUniform2f;
    api.uniform4f = &glUniform4f;
    api.uniformMatrix4fv = &glUniformMatrix4fv;
    api.useProgram = &glUseProgram;
    api.vertexAttribPointer = &glVertexAttribPointer;
    api.viewport = &glViewport;
    return api;
}

class MockSurface final : public hal::RenderSurface
{
public:
    explicit MockSurface(hal::Gles2Api api) : api_(api) {}
    hal::RenderBackend backend() const noexcept override { return hal::RenderBackend::Gles2; }
    hal::Size size() const noexcept override { return {800, 480}; }
    bool makeCurrent() noexcept override { return true; }
    const hal::Gles2Api* gles() const noexcept override { return &api_; }
    void present(std::span<const hal::Rect>) override {}

private:
    hal::Gles2Api api_;
};

int countAlphaBars(const gui::DrawList& dl, std::uint32_t baseCol, float alpha) noexcept
{
    const std::uint32_t wanted = gui::theme::withOpacity(baseCol, alpha);
    int n = 0;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.argb == wanted)
            ++n;
    return n;
}
} // namespace

// ====================================================================================================================
// 1. gui::marquee
// ====================================================================================================================
TEST_CASE("PR-B7B: marquee offsetX, toTimeMs, and drawMarqueeText", "[gui][b7b][marquee]")
{
    using namespace gui::marquee;

    CHECK(toTimeMs(-5.0) == 0u);
    CHECK(toTimeMs(0.0) == 0u);
    CHECK(toTimeMs(std::numeric_limits<double>::quiet_NaN()) == 0u);
    CHECK(toTimeMs(std::numeric_limits<double>::infinity()) == 0u);
    CHECK(toTimeMs(-std::numeric_limits<double>::infinity()) == 0u);
    CHECK(toTimeMs(1234.9) == 1234u);

    // Disabled / reduced motion / invalid box / fits / tiny overflow <= 0.5 lpx
    CHECK(offsetX(200.0f, 100.0f, 1500u, false, false) == 0.0f);
    CHECK(offsetX(200.0f, 100.0f, 1500u, true, true) == 0.0f);
    CHECK(offsetX(200.0f, 0.0f, 1500u, true, false) == 0.0f);
    CHECK(offsetX(200.0f, -10.0f, 1500u, true, false) == 0.0f);
    CHECK(offsetX(100.0f, 100.0f, 1500u, true, false) == 0.0f);
    CHECK(offsetX(90.0f, 100.0f, 1500u, true, false) == 0.0f);
    CHECK(offsetX(100.4f, 100.0f, 1500u, true, false) == 0.0f);

    // overflow = 64 lpx -> scrollMs = 64 * 1000 / 32 = 2000 ms, cycle = 800 + 2000 + 800 = 3600 ms
    CHECK(approx(offsetX(164.0f, 100.0f, 0u, true, false), 0.0f));
    CHECK(approx(offsetX(164.0f, 100.0f, 799u, true, false), 0.0f));
    CHECK(approx(offsetX(164.0f, 100.0f, 800u, true, false), 0.0f));
    CHECK(approx(offsetX(164.0f, 100.0f, 1800u, true, false), 32.0f));
    CHECK(approx(offsetX(164.0f, 100.0f, 2800u, true, false), 64.0f));
    CHECK(approx(offsetX(164.0f, 100.0f, 3599u, true, false), 64.0f));
    CHECK(approx(offsetX(164.0f, 100.0f, 3600u, true, false), 0.0f));
    CHECK(approx(offsetX(164.0f, 100.0f, 5400u, true, false), 32.0f));
    // Small overflow (> 0.5 lpx) exercises std::max<uint64_t>(1u, ...)
    CHECK(approx(offsetX(100.6f, 100.0f, 800u + 19u, true, false), 0.6f));

    const gui::RectF box{10.0f, 20.0f, 64.0f, 20.0f};
    gui::DrawList dl;

    // Empty text
    CHECK_FALSE(drawMarqueeText(dl, box, "", gui::TextStyleId::Label, 0xFFFFFFFFu, &fixedMeasure, 0u, true, false));
    CHECK(dl.commands().empty());

    // Null measure -> unclipped Left/Centre/Right
    CHECK_FALSE(drawMarqueeText(dl, box, "ABCDEF", gui::TextStyleId::Label, 0xFFFFFFFFu, nullptr, 0u, true, false,
                                gui::Align::Left));
    CHECK_FALSE(drawMarqueeText(dl, box, "ABCDEF", gui::TextStyleId::Label, 0xFFFFFFFFu, nullptr, 0u, true, false,
                                gui::Align::Centre));
    CHECK_FALSE(drawMarqueeText(dl, box, "ABCDEF", gui::TextStyleId::Label, 0xFFFFFFFFu, nullptr, 0u, true, false,
                                gui::Align::Right));
    REQUIRE(dl.commands().size() == 3);
    CHECK(approx(dl.commands()[0].rect.x, 10.0f));
    CHECK(approx(dl.commands()[1].rect.x, 42.0f));
    CHECK(approx(dl.commands()[2].rect.x, 74.0f));
    for (const auto& c : dl.commands())
        CHECK(c.clip.w == 0.0f);

    // Fitting text -> unclipped
    dl.clear();
    CHECK_FALSE(drawMarqueeText(dl, box, "OK", gui::TextStyleId::Label, 0xFFFFFFFFu, &fixedMeasure, 1800u, true, false,
                                gui::Align::Centre));
    REQUIRE(dl.commands().size() == 1);
    CHECK(dl.commands()[0].clip.w == 0.0f);
    CHECK(approx(dl.commands()[0].rect.x, 42.0f));

    // Overflowing text with disabled scrollNames or reduceMotion -> clipped static at box.x
    dl.clear();
    const std::string_view longLabel = "ABCDEFGHIJKLMNOP"; // 16 * 8 = 128 lpx -> overflow 64 lpx
    CHECK_FALSE(
        drawMarqueeText(dl, box, longLabel, gui::TextStyleId::Label, 0xFFFFFFFFu, &fixedMeasure, 1800u, false, false));
    CHECK_FALSE(
        drawMarqueeText(dl, box, longLabel, gui::TextStyleId::Label, 0xFFFFFFFFu, &fixedMeasure, 1800u, true, true));
    REQUIRE(dl.commands().size() == 2);
    for (const auto& c : dl.commands())
    {
        CHECK(rectNear(c.clip, box));
        CHECK(approx(c.rect.x, box.x));
    }

    // Overflowing text scrolling at t=0 and t=1800, then clip stack cleanly popped
    dl.clear();
    CHECK(drawMarqueeText(dl, box, longLabel, gui::TextStyleId::Label, 0xFFFFFFFFu, &fixedMeasure, 0u, true, false));
    CHECK(drawMarqueeText(dl, box, longLabel, gui::TextStyleId::Label, 0xFFFFFFFFu, &fixedMeasure, 1800u, true, false));
    dl.fill({0.0f, 0.0f, 4.0f, 4.0f}, 0xFF123456u);
    REQUIRE(dl.commands().size() == 3);
    CHECK(rectNear(dl.commands()[0].clip, box));
    CHECK(approx(dl.commands()[0].rect.x, box.x));
    CHECK(rectNear(dl.commands()[1].clip, box));
    CHECK(approx(dl.commands()[1].rect.x, box.x - 32.0f));
    CHECK(dl.commands()[2].clip.w == 0.0f);
}

// ====================================================================================================================
// 2. DrawList clip stack, SoftRasterizer clipping, Damage clip bounds, GlesRenderer glyph clipping
// ====================================================================================================================
TEST_CASE("PR-B7B: DrawList clip stack, SoftRasterizer, Damage, and GlesRenderer glyph clipping", "[gui][b7b][clip]")
{
    const std::uint32_t imgPx[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
    gui::Image img;
    img.pixels = imgPx;
    img.width = 2;
    img.height = 2;
    img.stride = 2;
    img.serial = 1;

    // DrawList stack: unmatched pop, single clip, nested intersection, empty intersection, depth cap > 8, clear
    gui::DrawList dl;
    dl.popClip(); // safe at depth 0
    CHECK(dl.currentClip().w == 0.0f);

    dl.pushClip({10.0f, 10.0f, 100.0f, 80.0f});
    dl.fill({0.0f, 0.0f, 200.0f, 200.0f}, 0xFFFF0000u);
    dl.stroke({0.0f, 0.0f, 200.0f, 200.0f}, 0xFF00FF00u, 2.0f);
    dl.image({0.0f, 0.0f, 50.0f, 50.0f}, img);
    dl.text(5.0f, 20.0f, gui::Align::Left, gui::TextStyleId::Label, 0xFFFFFFFFu, "HI");
    REQUIRE(dl.commands().size() == 4);
    for (const auto& c : dl.commands())
        CHECK(rectNear(c.clip, {10.0f, 10.0f, 100.0f, 80.0f}));

    dl.pushClip({50.0f, 30.0f, 100.0f, 80.0f});
    CHECK(rectNear(dl.currentClip(), {50.0f, 30.0f, 60.0f, 60.0f}));

    // Disjoint nested clip -> suppresses all 4 op types
    dl.pushClip({500.0f, 500.0f, 20.0f, 20.0f});
    CHECK(dl.currentClip().w == 0.0f);
    const std::size_t beforeEmpty = dl.commands().size();
    dl.fill({500.0f, 500.0f, 10.0f, 10.0f}, 0xFFFFFFFFu);
    dl.stroke({500.0f, 500.0f, 10.0f, 10.0f}, 0xFFFFFFFFu, 1.0f);
    dl.image({500.0f, 500.0f, 10.0f, 10.0f}, img);
    dl.text(500.0f, 500.0f, gui::Align::Left, gui::TextStyleId::Label, 0xFFFFFFFFu, "NO");
    CHECK(dl.commands().size() == beforeEmpty);
    dl.popClip();
    CHECK(rectNear(dl.currentClip(), {50.0f, 30.0f, 60.0f, 60.0f}));
    dl.popClip();
    dl.popClip();
    CHECK(dl.currentClip().w == 0.0f);

    // Depth cap (stack holds 8 rects, depth counter still balances cleanly)
    for (int i = 0; i < 10; ++i)
        dl.pushClip({static_cast<float>(i), static_cast<float>(i), 200.0f - static_cast<float>(i) * 2.0f,
                     200.0f - static_cast<float>(i) * 2.0f});
    CHECK(rectNear(dl.currentClip(), {7.0f, 7.0f, 186.0f, 186.0f}));
    for (int i = 0; i < 10; ++i)
        dl.popClip();
    CHECK(dl.currentClip().w == 0.0f);

    dl.pushClip({10.0f, 10.0f, 20.0f, 20.0f});
    dl.clear();
    CHECK(dl.currentClip().w == 0.0f);

    // SoftRasterizer clipping (exact 1:1 canvas 1280x768 so lpx == surface px)
    const auto& atlas = rendertest::atlas(1.0f);
    auto raster = gui::makeSoftRasterizer(atlas);
    constexpr int kW = 1280;
    constexpr int kH = 768;
    std::vector<std::uint32_t> fb(static_cast<std::size_t>(kW * kH), 0u);
    auto pxAt = [&](int x, int y) noexcept -> std::uint32_t
    { return fb[static_cast<std::size_t>(y * kW + x)] & 0x00FFFFFFu; };

    dl.clear();
    dl.fill({0.0f, 0.0f, 1280.0f, 768.0f}, 0xFF000000u);
    dl.pushClip({100.0f, 100.0f, 50.0f, 40.0f});
    dl.fill({60.0f, 60.0f, 160.0f, 160.0f}, 0xFFFF0000u);
    dl.popClip();
    // Nested clip intersection: [200,220) x [200,220)
    dl.pushClip({180.0f, 180.0f, 40.0f, 40.0f});
    dl.pushClip({200.0f, 200.0f, 40.0f, 40.0f});
    dl.fill({170.0f, 170.0f, 100.0f, 100.0f}, 0xFF00FF00u);
    dl.popClip();
    dl.popClip();
    // Clipped text
    dl.pushClip({300.0f, 100.0f, 30.0f, 40.0f});
    dl.text(300.0f, 120.0f, gui::Align::Left, gui::TextStyleId::Title, 0xFFFFFFFFu, "MMMMMMMMMMMM");
    dl.popClip();
    // Empty clip restores nothing / writes nothing
    dl.pushClip({400.0f, 100.0f, 10.0f, 10.0f});
    dl.pushClip({500.0f, 100.0f, 10.0f, 10.0f});
    dl.fill({400.0f, 100.0f, 200.0f, 200.0f}, 0xFF0000FFu);
    dl.popClip();
    dl.popClip();

    raster->draw(dl, fb.data(), kW, kH, kW);
    CHECK(pxAt(120, 120) == 0xFF0000u);
    CHECK(pxAt(80, 120) == 0x000000u);
    CHECK(pxAt(160, 120) == 0x000000u);
    CHECK(pxAt(120, 80) == 0x000000u);
    CHECK(pxAt(120, 150) == 0x000000u);
    CHECK(pxAt(210, 210) == 0x00FF00u);
    CHECK(pxAt(190, 190) == 0x000000u);
    CHECK(pxAt(230, 230) == 0x000000u);
    CHECK(pxAt(360, 120) == 0x000000u); // text clipped out past x=330
    CHECK(pxAt(405, 105) == 0x000000u);
    CHECK(pxAt(505, 105) == 0x000000u);

    // drawClipped with command clip completely disjoint from baseClip (exercises clip_.empty() restore branch)
    gui::DrawList dlDisjoint;
    dlDisjoint.pushClip({600.0f, 600.0f, 40.0f, 40.0f});
    dlDisjoint.fill({0.0f, 0.0f, 1280.0f, 768.0f}, 0xFF0000FFu);
    dlDisjoint.popClip();
    dlDisjoint.fill({10.0f, 10.0f, 20.0f, 20.0f}, 0xFF11AA22u);
    raster->drawClipped(dlDisjoint, fb.data(), kW, kH, kW, {0, 0, 50, 50});
    CHECK(pxAt(15, 15) == 0x11AA22u);
    CHECK(pxAt(610, 610) == 0x000000u);

    // Damage: hash sensitivity to clip + bounds clamped to clip for Fill/Stroke/Image/Text (with and without atlas)
    gui::DrawList da, db;
    da.fill({50.0f, 50.0f, 400.0f, 200.0f}, 0xFFFFFFFFu);
    db.pushClip({100.0f, 100.0f, 40.0f, 30.0f});
    db.fill({50.0f, 50.0f, 400.0f, 200.0f}, 0xFFFFFFFFu);
    db.stroke({50.0f, 50.0f, 400.0f, 200.0f}, 0xFFFFFFFFu, 4.0f);
    db.image({50.0f, 50.0f, 400.0f, 200.0f}, img);
    db.text(50.0f, 115.0f, gui::Align::Left, gui::TextStyleId::Title, 0xFFFFFFFFu, "SUPER LONG TEXT");
    db.popClip();
    CHECK(gui::FrameDiff::hash(da, da.commands()[0]) != gui::FrameDiff::hash(db, db.commands()[0]));

    gui::FrameDiff diffNoAtlas(nullptr);
    const auto tbNoAtlas = diffNoAtlas.bounds(db, db.commands()[3]);
    CHECK(tbNoAtlas.x >= 98.9f);
    CHECK(tbNoAtlas.right() <= 141.1f);
    gui::FrameDiff diffWithAtlas(&atlas);
    for (const auto& c : db.commands())
    {
        const auto b = diffWithAtlas.bounds(db, c);
        CHECK(b.x >= 98.9f);
        CHECK(b.y >= 98.9f);
        CHECK(b.right() <= 141.1f);
        CHECK(b.bottom() <= 131.1f);
    }

    // Disjoint clip vs command bounds yields 0x0 clamped rect
    gui::DrawList dc;
    dc.pushClip({10.0f, 10.0f, 20.0f, 20.0f});
    dc.fill({300.0f, 300.0f, 50.0f, 50.0f}, 0xFFFFFFFFu);
    dc.popClip();
    const auto emptyB = diffWithAtlas.bounds(dc, dc.commands()[0]);
    CHECK(emptyB.w == 0.0f);
    CHECK(emptyB.h == 0.0f);

    // FrameDiff incremental damage only covers clipped region
    gui::DamageTracker dt;
    diffWithAtlas.diff(db, dt);
    dt.take();
    gui::DrawList db2;
    db2.pushClip({100.0f, 100.0f, 40.0f, 30.0f});
    db2.fill({50.0f, 50.0f, 400.0f, 200.0f}, 0xFFFF0000u);
    db2.stroke({50.0f, 50.0f, 400.0f, 200.0f}, 0xFFFFFFFFu, 4.0f);
    db2.image({50.0f, 50.0f, 400.0f, 200.0f}, img);
    db2.text(50.0f, 115.0f, gui::Align::Left, gui::TextStyleId::Title, 0xFFFFFFFFu, "SUPER LONG TEXT");
    db2.popClip();
    diffWithAtlas.diff(db2, dt);
    REQUIRE(dt.rects().size() == 1);
    CHECK(dt.rects()[0].w <= 44.0f);
    CHECK(dt.rects()[0].h <= 34.0f);

    // Mock GlesRenderer glyph clipping: unclipped, partially clipped, and completely clipped out
    MockGlState glState;
    ScopedGl glGuard(glState);
    auto api = makeMockGlesApi();
    REQUIRE(api.complete());
    MockSurface surf(api);
    std::string glErr;
    auto gles = gui::makeGlesRenderer(surf, rendertest::atlas(0.625f), glErr);
    INFO(glErr);
    REQUIRE(gles != nullptr);
    gles->setDamageTracking(false);
    gui::FrameTiming ft;

    // Unclipped text emits glyph draw call
    gui::DrawList glUnclipped;
    glUnclipped.text(100.0f, 100.0f, gui::Align::Left, gui::TextStyleId::Title, 0xFFFFFFFFu, "ABCDEF");
    glState.drawCounts.clear();
    REQUIRE(gles->render(glUnclipped, ft));
    REQUIRE_FALSE(glState.drawCounts.empty());
    const int unclippedVerts = glState.drawCounts[0];

    // Partially clipped text emits fewer glyph indices than unclipped
    gui::DrawList glPartial;
    glPartial.pushClip({100.0f, 80.0f, 24.0f, 40.0f});
    glPartial.text(100.0f, 100.0f, gui::Align::Left, gui::TextStyleId::Title, 0xFFFFFFFFu, "ABCDEF");
    glPartial.popClip();
    glState.drawCounts.clear();
    REQUIRE(gles->render(glPartial, ft));
    REQUIRE_FALSE(glState.drawCounts.empty());
    CHECK(glState.drawCounts[0] > 0);
    CHECK(glState.drawCounts[0] < unclippedVerts);

    // Completely clipped-out text emits zero glyph draw calls
    gui::DrawList glOut;
    glOut.pushClip({500.0f, 400.0f, 20.0f, 20.0f});
    glOut.text(100.0f, 100.0f, gui::Align::Left, gui::TextStyleId::Title, 0xFFFFFFFFu, "ABCDEF");
    glOut.popClip();
    glState.drawCounts.clear();
    REQUIRE(gles->render(glOut, ft));
    CHECK(glState.drawCounts.empty());
}

// ====================================================================================================================
// 3. ParamColumn & KnobStrip mod ticks + marquee captions
// ====================================================================================================================
TEST_CASE("PR-B7B: ParamColumn and KnobStrip mod ticks and marquee captions", "[gui][b7b][paramcolumn][knobstrip]")
{
    const auto& p = gui::theme::palette();
    const auto ctx = makeCtx(1800.0);
    const auto uni = makeContSpec("LEVEL", 0.0f, 1.0f, false, true);
    const auto bip = makeContSpec("PAN", -1.0f, 1.0f, true, true);
    const auto enm = makeEnumSpec("MODE");
    const auto longSpec = makeContSpec("SUPER LONG MODULATED CAPTION NAME", 0.0f, 1.0f, false, true);
    const std::uint32_t spanCol = gui::theme::withOpacity(p.mod, 0.55f);

    // Unipolar: no tick vs tick at 0.0, 0.5 (same as value -> no span bar), 1.0, and clamped -0.5 / 1.5
    gui::ParamColumnModel m;
    m.spec = &uni;
    m.value = 0.5f;
    m.hasModTick = false;
    gui::DrawList dlBase;
    gui::ParamColumn::draw(dlBase, ctx, 0, m);
    CHECK(findFillSize(dlBase, 3.0f, 10.0f, p.mod) == nullptr);

    const float tx = L::columnX(0) + 40.0f;
    const float tw = 128.0f;
    struct Edge
    {
        float in;
        float clamped;
        bool expectSpan;
    };
    const Edge edges[] = {
        {-0.5f, 0.0f, true}, {0.0f, 0.0f, true}, {0.5f, 0.5f, false}, {1.0f, 1.0f, true}, {1.5f, 1.0f, true}};
    for (const auto& e : edges)
    {
        gui::DrawList dl;
        m.hasModTick = true;
        m.modValue01 = e.in;
        gui::ParamColumn::draw(dl, ctx, 0, m);
        const auto* tick = findFillSize(dl, 3.0f, 10.0f, p.mod);
        REQUIRE(tick != nullptr);
        CHECK(approx(tick->rect.x + 1.5f, tx + tw * e.clamped));
        CHECK((countFillWithColour(dl, spanCol) > 0) == e.expectSpan);
    }

    // Bipolar continuous with mod tick left and right
    gui::DrawList dlBip;
    m.spec = &bip;
    m.value = 0.0f;
    m.hasModTick = true;
    m.modValue01 = 0.85f;
    gui::ParamColumn::draw(dlBip, ctx, 1, m);
    REQUIRE(findFillSize(dlBip, 3.0f, 10.0f, p.mod) != nullptr);
    CHECK(countFillWithColour(dlBip, spanCol) == 1);

    // Enum and stepped tracks with mod tick
    for (bool stepped : {false, true})
    {
        gui::DrawList dlEnum;
        gui::ParamColumnModel me;
        me.spec = stepped ? &uni : &enm;
        me.stepped = stepped;
        me.hasModTick = true;
        me.modValue01 = 1.5f; // clamps to 1.0
        gui::ParamColumn::draw(dlEnum, ctx, 2, me);
        const auto* tick = findFillSize(dlEnum, 3.0f, 10.0f, p.mod);
        REQUIRE(tick != nullptr);
        CHECK(approx(tick->rect.x + 1.5f, L::columnX(2) + 40.0f + tw));
    }

    // ParamColumn marquee caption (locked + lockable, fine=true, disabled vs enabled, reduceMotion)
    gui::ParamColumnModel mm;
    mm.spec = &longSpec;
    mm.locked = true;
    mm.fine = true;
    mm.scrollNames = true;
    mm.reduceMotion = false;
    gui::DrawList dlScroll;
    gui::ParamColumn::draw(dlScroll, ctx, 0, mm);
    const auto* scrolledCmd = findTextContaining(dlScroll, "SUPER LONG");
    REQUIRE(scrolledCmd != nullptr);
    CHECK(scrolledCmd->clip.w > 0.0f);

    gui::DrawList dlNoScroll;
    mm.scrollNames = false;
    gui::ParamColumn::draw(dlNoScroll, ctx, 0, mm);
    const auto* staticCmd = findTextContaining(dlNoScroll, "SUPER LONG");
    REQUIRE(staticCmd != nullptr);
    CHECK(staticCmd->clip.w == 0.0f);

    gui::DrawList dlReduce;
    mm.scrollNames = true;
    mm.reduceMotion = true;
    gui::ParamColumn::draw(dlReduce, ctx, 0, mm);
    const auto* reducedCmd = findTextContaining(dlReduce, "SUPER LONG");
    REQUIRE(reducedCmd != nullptr);
    CHECK(reducedCmd->clip.w == 0.0f);

    // KnobStrip propagation + dirty() driven by hasScrollingCaption_
    gui::KnobStrip strip;
    gui::KnobStripModel km;
    km.tab = "TEST";
    km.columns[0].spec = &longSpec;
    km.columns[0].hasModTick = true;
    km.columns[0].modValue01 = 0.75f;
    km.columns[0].scrollNames = true;
    km.columns[0].reduceMotion = false;
    km.columns[0].fine = true;
    km.columns[0].disabled = false;
    strip.model() = km;
    gui::DrawList dlStrip;
    strip.build(dlStrip, ctx);
    CHECK(strip.dirty(100000.0));
    CHECK(findFillSize(dlStrip, 3.0f, 10.0f, p.mod) != nullptr);

    km.columns[0].disabled = true;
    km.columns[0].scrollNames = false;
    strip.model() = km;
    dlStrip.clear();
    strip.build(dlStrip, ctx);
    CHECK_FALSE(strip.dirty(100000.0));

    km.columns[0].spec = &uni;
    km.columns[0].scrollNames = true;
    km.columns[0].reduceMotion = false;
    strip.model() = km;
    dlStrip.clear();
    strip.build(dlStrip, ctx);
    CHECK_FALSE(strip.dirty(100000.0));
}

// ====================================================================================================================
// 4. ShellStrip mod ticks & ShellRender focusedModChanged / clipped slide
// ====================================================================================================================
TEST_CASE("PR-B7B: ShellStrip mod ticks and ShellRender focusedModChanged and clipped slide", "[gui][b7b][shell]")
{
    B7bRig rig;
    const auto& p = gui::theme::palette();
    viewmodel::FocusedModSnapshot mod{};
    mod.valid = 1;
    mod.rack = 0;
    mod.track = 0;
    rig.views[std::string(viewmodel::kFocusedModView)] = &mod;

    // 1. All 16 track ModTickSlot mappings via ShellStrip::updateStripModel + unmapped param
    struct TrackMapping
    {
        params::ParamId id;
        viewmodel::ModTickSlot slot;
    };
    const std::array<TrackMapping, 16> kTrackMappings = {{
        {params::ParamId::TrackVolume, viewmodel::ModTickSlot::Level},
        {params::ParamId::TrackPan, viewmodel::ModTickSlot::Pan},
        {params::ParamId::SendAmount, viewmodel::ModTickSlot::SendA},
        {params::ParamId::SendAmountB, viewmodel::ModTickSlot::SendB},
        {params::ParamId::PlaybackPitch, viewmodel::ModTickSlot::Pitch},
        {params::ParamId::EnvAttack, viewmodel::ModTickSlot::AmpAttack},
        {params::ParamId::EnvHold, viewmodel::ModTickSlot::AmpHold},
        {params::ParamId::EnvDecay, viewmodel::ModTickSlot::AmpDecay},
        {params::ParamId::EnvSustain, viewmodel::ModTickSlot::AmpSustain},
        {params::ParamId::EnvRelease, viewmodel::ModTickSlot::AmpRelease},
        {params::ParamId::EnvVelocity, viewmodel::ModTickSlot::AmpVelocity},
        {params::ParamId::PlaybackStart, viewmodel::ModTickSlot::SampleStart},
        {params::ParamId::PlaybackLength, viewmodel::ModTickSlot::SampleEnd},
        {params::ParamId::SliceNumber, viewmodel::ModTickSlot::Slice},
        {params::ParamId::SeqStepProb, viewmodel::ModTickSlot::StepProb},
        {params::ParamId::SeqStepMute, viewmodel::ModTickSlot::StepMute},
    }};

    for (std::size_t baseIdx = 0; baseIdx < kTrackMappings.size(); baseIdx += 6)
    {
        gui::StripSpec spec;
        spec.tab = "TRK";
        mod.trackMask = 0;
        std::size_t count = 0;
        for (std::size_t i = 0; i < 6 && baseIdx + i < kTrackMappings.size(); ++i)
        {
            const auto& tm = kTrackMappings[baseIdx + i];
            spec.columns[i] = params::spec(tm.id).key;
            const auto bit = static_cast<unsigned>(tm.slot);
            mod.trackMask |= (1u << bit);
            mod.trackVal01[bit] = 0.25f + 0.1f * static_cast<float>(i);
            ++count;
        }
        g_customStrip = &spec;
        rig.openPage("b7b.strip");
        const std::size_t expectedTicks = (baseIdx == 12) ? (count - 1) : count; // SeqStepMute is Bool (no track)
        CHECK(countFillSize(rig.dl, 3.0f, 10.0f, p.mod) == static_cast<int>(expectedTicks));
        rig.shell->home();
        rig.frame(1);
    }

    // Unmapped track param, wrong rack, wrong track, valid==0, mask==0, nullptr
    {
        gui::StripSpec spec;
        spec.tab = "NEG";
        spec.columns[0] = params::spec(params::ParamId::TrackChoke).key; // unmapped track param
        spec.columns[1] = params::spec(params::ParamId::TrackVolume).key;
        mod.trackMask = 1u << static_cast<unsigned>(viewmodel::ModTickSlot::Level);
        mod.trackVal01[static_cast<std::size_t>(viewmodel::ModTickSlot::Level)] = 0.7f;
        g_customStrip = &spec;

        rig.openPage("b7b.strip");
        CHECK(countFillSize(rig.dl, 3.0f, 10.0f, p.mod) == 1);

        mod.track = 1; // mismatch track
        rig.frame(1);
        CHECK(countFillSize(rig.dl, 3.0f, 10.0f, p.mod) == 0);

        mod.track = 0;
        mod.rack = 1; // mismatch rack
        rig.frame(1);
        CHECK(countFillSize(rig.dl, 3.0f, 10.0f, p.mod) == 0);

        mod.rack = 0;
        mod.trackMask = 0; // mask cleared
        rig.frame(1);
        CHECK(countFillSize(rig.dl, 3.0f, 10.0f, p.mod) == 0);

        mod.valid = 0;
        mod.trackMask = 1u << static_cast<unsigned>(viewmodel::ModTickSlot::Level);
        rig.frame(1);
        CHECK(countFillSize(rig.dl, 3.0f, 10.0f, p.mod) == 0);
        rig.shell->home();
        rig.frame(1);
    }

    // 2. All 5 RackModTickSlot branches (incl. literal "rack.sendA" where params::find == nullptr)
    {
        mod.valid = 1;
        mod.rack = 0;
        mod.track = 5; // ensure rack path triggers rather than track path
        mod.trackMask = 0;
        mod.rackMask = 0x0Fu;
        mod.rackVal01 = {0.2f, 0.4f, 0.6f, 0.8f};
        gui::StripSpec spec;
        spec.tab = "RCK";
        spec.columns[0] = "rack.sendA";
        spec.columns[1] = params::spec(params::ParamId::RackVolume).key;
        spec.columns[2] = params::spec(params::ParamId::RackPan).key;
        spec.columns[3] = params::spec(params::ParamId::RackSendA).key;
        spec.columns[4] = params::spec(params::ParamId::RackSendB).key;
        spec.columns[5] = "unknown.foo";
        g_customStrip = &spec;
        rig.openPage("b7b.strip");
        CHECK(countFillSize(rig.dl, 3.0f, 10.0f, p.mod) == 5);
        rig.shell->home();
        rig.frame(1);
    }

    // 3. All 10 static FX knob prefixes + malformed suffixes + fxSlot mismatch / 0xFFFF
    {
        constexpr int kRackBase = base::kTracks * base::kTrackChainMax;
        constexpr int kSendABase = kRackBase + base::kRackBuses * base::kRackChainMax;
        constexpr int kSendBBase = kSendABase + base::kSendChainMax;
        struct FxCase
        {
            std::string_view key;
            int slot;
            int knob;
        };
        const std::array<FxCase, 10> kFxCases = {{
            {"fx1.p1", 0, 0},
            {"fx2.p2", 1, 1},
            {"fx3.p3", 2, 2},
            {"rack.fx1.p4", kRackBase + 0, 3},
            {"rack.fx2.p5", kRackBase + 1, 4},
            {"rack.fx3.p6", kRackBase + 2, 5},
            {"sendA.fx1.p1", kSendABase + 0, 0},
            {"sendA.fx2.p2", kSendABase + 1, 1},
            {"sendB.fx1.p3", kSendBBase + 0, 2},
            {"sendB.fx2.p4", kSendBBase + 1, 3},
        }};
        mod.rack = 0;
        mod.track = 0;
        mod.trackMask = 0;
        mod.rackMask = 0;
        for (const auto& fc : kFxCases)
        {
            mod.fxSlot = static_cast<std::uint16_t>(fc.slot);
            mod.fxMask = static_cast<std::uint8_t>(1u << static_cast<unsigned>(fc.knob));
            mod.fxVal01[static_cast<std::size_t>(fc.knob)] = 0.65f;
            gui::StripSpec spec;
            spec.tab = "FX";
            spec.columns[0] = fc.key;
            spec.columns[1] = "fx1.p0";
            spec.columns[2] = "fx1.p7";
            spec.columns[3] = "fx1.x1";
            spec.columns[4] = "fx1.p10";
            g_customStrip = &spec;
            rig.openPage("b7b.strip");
            CHECK(countFillSize(rig.dl, 3.0f, 10.0f, p.mod) == 1);
            rig.shell->home();
            rig.frame(1);
        }
        mod.fxSlot = 0xFFFFu;
        gui::StripSpec spec;
        spec.tab = "FX";
        spec.columns[0] = "fx1.p1";
        g_customStrip = &spec;
        rig.openPage("b7b.strip");
        CHECK(countFillSize(rig.dl, 3.0f, 10.0f, p.mod) == 0);
        rig.shell->home();
        rig.frame(1);
    }

    // 4. ShellRender::focusedModChanged every branch
    {
        rig.views.erase(std::string(viewmodel::kFocusedModView));
        rig.openPage("home");
        rig.frame(3, 500.0);
        CHECK_FALSE(rig.shell->dirty(rig.now));

        mod = {};
        rig.views[std::string(viewmodel::kFocusedModView)] = &mod;
        CHECK(rig.shell->dirty(rig.now)); // null -> non-null
        rig.frame(1);
        CHECK_FALSE(rig.shell->dirty(rig.now));

        mod.rack = 3; // ignored while valid == 0
        CHECK_FALSE(rig.shell->dirty(rig.now));

        mod.valid = 1;
        CHECK(rig.shell->dirty(rig.now));
        rig.frame(1);
        CHECK_FALSE(rig.shell->dirty(rig.now));

        mod.rack = 4;
        CHECK(rig.shell->dirty(rig.now));
        rig.frame(1);
        mod.track = 2;
        CHECK(rig.shell->dirty(rig.now));
        rig.frame(1);
        mod.fxSlot = 7;
        CHECK(rig.shell->dirty(rig.now));
        rig.frame(1);

        mod.trackMask = 1u;
        CHECK(rig.shell->dirty(rig.now));
        rig.frame(1);
        mod.trackVal01[0] += 5e-5f;
        CHECK_FALSE(rig.shell->dirty(rig.now));
        mod.trackVal01[0] += 1e-3f;
        CHECK(rig.shell->dirty(rig.now));
        rig.frame(1);
        mod.trackVal01[1] += 0.5f; // inactive bit
        CHECK_FALSE(rig.shell->dirty(rig.now));

        mod.rackMask = 1u;
        CHECK(rig.shell->dirty(rig.now));
        rig.frame(1);
        mod.rackVal01[0] += 5e-5f;
        CHECK_FALSE(rig.shell->dirty(rig.now));
        mod.rackVal01[0] += 1e-3f;
        CHECK(rig.shell->dirty(rig.now));
        rig.frame(1);

        mod.fxMask = 1u;
        CHECK(rig.shell->dirty(rig.now));
        rig.frame(1);
        mod.fxVal01[0] += 5e-5f;
        CHECK_FALSE(rig.shell->dirty(rig.now));
        mod.fxVal01[0] += 1e-3f;
        CHECK(rig.shell->dirty(rig.now));
        rig.frame(1);

        rig.views.erase(std::string(viewmodel::kFocusedModView));
        CHECK(rig.shell->dirty(rig.now)); // non-null -> null
        rig.frame(1);
    }

    // 5. ShellRender clipped slide transition across Fill, Stroke, Image, and Text
    {
        const std::uint32_t imgPx[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
        gui::Image slideImg;
        slideImg.pixels = imgPx;
        slideImg.width = 2;
        slideImg.height = 2;
        slideImg.stride = 2;
        slideImg.serial = 9;
        g_slideImage = &slideImg;

        rig.shell->state().reduceMotion = false;
        REQUIRE(rig.shell->open("b7b.clipslide"));
        rig.now += 16.0;
        rig.dl.clear();
        rig.shell->frame(rig.dl, rig.now);

        bool sawFill = false, sawStroke = false, sawImage = false, sawText = false;
        bool sawUnclippedFill = false;
        for (const auto& c : rig.dl.commands())
        {
            if (c.op == gui::DrawCmd::Op::Fill && c.argb == 0xFF112233u)
                sawUnclippedFill = (c.clip.w == 0.0f);
            if (c.clip.w > 0.0f && approx(c.clip.y, 200.0f) && approx(c.clip.w, 120.0f))
            {
                const float slide = c.clip.x - 100.0f;
                CHECK(slide > 0.0f);
                if (c.op == gui::DrawCmd::Op::Fill && c.argb == 0xFFFF0000u)
                    sawFill = approx(c.rect.x, 80.0f + slide);
                if (c.op == gui::DrawCmd::Op::Stroke && c.argb == 0xFF00FF00u)
                    sawStroke = approx(c.rect.x, 90.0f + slide);
                if (c.op == gui::DrawCmd::Op::Image)
                    sawImage = approx(c.rect.x, 95.0f + slide);
                if (c.op == gui::DrawCmd::Op::Text && rig.dl.textOf(c) == "CLIPPED SLIDE")
                    sawText = approx(c.rect.x, 105.0f + slide);
            }
        }
        CHECK(sawUnclippedFill);
        CHECK(sawFill);
        CHECK(sawStroke);
        CHECK(sawImage);
        CHECK(sawText);
        g_slideImage = nullptr;
        g_customStrip = nullptr;
    }
}

// ====================================================================================================================
// 5. MixerHelpers, ChannelStrip & MixerScreen live mod ticks
// ====================================================================================================================
TEST_CASE("PR-B7B: MixerHelpers, ChannelStrip, and MixerScreen live mod ticks", "[gui][b7b][mixer]")
{
    const auto& p = gui::theme::palette();

    // ChannelStrip direct draw: level/pan/sendA/sendB ticks + MIDI gating + faderVolumeDb branches
    {
        gui::ChannelStripModel base;
        base.track = 1;
        base.hasContent = true;
        base.colour = gui::theme::trackColour(1);
        base.colourDim = gui::theme::trackColour(1, true);
        gui::DrawList dlBase;
        gui::ChannelStrip::draw(dlBase, makeCtx(), base);
        CHECK(countFillSize(dlBase, 4.0f, 4.0f, p.mod) == 0);
        CHECK(findFillSize(dlBase, 26.0f, 3.0f, p.mod) == nullptr);

        // Non-MIDI with pan + sendA + sendB + level across all faderVolumeDb branches & clamps
        const float levels[] = {-0.5f, 0.0f, 0.04f, 0.5f, 0.9f, 1.0f, 1.5f};
        float lastLevelY = 1e9f;
        for (const float lv : levels)
        {
            gui::ChannelStripModel m = base;
            m.midi = false;
            m.hasLevelMod = true;
            m.levelMod01 = lv;
            m.hasPanMod = true;
            m.panMod01 = lv;
            m.hasSendAMod = true;
            m.sendAMod01 = lv;
            m.hasSendBMod = true;
            m.sendBMod01 = lv;
            gui::DrawList dl;
            gui::ChannelStrip::draw(dl, makeCtx(), m);
            CHECK(countFillSize(dl, 4.0f, 4.0f, p.mod) == 3);
            const auto* bar = findFillSize(dl, 26.0f, 3.0f, p.mod); // kBarsW (18) + 8 = 26
            REQUIRE(bar != nullptr);
            if (lv >= 0.0f && lv <= 1.0f)
                CHECK(bar->rect.y <= lastLevelY + 0.01f);
            lastLevelY = bar->rect.y;
        }

        // MIDI skips sendA/sendB mod dots, keeps pan mod dot centered
        gui::ChannelStripModel midi = base;
        midi.midi = true;
        midi.hasPanMod = true;
        midi.panMod01 = 0.5f;
        midi.hasSendAMod = true;
        midi.hasSendBMod = true;
        gui::DrawList dlMidi;
        gui::ChannelStrip::draw(dlMidi, makeCtx(), midi);
        CHECK(countFillSize(dlMidi, 4.0f, 4.0f, p.mod) == 1);
    }

    // MixerHelpers: applyTrackModTicks & applyRackModTicks
    {
        viewmodel::FocusedModSnapshot mod{};
        gui::ChannelStripModel m;
        gui::screens::applyTrackModTicks(m, nullptr, 0, 0);
        gui::screens::applyTrackModTicks(m, &mod, 0, 0); // valid == 0
        mod.valid = 1;
        mod.rack = 1;
        mod.track = 2;
        mod.trackMask = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3);
        mod.trackVal01[0] = 0.2f;
        mod.trackVal01[1] = 0.4f;
        mod.trackVal01[2] = 0.6f;
        mod.trackVal01[3] = 0.8f;
        gui::screens::applyTrackModTicks(m, &mod, 0, 2); // wrong rack
        CHECK_FALSE(m.hasLevelMod);
        gui::screens::applyTrackModTicks(m, &mod, 1, 0); // wrong track
        CHECK_FALSE(m.hasLevelMod);
        gui::screens::applyTrackModTicks(m, &mod, 1, 2);
        CHECK(m.hasLevelMod);
        CHECK(approx(m.levelMod01, 0.2f));
        CHECK(m.hasPanMod);
        CHECK(approx(m.panMod01, 0.4f));
        CHECK(m.hasSendAMod);
        CHECK(approx(m.sendAMod01, 0.6f));
        CHECK(m.hasSendBMod);
        CHECK(approx(m.sendBMod01, 0.8f));

        gui::ChannelStripModel r;
        gui::screens::applyRackModTicks(r, nullptr, 0);
        mod.valid = 0;
        gui::screens::applyRackModTicks(r, &mod, 1);
        mod.valid = 1;
        mod.rackMask = 0x0Fu;
        mod.rackVal01 = {0.1f, 0.3f, 0.5f, 0.7f};
        gui::screens::applyRackModTicks(r, &mod, 0); // wrong rack
        CHECK_FALSE(r.hasLevelMod);
        gui::screens::applyRackModTicks(r, &mod, 1);
        CHECK(r.hasLevelMod);
        CHECK(approx(r.levelMod01, 0.1f));
        CHECK(r.hasPanMod);
        CHECK(approx(r.panMod01, 0.3f));
        CHECK(r.hasSendAMod);
        CHECK(approx(r.sendAMod01, 0.5f));
        CHECK(r.hasSendBMod);
        CHECK(approx(r.sendBMod01, 0.7f));
    }

    // MixerHelpers: snapshotFocusedMod & focusedModChanged
    {
        bool hasPrev = true;
        viewmodel::FocusedModSnapshot prev{};
        gui::screens::snapshotFocusedMod(nullptr, hasPrev, prev);
        CHECK_FALSE(hasPrev);

        viewmodel::FocusedModSnapshot cur{};
        CHECK_FALSE(gui::screens::focusedModChanged(false, prev, nullptr));
        CHECK(gui::screens::focusedModChanged(false, prev, &cur));
        CHECK(gui::screens::focusedModChanged(true, prev, nullptr));
        CHECK_FALSE(gui::screens::focusedModChanged(true, prev, &cur)); // both valid == 0
        cur.valid = 1;
        CHECK(gui::screens::focusedModChanged(true, prev, &cur));
        prev = cur;
        cur.rack = 2;
        CHECK(gui::screens::focusedModChanged(true, prev, &cur));
        prev = cur;
        cur.track = 3;
        CHECK(gui::screens::focusedModChanged(true, prev, &cur));
        prev = cur;
        cur.rackMask = 1u;
        CHECK(gui::screens::focusedModChanged(true, prev, &cur));
        prev = cur;
        cur.rackVal01[0] += 5e-5f;
        CHECK_FALSE(gui::screens::focusedModChanged(true, prev, &cur));
        cur.rackVal01[0] += 1e-3f;
        CHECK(gui::screens::focusedModChanged(true, prev, &cur));
        prev = cur;
        cur.trackMask = 1u;
        CHECK(gui::screens::focusedModChanged(true, prev, &cur));
        prev = cur;
        cur.trackVal01[0] += 5e-5f;
        CHECK_FALSE(gui::screens::focusedModChanged(true, prev, &cur));
        cur.trackVal01[0] += 1e-3f;
        CHECK(gui::screens::focusedModChanged(true, prev, &cur));
    }

    // MixerScreen end-to-end Layer 1 (Racks) & Layer 2 (Tracks)
    {
        B7bRig rig;
        viewmodel::FocusedModSnapshot mod{};
        mod.valid = 1;
        mod.rack = 0;
        mod.track = 0;
        mod.rackMask = 0x0Fu;
        mod.rackVal01 = {0.25f, 0.5f, 0.6f, 0.75f};
        mod.trackMask = 0x0Fu;
        mod.trackVal01[0] = 0.35f;
        mod.trackVal01[1] = 0.45f;
        mod.trackVal01[2] = 0.55f;
        mod.trackVal01[3] = 0.65f;
        rig.views[std::string(viewmodel::kFocusedModView)] = &mod;

        rig.shell->state().scene = 1;
        rig.shell->state().focusedScene = 0;
        rig.shell->state().mixerLayer = 0; // Layer 1 Racks
        rig.openPage("mixer");
        // Only rack 0 gets 3 ring dots (pan, sendA, sendB) + 1 level bar
        CHECK(countFillSize(rig.dl, 4.0f, 4.0f, p.mod) == 3);
        CHECK(countFillSize(rig.dl, 26.0f, 3.0f, p.mod) == 1);
        CHECK_FALSE(rig.shell->dirty(rig.now));
        mod.rackVal01[0] = 0.8f;
        CHECK(rig.shell->dirty(rig.now));
        rig.frame(1);
        CHECK_FALSE(rig.shell->dirty(rig.now));

        // Layer 2 Tracks
        rig.shell->state().mixerLayer = 1;
        rig.frame(2);
        CHECK(countFillSize(rig.dl, 4.0f, 4.0f, p.mod) == 3);
        CHECK(countFillSize(rig.dl, 26.0f, 3.0f, p.mod) == 1);
        CHECK_FALSE(rig.shell->dirty(rig.now));
        mod.trackVal01[0] = 0.9f;
        CHECK(rig.shell->dirty(rig.now));
    }
}

// ====================================================================================================================
// 6. EffectPanel mod ticks, dirty invalidation, and stripColumn
// ====================================================================================================================
TEST_CASE("PR-B7B: EffectPanel mod ticks, dirty invalidation, and stripColumn", "[gui][b7b][effects]")
{
    const auto& p = gui::theme::palette();

    // Direct non-device EffectPanel covering Fx1, Fx2, Send, SendB, Master, paintKnobs (unmod/mod/bypass), dirty
    {
        MiniScreenHost host;
        gui::screens::FxSlotsView fxSlots{};
        for (int s = 0; s < 4; ++s)
        {
            auto& sv = fxSlots.slots[static_cast<std::size_t>(s)];
            sv.effect = "delay";
            sv.name = "DELAY";
            sv.columns = {"fx1.p1", "fx1.p2", "fx1.p3", "fx1.p4", "fx1.p5", "fx1.p6"};
        }
        fxSlots.sendB = fxSlots.slots[0];
        host.views["fx.slots"] = &fxSlots;

        viewmodel::FocusedModSnapshot mod{};
        host.views[std::string(viewmodel::kFocusedModView)] = &mod;

        const gui::BodyArgs args{{}, {}, &host};
        const auto ctx = makeCtx();

        // Check all 4 non-device slots map to expected logical slot numbers
        const struct SlotCase
        {
            gui::screens::FxSlot slot;
            bool sendB;
            std::uint16_t logical;
        } kSlots[] = {
            {gui::screens::FxSlot::Fx1, false, 0u},
            {gui::screens::FxSlot::Fx2, false, 1u},
            {gui::screens::FxSlot::Send, false,
             static_cast<std::uint16_t>(base::kTracks * base::kTrackChainMax + base::kRackBuses * base::kRackChainMax)},
            {gui::screens::FxSlot::Send, true,
             static_cast<std::uint16_t>(gui::screens::effects_detail::kSendBSlotBase)},
            {gui::screens::FxSlot::Master, false,
             static_cast<std::uint16_t>(gui::screens::effects_detail::kSendBSlotBase + base::kSendChainMax)},
        };
        for (const auto& sc : kSlots)
        {
            gui::screens::effects_detail::EffectPanel panel(args, sc.slot, sc.sendB, false);
            mod.valid = 1;
            mod.fxSlot = sc.logical;
            mod.fxMask = 0x05u; // knobs 0 and 2
            mod.fxVal01[0] = 0.25f;
            mod.fxVal01[2] = 0.75f;
            gui::ParamColumnModel col{};
            panel.stripColumn(-1, col); // out of range
            panel.stripColumn(base::kKnobs, col);
            CHECK_FALSE(col.hasModTick);
            panel.stripColumn(1, col); // inactive bit
            CHECK_FALSE(col.hasModTick);
            panel.stripColumn(0, col);
            CHECK(col.hasModTick);
            CHECK(approx(col.modValue01, 0.25f));

            gui::DrawList dl;
            panel.build(dl, ctx);
            CHECK(countFillSize(dl, 5.0f, 5.0f, p.mod) == 2);
            CHECK_FALSE(panel.dirty(0.0));

            // Small delta stays clean, > 1e-4f dirties
            mod.fxVal01[0] += 5e-5f;
            CHECK_FALSE(panel.dirty(0.0));
            mod.fxVal01[0] += 1e-3f;
            CHECK(panel.dirty(0.0));
            panel.build(dl, ctx);

            // Clearing mask or slot mismatch dirties
            mod.fxMask = 0;
            CHECK(panel.dirty(0.0));
            dl.clear();
            panel.build(dl, ctx);
            CHECK(countFillSize(dl, 5.0f, 5.0f, p.mod) == 0);
        }

        // Bypassed insert dims mod dot to 0.4f alpha
        fxSlots.slots[0].bypass = true;
        fxSlots.changes = 2;
        mod.valid = 1;
        mod.fxSlot = 0;
        mod.fxMask = 0x01u;
        mod.fxVal01[0] = 0.5f;
        gui::screens::effects_detail::EffectPanel bypassedPanel(args, gui::screens::FxSlot::Fx1, false, false);
        gui::DrawList dlByp;
        bypassedPanel.build(dlByp, ctx);
        CHECK(countFillSize(dlByp, 5.0f, 5.0f, gui::theme::withOpacity(p.mod, 0.4f)) == 1);
    }

    // Shell hosting "device.fx" routes EffectPanel::stripColumn into KnobStrip
    {
        B7bRig rig;
        gui::screens::DeviceSlotView dv{};
        dv.scope = static_cast<int>(gui::screens::DeviceScope::Track);
        dv.rack = 0;
        dv.bus = 0;
        dv.unit = 0;
        dv.capacity = base::kTrackChainMax;
        dv.globalSlot = 5;
        dv.slot.effect = "delay";
        dv.slot.name = "DELAY";
        dv.slot.columns = {"fx1.p1", "fx1.p2", "", "", "", ""};
        rig.views["fx.deviceSlot"] = &dv;

        viewmodel::FocusedModSnapshot mod{};
        mod.valid = 1;
        mod.fxSlot = 5;
        mod.fxMask = 0x03u;
        mod.fxVal01[0] = 0.3f;
        mod.fxVal01[1] = 0.7f;
        rig.views[std::string(viewmodel::kFocusedModView)] = &mod;

        rig.openPage("device.fx");
        CHECK(countFillSize(rig.dl, 3.0f, 10.0f, p.mod) == 2);
    }
}

// ====================================================================================================================
// 7. WaveformEditor, ModuleCard, RingView, and screen waveformStyle propagation
// ====================================================================================================================
TEST_CASE("PR-B7B: WaveformEditor, ModuleCard, RingView, and screens TWO TONE vs STANDARD", "[gui][b7b][waveform]")
{
    const WaveFixture wf;
    const auto ctx = makeCtx();
    const std::uint32_t col = gui::theme::trackColour(1);

    // Degenerate drawColumns guards
    {
        gui::DrawList dl;
        const auto fo = wf.floatOverview();
        gui::WaveformEditor::drawColumns(dl, fo, 0.0, 100.0, 0, 0.0f, 3.0f, 2.0f, 50.0f, 40.0f, 0, 100, col, true);
        gui::WaveformEditor::drawColumns(dl, fo, 100.0, 100.0, 10, 0.0f, 3.0f, 2.0f, 50.0f, 40.0f, 0, 100, col, true);
        CHECK(dl.commands().empty());
    }

    // All 3 paths (float raw, int16 raw, pyramid-only) + partial missing float channel
    const struct PathCase
    {
        gui::WaveOverview ov;
        int cols;
    } kPaths[] = {
        {wf.floatOverview(), 16},        // span = 64 > kMaxRmsSamples (16)
        {wf.floatOverview(), 128},       // span = 8 <= kMaxRmsSamples (16)
        {wf.partialFloatOverview(), 16}, // ch[1] == nullptr branch
        {wf.int16Overview(), 16},        // raw int16
        {wf.pyramidOnlyOverview(), 4},   // bSpan = 16 / 16
        {wf.pyramidOnlyOverview(), 32},  // bSpan <= kMaxRmsSamples
    };
    for (const auto& pc : kPaths)
    {
        gui::DrawList dlTwo, dlStd;
        gui::WaveformEditor::drawColumns(dlTwo, pc.ov, 0.0, static_cast<double>(WaveFixture::kFrames), pc.cols, 10.0f,
                                         3.0f, 1.8f, 100.0f, 60.0f, 0, WaveFixture::kFrames / 2, col, true);
        gui::WaveformEditor::drawColumns(dlStd, pc.ov, 0.0, static_cast<double>(WaveFixture::kFrames), pc.cols, 10.0f,
                                         3.0f, 1.8f, 100.0f, 60.0f, 0, WaveFixture::kFrames / 2, col, false);
        CHECK(dlTwo.commands().size() == dlStd.commands().size() * 2);
        CHECK(countAlphaBars(dlTwo, col, 0.45f) > 0);
        CHECK(countAlphaBars(dlStd, col, 0.45f) == 0);
    }

    // ModuleCard Wave thumbnail
    {
        const auto fo = wf.floatOverview();
        gui::ModuleCardModel mc;
        mc.thumb = gui::ModuleCardModel::Thumb::Wave;
        mc.colour = col;
        mc.wave = &fo;
        mc.waveFrom = 0.0;
        mc.waveTo = static_cast<double>(WaveFixture::kFrames);
        gui::DrawList dlTwo, dlStd;
        mc.twoTone = true;
        gui::ModuleCard::draw(dlTwo, ctx, mc);
        mc.twoTone = false;
        gui::ModuleCard::draw(dlStd, ctx, mc);
        CHECK(countAlphaBars(dlTwo, col, 0.45f) > 0);
        CHECK(countAlphaBars(dlStd, col, 0.45f) == 0);
    }

    // RingView twoTone vs standard
    base::capture::CaptureHub hub;
    REQUIRE(hub.ring.allocate(131072));
    {
        std::vector<float> blkL(1024, 0.2f), blkR(1024, -0.2f);
        for (std::size_t i = 0; i < blkL.size(); i += 64)
        {
            blkL[i] = 1.0f;
            blkR[i] = -1.0f;
        }
        for (int b = 0; b < 32; ++b)
            hub.ring.write(blkL.data(), blkR.data(), 1024);

        const auto& p = gui::theme::palette();
        gui::RingView rv;
        gui::LiveSamplingFeed f;
        f.ring = &hub.ring;
        f.colour = col;
        f.playing = true;
        f.ppq = 4.0;
        f.twoTone = true;
        rv.setFeed(f);
        rv.update();
        gui::DrawList dlTwo;
        rv.build(dlTwo, ctx);
        CHECK(countAlphaBars(dlTwo, p.text2, 0.45f) > 0);

        f.twoTone = false;
        rv.setFeed(f);
        gui::DrawList dlStd;
        rv.build(dlStd, ctx);
        CHECK(countAlphaBars(dlStd, p.text2, 0.45f) == 0);
    }

    // Screens propagating state.waveformStyle (0 -> TWO TONE, 1 -> STANDARD)
    {
        const auto fo = wf.floatOverview();
        gui::screens::SampleViews samples{};
        samples.tracks[0] = {&fo, WaveFixture::kFrames, 44100.0, "KICK.WAV"};
        gui::screens::SamplingView smp{};
        smp.hub = &hub;
        smp.bpm = 120.0;
        smp.ppq = 4.0;
        smp.playing = true;

        B7bRig rig;
        rig.views["samples"] = &samples;
        rig.views["sampling"] = &smp;
        rig.shell->state().selectedTrack = 1;
        const std::uint32_t trackCol = gui::theme::trackColour(1);

        // PlaybackScreen
        rig.shell->state().waveformStyle = 0;
        rig.openPage("track.playback");
        CHECK(countAlphaBars(rig.dl, trackCol, 0.45f) > 0);
        rig.shell->state().waveformStyle = 1;
        rig.frame(1);
        CHECK(countAlphaBars(rig.dl, trackCol, 0.45f) == 0);

        // SetSliceScreen
        rig.shell->state().waveformStyle = 0;
        rig.openPage("track.playback.setSlice");
        CHECK(countAlphaBars(rig.dl, trackCol, 0.45f) > 0);
        rig.shell->state().waveformStyle = 1;
        rig.frame(1);
        CHECK(countAlphaBars(rig.dl, trackCol, 0.45f) == 0);

        // SamplingEditScreen
        rig.shell->state().waveformStyle = 0;
        rig.openPage("sampling.edit");
        CHECK(countAlphaBars(rig.dl, trackCol, 0.45f) > 0);
        rig.shell->state().waveformStyle = 1;
        rig.frame(1);
        CHECK(countAlphaBars(rig.dl, trackCol, 0.45f) == 0);

        // LiveSamplingScreen
        const auto& p = gui::theme::palette();
        rig.shell->state().waveformStyle = 0;
        rig.openPage("sampling.live");
        CHECK(countAlphaBars(rig.dl, p.text2, 0.45f) > 0);
        rig.shell->state().waveformStyle = 1;
        rig.frame(1);
        CHECK(countAlphaBars(rig.dl, p.text2, 0.45f) == 0);
    }

    SECTION("WaveformEditor::sampleAt guards null channel pointers and OOB indices without crashing")
    {
        // Stereo float with valid pyramid, ch[0] != nullptr, ch[1] == nullptr, ch16 == nullptr
        // (exact crash case that previously dereferenced o.ch16[1][i] in sampleAt via exactSpan/traceAt).
        const std::array<const float*, 2> partialFloat = {wf.ch0F.data(), nullptr};
        gui::WaveOverview stereoFloatNullCh1;
        stereoFloatNullCh1.levels = wf.levels;
        stereoFloatNullCh1.frames = WaveFixture::kFrames;
        stereoFloatNullCh1.channels = 2;
        stereoFloatNullCh1.ch = partialFloat.data();
        stereoFloatNullCh1.ch16 = nullptr;

        // Stereo int16 with valid pyramid, ch == nullptr, ch16[0] != nullptr, ch16[1] == nullptr.
        const std::array<const std::int16_t*, 2> partialI16 = {wf.ch0I.data(), nullptr};
        gui::WaveOverview stereoI16NullCh1;
        stereoI16NullCh1.levels = wf.levels;
        stereoI16NullCh1.frames = WaveFixture::kFrames;
        stereoI16NullCh1.channels = 2;
        stereoI16NullCh1.ch = nullptr;
        stereoI16NullCh1.ch16 = partialI16.data();

        // Both ch == nullptr and ch16 == nullptr while channels > 0 and frames > 0.
        gui::WaveOverview nullBothRaw;
        nullBothRaw.levels = wf.levels;
        nullBothRaw.frames = WaveFixture::kFrames;
        nullBothRaw.channels = 2;
        nullBothRaw.ch = nullptr;
        nullBothRaw.ch16 = nullptr;

        auto allFinite = [](const gui::DrawList& dl) noexcept
        {
            if (dl.commands().empty())
                return false;
            for (const auto& c : dl.commands())
            {
                if (! std::isfinite(c.rect.x) || ! std::isfinite(c.rect.y) || ! std::isfinite(c.rect.w) ||
                    ! std::isfinite(c.rect.h) || c.rect.w < 0.0f || c.rect.h < 0.0f)
                    return false;
            }
            return true;
        };

        struct WindowCase
        {
            double f0;
            double f1;
            int cols;
            bool inside;
        };
        const std::array<WindowCase, 4> kWindows = {{
            {0.1, 0.9, 8, true},                                        // zoomed-in sub-frame exactSpan/traceAt
            {0.0, static_cast<double>(WaveFixture::kFrames), 64, true}, // bin-aligned full exactSpan/traceAt
            {-16.0, -0.5, 4, false},                                    // negative OOB frame window
            {static_cast<double>(WaveFixture::kFrames) + 1.0, static_cast<double>(WaveFixture::kFrames) + 16.0, 4,
             false}, // past-end OOB frame window
        }};

        const std::uint32_t dimCol = gui::theme::withOpacity(col, 0.35f);
        const std::array<gui::WaveOverview, 3> kOverviews = {stereoFloatNullCh1, stereoI16NullCh1, nullBothRaw};
        for (const auto& ov : kOverviews)
        {
            for (const auto& w : kWindows)
            {
                gui::DrawList dlTwo, dlStd;
                gui::WaveformEditor::drawColumns(dlTwo, ov, w.f0, w.f1, w.cols, 10.0f, 3.0f, 1.8f, 100.0f, 60.0f, 0,
                                                 WaveFixture::kFrames, col, true);
                gui::WaveformEditor::drawColumns(dlStd, ov, w.f0, w.f1, w.cols, 10.0f, 3.0f, 1.8f, 100.0f, 60.0f, 0,
                                                 WaveFixture::kFrames, col, false);
                CHECK(allFinite(dlTwo));
                CHECK(allFinite(dlStd));
                CHECK(dlStd.commands().size() == static_cast<std::size_t>(w.cols));
                CHECK(dlTwo.commands().size() == static_cast<std::size_t>(w.cols) * 2);
                const std::uint32_t expectedBase = w.inside ? col : dimCol;
                CHECK(countAlphaBars(dlTwo, expectedBase, 0.45f) == w.cols);
                CHECK(countAlphaBars(dlStd, expectedBase, 0.45f) == 0);
            }

            // Also verify zoomed-in WaveformEditor::drawEditor hits exactSpan/traceAt/sampleAt cleanly.
            gui::WaveformModel m;
            m.overview = &ov;
            m.frames = WaveFixture::kFrames;
            m.start = 0;
            m.end = WaveFixture::kFrames;
            m.zoomX = 2048.0; // windowLength = 0.5 frames, wholly within (0, 1)
            m.zoomCentre = 0.0005;
            m.colour = col;
            gui::DrawList dlEdTwo, dlEdStd;
            m.twoTone = true;
            gui::WaveformEditor::drawEditor(dlEdTwo, ctx, {0.0f, 0.0f, 320.0f, 180.0f}, m);
            m.twoTone = false;
            gui::WaveformEditor::drawEditor(dlEdStd, ctx, {0.0f, 0.0f, 320.0f, 180.0f}, m);
            CHECK(allFinite(dlEdTwo));
            CHECK(allFinite(dlEdStd));
            CHECK(countAlphaBars(dlEdTwo, col, 0.45f) > 0);
            CHECK(countAlphaBars(dlEdStd, col, 0.45f) == 0);
        }
    }
}

// ====================================================================================================================
// 8. HomeScreen / TrackGrid and TrackMenu marquee & twoTone wiring
// ====================================================================================================================
TEST_CASE("PR-B7B: HomeScreen TrackGrid and TrackMenu marquee and waveformStyle wiring", "[gui][b7b][home][trackmenu]")
{
    const WaveFixture wf;
    const auto fo = wf.floatOverview();
    B7bRig rig;
    rig.shell->state().scene = 1;
    rig.shell->state().selectedTrack = 1;
    rig.shell->state().racks[0].name.set("VERY LONG RACK NAME");
    rig.shell->state().tracks[0].hasContent = true;
    rig.shell->state().tracks[0].name = "EXTREMELY LONG SAMPLE TRACK NAME.WAV";

    // HomeScreen: Rack focus marquee
    rig.shell->state().focusedScene = -1;
    rig.shell->state().previewRack = 0;
    rig.shell->state().scrollNames = true;
    rig.shell->state().reduceMotion = false;
    rig.openPage("home", 3);
    const auto* rackMarq = findTextContaining(rig.dl, "VERY LONG RACK NAME");
    REQUIRE(rackMarq != nullptr);
    CHECK(rackMarq->clip.w > 0.0f);
    CHECK(rig.shell->dirty(rig.now));

    auto hasClippedTextContaining = [&](std::string_view needle) noexcept
    {
        for (const auto& c : rig.dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && c.clip.w > 0.0f &&
                rig.dl.textOf(c).find(needle) != std::string_view::npos)
                return true;
        return false;
    };

    rig.shell->state().scrollNames = false;
    rig.frame(2);
    CHECK_FALSE(hasClippedTextContaining("VERY LONG RACK NAME"));
    CHECK_FALSE(rig.shell->dirty(rig.now));

    // HomeScreen: Track focus marquee
    rig.shell->state().focusedScene = 0;
    rig.shell->state().scrollNames = true;
    rig.shell->state().reduceMotion = false;
    rig.frame(2);
    const auto* trkMarq = findTextContaining(rig.dl, "EXTREMELY LONG SAMPLE");
    REQUIRE(trkMarq != nullptr);
    CHECK(trkMarq->clip.w > 0.0f);
    CHECK(rig.shell->dirty(rig.now));

    rig.shell->state().reduceMotion = true;
    rig.frame(2);
    CHECK_FALSE(rig.shell->dirty(rig.now));

    // TrackMenu: Band 1 marquee + playback card twoTone + device chain marquee + plugin card marquee
    gui::screens::SampleViews samples{};
    samples.tracks[0] = {&fo, WaveFixture::kFrames, 44100.0, "KICK.WAV"};
    rig.views["samples"] = &samples;

    gui::screens::DeviceChainView dc{};
    dc.changes = 1;
    dc.scopes[2].capacity = base::kTrackChainMax;
    dc.scopes[2].slots[0].effect = "delay";
    dc.scopes[2].slots[0].name = "SUPER LONG STEREO TAPE DELAY EFFECT";
    rig.views["device.chain"] = &dc;

    const std::uint32_t trackCol = gui::theme::trackColour(1);
    rig.shell->state().tracks[0].typeBadge = "SMPL";
    rig.values.set("track.type", 0u, 0.0f);
    rig.shell->state().scrollNames = true;
    rig.shell->state().reduceMotion = false;
    rig.shell->state().waveformStyle = 0;
    rig.openPage("track.menu", 3);
    CHECK(countAlphaBars(rig.dl, trackCol, 0.45f) > 0);
    const auto* band1Marq = findTextContaining(rig.dl, "EXTREMELY LONG SAMPLE");
    REQUIRE(band1Marq != nullptr);
    CHECK(band1Marq->clip.w > 0.0f);
    const auto* fxMarq = findTextContaining(rig.dl, "SUPER LONG STEREO TAPE");
    REQUIRE(fxMarq != nullptr);
    CHECK(fxMarq->clip.w > 0.0f);
    CHECK(rig.shell->dirty(rig.now));

    rig.shell->state().waveformStyle = 1;
    rig.shell->state().scrollNames = false;
    rig.frame(2);
    CHECK(countAlphaBars(rig.dl, trackCol, 0.45f) == 0);
    CHECK_FALSE(rig.shell->dirty(rig.now));

    // TrackMenu plugin card marquee
    gui::popups::PluginSelectView pv{};
    pv.currentName = "EXTRAORDINARILY LONG SYNTHESIZER PLUGIN NAME";
    rig.views["plugin.select"] = &pv;
    rig.shell->state().tracks[0].typeBadge = "PLUG";
    rig.values.set("track.type", 0u, 4.0f);
    rig.shell->state().scrollNames = true;
    rig.shell->state().reduceMotion = false;
    rig.frame(2);
    const auto* plugMarq = findTextContaining(rig.dl, "EXTRAORDINARILY LONG SYNTH");
    REQUIRE(plugMarq != nullptr);
    CHECK(plugMarq->clip.w > 0.0f);

    rig.shell->state().reduceMotion = true;
    rig.frame(2);
    CHECK_FALSE(hasClippedTextContaining("EXTRAORDINARILY LONG SYNTH"));
}

// ====================================================================================================================
// 9. UTILITY -> DISPLAY rows: WAVEFORM STYLE & SCROLL NAMES
// ====================================================================================================================
TEST_CASE("PR-B7B: UTILITY DISPLAY exposes and edits WAVEFORM STYLE and SCROLL NAMES", "[gui][b7b][utility][display]")
{
    const auto* wfSpec = u::findSetting("display.waveformStyle");
    const auto* scSpec = u::findSetting("display.scrollNames");
    REQUIRE(wfSpec != nullptr);
    REQUIRE(scSpec != nullptr);
    CHECK(wfSpec->defaultValue == 0.0f);
    CHECK(scSpec->defaultValue == 1.0f);

    auto fmt = [](const gui::ColumnSpec& c, float v)
    {
        char buf[32]{};
        const int n = c.formatValue(v, buf, static_cast<int>(sizeof buf));
        return n > 0 ? std::string(buf, static_cast<std::size_t>(n)) : std::string();
    };
    CHECK(fmt(wfSpec->column, 0.0f) == "TWO TONE");
    CHECK(fmt(wfSpec->column, 1.0f) == "STANDARD");
    CHECK(fmt(scSpec->column, 0.0f) == "OFF");
    CHECK(fmt(scSpec->column, 1.0f) == "ON");

    B7bRig rig;
    const auto labels = u::rowLabels("utility.display", rig.values, nullptr);
    CHECK(std::find(labels.begin(), labels.end(), "WAVEFORM STYLE") != labels.end());
    CHECK(std::find(labels.begin(), labels.end(), "SCROLL NAMES") != labels.end());

    rig.openPage("utility.display");
    CHECK(hasText(rig.dl, "WAVEFORM STYLE"));
    CHECK(hasText(rig.dl, "TWO TONE"));
    CHECK(hasText(rig.dl, "SCROLL NAMES"));
    CHECK(hasText(rig.dl, "ON"));

    auto editRow = [&](std::string_view label, int detents, bool alreadyFocused)
    {
        float y = rig.labelY(label);
        for (int i = 0; y < 0.0f && i < 20; ++i)
        {
            rig.send(Kind::Turn, hal::Control::Selector, 1);
            y = rig.labelY(label);
        }
        REQUIRE(y >= 0.0f);
        if (! alreadyFocused)
            rig.tap(500.0f, y);
        rig.tap(500.0f, y);
        rig.send(Kind::Turn, hal::Control::Selector, detents);
        rig.send(Kind::Press, hal::Control::SelectorPush);
        rig.send(Kind::Release, hal::Control::SelectorPush);
    };

    editRow("WAVEFORM STYLE", 1, false);
    CHECK(rig.values.get("display.waveformStyle", 0u) == 1.0f);
    CHECK(rig.shell->state().waveformStyle == 1);
    CHECK(hasText(rig.dl, "STANDARD"));

    editRow("WAVEFORM STYLE", -1, true);
    CHECK(rig.values.get("display.waveformStyle", 0u) == 0.0f);
    CHECK(rig.shell->state().waveformStyle == 0);
    CHECK(hasText(rig.dl, "TWO TONE"));

    editRow("SCROLL NAMES", -1, false);
    CHECK(rig.values.get("display.scrollNames", 0u) == 0.0f);
    CHECK_FALSE(rig.shell->state().scrollNames);
    CHECK(hasText(rig.dl, "OFF"));

    editRow("SCROLL NAMES", 1, true);
    CHECK(rig.values.get("display.scrollNames", 0u) == 1.0f);
    CHECK(rig.shell->state().scrollNames);
    CHECK(hasText(rig.dl, "ON"));
}
