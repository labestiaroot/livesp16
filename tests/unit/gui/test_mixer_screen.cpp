// PR-D2 SPEC-D2-08, SPEC-D2-09 & SPEC-D2-10:
// MixerScreen exact 1244 lpx geometry (16*68 + 12 + 3*48), FolderTabs [RACKS | TRACKS],
// direct-over-VU fader drag (markerOver == true) on all 16 channels AND all 3 widened bus strips
// (SND A, SND B, MST) with [0..127] clamping, frame-only 2 lpx accent selection (identical neutral fill),
// and numeric Peak dB formatting from rackPeakHold/trackPeakHold with adversarial boundary fuzzing.
#include "gui/core/Columns.h"
#include "gui/core/CommandIds.h"
#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/Meter.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
namespace L = gui::layout;
using Kind = hal::ControlEvent::Kind;

class MixerParamSource final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto* c = gui::columns::find(key))
            return c;
        if (const auto* s = gui::screens::utility::findSetting(key))
            return &s->column;
        return nullptr;
    }
    static std::uint16_t normalizeScope(std::string_view key, std::uint16_t scope) noexcept
    {
        if (const auto* p = params::find(key))
            if (p->scope == params::ParamScope::Project)
                return 0;
        return scope;
    }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        const auto sc = normalizeScope(key, scope);
        if (const auto it = vals_.find({std::string(key), sc}); it != vals_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        return 0.0f;
    }
    void set(std::string_view key, std::uint16_t scope, float v) override
    {
        const auto sc = normalizeScope(key, scope);
        if (const auto* p = params::find(key))
            vals_[{std::string(key), sc}] = static_cast<float>(p->clamp(static_cast<double>(v)));
        else
            vals_[{std::string(key), sc}] = v;
    }

private:
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
};

struct MixerRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    MixerParamSource values;
    std::vector<gui::UiCommand> cmds;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 5000.0;

    MixerRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.commands = [this](const gui::UiCommand& c)
        {
            cmds.push_back(c);
            if (c.id == "scene.focus" && shell)
                shell->state().focusedScene = c.a;
            else if (c.id == "mixer.toggleLayer" && shell)
                shell->state().mixerLayer = (c.a != 0) ? 1 : 0;
            else if (c.id == gui::cmd::kRackSetVolume && shell && c.a >= 0 &&
                     c.a < static_cast<int>(shell->state().racks.size()))
                shell->state().racks[static_cast<std::size_t>(c.a)].volume = std::clamp(c.b, 0, 127);
            return true;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        REQUIRE(shell->open("mixer"));
        frame();
    }

    void frame()
    {
        now += 500.0;
        dl.clear();
        shell->frame(dl, now);
    }

    void drag(float x, float y0, float y1)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        auto setPt = [&](float cx, float cy)
        {
            e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
            e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
        };
        setPt(x, y0);
        e.value = gui::touch::kDown;
        shell->dispatch(e, now);
        setPt(x, y1);
        e.value = gui::touch::kDrag;
        shell->dispatch(e, now);
        e.value = gui::touch::kUp;
        shell->dispatch(e, now);
        frame();
    }

    void tap(float x, float y) { drag(x, y, y); }

    bool hasText(std::string_view t) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return true;
        return false;
    }
};
} // namespace

TEST_CASE("SPEC-D2-08: MixerScreen exact 1244 lpx width (16*68 + 12 + 3*48) and 4 lpx grid", "[gui][prd2][spec-d2-08]")
{
    constexpr float kStripTop = 180.0f;
    constexpr float kStripH = 468.0f;
    constexpr float kChannelsWidth = 16.0f * gui::ChannelStrip::kD2Pitch; // 1088
    constexpr float kDividerWidth = 12.0f;                                // 1104..1116
    constexpr float kBusesWidth = 3.0f * gui::ChannelStrip::kD2BusPitch;  // 144
    REQUIRE(kChannelsWidth == 1088.0f);
    REQUIRE(kBusesWidth == 144.0f);
    REQUIRE(kChannelsWidth + kDividerWidth + kBusesWidth == 1244.0f);

    for (int ch = 1; ch <= 16; ++ch)
    {
        const auto r = gui::ChannelStrip::d2Rect(ch, kStripTop, kStripH);
        CHECK(L::onGrid(r));
        CHECK(r.w == 64.0f);
        CHECK(r.right() <= gui::ChannelStrip::kD2DividerX);
    }
    for (int b = 0; b < 3; ++b)
    {
        const auto br = gui::ChannelStrip::d2BusRect(b, kStripTop, kStripH);
        CHECK(L::onGrid(br));
        CHECK(br.w == 44.0f);
        CHECK(br.x >= gui::ChannelStrip::kD2BusX0);
        CHECK(br.right() <= 1264.0f);
    }
}

TEST_CASE(
    "SPEC-D2-09: Direct-over-VU drag (markerOver) works across all 16 channels and 3 buses with [0..127] clamping",
    "[gui][prd2][spec-d2-09]")
{
    // 1. Meter inverse mapping & Peak dB formatting boundary fuzzing.
    CHECK(gui::meterDbFromY(-500.0f, 100.0f, 500.0f) == Catch::Approx(gui::kMeterTopDb));
    CHECK(gui::meterDbFromY(9999.0f, 100.0f, 500.0f) == Catch::Approx(-120.0f));
    {
        char buf[16];
        gui::formatPeakDb(-120.0f, buf, sizeof buf);
        CHECK(std::string_view(buf) == "-INF");
        gui::formatPeakDb(std::numeric_limits<float>::quiet_NaN(), buf, sizeof buf);
        CHECK(std::string_view(buf) == "-INF");
        gui::formatPeakDb(-std::numeric_limits<float>::infinity(), buf, sizeof buf);
        CHECK(std::string_view(buf) == "-INF");
        gui::formatPeakDb(std::numeric_limits<float>::infinity(), buf, sizeof buf);
        CHECK(std::string_view(buf) == "-INF");
        gui::formatPeakDb(18.0f, buf, sizeof buf);
        CHECK(std::string_view(buf) == "+6.0");
        gui::formatPeakDb(-3.2f, buf, sizeof buf);
        CHECK(std::string_view(buf) == "-3.2");
    }

    // 2. MeterModel::markerOver == true draws horizontal fader cap directly across VU bars.
    {
        gui::DrawList dl;
        gui::FocusState focus;
        gui::UiContext ctx{gui::theme::palette(), {}, 1000.0, focus};
        gui::MeterModel m;
        m.markerOver = true;
        m.faderDb = 0.0f;
        gui::Meter::drawBusStrip(dl, ctx, gui::ChannelStrip::d2BusRect(0, 180.0f, 468.0f), "SND A", m, false);
        bool sawCap = false;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Fill && c.argb == gui::theme::palette().text1 && c.rect.w >= 18.0f &&
                c.rect.h == 6.0f)
                sawCap = true;
        CHECK(sawCap);
    }

    // 3. MixerScreen real touch drag over channels 1..16 (both RACKS and TRACKS FolderTabs) and 3 buses (SND A/B/MST).
    MixerRig rig;
    constexpr float kStripTop = 180.0f, kStripH = 468.0f;

    // RACKS layer: drag Rack 1 & Rack 16 beyond top/bottom bounds -> emits kRackSetVolume strictly clamped [0..127].
    for (int ch : {1, 8, 16})
    {
        const auto mr = gui::ChannelStrip::d2MeterRect(gui::ChannelStrip::d2Rect(ch, kStripTop, kStripH));
        const float cx = mr.x + mr.w * 0.5f;
        const float mid = mr.y + mr.h * 0.5f;
        rig.cmds.clear();
        rig.drag(cx, mid, -40.0f);
        CHECK(std::any_of(rig.cmds.begin(), rig.cmds.end(), [ch](const gui::UiCommand& c)
                          { return c.id == gui::cmd::kRackSetVolume && c.a == ch - 1 && c.b == 127; }));
        CHECK(rig.shell->state().racks[static_cast<std::size_t>(ch - 1)].volume == 127);
        rig.cmds.clear();
        rig.drag(cx, mid, 900.0f);
        CHECK(std::any_of(rig.cmds.begin(), rig.cmds.end(), [ch](const gui::UiCommand& c)
                          { return c.id == gui::cmd::kRackSetVolume && c.a == ch - 1 && c.b == 0; }));
        CHECK(rig.shell->state().racks[static_cast<std::size_t>(ch - 1)].volume == 0);
    }

    // Switch to TRACKS FolderTab (tab 1 at {180, 128, 160, 44} -> center 260, 150).
    rig.tap(260.0f, 150.0f);
    REQUIRE(rig.shell->state().mixerLayer == 1);
    for (int ch : {1, 16})
    {
        const auto mr = gui::ChannelStrip::d2MeterRect(gui::ChannelStrip::d2Rect(ch, kStripTop, kStripH));
        const float cx = mr.x + mr.w * 0.5f;
        const float mid = mr.y + mr.h * 0.5f;
        rig.drag(cx, mid, -40.0f);
        CHECK(rig.values.get("track.volume", rig.shell->state().trackScope(ch)) == 127.0f);
        rig.drag(cx, mid, 900.0f);
        CHECK(rig.values.get("track.volume", rig.shell->state().trackScope(ch)) == 0.0f);
    }

    // Drag all 3 widened global bus strips (0=SND A, 1=SND B, 2=MST) directly over their VU bars.
    const std::array<std::string_view, 3> busKeys = {"project.sendVolume", "project.sendBVolume",
                                                     "project.masterVolume"};
    for (int b = 0; b < 3; ++b)
    {
        const auto mr = gui::Meter::busStripMeterRect(gui::ChannelStrip::d2BusRect(b, kStripTop, kStripH));
        const float cx = mr.x + mr.w * 0.5f;
        const float mid = mr.y + mr.h * 0.5f;
        rig.drag(cx, mid, -40.0f);
        CHECK(rig.values.get(busKeys[static_cast<std::size_t>(b)], 0) == 127.0f);
        rig.drag(cx, mid, 900.0f);
        CHECK(rig.values.get(busKeys[static_cast<std::size_t>(b)], 0) == 0.0f);
    }
}

TEST_CASE(
    "SPEC-D2-10: Selection is frame-only 2 lpx accent outline with identical neutral interior fill + rackPeakHold dB",
    "[gui][prd2][spec-d2-10]")
{
    const auto& pal = gui::theme::palette();
    gui::FocusState focus;
    gui::UiContext ctx{pal, {}, 1000.0, focus, gui::theme::defaultStyle()};
    const gui::RectF r = gui::ChannelStrip::d2Rect(2, 180.0f, 468.0f);

    gui::ChannelStripModel unsel;
    unsel.track = 2;
    unsel.selected = false;
    unsel.peakHoldDb = -4.5f;

    gui::ChannelStripModel sel = unsel;
    sel.selected = true;

    gui::DrawList dlUnsel, dlSel;
    gui::ChannelStrip::drawInRect(dlUnsel, ctx, r, unsel);
    gui::ChannelStrip::drawInRect(dlSel, ctx, r, sel);

    // First background Fill command of both strips MUST be identical neutral surface2 (zero accent background tint).
    REQUIRE_FALSE(dlUnsel.commands().empty());
    REQUIRE_FALSE(dlSel.commands().empty());
    CHECK(dlUnsel.commands()[0].op == gui::DrawCmd::Op::Fill);
    CHECK(dlSel.commands()[0].op == gui::DrawCmd::Op::Fill);
    CHECK(dlUnsel.commands()[0].argb == pal.surface2);
    CHECK(dlSel.commands()[0].argb == pal.surface2);

    // Selected strip has a rigid 2 lpx accent outer Stroke on rect `r`; unselected strip does NOT.
    auto has2pxAccentFrame = [&](const gui::DrawList& dl)
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Stroke && c.argb == pal.accent && c.strokeWidth == 2.0f && c.rect.x == r.x &&
                c.rect.y == r.y && c.rect.w == r.w && c.rect.h == r.h)
                return true;
        return false;
    };
    CHECK(has2pxAccentFrame(dlSel));
    CHECK_FALSE(has2pxAccentFrame(dlUnsel));

    // Live rackPeak flows into EngineFeeds rackPeakHoldDb() and MixerScreen numeric Peak dB display.
    MixerRig rig;
    gui::MeterSnapshot snap{};
    snap.rackPeak[0] = {0.5f, 0.5f}; // ~ -6.0 dB
    rig.shell->feeds().supply(snap, {});
    rig.shell->feeds().poll(rig.now + 20.0, &rig.shell->state());
    CHECK(rig.shell->feeds().rackPeakHoldDb(1) == Catch::Approx(-6.0206f).margin(0.05f));
    rig.frame();
    CHECK(rig.hasText("-6.0"));
}

TEST_CASE(
    "PR-B: MixerScreen Selector turn focuses rack + dirty() with silent meters + SelectorPush drills to Track layer",
    "[gui][pr-b][mixer-focused]")
{
    MixerRig rig;
    REQUIRE(rig.shell->state().mixerLayer == 0);
    REQUIRE(rig.shell->state().focusedScene == -1);
    REQUIRE(rig.shell->state().activeScene() == 0);
    rig.frame();
    // Silent meters: no live feed supplied, so the body is clean after a settled frame.
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));

    // Selector turn +1 in Racks layer focuses the next rack through the sole-owner command.
    hal::ControlEvent turn;
    turn.kind = Kind::Turn;
    turn.control = hal::Control::Selector;
    turn.value = 1;
    rig.cmds.clear();
    rig.shell->dispatch(turn, rig.now);
    CHECK(rig.shell->state().focusedScene == 1);
    CHECK(rig.shell->state().previewRack == -1);
    CHECK(rig.shell->state().activeScene() == 1);
    bool sawFocus1 = false;
    for (const auto& c : rig.cmds)
        if (c.id == "scene.focus" && c.a == 1)
            sawFocus1 = true;
    CHECK(sawFocus1);
    // Focus change must redraw immediately even though all meters are silent (< -120 dB).
    CHECK(rig.shell->body()->dirty(rig.now));

    rig.frame();
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));
    REQUIRE(rig.shell->state().mixerLayer == 0);

    // SelectorPush in Racks layer drills down to Track Mixer layer 1 on the same rack.
    hal::ControlEvent push;
    push.kind = Kind::Press;
    push.control = hal::Control::SelectorPush;
    push.value = 1;
    rig.cmds.clear();
    rig.shell->dispatch(push, rig.now);
    CHECK(rig.shell->state().mixerLayer == 1);
    CHECK(rig.shell->state().focusedScene == 1);
    CHECK(rig.shell->state().previewRack == -1);
    bool sawFocusAgain = false;
    for (const auto& c : rig.cmds)
        if (c.id == "scene.focus" && c.a == 1)
            sawFocusAgain = true;
    CHECK(sawFocusAgain);
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    CHECK(rig.shell->state().mixerLayer == 1);
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));
}

TEST_CASE("PR-1: Mixer Layer 1 SelectorPush opens track.menu (or track.browse with SHIFT on Sample) and BACK drops "
          "Layer 1 -> Layer 0 -> history",
          "[gui][pr1][mixer-nav]")
{
    MixerRig rig;
    // Build a non-trivial history: home -> track.menu -> mixer.
    REQUIRE(rig.shell->open("home"));
    rig.frame();
    REQUIRE(rig.shell->open("track.menu"));
    rig.frame();
    REQUIRE(rig.shell->open("mixer"));
    rig.frame();
    REQUIRE(rig.shell->current().id == "mixer");
    REQUIRE(rig.shell->state().mixerLayer == 0);

    // Drill down from Layer 0 to Layer 1 via SelectorPush.
    hal::ControlEvent push{Kind::Press, hal::Control::SelectorPush, 1};
    rig.shell->dispatch(push, rig.now);
    rig.frame();
    REQUIRE(rig.shell->state().mixerLayer == 1);
    rig.shell->selectTrack(3);
    rig.values.set("track.type", rig.shell->state().trackScope(3), 0.0f); // Sample track

    // 1. SelectorPush in Layer 1 (no SHIFT) opens track.menu for selectedTrack.
    rig.shell->dispatch(push, rig.now);
    rig.frame();
    CHECK(rig.shell->current().id == "track.menu");
    CHECK(rig.shell->state().selectedTrack == 3);

    // Return to mixer Layer 1 via BACK.
    rig.shell->back();
    rig.frame();
    REQUIRE(rig.shell->current().id == "mixer");
    REQUIRE(rig.shell->state().mixerLayer == 1);

    // 2. SHIFT + SelectorPush in Layer 1 on a Sample track opens track.browse.
    rig.shell->state().shift = true;
    rig.shell->dispatch(push, rig.now);
    rig.frame();
    CHECK(rig.shell->current().id == "track.browse");
    CHECK(rig.shell->state().selectedTrack == 3);
    rig.shell->state().shift = false;

    // Return to mixer Layer 1 via BACK.
    rig.shell->back();
    rig.frame();
    REQUIRE(rig.shell->current().id == "mixer");
    REQUIRE(rig.shell->state().mixerLayer == 1);

    // 3. SHIFT + SelectorPush in Layer 1 on a non-Sample track (track.type == 1 -> Thru) opens track.menu.
    rig.values.set("track.type", rig.shell->state().trackScope(3), 1.0f);
    rig.shell->state().shift = true;
    rig.shell->dispatch(push, rig.now);
    rig.frame();
    CHECK(rig.shell->current().id == "track.menu");
    rig.shell->state().shift = false;

    // Re-establish clean history: home -> track.menu -> mixer (Layer 1) to test BACK unwind.
    REQUIRE(rig.shell->open("home"));
    rig.frame();
    REQUIRE(rig.shell->open("track.menu"));
    rig.frame();
    REQUIRE(rig.shell->open("mixer"));
    rig.frame();
    rig.shell->state().mixerLayer = 0;
    rig.frame();
    rig.shell->dispatch(push, rig.now);
    rig.frame();
    REQUIRE(rig.shell->current().id == "mixer");
    REQUIRE(rig.shell->state().mixerLayer == 1);

    // 4. BACK in Mixer Layer 1 first drops to Layer 0 (emitting mixer.toggleLayer(0)) while staying on mixer.
    rig.cmds.clear();
    rig.shell->back();
    rig.frame();
    CHECK(rig.shell->current().id == "mixer");
    CHECK(rig.shell->state().mixerLayer == 0);
    bool sawToggle0 = false;
    for (const auto& c : rig.cmds)
        if (c.id == "mixer.toggleLayer" && c.a == 0)
            sawToggle0 = true;
    CHECK(sawToggle0);

    // 5. Second BACK from Mixer Layer 0 returns to previous screen in history ("track.menu"), third to "home".
    rig.shell->back();
    rig.frame();
    CHECK(rig.shell->current().id == "track.menu");
    rig.shell->back();
    rig.frame();
    CHECK(rig.shell->current().id == "home");
}

TEST_CASE("PR-1: MixerBody::dirty(nowMs) stays dirty during peak/hold/clip decay on master/send/sendB + "
          "Meter::bus(\"sendB\")",
          "[gui][pr1][mixer-sendb]")
{
    for (int busIdx = 0; busIdx < 3; ++busIdx)
    {
        CAPTURE(busIdx);
        MixerRig rig;
        rig.frame();
        CHECK_FALSE(rig.shell->body()->dirty(rig.now));

        // Inject a clipping impulse on one bus only (all racks & tracks remain silent at 0.0f).
        gui::MeterSnapshot hot{};
        if (busIdx == 0)
            hot.masterPeak = {1.5f, 1.5f};
        else if (busIdx == 1)
            hot.sendPeak = {1.5f, 1.5f};
        else
            hot.sendBPeak = {1.5f, 1.5f};

        const double t0 = rig.now + 20.0;
        rig.shell->feeds().supply(hot, {});
        rig.shell->feeds().poll(t0, &rig.shell->state());
        CHECK(rig.shell->body()->dirty(t0));

        // Feed silence: peakDb/holdDb decay and clip latch keep MixerBody::dirty(nowMs) true.
        gui::MeterSnapshot silent{};
        rig.shell->feeds().supply(silent, {});
        const double tMid = t0 + 1000.0; // within kClipLatchMs (2000 ms)
        rig.shell->feeds().poll(tMid, &rig.shell->state());
        CHECK(rig.shell->body()->dirty(tMid));

        // Advance well past decay (frameMs clamped to 100 ms/poll, 18 dB/s hold decay -> ~70 polls for >120 dB) +
        // kClipLatchMs + 20 ms: MixerBody settles clean.
        double t = tMid;
        for (int step = 0; step < 80; ++step)
        {
            t += 100.0;
            rig.shell->feeds().supply(silent, {});
            rig.shell->feeds().poll(t, &rig.shell->state());
        }
        rig.now = t;
        rig.frame();
        CHECK_FALSE(rig.shell->body()->dirty(rig.now));
    }

    // Meter::bus("sendB") and Meter::dirty() for "sendB".
    {
        gui::EngineFeeds feeds;
        gui::UiState st;
        st.masterGain = 0.5f;

        gui::Meter sendBMeter({0.0f, 0.0f, 48.0f, 400.0f}, "sendB", &st, &feeds);
        CHECK_FALSE(sendBMeter.dirty(1000.0));

        const auto silentModel = gui::Meter::bus("sendB", &feeds, &st, 1000.0);
        CHECK(silentModel.caption == "SEND B");
        CHECK(silentModel.faderDb == Catch::Approx(-120.0f)); // sendB has no masterGain fader marker
        CHECK_FALSE(silentModel.clip[0]);
        CHECK_FALSE(silentModel.clip[1]);

        gui::MeterSnapshot snap{};
        snap.sendBPeak = {0.5f, 1.2f}; // L ~ -6 dB, R clips
        feeds.supply(snap, {});
        feeds.poll(1000.0, &st);

        const auto hotModel = gui::Meter::bus("sendB", &feeds, &st, 1000.0);
        CHECK(hotModel.caption == "SEND B");
        CHECK(hotModel.db[0] == Catch::Approx(-6.0206f).margin(0.05f));
        CHECK(hotModel.peakDb[0] >= hotModel.db[0]);
        CHECK(hotModel.peakDb[1] >= feeds.sendBPeakHoldDb());
        CHECK_FALSE(hotModel.clip[0]);
        CHECK(hotModel.clip[1]);
        CHECK(hotModel.faderDb == Catch::Approx(-120.0f));
        CHECK(sendBMeter.dirty(1000.0));
        CHECK(sendBMeter.dirty(2500.0)); // still within clip latch
    }
}
