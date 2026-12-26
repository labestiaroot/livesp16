#pragma once

#include "base/Limits.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/TouchGesture.h"
#include "gui/core/Widget.h"
#include "gui/popups/SourcePicker.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/plugin/PluginKnobs.h"
#include "gui/widgets/EnvelopeEditor.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace gui::screens::trackmenu_detail
{
namespace tk = ::gui::tokens;
namespace L = layout;

inline constexpr int kMaxSlots = base::kTrackChainMax; // 3 FX slots
inline constexpr int kModes = 5;                       // Sample 0, Midi 1, Thru 2, AS-1 3, Plugin 4
inline constexpr int kPluginMode = 4;

// --- Strict 4 lpx 3-band geometry inside BodyTemplate::Full {16, 128, 1248, 528} ---
inline constexpr RectF kOuter{16.0f, L::contentTop, 1248.0f, L::contentH}; // 16..1264, 128..656
inline constexpr float kBand1DivY = 208.0f;
inline constexpr float kBand2DivY = 544.0f;

// Band 1: y = 144..192 (controls h = 44, y = 148..192)
inline constexpr RectF kChipRect{32.0f, 148.0f, 44.0f, 44.0f};
inline constexpr RectF kNameRect{84.0f, 148.0f, 260.0f, 44.0f};
inline constexpr RectF kRenameBtn{348.0f, 148.0f, 44.0f, 44.0f};
inline constexpr RectF kRackPatBadge{400.0f, 152.0f, 96.0f, 36.0f};
inline constexpr RectF kMuteBtn{504.0f, 148.0f, 156.0f, 44.0f};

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
inline constexpr float kCardY = 224.0f, kCardH = 304.0f;
inline constexpr RectF kSampleCards[3] = {
    {32.0f, kCardY, 200.0f, kCardH},
    {256.0f, kCardY, 168.0f, kCardH},
    {448.0f, kCardY, 168.0f, kCardH},
};
inline constexpr RectF kDualCards[2] = {
    {32.0f, kCardY, 360.0f, kCardH},
    {416.0f, kCardY, 200.0f, kCardH},
};
inline constexpr RectF kMidiCards[4] = {
    {32.0f, kCardY, 432.0f, kCardH},
    {488.0f, kCardY, 240.0f, kCardH},
    {752.0f, kCardY, 240.0f, kCardH},
    {1016.0f, kCardY, 232.0f, kCardH},
};
// Device Chain 3 large vertical cards (right side of Band 2 for Sample / Thru / Plugin)
inline constexpr RectF kDeviceChainBox{640.0f, kCardY, 608.0f, kCardH};
constexpr RectF fxSlotRect(int slot) noexcept
{
    return {656.0f + 196.0f * static_cast<float>(slot), 264.0f, 184.0f, 252.0f};
}
constexpr RectF fxBypassRect(int slot) noexcept
{
    const auto r = fxSlotRect(slot);
    return {r.x + r.w - 56.0f, r.y + 8.0f, 48.0f, 28.0f};
}

// Band 3: y = 552..648 (h = 96, 2 balanced blocks)
inline constexpr RectF kSeqBlock{32.0f, 552.0f, 864.0f, 96.0f};
inline constexpr RectF kMotionBlock{908.0f, 552.0f, 340.0f, 96.0f};
inline constexpr RectF kMotionRecBtn{920.0f, 596.0f, 152.0f, 40.0f};
inline constexpr RectF kMotionEditBtn{1084.0f, 596.0f, 152.0f, 40.0f};
constexpr RectF seqStepRect(int step0) noexcept
{
    const int grp = step0 / 4;
    const int idx = step0 % 4;
    return {56.0f + 208.0f * static_cast<float>(grp) + 48.0f * static_cast<float>(idx), 596.0f, 44.0f, 40.0f};
}

// SHIFT quick-action overlay bar
inline constexpr RectF kTrackShiftBar{32.0f, 560.0f, 1216.0f, 64.0f};
constexpr RectF trackShiftActionRect(int slot) noexcept
{
    return {48.0f + 400.0f * static_cast<float>(slot), 568.0f, 384.0f, 48.0f};
}

static_assert(L::onGrid(kOuter));
static_assert(L::onGrid(kChipRect) && L::onGrid(kRenameBtn) && L::onGrid(kMuteBtn));
static_assert(L::onGrid(kDeviceChainBox) && L::onGrid(fxSlotRect(0)) && L::onGrid(fxSlotRect(1)) &&
              L::onGrid(fxSlotRect(2)) && L::onGrid(fxBypassRect(0)) && L::onGrid(fxBypassRect(1)) &&
              L::onGrid(fxBypassRect(2)));
static_assert(L::onGrid(kSeqBlock) && L::onGrid(kMotionBlock) && L::onGrid(seqStepRect(0)) &&
              L::onGrid(seqStepRect(15)));
static_assert(L::onGrid(kTrackShiftBar) && L::insideTemplate(BodyTemplate::Full, kTrackShiftBar));

// --- Strip specs bound on focus ---
inline constexpr StripSpec kPlaybackStrip{"PLAYBACK",
                                          {"playback.pitch", "playback.start", "playback.loopStart", "playback.length",
                                           "playback.loop", "track.triggerMode"}};
inline constexpr StripSpec kAmpStrip{
    "AMP ENVELOPE", {"env.velocity", "env.attack", "env.hold", "env.release", "track.triggerMode", ""}};
inline constexpr StripSpec kLfoStrip{"LFO", {"lfo.speed", "lfo.depth", "lfo.phase", "", "", ""}};
inline constexpr StripSpec kSeqStrip{"SEQUENCE", {}};
inline constexpr StripSpec kNoteStrip{"NOTE", {}};
inline constexpr StripSpec kCc1Strip{"CC1", {}};
inline constexpr StripSpec kCc2Strip{"CC2", {}};
inline constexpr StripSpec kBrowseStrip{"BROWSE", {}};
inline constexpr StripSpec kLiveStrip{"LIVE SAMPLING", {}};
inline constexpr StripSpec kEditStrip{"SAMPLING/EDIT", {}};
inline constexpr StripSpec kSelectChStrip{"SELECT CH", {}};
inline constexpr StripSpec kAs1BankStrip{"BANK SELECT", {}};
inline constexpr StripSpec kAs1ProgStrip{"PROG CHANGE", {}};
inline constexpr StripSpec kBankStrip{"BANK SELECT", {"midi.bankMsb", "midi.bankLsb", "", "", "", ""}};
inline constexpr StripSpec kProgStrip{"PROG CHANGE", {"midi.program", "", "", "", "", ""}};
inline constexpr StripSpec kScaleStrip{"SET SCALE", {"midi.scale.area", "", "midi.scale.root", "", "", ""}};
inline constexpr StripSpec kLimiterStrip{"SOFT LIMITER", {"project.softLimiter", "", "", "", "", ""}};
inline constexpr StripSpec kMotionStrip{"MOTION", {"track.motionRec", "", "", "", "", ""}};
inline constexpr StripSpec kPluginStrip{"PLUGIN", {}};
inline constexpr StripSpec kSelectPluginStrip{"SELECT PLUGIN", {}};
inline constexpr StripSpec kPresetsStrip{"PRESETS", {}};
inline constexpr StripSpec kMuteModeStrip{"MUTE MODE", {"track.muteMode", "", "", "", "", ""}};
inline constexpr StripSpec kSourceStrip{"SOURCE", {"track.input", "", "", "", "", ""}};

inline constexpr std::string_view kAs1Banks[] = {"U1", "U2", "U3", "U4", "U5", "F1", "F2", "F3", "F4", "F5"};
inline constexpr int kAs1Programs = 99;
inline constexpr std::string_view kTypeBadges[kModes] = {"SMPL", "MIDI", "THRU", "AS-1", "PLUG"};

constexpr int modeIndex(int mode) noexcept
{
    return mode >= 0 && mode < kModes ? mode : 0;
}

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
    std::string_view label{}, opens{}, binds{};
    const StripSpec* strip = nullptr;
};

struct CardDef
{
    std::string_view id{}, title{}, opens{};
    const StripSpec* strip = nullptr;
    int port = 0; // CC1/CC2
};

struct ModeLayout
{
    int actionCount = 3;
    std::array<ActionDef, 4> actions{};
    int cardCount = 3;
    std::array<CardDef, 4> cards{};
    bool hasDeviceChain = true;
    bool hasSequence = true;
    int defaultFocus = kFocusAct0;
};

using AK = ActionDef::Kind;
inline constexpr CardDef kCardPlayback{"playback", "PLAYBACK", "track.playback", &kPlaybackStrip};
inline constexpr CardDef kCardAmp{"ampEnvelope", "AMP ENV", "track.ampEnvelope", &kAmpStrip};
inline constexpr CardDef kCardLfo{"lfo", "LFO", "track.lfo", &kLfoStrip};
inline constexpr CardDef kCardNote{"note", "MIDI NOTE", "track.note", &kNoteStrip};
inline constexpr CardDef kCardCc1{"cc1", "CC 1", "track.cc1", &kCc1Strip, 1};
inline constexpr CardDef kCardCc2{"cc2", "CC 2", "track.cc2", &kCc2Strip, 2};
inline constexpr CardDef kCardThru{"thruSource", "THRU SOURCE", popups::kSourcePopup, &kSourceStrip};
inline constexpr CardDef kCardPlugin{"plugin", "PLUGIN INSTRUMENT", "track.plugin", &kPluginStrip};

inline constexpr ModeLayout kLayouts[kModes] = {
    // 0: SAMPLE
    {3,
     {ActionDef{AK::Button, "BROWSE", "track.browse", {}, &kBrowseStrip},
      ActionDef{AK::Button, "SAMPLING/EDIT", "sampling.edit", {}, &kEditStrip},
      ActionDef{AK::Button, "LIVE SAMPLING", "sampling.live", {}, &kLiveStrip}, ActionDef{}},
     3,
     {kCardPlayback, kCardAmp, kCardLfo, {}},
     true,
     true,
     kFocusAct0},
    // 1: MIDI
    {4,
     {ActionDef{AK::Button, "SELECT CH", "track.midiChannel", {}, &kSelectChStrip},
      ActionDef{AK::Value, "BANK", "midi.bankSelect", {}, &kBankStrip},
      ActionDef{AK::Value, "PROG", "midi.progChange", {}, &kProgStrip},
      ActionDef{AK::Button, "SET SCALE", "track.setScaleMidi", {}, &kScaleStrip}},
     4,
     {kCardNote, kCardCc1, kCardCc2, kCardLfo},
     false,
     true,
     kFocusAct0},
    // 2: THRU
    {3,
     {ActionDef{AK::Value, "SOURCE", popups::kSourcePopup, "track.input", &kSourceStrip},
      ActionDef{AK::Toggle, "SOFT LIMITER", {}, "project.softLimiter", &kLimiterStrip},
      ActionDef{AK::Button, "SAMPLING/EDIT", "sampling.edit", {}, &kEditStrip}, ActionDef{}},
     2,
     {kCardThru, kCardLfo, {}, {}},
     true,
     false,
     kFocusAct2},
    // 3: AS-1
    {4,
     {ActionDef{AK::Button, "SELECT CH", "track.midiChannel", {}, &kSelectChStrip},
      ActionDef{AK::Value, "BANK", "as1.bankSelect", {}, &kAs1BankStrip},
      ActionDef{AK::Value, "PROG", "as1.progChange", {}, &kAs1ProgStrip},
      ActionDef{AK::Button, "SET SCALE", "track.setScaleMidi", {}, &kScaleStrip}},
     4,
     {kCardNote, kCardCc1, kCardCc2, kCardLfo},
     false,
     true,
     kFocusAct0},
    // 4: PLUGIN
    {3,
     {ActionDef{AK::Button, "PRESETS", "plugin.presets", {}, &kPresetsStrip},
      ActionDef{AK::Button, "SELECT PLUGIN", "plugin.select", {}, &kSelectPluginStrip},
      ActionDef{AK::Button, "OPEN UI", "track.plugin", {}, &kPluginStrip}, ActionDef{}},
     2,
     {kCardPlugin, kCardLfo, {}, {}},
     true,
     true,
     kFocusAct1},
};

class TrackPanel final : public Widget, public StripOwner
{
public:
    explicit TrackPanel(const BodyArgs& a) noexcept;

    RectF bounds() const noexcept override { return kOuter; }
    void build(DrawList& dl, const UiContext& ctx) const override;
    bool dirty(double) const override;

    // --- StripOwner: plugin encoders when PLUGIN card / OPEN UI holds focus ---
    const ColumnSpec* stripSpec(std::string_view key) const override { return knobs_.stripSpec(key); }
    void stripColumn(int column0, ParamColumnModel& c) const override { knobs_.stripColumn(column0, c); }
    bool stripTurn(int column0, const ColumnSpec&, int detents, bool fine) override;

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override;

private:
    struct SlotInfo
    {
        bool occupied = false;
        bool bypass = false;
        bool available = true;
        bool sidechain = false;
        std::string_view effect{};
        std::string_view icon{};
        std::string_view name{};
    };

    void rememberReturnFocus(int item) const noexcept;
    const ModeLayout& layout() const noexcept { return kLayouts[modeIndex(mode_)]; }
    UiState& state() const noexcept { return host_->state(); }
    RectF actionRect(int i) const noexcept;
    RectF cardRect(int i) const noexcept;
    bool focusable(int i) const noexcept;
    void moveFocus(int d);

    std::string_view boundKey(int column0) const noexcept;
    const StripSpec* fxStrip() const;
    const StripSpec* stripOf(int i) const;
    bool pluginFocused() const noexcept;
    void bindFocused() const;
    std::string_view bypassParamOfCard(int cardIdx) const noexcept;
    bool cardBypassed(int cardIdx) const;
    bool toggleBypass(int item);
    void toggleMuteMode();
    void openRenameDialog();
    void activateAction(int idx);
    void activateCard(int idx);
    void activate(int item);

    bool hasPluginLoaded() const noexcept;
    SlotInfo readDeviceSlotFrom(int u, const DeviceChainView* dc, const DeviceMatrixView*& mv, bool& mvResolved,
                                const FxSlotsView*& fxs, bool& fxsResolved) const noexcept;
    SlotInfo readDeviceSlot(int u) const noexcept;
    int sequenceBarCount() const noexcept;
    int effectiveBar0() const noexcept;
    std::uint8_t lockedCards() const;
    EnvelopeModel envelopeModel(int t, std::uint32_t colour) const;

    void drawBand1(DrawList& dl, const UiContext& ctx, int t, std::uint32_t colour) const;
    std::string_view formatActionValue(int idx, int t) const;
    void drawSignalCard(DrawList& dl, const UiContext& ctx, int idx, int t, std::uint32_t colour, bool locked) const;
    void drawDeviceChain(DrawList& dl, const UiContext& ctx) const;
    void drawBand2(DrawList& dl, const UiContext& ctx, int t, std::uint32_t colour) const;
    void drawBand3(DrawList& dl, const UiContext& ctx, int t, std::uint32_t colour) const;

    ScreenHost* host_;
    PluginKnobs knobs_;
    mutable int mode_ = 0;
    mutable int focus_ = kFocusAct0;
    mutable int boundFocus_ = -2;
    mutable std::uint32_t boundChain_ = 0;
    mutable std::uint32_t boundFx_ = 0;
    mutable const StripSpec* boundPlugin_ = nullptr;
    mutable const StripSpec* boundStrip_ = nullptr;
    mutable std::uint32_t pluginChanges_ = 0;
    mutable std::uint32_t paintedChainChanges_ = 0;
    mutable float paintedMeterDb_ = -120.0f;
    mutable bool hasScrollingText_ = false;
    mutable std::array<StripSpec, 2> fxStrips_{};
    mutable int fxStripIndex_ = 0;

    mutable FixedText<8> chipNum_;
    mutable FixedText<24> rackPatText_;
    mutable FixedText<32> chainHeader_;
    mutable FixedText<24> seqHeader_;
    mutable FixedText<28> barReadout_;
    mutable FixedText<20> motionCount_;
    mutable std::array<FixedText<24>, 4> actVal_{};
    mutable std::array<FixedText<28>, 4> cardFoot_{};

    gui::touch::TouchReorder chainReorder_{};
    int reorderSourceSlot_ = -1;
    int reorderTargetSlot_ = -1;
    float reorderFingerX_ = 0.0f;
    float reorderStartX_ = 0.0f;
};
} // namespace gui::screens::trackmenu_detail
