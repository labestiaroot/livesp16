// TWL-03.1 & PR-TWL-03D Layout Grid (UID-103: strict 4 lpx multiples, zero overlap) and ContextBar v2 widget tests:
// validates slotA..UTILITY, SCOPE pill cycle, TrackContext, TrackTypeBypass, PresetCard hit-testing, and SceneView
// v2 geometry (4x4 Tracks | EDIT Rail | Device Inspector | 1x16 Scenes Strip).
#include "base/Limits.h"
#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/UiState.h"
#include "gui/render/DrawList.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ContextBar.h"
#include "gui/widgets/Meter.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace
{
bool overlaps(const gui::RectF& a, const gui::RectF& b) noexcept
{
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

std::vector<std::string> textsOf(const gui::DrawList& dl)
{
    std::vector<std::string> out;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            out.emplace_back(dl.textOf(c));
    return out;
}
} // namespace

TEST_CASE("layout v4: ContextBar PR-D2 slots are 4 lpx aligned, inside [0..1280, 32..112], and non-overlapping",
          "[gui][layout]")
{
    namespace L = gui::layout;
    const std::array<gui::RectF, 8> menuSlots = {L::slotA,    L::slotB,        L::slotD,   L::mixerBtn,
                                                 L::busesBtn, L::xyFxReserved, L::songBtn, L::utilityBtn};
    // Verify top-level non-overlapping slots (slotA, slotB, slotD, mixerBtn, busesBtn, xyFxReserved, songBtn, utilityBtn).
    for (std::size_t i = 0; i < menuSlots.size(); ++i)
    {
        const auto& r = menuSlots[i];
        CHECK(L::onGrid(r));
        CHECK(L::inside(L::contextBar, r));
        CHECK(r.h >= static_cast<float>(gui::tokens::sizeHitMin));
        for (std::size_t j = i + 1; j < menuSlots.size(); ++j)
            CHECK_FALSE(overlaps(r, menuSlots[j]));
    }
    // PR-D2 D-03: scopePill removed from ContextBar (deprecated zero rect alias).
    CHECK(L::scopePill.w == 0.0f);
    CHECK(L::scopePill.h == 0.0f);

    // slotE covers mixerBtn..utilityBtn cleanly and TrackTypeBypass boxes don't overlap.
    CHECK(L::onGrid(L::slotE));
    CHECK(L::inside(L::contextBar, L::slotE));
    CHECK(L::inside(L::slotE, L::mixerBtn));
    CHECK(L::inside(L::slotE, L::busesBtn));
    CHECK(L::inside(L::slotE, L::xyFxReserved));
    CHECK(L::inside(L::slotE, L::songBtn));
    CHECK(L::inside(L::slotE, L::utilityBtn));
    CHECK(L::onGrid(L::trackTypeBox));
    CHECK(L::onGrid(L::bypassBox));
    CHECK(L::inside(L::slotE, L::trackTypeBox));
    CHECK(L::inside(L::slotE, L::bypassBox));
    CHECK_FALSE(overlaps(L::trackTypeBox, L::bypassBox));
}

TEST_CASE("layout v4: SceneView v2 geometry is 4 lpx aligned, inside BodyTemplate::Full, pad-ordered, and non-overlapping",
          "[gui][layout]")
{
    namespace L = gui::layout;
    std::vector<gui::RectF> disjoint;
    disjoint.reserve(16 + 1 + 6 + 3 + 1 + 6 + 16);

    // 1. Left 4x4 Track Grid (176x92), bottom-left 1 to top-right 16 ordering.
    for (int t = 1; t <= base::kTracks; ++t)
    {
        const auto tr = L::sceneV2TrackRect(t);
        CHECK(tr.w == 176.0f);
        CHECK(tr.h == 92.0f);
        CHECK(L::onGrid(tr));
        CHECK(L::insideTemplate(gui::BodyTemplate::Full, tr));
        disjoint.push_back(tr);
    }
    CHECK(L::sceneV2TrackRect(1).x < L::sceneV2TrackRect(4).x);
    CHECK(L::sceneV2TrackRect(1).y > L::sceneV2TrackRect(13).y);
    CHECK(L::sceneV2TrackRect(16).x > L::sceneV2TrackRect(1).x);
    CHECK(L::sceneV2TrackRect(16).y < L::sceneV2TrackRect(1).y);
    CHECK(L::sceneV2TrackRect(13).x == 16.0f);
    CHECK(L::sceneV2TrackRect(13).y == 152.0f);
    CHECK(L::sceneV2TrackRect(4).x + L::sceneV2TrackRect(4).w == 744.0f);
    CHECK(L::sceneV2TrackRect(1).y + L::sceneV2TrackRect(1).h == 544.0f);

    // 2. Central Vertical EDIT Rail (header + 6 buttons).
    CHECK(L::onGrid(L::sceneV2EditHeaderRect));
    CHECK(L::insideTemplate(gui::BodyTemplate::Full, L::sceneV2EditHeaderRect));
    disjoint.push_back(L::sceneV2EditHeaderRect);
    for (int i = 0; i < 6; ++i)
    {
        const auto br = L::sceneV2EditBtnRect(i);
        CHECK(L::onGrid(br));
        CHECK(L::insideTemplate(gui::BodyTemplate::Full, br));
        disjoint.push_back(br);
    }

    // 3. Right Device Inspector Panel (3 tabs, P1/P2 page button, 6 slots 408x52, and nested bypass pills).
    for (int tab = 0; tab < 3; ++tab)
    {
        const auto tabR = L::sceneV2DeviceTabRect(tab);
        CHECK(L::onGrid(tabR));
        CHECK(L::insideTemplate(gui::BodyTemplate::Full, tabR));
        disjoint.push_back(tabR);
    }
    CHECK(L::onGrid(L::sceneV2DevicePageRect));
    CHECK(L::insideTemplate(gui::BodyTemplate::Full, L::sceneV2DevicePageRect));
    disjoint.push_back(L::sceneV2DevicePageRect);

    for (int slot = 0; slot < base::kTrackChainMax; ++slot)
    {
        const auto sr = L::sceneV2DeviceSlotRect(slot);
        const auto byp = L::sceneV2DeviceBypassRect(slot);
        CHECK(sr.w == 408.0f);
        CHECK(sr.h == 52.0f);
        CHECK(L::onGrid(sr));
        CHECK(L::onGrid(byp));
        CHECK(L::insideTemplate(gui::BodyTemplate::Full, sr));
        CHECK(L::insideTemplate(gui::BodyTemplate::Full, byp));
        CHECK(L::inside(sr, byp));
        disjoint.push_back(sr);
        for (int other = slot + 1; other < base::kTrackChainMax; ++other)
            CHECK_FALSE(overlaps(byp, L::sceneV2DeviceBypassRect(other)));
    }

    // 4. Bottom 1x16 Scenes Strip (72x76, 4 banks of 4 aligned x = 16..1264, y = 556..632).
    for (int s = 1; s <= base::kScenes; ++s)
    {
        const auto scr = L::sceneV2SceneRect(s);
        CHECK(scr.w == 72.0f);
        CHECK(scr.h == 76.0f);
        CHECK(scr.y == 556.0f);
        CHECK(scr.y + scr.h == 632.0f);
        CHECK(L::onGrid(scr));
        CHECK(L::insideTemplate(gui::BodyTemplate::Full, scr));
        disjoint.push_back(scr);
    }
    CHECK(L::sceneV2SceneRect(1).x == 16.0f);
    CHECK(L::sceneV2SceneRect(16).x + L::sceneV2SceneRect(16).w == 1264.0f);
    for (int s = 1; s < base::kScenes; ++s)
        CHECK(L::sceneV2SceneRect(s).x + L::sceneV2SceneRect(s).w < L::sceneV2SceneRect(s + 1).x);
    CHECK(L::sceneV2SceneRect(5).x - (L::sceneV2SceneRect(4).x + L::sceneV2SceneRect(4).w) == 16.0f);
    CHECK(L::sceneV2SceneRect(2).x - (L::sceneV2SceneRect(1).x + L::sceneV2SceneRect(1).w) == 4.0f);

    // Zero unintended overlaps across all 49 disjoint SceneView v2 controls.
    for (std::size_t i = 0; i < disjoint.size(); ++i)
        for (std::size_t j = i + 1; j < disjoint.size(); ++j)
            CHECK_FALSE(overlaps(disjoint[i], disjoint[j]));
}

TEST_CASE("ContextBar PR-D2: renders BPM, POS, MIXER, BUSES (N), SONG, UTILITY (no QUANTIZE/SCOPE/SCN·PAT) and hits exact items",
          "[gui][contextbar]")
{
    namespace L = gui::layout;
    gui::ContextBar bar;
    gui::ContextBarModel m;
    m.kind = gui::ContextBarKind::Menu;
    m.bpm = "128.5";
    m.quantize = "1/8";
    m.position = "003:02:04";
    m.scene = "02";
    m.pattern = "07";
    m.activeDevices = 4;
    m.patternScope = 1; // legacy field, not rendered per D-03

    bar.set(m);
    gui::DrawList dl;
    gui::FocusState focus;
    gui::UiContext ctx{gui::theme::palette(true), {}, 1000.0, focus};
    bar.build(dl, ctx);

    const auto texts = textsOf(dl);
    const auto has = [&](std::string_view s) { return std::find(texts.begin(), texts.end(), s) != texts.end(); };
    CHECK(has("BPM"));
    CHECK(has("128.5"));
    CHECK(has("BAR:BEAT:STEP"));
    CHECK(has("003:02:04"));
    CHECK(has("MIXER"));
    CHECK(has("BUSES (4)"));
    CHECK(has("SONG"));
    CHECK(has("UTILITY"));
    // PR-D2 D-03 removals: zero QUANTIZE, SCOPE, SCN·PAT, DEVICES (N), or TRACKS in ContextBar.
    CHECK_FALSE(has("QUANTIZE"));
    CHECK_FALSE(has("1/8"));
    CHECK_FALSE(has("02 \xC2\xB7 07"));
    CHECK_FALSE(has("SCOPE"));
    CHECK_FALSE(has("SCN"));
    CHECK_FALSE(has("DEVICES (4)"));
    CHECK_FALSE(has("TRACKS"));

    const auto mid = [](const gui::RectF& r) -> std::pair<float, float> { return {r.x + r.w / 2, r.y + r.h / 2}; };
    CHECK(bar.hit(L::slotA.x + 10, L::slotA.y + 10) == gui::ContextBar::SlotA);
    CHECK(bar.hit(L::slotB.x + 20, L::slotB.y + 20) == gui::ContextBar::Bpm);
    CHECK(bar.hit(L::slotB.x + L::slotB.w - 20, L::slotB.y + 20) == gui::ContextBar::Bpm);
    CHECK(bar.hit(L::slotD.x + 20, L::slotD.y + 20) == gui::ContextBar::Position);
    {
        const auto [mx, my] = mid(L::mixerBtn);
        CHECK(bar.hit(mx, my) == gui::ContextBar::Mixer);
    }
    {
        const auto [bx, by] = mid(L::busesBtn);
        CHECK(bar.hit(bx, by) == gui::ContextBar::Buses);
    }
    {
        // Reserved [XY FX] slot must have zero ghost hit-testing (ADR-011 / D-03).
        const auto [rx, ry] = mid(L::xyFxReserved);
        CHECK(bar.hit(rx, ry) == gui::ContextBar::None);
    }
    {
        const auto [ax, ay] = mid(L::songBtn);
        CHECK(bar.hit(ax, ay) == gui::ContextBar::Song);
    }
    {
        const auto [ux, uy] = mid(L::utilityBtn);
        CHECK(bar.hit(ux, uy) == gui::ContextBar::Utility);
    }

    // TrackTypeBypass hit regions.
    m.kind = gui::ContextBarKind::TrackTypeBypass;
    bar.set(m);
    CHECK(bar.hit(L::trackTypeBox.x + 10, L::trackTypeBox.y + 10) == gui::ContextBar::TrackType);
    CHECK(bar.hit(L::bypassBox.x + 10, L::bypassBox.y + 10) == gui::ContextBar::Bypass);
}

TEST_CASE("EngineFeeds & Meter: silent feed preserves -1e9 peakAtMs and dirty == false; L and R peaks gate dirty "
          "until decayed and peak-hold expires",
          "[gui][meter][feeds]")
{
    gui::EngineFeeds feeds;
    gui::UiState state;
    gui::Meter meter({1192, 152, 88, 480}, "master", &state, &feeds);

    const gui::MeterSnapshot silent {};
    const gui::PlayheadSnapshot idlePlayhead {};

    // 1. Silent feed keeps peakAtMs unchanged (-1e9) and Meter::dirty == false.
    feeds.supply(silent, idlePlayhead);
    feeds.poll(1000.0, &state);
    CHECK(feeds.master().db[0] == -120.0f);
    CHECK(feeds.master().db[1] == -120.0f);
    CHECK(feeds.master().peakDb[0] == -120.0f);
    CHECK(feeds.master().peakDb[1] == -120.0f);
    CHECK(feeds.master().peakAtMs[0] == -1e9);
    CHECK(feeds.master().peakAtMs[1] == -1e9);
    CHECK_FALSE(meter.dirty(1000.0));
    CHECK_FALSE(meter.dirty(1020.0));

    // 2. Non-silent peak on L channel (0.25f, R = 0.0f) sets dirty(nowMs) == true during decay + peak-hold,
    //    then returns false once decayed to -120.0f and peak-hold expires (> motionPeakHoldMs + 20).
    gui::MeterSnapshot leftPeak {};
    leftPeak.masterPeak = {0.25f, 0.0f};
    feeds.supply(leftPeak, idlePlayhead);
    double t = 2000.0;
    feeds.poll(t, &state);
    CHECK(feeds.master().peakAtMs[0] == 2000.0);
    CHECK(feeds.master().peakAtMs[1] == -1e9);
    CHECK(feeds.master().db[0] > -120.0f);
    CHECK(feeds.master().db[1] == -120.0f);
    CHECK(meter.dirty(t));

    feeds.supply(silent, idlePlayhead);
    t += 100.0;
    feeds.poll(t, &state);
    CHECK(feeds.master().peakDb[0] > -120.0f);
    CHECK(meter.dirty(t)); // inside decay + peak-hold window

    while (feeds.master().db[0] > -120.0f || t - 2000.0 <= static_cast<double>(gui::tokens::motionPeakHoldMs) + 20.0)
    {
        t += 20.0;
        feeds.poll(t, &state);
    }
    CHECK(feeds.master().db[0] == -120.0f);
    CHECK(feeds.master().peakDb[0] == -120.0f);
    CHECK_FALSE(meter.dirty(t));

    // 3. Repeat independently for R channel (L = 0.0f, R = 0.25f) to verify symmetric peakAtMs[1] dirty gating.
    feeds.reset();
    feeds.supply(silent, idlePlayhead);
    feeds.poll(4000.0, &state);
    CHECK(feeds.master().peakAtMs[0] == -1e9);
    CHECK(feeds.master().peakAtMs[1] == -1e9);
    CHECK_FALSE(meter.dirty(4000.0));

    gui::MeterSnapshot rightPeak {};
    rightPeak.masterPeak = {0.0f, 0.25f};
    feeds.supply(rightPeak, idlePlayhead);
    double tr = 5000.0;
    feeds.poll(tr, &state);
    CHECK(feeds.master().peakAtMs[0] == -1e9);
    CHECK(feeds.master().peakAtMs[1] == 5000.0);
    CHECK(feeds.master().db[0] == -120.0f);
    CHECK(feeds.master().db[1] > -120.0f);
    CHECK(meter.dirty(tr));

    feeds.supply(silent, idlePlayhead);
    tr += 100.0;
    feeds.poll(tr, &state);
    CHECK(feeds.master().peakDb[1] > -120.0f);
    CHECK(meter.dirty(tr));

    while (feeds.master().db[1] > -120.0f || tr - 5000.0 <= static_cast<double>(gui::tokens::motionPeakHoldMs) + 20.0)
    {
        tr += 20.0;
        feeds.poll(tr, &state);
    }
    CHECK(feeds.master().db[1] == -120.0f);
    CHECK(feeds.master().peakDb[1] == -120.0f);
    CHECK_FALSE(meter.dirty(tr));
}
