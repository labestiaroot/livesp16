// Tactile touch interaction for EffectPanel's visual zone (PR-B4C):
// zero-jump 1D/2D parameter pickup (Relative / Catch + SHIFT Direct Set), floating +44 lpx numeric/catch overlay,
// safe double-tap resets (EQ Gain -> 0.0 dB, Utility Pan -> C), and per-family hit-testing via fxvis::layout::*.
#include "gui/screens/effects/EffectPanel.h"

#include "gui/core/Touch.h"
#include "gui/screens/effects/visuals/VisualDraw.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui::screens::effects_detail
{
namespace
{
constexpr double kDoubleTapWindowMs = 320.0;
constexpr float kDoubleTapRadiusLpx = 28.0f;
constexpr int kTapTargetEqBase = 100;
constexpr int kTapTargetUtilityPan = 200;

float expMap(float v01, float lo, float hi) noexcept
{
    return lo * std::pow(hi / lo, std::clamp(v01, 0.0f, 1.0f));
}
} // namespace

float EffectPanel::readKnob01(int colIdx) const
{
    if (host_ == nullptr || colIdx < 0 || colIdx >= kKnobs)
        return 0.0f;
    const auto u = static_cast<std::size_t>(colIdx);
    const ColumnSpec* spec = columns_[u];
    const auto& sv = slot();
    if (spec == nullptr || sv.columns[u].empty())
        return 0.0f;
    float v = value(sv.columns[u]);
    lockedValue(*spec, sv.columns[u], v);
    return spec->normalised(v);
}

void EffectPanel::applyKnob01(int colIdx, float val01)
{
    if (host_ == nullptr || colIdx < 0 || colIdx >= kKnobs)
        return;
    const auto u = static_cast<std::size_t>(colIdx);
    const ColumnSpec* spec = columns_[u];
    const auto& sv = slot();
    if (spec == nullptr || sv.columns[u].empty())
        return;
    const float n = std::clamp(std::isfinite(val01) ? val01 : 0.0f, 0.0f, 1.0f);
    float raw = spec->minValue + n * (spec->maxValue - spec->minValue);
    if (spec->kind == ColumnSpec::Kind::Integer || spec->kind == ColumnSpec::Kind::Enum ||
        spec->kind == ColumnSpec::Kind::Bool)
        raw = std::round(raw);
    raw = spec->clamp(raw);
    const auto& st = host_->state();
    if (! deviceMode_ && ! sendB_ && st.stepHeld > 0 && spec->lockable)
        host_->values().setLock(sv.columns[u], st.trackScope(), st.heldPatternStep(), raw);
    else
        setValue(sv.columns[u], raw);
}

void EffectPanel::updateVisualOverlay(float fx, float fy, std::string_view label, int colIdx,
                                      gui::touch::GesturePhase phase, float ghost01, int catchDir, RectF targetRect,
                                      bool crosshair)
{
    if (host_ == nullptr)
        return;
    gui::touch::TouchOverlayState ov{};
    ov.active = true;
    ov.fingerX = fx;
    ov.fingerY = fy;
    ov.phase = phase;
    ov.ghostValue01 = std::clamp(std::isfinite(ghost01) ? ghost01 : 0.0f, 0.0f, 1.0f);
    ov.catchDir = catchDir;
    ov.targetRect = targetRect;
    ov.showCrosshair = crosshair;

    const auto& sv = slot();
    const auto formatCol = [&](int idx, char* buf, int cap) -> int
    {
        if (idx < 0 || idx >= kKnobs)
            return 0;
        const auto u = static_cast<std::size_t>(idx);
        const ColumnSpec* spec = columns_[u];
        if (spec == nullptr || sv.columns[u].empty())
            return 0;
        float v = value(sv.columns[u]);
        lockedValue(*spec, sv.columns[u], v);
        return std::clamp(spec->formatValue(v, buf, cap), 0, cap - 1);
    };

    char lblBuf[32]{};
    char valBuf[64]{};
    std::string_view lbl = label;
    std::string_view val{};

    if (visualDragMode_ == VisualDragMode::Pickup2D && dragColX_ >= 0 && dragColY_ >= 0 &&
        columns_[static_cast<std::size_t>(dragColX_)] != nullptr &&
        columns_[static_cast<std::size_t>(dragColY_)] != nullptr)
    {
        const auto* sx = columns_[static_cast<std::size_t>(dragColX_)];
        const auto* sy = columns_[static_cast<std::size_t>(dragColY_)];
        if (lbl.empty())
        {
            const int ln = std::snprintf(lblBuf, sizeof lblBuf, "%.*s / %.*s", static_cast<int>(sx->label.size()),
                                         sx->label.data(), static_cast<int>(sy->label.size()), sy->label.data());
            if (ln > 0)
                lbl = {lblBuf, static_cast<std::size_t>(std::min(ln, static_cast<int>(sizeof lblBuf) - 1))};
        }
        char vx[24]{};
        char vy[24]{};
        const int nx = formatCol(dragColX_, vx, static_cast<int>(sizeof vx));
        const int ny = formatCol(dragColY_, vy, static_cast<int>(sizeof vy));
        const int vn = std::snprintf(valBuf, sizeof valBuf, "%.*s / %.*s", nx, vx, ny, vy);
        if (vn > 0)
            val = {valBuf, static_cast<std::size_t>(std::min(vn, static_cast<int>(sizeof valBuf) - 1))};
    }
    else
    {
        const int activeCol =
            (colIdx >= 0 && colIdx < kKnobs && columns_[static_cast<std::size_t>(colIdx)] != nullptr)
                ? colIdx
                : ((dragColY_ >= 0 && columns_[static_cast<std::size_t>(dragColY_)] != nullptr) ? dragColY_
                                                                                                : dragColX_);
        if (activeCol >= 0 && activeCol < kKnobs)
        {
            const auto* s = columns_[static_cast<std::size_t>(activeCol)];
            if (s != nullptr)
            {
                if (lbl.empty())
                    lbl = s->label;
                const int n = formatCol(activeCol, valBuf, static_cast<int>(sizeof valBuf));
                if (n > 0)
                    val = {valBuf, static_cast<std::size_t>(n)};
            }
        }
    }

    ov.setText(lbl, val);
    host_->setTouchOverlay(ov);
}

void EffectPanel::cancelTouchGestures()
{
    chainReorder_.cancel();
    reorderSourceSlot_ = -1;
    reorderTargetSlot_ = -1;
    reorderFingerX_ = 0.0f;
    reorderStartX_ = 0.0f;
    visualPickup1D_.cancel();
    visualPickup2D_.cancel();
    visualDragMode_ = VisualDragMode::None;
    dragColX_ = -1;
    dragColY_ = -1;
    drag1DHorizontal_ = false;
    dragTargetRect_ = {};
    if (host_ != nullptr)
        host_->clearTouchOverlay();
}

bool EffectPanel::handleVisualTouch(const hal::ControlEvent& e, UiContext& ctx)
{
    if (host_ == nullptr || ! visual_)
        return false;
    const float fx = touch::x(e);
    const float fy = touch::y(e);
    if (! std::isfinite(fx) || ! std::isfinite(fy))
        return false;

    const bool shift = host_->state().shift;

    // --- Active gesture drag ---
    if (e.value == touch::kDrag)
    {
        if (visualDragMode_ == VisualDragMode::Pickup1D)
        {
            const auto res = visualPickup1D_.move(drag1DHorizontal_ ? fx : fy, shift);
            if (res.valueChanged)
                applyKnob01(dragColX_, res.value01);
            updateVisualOverlay(fx, fy, {}, dragColX_, res.phase, visualPickup1D_.startValue01(),
                                visualPickup1D_.catchDirection(), dragTargetRect_, false);
            return true;
        }
        if (visualDragMode_ == VisualDragMode::Pickup2D)
        {
            const auto res = visualPickup2D_.move(fx, fy, shift);
            if (res.valueChanged)
            {
                if (dragColX_ >= 0)
                    applyKnob01(dragColX_, res.x01);
                if (dragColY_ >= 0)
                    applyKnob01(dragColY_, res.y01);
            }
            const int catchDir =
                visualPickup2D_.catchDirY() != 0 ? visualPickup2D_.catchDirY() : visualPickup2D_.catchDirX();
            const float ghost01 =
                visualPickup2D_.catchDirY() != 0 ? visualPickup2D_.startY01() : visualPickup2D_.startX01();
            updateVisualOverlay(fx, fy, {}, dragColX_, res.phase, ghost01, catchDir, dragTargetRect_, true);
            return true;
        }
        return false;
    }

    // --- Active gesture release (+ safe double-tap reset) ---
    if (e.value == touch::kUp)
    {
        if (visualDragMode_ == VisualDragMode::None)
            return false;
        const int colX = dragColX_;
        const int colY = dragColY_;
        const bool horiz = drag1DHorizontal_;
        bool wasCleanTap = false;
        if (visualDragMode_ == VisualDragMode::Pickup1D)
            wasCleanTap = visualPickup1D_.end().wasCleanTap;
        else if (visualDragMode_ == VisualDragMode::Pickup2D)
            wasCleanTap = visualPickup2D_.end().wasCleanTap;

        visualDragMode_ = VisualDragMode::None;
        dragColX_ = -1;
        dragColY_ = -1;
        drag1DHorizontal_ = false;
        dragTargetRect_ = {};
        host_->clearTouchOverlay();

        if (! wasCleanTap)
        {
            lastVisualTapTarget_ = -1;
            return true;
        }

        int tapTarget = -1;
        int resetCol = -1;
        const std::string_view eff = slot().effect;
        if (eff == "eq2" || eff == "studioEq")
        {
            tapTarget = kTapTargetEqBase + selectedEqBand_;
            resetCol = colY >= 0 ? colY : colX;
        }
        else if (eff == "utility" && horiz && colX == 3)
        {
            tapTarget = kTapTargetUtilityPan;
            resetCol = 3;
        }

        if (tapTarget >= 0 && resetCol >= 0)
        {
            const double dt = ctx.nowMs - lastVisualTapMs_;
            const float dist = std::hypot(fx - lastVisualTapX_, fy - lastVisualTapY_);
            if (tapTarget == lastVisualTapTarget_ && dt >= 0.0 && dt <= kDoubleTapWindowMs &&
                dist <= kDoubleTapRadiusLpx)
            {
                const auto u = static_cast<std::size_t>(resetCol);
                if (u < columns_.size() && columns_[u] != nullptr)
                    applyKnob01(resetCol, columns_[u]->normalised(0.0f));
                lastVisualTapMs_ = -1e9;
                lastVisualTapX_ = -1e9f;
                lastVisualTapY_ = -1e9f;
                lastVisualTapTarget_ = -1;
            }
            else
            {
                lastVisualTapMs_ = ctx.nowMs;
                lastVisualTapX_ = fx;
                lastVisualTapY_ = fy;
                lastVisualTapTarget_ = tapTarget;
            }
        }
        else
        {
            lastVisualTapTarget_ = -1;
        }
        return true;
    }

    if (e.value != touch::kDown)
        return false;

    const RectF z = visual_->bounds();
    if (! contains(z, fx, fy))
        return false;

    const auto& sv = slot();
    const std::string_view eff = sv.effect;
    const auto mode = host_->touchPickupMode();

    const auto start1D = [&](int col, bool horizontal, RectF targetRect) -> bool
    {
        if (col < 0 || col >= kKnobs || columns_[static_cast<std::size_t>(col)] == nullptr)
            return false;
        const float pos = horizontal ? fx : fy;
        const float tMin = horizontal ? targetRect.x : targetRect.y;
        const float tMax = horizontal ? targetRect.right() : targetRect.bottom();
        const auto res = visualPickup1D_.begin(pos, readKnob01(col), tMin, tMax, ! horizontal, mode, shift);
        visualDragMode_ = VisualDragMode::Pickup1D;
        dragColX_ = col;
        dragColY_ = -1;
        drag1DHorizontal_ = horizontal;
        dragTargetRect_ = targetRect;
        if (res.valueChanged)
            applyKnob01(col, res.value01);
        updateVisualOverlay(fx, fy, {}, col, res.phase, visualPickup1D_.startValue01(),
                            visualPickup1D_.catchDirection(), targetRect, false);
        return true;
    };

    const auto start2D = [&](int colX, int colY, RectF targetRect) -> bool
    {
        const bool hasX = colX >= 0 && colX < kKnobs && columns_[static_cast<std::size_t>(colX)] != nullptr;
        const bool hasY = colY >= 0 && colY < kKnobs && columns_[static_cast<std::size_t>(colY)] != nullptr;
        if (! hasX && ! hasY)
            return false;
        const auto res =
            visualPickup2D_.begin(fx, fy, readKnob01(colX), readKnob01(colY), targetRect, true, mode, shift);
        visualDragMode_ = VisualDragMode::Pickup2D;
        dragColX_ = hasX ? colX : -1;
        dragColY_ = hasY ? colY : -1;
        drag1DHorizontal_ = false;
        dragTargetRect_ = targetRect;
        if (res.valueChanged)
        {
            if (hasX)
                applyKnob01(colX, res.x01);
            if (hasY)
                applyKnob01(colY, res.y01);
        }
        const int catchDir =
            visualPickup2D_.catchDirY() != 0 ? visualPickup2D_.catchDirY() : visualPickup2D_.catchDirX();
        const float ghost01 =
            visualPickup2D_.catchDirY() != 0 ? visualPickup2D_.startY01() : visualPickup2D_.startX01();
        updateVisualOverlay(fx, fy, {}, dragColX_, res.phase, ghost01, catchDir, targetRect, true);
        return true;
    };

    // 1. Dynamics: compressor, studioComp, masterLimiter, ducker
    if (eff == "compressor" || eff == "studioComp" || eff == "masterLimiter" || eff == "ducker")
    {
        if (contains(fxvis::layout::dynamicsScBadgeRect(z), fx, fy))
        {
            if (deviceMode_)
                openDeviceSidechainPicker();
            else if (eff == "ducker" && optionSpecs_[1] != nullptr)
                activateOption(1, -1.0f);
            return true;
        }
        const RectF outR = fxvis::layout::dynamicsOutMeterRect(z);
        if (contains(outR, fx, fy))
        {
            const int outCol = (eff == "compressor" || eff == "studioComp") ? 4 : (eff == "masterLimiter" ? 0 : -1);
            if (outCol >= 0)
                return start1D(outCol, false, outR);
        }
        const RectF ratioR = fxvis::layout::dynamicsRatioZoneRect(z);
        if (contains(ratioR, fx, fy))
        {
            const int ratioCol = (eff == "compressor") ? 0 : ((eff == "studioComp") ? 1 : ((eff == "ducker") ? 5 : -1));
            if (ratioCol >= 0)
                return start1D(ratioCol, false, ratioR);
        }
        const RectF histR = fxvis::layout::dynamicsHistoryRect(z);
        const RectF mainR = contains(histR, fx, fy) ? histR : fxvis::layout::dynamicsTransferRect(z);
        const int mainCol =
            (eff == "compressor") ? 3 : ((eff == "studioComp") ? 0 : ((eff == "masterLimiter") ? 1 : 5));
        return start1D(mainCol, false, mainR);
    }

    // 2. EQ & Filters: filter, autoFilter, eq2, studioEq
    if (eff == "filter" || eff == "autoFilter")
    {
        if (contains(fxvis::layout::filterModeBadgeRect(z), fx, fy))
        {
            if (optionSpecs_[0] != nullptr)
                activateOption(0, -1.0f);
            return true;
        }
        const RectF g = fxvis::layout::responseGraphRect(z);
        if (contains(g, fx, fy))
            return start2D(0, eff == "autoFilter" ? 1 : 2, g);
        return false;
    }
    if (eff == "eq2" || eff == "studioEq")
    {
        const RectF g = fxvis::layout::responseGraphRect(z);
        if (! contains(g, fx, fy))
            return false;
        const float zy = g.y + g.h * 0.5f;
        const float scale = std::max(1.0f, g.h / 40.0f);
        const bool isStudio = (eff == "studioEq");
        const int nBands = isStudio ? 3 : 2;
        int bestBand = 0;
        float bestDist = 1e9f;
        for (int b = 0; b < nBands; ++b)
        {
            float freqHz = 1000.0f;
            float nodeDb = 0.0f;
            if (isStudio)
            {
                if (b == 0)
                {
                    freqHz = expMap(readKnob01(1), 30.0f, 500.0f);
                    nodeDb = (readKnob01(0) - 0.5f) * 18.0f;
                }
                else if (b == 1)
                {
                    freqHz = expMap(readKnob01(2), 150.0f, 8000.0f);
                    nodeDb = (readKnob01(3) - 0.5f) * 36.0f;
                }
                else
                {
                    freqHz = 4000.0f;
                    nodeDb = (readKnob01(5) - 0.5f) * 18.0f;
                }
            }
            else
            {
                freqHz = expMap(readKnob01(3 * b + 1), 20.0f, 20000.0f);
                const float gainDb = (readKnob01(3 * b + 2) - 0.5f) * 36.0f;
                const auto u = static_cast<std::size_t>(b);
                const int bType =
                    optionSpecs_[u] != nullptr ? enumIndex(*optionSpecs_[u], value(sv.options[u].key)) : 2;
                nodeDb = (bType == 3 || bType == 4) ? 0.0f : (bType == 2 ? gainDb : gainDb * 0.5f);
            }
            const float hx = std::clamp(fxvis::logX(freqHz, g.x, g.right()), g.x + 16.0f, g.right() - 16.0f);
            const float hy =
                std::clamp(zy - std::clamp(nodeDb, -20.0f, 20.0f) * scale, g.y + 16.0f, g.bottom() - 16.0f);
            const float d = std::hypot(fx - hx, fy - hy);
            if (d < bestDist)
            {
                bestDist = d;
                bestBand = b;
            }
        }
        selectedEqBand_ = bestBand;
        if (isStudio)
        {
            if (bestBand == 0)
                return start2D(1, 0, g);
            if (bestBand == 1)
                return start2D(2, 3, g);
            return start1D(5, false, g);
        }
        return bestBand == 0 ? start2D(1, 2, g) : start2D(4, 5, g);
    }

    // 3. Delays: delay, delayBus, multiDelay
    if (eff == "delay" || eff == "delayBus" || eff == "multiDelay")
    {
        const RectF mixR = fxvis::layout::rightMixStripRect(z);
        if (contains(mixR, fx, fy))
            return start1D(5, false, mixR);
        const RectF toneR = fxvis::layout::delayToneZoneRect(z);
        if (contains(toneR, fx, fy))
            return start1D(2, false, toneR);
        const RectF tlR = fxvis::layout::delayTimelineRect(z);
        if (contains(tlR, fx, fy))
            return start2D(0, 1, tlR);
        return false;
    }

    // 4. Distortion / Saturator / LoFi
    if (eff == "distortion")
        return start2D(4, 0, z);
    if (eff == "saturator")
        return start2D(1, 0, z);
    if (eff == "lofi")
        return start2D(1, 2, fxvis::layout::lofiMainRect(z));

    // 5. Modulation: chorus, flanger, phaser
    if (eff == "chorus" || eff == "flanger" || eff == "phaser")
    {
        const RectF barR = fxvis::layout::modBottomBarRect(z);
        if (contains(barR, fx, fy))
            return start1D(eff == "chorus" ? 2 : 4, true, barR);
        const RectF mainR = fxvis::layout::modMainRect(z);
        if (contains(mainR, fx, fy))
            return start2D(0, 1, mainR);
        return false;
    }

    // 6. Reverbs / Pitch / Utility / Plugin / GainTest
    if (eff == "reverb" || eff == "multiReverb")
    {
        const RectF mixR = fxvis::layout::rightMixStripRect(z);
        if (contains(mixR, fx, fy))
            return start1D(5, false, mixR);
        const RectF mainR = fxvis::layout::reverbMainRect(z);
        const float splitX = fxvis::layout::reverbPreDelaySplitX(z);
        if (fx < splitX)
        {
            const RectF preR{mainR.x, mainR.y, std::max(1.0f, splitX - mainR.x), mainR.h};
            return start1D(eff == "multiReverb" ? 1 : 0, true, preR);
        }
        const RectF tailR{splitX, mainR.y, std::max(1.0f, mainR.right() - splitX), mainR.h};
        return eff == "multiReverb" ? start2D(0, 2, tailR) : start2D(2, 3, tailR);
    }
    if (eff == "vpitch")
    {
        const RectF mixR = fxvis::layout::rightMixStripRect(z);
        if (contains(mixR, fx, fy))
            return start1D(5, false, mixR);
        const RectF mainR = fxvis::layout::pitchMainRect(z);
        if (contains(mainR, fx, fy))
            return start2D(0, 1, mainR);
        return false;
    }
    if (eff == "utility")
    {
        const RectF panR = fxvis::layout::utilityPanBarRect(z);
        if (contains(panR, fx, fy))
            return start1D(3, true, panR);
        const RectF padR = fxvis::layout::utilityPadRect(z);
        if (contains(padR, fx, fy))
            return start2D(1, 0, padR);
        const RectF metersR = fxvis::layout::utilityMetersRect(z);
        if (contains(metersR, fx, fy))
            return start2D(1, 0, metersR);
        return false;
    }
    if (eff == "plugin")
    {
        for (int i = 0; i < kKnobs; ++i)
        {
            const RectF macroR = fxvis::layout::pluginMacroRect(z, i);
            if (contains(macroR, fx, fy))
            {
                activeVisualMacro_ = i;
                return start1D(i, false, macroR) || true;
            }
        }
        return false;
    }
    if (eff == "gainTest")
        return start1D(0, false, z);

    return false;
}
} // namespace gui::screens::effects_detail
