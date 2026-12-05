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
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Button.h"

#include <algorithm>
#include <cstdio>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
constexpr int kTracks = base::kTracks;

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

void drawSceneTile(DrawList& dl, const UiContext& ctx, int n1, const UiState& state, int globalSceneCursor)
{
    const auto& p = ctx.palette;
    const RectF b = L::sceneTileRect(n1);
    const int idx = n1 - 1;
    const auto& rack = state.racks[static_cast<std::size_t>(idx)];
    const int colIdx = rack.colour >= 0 ? (rack.colour & (base::kScenes - 1)) + 1 : n1;
    const auto colour = theme::trackColour(colIdx);
    const bool activeScene = (n1 == state.scene);
    const bool isFocused = (state.focusedScene == idx);
    const bool isGlobalCursor = (state.focusedScene < 0 && globalSceneCursor >= 0 && globalSceneCursor == idx);

    dl.fill(b, rack.mute ? theme::withOpacity(p.surface2, 0.4f) : p.surface2, tk::radiusM);
    if (activeScene)
        dl.fill(b, theme::withOpacity(colour, 0.12f), tk::radiusM);
    if (rack.solo)
        dl.fill({b.x + 8, b.y, b.w - 16, 2}, p.warn, 1);

    // Top row: scene/rack chip + mute/solo/device badges
    char num[4];
    std::snprintf(num, sizeof num, "%d", n1);
    dl.fill({b.x + 8, b.y + 8, 28, 22}, (rack.hasContent || activeScene) ? colour : theme::trackColour(colIdx, true),
            tk::radiusXs);
    dl.text(b.x + 22, b.y + 19, Align::Centre, TextStyleId::Caption,
            (rack.hasContent || activeScene) ? p.onAccent : p.text1, num);

    float bx = b.x + 40;
    if (rack.mute)
    {
        dl.fill({bx, b.y + 8, 20, 22}, p.surface1, tk::radiusXs);
        dl.text(bx + 10, b.y + 19, Align::Centre, TextStyleId::Caption, p.accent, "M");
        bx += 24;
    }
    if (rack.solo)
    {
        dl.fill({bx, b.y + 8, 20, 22}, p.surface1, tk::radiusXs);
        dl.text(bx + 10, b.y + 19, Align::Centre, TextStyleId::Caption, p.warn, "S");
        bx += 24;
    }
    if (rack.deviceCount > 0 && bx + 34 <= b.x + b.w - 18)
    {
        char dev[24];
        std::snprintf(dev, sizeof dev, "%dFX", rack.deviceCount);
        dl.fill({bx, b.y + 8, 32, 22}, p.surface3, tk::radiusXs);
        dl.text(bx + 16, b.y + 19, Align::Centre, TextStyleId::Caption, p.text2, dev);
    }

    // Name / fallback label
    const float textW = b.w - 28;
    const auto rname = rack.name.view();
    if (! rname.empty())
    {
        char buf[32];
        dl.text(b.x + 10, b.y + 52, Align::Left, TextStyleId::BodyStrong, p.text1,
                TrackTile::middleTruncate(rname, textW, TextStyleId::BodyStrong, ctx.measure, buf, sizeof buf));
    }
    else
    {
        char defName[24];
        std::snprintf(defName, sizeof defName, "SCN %02d", n1);
        dl.text(b.x + 10, b.y + 52, Align::Left, TextStyleId::BodyStrong,
                (rack.hasContent || activeScene) ? p.text1 : p.text3, defName);
    }

    // Bottom row: Rack tag + assigned tracks count
    char tag[24];
    if (rack.assignedTrackCount > 0)
        std::snprintf(tag, sizeof tag, "R%02d \xC2\xB7 %dT", n1, rack.assignedTrackCount);
    else
        std::snprintf(tag, sizeof tag, "R%02d", n1);
    dl.text(b.x + 10, b.y + 84, Align::Left, TextStyleId::Caption, activeScene ? colour : p.text2, tag);

    drawMiniMeter(dl, b, rack.levelDb, colour, p.surface3);

    if (isFocused || isGlobalCursor)
        dl.stroke({b.x + 0.8f, b.y + 0.8f, b.w - 1.6f, b.h - 1.6f}, p.accent, 2.0f, tk::radiusM);
    else if (activeScene)
        dl.stroke({b.x + 0.8f, b.y + 0.8f, b.w - 1.6f, b.h - 1.6f}, colour, 1.6f, tk::radiusM);
}

void drawDualTrackTile(DrawList& dl, const UiContext& ctx, int t, const TrackTileModel& m)
{
    const auto& p = ctx.palette;
    const RectF b = L::dualTrackTileRect(t);
    static const TrackSummary kEmpty{};
    const auto& s = m.summary != nullptr ? *m.summary : kEmpty;
    const int colourIndex = m.colour > 0 ? m.colour : t;
    const auto colour = theme::trackColour(colourIndex);

    dl.fill(b, s.muted ? theme::withOpacity(p.surface2, 0.4f) : p.surface2, tk::radiusM);
    if (m.flash > 0)
        dl.fill(b, theme::withOpacity(colour, 0.3f * std::min(1.0f, m.flash)), tk::radiusM);
    if (s.soloed)
        dl.fill({b.x + 8, b.y, b.w - 16, 2}, p.warn, 1);

    // Top row: track number chip + typeBadge + mute/solo
    char num[4];
    std::snprintf(num, sizeof num, "%d", t);
    dl.fill({b.x + 8, b.y + 8, 28, 22}, s.hasContent ? colour : theme::trackColour(colourIndex, true), tk::radiusXs);
    dl.text(b.x + 22, b.y + 19, Align::Centre, TextStyleId::Caption, s.hasContent ? p.onAccent : p.text1, num);

    const auto badgeText = s.typeBadge.empty() ? std::string_view("SMPL") : s.typeBadge;
    dl.fill({b.x + 40, b.y + 8, 44, 22}, s.hasContent ? p.surface3 : p.surface1, tk::radiusXs);
    dl.text(b.x + 62, b.y + 19, Align::Centre, TextStyleId::Caption, s.hasContent ? p.text1 : p.text3, badgeText);

    float bx = b.x + 88;
    if (s.muted)
    {
        dl.fill({bx, b.y + 8, 20, 22}, p.surface1, tk::radiusXs);
        dl.text(bx + 10, b.y + 19, Align::Centre, TextStyleId::Caption, p.accent, "M");
        bx += 22;
    }
    if (s.soloed && bx + 20 <= b.x + b.w - 18)
    {
        dl.fill({bx, b.y + 8, 20, 22}, p.surface1, tk::radiusXs);
        dl.text(bx + 10, b.y + 19, Align::Centre, TextStyleId::Caption, p.warn, "S");
    }

    // Middle row: name or loading bar
    const float textW = b.w - 28;
    if (m.loading >= 0)
    {
        dl.fill({b.x + 10, b.y + 52, textW, 4}, p.surface3, 2);
        dl.fill({b.x + 10, b.y + 52, std::max(4.0f, textW * std::min(1.0f, m.loading)), 4}, p.accent, 2);
    }
    else if (s.hasContent && ! s.name.empty())
    {
        char buf[64];
        dl.text(b.x + 10, b.y + 52, Align::Left, TextStyleId::BodyStrong, s.missing ? p.text3 : p.text1,
                TrackTile::middleTruncate(s.name, textW, TextStyleId::BodyStrong, ctx.measure, buf, sizeof buf));
    }
    else
        dl.text(b.x + 10, b.y + 52, Align::Left, TextStyleId::BodyStrong, p.text3, "----");

    // Bottom row: P01..P16 pattern pill + R01..R16/MST rack tag
    const int pat = std::clamp(s.activePattern, 1, base::kPatterns);
    char patBuf[24];
    std::snprintf(patBuf, sizeof patBuf, "P%02d", pat);
    dl.fill({b.x + 8, b.y + 76, 36, 20}, p.surface1, tk::radiusXs);
    dl.text(b.x + 26, b.y + 86, Align::Centre, TextStyleId::Caption, p.text2, patBuf);

    char rackBuf[24];
    if (s.rackBus >= 0 && s.rackBus < base::kRackBuses)
        std::snprintf(rackBuf, sizeof rackBuf, "R%02d", s.rackBus + 1);
    else
        std::snprintf(rackBuf, sizeof rackBuf, "MST");
    dl.fill({b.x + 48, b.y + 76, 36, 20}, p.surface1, tk::radiusXs);
    dl.text(b.x + 66, b.y + 86, Align::Centre, TextStyleId::Caption, s.rackBus >= 0 ? colour : p.text2, rackBuf);

    if (s.deviceCount > 0)
    {
        char devBuf[24];
        std::snprintf(devBuf, sizeof devBuf, "%dD", s.deviceCount);
        dl.fill({b.x + 88, b.y + 76, 32, 20}, p.surface3, tk::radiusXs);
        dl.text(b.x + 104, b.y + 86, Align::Centre, TextStyleId::Caption, p.text2, devBuf);
    }

    drawMiniMeter(dl, b, m.levelDb, colour, p.surface3);

    if (m.selected || m.focused)
        dl.stroke({b.x + 0.8f, b.y + 0.8f, b.w - 1.6f, b.h - 1.6f}, m.selected ? colour : p.accent, 1.6f, tk::radiusM);
}

constexpr RectF kShiftBar {16.0f, 560.0f, 1248.0f, 72.0f};
constexpr RectF kShiftFocusPill {28.0f, 568.0f, 200.0f, 56.0f};
constexpr RectF shiftActionRect(int slot) noexcept
{
    return {244.0f + 256.0f * static_cast<float>(slot), 568.0f, 240.0f, 56.0f};
}
static_assert(L::onGrid(kShiftBar));
static_assert(L::onGrid(kShiftFocusPill));
static_assert(L::onGrid(shiftActionRect(0)));
static_assert(L::insideTemplate(BodyTemplate::Full, kShiftBar));

void drawSceneShiftBar(DrawList& dl, const UiContext& ctx, const UiState& state)
{
    const auto& p = ctx.palette;
    dl.fill(kShiftBar, p.surface1, tk::radiusM);
    dl.stroke(kShiftBar, p.accent, 1.5f, tk::radiusM);

    dl.fill(kShiftFocusPill, p.surface2, tk::radiusS);
    char label[32];
    if (state.focusedScene < 0)
    {
        const int s1 = std::clamp(state.scene, 1, base::kScenes);
        std::snprintf(label, sizeof label, "SCENE %02d", s1);
        dl.text(kShiftFocusPill.x + kShiftFocusPill.w / 2, kShiftFocusPill.y + 18.0f, Align::Centre,
                TextStyleId::Caption, p.text3, "SHIFT ACTION");
        dl.text(kShiftFocusPill.x + kShiftFocusPill.w / 2, kShiftFocusPill.y + 39.0f, Align::Centre,
                TextStyleId::Label, p.text1, label);
    }
    else
    {
        const int s1 = std::clamp(state.focusedScene + 1, 1, base::kScenes);
        const int t1 = std::clamp(state.selectedTrack, 1, kTracks);
        std::snprintf(label, sizeof label, "R%02d \xE2\x80\xBA T%02d", s1, t1);
        dl.text(kShiftFocusPill.x + kShiftFocusPill.w / 2, kShiftFocusPill.y + 18.0f, Align::Centre,
                TextStyleId::Caption, p.text3, "SHIFT ACTION");
        dl.text(kShiftFocusPill.x + kShiftFocusPill.w / 2, kShiftFocusPill.y + 39.0f, Align::Centre,
                TextStyleId::Label, p.accent, label);
    }

    Button::draw(dl, ctx, shiftActionRect(0), {"COPY", ButtonStyle::Plain});
    Button::draw(dl, ctx, shiftActionRect(1), {"PASTE", ButtonStyle::Plain});
    Button::draw(dl, ctx, shiftActionRect(2), {"COPY TO", ButtonStyle::Plain});
    Button::draw(dl, ctx, shiftActionRect(3), {"DELETE", ButtonStyle::Destructive});
}
} // namespace

TrackGrid::TrackGrid(const BodyArgs& a, TrackTileModel::Variant v) noexcept : host_(a.host), variant_(v) {}

RectF TrackGrid::bounds() const noexcept
{
    return variant_ == TrackTileModel::Variant::Home ? RectF{16, L::contentTop, 1248, L::contentH}
                                                     : RectF{16, L::contentTop, 1144, L::contentH};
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
    const int mode = trackMode(*host_, host_->state().selectedTrack);
    if (mode == boundMode_)
        return;
    boundMode_ = mode;
    constexpr const StripSpec* kByMode[] = {nullptr, &kHomeMidiStrip, &kHomeThruStrip, &kHomeAs1Strip, nullptr};
    host_->bindStrip(kByMode[std::clamp(mode, 0, 4)]); // trackMode: SAMPLE, MIDI, THRU, AS-1, PLUGIN
}

void TrackGrid::build(DrawList& dl, const UiContext& ctx) const
{
    bindStripForMode();
    if (variant_ == TrackTileModel::Variant::Home)
    {
        static const UiState kDefaultState{};
        const auto& state = host_ != nullptr ? host_->state() : kDefaultState;
        if (state.focusedScene >= 0)
            globalSceneCursor_ = -1;
        drawnGlobalSceneCursor_ = globalSceneCursor_;
        for (int n = 1; n <= base::kScenes; ++n)
            drawSceneTile(dl, ctx, n, state, globalSceneCursor_);
        draw::vline(dl, 640.0f, L::contentTop + 4.0f, L::contentBottom - 4.0f, ctx.palette.border);
        for (int t = 1; t <= kTracks; ++t)
            drawDualTrackTile(dl, ctx, t, model(t, ctx));
        if (state.shift)
            drawSceneShiftBar(dl, ctx, state);
        return;
    }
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
        if (globalSceneCursor_ != drawnGlobalSceneCursor_)
            return true;
        for (int r = 0; r < base::kRackBuses; ++r)
            if (state.racks[static_cast<std::size_t>(r)].levelDb > -120.0f)
                return true;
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
    if (home && state.focusedScene >= 0)
        globalSceneCursor_ = -1;
    if (e.control == hal::Control::Selector && e.kind == Kind::Turn) // selection follows the rotary, wraps 1 → 16
    {
        if (home && state.focusedScene < 0)
        {
            const int cur =
                globalSceneCursor_ >= 0 ? globalSceneCursor_ : std::clamp(state.scene - 1, 0, base::kScenes - 1);
            const int next = ((cur + e.value) % base::kScenes + base::kScenes) % base::kScenes;
            globalSceneCursor_ = next;
            host_->command({"scene.selectGlobal", next});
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
        if (state.shift && contains(kShiftBar, tx, ty))
        {
            const int activeScene = std::clamp(state.scene - 1, 0, base::kScenes - 1);
            const int targetScene =
                state.focusedScene >= 0 ? std::clamp(state.focusedScene, 0, base::kScenes - 1) : activeScene;
            const int targetTrack = std::clamp(state.selectedTrack - 1, 0, kTracks - 1);
            if (contains(shiftActionRect(0), tx, ty))
            {
                if (state.focusedScene < 0)
                {
                    if (host_->command({"scene.copy", targetScene, 0, 0}))
                        host_->showToast("Scene copied");
                }
                else
                {
                    if (host_->command({"track.copy", targetScene, targetTrack, 1}))
                        host_->showToast("Track copied");
                }
            }
            else if (contains(shiftActionRect(1), tx, ty))
            {
                if (state.focusedScene < 0)
                    host_->command({"scene.paste", targetScene, 0, 0});
                else
                    host_->command({"track.paste", targetScene, targetTrack, 1});
            }
            else if (contains(shiftActionRect(2), tx, ty))
                host_->open(state.focusedScene < 0 ? "scene.copyToScene" : "track.copyToTrack");
            else if (contains(shiftActionRect(3), tx, ty))
                host_->open(state.focusedScene < 0 ? "confirm.deleteScene" : "confirm.deleteTrack");
            return true;
        }
        for (int n = 1; n <= base::kScenes; ++n)
            if (contains(L::sceneTileRect(n), tx, ty))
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
                return true;
            }
        for (int t = 1; t <= kTracks; ++t)
            if (contains(L::dualTrackTileRect(t), tx, ty))
            {
                if (state.padMuteView != UiState::PadMuteView::None)
                {
                    host_->command({state.padMuteView == UiState::PadMuteView::Solo ? "track.toggleSolo"
                                                                                    : "track.toggleMute",
                                    t - 1});
                    return true;
                }
                host_->selectTrack(t);
                host_->open("track.menu");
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
