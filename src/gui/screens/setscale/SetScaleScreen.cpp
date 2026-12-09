// SET SCALE and SET SCALE (MIDI) (07-ui-design/screens/playback.md "SET SCALE"; UID-711…714; PAD-010…013, PAD-020,
// MID-046; v1 ui/screens/setscale). Template rail+content, context bar trackContext. Rail SCALE (OptionSelector → the
// SCALE list popup with its mini degree strips); body ScaleMap (the 4 × 16 degree map with the pads' window framed) +
// PadMap (4 × 4 pads in pad order). A touch or drag on the degree map moves AREA so pad 1 plays the touched degree
// (knob 1 still steps it one degree at a time).
//   Sample tracks  `track.playback.setScale` (HOME › TRACK MENU › PLAYBACK › SET SCALE): scale.type, pads labelled with
//                  their semitone offsets; strip AREA (knob 1), TIME STRETCH (2), KEY SHIFT (3) (manual p.25–28).
//   MIDI / AS-1    `track.setScaleMidi` (HOME › TRACK MENU › SET SCALE): midi.scale.type, pads labelled with their note
//                  names from ROOT (scales::midiPadNote); strip AREA (knob 1), ROOT NOTE (knob 3, the manual's 1.4).
// The scale tables are the engine's (model/Scales.h through params/Display.h). The SCALE list is a popup of the popup
// stack: popup ids "scale.type" / "midi.scale.type" (setscale/Commands.md).
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/widgets/OptionSelector.h"
#include "gui/widgets/ScaleMap.h"

#include "params/Display.h"

#include <algorithm>
#include <cmath>

namespace gui::screens
{
namespace
{
namespace L = layout;
namespace sc = ::params::display::scales;

// PR-D2 D-12/D-13: Centered floating modal over dimmed surface (inner {104,188,1072,464} above KnobStrip).
constexpr RectF kModalInner {104, 188, 1072, 464};
constexpr RectF kModalRail {104, 188, 160, 104};
constexpr RectF kModalScaleMap {280, 188, 288, 464};
constexpr RectF kModalPadMap {584, 188, 592, 464};
static_assert(L::onGrid(kModalInner) && L::onGrid(kModalRail) && L::onGrid(kModalScaleMap) && L::onGrid(kModalPadMap));

class SetScaleBody final : public Widget, public RailOwner
{
public:
    SetScaleBody(const BodyArgs& a, bool midi) noexcept : host_(a.host), midi_(midi) {}
    RectF bounds() const noexcept override { return kModalInner; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        if (! focusSet_) // the rail's SCALE holds the focus on entry (the rotary has nothing else to reach)
        {
            focusSet_ = true;
            if (ctx.focus.focused < 0)
                ctx.focus.focused = 0;
        }
        auto& h = *host_;
        const int t = h.state().selectedTrack;
        const auto col = theme::trackColour(padColour(h, t));
        const int type =
            std::clamp(static_cast<int>(std::lround(trackParam(h, typeKey(), t))), 0, sc::kScales - 1);
        const std::uint16_t mask = sc::scaleMask(type);
        const int area = std::clamp(static_cast<int>(std::lround(trackParam(h, areaKey(), t))), sc::kMinWindow,
                                    sc::kMaxWindow);
        PadMapModel pm;
        pm.mask = mask;
        pm.area = area;
        pm.colour = col;
        pm.midi = midi_;
        if (midi_)
            pm.rootNote = static_cast<int>(std::lround(trackParam(h, "midi.scale.root", t, 60)));
        else
            pm.keyShift = static_cast<int>(std::lround(trackParam(h, "scale.key", t)));
        // The selected key (the manual's 1.6): the pitch the last SCALE pad played, wherever AREA / SCALE / ROOT
        // put it now (not shown when the scale lacks it); the root until a pad is pressed.
        drawnKey_ = h.state().tracks[static_cast<std::size_t>((t - 1) & (base::kTracks - 1))].scaleKey;
        if (drawnKey_ != TrackSummary::kNoKey)
            pm.selectedDegree = sc::degreeOf(
                drawnKey_ - (midi_ ? std::clamp(pm.rootNote, 0, 127)
                                   : std::clamp(pm.keyShift, sc::kMinKeyShift, sc::kMaxKeyShift)),
                mask);
        ScaleMapModel sm;
        sm.mask = mask;
        sm.area = area;
        sm.colour = col;
        sm.selectedDegree = pm.selectedDegree;
        ScaleMap::draw(dl, ctx, sm, kModalScaleMap);
        PadMap::draw(dl, ctx, pm, kModalPadMap);
    }
    bool dirty(double) const override // a SCALE pad press selects another key (the pads bypass the shell)
    {
        return host_ != nullptr && host_->state().selected().scaleKey != drawnKey_;
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr || ! touch::isTouch(e) || e.value == touch::kUp)
            return false;
        const int d = ScaleMap::degreeAt(touch::x(e), touch::y(e), kModalScaleMap);
        if (d == sc::kNoDegree)
            return false;
        setTrackParam(*host_, areaKey(), host_->state().selectedTrack,
                      static_cast<float>(std::clamp(d, sc::kMinWindow, sc::kMaxWindow)));
        return true;
    }

    bool railRect(int, const RailItemSpec&, RectF& rect) const override
    {
        rect = kModalRail;
        return true;
    }
    bool railDraw(int, const RailItemSpec& item, const RailItemState& st, DrawList& dl,
                  const UiContext& ctx) const override
    {
        OptionSelector::draw(dl, ctx, kModalRail, {item.label, st.value, st.disabled, st.pressed, st.focused});
        return true;
    }
    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        if (index != 0 || host_ == nullptr)
            return false;
        host_->open(typeKey()); // the SCALE list popup over the scale parameter (CHROMATIC first, current ✓)
        return true;
    }

private:
    std::string_view typeKey() const noexcept { return midi_ ? "midi.scale.type" : "scale.type"; }
    std::string_view areaKey() const noexcept { return midi_ ? "midi.scale.area" : "scale.window"; }

    ScreenHost* host_;
    bool midi_;
    mutable bool focusSet_ = false;
    mutable int drawnKey_ = TrackSummary::kNoKey;
};

std::unique_ptr<Widget> makeScaleMap(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<SetScaleBody>(a, s.id == "track.setScaleMidi");
}

constexpr RailItemSpec kScaleRail[] = {{RailItemSpec::Kind::Option, "SCALE", {}, "scale.type"}};
constexpr RailItemSpec kScaleMidiRail[] = {{RailItemSpec::Kind::Option, "SCALE", {}, "midi.scale.type"}};
} // namespace

void registerSetScale(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("ScaleMap", &makeScaleMap);
    screens.add(ScreenSpec {.id = "track.playback.setScale",
                            .title = "SET SCALE",
                            .parent = "track.playback",
                            .body = BodyTemplate::RailContent,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = kScaleRail,
                            .bodyComponent = "ScaleMap",
                            .strip = {"SET SCALE", {"scale.window", "playback.stretch", "scale.key", "", "", ""}},
                            .modal = true});
    screens.add(ScreenSpec {.id = "track.setScaleMidi",
                            .title = "SET SCALE",
                            .parent = "track.menu",
                            .body = BodyTemplate::RailContent,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = kScaleMidiRail,
                            .bodyComponent = "ScaleMap",
                            .strip = {"SET SCALE", {"midi.scale.area", "", "midi.scale.root", "", "", ""}},
                            .modal = true});
}
} // namespace gui::screens
