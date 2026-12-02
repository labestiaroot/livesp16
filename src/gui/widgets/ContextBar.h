// ContextBar (components/frame.md "ContextBar", "ContextItem", "MenuButton", "TrackContextBox", "TrackTypeBypass";
// UID-002, UID-115, UID-305, UI-206/207, UI-343): y 40–136 on surface-1 with a 1 lpx border bottom edge. Slot A =
// PROJECT or BACK, B = BPM | QUANTIZE, C = SCENE | PATTERN, D = BAR:BEAT:STEP, E = four menu buttons (TRACKS, MIXER,
// ARRANGER, UTILITY) on top-level screens, the selected track's box on track screens, or TRACK TYPE + BYPASS on the
// TRACK MENU, or the PRESET card of a slot with presets (track screens' FX and PLUGIN pages, MASTER/SEND FX).
// Hit-testing returns which item a touch lands on; the shell decides what it opens.
#pragma once

#include "gui/core/ScreenSpec.h"
#include "gui/core/Widget.h"

#include <string_view>

namespace gui
{
struct ContextBarModel
{
    ContextBarKind kind = ContextBarKind::Menu;
    bool back = false; // slot A shows BACK (PROJECT pages and track screens, UI-343)
    std::string_view bpm = "120.0", quantize = "1/16", scene = "01", pattern = "01", position = "001:01:01";
    bool playing = false;
    bool sceneSelected = false; // SCENE MANAGER open: accent-weak + top bar
    bool sceneDimmed = false;   // SAMPLING/EDIT: SCENE | PATTERN greyed (UI-206)
    int menuSelected = -1;      // 0 TRACKS … 3 UTILITY, -1 none
    int pressed = -1;           // Item pressed (surface-3 for motion.fast)
    // TrackContext
    int track = 1;
    std::string_view trackName{}, typeBadge = "SMPL", stretchBadge{}, loopGlyph{};
    bool missing = false;
    // TrackTypeBypass
    std::string_view trackType = "SAMPLE";
    bool bypass = false;
    // PRESET card (gui/core/Presets.h): set by the shell when the screen's body shows a slot with presets; replaces
    // slot E's track box or menu buttons: the track chip, the caption ("PRESET · DELAY"), the preset's name ("Dub
    // Echo *" while modified: the "*" in warn), its origin badge and the ‹ › step buttons.
    bool preset = false;
    std::string_view presetCaption{}, presetName{}, presetOrigin{};
    bool presetModified = false, presetNone = false;
    std::string_view presetChip{}; // "" = the selected track's chip; else a neutral chip with this text (SEND, MST)
};

class ContextBar final : public Widget
{
public:
    enum Item : int
    {
        None = -1,
        SlotA = 0,
        Bpm,
        Quantize,
        Scene,
        Pattern,
        Position,
        Menu0,
        Menu1,
        Menu2,
        Menu3,
        TrackBox,
        TrackType,
        Bypass,
        PresetCard, // the PRESET card: opens the PRESETS browser
        PresetPrev, // ‹ the previous preset
        PresetNext  // › the next preset
    };
    // The PRESET card's parts in slot E.
    static RectF presetPrevRect() noexcept;
    static RectF presetNextRect() noexcept;
    void set(const ContextBarModel& m) noexcept { model_ = m; }
    const ContextBarModel& model() const noexcept { return model_; }
    RectF bounds() const noexcept override;
    void build(DrawList&, const UiContext&) const override;
    Item hit(float x, float y) const noexcept; // canvas lpx; 44 lpx hit areas are guaranteed by the 72 lpx items

private:
    ContextBarModel model_;
};
} // namespace gui
