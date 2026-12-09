// TRACK MENU (PR-D2 D-10 / D-11, ADR-TWL-06): Calm 3-band Pioneer Signal Flow inside 1248x528 lpx (strict 4 lpx grid,
// radius <= 2 lpx, zero hex literals, zero per-frame allocations).
//   Band 1 (~64 lpx): [01] Track Name + vector pencil (opens Rename Dialog with 8 quick-chips) + Rxx·Pyy badge +
//                     MUTE: SOUND/STEPS | Right: clean track-type source actions (no duplicate MOTION REC above).
//   Band 2 (~320 lpx): Pioneer Signal Flow with directional vector arrows:
//                     SAMPLE: PLAYBACK -> AMP ENV -> LFO -> DEVICE CHAIN (2x3, 6 real FX slots opening device.fx)
//                     MIDI / AS-1: wide MIDI NOTE -> CC 1 -> CC 2 -> LFO (zero dead space)
//                     THRU / PLUGIN: SOURCE / PLUGIN -> LFO -> DEVICE CHAIN (2x3)
//   Band 3 (~96 lpx): Balanced 2-block footer:
//                     Left SEQUENCE · Pxx: 16 square step LEDs grouped 4+4+4+4 (triggers + lockedTint + live playhead)
//                     + passive BAR x/y (responds to Bar1..Bar4 & state.sequenceFollow; 1 tap opens track.sequence).
//                     Right MOTION: compact block (● REC toggle + N PARAMS + [EDIT] opening track.motion).
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/sequence/SequenceView.h"

#include "gui/popups/InputSourcesView.h"
#include "gui/popups/PluginSelectView.h"
#include "gui/popups/SourcePicker.h"
#include "gui/screens/plugin/PluginKnobs.h"
#include "gui/screens/plugin/PluginView.h"

#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/EnvelopeEditor.h"
#include "gui/widgets/ModuleCard.h"
#include "gui/widgets/TrackTile.h"
#include "gui/widgets/WaveformEditor.h"

#include "params/Display.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
namespace env = ::params::display::ampenv;
using Kind = hal::ControlEvent::Kind;
constexpr int kMaxSlots = base::kTrackChainMax; // 6 FX slots (2x3)
constexpr int kModes = 5;                       // Sample 0, Midi 1, Thru 2, AS-1 3, Plugin 4
constexpr int kPluginMode = 4;

// --- Strict 4 lpx 3-band geometry inside BodyTemplate::Full {16, 128, 1248, 528} ---
constexpr RectF kOuter {16.0f, L::contentTop, 1248.0f, L::contentH}; // 16..1264, 128..656
constexpr float kBand1DivY = 208.0f;
constexpr float kBand2DivY = 544.0f;

// Band 1: y = 144..192 (controls h = 44, y = 148..192)
constexpr RectF kChipRect {32.0f, 148.0f, 44.0f, 44.0f};
constexpr RectF kNameRect {84.0f, 148.0f, 260.0f, 44.0f};
constexpr RectF kRenameBtn {348.0f, 148.0f, 44.0f, 44.0f};
constexpr RectF kRackPatBadge {400.0f, 152.0f, 96.0f, 36.0f};
constexpr RectF kMuteBtn {504.0f, 148.0f, 156.0f, 44.0f};

// Right Band 1 action slots: 3-button layout (Sample / Thru / Plugin) and 4-button layout (MIDI / AS-1)
constexpr RectF action3Rect(int i) noexcept
{
    return {676.0f + 192.0f * static_cast<float>(i), 148.0f, i == 2 ? 188.0f : 184.0f, 44.0f};
}
constexpr RectF action4Rect(int i) noexcept
{
    return {676.0f + 144.0f * static_cast<float>(i), 148.0f, i == 3 ? 140.0f : 136.0f, 44.0f};
}

// Band 2: y = 220..532 (cards h = 304, y = 224..528)
constexpr float kCardY = 224.0f, kCardH = 304.0f;
// Sample cards: PLAYBACK (200) -> AMP ENV (168) -> LFO (168) -> DEVICE CHAIN (608)
constexpr RectF kSampleCards[3] = {
    {32.0f, kCardY, 200.0f, kCardH},
    {256.0f, kCardY, 168.0f, kCardH},
    {448.0f, kCardY, 168.0f, kCardH},
};
// Thru / Plugin cards: SOURCE/PLUGIN (360) -> LFO (200) -> DEVICE CHAIN (608)
constexpr RectF kDualCards[2] = {
    {32.0f, kCardY, 360.0f, kCardH},
    {416.0f, kCardY, 200.0f, kCardH},
};
// MIDI / AS-1 cards: wide MIDI NOTE (432) -> CC 1 (240) -> CC 2 (240) -> LFO (232)
constexpr RectF kMidiCards[4] = {
    {32.0f, kCardY, 432.0f, kCardH},
    {488.0f, kCardY, 240.0f, kCardH},
    {752.0f, kCardY, 240.0f, kCardH},
    {1016.0f, kCardY, 232.0f, kCardH},
};
// Device Chain 2x3 container (right side of Band 2 for Sample / Thru / Plugin)
constexpr RectF kDeviceChainBox {640.0f, kCardY, 608.0f, kCardH};
constexpr RectF kMatrixLinkBtn {1108.0f, kCardY + 4.0f, 132.0f, 32.0f};
constexpr RectF fxSlotRect(int slot) noexcept
{
    const int row = slot / 3;
    const int col = slot % 3;
    return {652.0f + 196.0f * static_cast<float>(col), 268.0f + 128.0f * static_cast<float>(row), 192.0f, 120.0f};
}
constexpr RectF fxBypassRect(int slot) noexcept
{
    const auto r = fxSlotRect(slot);
    return {r.x + r.w - 48.0f, r.y + 8.0f, 40.0f, 28.0f};
}

// Band 3: y = 552..648 (h = 96, 2 balanced blocks)
constexpr RectF kSeqBlock {32.0f, 552.0f, 864.0f, 96.0f};
constexpr RectF kMotionBlock {908.0f, 552.0f, 340.0f, 96.0f};
constexpr RectF kMotionRecBtn {920.0f, 596.0f, 152.0f, 40.0f};
constexpr RectF kMotionEditBtn {1084.0f, 596.0f, 152.0f, 40.0f};
constexpr RectF seqStepRect(int step0) noexcept
{
    const int grp = step0 / 4;
    const int idx = step0 % 4;
    return {56.0f + 208.0f * static_cast<float>(grp) + 48.0f * static_cast<float>(idx), 596.0f, 44.0f, 40.0f};
}

// SHIFT quick-action overlay bar
constexpr RectF kTrackShiftBar {32.0f, 560.0f, 1216.0f, 64.0f};
constexpr RectF trackShiftActionRect(int slot) noexcept
{
    return {48.0f + 400.0f * static_cast<float>(slot), 568.0f, 384.0f, 48.0f};
}

static_assert(L::onGrid(kOuter));
static_assert(L::onGrid(kChipRect) && L::onGrid(kRenameBtn) && L::onGrid(kMuteBtn));
static_assert(L::onGrid(kDeviceChainBox) && L::onGrid(fxSlotRect(0)) && L::onGrid(fxSlotRect(5)));
static_assert(L::onGrid(kSeqBlock) && L::onGrid(kMotionBlock) && L::onGrid(seqStepRect(0)) && L::onGrid(seqStepRect(15)));
static_assert(L::onGrid(kTrackShiftBar) && L::insideTemplate(BodyTemplate::Full, kTrackShiftBar));

// --- Strip specs bound on focus ---
constexpr StripSpec kPlaybackStrip {"PLAYBACK",
                                    {"playback.pitch", "playback.start", "playback.loopStart", "playback.length",
                                     "playback.loop", "track.triggerMode"}};
constexpr StripSpec kAmpStrip {"AMP ENVELOPE",
                               {"env.velocity", "env.attack", "env.hold", "env.release", "track.triggerMode", ""}};
constexpr StripSpec kLfoStrip {"LFO", {"lfo.speed", "lfo.depth", "lfo.phase", "", "", ""}}, kSeqStrip {"SEQUENCE", {}},
    kNoteStrip {"NOTE", {}}, kCc1Strip {"CC1", {}}, kCc2Strip {"CC2", {}};
constexpr StripSpec kBrowseStrip {"BROWSE", {}}, kLiveStrip {"LIVE SAMPLING", {}}, kEditStrip {"SAMPLING/EDIT", {}},
    kSelectChStrip {"SELECT CH", {}}, kAs1BankStrip {"BANK SELECT", {}}, kAs1ProgStrip {"PROG CHANGE", {}},
    kBankStrip {"BANK SELECT", {"midi.bankMsb", "midi.bankLsb", "", "", "", ""}},
    kProgStrip {"PROG CHANGE", {"midi.program", "", "", "", "", ""}},
    kScaleStrip {"SET SCALE", {"midi.scale.area", "", "midi.scale.root", "", "", ""}},
    kLimiterStrip {"SOFT LIMITER", {"project.softLimiter", "", "", "", "", ""}},
    kMotionStrip {"MOTION", {"track.motionRec", "", "", "", "", ""}},
    kPluginStrip {"PLUGIN", {}}, kSelectPluginStrip {"SELECT PLUGIN", {}}, kPresetsStrip {"PRESETS", {}},
    kMuteModeStrip {"MUTE MODE", {"track.muteMode", "", "", "", "", ""}},
    kSourceStrip {"SOURCE", {"track.input", "", "", "", "", ""}};

constexpr std::string_view kAs1Banks[] = {"U1", "U2", "U3", "U4", "U5", "F1", "F2", "F3", "F4", "F5"};
constexpr int kAs1Programs = 99;
constexpr std::string_view kTypeBadges[kModes] = {"SMPL", "MIDI", "THRU", "AS-1", "PLUG"};

constexpr int modeIndex(int mode) noexcept
{
    return mode >= 0 && mode < kModes ? mode : 0;
}

// Focusable item IDs
enum FocusItem : int
{
    kFocusMute = 0,
    kFocusAct0 = 1,
    kFocusAct1 = 2,
    kFocusAct2 = 3,
    kFocusAct3 = 4,
    kFocusCard0 = 5,
    kFocusCard1 = 6,
    kFocusCard2 = 7,
    kFocusCard3 = 8,
    kFocusChain = 9,
    kFocusSeq = 10,
    kFocusMotion = 11,
    kFocusCount = 12
};

struct ActionDef
{
    enum class Kind : std::uint8_t
    {
        None,
        Button,
        Value,
        Toggle
    } kind = Kind::None;
    std::string_view label {}, opens {}, binds {};
    const StripSpec* strip = nullptr;
};

struct CardDef
{
    std::string_view id {}, title {}, opens {};
    const StripSpec* strip = nullptr;
    int port = 0; // CC1/CC2
};

struct ModeLayout
{
    int actionCount = 3;
    std::array<ActionDef, 4> actions {};
    int cardCount = 3;
    std::array<CardDef, 4> cards {};
    bool hasDeviceChain = true;
    bool hasSequence = true;
    int defaultFocus = kFocusAct0;
};

using AK = ActionDef::Kind;
constexpr CardDef kCardPlayback {"playback", "PLAYBACK", "track.playback", &kPlaybackStrip};
constexpr CardDef kCardAmp {"ampEnvelope", "AMP ENV", "track.ampEnvelope", &kAmpStrip};
constexpr CardDef kCardLfo {"lfo", "LFO", "track.lfo", &kLfoStrip};
constexpr CardDef kCardNote {"note", "MIDI NOTE", "track.note", &kNoteStrip};
constexpr CardDef kCardCc1 {"cc1", "CC 1", "track.cc1", &kCc1Strip, 1};
constexpr CardDef kCardCc2 {"cc2", "CC 2", "track.cc2", &kCc2Strip, 2};
constexpr CardDef kCardThru {"thruSource", "THRU SOURCE", popups::kSourcePopup, &kSourceStrip};
constexpr CardDef kCardPlugin {"plugin", "PLUGIN INSTRUMENT", "track.plugin", &kPluginStrip};

constexpr ModeLayout kLayouts[kModes] = {
    // 0: SAMPLE
    {3,
     {ActionDef {AK::Button, "BROWSE", "track.browse", {}, &kBrowseStrip},
      ActionDef {AK::Button, "SAMPLING/EDIT", "sampling.edit", {}, &kEditStrip},
      ActionDef {AK::Button, "LIVE SAMPLING", "sampling.live", {}, &kLiveStrip},
      ActionDef {}},
     3,
     {kCardPlayback, kCardAmp, kCardLfo, {}},
     true,
     true,
     kFocusAct0},
    // 1: MIDI
    {4,
     {ActionDef {AK::Button, "SELECT CH", "track.midiChannel", {}, &kSelectChStrip},
      ActionDef {AK::Value, "BANK", "midi.bankSelect", {}, &kBankStrip},
      ActionDef {AK::Value, "PROG", "midi.progChange", {}, &kProgStrip},
      ActionDef {AK::Button, "SET SCALE", "track.setScaleMidi", {}, &kScaleStrip}},
     4,
     {kCardNote, kCardCc1, kCardCc2, kCardLfo},
     false,
     true,
     kFocusAct0},
    // 2: THRU
    {3,
     {ActionDef {AK::Value, "SOURCE", popups::kSourcePopup, "track.input", &kSourceStrip},
      ActionDef {AK::Toggle, "SOFT LIMITER", {}, "project.softLimiter", &kLimiterStrip},
      ActionDef {AK::Button, "SAMPLING/EDIT", "sampling.edit", {}, &kEditStrip},
      ActionDef {}},
     2,
     {kCardThru, kCardLfo, {}, {}},
     true,
     false,
     kFocusAct2},
    // 3: AS-1
    {4,
     {ActionDef {AK::Button, "SELECT CH", "track.midiChannel", {}, &kSelectChStrip},
      ActionDef {AK::Value, "BANK", "as1.bankSelect", {}, &kAs1BankStrip},
      ActionDef {AK::Value, "PROG", "as1.progChange", {}, &kAs1ProgStrip},
      ActionDef {AK::Button, "SET SCALE", "track.setScaleMidi", {}, &kScaleStrip}},
     4,
     {kCardNote, kCardCc1, kCardCc2, kCardLfo},
     false,
     true,
     kFocusAct0},
    // 4: PLUGIN
    {3,
     {ActionDef {AK::Button, "PRESETS", "plugin.presets", {}, &kPresetsStrip},
      ActionDef {AK::Button, "SELECT PLUGIN", "plugin.select", {}, &kSelectPluginStrip},
      ActionDef {AK::Button, "OPEN UI", "track.plugin", {}, &kPluginStrip},
      ActionDef {}},
     2,
     {kCardPlugin, kCardLfo, {}, {}},
     true,
     true,
     kFocusAct1},
};

void drawVectorPencil(DrawList& dl, float cx, float cy, std::uint32_t colour)
{
    // Diagonal pencil body + tip + underline inside 44x44 tap box (vector lines only).
    glyph::line(dl, cx - 6.0f, cy + 6.0f, cx + 5.0f, cy - 5.0f, 2.0f, colour);
    glyph::line(dl, cx - 8.0f, cy + 8.0f, cx - 5.0f, cy + 7.0f, 2.0f, colour);
    glyph::line(dl, cx + 3.0f, cy - 7.0f, cx + 7.0f, cy - 3.0f, 2.0f, colour);
    glyph::line(dl, cx - 8.0f, cy + 10.0f, cx + 8.0f, cy + 10.0f, 1.5f, colour);
}

void drawFlowArrow(DrawList& dl, float x0, float x1, float cy, std::uint32_t colour)
{
    glyph::line(dl, x0, cy, x1 - 4.0f, cy, 2.0f, colour);
    glyph::line(dl, x1 - 8.0f, cy - 5.0f, x1 - 2.0f, cy, 2.0f, colour);
    glyph::line(dl, x1 - 8.0f, cy + 5.0f, x1 - 2.0f, cy, 2.0f, colour);
}

class TrackPanel final : public Widget, public StripOwner
{
public:
    explicit TrackPanel(const BodyArgs& a) noexcept : host_(a.host), knobs_(a.host)
    {
        if (host_ != nullptr)
        {
            mode_ = trackMode(*host_, host_->state().selectedTrack);
            const bool sameReturn =
                s_returnHost == host_ && s_returnTrack == host_->state().selectedTrack && s_returnMode == mode_;
            focus_ = sameReturn && s_returnFocus >= 0 && focusable(s_returnFocus) ? s_returnFocus
                                                                                  : layout().defaultFocus;
            s_returnFocus = -1;
            s_returnHost = nullptr;
            s_returnTrack = -1;
            s_returnMode = -1;
            boundFocus_ = -2;
        }
    }

    RectF bounds() const noexcept override { return kOuter; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        auto& h = *host_;
        const auto& p = ctx.palette;
        const float rad = std::min(ctx.style.cornerRadius, 2.0f);
        const int t = h.state().selectedTrack;
        const int mode = trackMode(h, t);
        if (mode != mode_)
        {
            mode_ = mode;
            focus_ = layout().defaultFocus;
        }
        if (const auto* v = mode_ == kPluginMode ? h.viewAs<PluginPageView>("plugin.page") : nullptr)
            pluginChanges_ = v->changes;
        bindFocused();

        const auto colour = theme::trackColour(padColour(h, t));
        dl.fill(kOuter, p.surface1, rad);
        dl.stroke(kOuter, colour, tk::borderTrackFrame, rad);

        // Dividers separating the 3 calm Pioneer bands.
        draw::hline(dl, 32.0f, 1248.0f, kBand1DivY, p.border);
        draw::hline(dl, 32.0f, 1248.0f, kBand2DivY, p.border);

        drawBand1(dl, ctx, t, colour);
        drawBand2(dl, ctx, t, colour);
        drawBand3(dl, ctx, t, colour);

        if (h.state().shift)
        {
            dl.fill(kTrackShiftBar, p.surface1, rad);
            dl.stroke(kTrackShiftBar, p.accent, ctx.style.outlineWidth, rad);
            Button::draw(dl, ctx, trackShiftActionRect(0), {"COPY TO TRACK", ButtonStyle::Plain});
            Button::draw(dl, ctx, trackShiftActionRect(1), {"COPY TO SCENE", ButtonStyle::Plain});
            Button::draw(dl, ctx, trackShiftActionRect(2), {"DELETE TRACK", ButtonStyle::Destructive});
        }
    }

    bool dirty(double) const override
    {
        if (host_ == nullptr)
            return false;
        const auto& st = host_->state();
        if (host_->feeds().position(st.selectedTrack) >= 0 || st.selected().loading >= 0 || st.stepHeld > 0 ||
            st.playing)
            return true;
        const auto* v = mode_ == kPluginMode ? host_->viewAs<PluginPageView>("plugin.page") : nullptr;
        return v != nullptr && v->changes != pluginChanges_;
    }

    // --- StripOwner: plugin encoders when PLUGIN card / OPEN UI holds focus ---
    const ColumnSpec* stripSpec(std::string_view key) const override { return knobs_.stripSpec(key); }
    void stripColumn(int column0, ParamColumnModel& c) const override { knobs_.stripColumn(column0, c); }
    bool stripTurn(int column0, const ColumnSpec&, int detents, bool fine) override
    {
        return PluginKnobs::isKey(boundKey(column0)) && knobs_.stripTurn(column0, detents, fine);
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        // Physical Bar1..Bar4 switches shownBar for Band 3 step strip & BAR x/y readout.
        if (e.kind == Kind::Press && e.control >= hal::Control::Bar1 && e.control <= hal::Control::Bar4)
        {
            const int bar0 = static_cast<int>(e.control) - static_cast<int>(hal::Control::Bar1);
            const int bars = sequenceBarCount();
            state().shownBar = std::clamp(bar0, 0, std::max(0, bars - 1));
            return true;
        }
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            moveFocus(e.value);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            activate(focus_);
            return true;
        }
        if (! touch::isTouch(e) || e.value != touch::kDown)
            return false;

        const float x = touch::x(e), y = touch::y(e);
        if (state().shift && contains(kTrackShiftBar, x, y))
        {
            static constexpr std::string_view kOpens[3] = {"track.copyToTrack", "track.copyToScene",
                                                           "confirm.deleteTrack"};
            for (int i = 0; i < 3; ++i)
                if (contains(trackShiftActionRect(i), x, y))
                {
                    host_->open(kOpens[i]);
                    return true;
                }
            return true;
        }

        // Band 1: vector pencil rename button
        if (contains(kRenameBtn, x, y))
        {
            openRenameDialog();
            return true;
        }
        // Band 1: MUTE MODE toggle
        if (contains(kMuteBtn, x, y))
        {
            focus_ = kFocusMute;
            toggleMuteMode();
            return true;
        }
        // Band 1: Right source actions (1-tap immediate)
        const auto& lay = layout();
        for (int i = 0; i < lay.actionCount; ++i)
        {
            if (contains(actionRect(i), x, y))
            {
                focus_ = kFocusAct0 + i;
                activateAction(i);
                return true;
            }
        }

        // Band 2: Signal Flow module cards
        for (int i = 0; i < lay.cardCount; ++i)
        {
            if (contains(cardRect(i), x, y))
            {
                const int item = kFocusCard0 + i;
                if (toggleBypass(item))
                    return true;
                if (focus_ != item)
                    focus_ = item; // 1st tap focuses + binds strip
                else
                    activateCard(i); // 2nd tap opens module
                return true;
            }
        }

        // Band 2: DEVICE CHAIN (2x3)
        if (lay.hasDeviceChain && contains(kDeviceChainBox, x, y))
        {
            focus_ = kFocusChain;
            if (contains(hitArea(kMatrixLinkBtn), x, y))
            {
                if (host_->open("device.matrix"))
                    rememberReturnFocus(kFocusChain);
                return true;
            }
            const int track0 = (state().selectedTrack - 1) & (base::kTracks - 1);
            for (int u = 0; u < kMaxSlots; ++u)
            {
                const auto sr = fxSlotRect(u);
                if (! contains(sr, x, y))
                    continue;
                const auto slot = readDeviceSlot(u);
                if (slot.occupied && (contains(fxBypassRect(u), x, y) || state().bypassMode))
                {
                    if (! host_->command({"device.matrix.toggleBypass", static_cast<int>(DeviceScope::Track), track0, u}) &&
                        u < 2)
                        host_->command({"fx.toggleBypass", u, state().activeScene(), track0});
                    return true;
                }
                if (! host_->command({"device.matrix.open", static_cast<int>(DeviceScope::Track), track0, u}))
                    host_->open("device.fx");
                rememberReturnFocus(kFocusChain);
                return true;
            }
            return true;
        }

        // Band 3: Left SEQUENCE block -> 1 tap opens track.sequence
        if (lay.hasSequence && contains(kSeqBlock, x, y))
        {
            focus_ = kFocusSeq;
            if (host_->open("track.sequence"))
                rememberReturnFocus(kFocusSeq);
            return true;
        }

        // Band 3: Right MOTION block (● REC toggle + [EDIT] button)
        if (lay.hasSequence && contains(kMotionBlock, x, y))
        {
            focus_ = kFocusMotion;
            if (contains(hitArea(kMotionRecBtn), x, y))
            {
                const int t = state().selectedTrack;
                setTrackParam(*host_, "track.motionRec", t, trackFlag(*host_, "track.motionRec", t) ? 0.0f : 1.0f);
                return true;
            }
            if (contains(hitArea(kMotionEditBtn), x, y) || contains(kMotionBlock, x, y))
            {
                if (host_->open("track.motion"))
                    rememberReturnFocus(kFocusMotion);
                return true;
            }
        }

        return contains(bounds(), x, y);
    }

private:
    static inline int s_returnFocus = -1;                   // rt-ok: message thread
    static inline const ScreenHost* s_returnHost = nullptr; // rt-ok: message thread
    static inline int s_returnTrack = -1;                   // rt-ok: message thread
    static inline int s_returnMode = -1;                    // rt-ok: message thread

    struct SlotInfo
    {
        bool occupied = false;
        bool bypass = false;
        bool available = true;
        std::string_view name {};
    };

    void rememberReturnFocus(int item) const noexcept
    {
        s_returnFocus = item;
        s_returnHost = host_;
        s_returnTrack = host_ != nullptr ? host_->state().selectedTrack : -1;
        s_returnMode = mode_;
    }

    const ModeLayout& layout() const noexcept { return kLayouts[modeIndex(mode_)]; }
    UiState& state() const noexcept { return host_->state(); }

    RectF actionRect(int i) const noexcept
    {
        return layout().actionCount == 4 ? action4Rect(i) : action3Rect(i);
    }
    RectF cardRect(int i) const noexcept
    {
        const auto& lay = layout();
        if (lay.cardCount == 4)
            return kMidiCards[std::clamp(i, 0, 3)];
        if (lay.cardCount == 2)
            return kDualCards[std::clamp(i, 0, 1)];
        return kSampleCards[std::clamp(i, 0, 2)];
    }

    bool focusable(int i) const noexcept
    {
        const auto& lay = layout();
        if (i < 0 || i >= kFocusCount)
            return false;
        if (i == kFocusMute)
            return true;
        if (i >= kFocusAct0 && i <= kFocusAct3)
            return (i - kFocusAct0) < lay.actionCount;
        if (i >= kFocusCard0 && i <= kFocusCard3)
            return (i - kFocusCard0) < lay.cardCount;
        if (i == kFocusChain)
            return lay.hasDeviceChain;
        if (i == kFocusSeq || i == kFocusMotion)
            return lay.hasSequence;
        return false;
    }

    void moveFocus(int d)
    {
        int at = std::clamp(focus_, 0, kFocusCount - 1);
        for (int step = 0; step < std::abs(d); ++step)
        {
            int next = at;
            do
                next += d > 0 ? 1 : -1;
            while (next >= 0 && next < kFocusCount && ! focusable(next));
            if (next < 0 || next >= kFocusCount)
                break;
            at = next;
        }
        focus_ = at;
    }

    std::string_view boundKey(int column0) const noexcept
    {
        return boundStrip_ != nullptr && column0 >= 0 && column0 < base::kKnobs
                   ? boundStrip_->columns[static_cast<std::size_t>(column0)]
                   : std::string_view {};
    }

    const StripSpec* fxStrip() const
    {
        const auto& v = fxSlotOf(host_->viewAs<FxSlotsView>("fx.slots"), FxSlot::Fx1);
        fxStripIndex_ ^= 1;
        auto& strip = fxStrips_[static_cast<std::size_t>(fxStripIndex_)];
        strip = {"DEVICE CHAIN", {}, 0};
        if (! fxIsNone(v.effect))
            strip.columns = v.columns;
        return &strip;
    }

    const StripSpec* stripOf(int i) const
    {
        const auto& lay = layout();
        if (i == kFocusMute)
            return &kMuteModeStrip;
        if (i >= kFocusAct0 && i <= kFocusAct3 && (i - kFocusAct0) < lay.actionCount)
        {
            const auto* s = lay.actions[static_cast<std::size_t>(i - kFocusAct0)].strip;
            return s == &kPluginStrip ? knobs_.strip() : s;
        }
        if (i >= kFocusCard0 && i <= kFocusCard3 && (i - kFocusCard0) < lay.cardCount)
        {
            const auto* s = lay.cards[static_cast<std::size_t>(i - kFocusCard0)].strip;
            return s == &kPluginStrip ? knobs_.strip() : s;
        }
        if (i == kFocusChain)
            return fxStrip();
        if (i == kFocusSeq)
            return &kSeqStrip;
        if (i == kFocusMotion)
            return &kMotionStrip;
        return nullptr;
    }

    bool pluginFocused() const noexcept
    {
        const auto& lay = layout();
        if (focus_ >= kFocusAct0 && focus_ <= kFocusAct3 && (focus_ - kFocusAct0) < lay.actionCount)
            return lay.actions[static_cast<std::size_t>(focus_ - kFocusAct0)].strip == &kPluginStrip;
        if (focus_ >= kFocusCard0 && focus_ <= kFocusCard3 && (focus_ - kFocusCard0) < lay.cardCount)
            return lay.cards[static_cast<std::size_t>(focus_ - kFocusCard0)].strip == &kPluginStrip;
        return false;
    }

    void bindFocused() const
    {
        const auto* fxs = host_->viewAs<FxSlotsView>("fx.slots");
        const std::uint32_t fk = (focus_ == kFocusChain && fxs != nullptr) ? (fxs->changes + 1) : 0;
        const StripSpec* plugin = pluginFocused() ? knobs_.strip() : nullptr;
        if (focus_ == boundFocus_ && fk == boundFx_ && plugin == boundPlugin_)
            return;
        boundFocus_ = focus_;
        boundFx_ = fk;
        boundPlugin_ = plugin;
        boundStrip_ = plugin != nullptr ? plugin : stripOf(focus_);
        host_->bindStrip(boundStrip_);
    }

    std::string_view bypassParamOfCard(int cardIdx) const noexcept
    {
        if (cardIdx < 0 || cardIdx >= layout().cardCount)
            return {};
        const auto id = layout().cards[static_cast<std::size_t>(cardIdx)].id;
        if (id == "playback")
            return "playback.bypass";
        if (id == "ampEnvelope")
            return "env.bypass";
        if (id == "lfo")
            return "lfo.bypass";
        if (id == "cc1")
            return "midi.cc1Bypass";
        if (id == "cc2")
            return "midi.cc2Bypass";
        if (id == "plugin")
            return "plugin.bypass";
        return {};
    }

    bool cardBypassed(int cardIdx) const
    {
        const auto id = bypassParamOfCard(cardIdx);
        return ! id.empty() && trackFlag(*host_, id, state().selectedTrack);
    }

    bool toggleBypass(int item)
    {
        if (! state().bypassMode || item < kFocusCard0 || item > kFocusCard3)
            return false;
        const auto id = bypassParamOfCard(item - kFocusCard0);
        if (id.empty())
            return false;
        const int t = state().selectedTrack;
        setTrackParam(*host_, id, t, trackFlag(*host_, id, t) ? 0.0f : 1.0f);
        return true;
    }

    void toggleMuteMode()
    {
        const int t = state().selectedTrack;
        const bool steps = trackFlag(*host_, "track.muteMode", t);
        setTrackParam(*host_, "track.muteMode", t, steps ? 0.0f : 1.0f);
    }

    void openRenameDialog()
    {
        const int t = state().selectedTrack;
        const int track0 = (t - 1) & (base::kTracks - 1);
        const int scene0 = state().activeScene();
        const auto& summary = state().tracks[static_cast<std::size_t>(track0)];

        DialogRequest d;
        d.title = "RENAME TRACK";
        char promptBuf[40];
        std::snprintf(promptBuf, sizeof promptBuf, "Name of track %02d:", t);
        d.prompt = promptBuf;
        d.text.assign(summary.name);
        d.hint = "1-24 characters or pick a quick chip";
        d.showQuickNames = true; // PR-D2 D-17: 8 quick-name chips (KICK..FX)
        d.buttons = {{"CANCEL", ButtonStyle::Plain}, {"RENAME", ButtonStyle::Primary}};
        d.validate = [](std::string_view text) -> std::string
        {
            if (text.empty())
                return "Enter a track name";
            if (text.size() > 24)
                return "At most 24 characters";
            return {};
        };
        d.onResult = [h = host_, scene0, track0](int button, std::string_view text)
        {
            if (button != 1 || text.empty() || h == nullptr)
                return;
            const std::string cmdId = "track.rename." + std::string(text);
            h->command({cmdId, scene0, track0, 0});
        };
        host_->showDialog(std::move(d));
    }

    void activateAction(int idx)
    {
        const auto& lay = layout();
        if (idx < 0 || idx >= lay.actionCount)
            return;
        const auto& act = lay.actions[static_cast<std::size_t>(idx)];
        const int t = state().selectedTrack;
        if (act.kind == AK::Toggle && ! act.binds.empty())
        {
            setTrackParam(*host_, act.binds, t, trackFlag(*host_, act.binds, t) ? 0.0f : 1.0f);
            return;
        }
        if (act.opens == popups::kSourcePopup)
        {
            const int cur = static_cast<int>(std::lround(trackParam(*host_, "track.input", t)));
            popups::openSourcePicker(*host_, {popups::SourceUse::Thru, cur, "THRU SOURCE",
                                              [h = host_, t](int code)
                                              { setTrackParam(*h, "track.input", t, static_cast<float>(code)); }});
            return;
        }
        if (act.opens == "plugin.presets")
        {
            host_->open("plugin.presets");
            return;
        }
        if (act.opens == "track.plugin" && ! hasPluginLoaded())
        {
            host_->open("plugin.select");
            return;
        }
        if (! act.opens.empty() && host_->open(act.opens))
            rememberReturnFocus(kFocusAct0 + idx);
    }

    void activateCard(int idx)
    {
        const auto& lay = layout();
        if (idx < 0 || idx >= lay.cardCount)
            return;
        if (cardBypassed(idx))
            return;
        const auto& cd = lay.cards[static_cast<std::size_t>(idx)];
        if (cd.opens == popups::kSourcePopup)
        {
            const int t = state().selectedTrack;
            const int cur = static_cast<int>(std::lround(trackParam(*host_, "track.input", t)));
            popups::openSourcePicker(*host_, {popups::SourceUse::Thru, cur, "THRU SOURCE",
                                              [h = host_, t](int code)
                                              { setTrackParam(*h, "track.input", t, static_cast<float>(code)); }});
            return;
        }
        if (cd.opens == "track.plugin" && ! hasPluginLoaded())
        {
            host_->open("plugin.select");
            return;
        }
        if (! cd.opens.empty() && host_->open(cd.opens))
            rememberReturnFocus(kFocusCard0 + idx);
    }

    void activate(int item)
    {
        if (toggleBypass(item))
            return;
        if (item == kFocusMute)
        {
            toggleMuteMode();
            return;
        }
        if (item >= kFocusAct0 && item <= kFocusAct3)
        {
            activateAction(item - kFocusAct0);
            return;
        }
        if (item >= kFocusCard0 && item <= kFocusCard3)
        {
            activateCard(item - kFocusCard0);
            return;
        }
        if (item == kFocusChain)
        {
            const int track0 = (state().selectedTrack - 1) & (base::kTracks - 1);
            if (! host_->command({"device.matrix.open", static_cast<int>(DeviceScope::Track), track0, 0}))
                host_->open("device.fx");
            rememberReturnFocus(kFocusChain);
            return;
        }
        if (item == kFocusSeq)
        {
            if (host_->open("track.sequence"))
                rememberReturnFocus(kFocusSeq);
            return;
        }
        if (item == kFocusMotion)
        {
            if (host_->open("track.motion"))
                rememberReturnFocus(kFocusMotion);
        }
    }

    bool hasPluginLoaded() const noexcept
    {
        const auto* v = host_->viewAs<popups::PluginSelectView>("plugin.select");
        return v != nullptr && ! v->currentName.empty();
    }

    SlotInfo readDeviceSlotFrom(int u, const DeviceChainView* dc, const DeviceMatrixView*& mv, bool& mvResolved,
                                const FxSlotsView*& fxs, bool& fxsResolved) const noexcept
    {
        SlotInfo out;
        const int track0 = (state().selectedTrack - 1) & (base::kTracks - 1);
        if (dc != nullptr)
        {
            const auto& sc = dc->scopes[static_cast<std::size_t>(DeviceScope::Track)];
            if (u >= 0 && u < sc.capacity && u < kMaxSlots)
            {
                const auto& sl = sc.slots[static_cast<std::size_t>(u)];
                out.available = sl.available;
                out.bypass = sl.bypass;
                out.occupied = ! sl.effect.empty() && ! fxIsNone(sl.effect);
                out.name = sl.name.empty() ? sl.effect : sl.name;
                return out;
            }
        }
        if (! mvResolved)
        {
            mv = host_->viewAs<DeviceMatrixView>("device.matrix");
            mvResolved = true;
        }
        if (mv != nullptr)
        {
            if (u >= 0 && u < kMaxSlots)
            {
                const auto& sl = mv->tracks[static_cast<std::size_t>(track0)][static_cast<std::size_t>(u)];
                out.available = sl.available;
                out.bypass = sl.bypass;
                out.occupied = sl.occupied;
                out.name = sl.name.view().empty() ? sl.effect.view() : sl.name.view();
                return out;
            }
        }
        if (u == 0 || u == 1)
        {
            if (! fxsResolved)
            {
                fxs = host_->viewAs<FxSlotsView>("fx.slots");
                fxsResolved = true;
            }
            const auto& fv = fxSlotOf(fxs, u == 0 ? FxSlot::Fx1 : FxSlot::Fx2);
            out.occupied = ! fxIsNone(fv.effect);
            out.bypass = fv.bypass;
            out.name = fv.name.empty() ? fv.effect : fv.name;
        }
        return out;
    }

    SlotInfo readDeviceSlot(int u) const noexcept
    {
        const auto* dc = host_->viewAs<DeviceChainView>("device.chain");
        const DeviceMatrixView* mv = nullptr;
        const FxSlotsView* fxs = nullptr;
        bool mvResolved = false;
        bool fxsResolved = false;
        return readDeviceSlotFrom(u, dc, mv, mvResolved, fxs, fxsResolved);
    }

    int sequenceBarCount() const noexcept
    {
        const auto* sv = host_->viewAs<SequenceView>("sequence");
        const int len = sv != nullptr ? std::clamp(sv->length, 1, base::kStepsPerPattern) : kStepsPerBar;
        return std::max(1, (len + kStepsPerBar - 1) / kStepsPerBar);
    }

    int effectiveBar0() const noexcept
    {
        const auto* sv = host_->viewAs<SequenceView>("sequence");
        const int bars = sequenceBarCount();
        if (state().sequenceFollow && state().playing && sv != nullptr && sv->playStep >= 1)
            return std::clamp((sv->playStep - 1) / kStepsPerBar, 0, bars - 1);
        return std::clamp(state().shownBar, 0, bars - 1);
    }

    std::uint8_t lockedCards() const
    {
        const auto& st = state();
        if (st.stepHeld <= 0)
            return 0;
        std::uint8_t mask = 0;
        const auto& lay = layout();
        for (int i = 0; i < lay.cardCount; ++i)
        {
            const auto* strip = lay.cards[static_cast<std::size_t>(i)].strip;
            if (strip == nullptr)
                continue;
            for (const auto key : strip->columns)
            {
                float v = 0;
                if (! key.empty() && host_->values().lockOf(key, st.trackScope(), st.heldPatternStep(), v))
                {
                    mask |= static_cast<std::uint8_t>(1u << i);
                    break;
                }
            }
        }
        return mask;
    }

    EnvelopeModel envelopeModel(int t, std::uint32_t colour) const
    {
        EnvelopeModel m;
        m.colour = colour;
        const bool sync = trackFlag(*host_, "env.sync", t);
        const double bpm = std::max(20.0, std::strtod(state().bpm.text, nullptr));
        const auto ia = env::clampIndex(env::EnvStage::Attack, trackParam(*host_, "env.attack", t));
        const auto ih = env::clampIndex(env::EnvStage::Hold, trackParam(*host_, "env.hold", t, 128));
        const auto ir = env::clampIndex(env::EnvStage::Release, trackParam(*host_, "env.release", t, 0));
        m.attackS = env::envSeconds(env::EnvStage::Attack, ia, sync, bpm);
        m.holdInf = env::isInfinite(env::EnvStage::Hold, ih);
        m.holdS = m.holdInf ? 0.35f : env::envSeconds(env::EnvStage::Hold, ih, sync, bpm);
        m.releaseInf = env::isInfinite(env::EnvStage::Release, ir);
        m.releaseS = m.releaseInf ? 0.25f : env::envSeconds(env::EnvStage::Release, ir, sync, bpm);
        m.a = trackFlag(*host_, "env.attackCurve", t) ? EnvCurve::Curve : EnvCurve::Linear;
        m.r = trackFlag(*host_, "env.releaseCurve", t) ? EnvCurve::Curve : EnvCurve::Linear;
        m.windowS = EnvelopeEditor::fitWindow(m);
        return m;
    }

    void drawBand1(DrawList& dl, const UiContext& ctx, int t, std::uint32_t colour) const
    {
        const auto& p = ctx.palette;
        const float rad = std::min(ctx.style.cornerRadius, 2.0f);
        const auto& st = state();
        const auto& summary = st.tracks[static_cast<std::size_t>((t - 1) & (base::kTracks - 1))];

        // [01] Track chip
        dl.fill(kChipRect, colour, rad);
        chipNum_.format("%02d", t);
        dl.text(kChipRect.x + kChipRect.w * 0.5f, kChipRect.y + kChipRect.h * 0.5f + 1.0f, Align::Centre,
                TextStyleId::Title, p.onAccent, chipNum_.view());

        // Track name + type badge caption
        const std::string_view typeBadge = kTypeBadges[modeIndex(mode_)];
        dl.text(kNameRect.x, kNameRect.y + 12.0f, Align::Left, TextStyleId::Caption, p.text3, typeBadge);
        const std::string_view rawName =
            summary.name.empty() ? std::string_view(mode_ == 0 ? "No sample" : "Track") : summary.name;
        char truncBuf[36];
        const auto shownName =
            TrackTile::middleTruncate(rawName, kNameRect.w - 4.0f, TextStyleId::Title, ctx.measure, truncBuf, sizeof truncBuf);
        dl.text(kNameRect.x, kNameRect.y + 32.0f, Align::Left, TextStyleId::Title,
                summary.name.empty() ? p.text3 : p.text1, shownName);

        // Vector pencil rename icon button (44x44)
        dl.fill(kRenameBtn, p.surface2, rad);
        dl.stroke(kRenameBtn, p.borderStrong, 1.0f, rad);
        drawVectorPencil(dl, kRenameBtn.x + kRenameBtn.w * 0.5f, kRenameBtn.y + kRenameBtn.h * 0.5f, p.text1);

        // Rxx·Pyy badge
        const int rack1 = st.activeScene() + 1;
        const int pat1 = summary.activePattern > 0 ? summary.activePattern : st.pattern;
        rackPatText_.format("R%02d\xC2\xB7P%02d", rack1, pat1);
        dl.fill(kRackPatBadge, p.surface2, rad);
        dl.stroke(kRackPatBadge, p.border, 1.0f, rad);
        dl.text(kRackPatBadge.x + kRackPatBadge.w * 0.5f, kRackPatBadge.y + kRackPatBadge.h * 0.5f + 1.0f,
                Align::Centre, TextStyleId::Label, p.text2, rackPatText_.view());

        // MUTE: SOUND / STEPS indicator & toggle
        const bool muteSteps = trackFlag(*host_, "track.muteMode", t);
        dl.fill(kMuteBtn, p.surface2, rad);
        dl.stroke(kMuteBtn, focus_ == kFocusMute ? p.accent : p.borderStrong,
                  focus_ == kFocusMute ? ctx.style.focusOutlineWidth : 1.0f, rad);
        dl.text(kMuteBtn.x + 12.0f, kMuteBtn.y + kMuteBtn.h * 0.5f + 1.0f, Align::Left, TextStyleId::Caption, p.text3,
                "MUTE:");
        dl.text(kMuteBtn.right() - 12.0f, kMuteBtn.y + kMuteBtn.h * 0.5f + 1.0f, Align::Right, TextStyleId::Label,
                muteSteps ? p.accent : p.text1, muteSteps ? "STEPS" : "SOUND");

        // Right Band 1 source actions (no duplicate MOTION REC toggle)
        const auto& lay = layout();
        for (int i = 0; i < lay.actionCount; ++i)
        {
            const auto& act = lay.actions[static_cast<std::size_t>(i)];
            const RectF r = actionRect(i);
            const bool focused = (focus_ == kFocusAct0 + i);
            dl.fill(r, p.surface2, rad);
            if (act.kind == AK::Toggle)
            {
                const bool on = ! act.binds.empty() && trackFlag(*host_, act.binds, t);
                dl.fill({r.x + 12.0f, r.y + 4.0f, r.w - 24.0f, 3.0f}, on ? p.accent : p.borderStrong, tk::radiusXs);
                dl.text(r.x + r.w * 0.5f, r.y + r.h * 0.5f + 3.0f, Align::Centre, TextStyleId::Label,
                        on ? p.text1 : p.text2, act.label);
            }
            else if (act.kind == AK::Value)
            {
                const auto val = formatActionValue(i, t);
                dl.text(r.x + r.w * 0.5f, r.y + 14.0f, Align::Centre, TextStyleId::Caption, p.text3, act.label);
                dl.text(r.x + r.w * 0.5f, r.y + 32.0f, Align::Centre, TextStyleId::Label, p.text1, val);
            }
            else
            {
                dl.text(r.x + r.w * 0.5f, r.y + r.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Label, p.text1,
                        act.label);
            }
            dl.stroke(r, focused ? p.accent : p.borderStrong, focused ? ctx.style.focusOutlineWidth : 1.0f, rad);
        }
    }

    std::string_view formatActionValue(int idx, int t) const
    {
        const auto& act = layout().actions[static_cast<std::size_t>(idx)];
        auto& buf = actVal_[static_cast<std::size_t>(idx & 3)];
        if (act.opens == "midi.bankSelect")
        {
            const int msb = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "midi.bankMsb", t))), 0, 127);
            const int lsb = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "midi.bankLsb", t))), 0, 127);
            buf.format("M%03d L%03d", msb, lsb);
            return buf.view();
        }
        if (act.opens == "midi.progChange")
        {
            const int prog = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "midi.program", t))), 0, 127);
            buf.format("%03d", prog);
            return buf.view();
        }
        if (act.opens == "as1.bankSelect")
        {
            const int lsb = static_cast<int>(std::lround(trackParam(*host_, "midi.bankLsb", t)));
            const int msb = static_cast<int>(std::lround(trackParam(*host_, "midi.bankMsb", t)));
            if (msb == 0 && lsb >= 0 && lsb < static_cast<int>(std::size(kAs1Banks)))
                return kAs1Banks[static_cast<std::size_t>(lsb)];
            return "---";
        }
        if (act.opens == "as1.progChange")
        {
            const int prog = static_cast<int>(std::lround(trackParam(*host_, "midi.program", t)));
            if (prog >= 0 && prog < kAs1Programs)
            {
                buf.format("P%02d", prog + 1);
                return buf.view();
            }
            return "---";
        }
        if (act.opens == popups::kSourcePopup)
        {
            const int code = static_cast<int>(std::lround(trackParam(*host_, "track.input", t)));
            char tmp[24];
            popups::sourceShort(code, tmp, sizeof tmp, popups::SourceUse::Thru);
            buf.set(tmp);
            return buf.view();
        }
        return "---";
    }

    void drawSignalCard(DrawList& dl, const UiContext& ctx, int idx, int t, std::uint32_t colour, bool locked) const
    {
        const auto& p = ctx.palette;
        const float rad = std::min(ctx.style.cornerRadius, 2.0f);
        const auto& cd = layout().cards[static_cast<std::size_t>(idx)];
        const RectF r = cardRect(idx);
        const bool focused = (focus_ == kFocusCard0 + idx);
        const bool bypassed = cardBypassed(idx);
        const bool bypassable = ! bypassParamOfCard(idx).empty();

        dl.fill(r, p.surface2, rad);
        // Header strip inside card
        dl.fill({r.x, r.y, r.w, 36.0f}, p.surface3, rad);
        draw::hline(dl, r.x, r.right(), r.y + 36.0f, p.border);
        dl.text(r.x + 12.0f, r.y + 19.0f, Align::Left, TextStyleId::Label, bypassed ? p.text3 : p.text1, cd.title);

        if (locked)
            dl.fill({r.right() - 12.0f, r.y + 12.0f, 8.0f, 8.0f}, p.mod, tk::radiusXs);

        const RectF body {r.x + 12.0f, r.y + 48.0f, r.w - 24.0f, r.h - 88.0f};
        dl.fill(body, p.surface1, rad);
        dl.stroke(body, p.border, 1.0f, rad);

        const std::uint32_t ink = bypassed ? theme::withOpacity(colour, 0.35f) : colour;
        if (cd.id == "playback")
        {
            const auto sv = sampleOf(*host_, t);
            if (! sv.empty() && sv.overview != nullptr && sv.frames > 0)
            {
                const int cols = std::max(8, static_cast<int>((body.w - 16.0f) / 3.0f));
                WaveformEditor::drawColumns(dl, *sv.overview, 0.0, static_cast<double>(sv.frames), cols, body.x + 8.0f,
                                            3.0f, 2.0f, body.y + body.h * 0.5f, body.h * 0.38f, 0, sv.frames, ink);
                draw::hline(dl, body.x + 4.0f, body.right() - 4.0f, body.y + body.h * 0.5f, p.border);
            }
            else
            {
                dl.text(body.x + body.w * 0.5f, body.y + body.h * 0.5f, Align::Centre, TextStyleId::Caption, p.text3,
                        "NO SAMPLE");
            }
            const bool loopOn = trackFlag(*host_, "playback.loop", t);
            const bool revOn = trackFlag(*host_, "playback.reverse", t);
            dl.text(r.x + 12.0f, r.bottom() - 18.0f, Align::Left, TextStyleId::Caption, p.text2,
                    loopOn ? "LOOP" : "1-SHOT");
            if (revOn)
                dl.text(r.right() - 12.0f, r.bottom() - 18.0f, Align::Right, TextStyleId::Caption, p.accent, "REV");
        }
        else if (cd.id == "ampEnvelope")
        {
            EnvelopeEditor::drawThumb(dl, ctx, {body.x + 8.0f, body.y + 12.0f, body.w - 16.0f, body.h - 24.0f},
                                      envelopeModel(t, ink));
            const int a = static_cast<int>(std::lround(trackParam(*host_, "env.attack", t)));
            const int rVal = static_cast<int>(std::lround(trackParam(*host_, "env.release", t, 64)));
            cardFoot_[1].format("A:%d  R:%d", a, rVal);
            dl.text(r.x + 12.0f, r.bottom() - 18.0f, Align::Left, TextStyleId::Caption, p.text2, cardFoot_[1].view());
        }
        else if (cd.id == "lfo")
        {
            const float cy = body.y + body.h * 0.5f;
            draw::hline(dl, body.x + 8.0f, body.right() - 8.0f, cy, p.border);
            const int pts = 48;
            const float amp = body.h * 0.30f;
            const float w = body.w - 16.0f;
            for (int k = 0; k < pts; ++k)
            {
                const float x0 = body.x + 8.0f + w * static_cast<float>(k) / static_cast<float>(pts);
                const float x1 = body.x + 8.0f + w * static_cast<float>(k + 1) / static_cast<float>(pts);
                const float y0 = cy - amp * std::sin(static_cast<float>(k) * 4.0f * 3.14159265f / static_cast<float>(pts));
                const float y1 =
                    cy - amp * std::sin(static_cast<float>(k + 1) * 4.0f * 3.14159265f / static_cast<float>(pts));
                glyph::line(dl, x0, y0, x1, y1, 2.0f, ink);
            }
            const int depth = static_cast<int>(std::lround(trackParam(*host_, "lfo.depth", t)));
            cardFoot_[2].format("DEPTH %d", depth);
            dl.text(r.x + 12.0f, r.bottom() - 18.0f, Align::Left, TextStyleId::Caption, p.text2, cardFoot_[2].view());
        }
        else if (cd.id == "note")
        {
            // Clean rigid mini piano keyboard inside wide MIDI NOTE card
            constexpr int kKeys = 14;
            const float kw = (body.w - 24.0f) / static_cast<float>(kKeys);
            const float kx0 = body.x + 12.0f;
            const float ky = body.y + 24.0f;
            const float kh = body.h - 48.0f;
            for (int k = 0; k < kKeys; ++k)
            {
                const RectF key {kx0 + kw * static_cast<float>(k), ky, kw - 2.0f, kh};
                dl.fill(key, k == 0 ? ink : p.surface3, tk::radiusXs);
                dl.stroke(key, p.border, 1.0f, tk::radiusXs);
            }
            constexpr bool kHasBlackAfter[7] = {true, true, false, true, true, true, false};
            for (int k = 0; k < kKeys - 1; ++k)
            {
                if (! kHasBlackAfter[k % 7])
                    continue;
                dl.fill({kx0 + kw * (static_cast<float>(k) + 0.65f), ky, kw * 0.65f, kh * 0.58f}, p.bg, tk::radiusXs);
            }
            dl.text(r.x + 12.0f, r.bottom() - 18.0f, Align::Left, TextStyleId::Caption, p.text2,
                    "4-VOICE POLYPHONIC NOTE");
        }
        else if (cd.id == "cc1" || cd.id == "cc2")
        {
            const int page = cd.port;
            cardFoot_[page & 3].format("CC PAGE %d", page);
            dl.text(body.x + body.w * 0.5f, body.y + body.h * 0.5f - 10.0f, Align::Centre, TextStyleId::Value, ink,
                    page == 1 ? "CC 1-6" : "CC 7-12");
            dl.text(body.x + body.w * 0.5f, body.y + body.h * 0.5f + 16.0f, Align::Centre, TextStyleId::Caption,
                    p.text3, "MODAL 1:1");
            dl.text(r.x + 12.0f, r.bottom() - 18.0f, Align::Left, TextStyleId::Caption, p.text2,
                    "6 CC CONTROLLERS");
        }
        else if (cd.id == "thruSource")
        {
            const int code = static_cast<int>(std::lround(trackParam(*host_, "track.input", t)));
            char chBuf[24];
            popups::sourceShort(code, chBuf, sizeof chBuf, popups::SourceUse::Thru);
            cardFoot_[0].set(chBuf);
            dl.text(body.x + body.w * 0.5f, body.y + body.h * 0.5f - 8.0f, Align::Centre, TextStyleId::Title, p.text1,
                    cardFoot_[0].view());
            dl.text(body.x + body.w * 0.5f, body.y + body.h * 0.5f + 18.0f, Align::Centre, TextStyleId::Caption,
                    p.text3, "EXTERNAL INPUT MONITOR");
            dl.text(r.x + 12.0f, r.bottom() - 18.0f, Align::Left, TextStyleId::Caption, p.text2, "TAP TO SELECT INPUT");
        }
        else if (cd.id == "plugin")
        {
            const auto* pv = host_->viewAs<popups::PluginSelectView>("plugin.select");
            const std::string_view pname =
                (pv != nullptr && ! pv->currentName.empty()) ? std::string_view(pv->currentName) : "NONE";
            char tBuf[36];
            const auto shown = TrackTile::middleTruncate(pname, body.w - 24.0f, TextStyleId::Title, ctx.measure, tBuf,
                                                         sizeof tBuf);
            dl.text(body.x + body.w * 0.5f, body.y + body.h * 0.5f - 8.0f, Align::Centre, TextStyleId::Title,
                    pv != nullptr && ! pv->currentName.empty() ? p.text1 : p.text3, shown);
            dl.text(body.x + body.w * 0.5f, body.y + body.h * 0.5f + 18.0f, Align::Centre, TextStyleId::Caption,
                    p.text3, "CLAP INSTRUMENT");
            dl.text(r.x + 12.0f, r.bottom() - 18.0f, Align::Left, TextStyleId::Caption, p.text2,
                    hasPluginLoaded() ? "TAP TO OPEN UI" : "TAP TO LOAD PLUGIN");
        }

        if (bypassed)
        {
            const RectF bypBadge {r.right() - 72.0f, r.y + 6.0f, 64.0f, 24.0f};
            dl.fill(bypBadge, p.surface1, rad);
            dl.stroke(bypBadge, p.warn, 1.0f, rad);
            dl.text(bypBadge.x + bypBadge.w * 0.5f, bypBadge.y + bypBadge.h * 0.5f + 1.0f, Align::Centre,
                    TextStyleId::Caption, p.warn, "BYPASS");
        }

        if (state().bypassMode && bypassable)
            ModuleCard::dashedRect(dl, r, p.warn);
        else
            dl.stroke(r, focused ? p.accent : p.borderStrong, focused ? ctx.style.focusOutlineWidth : 1.0f, rad);

        if (focused)
            ModuleCard::cornerTriangle(dl, r, p.accent);
    }

    void drawDeviceChain(DrawList& dl, const UiContext& ctx) const
    {
        const auto& p = ctx.palette;
        const float rad = std::min(ctx.style.cornerRadius, 2.0f);
        const bool focused = (focus_ == kFocusChain);

        dl.fill(kDeviceChainBox, p.surface2, rad);
        dl.fill({kDeviceChainBox.x, kDeviceChainBox.y, kDeviceChainBox.w, 40.0f}, p.surface3, rad);
        draw::hline(dl, kDeviceChainBox.x, kDeviceChainBox.right(), kDeviceChainBox.y + 40.0f, p.border);

        // Resolve device.chain once per frame instead of 12 times across count + draw loops.
        const auto* dc = host_->viewAs<DeviceChainView>("device.chain");
        const DeviceMatrixView* mv = nullptr;
        const FxSlotsView* fxs = nullptr;
        bool mvResolved = false;
        bool fxsResolved = false;
        std::array<SlotInfo, kMaxSlots> slots {};
        int activeCount = 0;
        for (int u = 0; u < kMaxSlots; ++u)
        {
            slots[static_cast<std::size_t>(u)] = readDeviceSlotFrom(u, dc, mv, mvResolved, fxs, fxsResolved);
            if (slots[static_cast<std::size_t>(u)].occupied && ! slots[static_cast<std::size_t>(u)].bypass)
                ++activeCount;
        }
        chainHeader_.format("DEVICE CHAIN  (%d/6)", activeCount);
        dl.text(kDeviceChainBox.x + 12.0f, kDeviceChainBox.y + 20.0f, Align::Left, TextStyleId::Label, p.text1,
                chainHeader_.view());

        dl.fill(kMatrixLinkBtn, p.surface2, rad);
        dl.stroke(kMatrixLinkBtn, p.borderStrong, 1.0f, rad);
        dl.text(kMatrixLinkBtn.x + kMatrixLinkBtn.w * 0.5f, kMatrixLinkBtn.y + kMatrixLinkBtn.h * 0.5f + 1.0f,
                Align::Centre, TextStyleId::Caption, p.accent, "BUSES MATRIX \xE2\x80\xBA");

        for (int u = 0; u < kMaxSlots; ++u)
        {
            const RectF sr = fxSlotRect(u);
            const auto& sl = slots[static_cast<std::size_t>(u)];
            dl.fill(sr, sl.occupied ? p.surface1 : p.bg, rad);
            dl.stroke(sr, sl.occupied ? (sl.bypass ? p.warn : p.borderStrong) : p.border, 1.0f, rad);

            char idxBuf[8];
            std::snprintf(idxBuf, sizeof idxBuf, "FX %d", u + 1);
            dl.text(sr.x + 12.0f, sr.y + 20.0f, Align::Left, TextStyleId::Caption, p.text3, idxBuf);

            if (sl.occupied)
            {
                const RectF byp = fxBypassRect(u);
                dl.fill(byp, sl.bypass ? p.surface2 : p.surface3, rad);
                dl.stroke(byp, sl.bypass ? p.warn : p.accent, 1.0f, rad);
                dl.text(byp.x + byp.w * 0.5f, byp.y + byp.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                        sl.bypass ? p.warn : p.accent, sl.bypass ? "BYP" : "ON");

                char nBuf[28];
                const auto shown = TrackTile::middleTruncate(sl.name, sr.w - 24.0f, TextStyleId::BodyStrong,
                                                             ctx.measure, nBuf, sizeof nBuf);
                dl.text(sr.x + 12.0f, sr.y + 68.0f, Align::Left, TextStyleId::BodyStrong, sl.bypass ? p.text3 : p.text1,
                        shown);
                dl.text(sr.x + 12.0f, sr.bottom() - 16.0f, Align::Left, TextStyleId::Caption, p.text3, "TAP TO EDIT");
            }
            else
            {
                dl.text(sr.x + sr.w * 0.5f, sr.y + sr.h * 0.5f + 6.0f, Align::Centre, TextStyleId::Label, p.text3,
                        "+ ADD FX");
            }
        }

        dl.stroke(kDeviceChainBox, focused ? p.accent : p.borderStrong,
                  focused ? ctx.style.focusOutlineWidth : 1.0f, rad);
        if (focused)
            ModuleCard::cornerTriangle(dl, kDeviceChainBox, p.accent);
    }

    void drawBand2(DrawList& dl, const UiContext& ctx, int t, std::uint32_t colour) const
    {
        const auto& p = ctx.palette;
        const auto& lay = layout();
        const auto lockMask = lockedCards();
        const float arrowCy = kCardY + kCardH * 0.5f;

        for (int i = 0; i < lay.cardCount; ++i)
        {
            drawSignalCard(dl, ctx, i, t, colour, ((lockMask >> i) & 1u) != 0);
            if (i + 1 < lay.cardCount)
            {
                const auto a = cardRect(i);
                const auto b = cardRect(i + 1);
                drawFlowArrow(dl, a.right() + 4.0f, b.x - 4.0f, arrowCy, p.borderStrong);
            }
        }
        if (lay.hasDeviceChain)
        {
            const auto lastCard = cardRect(lay.cardCount - 1);
            drawFlowArrow(dl, lastCard.right() + 4.0f, kDeviceChainBox.x - 4.0f, arrowCy, p.accent);
            drawDeviceChain(dl, ctx);
        }
    }

    void drawBand3(DrawList& dl, const UiContext& ctx, int t, std::uint32_t colour) const
    {
        const auto& p = ctx.palette;
        const float rad = std::min(ctx.style.cornerRadius, 2.0f);
        const auto& lay = layout();
        const auto& st = state();

        // Left block: SEQUENCE · Pxx (16 square step LEDs grouped 4+4+4+4 + passive BAR x/y)
        dl.fill(kSeqBlock, lay.hasSequence ? p.surface2 : p.surface1, rad);
        const bool seqFocus = (focus_ == kFocusSeq);
        dl.stroke(kSeqBlock, seqFocus ? p.accent : p.borderStrong,
                  seqFocus ? ctx.style.focusOutlineWidth : 1.0f, rad);

        const auto& summary = st.tracks[static_cast<std::size_t>((t - 1) & (base::kTracks - 1))];
        const int pat1 = summary.activePattern > 0 ? summary.activePattern : st.pattern;
        const int bars = sequenceBarCount();
        const int bar0 = effectiveBar0();
        seqHeader_.format("SEQUENCE \xC2\xB7 P%02d", pat1);
        dl.text(kSeqBlock.x + 16.0f, kSeqBlock.y + 22.0f, Align::Left, TextStyleId::Label,
                lay.hasSequence ? p.text1 : p.text3, seqHeader_.view());

        barReadout_.format("BAR %d/%d%s", bar0 + 1, bars, st.sequenceFollow ? " \xC2\xB7 FOLLOW" : "");
        dl.text(kSeqBlock.right() - 16.0f, kSeqBlock.y + 22.0f, Align::Right, TextStyleId::Caption,
                st.sequenceFollow ? p.accent : p.text2, barReadout_.view());

        const auto* sv = host_->viewAs<SequenceView>("sequence");
        const int patLen = sv != nullptr ? std::clamp(sv->length, 1, base::kStepsPerPattern) : kStepsPerBar;
        const int playStep1 = (sv != nullptr && st.playing) ? sv->playStep : 0;

        for (int k = 0; k < kStepsPerBar; ++k)
        {
            const RectF sr = seqStepRect(k);
            const int absStep = bar0 * kStepsPerBar + k;
            const bool beyond = absStep >= patLen;
            StepCellView cell {};
            if (sv != nullptr && ! beyond && absStep < base::kStepsPerPattern)
                cell = sv->cells[static_cast<std::size_t>(absStep)];

            if (! lay.hasSequence || beyond)
            {
                dl.fill(sr, p.surface1, rad);
                dl.stroke(sr, p.border, 1.0f, rad);
                continue;
            }

            const std::uint32_t stepCol = cell.locked ? (0xFF000000u | theme::lockedTint(colour)) : colour;
            if (cell.kind == StepKind::Full)
            {
                dl.fill(sr, stepCol, rad);
            }
            else if (cell.kind == StepKind::Half)
            {
                dl.fill(sr, p.surface1, rad);
                dl.fill({sr.x, sr.y + sr.h * 0.5f, sr.w, sr.h * 0.5f}, stepCol, rad);
            }
            else if (cell.kind == StepKind::Param)
            {
                dl.fill(sr, p.surface1, rad);
                dl.stroke(sr, p.mod, 2.0f, rad);
                dl.fill({sr.x + sr.w * 0.5f - 4.0f, sr.y + sr.h * 0.5f - 4.0f, 8.0f, 8.0f}, p.mod, tk::radiusXs);
            }
            else
            {
                dl.fill(sr, (k % 4 == 0) ? p.surface3 : p.surface1, rad);
                dl.stroke(sr, p.border, 1.0f, rad);
            }

            if (playStep1 == absStep + 1)
                dl.stroke(sr, p.playhead, 2.0f, rad);
        }

        // Right block: MOTION (compact: ● REC + N PARAMS + [EDIT])
        dl.fill(kMotionBlock, lay.hasSequence ? p.surface2 : p.surface1, rad);
        const bool motFocus = (focus_ == kFocusMotion);
        dl.stroke(kMotionBlock, motFocus ? p.accent : p.borderStrong,
                  motFocus ? ctx.style.focusOutlineWidth : 1.0f, rad);

        dl.text(kMotionBlock.x + 16.0f, kMotionBlock.y + 22.0f, Align::Left, TextStyleId::Label,
                lay.hasSequence ? p.text1 : p.text3, "MOTION");

        const auto* mv = host_->viewAs<MotionView>("motion");
        const int laneCount = mv != nullptr ? static_cast<int>(std::popcount(mv->lanes)) : 0;
        motionCount_.format("%d PARAM%s", laneCount, laneCount == 1 ? "" : "S");
        dl.text(kMotionBlock.right() - 16.0f, kMotionBlock.y + 22.0f, Align::Right, TextStyleId::Caption,
                laneCount > 0 ? p.mod : p.text3, motionCount_.view());

        // ● REC toggle
        const bool recOn = lay.hasSequence && trackFlag(*host_, "track.motionRec", t);
        dl.fill(kMotionRecBtn, recOn ? theme::withOpacity(p.rec, 0.22f) : p.surface1, rad);
        dl.stroke(kMotionRecBtn, recOn ? p.rec : p.borderStrong, recOn ? 2.0f : 1.0f, rad);
        dl.fill({kMotionRecBtn.x + 20.0f, kMotionRecBtn.y + 15.0f, 10.0f, 10.0f},
                recOn ? p.rec : (lay.hasSequence ? p.text3 : p.border), tk::radiusS);
        dl.text(kMotionRecBtn.x + 40.0f, kMotionRecBtn.y + kMotionRecBtn.h * 0.5f + 1.0f, Align::Left,
                TextStyleId::Label, recOn ? p.rec : (lay.hasSequence ? p.text1 : p.text3), "REC");

        // [EDIT] button -> opens track.motion
        dl.fill(kMotionEditBtn, lay.hasSequence ? p.surface3 : p.surface1, rad);
        dl.stroke(kMotionEditBtn, lay.hasSequence ? p.borderStrong : p.border, 1.0f, rad);
        dl.text(kMotionEditBtn.x + kMotionEditBtn.w * 0.5f, kMotionEditBtn.y + kMotionEditBtn.h * 0.5f + 1.0f,
                Align::Centre, TextStyleId::Label, lay.hasSequence ? p.text1 : p.text3, "EDIT \xE2\x80\xBA");
    }

    ScreenHost* host_;
    PluginKnobs knobs_;
    mutable int mode_ = 0;
    mutable int focus_ = kFocusAct0;
    mutable int boundFocus_ = -2;
    mutable std::uint32_t boundFx_ = 0;
    mutable const StripSpec* boundPlugin_ = nullptr;
    mutable const StripSpec* boundStrip_ = nullptr;
    mutable std::uint32_t pluginChanges_ = 0;
    mutable std::array<StripSpec, 2> fxStrips_ {};
    mutable int fxStripIndex_ = 0;

    mutable FixedText<8> chipNum_;
    mutable FixedText<24> rackPatText_;
    mutable FixedText<32> chainHeader_;
    mutable FixedText<24> seqHeader_;
    mutable FixedText<28> barReadout_;
    mutable FixedText<20> motionCount_;
    mutable std::array<FixedText<24>, 4> actVal_ {};
    mutable std::array<FixedText<28>, 4> cardFoot_ {};
};

std::unique_ptr<Widget> makeTrackMenu(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<TrackPanel>(a);
}
} // namespace

void registerTrackMenu(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("TrackPanel", &makeTrackMenu);
    screens.add(ScreenSpec {.id = "track.menu",
                            .title = "TRACK MENU",
                            .parent = "home",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackTypeBypass,
                            .rail = {},
                            .bodyComponent = "TrackPanel",
                            .strip = {"BROWSE", {}}});
}
} // namespace gui::screens
