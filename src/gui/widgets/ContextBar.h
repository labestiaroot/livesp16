// ContextBar (PR-D2 D-01 / D-03 / D-18): y 32–112 (h=80) on surface-1 with strong industrial border.
// Left: Slot A = [PROJECT / ↩], Slot B = [BPM] only (QUANTIZE removed), Slot D = [BAR:BEAT:STEP] only (SCOPE &
// SCN·PAT removed). Right (Slot E, w=800): Menu = [MIXER] [BUSES (N)] [XY FX reserved] [SONG] [UTILITY], or
// TrackContext (with Rxx·Pyy badge), or TrackTypeBypass, or PresetCard. Zero ghost hit-testing on reserved slots.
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
    int patternScope = 0;       // legacy field (not drawn in ContextBar per D-03)
    int activeDevices = 0;      // active non-bypassed device count (BUSES (N))
    bool xyFxActive = false;    // XY FX running/active highlight
    int menuSelected = -1;      // 0 MIXER, 1 BUSES, 2 SONG, 3 UTILITY, -1 none
    int pressed = -1;           // Item pressed (surface-3 for motion.fast)
    // TrackContext
    int track = 1;
    std::string_view trackName{}, typeBadge = "SMPL", stretchBadge{}, loopGlyph{};
    bool missing = false;
    // TrackTypeBypass
    std::string_view trackType = "SAMPLE";
    bool bypass = false;
    // PRESET card (gui/core/Presets.h): replaces slot E on preset-capable screens.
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
        Quantize,     // legacy enumerator kept for compile compat (removed from ContextBar per D-03)
        Position,
        PatternScope, // legacy enumerator kept for compile compat (removed from ContextBar per D-03)
        Mixer,
        Buses,
        Devices = Buses, // legacy alias for Buses
        XyFx,
        Song,
        Utility,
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
    Item hit(float x, float y) const noexcept; // canvas lpx; 64 lpx tall controls guarantee >= 44 lpx hit areas

private:
    ContextBarModel model_;
};
} // namespace gui
