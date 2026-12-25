// HOME / TRACK SETTING Dual 4 x 4 SceneView rendering (PR-B1B headroom split of the PR-D2 D-04 screen): TrackGrid's
// build and the RACKS / TRACKS tile, mini-VU and SHIFT edit overlay drawing. The core is in HomeScreen.cpp, the
// control routing in HomeScreenInput.cpp, the shared geometry in HomeScreenInternal.h.
#include "gui/screens/home/TrackGrid.h"

#include "gui/screens/home/HomeScreenInternal.h"

#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Marquee.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "viewmodel/TransportView.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace gui::screens
{
namespace home_detail
{
int patternBarsFor(ScreenHost* host, const UiState& state) noexcept
{
    if (host == nullptr || host->values().spec("pattern.length") == nullptr)
        return 4;
    const int steps = static_cast<int>(std::lround(host->values().get("pattern.length", state.trackScope())));
    return std::clamp((steps + 15) / 16, 1, 4);
}

int countActiveRacks(const UiState& state, const EngineFeeds* feeds) noexcept
{
    int count = 0;
    const bool live = feeds != nullptr && feeds->live();
    for (int r = 0; r < kScenes; ++r)
    {
        const auto& rk = state.racks[static_cast<std::size_t>(r)];
        if (rk.mute)
            continue;
        const bool maskOn = (((state.activeRacksMask | state.playingRacksMask) >> r) & 1u) != 0;
        const float db = live ? std::max(feeds->rack(r + 1).db[0], feeds->rack(r + 1).db[1]) : rk.levelDb;
        const bool populated = rk.hasContent || rk.assignedTrackCount > 0 || rk.deviceCount > 0 || maskOn ||
                               db > -90.0f || (r == state.scene - 1);
        if (populated)
            ++count;
    }
    return count;
}

namespace
{
void drawVerticalMiniMeter(DrawList& dl, RectF b, float db, std::uint32_t colour, std::uint32_t offColour)
{
    const float meterX = b.x + b.w - 12.0f;
    const int segs = TrackTile::levelSegments(db);
    constexpr float segGap = 2.0f;
    constexpr int kSegs = TrackTile::kLevelSegments;
    const float segH = (b.h - 20.0f - segGap * (kSegs - 1)) / static_cast<float>(kSegs);
    for (int k = 0; k < kSegs; ++k)
    {
        dl.fill({meterX, b.y + b.h - 10.0f - segH - (segH + segGap) * static_cast<float>(k), 6.0f, segH},
                k < segs ? colour : offColour, 1.0f);
    }
}

void drawRackTileD2Impl(DrawList& dl, const UiContext& ctx, int r1, const UiState& state, const EngineFeeds* feeds,
                        int globalSceneCursor, double breathStartMs, float blockOpacity, bool racksFocused,
                        bool& scrolling)
{
    const auto& p = ctx.palette;
    const float rad = std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusM));
    const float chipRad = std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS));
    const RectF b = rackTileRect(r1);
    const int idx = r1 - 1;
    const auto& rack = state.racks[static_cast<std::size_t>(idx)];
    const int colIdx = rack.colour >= 0 ? (rack.colour & (kScenes - 1)) + 1 : r1;
    const std::uint32_t rawColour = theme::trackColour(colIdx);
    const std::uint32_t colour = theme::withOpacity(rawColour, blockOpacity);
    const std::uint32_t colourDim = theme::withOpacity(theme::trackColour(colIdx, true), blockOpacity);

    const bool activeScene = (r1 == state.scene);
    const int cursorIdx = globalSceneCursor >= 0 ? std::clamp(globalSceneCursor, 0, kScenes - 1)
                                                 : std::clamp(state.scene - 1, 0, kScenes - 1);
    const bool isTargetRack = racksFocused ? (idx == cursorIdx) : (idx == state.activeScene());

    const float liveDb =
        (feeds != nullptr && feeds->live()) ? std::max(feeds->rack(r1).db[0], feeds->rack(r1).db[1]) : rack.levelDb;
    const float rackDb = rack.mute ? -120.0f : liveDb;
    const bool maskPlaying = (((state.playingRacksMask | state.activeRacksMask) >> idx) & 1u) != 0;
    const bool liveActive = feeds != nullptr && feeds->live() && rackDb > -90.0f;
    const bool isPlaying = ! rack.mute && (maskPlaying || liveActive || (state.playing && activeScene));

    dl.fill(b, rack.mute ? theme::withOpacity(p.surface2, 0.45f) : p.surface2, rad);
    if (isPlaying)
        dl.fill(b, theme::withOpacity(p.play, 0.14f), rad);
    else if (activeScene)
        dl.fill(b, theme::withOpacity(colour, 0.14f), rad);

    const double since = ctx.nowMs - breathStartMs;
    if (since >= 0.0 && since < tk::motionPadFlashMs)
        dl.fill(b, theme::withOpacity(colour, 0.28f * (1.0f - static_cast<float>(since / tk::motionPadFlashMs))), rad);

    if (rack.solo)
        dl.fill({b.x + 4.0f, b.y, b.w - 8.0f, 2.0f}, p.warn);

    // Top row: R01..R16 colour chip + M/S/PLAY micro-badges
    char numBuf[8];
    static_assert(kScenes <= 99, "scene labels use %02d");
    std::snprintf(numBuf, sizeof numBuf, "R%02d", std::clamp(r1, 1, kScenes));
    const bool litChip = rack.hasContent || rack.assignedTrackCount > 0 || activeScene || isPlaying;
    dl.fill({b.x + 6.0f, b.y + 6.0f, 34.0f, 20.0f}, litChip ? colour : colourDim, chipRad);
    dl.text(b.x + 23.0f, b.y + 16.0f, Align::Centre, TextStyleId::Caption, litChip ? p.onAccent : p.text1, numBuf);

    float bx = b.x + 44.0f;
    if (rack.mute)
    {
        dl.fill({bx, b.y + 6.0f, 18.0f, 20.0f}, p.surface1, chipRad);
        dl.text(bx + 9.0f, b.y + 16.0f, Align::Centre, TextStyleId::Caption, p.accent, "M");
        bx += 20.0f;
    }
    if (rack.solo && bx + 18.0f <= b.x + b.w - 6.0f)
    {
        dl.fill({bx, b.y + 6.0f, 18.0f, 20.0f}, p.surface1, chipRad);
        dl.text(bx + 9.0f, b.y + 16.0f, Align::Centre, TextStyleId::Caption, p.warn, "S");
        bx += 20.0f;
    }
    if (isPlaying && bx + 18.0f <= b.x + b.w - 6.0f)
    {
        if (bx + 36.0f <= b.x + b.w - 6.0f)
        {
            dl.fill({b.x + b.w - 40.0f, b.y + 6.0f, 34.0f, 20.0f}, p.surface1, chipRad);
            dl.text(b.x + b.w - 23.0f, b.y + 16.0f, Align::Centre, TextStyleId::Caption, p.play, "PLAY");
        }
        else
        {
            dl.fill({b.x + b.w - 24.0f, b.y + 6.0f, 18.0f, 20.0f}, p.surface1, chipRad);
            dl.text(b.x + b.w - 15.0f, b.y + 16.0f, Align::Centre, TextStyleId::Caption, p.play, "\xE2\x96\xB6");
        }
    }

    // Middle row: Rack name (or RACK xx fallback)
    const auto rname = rack.name.view();
    if (! rname.empty())
    {
        const float maxW = b.w - 16.0f;
        if (racksFocused && isTargetRack && state.scrollNames && ! state.reduceMotion && ctx.measure &&
            ctx.measure(TextStyleId::BodyStrong, rname) > maxW)
        {
            if (gui::marquee::drawMarqueeText(dl, {b.x + 8.0f, b.y + 34.0f, maxW, 24.0f}, rname,
                                              TextStyleId::BodyStrong, p.text1, ctx.measure,
                                              gui::marquee::toTimeMs(ctx.nowMs), state.scrollNames, state.reduceMotion))
                scrolling = true;
        }
        else
        {
            char nameBuf[32];
            dl.text(
                b.x + 8.0f, b.y + 46.0f, Align::Left, TextStyleId::BodyStrong, p.text1,
                TrackTile::middleTruncate(rname, maxW, TextStyleId::BodyStrong, ctx.measure, nameBuf, sizeof nameBuf));
        }
    }
    else
    {
        char tag[24];
        std::snprintf(tag, sizeof tag, "RACK %02d", std::clamp(r1, 1, kScenes));
        dl.text(b.x + 8.0f, b.y + 46.0f, Align::Left, TextStyleId::Label, litChip ? p.text1 : p.text3, tag);
    }

    // Metadata line: assigned tracks + FX count + active pattern badge
    char meta[24];
    if (rack.deviceCount > 0)
        std::snprintf(meta, sizeof meta, "%dT \xC2\xB7 %dFX", rack.assignedTrackCount, rack.deviceCount);
    else if (rack.assignedTrackCount > 0)
        std::snprintf(meta, sizeof meta, "%d TRK", rack.assignedTrackCount);
    else if (activeScene)
        std::snprintf(meta, sizeof meta, "P%02d", std::clamp(state.pattern, 1, base::kPatterns));
    else
        std::snprintf(meta, sizeof meta, "--");
    dl.text(b.x + 8.0f, b.y + 74.0f, Align::Left, TextStyleId::Caption, p.text2, meta);

    // Bottom live horizontal mini-VU (kept legible even at 0.60 block fade per D-04).
    const int segs = TrackTile::levelSegments(rackDb);
    const float barW = b.w - 16.0f;
    const float vuOp = racksFocused ? 1.0f : 0.85f;
    const std::uint32_t vuColour = theme::withOpacity(isPlaying ? theme::palette().play : rawColour, vuOp);
    dl.fill({b.x + 8.0f, b.y + 94.0f, barW, 8.0f}, p.surface3, 1.0f);
    if (segs > 0)
    {
        const float fillW =
            std::max(4.0f, barW * static_cast<float>(segs) / static_cast<float>(TrackTile::kLevelSegments));
        dl.fill({b.x + 8.0f, b.y + 94.0f, fillW, 8.0f}, vuColour, 1.0f);
    }

    // Tile outline: crisp rigid 2 lpx accent on target rack, 1 lpx neutral border otherwise.
    if (isTargetRack)
        dl.stroke(b, racksFocused ? p.accent : colour, ctx.style.focusOutlineWidth, rad);
    else
        dl.stroke(b, p.border, 1.0f, rad);
}

void drawTrackTileD2Impl(DrawList& dl, const UiContext& ctx, int t1, const TrackTileModel& m, float blockOpacity,
                         bool tracksFocused, bool scrollNames, bool reduceMotion, bool& scrolling)
{
    const auto& p = ctx.palette;
    const float rad = std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusM));
    const float chipRad = std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS));
    const RectF b = trackTileD2Rect(t1);
    static const TrackSummary kEmpty{};
    const auto& s = m.summary != nullptr ? *m.summary : kEmpty;
    const int colourIndex = m.colour > 0 ? m.colour : t1;
    const std::uint32_t colour = theme::withOpacity(theme::trackColour(colourIndex), blockOpacity);
    const std::uint32_t colourDim = theme::withOpacity(theme::trackColour(colourIndex, true), blockOpacity);

    dl.fill(b, s.muted ? theme::withOpacity(p.surface2, 0.45f) : p.surface2, rad);
    if (m.flash > 0.0f)
        dl.fill(b, theme::withOpacity(colour, 0.30f * std::min(1.0f, m.flash)), rad);
    if (s.soloed)
        dl.fill({b.x + 4.0f, b.y, b.w - 8.0f, 2.0f}, p.warn);

    // Top row: track index chip + type badge + M / S
    char num[8];
    std::snprintf(num, sizeof num, "%02d", std::clamp(t1, 1, kTracks));
    dl.fill({b.x + 6.0f, b.y + 6.0f, 28.0f, 22.0f}, s.hasContent ? colour : colourDim, chipRad);
    dl.text(b.x + 20.0f, b.y + 17.0f, Align::Centre, TextStyleId::Caption, s.hasContent ? p.onAccent : p.text1, num);

    const auto badgeText = s.typeBadge.empty() ? std::string_view("SMPL") : s.typeBadge;
    dl.fill({b.x + 38.0f, b.y + 6.0f, 44.0f, 22.0f}, s.hasContent ? p.surface3 : p.surface1, chipRad);
    dl.text(b.x + 60.0f, b.y + 17.0f, Align::Centre, TextStyleId::Caption, s.hasContent ? p.text1 : p.text3, badgeText);

    float bx = b.x + 86.0f;
    if (s.muted)
    {
        dl.fill({bx, b.y + 6.0f, 20.0f, 22.0f}, p.surface1, chipRad);
        dl.text(bx + 10.0f, b.y + 17.0f, Align::Centre, TextStyleId::Caption, p.accent, "M");
        bx += 22.0f;
    }
    if (s.soloed && bx + 20.0f <= b.x + b.w - 16.0f)
    {
        dl.fill({bx, b.y + 6.0f, 20.0f, 22.0f}, p.surface1, chipRad);
        dl.text(bx + 10.0f, b.y + 17.0f, Align::Centre, TextStyleId::Caption, p.warn, "S");
    }

    // Middle row: sample / track name or loading bar
    const float textW = b.w - 26.0f;
    if (m.loading >= 0.0f)
    {
        dl.fill({b.x + 8.0f, b.y + 52.0f, textW, 4.0f}, p.surface3, 1.0f);
        dl.fill({b.x + 8.0f, b.y + 52.0f, std::max(4.0f, textW * std::min(1.0f, m.loading)), 4.0f}, p.accent, 1.0f);
    }
    else if (s.hasContent && ! s.name.empty())
    {
        const std::uint32_t nameCol = s.missing ? p.text3 : p.text1;
        if (tracksFocused && (m.selected || m.focused) && scrollNames && ! reduceMotion && ctx.measure &&
            ctx.measure(TextStyleId::BodyStrong, s.name) > textW)
        {
            if (gui::marquee::drawMarqueeText(dl, {b.x + 8.0f, b.y + 42.0f, textW, 24.0f}, s.name,
                                              TextStyleId::BodyStrong, nameCol, ctx.measure,
                                              gui::marquee::toTimeMs(ctx.nowMs), scrollNames, reduceMotion))
                scrolling = true;
        }
        else
        {
            char buf[64];
            dl.text(b.x + 8.0f, b.y + 54.0f, Align::Left, TextStyleId::BodyStrong, nameCol,
                    TrackTile::middleTruncate(s.name, textW, TextStyleId::BodyStrong, ctx.measure, buf, sizeof buf));
        }
    }
    else
    {
        dl.text(b.x + 8.0f, b.y + 54.0f, Align::Left, TextStyleId::BodyStrong, p.text3, "----");
    }

    // Bottom row: pattern badge + device chain count
    const int pat = std::clamp(s.activePattern, 1, base::kPatterns);
    char patBuf[12];
    std::snprintf(patBuf, sizeof patBuf, "P%02d", pat);
    dl.fill({b.x + 6.0f, b.y + 82.0f, 38.0f, 22.0f}, p.surface1, chipRad);
    dl.text(b.x + 25.0f, b.y + 93.0f, Align::Centre, TextStyleId::Caption, p.text2, patBuf);

    if (s.deviceCount > 0)
    {
        char devBuf[24];
        std::snprintf(devBuf, sizeof devBuf, "%dFX", std::clamp(s.deviceCount, 0, 99));
        dl.fill({b.x + 48.0f, b.y + 82.0f, 40.0f, 22.0f}, p.surface3, chipRad);
        dl.text(b.x + 68.0f, b.y + 93.0f, Align::Centre, TextStyleId::Caption, p.accent, devBuf);
    }
    else if (s.unsavedTake)
    {
        dl.fill({b.x + 48.0f, b.y + 82.0f, 48.0f, 22.0f}, p.surface1, chipRad);
        dl.text(b.x + 72.0f, b.y + 93.0f, Align::Centre, TextStyleId::Caption, p.warn, "TAKE");
    }

    // Right vertical live mini-VU
    drawVerticalMiniMeter(dl, b, m.levelDb, colour, p.surface3);

    // Rigid outline: 2 lpx accent/colour on selected track when TRACKS focused, 1 lpx border otherwise
    if (tracksFocused && (m.selected || m.focused))
        dl.stroke(b, m.selected ? colour : p.accent, ctx.style.focusOutlineWidth, rad);
    else
        dl.stroke(b, p.border, 1.0f, rad);
}
} // namespace

void drawRackTileD2(DrawList& dl, const UiContext& ctx, int r1, const UiState& state, const EngineFeeds* feeds,
                    int globalSceneCursor, double breathStartMs, float blockOpacity, bool racksFocused)
{
    bool scrolling = false;
    drawRackTileD2Impl(dl, ctx, r1, state, feeds, globalSceneCursor, breathStartMs, blockOpacity, racksFocused,
                       scrolling);
}

void drawTrackTileD2(DrawList& dl, const UiContext& ctx, int t1, const TrackTileModel& m, float blockOpacity,
                     bool tracksFocused)
{
    bool scrolling = false;
    drawTrackTileD2Impl(dl, ctx, t1, m, blockOpacity, tracksFocused, false, false, scrolling);
}

void drawShiftEditOverlay(DrawList& dl, const UiContext& ctx, const UiState& state, int globalSceneCursor)
{
    const auto& p = ctx.palette;
    const float rad = std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusM));
    dl.fill(kShiftOverlay, p.surface1, rad);
    dl.stroke(kShiftOverlay, p.accent, ctx.style.focusOutlineWidth, rad);

    const bool focusTracks = state.focusedScene >= 0;
    const int targetRack = focusTracks ? std::clamp(state.focusedScene, 0, kScenes - 1)
                                       : (globalSceneCursor >= 0 ? std::clamp(globalSceneCursor, 0, kScenes - 1)
                                                                 : std::clamp(state.scene - 1, 0, kScenes - 1));
    char badge[32];
    if (focusTracks)
        std::snprintf(badge, sizeof badge, "SHIFT \xC2\xB7 T%02d", std::clamp(state.selectedTrack, 1, kTracks));
    else
        std::snprintf(badge, sizeof badge, "SHIFT \xC2\xB7 R%02d", targetRack + 1);
    dl.fill(kShiftBadge, p.accentWeak, rad);
    dl.stroke(kShiftBadge, p.accent, 1.0f, rad);
    dl.text(kShiftBadge.x + kShiftBadge.w * 0.5f, kShiftBadge.y + kShiftBadge.h * 0.5f + 1.0f, Align::Centre,
            TextStyleId::Caption, p.accent, badge);

    for (int i = 0; i < kEditButtons; ++i)
    {
        const ButtonStyle st = (i == 3) ? ButtonStyle::Destructive : ButtonStyle::Plain;
        Button::draw(dl, ctx, shiftEditBtnRect(i), {kShiftEditLabels[static_cast<std::size_t>(i)], st});
    }
}
} // namespace home_detail

using namespace home_detail;

void TrackGrid::build(DrawList& dl, const UiContext& ctx) const
{
    hasScrollingText_ = false;
    if (variant_ == TrackTileModel::Variant::Home)
    {
        static const UiState kDefaultState{};
        const auto& state = host_ != nullptr ? host_->state() : kDefaultState;
        const auto* feeds = host_ != nullptr ? &host_->feeds() : nullptr;
        bindStripForMode();
        if (state.focusedScene >= 0)
        {
            globalSceneCursor_ = -1;
        }
        else
        {
            // PR-SSOT-RACK (W8): previewRack is the SSOT Global cursor — FrameArea's scene.focus / scene.selectGlobal
            // and Shell::back reset or retarget it. The local Selector shadow re-syncs to it every build (cleared on
            // an external reset), so a stale globalSceneCursor_ can never override it: the rack highlight follows the
            // exact rack UiSync shows in TRACKS, and the Selector turns from what is on screen.
            globalSceneCursor_ = (state.previewRack >= 0 && state.previewRack < kScenes) ? state.previewRack : -1;
        }
        for (int s = 0; s < kScenes; ++s)
            if (((state.sceneTriggeredMask >> s) & 1u) != 0)
                sceneBreathMs_[static_cast<std::size_t>(s)] = ctx.nowMs;

        drawnGlobalSceneCursor_ = globalSceneCursor_;
        drawnPreviewRack_ = state.previewRack;
        drawnFocusedScene_ = state.focusedScene;
        drawnShownBar_ = state.shownBar;
        drawnShift_ = state.shift;

        const bool focusTracks = state.focusedScene >= 0;
        // Effective Global cursor (SSOT, W8): the synced Selector shadow — previewRack when one is set, else none —
        // so header + rack highlight + TRACKS (via UiSync) always follow the same rack.
        const int effectiveCursor =
            globalSceneCursor_ >= 0
                ? globalSceneCursor_
                : ((state.previewRack >= 0 && state.previewRack < kScenes) ? state.previewRack : -1);

        const float rad = std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusM));
        const float racksOp = focusTracks ? 0.60f : 1.0f;
        const float tracksOp = focusTracks ? 1.0f : 0.35f;
        const auto racksPal = focusTracks ? theme::faded(ctx.palette, racksOp) : ctx.palette;
        const auto tracksPal = focusTracks ? ctx.palette : theme::faded(ctx.palette, tracksOp);
        const UiContext racksCtx{racksPal, ctx.measure, ctx.nowMs, ctx.focus, ctx.style};
        const UiContext tracksCtx{tracksPal, ctx.measure, ctx.nowMs, ctx.focus, ctx.style};

        // --- Left Block: RACKS 4×4 (544 lpx) ------------------------------------------------------------------------
        dl.fill(kRacksPanel, racksPal.surface1, rad);
        dl.fill(kRacksHeader, racksPal.surface2, rad);
        draw::hline(dl, kRacksHeader.x, kRacksHeader.right(), kRacksHeader.bottom(), racksPal.border);
        char racksHdr[32];
        std::snprintf(racksHdr, sizeof racksHdr, "RACKS (%d ACTIVE)", countActiveRacks(state, feeds));
        dl.text(kRacksHeader.x + 12.0f, kRacksHeader.y + kRacksHeader.h * 0.5f + 1.0f, Align::Left, TextStyleId::Label,
                focusTracks ? racksPal.text2 : racksPal.text1, racksHdr);

        for (int r = 1; r <= kScenes; ++r)
            drawRackTileD2Impl(dl, racksCtx, r, state, feeds, effectiveCursor,
                               sceneBreathMs_[static_cast<std::size_t>(r - 1)], racksOp, ! focusTracks,
                               hasScrollingText_);

        if (! focusTracks)
            dl.stroke(kRacksPanel, ctx.palette.accent, ctx.style.focusOutlineWidth, rad);
        else
            dl.stroke(kRacksPanel, racksPal.border, 1.0f, rad);

        // --- Right Block: TRACKS 4×4 (688 lpx) ----------------------------------------------------------------------
        dl.fill(kTracksPanel, tracksPal.surface1, rad);
        dl.fill(kTracksHeader, tracksPal.surface2, rad);
        draw::hline(dl, kTracksHeader.x, kTracksHeader.right(), kTracksHeader.bottom(), tracksPal.border);

        const viewmodel::RackCursorView rackCursor{state.focusedScene, effectiveCursor,
                                                   std::clamp(state.scene - 1, 0, kScenes - 1)};
        const int viewedRack0 = rackCursor.effectiveRack();
        const auto rackName = state.racks[static_cast<std::size_t>(viewedRack0)].name.view();
        char tracksHdr[64];
        if (! rackName.empty())
            std::snprintf(tracksHdr, sizeof tracksHdr, "TRACKS \xC2\xB7 R%02d %.*s", viewedRack0 + 1,
                          static_cast<int>(rackName.size()), rackName.data());
        else
            std::snprintf(tracksHdr, sizeof tracksHdr, "TRACKS \xC2\xB7 R%02d", viewedRack0 + 1);
        dl.text(kTracksHeader.x + 12.0f, kTracksHeader.y + kTracksHeader.h * 0.5f + 1.0f, Align::Left,
                TextStyleId::Label, focusTracks ? tracksPal.text1 : tracksPal.text2, tracksHdr);

        // Passive BAR x/y readout (D-11: physical Bar1..Bar4 buttons drive shownBar; zero touch BAR buttons).
        const int maxBars = patternBarsFor(host_, state);
        const int curBar = std::clamp(state.shownBar, 0, maxBars - 1) + 1;
        char barBuf[32];
        std::snprintf(barBuf, sizeof barBuf, "BAR %d/%d", curBar, maxBars);
        dl.text(kTracksHeader.right() - 12.0f, kTracksHeader.y + kTracksHeader.h * 0.5f + 1.0f, Align::Right,
                TextStyleId::Caption, focusTracks ? tracksPal.text2 : tracksPal.text3, barBuf);

        for (int t = 1; t <= kTracks; ++t)
            drawTrackTileD2Impl(dl, tracksCtx, t, model(t, tracksCtx), tracksOp, focusTracks, state.scrollNames,
                                state.reduceMotion, hasScrollingText_);

        if (focusTracks)
            dl.stroke(kTracksPanel, ctx.palette.accent, ctx.style.focusOutlineWidth, rad);
        else
            dl.stroke(kTracksPanel, tracksPal.border, 1.0f, rad);

        // --- Transient SHIFT Edit Overlay (COPY / PASTE / DUP / DEL / UNDO / REDO) ----------------------------------
        if (state.shift)
            drawShiftEditOverlay(dl, ctx, state, effectiveCursor);
        return;
    }

    bindStripForMode();
    for (int t = 1; t <= kTracks; ++t)
        TrackTile::draw(dl, ctx, L::trackTile(t), model(t, ctx));
}
} // namespace gui::screens
