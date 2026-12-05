// TRACK MENU (07-ui-design/screens/track-menu.md; UI-220…225, UI-258/259, UID-650…666; v1 ui/screens/trackmenu).
// Template full, context bar TRACK TYPE + BYPASS. The TrackPanel: identity block (chip, type / stretch / loop badges,
// name — the HOME tile header; at its right end the small MUTE button toggling track.muteMode between SOUND = STOP
// SOUND and STEPS = STOP STEPS), four header action slots, six fixed ModuleCard slots per track type with connectors
// only between chain neighbours, the wide SEQUENCE card and under it the MOTION bar (a tap opens the MOTION page).
//   - First tap / rotary focus binds the strip to the focused item (UI-223, UID-155), the second tap or a push opens
//     it; BACK from a module page returns with the focus on that module (UI-009).
//   - Opened: focus on BROWSE (SAMPLE, UI-222), SAMPLING/EDIT (THRU), SELECT CH (MIDI / AS-1), SELECT PLUGIN (PLUGIN,
//     freesp16 PR #16: the PLUGIN card names the track's CLAP instrument, view plugin.select; SELECT PLUGIN opens the
//     list, OPEN UI and the card the PLUGIN page — the list while the track holds no plug-in; the card and OPEN UI
//     bind the encoders to the plug-in's parameters, gui/screens/plugin/PluginKnobs.h; PRESETS, left of SELECT
//     PLUGIN, opens the plug-in's presets, gui/screens/plugin/PluginPresets.h).
//   - THRU's SOURCE names the side (INT / USB tag), the device (LINE IN or the USB interface's name) and the channel;
//     knob 1 steps it, a tap or push opens THRU SOURCE (gui/popups/SourcePopup.cpp: device, then channel).
//   - While a step is held, cards whose strip holds a lock on that step get the mod corner badge (UID-658).
//   - BYPASS mode (UI-221, UiState::bypassMode): bypassable cards show the dashed warn outline and a tap or push
//     toggles their bypass (the PLUGIN card: plugin.bypass); with BYPASS off a bypassed card focuses but does not open
//     (the manual, p.36).
// v2: the FX slots, the sample overview and the recorded motion come through views (fx.slots, samples, motion), FX
// bypass through the fx.toggleBypass command; the popups (track.type, the MIDI pickers) are opened by id.
#include "gui/screens/effects/FxView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/playback/SampleView.h"

#include "gui/popups/InputSourcesView.h"
#include "gui/popups/PluginSelectView.h"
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
#include "gui/widgets/Button.h"
#include "gui/widgets/EffectIcon.h"
#include "gui/widgets/ModuleCard.h"
#include "gui/widgets/Toggle.h"
#include "gui/widgets/TrackTile.h"

#include "params/Display.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
namespace env = ::params::display::ampenv;
using Kind = hal::ControlEvent::Kind;
using Thumb = ModuleCardModel::Thumb;
constexpr int kCards = base::kKnobs; // the six module slots (one per knob column)

constexpr float kActionX[] = {584, 752, 920, 1088};
// SEQUENCE and MOTION sit on the panel's bottom (16 below MOTION, 8 between them): y 472 and 568.
constexpr RectF kSequence {48, ModuleCard::kSequenceY, 1184, 88}, kMotion {48, L::contentBottom - 64, 1184, 48};
constexpr RectF kTrackShiftBar {32.0f, 560.0f, 1216.0f, 64.0f};
constexpr RectF trackShiftActionRect(int slot) noexcept
{
    return {48.0f + 400.0f * static_cast<float>(slot), 568.0f, 384.0f, 48.0f};
}
static_assert(L::onGrid(kTrackShiftBar));
static_assert(L::onGrid(trackShiftActionRect(0)));
static_assert(L::onGrid(trackShiftActionRect(2)));
static_assert(L::insideTemplate(BodyTemplate::Full, kTrackShiftBar));
constexpr RectF kMuteMode {456, 170, 112, 28}; // the identity row's MUTE MODE button (≥ 44 lpx hit, kMuteModeHit)
constexpr RectF kMuteModeHit {448, 160, 128, 48};
constexpr RectF kDeviceStripRect {648, ModuleCard::kY, 584, ModuleCard::kH}; // reclaimed FX1/FX2/MIXER middle row
constexpr RectF deviceChipRect(int i) noexcept
{
    return {660.0f + 92.0f * static_cast<float>(i), 324.0f, 84.0f, 104.0f};
}
constexpr RectF deviceBypassHitRect(int i) noexcept
{
    const auto r = deviceChipRect(i);
    return {r.x + r.w - 36.0f, r.y + 4.0f, 32.0f, 32.0f};
}
constexpr RectF actionRect(int slot) noexcept
{
    return {kActionX[slot], 168, 160, 72};
}

// --- strips bound on focus (track-menu.md "Knob strip") ---
constexpr StripSpec kPlaybackStrip {"PLAYBACK",
                                    {"playback.pitch", "playback.start", "playback.loopStart", "playback.length",
                                     "playback.loop", "track.triggerMode"}};
constexpr StripSpec kAmpStrip {"AMP ENVELOPE",
                               {"env.velocity", "env.attack", "env.hold", "env.release", "track.triggerMode", ""}};
constexpr StripSpec kLfoStrip {"LFO", {"lfo.speed", "lfo.depth", "lfo.phase", "", "", ""}}, kSeqStrip {"SEQUENCE", {}},
    kNoteStrip {"NOTE", {}}, kCc1Strip {"CC1", {}}, kCc2Strip {"CC2", {}};
constexpr StripSpec kBrowseStrip {"BROWSE", {}}, kLiveStrip {"LIVE SAMPLING", {}}, kEditStrip {"SAMPLING/EDIT", {}},
    kSelectChStrip {"SELECT CH", {}}, kAs1BankStrip {"BANK SELECT", {}}, kAs1ProgStrip {"PROG CHANGE", {}},
    // The MIDI track's BANK SELECT / PROG CHANGE values (midi.*)
    kBankStrip {"BANK SELECT", {"midi.bankMsb", "midi.bankLsb", "", "", "", ""}},
    kProgStrip {"PROG CHANGE", {"midi.program", "", "", "", "", ""}},
    kScaleStrip {"SET SCALE", {"midi.scale.area", "", "midi.scale.root", "", "", ""}},
    // v1's mixer.softLimiter was the project's bSoftLimitter: v2's project.softLimiter.
    kLimiterStrip {"SOFT LIMITER", {"project.softLimiter", "", "", "", "", ""}},
    kMotionRecStrip {"MOTION RECORD", {"track.motionRec", "", "", "", "", ""}}, kMotionStrip {"MOTION", {}},
    // The plug-in's encoders' page (PluginKnobs::strip, bound in its place).
    kPluginStrip {"PLUGIN", {}}, kSelectPluginStrip {"SELECT PLUGIN", {}}, kPresetsStrip {"PRESETS", {}},
    kMuteModeStrip {"MUTE MODE", {"track.muteMode", "", "", "", "", ""}},
    // THRU SOURCE: LINE IN (stereo, L, R, L+R) or a USB interface's pair / channel.
    kSourceStrip {"SOURCE", {"track.input", "", "", "", "", ""}};

// --- the six slots and four header actions per track type (track-menu.md "The six slots per track type") ---
struct Card
{
    std::string_view id, title;
    Thumb thumb;
    std::string_view opens;
    const StripSpec* strip;
    bool disabled = false;
    int port = 0;
};
struct Action
{
    enum class Kind : std::uint8_t
    {
        None,
        Button,
        Value,
        Toggle
    } kind = Kind::None;
    std::string_view label {}, opens {}, value {};
    const StripSpec* strip = nullptr;
    std::string_view binds {};
};
struct Chain
{
    std::array<Card, kCards> cards;
    std::uint8_t links; // bit n = connector after slot n
    bool sequence;
    std::array<Action, 4> actions;
    int openFocus; // item focused when the screen opens: action slot
};
using AK = Action::Kind;
constexpr Card kNoCard {};
constexpr Card kPlayback {"playback", "PLAYBACK", Thumb::Wave, "track.playback", &kPlaybackStrip};
constexpr Card kAmp {"ampEnvelope", "AMP ENVELOPE", Thumb::Envelope, "track.ampEnvelope", &kAmpStrip};
constexpr Card kLfo {"lfo", "LFO", Thumb::Lfo, "track.lfo", &kLfoStrip};
constexpr Card kNote {"note", "NOTE", Thumb::Keys, "track.note", &kNoteStrip};
constexpr Card kCc1 {"cc1", "CC1", Thumb::Port, "track.cc1", &kCc1Strip, false, 1};
constexpr Card kCc2 {"cc2", "CC2", Thumb::Port, "track.cc2", &kCc2Strip, false, 2};
constexpr Card kPlugin {"plugin", "PLUGIN : NONE", Thumb::Keys, "track.plugin", &kPluginStrip};

// By v1's track mode (TrackInfo trackMode: Sample 0, Midi 1, Thru 2, Instrument 3, Plugin 4).
constexpr int kModes = 5;
constexpr Chain kChains[kModes] = {
    // Sample (non-FX cards on left + Live Device Chain Preview Strip on right)
    {{kPlayback, kAmp, kLfo, kNoCard, kNoCard, kNoCard},
     0b0011,
     true,
     {Action {AK::Toggle, "MOTION RECORD", {}, {}, &kMotionRecStrip, "track.motionRec"},
      Action {AK::Button, "LIVE SAMPLING", "sampling.live", {}, &kLiveStrip},
      Action {AK::Button, "BROWSE", "track.browse", {}, &kBrowseStrip},
      Action {AK::Button, "SAMPLING/EDIT", "sampling.edit", {}, &kEditStrip}},
     2},
    // Midi
    {{kNote, kCc1, kCc2, kLfo, kNoCard, kNoCard},
     0b0011,
     true,
     {Action {AK::Button, "SELECT CH", "track.midiChannel", {}, &kSelectChStrip},
      Action {AK::Value, "BANK SELECT", "midi.bankSelect", "M000 L000", &kBankStrip},
      Action {AK::Value, "PROG CHANGE", "midi.progChange", "000", &kProgStrip},
      Action {AK::Button, "SET SCALE", "track.setScaleMidi", {}, &kScaleStrip}},
     0},
    // Thru
    {{kLfo, kNoCard, kNoCard, kNoCard, kNoCard, kNoCard},
     0,
     false,
     {Action {AK::Value, "SOURCE", popups::kSourcePopup, "LINE IN", &kSourceStrip, "track.input"}, Action {},
      Action {AK::Toggle, "SOFT LIMITER", {}, {}, &kLimiterStrip, "project.softLimiter"},
      Action {AK::Button, "SAMPLING/EDIT", "sampling.edit", {}, &kEditStrip}},
     3},
    // Instrument (AS-1 profile, MID-060)
    {{kNote, kCc1, kCc2, kLfo, kNoCard, kNoCard},
     0b0011,
     true,
     {Action {AK::Button, "SELECT CH", "track.midiChannel", {}, &kSelectChStrip},
      Action {AK::Value, "BANK SELECT", "as1.bankSelect", "U1", &kAs1BankStrip},
      Action {AK::Value, "PROG CHANGE", "as1.progChange", "P01", &kAs1ProgStrip},
      Action {AK::Button, "SET SCALE", "track.setScaleMidi", {}, &kScaleStrip}},
     0},
    // Plugin (a CLAP instrument): its sound runs through the Live Device Chain Preview Strip.
    {{kPlugin, kLfo, kNoCard, kNoCard, kNoCard, kNoCard},
     0b0001,
     true,
     {Action {AK::Toggle, "MOTION RECORD", {}, {}, &kMotionRecStrip, "track.motionRec"},
      Action {AK::Button, "PRESETS", "plugin.presets", {}, &kPresetsStrip},
      Action {AK::Button, "SELECT PLUGIN", "plugin.select", {}, &kSelectPluginStrip},
      Action {AK::Button, "OPEN UI", "track.plugin", {}, &kPluginStrip}},
     2},
};
constexpr std::string_view kTypeBadges[kModes] = {"SMPL", "MIDI", "THRU", "AS-1", "PLUG"};
constexpr int modeIndex(int mode) noexcept
{
    return mode >= 0 && mode < kModes ? mode : 0;
}

// The TORAIZ AS-1's preset names (v1 core/util/midi/As1Program.h, UNVERIFIED there): banks U1–U5, F1–F5 at MSB 0,
// LSB 0–9; programs P01–P99 = Program Change 0–98.
constexpr std::string_view kAs1Banks[] = {"U1", "U2", "U3", "U4", "U5", "F1", "F2", "F3", "F4", "F5"};
constexpr int kAs1Programs = 99;

// Focus items: 0–3 header actions, 4–9 cards, 10 SEQUENCE, 11 MOTION, 12 the MUTE MODE button. The rotary visits them
// in screen order: the MUTE button (left of the header actions) first.
constexpr int kCard0 = 4, kSeqItem = 10, kMotionItem = 11, kMuteItem = 12, kLastItem = kMuteItem;
constexpr int kFocusOrder[] = {kMuteItem, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, kSeqItem, kMotionItem};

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
            focus_ = sameReturn && s_returnFocus >= 0 && focusable(s_returnFocus) ? s_returnFocus : chain().openFocus;
            s_returnFocus = -1;
            s_returnHost = nullptr;
            s_returnTrack = -1;
            s_returnMode = -1;
            boundFocus_ = -2;
        }
    }
    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        auto& h = *host_;
        const auto& p = ctx.palette;
        const int t = h.state().selectedTrack;
        const int mode = trackMode(h, t);
        if (mode != mode_)
        {
            mode_ = mode;
            focus_ = chain().openFocus;
        }
        if (const auto* v = mode_ == kPluginMode ? h.viewAs<PluginPageView>("plugin.page") : nullptr)
            pluginChanges_ = v->changes; // drawn with these values (the strip too, whatever holds the focus)
        bindFocused();
        const auto colour = theme::trackColour(padColour(h, t));
        dl.fill({16, L::contentTop, 1248, L::contentH}, p.surface1, tk::radiusM);
        dl.stroke({16, L::contentTop, 1248, L::contentH}, colour, tk::borderTrackFrame, tk::radiusM);
        draw::hline(dl, 32, 1248, 256, p.border);
        identity(dl, ctx, t, colour);
        const auto& c = chain();
        for (int s = 0; s < 4; ++s)
            action(dl, ctx, s, c.actions[static_cast<std::size_t>(s)], focus_ == s);
        const auto lockMask = lockedCards();
        const int cardLimit = hasDeviceStrip() ? 3 : kCards;
        for (int s = 0; s < cardLimit; ++s)
            ModuleCard::draw(dl, ctx, card(s, colour, lockMask));
        for (int s = 0; s < cardLimit - 1; ++s)
            if (c.links & (1u << s))
                ModuleCard::connector(dl, ctx, s);
        if (hasDeviceStrip())
            drawDeviceStrip(dl, ctx, colour);
        sequence(dl, ctx, c.sequence);
        motionBar(dl, ctx, c.sequence, colour);
        if (h.state().shift)
        {
            dl.fill(kTrackShiftBar, p.surface1, tk::radiusM);
            dl.stroke(kTrackShiftBar, p.accent, 1.5f, tk::radiusM);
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
        if (host_->feeds().position(st.selectedTrack) >= 0 || st.selected().loading >= 0 || st.stepHeld > 0)
            return true;
        const auto* v = mode_ == kPluginMode ? host_->viewAs<PluginPageView>("plugin.page") : nullptr;
        return v != nullptr && v->changes != pluginChanges_; // the plug-in's values on the strip
    }

    // --- StripOwner: the plug-in's encoders while the PLUGIN card or OPEN UI holds the focus ------------------------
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
        if (hasDeviceStrip() && contains(kDeviceStripRect, x, y))
        {
            std::array<DeviceChip, kCards> chips {};
            const int count = buildDeviceChips(chips);
            for (int i = 0; i < count; ++i)
            {
                const auto& ch = chips[static_cast<std::size_t>(i)];
                if (ch.occupied && contains(deviceBypassHitRect(i), x, y))
                {
                    host_->command({"fx.toggleBypass", ch.slotIndex, state().activeScene(), state().selectedTrack - 1});
                    focus_ = kCard0 + 3;
                    return true;
                }
                if (contains(deviceChipRect(i), x, y))
                {
                    if (! ch.addChip && state().bypassMode)
                    {
                        host_->command({"fx.toggleBypass", ch.slotIndex, state().activeScene(), state().selectedTrack - 1});
                        return true;
                    }
                    const auto target =
                        ch.slotIndex == 0 ? std::string_view("track.fx1") : std::string_view("track.fx2");
                    if (host_->open(target))
                        rememberReturnFocus(kCard0 + 3);
                    return true;
                }
            }
            focus_ = kCard0 + 3;
            return true;
        }
        for (int i = 0; i <= kLastItem; ++i)
            if (focusable(i) && contains(itemRect(i), x, y))
            {
                const bool card = i >= kCard0 && i != kMotionItem; // the MOTION bar opens on the first tap
                if (toggleBypass(i))
                    return true;         // BYPASS mode: the tap toggles the module's bypass (UI-221)
                if (card && focus_ != i) // first tap focuses and binds the strip (UI-223)
                    focus_ = i;
                else
                    activate(i); // buttons act on the first tap, cards on the second (UID-155)
                return true;
            }
        return contains(bounds(), x, y);
    }

private:
    static inline int s_returnFocus = -1; // rt-ok: message thread; the module page opened last (BACK lands on it)
    static inline const ScreenHost* s_returnHost = nullptr; // rt-ok: message thread
    static inline int s_returnTrack = -1;                   // rt-ok: message thread
    static inline int s_returnMode = -1;                    // rt-ok: message thread
    static constexpr int kPluginMode = 4; // TrackInfo trackMode: PLUGIN

    void rememberReturnFocus(int item) const noexcept
    {
        s_returnFocus = item;
        s_returnHost = host_;
        s_returnTrack = host_ != nullptr ? host_->state().selectedTrack : -1;
        s_returnMode = mode_;
    }

    std::string_view boundKey(int column0) const noexcept
    {
        return boundStrip_ != nullptr && column0 >= 0 && column0 < base::kKnobs
                   ? boundStrip_->columns[static_cast<std::size_t>(column0)]
                   : std::string_view {};
    }

    const Chain& chain() const noexcept { return kChains[modeIndex(mode_)]; }
    UiState& state() const noexcept { return host_->state(); }
    bool hasDeviceStrip() const noexcept { return mode_ == 0 || mode_ == 2 || mode_ == 4; }
    RectF itemRect(int i) const noexcept
    {
        if (i == kCard0 + 3 && hasDeviceStrip())
            return kDeviceStripRect;
        return i < kCard0          ? actionRect(i)
               : i == kSeqItem    ? kSequence
               : i == kMotionItem ? kMotion
               : i == kMuteItem   ? kMuteModeHit
                                  : ModuleCard::rect(i - kCard0);
    }
    bool focusable(int i) const noexcept
    {
        const auto& c = chain();
        if (i < 0 || i > kLastItem)
            return false;
        if (i == kMuteItem)
            return true;
        if (i < kCard0)
            return c.actions[static_cast<std::size_t>(i)].kind != AK::None;
        if (i == kSeqItem || i == kMotionItem)
            return c.sequence;
        if (i == kCard0 + 3 && hasDeviceStrip())
            return true;
        if (hasDeviceStrip() && i >= kCard0 + 3)
            return false;
        const auto& cd = c.cards[static_cast<std::size_t>(i - kCard0)];
        return ! cd.id.empty() && ! cd.disabled;
    }
    void moveFocus(int d)
    {
        constexpr int n = static_cast<int>(std::size(kFocusOrder));
        int at = 0; // focus_'s place in kFocusOrder
        while (at < n && kFocusOrder[at] != focus_)
            ++at;
        if (at == n)
            at = 0;
        for (int k = 0; k < std::abs(d); ++k)
        {
            int next = at;
            do
                next += d > 0 ? 1 : -1;
            while (next >= 0 && next < n && ! focusable(kFocusOrder[next]));
            if (next < 0 || next >= n)
                break;
            at = next;
        }
        focus_ = kFocusOrder[at];
    }

    static bool isFx(std::string_view id) noexcept { return id == "fx1" || id == "fx2"; }
    static FxSlot fxSlot(std::string_view id) noexcept { return id == "fx1" ? FxSlot::Fx1 : FxSlot::Fx2; }
    const FxSlotView& fxView(FxSlot s) const noexcept { return fxSlotOf(host_->viewAs<FxSlotsView>("fx.slots"), s); }

    const StripSpec* stripOf(int i) const
    {
        const auto& c = chain();
        if (i < 0)
            return nullptr;
        if (i < kCard0)
        {
            const auto* s = c.actions[static_cast<std::size_t>(i)].strip;
            return s == &kPluginStrip ? knobs_.strip() : s;
        }
        if (i == kSeqItem)
            return &kSeqStrip;
        if (i == kMotionItem)
            return &kMotionStrip;
        if (i == kMuteItem)
            return &kMuteModeStrip;
        if (i == kCard0 + 3 && hasDeviceStrip())
            return fxStrip(FxSlot::Fx1);
        const auto& cd = c.cards[static_cast<std::size_t>(i - kCard0)];
        if (isFx(cd.id))
            return fxStrip(fxSlot(cd.id));
        return cd.strip == &kPluginStrip ? knobs_.strip() : cd.strip;
    }
    // A FX card's strip is the slot's effect's six knobs (as on the FX page, UID-125: the synced forms while SYNC is
    // on), double-buffered so a rebind is a new source for the shell.
    const StripSpec* fxStrip(FxSlot slot) const
    {
        const auto& v = fxView(slot);
        fxStripIndex_ ^= 1;
        auto& strip = fxStrips_[static_cast<std::size_t>(fxStripIndex_)];
        strip = {fxTab(slot), {}, 0};
        if (! fxIsNone(v.effect))
            strip.columns = v.columns;
        return &strip;
    }
    // A FX card follows its slot: a new effect or a SYNC change rebinds the strip while the card stays focused.
    std::uint32_t fxKey() const noexcept
    {
        const bool onStrip = focus_ == kCard0 + 3 && hasDeviceStrip();
        if (! onStrip &&
            (focus_ < kCard0 || focus_ >= kSeqItem || ! isFx(chain().cards[static_cast<std::size_t>(focus_ - kCard0)].id)))
            return 0;
        const auto* v = host_->viewAs<FxSlotsView>("fx.slots");
        return v == nullptr ? 0 : v->changes + 1;
    }
    // The plug-in's strip follows its page: a new page is a new strip object (PluginKnobs::strip).
    bool pluginFocused() const noexcept
    {
        if (focus_ < 0 || focus_ >= kSeqItem)
            return false;
        const auto& c = chain();
        return focus_ < kCard0 ? c.actions[static_cast<std::size_t>(focus_)].strip == &kPluginStrip
                               : c.cards[static_cast<std::size_t>(focus_ - kCard0)].strip == &kPluginStrip;
    }
    void bindFocused() const
    {
        const auto key = fxKey();
        const StripSpec* plugin = pluginFocused() ? knobs_.strip() : nullptr;
        if (focus_ == boundFocus_ && key == boundFx_ && plugin == boundPlugin_)
            return;
        boundFocus_ = focus_;
        boundFx_ = key;
        boundPlugin_ = plugin;
        boundStrip_ = plugin != nullptr ? plugin : stripOf(focus_);
        host_->bindStrip(boundStrip_);
    }
    // UI-221: the bypass of a card (a parameter or an FX slot); empty = not bypassable. A MIDI / AS-1 track bypasses
    // CC1, CC2 and LFO alone (the manual's BYPASS button, p.36): NOTE is not a bypassable module.
    std::string_view bypassId(int i) const noexcept
    {
        if (i < kCard0 || i >= kSeqItem)
            return {};
        const auto id = chain().cards[static_cast<std::size_t>(i - kCard0)].id;
        if (id == "playback")
            return "playback.bypass";
        if (id == "ampEnvelope")
            return "env.bypass";
        if (isFx(id))
            return id;
        if (id == "plugin")
            return "plugin.bypass";
        if (id == "lfo")
            return "lfo.bypass";
        if (id == "cc1")
            return "midi.cc1Bypass";
        if (id == "cc2")
            return "midi.cc2Bypass";
        return {};
    }
    bool bypassedCard(int i) const
    {
        const auto id = bypassId(i);
        if (isFx(id))
            return fxView(fxSlot(id)).bypass;
        return ! id.empty() && trackFlag(*host_, id, state().selectedTrack);
    }
    bool bypassable(int i) const
    {
        const auto id = bypassId(i);
        return isFx(id) || (! id.empty() && host_->values().spec(id) != nullptr);
    }
    bool toggleBypass(int i)
    {
        if (! state().bypassMode || ! bypassable(i))
            return false;
        const auto id = bypassId(i);
        if (isFx(id))
            host_->command({"fx.toggleBypass", static_cast<int>(fxSlot(id)), state().activeScene(),
                            state().selectedTrack - 1});
        else
            setTrackParam(*host_, id, state().selectedTrack, bypassedCard(i) ? 0.0f : 1.0f);
        return true;
    }

    void activate(int i)
    {
        if (! focusable(i))
            return;
        if (toggleBypass(i))
            return; // BYPASS mode: the push toggles the module's bypass (UI-221)
        focus_ = i;
        const auto& c = chain();
        const int t = state().selectedTrack;
        if (i == kMuteItem) // MUTE MODE: STOP SOUND ↔ STOP STEPS
        {
            setTrackParam(*host_, "track.muteMode", t, trackFlag(*host_, "track.muteMode", t) ? 0.0f : 1.0f);
            return;
        }
        if (i < kCard0)
        {
            const auto& a = c.actions[static_cast<std::size_t>(i)];
            if (a.kind == AK::Toggle && ! a.binds.empty())
                setTrackParam(*host_, a.binds, t, trackFlag(*host_, a.binds, t) ? 0.0f : 1.0f);
            else if (a.opens == "track.plugin" && ! holdsPlugin())
                host_->open("plugin.select"); // OPEN UI without a plug-in: the list
            else if (! a.opens.empty())
                host_->open(a.opens);
            return;
        }
        if (i == kCard0 + 3 && hasDeviceStrip())
        {
            if (host_->open("track.fx1"))
                rememberReturnFocus(i);
            return;
        }
        if (bypassedCard(i))
            return; // BYPASS OFF: a bypassed module's setting screen does not open (the manual's BYPASS button, p.36)
        auto opens = i == kSeqItem      ? std::string_view("track.sequence")
                     : i == kMotionItem ? std::string_view("track.motion")
                                        : c.cards[static_cast<std::size_t>(i - kCard0)].opens;
        if (opens == "track.plugin" && ! holdsPlugin())
            opens = "plugin.select"; // nothing to show yet: the list
        if (! opens.empty() && host_->open(opens))
            rememberReturnFocus(i); // BACK returns with the focus on this module
    }

    // The selected track holds a plug-in in this scene (installed or not).
    bool holdsPlugin() const
    {
        const auto* v = host_->viewAs<popups::PluginSelectView>("plugin.select");
        return v != nullptr && ! v->currentName.empty();
    }

    std::uint8_t lockedCards() const
    {
        const auto& st = state();
        if (st.stepHeld <= 0)
            return 0;
        std::uint8_t mask = 0;
        const auto& c = chain();
        for (int s = 0; s < kCards; ++s)
        {
            const auto& cd = c.cards[static_cast<std::size_t>(s)];
            const auto* strip = isFx(cd.id) ? nullptr : cd.strip;
            if (strip == nullptr)
                continue;
            for (const auto key : strip->columns)
                if (const auto* spec = key.empty() ? nullptr : host_->values().spec(key))
                {
                    float v = 0;
                    if (spec->lockable && host_->values().lockOf(key, st.trackScope(), st.heldPatternStep(), v))
                        mask |= static_cast<std::uint8_t>(1u << s);
                }
        }
        return mask;
    }

    struct DeviceChip
    {
        int slotIndex = 0;
        bool occupied = false;
        bool addChip = false;
        bool bypass = false;
        std::string_view name {};
        std::string_view icon {};
    };

    int buildDeviceChips(std::array<DeviceChip, kCards>& out, int* occupiedCountOut = nullptr) const noexcept
    {
        int count = 0;
        int occupied = 0;
        bool fx1Used = false, fx2Used = false;
        const auto* v = host_ != nullptr ? host_->viewAs<FxSlotsView>("fx.slots") : nullptr;
        constexpr FxSlot kInsertSlots[] = {FxSlot::Fx1, FxSlot::Fx2};
        for (int s = 0; s < base::kInsertsPerTrack && count < kCards; ++s)
        {
            const auto& sv = fxSlotOf(v, kInsertSlots[s]);
            if (! fxIsNone(sv.effect))
            {
                if (s == 0)
                    fx1Used = true;
                else
                    fx2Used = true;
                out[static_cast<std::size_t>(count++)] = {
                    s, true, false, sv.bypass, sv.name.empty() ? sv.effect : sv.name, sv.icon.empty() ? sv.effect : sv.icon};
                ++occupied;
            }
        }
        if (count < kCards)
        {
            const int nextSlot = ! fx1Used ? 0 : (! fx2Used ? 1 : 1);
            out[static_cast<std::size_t>(count++)] = {nextSlot, false, true, false, "ADD", {}};
        }
        if (occupiedCountOut != nullptr)
            *occupiedCountOut = occupied;
        return count;
    }

    void drawDeviceStrip(DrawList& dl, const UiContext& ctx, std::uint32_t colour) const
    {
        const auto& p = ctx.palette;
        const auto& r = kDeviceStripRect;
        dl.fill(r, p.surface2, tk::radiusM);
        std::array<DeviceChip, kCards> chips {};
        int occupied = 0;
        const int count = buildDeviceChips(chips, &occupied);

        dl.text(r.x + 16, r.y + 18, Align::Left, TextStyleId::Label, p.text1, "DEVICE CHAIN");
        char cntBuf[24];
        std::snprintf(cntBuf, sizeof cntBuf, "%d / %d", occupied, kCards);
        dl.text(r.right() - 16, r.y + 18, Align::Right, TextStyleId::Caption, p.text2, cntBuf);

        for (int i = 0; i < count; ++i)
        {
            const auto& ch = chips[static_cast<std::size_t>(i)];
            const auto cr = deviceChipRect(i);
            if (ch.addChip)
            {
                ModuleCard::dashedRect(dl, cr, p.borderStrong);
                dl.text(cr.x + cr.w / 2, cr.y + 44, Align::Centre, TextStyleId::Title, p.accent, "+");
                dl.text(cr.x + cr.w / 2, cr.y + 80, Align::Centre, TextStyleId::Caption, p.text2, "ADD");
                continue;
            }
            dl.fill(cr, ch.bypass ? theme::withOpacity(p.surface1, 0.7f) : p.surface1, tk::radiusS);
            dl.stroke(cr, ch.bypass ? p.warn : colour, 1.0f, tk::radiusS);
            if (ch.bypass)
                dl.fill({cr.x + 8, cr.y, cr.w - 16, 2}, p.warn, 1);

            char slotBuf[24];
            std::snprintf(slotBuf, sizeof slotBuf, "%d", ch.slotIndex + 1);
            dl.text(cr.x + 10, cr.y + 14, Align::Left, TextStyleId::Caption, p.text2, slotBuf);
            dl.fill({cr.x + cr.w - 20, cr.y + 8, 12, 12}, ch.bypass ? p.warn : p.accent, 6.0f);

            EffectIcon::draw(dl, iconIdFor(ch.icon), cr.x + (cr.w - 24.0f) / 2.0f, cr.y + 32.0f, 24.0f,
                             ch.bypass ? p.text3 : p.text1);
            char nameBuf[24];
            const auto label = TrackTile::middleTruncate(ch.name, cr.w - 10, TextStyleId::Caption, ctx.measure, nameBuf,
                                                         sizeof nameBuf);
            dl.text(cr.x + cr.w / 2, cr.y + 82, Align::Centre, TextStyleId::Caption, ch.bypass ? p.text3 : p.text1,
                    label);
        }
        if (focus_ == kCard0 + 3)
        {
            draw::focusRing(dl, p, r, tk::radiusM);
            ModuleCard::cornerTriangle(dl, r, p.accent);
        }
    }

    ModuleCardModel card(int s, std::uint32_t colour, std::uint8_t lockMask) const
    {
        const auto& cd = chain().cards[static_cast<std::size_t>(s)];
        ModuleCardModel m;
        m.slot = s;
        m.colour = colour;
        if (cd.id.empty())
        {
            m.state = ModuleCardModel::State::Empty;
            return m;
        }
        m.title = cd.title;
        const auto& st = state();
        if (isFx(cd.id)) // "FX1 : DELAY" — the effect the slot holds (hardware feedback)
        {
            const auto slot = fxSlot(cd.id);
            const auto& v = fxView(slot);
            const bool none = fxIsNone(v.effect);
            auto& buf = fxTitle_[slot == FxSlot::Fx1 ? 0 : 1];
            const auto name = none ? std::string_view("NONE") : (v.name.empty() ? v.effect : v.name);
            std::snprintf(buf.data(), buf.size(), "%.*s : %.*s", static_cast<int>(fxTab(slot).size()),
                          fxTab(slot).data(), static_cast<int>(name.size()), name.data());
            m.title = buf.data();
            m.effect = none ? std::string_view {} : (v.icon.empty() ? v.effect : v.icon);
        }
        else if (cd.id == "plugin") // "PLUGIN : <name>" — the track's instrument in this scene
        {
            const auto* v = host_->viewAs<popups::PluginSelectView>("plugin.select");
            const auto name = v == nullptr || v->currentName.empty() ? std::string_view("NONE") : v->currentName;
            std::snprintf(pluginTitle_.data(), pluginTitle_.size(), "PLUGIN : %.*s", static_cast<int>(name.size()),
                          name.data());
            m.title = pluginTitle_.data();
        }
        m.thumb = cd.thumb;
        m.port = cd.port;
        m.state = cd.disabled                                   ? ModuleCardModel::State::Disabled
                  : focus_ == kCard0 + s && st.stepHeld == 0 ? ModuleCardModel::State::Focused
                                                               : ModuleCardModel::State::Rest;
        m.locked = (lockMask >> s & 1u) != 0;
        const int t = st.selectedTrack;
        if (cd.thumb == Thumb::Wave)
        {
            view_ = sampleOf(*host_, t);
            if (! view_.empty())
            {
                m.wave = view_.overview;
                const double frames = static_cast<double>(view_.frames);
                const double start = std::clamp(static_cast<double>(trackParam(*host_, "playback.start", t)), 0.0,
                                                frames);
                const double len =
                    static_cast<double>(trackParam(*host_, "playback.length", t, static_cast<float>(frames)));
                m.waveFrom = start; // START is in frames (GRID SNAP only snaps the PLAYBACK flags)
                m.waveTo = std::min(frames, m.waveFrom + (len > 0 ? len : frames));
                const float pos = host_->feeds().position(t);
                if (pos >= 0)
                    m.playhead = static_cast<float>((static_cast<double>(pos) * frames - m.waveFrom) /
                                                    std::max(1.0, m.waveTo - m.waveFrom));
            }
        }
        else if (cd.thumb == Thumb::Envelope)
        {
            const auto ia = env::clampIndex(env::EnvStage::Attack, trackParam(*host_, "env.attack", t));
            const auto ih = env::clampIndex(env::EnvStage::Hold, trackParam(*host_, "env.hold", t, 128));
            const auto ir = env::clampIndex(env::EnvStage::Release, trackParam(*host_, "env.release", t));
            auto& e = m.envelope;
            e.attackS = env::envSeconds(env::EnvStage::Attack, ia, false, 120);
            e.holdInf = env::isInfinite(env::EnvStage::Hold, ih);
            e.releaseInf = env::isInfinite(env::EnvStage::Release, ir);
            e.holdS = e.holdInf ? 0 : env::envSeconds(env::EnvStage::Hold, ih, false, 120);
            e.releaseS = e.releaseInf ? 0 : env::envSeconds(env::EnvStage::Release, ir, false, 120);
            e.windowS = EnvelopeEditor::fitWindow(e);
        }
        m.bypassed = bypassedCard(kCard0 + s);
        m.bypassable = st.bypassMode && bypassable(kCard0 + s);
        return m;
    }

    void identity(DrawList& dl, const UiContext& ctx, int t, std::uint32_t colour) const
    {
        const auto& p = ctx.palette;
        const auto& s = state().tracks[static_cast<std::size_t>((t - 1) & (base::kTracks - 1))];
        auto textW = [&](std::string_view x)
        { return ctx.measure ? ctx.measure(TextStyleId::Caption, x) : 8.0f * static_cast<float>(x.size()); };
        auto badge = [&](float x, std::string_view text, std::uint32_t fill, std::uint32_t ink, float w)
        {
            if (w <= 0)
                w = textW(text) + 16;
            dl.fill({x, 173, w, 22}, fill, tk::radiusXs);
            dl.text(x + w / 2, 185, Align::Centre, TextStyleId::Caption, ink, text);
            return x + w + 6;
        };
        dl.fill({32, 172, 32, 24}, s.hasContent ? colour : theme::trackColour(padColour(*host_, t), true),
                tk::radiusXs);
        char number[4];
        std::snprintf(number, sizeof number, "%d", t);
        dl.text(48, 185, Align::Centre, TextStyleId::Label, s.hasContent ? p.onAccent : p.text1, number);
        float x = badge(72, kTypeBadges[modeIndex(mode_)], colour, p.onAccent, 0);
        if (mode_ == 0 && s.hasContent)
        {
            x = badge(x, s.stretchBadge, p.surface3, p.text2, 0);
            x = badge(x, s.loopGlyph, p.surface3, colour, 32);
        }
        if (mode_ == 2) // THRU input meters (horizontal, L / R), up to the MUTE MODE button
        {
            const float w = std::min(360.0f, kMuteMode.x - 40 - x);
            for (int k = 0; k < 2; ++k)
                dl.fill({x, 174 + 12.0f * static_cast<float>(k), w, 6}, p.surface3, 3);
            dl.text(x + w + 8, 183, Align::Left, TextStyleId::Caption, p.text3, "IN");
        }
        muteModeButton(dl, ctx, t);
        if (s.loading >= 0) // UI-410: a 4 lpx accent bar 536 wide instead of the name
        {
            dl.fill({32, 222, 536, 4}, p.surface3, 2);
            dl.fill({32, 222, std::max(4.0f, 536 * std::min(1.0f, s.loading)), 4}, p.accent, 2);
            return;
        }
        if (s.hasContent && ! s.name.empty())
        {
            char buf[96];
            const auto name = TrackTile::middleTruncate(s.name, 536, TextStyleId::Title, ctx.measure, buf, sizeof buf);
            dl.text(32, 224, Align::Left, TextStyleId::Title, s.missing ? p.text3 : p.text1, name);
        }
        else
            dl.text(32, 224, Align::Left, TextStyleId::Title, p.text3, "----");
    }

    // MUTE MODE: "MUTE" and the mode, SOUND (default) in text-1, STEPS in accent (the MIXER's MUTE colour); the focus
    // ring while the rotary is on it.
    void muteModeButton(DrawList& dl, const UiContext& ctx, int t) const
    {
        const auto& p = ctx.palette;
        const bool steps = trackFlag(*host_, "track.muteMode", t);
        const auto& r = kMuteMode;
        dl.fill(r, p.surface2, tk::radiusS);
        if (steps)
            dl.stroke(r, p.accent, 1, tk::radiusS);
        const float cy = r.y + r.h / 2;
        // Both in Caption while they fit the button with a 4 lpx gap; the mode alone (centred) when not.
        const auto mode = steps ? std::string_view("STEPS") : std::string_view("SOUND");
        const auto w = [&ctx](std::string_view s) { return ctx.measure ? ctx.measure(TextStyleId::Caption, s) : 0.0f; };
        if (w("MUTE") + w(mode) + 20 <= r.w)
        {
            dl.text(r.x + 8, cy, Align::Left, TextStyleId::Caption, p.text3, "MUTE");
            dl.text(r.x + r.w - 8, cy, Align::Right, TextStyleId::Caption, steps ? p.accent : p.text1, mode);
        }
        else
            dl.text(r.x + r.w / 2, cy, Align::Centre, TextStyleId::Caption, steps ? p.accent : p.text1, mode);
        if (focus_ == kMuteItem)
            draw::focusRing(dl, p, r, tk::radiusS);
    }

    void action(DrawList& dl, const UiContext& ctx, int slot, const Action& a, bool focused) const
    {
        const auto& p = ctx.palette;
        const auto r = actionRect(slot);
        switch (a.kind)
        {
        case AK::None:
            return;
        case AK::Button:
            Button::draw(dl, ctx, r, {a.label, ButtonStyle::Plain, false, false, focused});
            if (focused)
                ModuleCard::cornerTriangle(dl, r, p.accent);
            return;
        case AK::Value:
            dl.fill(r, p.surface2, tk::radiusM);
            if (a.binds == "track.input")
                sourceValue(dl, ctx, r);
            else
            {
                dl.text(r.x + 80, 184, Align::Centre, TextStyleId::Caption, p.text2, a.label);
                dl.fill({r.x + 12, 198, 136, 32}, p.surface1, tk::radiusS);
                dl.text(r.x + 80, 214, Align::Centre, TextStyleId::ValueS, p.text1, valueOf(slot, a));
            }
            if (focused)
            {
                draw::focusRing(dl, p, r, tk::radiusM);
                if (! a.opens.empty() && a.binds == "track.input")
                    ModuleCard::cornerTriangle(dl, r, p.accent); // push opens the THRU SOURCE popup
            }
            return;
        case AK::Toggle:
        {
            const bool on = trackFlag(*host_, a.binds, state().selectedTrack);
            if (a.binds == "track.motionRec") // MOTION RECORD: the label raised, ENABLED (rec) / DISABLED under it
            {
                Toggle::draw(dl, ctx, r, {{}, on, false, false, focused, p.rec});
                dl.text(r.x + r.w / 2, r.y + 36, Align::Centre, TextStyleId::Label, p.text1, a.label);
                dl.text(r.x + r.w / 2, r.y + 56, Align::Centre, TextStyleId::Caption, on ? p.rec : p.text3,
                        on ? "ENABLED" : "DISABLED");
                return;
            }
            Toggle::draw(dl, ctx, r, {a.label, on, false, false, focused, p.warn});
            return;
        }
        }
    }

    // THRU SOURCE: "SOURCE" and the side (INT / USB tag), then the device (LINE IN, the USB interface's name) over the
    // channel ("L/R STEREO", "IN 3 MONO"). A source the running devices lack: /!\ and the channel in warn.
    void sourceValue(DrawList& dl, const UiContext& ctx, RectF r) const
    {
        const auto& p = ctx.palette;
        const int code = static_cast<int>(std::lround(trackParam(*host_, "track.input", state().selectedTrack)));
        const auto* view = host_->viewAs<popups::InputSourcesView>(popups::kInputSourcesView);
        const bool usb = popups::sourceDevice(code) == popups::SourceDevice::External;
        const bool present = popups::sourcePresent(view, code);
        dl.text(r.x + 12, 181, Align::Left, TextStyleId::Caption, p.text2, "SOURCE");
        const std::string_view tag = usb ? "USB" : "INT";
        const float tw = (ctx.measure ? ctx.measure(TextStyleId::Caption, tag) : 24.0f) + 12;
        dl.fill({r.right() - 12 - tw, 173, tw, 16}, usb ? p.accentWeak : p.surface3, tk::radiusXs);
        dl.text(r.right() - 12 - tw / 2, 181, Align::Centre, TextStyleId::Caption, usb ? p.accent : p.text2, tag);
        const RectF box {r.x + 12, 192, 136, 42};
        dl.fill(box, p.surface1, tk::radiusS);
        std::string_view device = "LINE IN";
        if (usb)
            device = view != nullptr && ! view->interfaceName.empty() ? std::string_view(view->interfaceName)
                                                                      : std::string_view("USB INTERFACE");
        char name[48], channel[24];
        const float inset = present ? 8.0f : 26.0f;
        dl.text(box.x + inset, 203, Align::Left, TextStyleId::Caption, p.text3,
                TrackTile::middleTruncate(device, box.w - inset - 8, TextStyleId::Caption, ctx.measure, name,
                                          sizeof name));
        dl.text(box.x + inset, 222, Align::Left, TextStyleId::BodyStrong, present ? p.text1 : p.warn,
                popups::sourceChannel(code, channel, sizeof channel));
        if (! present)
            glyph::draw(dl, glyph::Kind::Caution, box.x + 6, 205, tk::sizeIconS, p.warn);
    }

    // BANK SELECT (`M000 L000`) and PROG CHANGE (`000`) of a MIDI track from the midi.* values (UI-293/294; `---` =
    // OFF, not sent); an AS-1 track's as its pickers name them (`U1`, `P01`); the action's own text while those are
    // not known.
    std::string_view valueOf(int slot, const Action& a) const
    {
        const bool as1 = a.opens == "as1.bankSelect" || a.opens == "as1.progChange";
        if (host_->values().spec("midi.bankMsb") == nullptr ||
            (! as1 && a.opens != "midi.bankSelect" && a.opens != "midi.progChange"))
            return a.value;
        const int t = state().selectedTrack;
        auto stored = [&](std::string_view key)
        { return static_cast<int>(std::lround(trackParam(*host_, key, t, -1))); };
        auto& out = values_[static_cast<std::size_t>(slot & 3)];
        if (a.opens == "as1.bankSelect")
        {
            const int msb = stored("midi.bankMsb"), lsb = stored("midi.bankLsb");
            return msb == 0 && lsb >= 0 && lsb < static_cast<int>(std::size(kAs1Banks))
                       ? kAs1Banks[static_cast<std::size_t>(lsb)]
                       : std::string_view("---");
        }
        if (a.opens == "as1.progChange")
        {
            const int pc = stored("midi.program");
            if (pc < 0 || pc >= kAs1Programs)
                out.set("---");
            else
                out.format("P%02d", pc + 1);
            return out.view();
        }
        auto three = [](char* o, int v) { v < 0 ? std::snprintf(o, 4, "---") : std::snprintf(o, 4, "%03d", v & 127); };
        char m[4], l[4], pg[4];
        three(m, stored("midi.bankMsb"));
        three(l, stored("midi.bankLsb"));
        three(pg, stored("midi.program"));
        if (a.opens == "midi.bankSelect")
            out.format("M%s L%s", m, l);
        else
            out.set(pg);
        return out.view();
    }

    void sequence(DrawList& dl, const UiContext& ctx, bool present) const
    {
        const auto& p = ctx.palette;
        const auto r = kSequence;
        if (! present)
        {
            ModuleCard::dashedRect(dl, r, p.border);
            return;
        }
        dl.fill(r, p.surface2, tk::radiusM);
        dl.text(r.x + r.w / 2, r.y + 14, Align::Centre, TextStyleId::Label, p.text1, "SEQUENCE");
        dl.fill({r.x + 16, r.y + 26, r.w - 32, 54}, p.surface1, tk::radiusS);
        const float ix = r.x + 32, iw = r.w - 64;
        static constexpr std::string_view steps[] = {"1", "2",  "3",  "4",  "5",  "6",  "7",  "8",
                                                     "9", "10", "11", "12", "13", "14", "15", "16"};
        constexpr int kSteps = static_cast<int>(std::size(steps));
        for (int i = 0; i < kSteps; ++i)
            dl.text(ix + iw * (static_cast<float>(i) + 0.5f) / kSteps, r.y + 40, Align::Centre, TextStyleId::Caption,
                    p.text2, steps[i]);
        constexpr int kTicks = kSteps * 6; // six ticks per step, the step boundaries tall
        for (int k = 0; k <= kTicks; ++k)
        {
            const bool tall = k % 6 == 0;
            draw::vline(dl, ix + iw * static_cast<float>(k) / kTicks, r.y + (tall ? 56 : 62), r.y + 72,
                        tall ? p.borderStrong : p.border);
        }
        // The triggers of the shown bar come from the pattern; none are drawn here.
        if (focus_ == kSeqItem)
        {
            draw::focusRing(dl, p, r, tk::radiusM);
            ModuleCard::cornerTriangle(dl, r, p.accent);
        }
    }

    // MOTION bar: the parameters and steps holding motion in the current pattern, one tick per step that holds some
    // (the pattern's length across the bar), MOTION RECORD's state; a tap opens the MOTION page.
    void motionBar(DrawList& dl, const UiContext& ctx, bool present, std::uint32_t colour) const
    {
        const auto& p = ctx.palette;
        const auto r = kMotion;
        if (! present)
        {
            ModuleCard::dashedRect(dl, r, p.border);
            return;
        }
        dl.fill(r, p.surface2, tk::radiusM);
        const float cy = r.y + r.h / 2;
        dl.text(r.x + 24, cy, Align::Left, TextStyleId::Label, p.text1, "MOTION");
        const auto* mv = host_->viewAs<MotionView>("motion");
        const int length = mv != nullptr ? std::clamp(mv->length, 1, base::kStepsPerPattern) : MotionView {}.length;
        const int params = mv != nullptr ? std::popcount(mv->lanes) : 0;
        const std::uint64_t stepMask = mv == nullptr ? 0
                                       : length >= base::kStepsPerPattern ? mv->stepsMask
                                                      : mv->stepsMask & ((std::uint64_t {1} << length) - 1);
        const int steps = std::popcount(stepMask);
        if (params == 0)
            motionText_.set("NO MOTION");
        else
            motionText_.format("%d PARAM%s \xC2\xB7 %d STEP%s", params, params == 1 ? "" : "S", steps,
                               steps == 1 ? "" : "S");
        dl.text(r.x + 128, cy, Align::Left, TextStyleId::Caption, params == 0 ? p.text3 : p.text2, motionText_.view());
        // The steps holding motion, across the pattern.
        const float x0 = r.x + 360, w = r.w - 360 - 200;
        dl.fill({x0, cy - 1, w, 2}, p.border);
        for (int s = 0; s < length; ++s)
        {
            if ((stepMask >> s & 1u) == 0)
                continue;
            const float sx = x0 + w * static_cast<float>(s) / static_cast<float>(length);
            dl.fill({sx, cy - 10, std::max(2.0f, w / static_cast<float>(length) - 2), 20}, colour, 2);
        }
        const bool rec = trackFlag(*host_, "track.motionRec", state().selectedTrack);
        dl.fill({r.right() - 176, cy - 4, 8, 8}, rec ? p.rec : p.borderStrong, 4);
        dl.text(r.right() - 160, cy, Align::Left, TextStyleId::Caption, rec ? p.rec : p.text3,
                rec ? "REC ENABLED" : "REC DISABLED");
        dl.text(r.right() - 24, cy, Align::Right, TextStyleId::Label, p.text2, "\xE2\x80\xBA"); // ›
        if (focus_ == kMotionItem)
        {
            draw::focusRing(dl, p, r, tk::radiusM);
            ModuleCard::cornerTriangle(dl, r, p.accent);
        }
    }

    ScreenHost* host_;
    PluginKnobs knobs_;
    mutable int mode_ = 0, focus_ = 2, boundFocus_ = -2;
    mutable std::uint32_t boundFx_ = 0;
    mutable const StripSpec* boundPlugin_ = nullptr;
    mutable const StripSpec* boundStrip_ = nullptr;
    mutable std::uint64_t pluginChanges_ = 0;
    mutable std::array<StripSpec, 2> fxStrips_ {};
    mutable std::array<char, 48> pluginTitle_ {};
    mutable int fxStripIndex_ = 0;
    mutable std::array<std::array<char, 40>, 2> fxTitle_ {};
    mutable SampleView view_ {};
    mutable std::array<FixedText<16>, 4> values_ {}; // lint-ok: text size. BANK SELECT / PROG CHANGE texts
    mutable FixedText<40> motionText_ {};
};

std::unique_ptr<Widget> makeTrackPanel(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<TrackPanel>(a);
}
} // namespace

void registerTrackMenu(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("ModuleCard", &makeTrackPanel);
    screens.add(ScreenSpec {.id = "track.menu",
                            .title = "TRACK MENU",
                            .parent = "home",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::TrackTypeBypass,
                            .rail = {},
                            .bodyComponent = "ModuleCard",
                            .strip = {"TRACK MENU", {}}});
}
} // namespace gui::screens
