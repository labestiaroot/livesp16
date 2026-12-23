// The EffectPanel's visual zone (UID-834/835; v1 screens/effects/visuals): every visual kind an effect names draws in
// the zone (fxvis::kZone: 1216 × 152 at x 32, centred above the knob row); "none" leaves it empty; the live parts read
// view "fx.live". The renderers are v1's (their DrawLists are v1's command for command); this checks the panel feeds
// them.
#include "gui/screens/effects/EffectScreensGeometry.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/effects/visuals/VisualModel.h"
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

#include <string_view>

namespace
{
constexpr gui::RectF kZone = gui::screens::effects_detail::kDevVisualZone;

bool inZone(const gui::DrawCmd& c) noexcept
{
    return c.rect.x >= kZone.x - 1 && c.rect.x <= kZone.right() + 1 && c.rect.y >= kZone.y - 1 &&
           c.rect.y <= kZone.bottom() + 1;
}
int zoneCommands(const gui::DrawList& dl)
{
    int n = 0;
    for (const auto& c : dl.commands())
        n += inZone(c) ? 1 : 0;
    return n;
}
bool hasText(const gui::DrawList& dl, std::string_view text)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && inZone(c) && dl.textOf(c) == text)
            return true;
    return false;
}

struct Panel
{
    snapshot::ShellFixture fx;
    gui::screens::DeviceSlotView dv;
    explicit Panel(std::string_view effect, std::string_view visual)
    {
        dv.scope = 2; // Track
        dv.rack = 0;
        dv.bus = 0;
        dv.unit = 0;
        dv.capacity = base::kTrackChainMax;
        dv.activeInMode = true;
        auto& s = dv.slot;
        s.effect = effect;
        s.name = effect;
        s.visual = visual;
        dv.changes = 1;
        fx.views["fx.deviceSlot"] = &dv;
    }
    const gui::DrawList& open()
    {
        REQUIRE(fx.shell->open("device.fx"));
        return fx.settle();
    }
};
} // namespace

TEST_CASE("fx visuals: each visual kind draws in the effect panel's zone", "[snapshot][fx]")
{
    struct Case
    {
        std::string_view effect, visual, text; // text: a caption the kind draws ("" = none)
    };
    const Case cases[] = {{"chorus", "lfoCurve", "L"},
                          {"eq2", "eqCurve", "1K"},
                          {"filter", "filterCurve", "1K"},
                          {"delay", "delayTaps", "DRY"},
                          {"reverb", "decayCurve", "PRE DELAY"},
                          {"compressor", "meters", "TRANSFER"},
                          {"ducker", "duckEnvelope", "SOURCE TRIGGER"},
                          {"vpitch", "pitchSplice", "READ DELAY"}};
    for (const auto& c : cases)
    {
        INFO(c.visual);
        Panel p(c.effect, c.visual);
        const auto& dl = p.open();
        CHECK(zoneCommands(dl) >= 4); // the box, a baseline or curve, a caption (no knob keys here: all knobs at 0)
        CHECK(hasText(dl, c.text));
    }
}

TEST_CASE("fx visuals: an effect without a visual leaves the zone empty", "[snapshot][fx]")
{
    Panel p("distortion", "none");
    CHECK(zoneCommands(p.open()) == 0);
}

TEST_CASE("fx visuals: the compressor's IN / GR bars follow view fx.live", "[snapshot][fx]")
{
    Panel p("compressor", "meters");
    const auto count = [](const gui::DrawList& dl, std::uint32_t colour)
    {
        int n = 0;
        for (const auto& c : dl.commands())
            n += c.op == gui::DrawCmd::Op::Fill && inZone(c) && c.argb == colour ? 1 : 0;
        return n;
    };
    const auto& pal = gui::tokens::dark;
    const int idle = count(p.open(), pal.meterLow);
    CHECK(idle == 0); // no engine: the bars are empty

    gui::screens::FxLiveView live;
    live.valid = true;
    live.in = {0.7f, 0.7f};
    live.out = {0.4f, 0.4f};
    live.telemetry = {0.5f, 0.0f};
    p.fx.views["fx.live"] = &live;
    const auto& dl = p.fx.settle();
    CHECK(count(dl, pal.meterLow) == 4); // IN L/R and OUT L/R
    CHECK(count(dl, pal.text2) >= 1);    // the GR bar (from the top, text-2)
}
