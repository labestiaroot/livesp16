// Forensic unit tests for FX visual adapters and response curves (BUG-12):
//   - StudioEq: 3-band EQ (low shelf, mid peaking, high shelf @ 4 kHz) + 80 Hz low-cut slope (12/24 dB/oct),
//     rendering 3 numbered handles ("1", "2", "3") and measurable low-cut attenuation below 80 Hz.
//   - AutoFilter (NOTCH): topology 3 -> filterType 4, notch dip near cutoff (< passband edges, contrasting with BPF),
//     plus cutoff vline rendering.
//   - StudioComp: threshold@0, ratio@1, softKnee = true, and Meters DrawList output.
//   - MasterLimiter: gain@0, ceiling@1 -> effective threshold, ratio = 100, softKnee from mode/softClip.
#include "gui/core/Widget.h"
#include "gui/render/DrawList.h"
#include "gui/screens/effects/visuals/VisualDraw.h"
#include "gui/screens/effects/visuals/VisualModel.h"
#include "gui/theme/Theme.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string_view>

namespace
{
namespace fxvis = gui::screens::fxvis;

bool hasText(const gui::DrawList& dl, std::string_view text) noexcept
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
            return true;
    return false;
}

float curveYAtFreq(const gui::DrawList& dl, const fxvis::VisualModel& m, const gui::tokens::Palette& pal,
                   gui::RectF zone, float freqHz)
{
    const gui::RectF g = fxvis::layout::responseGraphRect(zone);
    const float x0 = g.x;
    const float x1 = g.right();
    const float targetX = fxvis::logX(freqHz, x0, x1);
    const std::uint32_t fillArgb = fxvis::ink(m, pal, 0.14f);
    float bestDist = std::numeric_limits<float>::max();
    float bestY = std::numeric_limits<float>::quiet_NaN();
    for (const auto& c : dl.commands())
    {
        if (c.op != gui::DrawCmd::Op::Fill || c.argb != fillArgb)
            continue;
        if (c.rect.x < x0 - 1.0f || c.rect.right() > x1 + 1.0f || c.rect.w <= 0.0f)
            continue;
        const float cx = c.rect.x + c.rect.w * 0.5f;
        const float d = std::abs(cx - targetX);
        if (d < bestDist)
        {
            bestDist = d;
            bestY = c.rect.y;
        }
    }
    REQUIRE(std::isfinite(bestY));
    return bestY;
}

bool hasCutoffVLine(const gui::DrawList& dl, const fxvis::VisualModel& m, const gui::tokens::Palette& pal,
                    gui::RectF zone) noexcept
{
    const gui::RectF g = fxvis::layout::responseGraphRect(zone);
    const float targetX = fxvis::logX(m.cutoffHz, g.x, g.right());
    const std::uint32_t lineArgb = gui::theme::withOpacity(pal.text2, m.opacity);
    for (const auto& c : dl.commands())
    {
        if (c.op == gui::DrawCmd::Op::Fill && c.argb == lineArgb && std::abs(c.rect.w - 1.0f) < 0.01f &&
            std::abs((c.rect.x + 0.5f) - targetX) < 1.5f)
            return true;
    }
    return false;
}
} // namespace

TEST_CASE("fx visuals: StudioEq 3-band adapter, 3 handles, and 80 Hz low-cut slope attenuation",
          "[gui][fx][visual][bug-12]")
{
    const auto adapter = fxvis::visualAdapter("eqCurve");
    REQUIRE(adapter != nullptr);

    fxvis::VisualInputs in{};
    in.effect = "studioEq";
    // StudioEq params: 0=lowGain, 1=lowFreq, 2=midFreq, 3=midGain, 4=midQ, 5=highGain; options[1]=lowCut (0,1,2)
    in.knob01 = {0.25f, 0.5f, 0.5f, 0.75f, 0.5f, 0.8f};
    in.options = {0, 0, -1, -1};

    fxvis::VisualModel m{};
    adapter(in, m);
    CHECK(m.hasBand3);
    CHECK(m.eqLowCutSlope == 0);
    CHECK(m.band[0].type == 0);
    CHECK(m.band[0].gainDb == Catch::Approx((0.25f - 0.5f) * 36.0f));
    CHECK(m.band[1].type == 2);
    CHECK(m.band[1].gainDb == Catch::Approx((0.75f - 0.5f) * 36.0f));
    CHECK(m.band3.type == 1);
    CHECK(m.band3.freqHz == Catch::Approx(4000.0f));
    CHECK(m.band3.gainDb == Catch::Approx((0.8f - 0.5f) * 36.0f));

    const gui::TextMeasure measure{};
    gui::FocusState focus{};
    const gui::UiContext ctx{gui::tokens::dark, measure, 0.0, focus};
    auto vis = fxvis::makeFxVisual("eqCurve", fxvis::kZone);
    REQUIRE(vis != nullptr);
    REQUIRE(vis->setModel(m));
    gui::DrawList dl;
    vis->build(dl, ctx);
    CHECK(hasText(dl, "1"));
    CHECK(hasText(dl, "2"));
    CHECK(hasText(dl, "3"));

    // Flat gains, comparing eqLowCutSlope == 0 vs 1 (12 dB/oct) vs 2 (24 dB/oct) @ 80 Hz.
    fxvis::VisualInputs flatIn{};
    flatIn.effect = "studioEq";
    flatIn.knob01 = {0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f};

    auto evalY = [&](int lowCutOpt, float freqHz)
    {
        flatIn.options = {0, lowCutOpt, -1, -1};
        fxvis::VisualModel vm{};
        adapter(flatIn, vm);
        CHECK(vm.eqLowCutSlope == static_cast<std::uint8_t>(lowCutOpt));
        vis->setModel(vm);
        gui::DrawList outDl;
        vis->build(outDl, ctx);
        return curveYAtFreq(outDl, vm, ctx.palette, fxvis::kZone, freqHz);
    };

    const gui::RectF g = fxvis::layout::responseGraphRect(fxvis::kZone);
    const float zeroY = g.y + g.h * 0.5f;
    const float pxPerDb = std::max(1.0f, g.h / 40.0f);
    // Flat without low-cut: 30 Hz and 1 kHz sit on 0 dB line (fill rect min(y, zeroY) == zeroY).
    const float yFlat30 = evalY(0, 30.0f);
    const float yFlat1k = evalY(0, 1000.0f);
    CHECK(yFlat30 == Catch::Approx(zeroY).margin(1.0f));
    CHECK(yFlat1k == Catch::Approx(zeroY).margin(1.0f));

    // With 12 dB/oct and 24 dB/oct low-cut @ 80 Hz: below 80 Hz (30 Hz) drops below 0 dB -> larger Y (fill rect
    // goes from zeroY down to ys, so fill rect top `c.rect.y` stays zeroY and bottom `c.rect.bottom()` increases).
    auto fillBottomAtFreq = [&](int lowCutOpt, float freqHz)
    {
        flatIn.options = {0, lowCutOpt, -1, -1};
        fxvis::VisualModel vm{};
        adapter(flatIn, vm);
        vis->setModel(vm);
        gui::DrawList outDl;
        vis->build(outDl, ctx);
        const float x0 = g.x;
        const float x1 = g.right();
        const float targetX = fxvis::logX(freqHz, x0, x1);
        const std::uint32_t fillArgb = fxvis::ink(vm, ctx.palette, 0.14f);
        float bestDist = std::numeric_limits<float>::max();
        float bestBot = 0.0f;
        for (const auto& c : outDl.commands())
        {
            if (c.op != gui::DrawCmd::Op::Fill || c.argb != fillArgb)
                continue;
            if (c.rect.x < x0 - 1.0f || c.rect.right() > x1 + 1.0f || c.rect.w <= 0.0f)
                continue;
            const float d = std::abs((c.rect.x + c.rect.w * 0.5f) - targetX);
            if (d < bestDist)
            {
                bestDist = d;
                bestBot = c.rect.bottom();
            }
        }
        return bestBot;
    };

    const float botFlat55 = fillBottomAtFreq(0, 55.0f);
    const float botCut12_55 = fillBottomAtFreq(1, 55.0f);
    const float botCut24_55 = fillBottomAtFreq(2, 55.0f);
    const float botCut24_30 = fillBottomAtFreq(2, 30.0f);
    const float botCut24_2k = fillBottomAtFreq(2, 2000.0f);
    const float expectedClamped30 = std::min(zeroY + 20.0f * pxPerDb, g.bottom() - 2.0f);
    CHECK(botCut12_55 > botFlat55 + 15.0f);
    CHECK(botCut24_55 > botCut12_55 + 15.0f);
    CHECK(botCut24_30 == Catch::Approx(expectedClamped30).margin(0.5f)); // clamped at -20 dB / graph bottom
    CHECK(botCut24_2k < botCut24_55 - 30.0f);
    CHECK(botCut24_2k == Catch::Approx(zeroY).margin(1.5f));

    // Non-studioEq ("eq2") resets hasBand3 and eqLowCutSlope.
    in.effect = "eq2";
    in.options = {0, 1, -1, -1};
    adapter(in, m);
    CHECK_FALSE(m.hasBand3);
    CHECK(m.eqLowCutSlope == 0);
}

TEST_CASE("fx visuals: AutoFilter NOTCH (filterType == 4) dips sharply near cutoff in contrast to BPF",
          "[gui][fx][visual][bug-12]")
{
    const auto adapter = fxvis::visualAdapter("autoFilterCurve");
    REQUIRE(adapter != nullptr);
    auto vis = fxvis::makeFxVisual("autoFilterCurve", fxvis::kZone);
    REQUIRE(vis != nullptr);

    const gui::TextMeasure measure{};
    gui::FocusState focus{};
    const gui::UiContext ctx{gui::tokens::dark, measure, 0.0, focus};
    fxvis::VisualInputs in{};
    in.effect = "autoFilter";
    in.knob01 = {0.5f, 0.5f, 0.0f, 0.0f, 0.0f, 1.0f}; // cutoff ~ 632 Hz, resonance ~ 5.25

    // NOTCH (options[0] == 3) -> filterType == 4; larger Y in FilterCurve means deeper attenuation.
    in.options = {3, 0, 0, -1};
    fxvis::VisualModel notchModel{};
    adapter(in, notchModel);
    REQUIRE(notchModel.filterType == 4);
    REQUIRE(notchModel.slopeDb == 12);
    REQUIRE(vis->setModel(notchModel));
    gui::DrawList notchDl;
    vis->build(notchDl, ctx);
    CHECK(hasCutoffVLine(notchDl, notchModel, ctx.palette, fxvis::kZone));

    const float notchLowY = curveYAtFreq(notchDl, notchModel, ctx.palette, fxvis::kZone, 40.0f);
    const float notchCutY = curveYAtFreq(notchDl, notchModel, ctx.palette, fxvis::kZone, notchModel.cutoffHz);
    const float notchHighY = curveYAtFreq(notchDl, notchModel, ctx.palette, fxvis::kZone, 12000.0f);
    CHECK(notchCutY > notchLowY + 30.0f);
    CHECK(notchCutY > notchHighY + 30.0f);

    // Contrast with BP12 (options[0] == 2 -> filterType == 2): peaks near cutoff (smaller Y than passband edges).
    in.options = {2, 0, 0, -1};
    fxvis::VisualModel bpfModel{};
    adapter(in, bpfModel);
    REQUIRE(bpfModel.filterType == 2);
    REQUIRE(vis->setModel(bpfModel));
    gui::DrawList bpfDl;
    vis->build(bpfDl, ctx);
    CHECK(hasCutoffVLine(bpfDl, bpfModel, ctx.palette, fxvis::kZone));

    const float bpfLowY = curveYAtFreq(bpfDl, bpfModel, ctx.palette, fxvis::kZone, 40.0f);
    const float bpfCutY = curveYAtFreq(bpfDl, bpfModel, ctx.palette, fxvis::kZone, bpfModel.cutoffHz);
    const float bpfHighY = curveYAtFreq(bpfDl, bpfModel, ctx.palette, fxvis::kZone, 12000.0f);
    CHECK(bpfCutY < bpfLowY - 30.0f);
    CHECK(bpfCutY < bpfHighY - 30.0f);
}

TEST_CASE("fx visuals: StudioComp and MasterLimiter adapters map DSP parameter indices into meters model",
          "[gui][fx][visual][bug-12]")
{
    const auto adapter = fxvis::visualAdapter("meters");
    REQUIRE(adapter != nullptr);
    auto vis = fxvis::makeFxVisual("meters", fxvis::kZone);
    REQUIRE(vis != nullptr);

    // StudioComp: threshold@0, ratio@1, softKnee = true.
    {
        fxvis::VisualInputs in{};
        in.effect = "studioComp";
        in.knob01 = {0.35f, 0.5f, 0.1f, 0.2f, 0.4f, 1.0f};
        in.options = {0, 0, 0, -1};
        fxvis::VisualModel m{};
        adapter(in, m);
        CHECK(m.threshold == Catch::Approx(0.35f));
        CHECK(m.ratio == Catch::Approx(1.0f + 19.0f * 0.5f));
        CHECK(m.softKnee);
        CHECK(vis->setModel(m));
    }

    // MasterLimiter: gain@0 (0..24 dB), ceiling@1 (-12..0 dB), softKnee from mode == 2 or softClip@3 > 0.05.
    {
        fxvis::VisualInputs in{};
        in.effect = "masterLimiter";
        in.knob01 = {0.5f, 0.5f, 0.2f, 0.0f, 1.0f, 0.0f}; // +12 dB gain, -6 dB ceiling -> -18 dB effective threshold
        in.options = {0, -1, -1, -1};
        fxvis::VisualModel m{};
        adapter(in, m);
        CHECK(m.threshold == Catch::Approx((-18.0f + 48.0f) / 48.0f));
        CHECK(m.ratio == Catch::Approx(100.0f));
        CHECK_FALSE(m.softKnee);

        in.options = {2, -1, -1, -1}; // Soft mode
        adapter(in, m);
        CHECK(m.softKnee);

        in.options = {0, -1, -1, -1};
        in.knob01[3] = 0.2f; // softClip > 0.05
        adapter(in, m);
        CHECK(m.softKnee);
        CHECK(vis->setModel(m));
    }
}
