// HOME (07-ui-design/screens/home.md; 03-ui/screens.md UI-210…217; UID-500…504): template content+meter, context bar
// menu, the TrackTile grid (4x4 standard or Split 8+8 Tracks 1..8 + Clip/Control Lanes 9..16) and the MASTER meter,
// knob strip VOLUME, PAN, PITCH, TIME STRETCH, LOOP, TRIGGER MODE of the selected track (THRU: columns 3–5 empty;
// MIDI / AS-1 / PLUGIN: 3–6 empty; RACK: volume/pan/choke/trigger).
// Replaces the shell's interim HOME (ui/shell/Fallbacks.cpp) by registering the id.
#include "ui/screens/home/TrackGrid.h"

#include "core/commands/Command.h"
#include "core/model/Project.h"
#include "ui/screens/home/TrackInfo.h"
#include "ui/screens/sequence/M2Commands.h"
#include "ui/screens/sequence/M2Session.h"
#include "ui/shell/Layout.h"
#include "ui/shell/Popup.h"
#include "ui/theme/Draw.h"
#include "ui/widgets/Button.h"
#include "ui/widgets/Meter.h"

#include <algorithm>
#include <cstdio>

namespace ui
{
namespace
{
namespace tk = ::theme::tokens;
namespace L = layout;
using Kind = io::ControlEvent::Kind;

constexpr StripSpec kHomeStrip{
    "TRACK {track}",
    {"track.volume", "track.pan", "playback.pitch", "playback.timeStretch", "playback.loop", "track.triggerMode"}};
constexpr StripSpec kHomeThruStrip{"TRACK {track}", {"track.volume", "track.pan", "", "", "", "track.triggerMode"}};
constexpr StripSpec kHomeRackStrip{"TRACK {track}",
                                   {"track.volume", "track.pan", "track.chokeGroup", "track.triggerMode", "", ""}};
constexpr StripSpec kHomeMidiStrip{"TRACK {track}", {}};

// 88 x 44 lpx Split 8+8 toggle button anchored at the bottom of the MASTER meter column (no overlap with TrackTiles).
constexpr RectF kSplitToggleRect{1176, 564, 88, 44};
constexpr RectF kSplitGroupAHeader{16, 152, 564, 36};
constexpr RectF kSplitGroupBHeader{596, 152, 564, 36};

constexpr RectF splitTileRect(int track1Based) noexcept
{
    const bool rightGroup = track1Based > 8;
    const int idx = (track1Based - 1) & 7;
    const int col = idx & 1;
    const int row = 3 - (idx >> 1);
    const float x0 = rightGroup ? 604.0f : 24.0f;
    return {x0 + static_cast<float>(col) * 280.0f, 196.0f + static_cast<float>(row) * 104.0f, 272.0f, 96.0f};
}

class Split8x8ToggleCmd final : public core::Command
{
public:
    Split8x8ToggleCmd(int scene0, bool enabled) : scene_(scene0), enabled_(enabled) {}
    std::string_view label() const override { return "SPLIT 8+8"; }
    void apply(core::model::Project& p) override
    {
        p.scenes[static_cast<std::size_t>(scene_ & 15)].split8x8.enabled = enabled_;
    }
    std::unique_ptr<core::Command> inverse(const core::model::Project& before) const override
    {
        return std::make_unique<Split8x8ToggleCmd>(
            scene_, before.scenes[static_cast<std::size_t>(scene_ & 15)].split8x8.enabled);
    }
    void collectChanges(core::ChangeSet& c) const override
    {
        char buf[48];
        std::snprintf(buf, sizeof buf, "scene[%d].split8x8", scene_);
        c.add(buf);
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int scene_;
    bool enabled_;
};
} // namespace

TrackGrid::TrackGrid(const WidgetArgs& a, TrackTileModel::Variant v) noexcept
    : shell_(a.shell), state_(a.state), variant_(v)
{
}

RectF TrackGrid::bounds() const noexcept
{
    return {16, L::contentTop, 1144, L::contentH};
}

TrackTileModel TrackGrid::model(int t, const UiContext& ctx) const noexcept
{
    TrackTileModel m;
    m.track = t;
    m.variant = variant_;
    if (state_ == nullptr)
        return m;
    const auto& s = state_->tracks[static_cast<std::size_t>(t - 1)];
    const auto& feeds = m1::feedsOf(shell_);
    m.summary = &s;
    m.selected = t == state_->selectedTrack;
    m.focused = m.selected && ctx.focus.focused < 0;
    const double since = ctx.nowMs - std::max(s.lastHitMs, feeds.lastHitMs(t));
    if (since >= 0 && since < tk::motionPadFlashMs)
        m.flash = static_cast<float>(1.0 - since / tk::motionPadFlashMs);
    m.levelDb = feeds.live() ? std::max(feeds.track(t).db[0], feeds.track(t).db[1]) : s.levelDb;
    m.loading = m1::loadProgress()[t - 1];
    if (shell_ != nullptr)
    {
        m.colour = m1::padColour(*shell_, t);
        if (variant_ == TrackTileModel::Variant::Setting)
        {
            auto& vel = vel_[static_cast<std::size_t>(t - 1)];
            auto& choke = choke_[static_cast<std::size_t>(t - 1)];
            const auto v = m1::trackLabel(*shell_, "track.padVelocity", t);
            const auto c = m1::trackLabel(*shell_, "track.chokeGroup", t);
            std::snprintf(vel, sizeof vel, "VEL %.*s", static_cast<int>(v.size()), v.data());
            std::snprintf(choke, sizeof choke, "CHOKE %.*s", static_cast<int>(c.size()), c.empty() ? "--" : c.data());
            m.velBadge = vel;
            m.chokeBadge = choke;
            static constexpr std::string_view numbers[] = {"#01", "#02", "#03", "#04", "#05", "#06", "#07", "#08",
                                                           "#09", "#10", "#11", "#12", "#13", "#14", "#15", "#16"};
            m.colourBadge = numbers[(m.colour - 1) & 15];
        }
    }
    return m;
}

void TrackGrid::bindStripForMode() const
{
    if (shell_ == nullptr || state_ == nullptr || variant_ != TrackTileModel::Variant::Home)
        return;
    const int mode = m1::trackMode(*shell_, state_->selectedTrack);
    if (mode == boundMode_)
        return;
    boundMode_ = mode;
    if (mode == 0 || mode == 5 || mode == 6)
        shell_->bindStrip(nullptr);
    else if (mode == 2)
        shell_->bindStrip(&kHomeThruStrip);
    else if (mode == 4)
        shell_->bindStrip(&kHomeRackStrip);
    else
        shell_->bindStrip(&kHomeMidiStrip);
}

void TrackGrid::drawSplit8x8(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const auto& proj = m2::Session::instance().project();
    const int scene0 = state_ != nullptr ? ((state_->scene - 1) & 15) : 0;
    const auto& sc = proj.scenes[static_cast<std::size_t>(scene0)];

    // Group A (Tracks 1..8) and Group B (Clip / Control Lanes 9..16)
    dl.fill({16, 152, 564, 456}, p.surface1, tk::radiusM);
    dl.stroke({16, 152, 564, 456}, p.accent, 1.5f, tk::radiusM);
    dl.fill(kSplitGroupAHeader, theme::withOpacity(p.accent, 0.18f), tk::radiusS);
    dl.text(32, 171, Align::Left, TextStyleId::Label, p.text1, "GROUP A · TRACKS 1..8");

    dl.fill({596, 152, 564, 456}, p.surface1, tk::radiusM);
    dl.stroke({596, 152, 564, 456}, p.warn, 1.5f, tk::radiusM);
    dl.fill(kSplitGroupBHeader, theme::withOpacity(p.warn, 0.18f), tk::radiusS);
    dl.text(612, 171, Align::Left, TextStyleId::Label, p.text1, "GROUP B · CLIP / CTL LANES 9..16");

    for (int t = 1; t <= 16; ++t)
    {
        const RectF r = splitTileRect(t);
        const TrackTileModel m = model(t, ctx);
        const auto& s = *m.summary;
        const auto& trModel = sc.tracks[static_cast<std::size_t>(t - 1)];
        const int mode = shell_ != nullptr ? m1::trackMode(*shell_, t) : 0;
        const std::uint32_t col = theme::trackColour(m.colour > 0 ? m.colour : t);
        const bool groupB = t > 8;

        dl.fill(r, s.muted ? theme::withOpacity(p.surface2, 0.4f) : p.surface2, tk::radiusS);
        if (m.flash > 0.0f)
            dl.fill(r, theme::withOpacity(col, 0.3f * std::min(1.0f, m.flash)), tk::radiusS);
        if (s.soloed)
            dl.fill({r.x + 8, r.y, r.w - 16, 2}, p.warn, 1);

        char num[4];
        std::snprintf(num, sizeof num, "%d", t);
        dl.fill({r.x + 10, r.y + 10, 30, 22}, s.hasContent ? col : theme::trackColour(t, true), tk::radiusXs);
        dl.text(r.x + 25, r.y + 22, Align::Centre, TextStyleId::Caption, s.hasContent ? p.onAccent : p.text1, num);

        const std::string_view badge = s.typeBadge.empty() ? m1::trackBadgeForMode(mode) : s.typeBadge;
        dl.fill({r.x + 48, r.y + 10, 48, 22}, p.surface3, tk::radiusXs);
        dl.text(r.x + 72, r.y + 22, Align::Centre, TextStyleId::Caption, p.text1, badge);

        const bool clipOverride = trModel.clipSlot.soundSource == core::model::ClipSoundSource::Clip;
        const std::string_view srcLabel = clipOverride ? "CLIP" : (groupB ? "LANE" : "TRK");
        dl.fill({r.x + 102, r.y + 10, 46, 22}, clipOverride ? theme::withOpacity(p.warn, 0.25f) : p.surface1,
                tk::radiusXs);
        dl.text(r.x + 125, r.y + 22, Align::Centre, TextStyleId::Caption, clipOverride ? p.warn : p.text2, srcLabel);

        const bool clipPlaying = trModel.clipSlot.active;
        dl.fill({r.x + 154, r.y + 10, 56, 22}, clipPlaying ? theme::withOpacity(p.play, 0.25f) : p.surface1,
                tk::radiusXs);
        dl.text(r.x + 182, r.y + 22, Align::Centre, TextStyleId::Caption,
                clipPlaying ? p.play : (s.muted ? p.rec : p.text3), clipPlaying ? "PLAY" : (s.muted ? "MUTE" : "STOP"));

        const int segs = TrackTile::levelSegments(m.levelDb);
        for (int k = 0; k < 5; ++k)
            dl.fill({r.right() - 48 + 8.0f * static_cast<float>(k), r.y + 16, 5, 10}, k < segs ? col : p.surface3, 1);

        char nameBuf[48];
        const std::string_view rawName =
            ! s.name.empty()
                ? s.name
                : (! trModel.clipSlot.name.empty() ? std::string_view(trModel.clipSlot.name)
                                                   : std::string_view(groupB ? "Clip / Ctl Lane" : "Empty Track"));
        const auto trunc = TrackTile::middleTruncate(rawName, r.w - 20.0f, TextStyleId::BodyStrong, ctx.measure,
                                                     nameBuf, sizeof nameBuf);
        dl.text(r.x + 10, r.y + 62, Align::Left, TextStyleId::BodyStrong, s.hasContent ? p.text1 : p.text2, trunc);

        if (m.selected || m.focused)
            dl.stroke({r.x + 0.8f, r.y + 0.8f, r.w - 1.6f, r.h - 1.6f}, m.selected ? col : p.accent, 1.6f, tk::radiusS);
    }
}

int TrackGrid::splitTrackAt(float x, float y) const noexcept
{
    for (int t = 1; t <= 16; ++t)
        if (contains(splitTileRect(t), x, y))
            return t;
    return 0;
}

void TrackGrid::toggleSplit8x8()
{
    split8x8_ = ! split8x8_;
    if (state_ != nullptr)
        m2::Session::instance().execute(std::make_unique<Split8x8ToggleCmd>((state_->scene - 1) & 15, split8x8_));
}

void TrackGrid::build(DrawList& dl, const UiContext& ctx) const
{
    bindStripForMode();
    if (variant_ == TrackTileModel::Variant::Home && split8x8_)
        drawSplit8x8(dl, ctx);
    else
        for (int t = 1; t <= 16; ++t)
            TrackTile::draw(dl, ctx, L::trackTile(t), model(t, ctx));

    if (variant_ == TrackTileModel::Variant::Home)
        Button::draw(dl, ctx, kSplitToggleRect,
                     {split8x8_ ? "8+8 ON" : "SPLIT 8+8", split8x8_ ? ButtonStyle::Primary : ButtonStyle::Plain, false,
                      false, false});
}

bool TrackGrid::dirty(double nowMs) const
{
    if (state_ == nullptr)
        return false;
    const auto& feeds = m1::feedsOf(shell_);
    for (int t = 1; t <= 16; ++t)
    {
        if (nowMs - std::max(state_->tracks[static_cast<std::size_t>(t - 1)].lastHitMs, feeds.lastHitMs(t)) <
            tk::motionPadFlashMs + 20)
            return true;
        if (feeds.track(t).db[0] > -120.0f || feeds.track(t).db[1] > -120.0f || m1::loadProgress()[t - 1] >= 0)
            return true;
    }
    return false;
}

void TrackGrid::swapSelection(int picked)
{
    const int sceneIndex = state_->scene - 1;
    shell_->selectTrack(picked);
    if (sourceTrack_ == 0 || sourceScene_ != sceneIndex)
    {
        sourceTrack_ = picked;
        sourceScene_ = sceneIndex;
        ToastRequest notice;
        notice.text = "Tap the destination track";
        shell_->showToast(std::move(notice));
        return;
    }

    const int source = sourceTrack_ - 1;
    const int destination = picked - 1;
    sourceTrack_ = 0;
    if (source == destination)
        return;
    if (state_->tracks[static_cast<std::size_t>(source)].unsavedTake ||
        state_->tracks[static_cast<std::size_t>(destination)].unsavedTake)
    {
        ToastRequest notice;
        notice.text = "Save the temporary take before swapping tracks";
        shell_->showToast(std::move(notice));
        return;
    }

    m2::cmd::exchangeTrackSlots(sceneIndex, source, destination);
}

bool TrackGrid::handle(const io::ControlEvent& e, UiContext&)
{
    if (shell_ == nullptr || state_ == nullptr)
        return false;
    const bool home = variant_ == TrackTileModel::Variant::Home;
    if (e.control == io::Control::Selector && e.kind == Kind::Turn) // selection follows the rotary, wraps 1 → 16
    {
        shell_->selectTrack(((state_->selectedTrack - 1 + e.value) % 16 + 16) % 16 + 1);
        return true;
    }
    if (e.control == io::Control::SelectorPush && e.kind == Kind::Press)
    {
        // push = TRACK MENU of the selected track (UI-401); SHIFT + push = BROWSE (Sample), L2 RACK (NestedRack),
        // or PLUGIN (Plugin/InProcessSynth).
        if (home)
        {
            const int mode = m1::trackMode(*shell_, state_->selectedTrack);
            if (state_->shift && mode == 0)
                shell_->open("track.browse");
            else if (state_->shift && m1::isNestedRackMode(mode))
                shell_->open("track.nestedRack");
            else if (state_->shift && m1::isPluginMode(mode))
            {
                if (! shell_->open("track.plugin"))
                    shell_->open("track.menu");
            }
            else
                shell_->open("track.menu");
        }
        else
            swapSelection(state_->selectedTrack);
        return true;
    }
    if (touch::isTouch(e) && e.value == touch::kDown)
    {
        const float x = touch::x(e), y = touch::y(e);
        if (home && contains(kSplitToggleRect, x, y))
        {
            toggleSplit8x8();
            return true;
        }
        if (home && split8x8_)
        {
            if (const int t = splitTrackAt(x, y); t > 0)
            {
                if (state_->selectedTrack == t)
                {
                    const int mode = m1::trackMode(*shell_, t);
                    if (state_->shift && m1::isNestedRackMode(mode))
                        shell_->open("track.nestedRack");
                    else
                        shell_->open("track.menu");
                }
                else
                    shell_->selectTrack(t);
                return true;
            }
            return false;
        }
        for (int t = 1; t <= 16; ++t)
            if (contains(L::trackTile(t), x, y))
            {
                if (! home)
                    swapSelection(t);
                else if (state_->selectedTrack == t)
                {
                    const int mode = m1::trackMode(*shell_, t);
                    if (state_->shift && m1::isNestedRackMode(mode))
                        shell_->open("track.nestedRack");
                    else
                        shell_->open("track.menu");
                }
                else
                    shell_->selectTrack(t);
                return true;
            }
    }
    return false;
}

namespace
{
std::unique_ptr<Widget> makeTrackTileGrid(const ScreenSpec& s, const WidgetArgs& a)
{
    return std::make_unique<TrackGrid>(a, s.id == "trackSetting" ? TrackTileModel::Variant::Setting
                                                                 : TrackTileModel::Variant::Home);
}
} // namespace
} // namespace ui

APP_REGISTER_WIDGET("TrackTile", &ui::makeTrackTileGrid)
APP_REGISTER_SCREEN((ui::ScreenSpec{.id = "home",
                                    .title = "HOME",
                                    .parent = {},
                                    .body = ui::BodyTemplate::ContentMeter,
                                    .contextBar = ui::ContextBarKind::Menu,
                                    .rail = {},
                                    .bodyComponent = "TrackTile",
                                    .strip = ui::kHomeStrip,
                                    .meter = "master"}))
