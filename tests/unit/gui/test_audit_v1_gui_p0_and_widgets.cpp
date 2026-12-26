// Wave 2B Audit v1 Regression Suite — GUI P0 UAFs & Widget Hardening (app::gui — tests_gui):
//   - P0-02 (ASan UAF): LfoBody slot picker (openSlotPicker) and makeLfoDestination deep-copy target label/group
//            strings; mutating/freeing backing target strings (simulating pad switch clearing LfoPart::ownedTargets)
//            before ListPopup::build() produces valid labels with zero ASan UAF.
//   - P0-03 (ASan UAF): RenderBody (RenderAudio) blocking Progress popup prevents Shell::open("utility")
//            (returns false), and destroying RenderBody then invoking ProgressRequest::onCancel causes zero ASan UAF.
//   - P1-16 & P2-28: WaveformEditor::drawColumns with channels=2, ch[1]==nullptr on an unaligned window and with
//            framesPerBin <= 0 / NaN / Inf levels never crashes or divides by zero.
//   - P1-25: TrackPanel::envelopeModel reads env.decay and env.sustain so isAdsrActive() is true when ADSR is
//            configured (verified via rendered AMP ENVELOPE card footer on "track.menu").
//   - P2-29: RingView::xOf with sampleRate == 0 (and non-positive rates) remains finite.
//   - P2-30: TrackTile::middleTruncate with multi-byte UTF-8 and empty string never emits truncated/invalid UTF-8.
#include "gui/core/Columns.h"
#include "gui/core/CommandIds.h"
#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/render/DrawList.h"
#include "gui/screens/Screens.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/screens/render/RenderColumns.h"
#include "gui/screens/render/RenderHost.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/Progress.h"
#include "gui/widgets/RingView.h"
#include "gui/widgets/TrackTile.h"
#include "gui/widgets/WaveformEditor.h"
#include "hal/Controls.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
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
using Kind = hal::ControlEvent::Kind;

float monoMeasure(gui::TextStyleId, std::string_view text) noexcept
{
    return 8.0f * static_cast<float>(text.size());
}

hal::ControlEvent touchAt(std::int16_t phase, float cx, float cy) noexcept
{
    hal::ControlEvent e{};
    e.kind = Kind::Touch;
    e.control = hal::Control::Screen;
    e.value = phase;
    e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
    e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
    return e;
}

bool drawListContainsText(const gui::DrawList& dl, std::string_view needle) noexcept
{
    for (const auto& cmd : dl.commands())
    {
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd).find(needle) != std::string_view::npos)
            return true;
    }
    return false;
}

// Strict RFC 3629 UTF-8 validator: rejects truncated sequences, stray continuations, overlongs, and surrogates.
bool isValidUtf8(std::string_view s) noexcept
{
    std::size_t i = 0;
    while (i < s.size())
    {
        const auto b0 = static_cast<unsigned char>(s[i]);
        if (b0 < 0x80u)
        {
            ++i;
            continue;
        }
        if (b0 >= 0xC2u && b0 <= 0xDFu)
        {
            if (i + 1 >= s.size())
                return false;
            const auto b1 = static_cast<unsigned char>(s[i + 1]);
            if ((b1 & 0xC0u) != 0x80u)
                return false;
            i += 2;
            continue;
        }
        if (b0 >= 0xE0u && b0 <= 0xEFu)
        {
            if (i + 2 >= s.size())
                return false;
            const auto b1 = static_cast<unsigned char>(s[i + 1]);
            const auto b2 = static_cast<unsigned char>(s[i + 2]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u)
                return false;
            if (b0 == 0xE0u && b1 < 0xA0u)
                return false; // overlong
            if (b0 == 0xEDu && b1 >= 0xA0u)
                return false; // UTF-16 surrogate
            i += 3;
            continue;
        }
        if (b0 >= 0xF0u && b0 <= 0xF4u)
        {
            if (i + 3 >= s.size())
                return false;
            const auto b1 = static_cast<unsigned char>(s[i + 1]);
            const auto b2 = static_cast<unsigned char>(s[i + 2]);
            const auto b3 = static_cast<unsigned char>(s[i + 3]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u)
                return false;
            if (b0 == 0xF0u && b1 < 0x90u)
                return false; // overlong
            if (b0 == 0xF4u && b1 > 0x8Fu)
                return false; // > U+10FFFF
            i += 4;
            continue;
        }
        return false;
    }
    return true;
}

class AuditParamSource final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto* c = gui::columns::find(key))
            return c;
        if (const auto* r = gui::screens::renderColumn(key))
            return r;
        if (const auto* s = gui::screens::utility::findSetting(key))
            return &s->column;
        return nullptr;
    }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (const auto it = vals_.find({std::string(key), scope}); it != vals_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        if (const auto* r = gui::screens::renderColumn(key); r != nullptr)
            return gui::screens::renderDefault(key);
        if (const auto* s = gui::screens::utility::findSetting(key))
            return s->defaultAt(scope);
        return 0.0f;
    }
    void set(std::string_view key, std::uint16_t scope, float v) override { vals_[{std::string(key), scope}] = v; }

private:
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
};

class FakeRenderHost final : public gui::screens::RenderHost
{
public:
    std::vector<gui::screens::RenderRequest> requests;
    gui::screens::RenderStatus st{};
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
    const gui::screens::RenderStatus& status() const override { return st; }
    std::string_view destinationName(bool external) const override
    {
        return external ? "USB" : "Library / RenderedAudio";
    }
    std::uint8_t availableMixOutputs() const noexcept override { return 0x0Fu; }
};

class CaptureProgressHost final : public gui::ScreenHost
{
public:
    AuditParamSource params;
    gui::UiState uiState{};
    gui::EngineFeeds engineFeeds{};
    gui::ScreenSpec spec{.id = "project.renderAudio",
                         .title = "RENDER AUDIO",
                         .parent = "project",
                         .body = gui::BodyTemplate::Grid,
                         .contextBar = gui::ContextBarKind::Menu,
                         .rail = {},
                         .bodyComponent = "RenderAudio",
                         .strip = {"RENDER AUDIO", {}, 0},
                         .meter = params::MeterBusId::Count_,
                         .featureFlag = {},
                         .modal = false};
    const void* renderViewPtr = nullptr;
    std::optional<gui::ProgressRequest> capturedRequest;
    std::unique_ptr<gui::Progress> ownedProgress;

    using gui::ScreenHost::open;
    using gui::ScreenHost::showToast;
    bool open(std::string_view) override { return false; }
    void back() override {}
    void home() override {}
    void selectTrack(int t) override { uiState.selectedTrack = t; }
    void bindStrip(const gui::StripSpec*) override {}
    void showToast(std::string_view) override {}
    void dragColumn(int) override {}
    bool command(const gui::UiCommand&) override { return false; }
    const void* view(std::string_view name) const override { return name == "render" ? renderViewPtr : nullptr; }
    gui::UiState& state() override { return uiState; }
    const gui::EngineFeeds& feeds() const override { return engineFeeds; }
    gui::ParamSource& values() override { return params; }
    const gui::ScreenSpec& current() const override { return spec; }

    gui::Progress* showProgress(gui::ProgressRequest req) override
    {
        capturedRequest = req;
        ownedProgress = std::make_unique<gui::Progress>(std::move(req));
        return ownedProgress.get();
    }
};

struct GuiRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    AuditParamSource values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<gui::UiCommand> commands;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 1000.0;

    GuiRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &monoMeasure;
        cfg.views = [this](std::string_view name) -> const void*
        {
            const auto it = views.find(name);
            return it == views.end() ? nullptr : it->second;
        };
        cfg.commands = [this](const gui::UiCommand& c)
        {
            commands.push_back(c);
            return true;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }

    ~GuiRig() { shell.reset(); }

    void frame()
    {
        dl.clear();
        shell->frame(dl, now += 50.0);
    }

    void tapCanvas(float cx, float cy)
    {
        shell->dispatch(touchAt(gui::touch::kDown, cx, cy), now += 10.0);
        shell->dispatch(touchAt(gui::touch::kUp, cx, cy), now += 10.0);
    }
};
} // namespace

TEST_CASE("audit-v1 P0-02 (ASan UAF): LfoBody slot picker and makeLfoDestination survive cleared backing strings",
          "[gui][audit-v1][p0-02][lfo][uaf]")
{
    GuiRig rig;
    // Use long (> 48-byte, non-SSO heap-allocated) strings so freeing backing triggers immediate ASan UAF if unowned.
    const std::string kLongGroup = "DYNAMIC_CLAP_FILTER_BANK_GROUP_NON_SSO_OWNED_0001";
    const std::string kLongLabel0 = "NONE_TARGET_SENTINEL_LONG_HEAP_BACKING_STRING_0000";
    const std::string kLongLabel1 = "FX1_CLAP_PROPHET_RESONANT_CUTOFF_FREQ_LONG_LABEL_1";

    auto backing = std::make_unique<std::vector<std::string>>();
    backing->push_back(kLongGroup);
    backing->push_back(kLongLabel0);
    backing->push_back(kLongLabel1);

    std::vector<gui::screens::LfoTarget> targetRows;
    targetRows.push_back({(*backing)[1], -1, {}, {}, 0, 0});
    targetRows.push_back({(*backing)[2], -1, (*backing)[0], "clap.fx:0:42", 0, 42});

    gui::screens::LfoTargetsView lfoView{};
    lfoView.targets = targetRows;
    lfoView.current = 1;
    lfoView.none = false;
    lfoView.slots[0].active = true;
    lfoView.slots[0].targetIndex = 1;
    lfoView.slots[0].label = (*backing)[2];
    rig.views["lfo.targets"] = &lfoView;

    SECTION("LfoBody::openSlotPicker owns target labels after backing strings are poisoned and freed")
    {
        REQUIRE(rig.shell->open("track.lfo"));
        rig.frame();

        // Tap slot 0 destination rect ({772, 244, 356, 44}) to invoke LfoBody::openSlotPicker.
        rig.tapCanvas(772.0f + 120.0f, 244.0f + 22.0f);
        REQUIRE(rig.shell->popupDepth() == 1);
        auto* popup = dynamic_cast<gui::ListPopup*>(rig.shell->topPopup());
        REQUIRE(popup != nullptr);

        // Simulate pad switch clearing/freeing LfoPart::ownedTargets while ListPopup stays open.
        for (auto& s : *backing)
            std::fill(s.begin(), s.end(), 'Z');
        backing->clear();
        backing.reset();
        targetRows.clear();
        lfoView.targets = {};

        gui::DrawList popupDl;
        gui::FocusState focus{};
        const gui::TextMeasure measure = &monoMeasure;
        const auto style = gui::theme::defaultStyle();
        const gui::UiContext ctx{gui::theme::palette(0), measure, rig.now, focus, style};
        popup->build(popupDl, ctx);

        CHECK(drawListContainsText(popupDl, kLongGroup));
        CHECK(drawListContainsText(popupDl, kLongLabel1));

        // Choosing from the popup after backing destruction still dispatches kLfoSetTarget cleanly.
        popup->choose();
        REQUIRE_FALSE(rig.commands.empty());
        CHECK(rig.commands.back().id == gui::cmd::kLfoSetTarget);
    }

    SECTION("makeLfoDestination owns target labels after backing strings are poisoned and freed")
    {
        REQUIRE(rig.shell->open("track.lfo"));
        rig.frame();
        REQUIRE(rig.shell->open("lfo.destination"));
        REQUIRE(rig.shell->popupDepth() == 1);
        auto* popup = dynamic_cast<gui::ListPopup*>(rig.shell->topPopup());
        REQUIRE(popup != nullptr);

        for (auto& s : *backing)
            std::fill(s.begin(), s.end(), 'Q');
        backing->clear();
        backing.reset();
        targetRows.clear();
        lfoView.targets = {};

        gui::DrawList popupDl;
        gui::FocusState focus{};
        const gui::TextMeasure measure = &monoMeasure;
        const auto style = gui::theme::defaultStyle();
        const gui::UiContext ctx{gui::theme::palette(0), measure, rig.now, focus, style};
        popup->build(popupDl, ctx);

        CHECK(drawListContainsText(popupDl, kLongGroup));
        CHECK(drawListContainsText(popupDl, kLongLabel1));
    }
}

TEST_CASE("audit-v1 P0-03 (ASan UAF): RenderBody blocking Progress blocks Shell::open and safe onCancel after destroy",
          "[gui][audit-v1][p0-03][render][uaf]")
{
    SECTION("Blocking Progress popup rejects Shell::open(\"utility\") and Shell::home()")
    {
        GuiRig rig;
        FakeRenderHost fakeHost;
        gui::screens::RenderView rv{&fakeHost};
        rig.views["render"] = &rv;

        REQUIRE(rig.shell->open("project.renderAudio"));
        rig.frame();

        // Tap RENDER button (kRender = {1056, 556, 192, 88}).
        rig.tapCanvas(1056.0f + 96.0f, 556.0f + 44.0f);
        REQUIRE(fakeHost.requests.size() == 1);
        REQUIRE(rig.shell->popupDepth() == 1);
        REQUIRE(rig.shell->topPopup() != nullptr);
        CHECK(rig.shell->topPopup()->blocksHome());

        // P0-03: Navigating to another screen while blocking Progress is active MUST be blocked.
        CHECK_FALSE(rig.shell->open("utility"));
        CHECK(rig.shell->current().id == "project.renderAudio");

        rig.shell->home();
        CHECK(rig.shell->current().id == "project.renderAudio");
    }

    SECTION("Destroying RenderBody before invoking ProgressRequest::onCancel causes zero ASan UAF")
    {
        gui::ScreenRegistry screens;
        gui::BodyRegistry bodies;
        gui::screens::registerAll(screens, bodies);

        const auto makeRender = bodies.find("RenderAudio");
        REQUIRE(makeRender != nullptr);

        FakeRenderHost fakeHost;
        gui::screens::RenderView rv{&fakeHost};
        CaptureProgressHost host;
        host.renderViewPtr = &rv;

        auto renderBody = makeRender(host.spec, gui::BodyArgs{{16.0f, 128.0f, 1248.0f, 528.0f}, {}, &host});
        REQUIRE(renderBody != nullptr);

        gui::FocusState focus{};
        const gui::TextMeasure measure = &monoMeasure;
        const auto style = gui::theme::defaultStyle();
        gui::UiContext ctx{gui::theme::palette(0), measure, 1000.0, focus, style};
        const auto pressRender = touchAt(gui::touch::kDown, 1056.0f + 96.0f, 556.0f + 44.0f);
        REQUIRE(renderBody->handle(pressRender, ctx));
        REQUIRE(fakeHost.requests.size() == 1);
        REQUIRE(host.capturedRequest.has_value());
        REQUIRE(host.capturedRequest->onCancel != nullptr);

        // Destroy RenderBody FIRST while keeping the captured onCancel closure alive.
        renderBody.reset();

        // Invoking onCancel after RenderBody destruction must NOT dereference freed RenderBody members (zero UAF).
        host.capturedRequest->onCancel();
        CHECK(fakeHost.cancels == 1);
    }
}

TEST_CASE("audit-v1 P1-16 & P2-28: WaveformEditor::drawColumns handles null ch[1] and non-positive framesPerBin",
          "[gui][audit-v1][p1-16][p2-28][waveform]")
{
    gui::DrawList dl;

    SECTION("P1-16: channels=2 with ch[1]==nullptr on unaligned window (float and int16)")
    {
        constexpr std::int64_t kFrames = 100;
        std::array<float, kFrames> ch0{};
        std::array<std::int16_t, kFrames> ch0i16{};
        for (std::size_t i = 0; i < ch0.size(); ++i)
        {
            const float s = std::sin(static_cast<float>(i) * 0.25f) * 0.75f;
            ch0[i] = s;
            ch0i16[i] = static_cast<std::int16_t>(s * 30000.0f);
        }

        constexpr std::int64_t kBins = 25; // 100 / 4
        std::array<float, kBins> mins{};
        std::array<float, kBins> maxs{};
        mins.fill(-0.75f);
        maxs.fill(0.75f);
        const std::array<gui::WaveOverview::Level, 1> levels{{{mins.data(), maxs.data(), kBins, 4.0}}};

        // Float planar with ch[1] == nullptr.
        const std::array<const float*, 2> floatChans{ch0.data(), nullptr};
        gui::WaveOverview ovFloat{};
        ovFloat.levels = levels;
        ovFloat.frames = kFrames;
        ovFloat.ch = floatChans.data();
        ovFloat.channels = 2;

        dl.clear();
        gui::WaveformEditor::drawColumns(dl, ovFloat, 3.25, 97.75, 24, 200.0f, 3.0f, 2.0f, 300.0f, 100.0f, 10, 90,
                                         0xFFFF8800u, true);
        CHECK_FALSE(dl.commands().empty());
        for (const auto& c : dl.commands())
        {
            CHECK(std::isfinite(c.rect.x));
            CHECK(std::isfinite(c.rect.y));
            CHECK(std::isfinite(c.rect.w));
            CHECK(std::isfinite(c.rect.h));
        }

        // Two-tone disabled path as well.
        dl.clear();
        gui::WaveformEditor::drawColumns(dl, ovFloat, 1.3, 98.6, 16, 200.0f, 3.0f, 2.0f, 300.0f, 100.0f, 0, kFrames,
                                         0xFFFF8800u, false);
        CHECK_FALSE(dl.commands().empty());

        // Int16 planar with ch16[1] == nullptr.
        const std::array<const std::int16_t*, 2> int16Chans{ch0i16.data(), nullptr};
        gui::WaveOverview ovInt16{};
        ovInt16.levels = levels;
        ovInt16.frames = kFrames;
        ovInt16.ch16 = int16Chans.data();
        ovInt16.channels = 2;

        dl.clear();
        gui::WaveformEditor::drawColumns(dl, ovInt16, 2.75, 96.25, 20, 200.0f, 3.0f, 2.0f, 300.0f, 100.0f, 0, kFrames,
                                         0xFF00CCFFu, true);
        CHECK_FALSE(dl.commands().empty());
    }

    SECTION("P2-28: framesPerBin <= 0, NaN, or Inf never divides by zero or emits non-finite geometry")
    {
        std::array<float, 8> mins{};
        std::array<float, 8> maxs{};
        mins.fill(-0.5f);
        maxs.fill(0.5f);

        const std::array<gui::WaveOverview::Level, 4> badLevels{{
            {mins.data(), maxs.data(), 8, 0.0},
            {mins.data(), maxs.data(), 8, -4.0},
            {mins.data(), maxs.data(), 8, std::numeric_limits<double>::quiet_NaN()},
            {mins.data(), maxs.data(), 8, std::numeric_limits<double>::infinity()},
        }};

        gui::WaveOverview badOv{};
        badOv.levels = badLevels;
        badOv.frames = 64;

        dl.clear();
        gui::WaveformEditor::drawColumns(dl, badOv, 0.0, 64.0, 16, 200.0f, 3.0f, 2.0f, 300.0f, 100.0f, 0, 64,
                                         0xFFFFFFFFu, true);
        CHECK(dl.commands().empty());

        // Mixed bad + valid level: skips framesPerBin <= 0 and renders finite columns from the valid level.
        const std::array<gui::WaveOverview::Level, 2> mixedLevels{{
            {mins.data(), maxs.data(), 8, 0.0},
            {mins.data(), maxs.data(), 8, 8.0},
        }};
        gui::WaveOverview mixedOv{};
        mixedOv.levels = mixedLevels;
        mixedOv.frames = 64;

        dl.clear();
        gui::WaveformEditor::drawColumns(dl, mixedOv, 0.0, 64.0, 16, 200.0f, 3.0f, 2.0f, 300.0f, 100.0f, 0, 64,
                                         0xFFFFFFFFu, true);
        CHECK_FALSE(dl.commands().empty());
        for (const auto& c : dl.commands())
        {
            CHECK(std::isfinite(c.rect.x));
            CHECK(std::isfinite(c.rect.y));
            CHECK(std::isfinite(c.rect.w));
            CHECK(std::isfinite(c.rect.h));
        }
    }
}

TEST_CASE("audit-v1 P1-25: TrackPanel::envelopeModel reads env.decay and env.sustain so isAdsrActive() is true",
          "[gui][audit-v1][p1-25][trackmenu][adsr]")
{
    GuiRig rig;
    const std::uint16_t track0Scope = rig.shell->state().trackScope(1);

    // 1. AHR compatibility defaults (decay=0, sustain=127): isAdsrActive() is false -> footer shows "A:10  R:40".
    rig.values.set("env.attack", track0Scope, 10.0f);
    rig.values.set("env.hold", track0Scope, 128.0f);
    rig.values.set("env.decay", track0Scope, 0.0f);
    rig.values.set("env.sustain", track0Scope, 127.0f);
    rig.values.set("env.release", track0Scope, 40.0f);

    REQUIRE(rig.shell->open("track.menu"));
    rig.frame();
    CHECK(drawListContainsText(rig.dl, "A:10  R:40"));
    CHECK_FALSE(drawListContainsText(rig.dl, "D:0 S:127"));

    // 2. ADSR configured (decay=32, sustain=64): TrackPanel::envelopeModel reads both -> isAdsrActive() is true.
    rig.values.set("env.decay", track0Scope, 32.0f);
    rig.values.set("env.sustain", track0Scope, 64.0f);
    rig.frame();
    CHECK(drawListContainsText(rig.dl, "A:10 D:32 S:64 R:40"));

    // 3. Sustain < 127 alone (decay=0, sustain=80) also activates ADSR mode.
    rig.values.set("env.decay", track0Scope, 0.0f);
    rig.values.set("env.sustain", track0Scope, 80.0f);
    rig.frame();
    CHECK(drawListContainsText(rig.dl, "A:10 D:0 S:80 R:40"));
}

TEST_CASE("audit-v1 P2-29: RingView::xOf remains finite when sampleRate == 0 or negative",
          "[gui][audit-v1][p2-29][ringview]")
{
    gui::RingView rv;
    gui::LiveSamplingFeed feed{};
    feed.sampleRate = 0.0;
    feed.bpm = 120.0;
    rv.setFeed(feed);

    CHECK(std::isfinite(rv.framesPerColumn()));
    CHECK(rv.framesPerColumn() > 0.0);
    CHECK(std::isfinite(rv.xOf(0)));
    CHECK(std::isfinite(rv.xOf(44100)));
    CHECK(std::isfinite(rv.xOf(-44100)));

    feed.sampleRate = -48000.0;
    feed.bpm = 0.0;
    rv.setFeed(feed);
    CHECK(std::isfinite(rv.framesPerColumn()));
    CHECK(rv.framesPerColumn() > 0.0);
    CHECK(std::isfinite(rv.xOf(12345)));
    CHECK(rv.peakAt(12345) == -1.0f);
}

TEST_CASE("audit-v1 P2-30: TrackTile::middleTruncate preserves valid UTF-8 for multi-byte strings and empty input",
          "[gui][audit-v1][p2-30][tracktile][utf8]")
{
    char buf[128]{};

    // Empty string returns empty cleanly across all widths including 0.
    CHECK(gui::TrackTile::middleTruncate("", 0.0f, gui::TextStyleId::Title, &monoMeasure, buf, sizeof buf).empty());
    CHECK(gui::TrackTile::middleTruncate("", 100.0f, gui::TextStyleId::Title, &monoMeasure, buf, sizeof buf).empty());

    // 2-byte (Latin accented), 3-byte (CJK), 4-byte (emoji), and mixed UTF-8 inputs across extreme tight widths.
    const std::array<std::string_view, 5> samples{
        "Caf\xC3\xA9_Pi\xC3\xB1"
        "a_Colada_\xC3\x9C"
        "ber",                                                                      // 2-byte UTF-8
        "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xE3\x83\x89\xE3\x83\xA9\xE3\x83\xA0", // 3-byte CJK
        "\xF0\x9F\xA5\x81\xF0\x9F\x8E\x9B\xF0\x9F\x94\xA5\xF0\x9F\x8E\xB9",         // 4-byte emoji
        "\xE2\x80\xA6",                                                             // single 3-byte ellipsis
        "A\xC3\xA9\xE6\x97\xA5\xF0\x9F\xA5\x81"
        "Z", // mixed 1/2/3/4-byte
    };
    const std::array<float, 7> widths{0.0f, 1.0f, 4.0f, 8.0f, 24.0f, 48.0f, 80.0f};

    for (const auto sample : samples)
    {
        REQUIRE(isValidUtf8(sample));
        for (const float maxW : widths)
        {
            CAPTURE(sample, maxW);
            const auto out =
                gui::TrackTile::middleTruncate(sample, maxW, gui::TextStyleId::Title, &monoMeasure, buf, sizeof buf);
            CHECK_FALSE(out.empty());
            CHECK(isValidUtf8(out));
        }
    }
}
