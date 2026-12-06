// HOME (07-ui-design/screens/home.md; 03-ui/screens.md UI-210…217; UID-500…504; v1 ui/screens/home/HomeScreen.cpp):
// template content+meter, context bar menu, the TrackTile grid and the MASTER meter, knob strip VOLUME, PAN, PITCH,
// TIME STRETCH, LOOP, TRIGGER MODE of the selected track (THRU: columns 3–5 empty; MIDI: NOTE, VELOCITY, LENGTH,
// NOTE2–4 as MIDI NOTE; AS-1: NOTE, VELOCITY, LENGTH — one note).
#include "gui/screens/home/TrackGrid.h"

#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Button.h"

#include <algorithm>
#include <array>
#include <cstdio>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
constexpr int kTracks = base::kTracks;
constexpr int kEditButtons = 6;
constexpr int kDeviceTabs = 3;

constexpr bool checkRect(const RectF& r) noexcept
{
    return L::onGrid(r) && L::insideTemplate(BodyTemplate::Full, r);
}
constexpr bool checkSceneV2Layout() noexcept
{
    if (! checkRect(L::sceneV2EditHeaderRect) || ! checkRect(L::sceneV2DevicePageRect))
        return false;
    for (int t = 1; t <= kTracks; ++t)
        if (! checkRect(L::sceneV2TrackRect(t)))
            return false;
    for (int i = 0; i < kEditButtons; ++i)
        if (! checkRect(L::sceneV2EditBtnRect(i)))
            return false;
    for (int tab = 0; tab < kDeviceTabs; ++tab)
        if (! checkRect(L::sceneV2DeviceTabRect(tab)))
            return false;
    for (int slot = 0; slot < base::kTrackChainMax; ++slot)
        if (! checkRect(L::sceneV2DeviceSlotRect(slot)) || ! checkRect(L::sceneV2DeviceBypassRect(slot)))
            return false;
    for (int s = 1; s <= base::kScenes; ++s)
        if (! checkRect(L::sceneV2SceneRect(s)))
            return false;
    return true;
}
static_assert(checkSceneV2Layout(), "SceneView v2 rects must lie on 4 lpx grid inside BodyTemplate::Full");

constexpr StripSpec kHomeStrip {
    "TRACK {track}",
    {"track.volume", "track.pan", "playback.pitch", "playback.stretch", "playback.loop", "track.triggerMode"}};
constexpr StripSpec kHomeThruStrip {"TRACK {track}", {"track.volume", "track.pan", "", "", "", "track.triggerMode"}};
constexpr StripSpec kHomeMidiStrip {
    "TRACK {track}", {"midi.note", "midi.velocity", "midi.length", "midi.note2", "midi.note3", "midi.note4"}};
constexpr StripSpec kHomeAs1Strip {"TRACK {track}", {"midi.note", "midi.velocity", "midi.length", "", "", ""}}; // mono

constexpr std::string_view kNumbers[] = {"#01", "#02", "#03", "#04", "#05", "#06", "#07", "#08",
                                         "#09", "#10", "#11", "#12", "#13", "#14", "#15", "#16"};
static_assert(std::size(kNumbers) == kTracks);

constexpr std::array<std::string_view, kEditButtons> kEditLabels {"COPY", "PAST", "DUP", "DEL", "UNDO", "REDO"};
constexpr std::array<std::string_view, kDeviceTabs> kDeviceTabLabels {"MST", "SCN", "TRK"};

const DeviceChainView& resolveDeviceChain(const ScreenHost* host, DeviceChainView& fallback) noexcept
{
    if (host != nullptr)
        if (const auto* v = host->viewAs<DeviceChainView>("device.chain"))
            return *v;
    fallback = {};
    fallback.scopes[0].capacity = base::kTrackChainMax;
    fallback.scopes[1].capacity = base::kRackChainMax;
    for (int i = base::kRackChainMax; i < base::kTrackChainMax; ++i)
        fallback.scopes[1].slots[static_cast<std::size_t>(i)].available = false;
    fallback.scopes[2].capacity = base::kTrackChainMax;
    return fallback;
}

void drawMiniMeter(DrawList& dl, RectF b, float db, std::uint32_t colour, std::uint32_t offColour)
{
    const float meterX = b.x + b.w - 14.0f;
    const int segs = TrackTile::levelSegments(db);
    constexpr float segGap = 2.0f;
    constexpr int kSegs = TrackTile::kLevelSegments;
    const float segH = (b.h - 20.0f - segGap * (kSegs - 1)) / kSegs;
    for (int k = 0; k < kSegs; ++k)
        dl.fill({meterX, b.y + b.h - 10.0f - segH - (segH + segGap) * static_cast<float>(k), 6.0f, segH},
                k < segs ? colour : offColour, 1.0f);
}

void drawV2TrackTile(DrawList& dl, const UiContext& ctx, int t, const TrackTileModel& m)
{
    const auto& p = ctx.palette;
    const RectF b = L::sceneV2TrackRect(t);
    static const TrackSummary kEmpty {};
    const auto& s = m.summary != nullptr ? *m.summary : kEmpty;
    const int colourIndex = m.colour > 0 ? m.colour : t;
    const auto colour = theme::trackColour(colourIndex);

    dl.fill(b, s.muted ? theme::withOpacity(p.surface2, 0.4f) : p.surface2, tk::radiusM);
    if (m.flash > 0)
        dl.fill(b, theme::withOpacity(colour, 0.3f * std::min(1.0f, m.flash)), tk::radiusM);
    if (s.soloed)
        dl.fill({b.x + 8, b.y, b.w - 16, 2}, p.warn, 1);

    // Top row: track number chip + typeBadge + mute/solo
    char num[24];
    std::snprintf(num, sizeof num, "%d", std::clamp(t, 1, kTracks));
    dl.fill({b.x + 8, b.y + 6, 28, 22}, s.hasContent ? colour : theme::trackColour(colourIndex, true), tk::radiusXs);
    dl.text(b.x + 22, b.y + 17, Align::Centre, TextStyleId::Caption, s.hasContent ? p.onAccent : p.text1, num);

    const auto badgeText = s.typeBadge.empty() ? std::string_view("SMPL") : s.typeBadge;
    dl.fill({b.x + 40, b.y + 6, 44, 22}, s.hasContent ? p.surface3 : p.surface1, tk::radiusXs);
    dl.text(b.x + 62, b.y + 17, Align::Centre, TextStyleId::Caption, s.hasContent ? p.text1 : p.text3, badgeText);

    float bx = b.x + 88;
    if (s.muted)
    {
        dl.fill({bx, b.y + 6, 20, 22}, p.surface1, tk::radiusXs);
        dl.text(bx + 10, b.y + 17, Align::Centre, TextStyleId::Caption, p.accent, "M");
        bx += 22;
    }
    if (s.soloed && bx + 20 <= b.x + b.w - 18)
    {
        dl.fill({bx, b.y + 6, 20, 22}, p.surface1, tk::radiusXs);
        dl.text(bx + 10, b.y + 17, Align::Centre, TextStyleId::Caption, p.warn, "S");
    }

    // Middle row: name or loading bar
    const float textW = b.w - 28;
    if (m.loading >= 0)
    {
        dl.fill({b.x + 10, b.y + 42, textW, 4}, p.surface3, 2);
        dl.fill({b.x + 10, b.y + 42, std::max(4.0f, textW * std::min(1.0f, m.loading)), 4}, p.accent, 2);
    }
    else if (s.hasContent && ! s.name.empty())
    {
        char buf[64];
        dl.text(b.x + 10, b.y + 44, Align::Left, TextStyleId::BodyStrong, s.missing ? p.text3 : p.text1,
                TrackTile::middleTruncate(s.name, textW, TextStyleId::BodyStrong, ctx.measure, buf, sizeof buf));
    }
    else
        dl.text(b.x + 10, b.y + 44, Align::Left, TextStyleId::BodyStrong, p.text3, "----");

    // Bottom row: P01..P16 pattern pill + R01..R16/MST rack tag + device count
    const int pat = std::clamp(s.activePattern, 1, base::kPatterns);
    char patBuf[24];
    std::snprintf(patBuf, sizeof patBuf, "P%02d", pat);
    dl.fill({b.x + 8, b.y + 64, 36, 20}, p.surface1, tk::radiusXs);
    dl.text(b.x + 26, b.y + 74, Align::Centre, TextStyleId::Caption, p.text2, patBuf);

    char rackBuf[24];
    if (s.rackBus >= 0 && s.rackBus < base::kRackBuses)
        std::snprintf(rackBuf, sizeof rackBuf, "R%02d", s.rackBus + 1);
    else
        std::snprintf(rackBuf, sizeof rackBuf, "MST");
    dl.fill({b.x + 48, b.y + 64, 36, 20}, p.surface1, tk::radiusXs);
    dl.text(b.x + 66, b.y + 74, Align::Centre, TextStyleId::Caption, s.rackBus >= 0 ? colour : p.text2, rackBuf);

    if (s.deviceCount > 0)
    {
        char devBuf[24];
        std::snprintf(devBuf, sizeof devBuf, "%dD", s.deviceCount);
        dl.fill({b.x + 88, b.y + 64, 32, 20}, p.surface3, tk::radiusXs);
        dl.text(b.x + 104, b.y + 74, Align::Centre, TextStyleId::Caption, p.text2, devBuf);
    }

    drawMiniMeter(dl, b, m.levelDb, colour, p.surface3);

    if (m.selected || m.focused)
        dl.stroke({b.x + 0.8f, b.y + 0.8f, b.w - 1.6f, b.h - 1.6f}, m.selected ? colour : p.accent, 1.8f, tk::radiusM);
}

void drawEditRail(DrawList& dl, const UiContext& ctx, const UiState& state, int deviceTab)
{
    const auto& p = ctx.palette;
    const RectF hdr = L::sceneV2EditHeaderRect;
    dl.fill(hdr, p.surface1, tk::radiusS);
    dl.stroke(hdr, p.border, 1.0f, tk::radiusS);

    char badge[24];
    std::uint32_t badgeInk = p.text2;
    if (deviceTab == 2)
    {
        std::snprintf(badge, sizeof badge, "T%02d", std::clamp(state.selectedTrack, 1, kTracks));
        badgeInk = p.accent;
    }
    else if (state.focusedScene >= 0)
    {
        std::snprintf(badge, sizeof badge, "S%02d", std::clamp(state.focusedScene + 1, 1, base::kScenes));
        badgeInk = p.accent;
    }
    else
    {
        std::snprintf(badge, sizeof badge, "GLB");
    }
    dl.text(hdr.x + hdr.w / 2, hdr.y + hdr.h / 2 + 1, Align::Centre, TextStyleId::Label, badgeInk, badge);

    for (int i = 0; i < kEditButtons; ++i)
    {
        const ButtonStyle st = (i == 3) ? ButtonStyle::Destructive : ButtonStyle::Plain;
        Button::draw(dl, ctx, L::sceneV2EditBtnRect(i), {kEditLabels[static_cast<std::size_t>(i)], st});
    }
}

void drawDeviceInspector(DrawList& dl, const UiContext& ctx, const DeviceChainView& chain, int deviceTab,
                         int selectedSlot, int devicePage)
{
    const auto& p = ctx.palette;
    const int tab = std::clamp(deviceTab, 0, kDeviceTabs - 1);
    for (int i = 0; i < kDeviceTabs; ++i)
    {
        const RectF r = L::sceneV2DeviceTabRect(i);
        const bool active = (i == tab);
        dl.fill(r, active ? p.surface3 : p.surface2, tk::radiusS);
        if (active)
            dl.stroke({r.x + 0.8f, r.y + 0.8f, r.w - 1.6f, r.h - 1.6f}, p.accent, 1.5f, tk::radiusS);
        dl.text(r.x + r.w / 2, r.y + r.h / 2 + 1, Align::Centre, TextStyleId::Label, active ? p.accent : p.text2,
                kDeviceTabLabels[static_cast<std::size_t>(i)]);
    }

    const auto& scopeView = chain.scopes[static_cast<std::size_t>(tab)];
    const int cap = std::clamp(scopeView.capacity, 1, base::kTrackChainMax);
    const int selSlot = std::clamp(selectedSlot, 0, cap - 1);
    const auto& selSummary = scopeView.slots[static_cast<std::size_t>(selSlot)];
    const int selPages = std::max(1, selSummary.pageCount);
    const int curPage = selPages > 1 ? (devicePage & 1) : 0;

    // [P1] / [P2] button
    {
        const RectF pr = L::sceneV2DevicePageRect;
        const bool multiPage = selPages > 1;
        dl.fill(pr, multiPage ? p.surface2 : p.surface1, tk::radiusS);
        if (multiPage && curPage == 1)
            dl.stroke({pr.x + 0.8f, pr.y + 0.8f, pr.w - 1.6f, pr.h - 1.6f}, p.accent, 1.5f, tk::radiusS);
        dl.text(pr.x + pr.w / 2, pr.y + pr.h / 2 + 1, Align::Centre, TextStyleId::Label,
                multiPage ? (curPage == 1 ? p.accent : p.text1) : p.text3, curPage == 1 ? "P2" : "P1");
    }

    for (int slot = 0; slot < base::kTrackChainMax; ++slot)
    {
        const RectF r = L::sceneV2DeviceSlotRect(slot);
        const auto& s = scopeView.slots[static_cast<std::size_t>(slot)];
        if (! s.available || slot >= cap)
        {
            dl.fill(r, p.surface1, tk::radiusS);
            dl.text(r.x + r.w / 2, r.y + r.h / 2 + 1, Align::Centre, TextStyleId::Label, p.text3, "\xE2\x80\x94");
            continue;
        }
        const bool isSelected = (slot == selSlot);
        const bool populated = ! s.effect.empty();
        dl.fill(r, p.surface2, tk::radiusS);
        if (isSelected)
            dl.stroke({r.x + 0.8f, r.y + 0.8f, r.w - 1.6f, r.h - 1.6f}, p.accent, 1.8f, tk::radiusS);

        char idxBuf[4];
        std::snprintf(idxBuf, sizeof idxBuf, "%d", slot + 1);
        dl.fill({r.x + 8, r.y + 12, 28, 28}, isSelected ? p.accentWeak : p.surface1, tk::radiusXs);
        dl.text(r.x + 22, r.y + 26, Align::Centre, TextStyleId::Caption, isSelected ? p.accent : p.text2, idxBuf);

        if (populated)
        {
            const float maxNameW = s.pageCount > 1 ? 228.0f : 272.0f;
            const auto label = ! s.name.empty() ? s.name : s.effect;
            char nameBuf[64];
            dl.text(r.x + 44, r.y + 26, Align::Left, TextStyleId::BodyStrong, s.bypass ? p.text2 : p.text1,
                    TrackTile::middleTruncate(label, maxNameW, TextStyleId::BodyStrong, ctx.measure, nameBuf,
                                              sizeof nameBuf));
            if (s.pageCount > 1)
                dl.text(r.x + 320, r.y + 26, Align::Right, TextStyleId::Caption, p.text2, "P1/P2");

            const RectF byp = L::sceneV2DeviceBypassRect(slot);
            dl.fill(byp, s.bypass ? p.surface1 : p.surface3, tk::radiusXs);
            dl.stroke({byp.x + 0.6f, byp.y + 0.6f, byp.w - 1.2f, byp.h - 1.2f}, s.bypass ? p.warn : p.accent, 1.2f,
                      tk::radiusXs);
            dl.text(byp.x + byp.w / 2, byp.y + byp.h / 2 + 1, Align::Centre, TextStyleId::Caption,
                    s.bypass ? p.warn : p.accent, s.bypass ? "BYP" : "ON");
        }
        else
        {
            dl.text(r.x + 44, r.y + 26, Align::Left, TextStyleId::Body, p.text3, "EMPTY");
        }
    }
}

void drawV2SceneCell(DrawList& dl, const UiContext& ctx, int n1, const UiState& state, const EngineFeeds* feeds,
                     int globalSceneCursor, double breathStartMs)
{
    const auto& p = ctx.palette;
    const RectF b = L::sceneV2SceneRect(n1);
    const int idx = n1 - 1;
    const auto& rack = state.racks[static_cast<std::size_t>(idx)];
    const int colIdx = rack.colour >= 0 ? (rack.colour & (base::kScenes - 1)) + 1 : n1;
    const auto colour = theme::trackColour(colIdx);
    const bool activeScene = (n1 == state.scene);
    const int cursorIdx =
        globalSceneCursor >= 0 ? std::clamp(globalSceneCursor, 0, base::kScenes - 1)
                               : std::clamp(state.scene - 1, 0, base::kScenes - 1);
    const bool hasAccentCursor = (state.focusedScene == idx) || (state.focusedScene < 0 && idx == cursorIdx);
    const float liveDb = (feeds != nullptr && feeds->live())
                             ? std::max(feeds->rack(n1).db[0], feeds->rack(n1).db[1])
                             : rack.levelDb;
    const float rackDb = rack.mute ? -120.0f : liveDb;
    const bool maskPlaying = (((state.playingRacksMask | state.activeRacksMask) >> idx) & 1u) != 0;
    const bool liveActive = feeds != nullptr && feeds->live() && rackDb > -90.0f;
    const bool isPlaying = ! rack.mute && (maskPlaying || liveActive || (state.playing && activeScene));

    dl.fill(b, rack.mute ? theme::withOpacity(p.surface2, 0.4f) : p.surface2, tk::radiusS);
    if (isPlaying)
        dl.fill(b, theme::withOpacity(p.play, 0.14f), tk::radiusS);
    else if (activeScene)
        dl.fill(b, theme::withOpacity(colour, 0.14f), tk::radiusS);

    const double since = ctx.nowMs - breathStartMs;
    if (since >= 0 && since < tk::motionPadFlashMs)
        dl.fill(b, theme::withOpacity(colour, 0.28f * (1.0f - static_cast<float>(since / tk::motionPadFlashMs))),
                tk::radiusS);

    if (rack.solo)
        dl.fill({b.x + 6, b.y, b.w - 12, 2}, p.warn, 1);

    // Top row: scene colour chip 01..16 + M/S/PLAY badges
    char num[24];
    std::snprintf(num, sizeof num, "%02d", std::clamp(n1, 1, base::kScenes));
    dl.fill({b.x + 6, b.y + 6, 26, 18}, (rack.hasContent || activeScene) ? colour : theme::trackColour(colIdx, true),
            tk::radiusXs);
    dl.text(b.x + 19, b.y + 15, Align::Centre, TextStyleId::Caption,
            (rack.hasContent || activeScene) ? p.onAccent : p.text1, num);

    float bx = b.x + 34;
    if (rack.mute)
    {
        dl.fill({bx, b.y + 6, 16, 18}, p.surface1, tk::radiusXs);
        dl.text(bx + 8, b.y + 15, Align::Centre, TextStyleId::Caption, p.accent, "M");
        bx += 18;
    }
    if (rack.solo && bx + 16 <= b.x + b.w - 4)
    {
        dl.fill({bx, b.y + 6, 16, 18}, p.surface1, tk::radiusXs);
        dl.text(bx + 8, b.y + 15, Align::Centre, TextStyleId::Caption, p.warn, "S");
        bx += 18;
    }
    if (isPlaying)
    {
        if (bx + 34 <= b.x + b.w - 4)
        {
            dl.fill({b.x + b.w - 38, b.y + 6, 32, 18}, p.surface1, tk::radiusXs);
            dl.text(b.x + b.w - 22, b.y + 15, Align::Centre, TextStyleId::Caption, p.play, "PLAY");
        }
        else if (bx + 16 <= b.x + b.w - 4)
        {
            dl.fill({b.x + b.w - 22, b.y + 6, 16, 18}, p.surface1, tk::radiusXs);
            dl.text(b.x + b.w - 14, b.y + 15, Align::Centre, TextStyleId::Caption, p.play, "\xE2\x96\xB6");
        }
    }

    // Middle row: rack/scene name or R01..R16 fallback
    const auto rname = rack.name.view();
    if (! rname.empty())
    {
        char buf[32];
        dl.text(b.x + 6, b.y + 36, Align::Left, TextStyleId::Caption, p.text1,
                TrackTile::middleTruncate(rname, b.w - 12, TextStyleId::Caption, ctx.measure, buf, sizeof buf));
    }
    else
    {
        char tag[24];
        std::snprintf(tag, sizeof tag, "R%02d", std::clamp(n1, 1, base::kScenes));
        dl.text(b.x + 6, b.y + 36, Align::Left, TextStyleId::Caption, activeScene ? colour : p.text2, tag);
    }

    if (rack.deviceCount > 0)
    {
        char dev[24];
        std::snprintf(dev, sizeof dev, "%dFX", rack.deviceCount);
        dl.text(b.x + 6, b.y + 51, Align::Left, TextStyleId::Caption, p.text2, dev);
    }
    else if (! rname.empty())
    {
        char tag[24];
        std::snprintf(tag, sizeof tag, "R%02d", std::clamp(n1, 1, base::kScenes));
        dl.text(b.x + 6, b.y + 51, Align::Left, TextStyleId::Caption, activeScene ? colour : p.text3, tag);
    }

    // Bottom mini level bar (from EngineFeeds::rack when live, fallback to state.racks[idx].levelDb)
    const int segs = TrackTile::levelSegments(rackDb);
    const float barW = b.w - 12.0f;
    dl.fill({b.x + 6, b.y + 64, barW, 5}, p.surface3, 2);
    if (segs > 0)
        dl.fill({b.x + 6, b.y + 64, barW * static_cast<float>(segs) / static_cast<float>(TrackTile::kLevelSegments), 5},
                isPlaying ? p.play : colour, 2);

    // Single unambiguous accent cursor/focus border (zero dual competing borders).
    if (hasAccentCursor)
        dl.stroke({b.x + 0.8f, b.y + 0.8f, b.w - 1.6f, b.h - 1.6f}, p.accent, 2.0f, tk::radiusS);
}
} // namespace

TrackGrid::TrackGrid(const BodyArgs& a, TrackTileModel::Variant v) noexcept : host_(a.host), variant_(v)
{
    sceneBreathMs_.fill(-1e9);
    if (host_ != nullptr)
    {
        lastFocusedScene_ = host_->state().focusedScene;
        lastSelectedTrack_ = host_->state().selectedTrack;
        deviceTab_ = lastFocusedScene_ >= 0 ? 1 : 0;
    }
}

RectF TrackGrid::bounds() const noexcept
{
    return variant_ == TrackTileModel::Variant::Home ? RectF{16, L::contentTop, 1248, L::contentH}
                                                     : RectF{16, L::contentTop, 1144, L::contentH};
}

void TrackGrid::syncFocusState(const UiState& state) const noexcept
{
    if (variant_ != TrackTileModel::Variant::Home)
        return;
    bool changedTab = false;
    if (state.selectedTrack != lastSelectedTrack_)
    {
        deviceTab_ = 2;
        devicePage_ = 0;
        changedTab = true;
    }
    else if (state.focusedScene != lastFocusedScene_)
    {
        if (lastFocusedScene_ < 0 && state.focusedScene >= 0)
        {
            deviceTab_ = 1;
            devicePage_ = 0;
            changedTab = true;
        }
        else if (lastFocusedScene_ >= 0 && state.focusedScene < 0)
        {
            deviceTab_ = 0;
            devicePage_ = 0;
            changedTab = true;
        }
    }
    lastFocusedScene_ = state.focusedScene;
    lastSelectedTrack_ = state.selectedTrack;
    if (changedTab)
    {
        DeviceChainView fb;
        const auto& cv = resolveDeviceChain(host_, fb);
        const int cap = std::clamp(cv.scopes[static_cast<std::size_t>(deviceTab_)].capacity, 1, base::kTrackChainMax);
        selectedSlot_ = std::clamp(selectedSlot_, 0, cap - 1);
    }
}

TrackTileModel TrackGrid::model(int t, const UiContext& ctx) const noexcept
{
    TrackTileModel m;
    m.track = t;
    m.variant = variant_;
    if (host_ == nullptr)
        return m;
    const auto& state = host_->state();
    const auto& s = state.tracks[static_cast<std::size_t>((t - 1) & (kTracks - 1))];
    const auto& feeds = host_->feeds();
    m.summary = &s;
    m.selected = t == state.selectedTrack;
    m.focused = m.selected && ctx.focus.focused < 0;
    const double since = ctx.nowMs - std::max(s.lastHitMs, feeds.lastHitMs(t));
    if (since >= 0 && since < tk::motionPadFlashMs)
        m.flash = static_cast<float>(1.0 - since / tk::motionPadFlashMs);
    m.levelDb = feeds.live() ? std::max(feeds.track(t).db[0], feeds.track(t).db[1]) : s.levelDb;
    m.loading = s.loading;
    m.colour = padColour(*host_, t);
    if (variant_ == TrackTileModel::Variant::Setting)
    {
        auto& vel = vel_[static_cast<std::size_t>((t - 1) & (kTracks - 1))];
        auto& choke = choke_[static_cast<std::size_t>((t - 1) & (kTracks - 1))];
        char vb[24], cbuf[24];
        const auto v = trackLabel(*host_, "env.velocitySensitive", t, vb, sizeof vb); // v1 track.padVelocity
        const auto c = trackLabel(*host_, "track.choke", t, cbuf, sizeof cbuf);
        std::snprintf(vel, sizeof vel, "VEL %.*s", static_cast<int>(v.size()), v.data());
        std::snprintf(choke, sizeof choke, "CHOKE %.*s", c.empty() ? 2 : static_cast<int>(c.size()),
                      c.empty() ? "--" : c.data());
        m.velBadge = vel;
        m.chokeBadge = choke;
        m.colourBadge = kNumbers[static_cast<std::size_t>((m.colour - 1) & (kTracks - 1))];
    }
    return m;
}

void TrackGrid::bindStripForMode() const
{
    if (host_ == nullptr || variant_ != TrackTileModel::Variant::Home)
        return;
    const auto* liveChain = host_->viewAs<DeviceChainView>("device.chain");
    const bool hasChain = liveChain != nullptr;
    const std::uint32_t chainChanges = hasChain ? liveChain->changes : 0;
    const int tab = std::clamp(deviceTab_, 0, kDeviceTabs - 1);
    const int track = host_->state().selectedTrack;
    const int mode = std::clamp(trackMode(*host_, track), 0, 4);

    DeviceChainView fb;
    const auto& cv = hasChain ? *liveChain : resolveDeviceChain(nullptr, fb);
    const auto& sv = cv.scopes[static_cast<std::size_t>(tab)];
    const int cap = std::clamp(sv.capacity, 1, base::kTrackChainMax);
    const int slot = std::clamp(selectedSlot_, 0, cap - 1);
    const auto& slotSummary = sv.slots[static_cast<std::size_t>(slot)];
    const int page = slotSummary.pageCount > 1 ? (devicePage_ & 1) : 0;

    if (hasChain == boundHadChain_ && chainChanges == boundChainChanges_ && tab == boundTab_ && slot == boundSlot_ &&
        page == boundPage_ && track == boundTrack_ && mode == boundMode_)
        return;

    boundHadChain_ = hasChain;
    boundChainChanges_ = chainChanges;
    boundTab_ = tab;
    boundSlot_ = slot;
    boundPage_ = page;
    boundTrack_ = track;

    const auto& keys = (page == 1 && slotSummary.pageCount > 1) ? slotSummary.page2 : slotSummary.page1;
    bool hasKeys = false;
    for (const auto& k : keys)
        if (! k.empty())
        {
            hasKeys = true;
            break;
        }
    if (hasKeys)
    {
        auto& ds = deviceStrip_[static_cast<std::size_t>(deviceStripFlip_)];
        deviceStripFlip_ = 1 - deviceStripFlip_;
        ds.tab = ! slotSummary.name.empty() ? slotSummary.name : std::string_view("DEVICE");
        ds.columns = keys;
        ds.groupMask = 0;
        boundMode_ = -1;
        deviceStripActive_ = true;
        host_->bindStrip(&ds);
        return;
    }
    if (deviceStripActive_ || mode != boundMode_)
    {
        deviceStripActive_ = false;
        boundMode_ = mode;
        constexpr const StripSpec* kByMode[] = {nullptr, &kHomeMidiStrip, &kHomeThruStrip, &kHomeAs1Strip, nullptr};
        host_->bindStrip(kByMode[mode]); // trackMode: SAMPLE, MIDI, THRU, AS-1, PLUGIN
    }
}

void TrackGrid::build(DrawList& dl, const UiContext& ctx) const
{
    if (variant_ == TrackTileModel::Variant::Home)
    {
        static const UiState kDefaultState{};
        const auto& state = host_ != nullptr ? host_->state() : kDefaultState;
        syncFocusState(state);
        bindStripForMode();
        if (state.focusedScene >= 0)
            globalSceneCursor_ = -1;
        for (int s = 0; s < base::kScenes; ++s)
            if (((state.sceneTriggeredMask >> s) & 1u) != 0)
                sceneBreathMs_[static_cast<std::size_t>(s)] = ctx.nowMs;

        DeviceChainView fallbackChain;
        const auto& chain = resolveDeviceChain(host_, fallbackChain);

        drawnGlobalSceneCursor_ = globalSceneCursor_;
        drawnDeviceTab_ = deviceTab_;
        drawnSelectedSlot_ = selectedSlot_;
        drawnDevicePage_ = devicePage_;

        for (int t = 1; t <= kTracks; ++t)
            drawV2TrackTile(dl, ctx, t, model(t, ctx));
        draw::vline(dl, 750.0f, L::contentTop + 4.0f, 540.0f, ctx.palette.border);
        drawEditRail(dl, ctx, state, deviceTab_);
        draw::vline(dl, 850.0f, L::contentTop + 4.0f, 540.0f, ctx.palette.border);
        drawDeviceInspector(dl, ctx, chain, deviceTab_, selectedSlot_, devicePage_);
        draw::hline(dl, 16.0f, 1264.0f, 550.0f, ctx.palette.border);
        const auto* feeds = host_ != nullptr ? &host_->feeds() : nullptr;
        for (int n = 1; n <= base::kScenes; ++n)
            drawV2SceneCell(dl, ctx, n, state, feeds, globalSceneCursor_, sceneBreathMs_[static_cast<std::size_t>(n - 1)]);
        return;
    }
    bindStripForMode();
    for (int t = 1; t <= kTracks; ++t)
        TrackTile::draw(dl, ctx, L::trackTile(t), model(t, ctx));
}

bool TrackGrid::dirty(double nowMs) const
{
    if (host_ == nullptr)
        return false;
    const auto& state = host_->state();
    const auto& feeds = host_->feeds();
    for (int t = 1; t <= kTracks; ++t)
    {
        const auto& s = state.tracks[static_cast<std::size_t>(t - 1)];
        if (nowMs - std::max(s.lastHitMs, feeds.lastHitMs(t)) < tk::motionPadFlashMs + 20)
            return true;
        if (feeds.track(t).db[0] > -120.0f || feeds.track(t).db[1] > -120.0f || s.loading >= 0)
            return true;
    }
    if (variant_ == TrackTileModel::Variant::Home)
    {
        if (globalSceneCursor_ != drawnGlobalSceneCursor_ || deviceTab_ != drawnDeviceTab_ ||
            selectedSlot_ != drawnSelectedSlot_ || devicePage_ != drawnDevicePage_ ||
            state.sceneTriggeredMask != 0)
            return true;
        for (int s = 0; s < base::kScenes; ++s)
        {
            const auto si = static_cast<std::size_t>(s);
            if (nowMs - sceneBreathMs_[si] < tk::motionPadFlashMs + 20)
                return true;
            if (state.racks[si].mute)
                continue;
            const float rackDb = feeds.live() ? std::max(feeds.rack(s + 1).db[0], feeds.rack(s + 1).db[1])
                                              : state.racks[si].levelDb;
            if (rackDb > -120.0f)
                return true;
        }
    }
    return false;
}

void TrackGrid::swapSelection(int picked)
{
    auto& state = host_->state();
    const int sceneIndex = state.scene - 1;
    host_->selectTrack(picked);
    if (sourceTrack_ == 0 || sourceScene_ != sceneIndex)
    {
        sourceTrack_ = picked;
        sourceScene_ = sceneIndex;
        host_->showToast("Tap the destination track");
        return;
    }
    const int source = sourceTrack_ - 1;
    const int destination = picked - 1;
    sourceTrack_ = 0;
    if (source == destination)
        return;
    if (state.tracks[static_cast<std::size_t>(source)].unsavedTake ||
        state.tracks[static_cast<std::size_t>(destination)].unsavedTake)
    {
        host_->showToast("Save the temporary take before swapping tracks");
        return;
    }
    host_->command({"track.exchange", sceneIndex, source, destination});
}

bool TrackGrid::handle(const hal::ControlEvent& e, UiContext&)
{
    if (host_ == nullptr)
        return false;
    auto& state = host_->state();
    const bool home = variant_ == TrackTileModel::Variant::Home;
    if (home)
    {
        syncFocusState(state);
        if (state.focusedScene >= 0)
            globalSceneCursor_ = -1;
    }
    if (e.control == hal::Control::Selector && e.kind == Kind::Turn) // selection follows the rotary, wraps 1 → 16
    {
        if (home && state.focusedScene < 0)
        {
            const int cur =
                globalSceneCursor_ >= 0 ? globalSceneCursor_ : std::clamp(state.scene - 1, 0, base::kScenes - 1);
            const int next = ((cur + e.value) % base::kScenes + base::kScenes) % base::kScenes;
            globalSceneCursor_ = next;
            return true;
        }
        if (home && state.shift)
        {
            const int cur = std::clamp(state.focusedScene, 0, base::kScenes - 1);
            const int next = ((cur + e.value) % base::kScenes + base::kScenes) % base::kScenes;
            state.focusedScene = next;
            host_->command({"scene.focus", next});
            return true;
        }
        host_->selectTrack(((state.selectedTrack - 1 + e.value) % kTracks + kTracks) % kTracks + 1);
        if (home)
        {
            syncFocusState(state);
            bindStripForMode();
        }
        return true;
    }
    if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
    {
        // State 0 (Global): push focuses the highlighted/active Scene (State 1); State 1: push = TRACK MENU (UI-401),
        // SHIFT + push = BROWSE (UI-403; a track without BROWSE — THRU, MIDI — opens its TRACK MENU).
        if (home)
        {
            if (state.focusedScene < 0)
            {
                const int target =
                    globalSceneCursor_ >= 0 ? globalSceneCursor_ : std::clamp(state.scene - 1, 0, base::kScenes - 1);
                globalSceneCursor_ = -1;
                state.focusedScene = target;
                host_->command({"scene.focus", target});
                syncFocusState(state);
                bindStripForMode();
            }
            else
                host_->open(state.shift && trackMode(*host_, state.selectedTrack) == 0 ? "track.browse" : "track.menu");
        }
        else
            swapSelection(state.selectedTrack);
        return true;
    }
    if (touch::isTouch(e) && e.value == touch::kDown)
    {
        const float tx = touch::x(e), ty = touch::y(e);
        if (! home)
        {
            for (int t = 1; t <= kTracks; ++t)
                if (contains(L::trackTile(t), tx, ty))
                {
                    swapSelection(t);
                    return true;
                }
            return false;
        }

        // Left 4x4 Tracks
        for (int t = 1; t <= kTracks; ++t)
            if (contains(L::sceneV2TrackRect(t), tx, ty))
            {
                if (state.padMuteView != UiState::PadMuteView::None)
                {
                    host_->command({state.padMuteView == UiState::PadMuteView::Solo ? "track.toggleSolo"
                                                                                    : "track.toggleMute",
                                    t - 1});
                    return true;
                }
                if (state.selectedTrack == t && deviceTab_ == 2)
                {
                    host_->open("track.menu");
                    return true;
                }
                host_->selectTrack(t);
                deviceTab_ = 2;
                devicePage_ = 0;
                {
                    DeviceChainView fb;
                    const auto& cv = resolveDeviceChain(host_, fb);
                    const int cap = std::clamp(cv.scopes[2].capacity, 1, base::kTrackChainMax);
                    selectedSlot_ = std::clamp(selectedSlot_, 0, cap - 1);
                }
                lastFocusedScene_ = state.focusedScene;
                lastSelectedTrack_ = state.selectedTrack;
                bindStripForMode();
                return true;
            }

        // Central Vertical EDIT Rail
        for (int i = 0; i < kEditButtons; ++i)
            if (contains(L::sceneV2EditBtnRect(i), tx, ty))
            {
                const int activeScene = std::clamp(state.scene - 1, 0, base::kScenes - 1);
                const int globalTarget =
                    globalSceneCursor_ >= 0 ? std::clamp(globalSceneCursor_, 0, base::kScenes - 1) : activeScene;
                const int targetScene =
                    state.focusedScene >= 0 ? std::clamp(state.focusedScene, 0, base::kScenes - 1) : globalTarget;
                const int targetTrack = std::clamp(state.selectedTrack - 1, 0, kTracks - 1);
                const bool isTrackCtx = (deviceTab_ == 2);
                switch (i)
                {
                case 0:
                    if (isTrackCtx)
                    {
                        if (host_->command({"track.copy", targetScene, targetTrack, 1}))
                            host_->showToast("Track copied");
                    }
                    else
                    {
                        if (host_->command({"scene.copy", targetScene, 0, 0}))
                            host_->showToast("Scene copied");
                    }
                    break;
                case 1:
                    if (isTrackCtx)
                        host_->command({"track.paste", targetScene, targetTrack, 1});
                    else
                        host_->command({"scene.paste", targetScene, 0, 0});
                    break;
                case 2:
                    host_->open(isTrackCtx ? "track.copyToTrack" : "scene.copyToScene");
                    break;
                case 3:
                    host_->open(isTrackCtx ? "confirm.deleteTrack" : "confirm.deleteScene");
                    break;
                case 4:
                    host_->command({"edit.undo"});
                    break;
                case 5:
                    host_->command({"edit.redo"});
                    break;
                default:
                    break;
                }
                return true;
            }

        // Right Device Inspector Panel: tabs [MST] [SCN] [TRK]
        for (int tab = 0; tab < kDeviceTabs; ++tab)
            if (contains(L::sceneV2DeviceTabRect(tab), tx, ty))
            {
                deviceTab_ = tab;
                devicePage_ = 0;
                DeviceChainView fb;
                const auto& cv = resolveDeviceChain(host_, fb);
                const int cap =
                    std::clamp(cv.scopes[static_cast<std::size_t>(tab)].capacity, 1, base::kTrackChainMax);
                selectedSlot_ = std::clamp(selectedSlot_, 0, cap - 1);
                lastFocusedScene_ = state.focusedScene;
                lastSelectedTrack_ = state.selectedTrack;
                bindStripForMode();
                return true;
            }

        // Right Device Inspector Panel: [P1/P2]
        if (contains(L::sceneV2DevicePageRect, tx, ty))
        {
            DeviceChainView fb;
            const auto& cv = resolveDeviceChain(host_, fb);
            const int tab = std::clamp(deviceTab_, 0, kDeviceTabs - 1);
            const auto& sv = cv.scopes[static_cast<std::size_t>(tab)];
            const int cap = std::clamp(sv.capacity, 1, base::kTrackChainMax);
            const int sel = std::clamp(selectedSlot_, 0, cap - 1);
            if (sv.slots[static_cast<std::size_t>(sel)].pageCount > 1)
            {
                devicePage_ = 1 - (devicePage_ & 1);
                bindStripForMode();
            }
            return true;
        }

        // Right Device Inspector Panel: 6 Device Slots
        for (int slot = 0; slot < base::kTrackChainMax; ++slot)
            if (contains(L::sceneV2DeviceSlotRect(slot), tx, ty))
            {
                DeviceChainView fb;
                const auto& cv = resolveDeviceChain(host_, fb);
                const int tab = std::clamp(deviceTab_, 0, kDeviceTabs - 1);
                const auto& sv = cv.scopes[static_cast<std::size_t>(tab)];
                const int cap = std::clamp(sv.capacity, 1, base::kTrackChainMax);
                if (slot >= cap || ! sv.slots[static_cast<std::size_t>(slot)].available)
                    return true;
                const auto& s = sv.slots[static_cast<std::size_t>(slot)];
                const bool populated = ! s.effect.empty();
                if (populated && contains(L::sceneV2DeviceBypassRect(slot), tx, ty))
                {
                    host_->command({"device.toggleBypass", tab, slot, 0});
                    return true;
                }
                if (slot == selectedSlot_ && populated)
                    host_->command({"device.openSlot", tab, slot, 0});
                else
                {
                    selectedSlot_ = slot;
                    devicePage_ = 0;
                    bindStripForMode();
                }
                return true;
            }

        // Bottom 1x16 Scenes Strip
        for (int n = 1; n <= base::kScenes; ++n)
            if (contains(L::sceneV2SceneRect(n), tx, ty))
            {
                if (state.padMuteView != UiState::PadMuteView::None)
                {
                    host_->command({state.padMuteView == UiState::PadMuteView::Solo ? "rack.toggleSolo"
                                                                                    : "rack.toggleMute",
                                    n - 1});
                    return true;
                }
                globalSceneCursor_ = -1;
                state.focusedScene = n - 1;
                host_->command({"scene.focus", n - 1});
                deviceTab_ = 1;
                devicePage_ = 0;
                {
                    DeviceChainView fb;
                    const auto& cv = resolveDeviceChain(host_, fb);
                    const int cap = std::clamp(cv.scopes[1].capacity, 1, base::kTrackChainMax);
                    selectedSlot_ = std::clamp(selectedSlot_, 0, cap - 1);
                }
                lastFocusedScene_ = state.focusedScene;
                lastSelectedTrack_ = state.selectedTrack;
                bindStripForMode();
                return true;
            }
    }
    return false;
}

std::unique_ptr<Widget> makeTrackTileGrid(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<TrackGrid>(a, s.id == "trackSetting" ? TrackTileModel::Variant::Setting
                                                                 : TrackTileModel::Variant::Home);
}

void registerHome(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("TrackTile", &makeTrackTileGrid);
    screens.add(ScreenSpec {.id = "home",
                            .title = "HOME",
                            .parent = {},
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "TrackTile",
                            .strip = kHomeStrip,
                            .meter = {}});
}
} // namespace gui::screens
