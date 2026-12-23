// Contextual Deep Copy/Delete popups (PR-TWL-03B, ADR-TWL-04 §7):
//   "track.copyToTrack"   dual 4x4 | 4x4 Scene (R01..R16) + Track (T01..T16) picker -> track.copyTo
//   "track.copyToScene"   4x4 multi-select Scene mask (R01..R16) + ALL SCENES -> track.copyToScenes
//   "scene.copyToScene"   4x4 destination Scene picker (R01..R16) -> scene.copyTo
//   "confirm.deleteTrack" destructive confirmation -> track.delete (a = scene, b = track, c = 1)
//   "confirm.deleteScene" destructive confirmation -> scene.delete (a = scene)
#include "base/Limits.h"
#include "gui/core/CommandIds.h"
#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/core/UiState.h"
#include "gui/popups/Popups.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/Message.h"
#include "gui/widgets/Toggle.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>

namespace gui::popups
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr RectF kCloseHit{L::modalPanel.x + L::modalPanel.w - 48.0f, L::modalPanel.y + 4.0f, 44.0f, 48.0f};
constexpr RectF kBtnAllScenes{112.0f, 616.0f, 200.0f, 56.0f};
constexpr RectF kBtnIncludeSeqDual{112.0f, 616.0f, 260.0f, 56.0f};
constexpr RectF kBtnIncludeSeqMulti{332.0f, 616.0f, 260.0f, 56.0f};
constexpr RectF kBtnCancel{804.0f, 616.0f, 172.0f, 56.0f};
constexpr RectF kBtnCommit{996.0f, 616.0f, 172.0f, 56.0f};

static_assert(L::onGrid(L::modalPanel));
static_assert(L::onGrid(kCloseHit));
static_assert(L::onGrid(kBtnAllScenes));
static_assert(L::onGrid(kBtnIncludeSeqDual));
static_assert(L::onGrid(kBtnIncludeSeqMulti));
static_assert(L::onGrid(kBtnCancel));
static_assert(L::onGrid(kBtnCommit));

int activeSceneIndex(const UiState& st) noexcept
{
    return st.activeScene();
}

int activeTrackIndex(const UiState& st) noexcept
{
    return std::clamp(st.selectedTrack - 1, 0, base::kTracks - 1);
}

constexpr RectF dualSceneCellRect(int idx0) noexcept
{
    const int row = 3 - idx0 / 4;
    const int col = idx0 % 4;
    return {112.0f + 128.0f * static_cast<float>(col), 196.0f + 96.0f * static_cast<float>(row), 120.0f, 84.0f};
}

constexpr RectF dualTrackCellRect(int idx0) noexcept
{
    const int row = 3 - idx0 / 4;
    const int col = idx0 % 4;
    return {664.0f + 128.0f * static_cast<float>(col), 196.0f + 96.0f * static_cast<float>(row), 120.0f, 84.0f};
}

constexpr RectF wideSceneCellRect(int idx0) noexcept
{
    const int row = 3 - idx0 / 4;
    const int col = idx0 % 4;
    return {112.0f + 268.0f * static_cast<float>(col), 176.0f + 100.0f * static_cast<float>(row), 252.0f, 88.0f};
}

static_assert(L::onGrid(dualSceneCellRect(0)));
static_assert(L::onGrid(dualTrackCellRect(0)));
static_assert(L::onGrid(wideSceneCellRect(0)));

void drawSceneCell(DrawList& dl, const UiContext& ctx, RectF r, int idx0, const RackSummary& rack, bool selected,
                   bool isSource, bool focused, std::string_view badgeText)
{
    const auto& p = ctx.palette;
    const int n1 = std::clamp(idx0 + 1, 1, base::kScenes);
    const int colIdx = rack.colour >= 0 ? (rack.colour & (base::kScenes - 1)) + 1 : n1;
    const auto colour = theme::trackColour(colIdx);

    dl.fill(r, selected ? theme::withOpacity(colour, 0.22f) : p.surface2, tk::radiusS);

    char num[24];
    std::snprintf(num, sizeof num, "R%02d", n1);
    dl.fill({r.x + 8.0f, r.y + 8.0f, 36.0f, 22.0f},
            (rack.hasContent || selected) ? colour : theme::trackColour(colIdx, true), tk::radiusXs);
    dl.text(r.x + 26.0f, r.y + 19.0f, Align::Centre, TextStyleId::Caption,
            (rack.hasContent || selected) ? p.onAccent : p.text1, num);

    if (! badgeText.empty())
    {
        dl.fill({r.right() - 48.0f, r.y + 8.0f, 40.0f, 22.0f}, isSource ? p.surface1 : p.accent, tk::radiusXs);
        dl.text(r.right() - 28.0f, r.y + 19.0f, Align::Centre, TextStyleId::Caption, isSource ? p.text2 : p.onAccent,
                badgeText);
    }

    const auto rname = rack.name.view();
    if (! rname.empty())
    {
        char buf[32];
        dl.text(r.x + 10.0f, r.y + 52.0f, Align::Left, TextStyleId::BodyStrong, p.text1,
                TrackTile::middleTruncate(rname, r.w - 20.0f, TextStyleId::BodyStrong, ctx.measure, buf, sizeof buf));
    }
    else
    {
        char defName[24];
        std::snprintf(defName, sizeof defName, "SCN %02d", n1);
        dl.text(r.x + 10.0f, r.y + 52.0f, Align::Left, TextStyleId::BodyStrong,
                (rack.hasContent || selected) ? p.text1 : p.text3, defName);
    }

    if (selected)
        dl.stroke(r, p.accent, 2.0f, tk::radiusS);
    else
        dl.stroke(r, p.border, 1.0f, tk::radiusS);
    if (focused)
        draw::focusRing(dl, p, r, tk::radiusS);
}

void drawTrackCell(DrawList& dl, const UiContext& ctx, RectF r, int idx0, const TrackSummary* summary, bool selected,
                   bool isSource, bool focused)
{
    const auto& p = ctx.palette;
    const int n1 = std::clamp(idx0 + 1, 1, base::kTracks);
    const auto colour = theme::trackColour(n1);
    const bool hasContent = summary != nullptr && summary->hasContent;

    dl.fill(r, selected ? theme::withOpacity(colour, 0.22f) : p.surface2, tk::radiusS);

    char num[24];
    std::snprintf(num, sizeof num, "T%02d", n1);
    dl.fill({r.x + 8.0f, r.y + 8.0f, 36.0f, 22.0f}, (hasContent || selected) ? colour : theme::trackColour(n1, true),
            tk::radiusXs);
    dl.text(r.x + 26.0f, r.y + 19.0f, Align::Centre, TextStyleId::Caption,
            (hasContent || selected) ? p.onAccent : p.text1, num);

    if (isSource)
    {
        dl.fill({r.right() - 48.0f, r.y + 8.0f, 40.0f, 22.0f}, p.surface1, tk::radiusXs);
        dl.text(r.right() - 28.0f, r.y + 19.0f, Align::Centre, TextStyleId::Caption, p.text2, "SRC");
    }

    if (summary != nullptr && summary->hasContent && ! summary->name.empty())
    {
        char buf[32];
        dl.text(r.x + 10.0f, r.y + 52.0f, Align::Left, TextStyleId::BodyStrong, p.text1,
                TrackTile::middleTruncate(summary->name, r.w - 20.0f, TextStyleId::BodyStrong, ctx.measure, buf,
                                          sizeof buf));
    }
    else
    {
        char defName[24];
        std::snprintf(defName, sizeof defName, "TRK %02d", n1);
        dl.text(r.x + 10.0f, r.y + 52.0f, Align::Left, TextStyleId::BodyStrong, selected ? p.text1 : p.text3, defName);
    }

    if (selected)
        dl.stroke(r, p.accent, 2.0f, tk::radiusS);
    else
        dl.stroke(r, p.border, 1.0f, tk::radiusS);
    if (focused)
        draw::focusRing(dl, p, r, tk::radiusS);
}

// --- track.copyToTrack -----------------------------------------------------------------------------------------------
class CopyToTrackPopup final : public PopupWidget
{
public:
    explicit CopyToTrackPopup(const UiState& st) noexcept
        : PopupWidget(PopupSpec::Kind::Modal), srcScene_(activeSceneIndex(st)), srcTrack_(activeTrackIndex(st)),
          dstScene_(srcScene_), dstTrack_((srcTrack_ + 1) % base::kTracks)
    {
    }

    RectF bounds() const noexcept override { return place(L::modalPanel); }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const auto panel = bounds();
        draw::panel(dl, p, panel);
        draw::titleBand(dl, p, panel, L::modalTitleH, "COPY TRACK TO", false, true, true);

        const UiState kEmpty{};
        const auto& st = state != nullptr ? *state : kEmpty;
        const int activeScene = st.activeScene();

        char srcBuf[48];
        std::snprintf(srcBuf, sizeof srcBuf, "SOURCE: R%02d \xE2\x80\xBA T%02d", srcScene_ + 1, srcTrack_ + 1);
        dl.text(panel.x + 24.0f, panel.y + 78.0f, Align::Left, TextStyleId::Label, p.text2, srcBuf);

        char dstBuf[48];
        std::snprintf(dstBuf, sizeof dstBuf, "TARGET: R%02d \xE2\x80\xBA T%02d", dstScene_ + 1, dstTrack_ + 1);
        dl.text(panel.right() - 24.0f, panel.y + 78.0f, Align::Right, TextStyleId::Label, p.accent, dstBuf);

        dl.text(panel.x + 24.0f, panel.y + 112.0f, Align::Left, TextStyleId::Caption, p.text3, "SCENE (R01-R16)");
        dl.text(panel.x + 576.0f, panel.y + 112.0f, Align::Left, TextStyleId::Caption, p.text3, "TRACK (T01-T16)");
        draw::vline(dl, panel.x + 552.0f, panel.y + 104.0f, panel.y + 516.0f, p.border);

        for (int i = 0; i < base::kScenes; ++i)
        {
            const auto& rack = st.racks[static_cast<std::size_t>(i)];
            drawSceneCell(dl, ctx, place(dualSceneCellRect(i)), i, rack, i == dstScene_, i == srcScene_, focus_ == i,
                          i == srcScene_ ? std::string_view("SRC") : std::string_view{});
        }
        for (int i = 0; i < base::kTracks; ++i)
        {
            const TrackSummary* sum = dstScene_ == activeScene ? &st.tracks[static_cast<std::size_t>(i)] : nullptr;
            const bool isSrc = (dstScene_ == srcScene_ && i == srcTrack_);
            drawTrackCell(dl, ctx, place(dualTrackCellRect(i)), i, sum, i == dstTrack_, isSrc,
                          focus_ == base::kScenes + i);
        }

        draw::hline(dl, panel.x + 24.0f, panel.right() - 24.0f, panel.y + 532.0f, p.border);
        Toggle::draw(
            dl, ctx, place(kBtnIncludeSeqDual),
            {withSeq_ ? "INCLUDE SEQ: ON" : "INCLUDE SEQ: OFF", withSeq_, false, false, focus_ == kFocusIncludeSeq});
        Button::draw(dl, ctx, place(kBtnCancel), {"CANCEL", ButtonStyle::Plain, false, false, focus_ == kFocusCancel});
        Button::draw(dl, ctx, place(kBtnCommit), {"COPY", ButtonStyle::Primary, false, false, focus_ == kFocusCopy});
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (e.control == hal::Control::Back && e.kind == Kind::Press)
        {
            cancel();
            return true;
        }
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            const int total = kFocusCopy + 1;
            focus_ = ((focus_ + e.value) % total + total) % total;
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            activateFocus();
            return true;
        }
        if (touch::isTouch(e))
        {
            const float tx = touch::x(e), ty = touch::y(e);
            if (! std::isfinite(tx) || ! std::isfinite(ty))
                return false;
            if (e.value == touch::kDown)
            {
                touchScroll_.cancel();
                touchKind_ = 0;
                touchIdx_ = -1;
                if (contains(place(kCloseHit), tx, ty) || contains(place(kBtnCancel), tx, ty))
                {
                    cancel();
                    return true;
                }
                if (contains(place(kBtnIncludeSeqDual), tx, ty))
                {
                    withSeq_ = ! withSeq_;
                    focus_ = kFocusIncludeSeq;
                    return true;
                }
                if (contains(place(kBtnCommit), tx, ty))
                {
                    commit();
                    return true;
                }
                for (int i = 0; i < base::kScenes; ++i)
                    if (contains(place(dualSceneCellRect(i)), tx, ty))
                    {
                        touchScroll_.begin(ty, 96.0f);
                        touchKind_ = 1;
                        touchIdx_ = i;
                        return true;
                    }
                for (int i = 0; i < base::kTracks; ++i)
                    if (contains(place(dualTrackCellRect(i)), tx, ty))
                    {
                        touchScroll_.begin(ty, 96.0f);
                        touchKind_ = 2;
                        touchIdx_ = i;
                        return true;
                    }
                return true;
            }
            if (e.value == touch::kDrag)
            {
                if (! touchScroll_.active())
                    return false;
                touchScroll_.move(ty, state != nullptr && state->shift);
                return true;
            }
            if (e.value == touch::kUp)
            {
                if (! touchScroll_.active())
                    return false;
                const auto sr = touchScroll_.end();
                const int kind = touchKind_, idx = touchIdx_;
                touchKind_ = 0;
                touchIdx_ = -1;
                if (sr.wasCleanTap && idx >= 0)
                {
                    if (kind == 1 && idx < base::kScenes)
                        dstScene_ = idx, focus_ = idx;
                    else if (kind == 2 && idx < base::kTracks)
                        dstTrack_ = idx, focus_ = base::kScenes + idx;
                }
                return true;
            }
        }
        return false;
    }

private:
    static constexpr int kFocusIncludeSeq = base::kScenes + base::kTracks;
    static constexpr int kFocusCancel = kFocusIncludeSeq + 1;
    static constexpr int kFocusCopy = kFocusCancel + 1;

    void activateFocus()
    {
        if (focus_ < base::kScenes)
            dstScene_ = focus_;
        else if (focus_ < base::kScenes + base::kTracks)
            dstTrack_ = focus_ - base::kScenes;
        else if (focus_ == kFocusIncludeSeq)
            withSeq_ = ! withSeq_;
        else if (focus_ == kFocusCancel)
            cancel();
        else
            commit();
    }

    void commit()
    {
        if (closed)
            return;
        if (host != nullptr)
            host->command({cmd::kTrackCopyTo, srcScene_ * base::kTracks + srcTrack_,
                           dstScene_ * base::kTracks + dstTrack_, withSeq_ ? 1 : 0});
        closed = true;
    }

    int srcScene_ = 0, srcTrack_ = 0;
    int dstScene_ = 0, dstTrack_ = 0;
    bool withSeq_ = true;
    int focus_ = kFocusCopy;
    touch::TouchScroll touchScroll_{};
    int touchKind_ = 0;
    int touchIdx_ = -1;
};

// --- track.copyToScene -----------------------------------------------------------------------------------------------
class CopyToScenePopup final : public PopupWidget
{
public:
    explicit CopyToScenePopup(const UiState& st) noexcept
        : PopupWidget(PopupSpec::Kind::Modal), srcScene_(activeSceneIndex(st)), srcTrack_(activeTrackIndex(st))
    {
    }

    RectF bounds() const noexcept override { return place(L::modalPanel); }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const auto panel = bounds();
        draw::panel(dl, p, panel);
        draw::titleBand(dl, p, panel, L::modalTitleH, "COPY TRACK TO SCENES", false, true, true);

        const UiState kEmpty{};
        const auto& st = state != nullptr ? *state : kEmpty;
        const int selectedCount = std::popcount(sceneMask_);

        char srcBuf[64];
        std::snprintf(srcBuf, sizeof srcBuf, "SOURCE: R%02d \xE2\x80\xBA T%02d", srcScene_ + 1, srcTrack_ + 1);
        dl.text(panel.x + 24.0f, panel.y + 78.0f, Align::Left, TextStyleId::Label, p.text2, srcBuf);

        char cntBuf[32];
        std::snprintf(cntBuf, sizeof cntBuf, "SELECTED: %d", selectedCount);
        dl.text(panel.right() - 24.0f, panel.y + 78.0f, Align::Right, TextStyleId::Label,
                selectedCount > 0 ? p.accent : p.text3, cntBuf);

        for (int i = 0; i < base::kScenes; ++i)
        {
            const bool isSrc = (i == srcScene_);
            const bool sel = ! isSrc && ((sceneMask_ >> i) & 1u) != 0;
            const auto& rack = st.racks[static_cast<std::size_t>(i)];
            const std::string_view badge = isSrc ? "SOURCE" : (sel ? "SEL" : std::string_view{});
            drawSceneCell(dl, ctx, place(wideSceneCellRect(i)), i, rack, sel, isSrc, focus_ == i, badge);
        }

        draw::hline(dl, panel.x + 24.0f, panel.right() - 24.0f, panel.y + 532.0f, p.border);
        const bool allSelected = (sceneMask_ == allNonSourceMask());
        Button::draw(
            dl, ctx, place(kBtnAllScenes),
            {"ALL SCENES", allSelected ? ButtonStyle::Primary : ButtonStyle::Plain, false, false, focus_ == kFocusAll});
        Toggle::draw(
            dl, ctx, place(kBtnIncludeSeqMulti),
            {withSeq_ ? "INCLUDE SEQ: ON" : "INCLUDE SEQ: OFF", withSeq_, false, false, focus_ == kFocusIncludeSeq});
        Button::draw(dl, ctx, place(kBtnCancel), {"CANCEL", ButtonStyle::Plain, false, false, focus_ == kFocusCancel});
        Button::draw(dl, ctx, place(kBtnCommit),
                     {"APPLY", ButtonStyle::Primary, sceneMask_ == 0, false, focus_ == kFocusApply});
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (e.control == hal::Control::Back && e.kind == Kind::Press)
        {
            cancel();
            return true;
        }
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            const int total = kFocusApply + 1;
            focus_ = ((focus_ + e.value) % total + total) % total;
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            activateFocus();
            return true;
        }
        if (touch::isTouch(e))
        {
            const float tx = touch::x(e), ty = touch::y(e);
            if (! std::isfinite(tx) || ! std::isfinite(ty))
                return false;
            if (e.value == touch::kDown)
            {
                touchScroll_.cancel();
                touchScene_ = -1;
                if (contains(place(kCloseHit), tx, ty) || contains(place(kBtnCancel), tx, ty))
                {
                    cancel();
                    return true;
                }
                if (contains(place(kBtnAllScenes), tx, ty))
                {
                    toggleAllScenes();
                    focus_ = kFocusAll;
                    return true;
                }
                if (contains(place(kBtnIncludeSeqMulti), tx, ty))
                {
                    withSeq_ = ! withSeq_;
                    focus_ = kFocusIncludeSeq;
                    return true;
                }
                if (contains(place(kBtnCommit), tx, ty))
                {
                    if (sceneMask_ != 0)
                        commit();
                    return true;
                }
                for (int i = 0; i < base::kScenes; ++i)
                    if (contains(place(wideSceneCellRect(i)), tx, ty))
                    {
                        touchScroll_.begin(ty, 100.0f);
                        touchScene_ = i;
                        return true;
                    }
                return true;
            }
            if (e.value == touch::kDrag)
            {
                if (! touchScroll_.active())
                    return false;
                touchScroll_.move(ty, state != nullptr && state->shift);
                return true;
            }
            if (e.value == touch::kUp)
            {
                if (! touchScroll_.active())
                    return false;
                const auto sr = touchScroll_.end();
                const int idx = touchScene_;
                touchScene_ = -1;
                if (sr.wasCleanTap && idx >= 0 && idx < base::kScenes)
                {
                    toggleScene(idx);
                    focus_ = idx;
                }
                return true;
            }
        }
        return false;
    }

private:
    static constexpr int kFocusAll = base::kScenes;
    static constexpr int kFocusIncludeSeq = kFocusAll + 1;
    static constexpr int kFocusCancel = kFocusIncludeSeq + 1;
    static constexpr int kFocusApply = kFocusCancel + 1;

    std::uint16_t allNonSourceMask() const noexcept
    {
        const std::uint16_t all = static_cast<std::uint16_t>((1u << base::kScenes) - 1u);
        return static_cast<std::uint16_t>(all & ~static_cast<std::uint16_t>(1u << srcScene_));
    }

    void toggleScene(int i) noexcept
    {
        if (i == srcScene_ || i < 0 || i >= base::kScenes)
            return;
        sceneMask_ = static_cast<std::uint16_t>(sceneMask_ ^ static_cast<std::uint16_t>(1u << i));
    }

    void toggleAllScenes() noexcept
    {
        const auto all = allNonSourceMask();
        sceneMask_ = (sceneMask_ == all) ? std::uint16_t{0} : all;
    }

    void activateFocus()
    {
        if (focus_ < base::kScenes)
            toggleScene(focus_);
        else if (focus_ == kFocusAll)
            toggleAllScenes();
        else if (focus_ == kFocusIncludeSeq)
            withSeq_ = ! withSeq_;
        else if (focus_ == kFocusCancel)
            cancel();
        else if (sceneMask_ != 0)
            commit();
    }

    void commit()
    {
        if (closed || sceneMask_ == 0)
            return;
        if (host != nullptr)
            host->command({cmd::kTrackCopyToScenes, srcScene_ * base::kTracks + srcTrack_, static_cast<int>(sceneMask_),
                           withSeq_ ? 1 : 0});
        closed = true;
    }

    int srcScene_ = 0, srcTrack_ = 0;
    std::uint16_t sceneMask_ = 0;
    bool withSeq_ = true;
    int focus_ = kFocusAll;
    touch::TouchScroll touchScroll_{};
    int touchScene_ = -1;
};

// --- scene.copyToScene -----------------------------------------------------------------------------------------------
class CopySceneToScenePopup final : public PopupWidget
{
public:
    explicit CopySceneToScenePopup(const UiState& st) noexcept
        : PopupWidget(PopupSpec::Kind::Modal), srcScene_(activeSceneIndex(st)),
          dstScene_((srcScene_ + 1) % base::kScenes)
    {
    }

    RectF bounds() const noexcept override { return place(L::modalPanel); }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const auto panel = bounds();
        draw::panel(dl, p, panel);
        draw::titleBand(dl, p, panel, L::modalTitleH, "COPY SCENE TO", false, true, true);

        const UiState kEmpty{};
        const auto& st = state != nullptr ? *state : kEmpty;

        char srcBuf[48];
        std::snprintf(srcBuf, sizeof srcBuf, "SOURCE: SCENE %02d", srcScene_ + 1);
        dl.text(panel.x + 24.0f, panel.y + 78.0f, Align::Left, TextStyleId::Label, p.text2, srcBuf);

        char dstBuf[48];
        std::snprintf(dstBuf, sizeof dstBuf, "TARGET: SCENE %02d", dstScene_ + 1);
        dl.text(panel.right() - 24.0f, panel.y + 78.0f, Align::Right, TextStyleId::Label, p.accent, dstBuf);

        for (int i = 0; i < base::kScenes; ++i)
        {
            const bool isSrc = (i == srcScene_);
            const bool sel = ! isSrc && i == dstScene_;
            const auto& rack = st.racks[static_cast<std::size_t>(i)];
            const std::string_view badge = isSrc ? "SOURCE" : (sel ? "DST" : std::string_view{});
            drawSceneCell(dl, ctx, place(wideSceneCellRect(i)), i, rack, sel, isSrc, focus_ == i, badge);
        }

        draw::hline(dl, panel.x + 24.0f, panel.right() - 24.0f, panel.y + 532.0f, p.border);
        Button::draw(dl, ctx, place(kBtnCancel), {"CANCEL", ButtonStyle::Plain, false, false, focus_ == kFocusCancel});
        Button::draw(dl, ctx, place(kBtnCommit),
                     {"COPY", ButtonStyle::Primary, dstScene_ == srcScene_, false, focus_ == kFocusCopy});
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (e.control == hal::Control::Back && e.kind == Kind::Press)
        {
            cancel();
            return true;
        }
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            const int total = kFocusCopy + 1;
            focus_ = ((focus_ + e.value) % total + total) % total;
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            activateFocus();
            return true;
        }
        if (touch::isTouch(e))
        {
            const float tx = touch::x(e), ty = touch::y(e);
            if (! std::isfinite(tx) || ! std::isfinite(ty))
                return false;
            if (e.value == touch::kDown)
            {
                touchScroll_.cancel();
                touchScene_ = -1;
                if (contains(place(kCloseHit), tx, ty) || contains(place(kBtnCancel), tx, ty))
                {
                    cancel();
                    return true;
                }
                if (contains(place(kBtnCommit), tx, ty))
                {
                    if (dstScene_ != srcScene_)
                        commit();
                    return true;
                }
                for (int i = 0; i < base::kScenes; ++i)
                    if (contains(place(wideSceneCellRect(i)), tx, ty))
                    {
                        touchScroll_.begin(ty, 100.0f);
                        touchScene_ = i;
                        return true;
                    }
                return true;
            }
            if (e.value == touch::kDrag)
            {
                if (! touchScroll_.active())
                    return false;
                touchScroll_.move(ty, state != nullptr && state->shift);
                return true;
            }
            if (e.value == touch::kUp)
            {
                if (! touchScroll_.active())
                    return false;
                const auto sr = touchScroll_.end();
                const int idx = touchScene_;
                touchScene_ = -1;
                if (sr.wasCleanTap && idx >= 0 && idx < base::kScenes)
                {
                    if (idx != srcScene_)
                        dstScene_ = idx;
                    focus_ = idx;
                }
                return true;
            }
        }
        return false;
    }

private:
    static constexpr int kFocusCancel = base::kScenes;
    static constexpr int kFocusCopy = kFocusCancel + 1;

    void activateFocus()
    {
        if (focus_ < base::kScenes)
        {
            if (focus_ != srcScene_)
                dstScene_ = focus_;
        }
        else if (focus_ == kFocusCancel)
            cancel();
        else if (dstScene_ != srcScene_)
            commit();
    }

    void commit()
    {
        if (closed || dstScene_ == srcScene_)
            return;
        if (host != nullptr)
            host->command({cmd::kSceneCopyTo, srcScene_, dstScene_, 0});
        closed = true;
    }

    int srcScene_ = 0, dstScene_ = 1;
    int focus_ = kFocusCopy;
    touch::TouchScroll touchScroll_{};
    int touchScene_ = -1;
};

// --- Factories -------------------------------------------------------------------------------------------------------
std::unique_ptr<PopupWidget> makeCopyTrackToTrack(const PopupSpec&, ScreenHost& h)
{
    return std::make_unique<CopyToTrackPopup>(h.state());
}

std::unique_ptr<PopupWidget> makeCopyTrackToScene(const PopupSpec&, ScreenHost& h)
{
    return std::make_unique<CopyToScenePopup>(h.state());
}

std::unique_ptr<PopupWidget> makeCopySceneToScene(const PopupSpec&, ScreenHost& h)
{
    return std::make_unique<CopySceneToScenePopup>(h.state());
}

std::unique_ptr<PopupWidget> makeConfirmDeleteTrack(const PopupSpec&, ScreenHost& h)
{
    const int sceneIdx = activeSceneIndex(h.state());
    const int trackIdx = activeTrackIndex(h.state());
    char line[96];
    std::snprintf(line, sizeof line, "Delete R%02d \xE2\x80\xBA T%02d (sound, devices & all 16 patterns)?",
                  sceneIdx + 1, trackIdx + 1);
    MessageRequest r;
    r.icon = glyph::Kind::Caution;
    r.title = "DELETE TRACK";
    r.lines = {line};
    r.buttons = {{"CANCEL", ButtonStyle::Plain}, {"DELETE", ButtonStyle::Destructive}};
    r.defaultButton = 0;
    r.cancelButton = 0;
    r.onResult = [&h, sceneIdx, trackIdx](int button)
    {
        if (button == 1)
            h.command({cmd::kTrackDelete, sceneIdx, trackIdx, 1});
    };
    return std::make_unique<Message>(std::move(r));
}

std::unique_ptr<PopupWidget> makeConfirmDeleteScene(const PopupSpec&, ScreenHost& h)
{
    const int sceneIdx = activeSceneIndex(h.state());
    char line[96];
    std::snprintf(line, sizeof line, "Delete SCENE %02d (all 16 tracks & patterns)?", sceneIdx + 1);
    MessageRequest r;
    r.icon = glyph::Kind::Caution;
    r.title = "DELETE SCENE";
    r.lines = {line};
    r.buttons = {{"CANCEL", ButtonStyle::Plain}, {"DELETE", ButtonStyle::Destructive}};
    r.defaultButton = 0;
    r.cancelButton = 0;
    r.onResult = [&h, sceneIdx](int button)
    {
        if (button == 1)
            h.command({cmd::kSceneDelete, sceneIdx, 0, 0});
    };
    return std::make_unique<Message>(std::move(r));
}
} // namespace

void registerCopyTargetPopups(PopupRegistry& r)
{
    r.add({.kind = PopupSpec::Kind::Modal,
           .id = "track.copyToTrack",
           .title = "COPY TRACK TO",
           .create = &makeCopyTrackToTrack});
    r.add({.kind = PopupSpec::Kind::Modal,
           .id = "track.copyToScene",
           .title = "COPY TRACK TO SCENES",
           .create = &makeCopyTrackToScene});
    r.add({.kind = PopupSpec::Kind::Modal,
           .id = "scene.copyToScene",
           .title = "COPY SCENE TO",
           .create = &makeCopySceneToScene});
    r.add({.kind = PopupSpec::Kind::Message,
           .id = "confirm.deleteTrack",
           .title = "DELETE TRACK",
           .create = &makeConfirmDeleteTrack});
    r.add({.kind = PopupSpec::Kind::Message,
           .id = "confirm.deleteScene",
           .title = "DELETE SCENE",
           .create = &makeConfirmDeleteScene});
}
} // namespace gui::popups
