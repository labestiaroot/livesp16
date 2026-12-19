// MOTION (motion/Commands.md): view "motion" — the selected track's lock slots with the parameter each drives now
// (track slots by their catalogue parameter, FX1 / FX2 slots by the effect the slot holds), which slots and steps hold
// locks in the current pattern, the lanes added with ADD PARAMETER — and the commands motion.clearStep, motion.clear,
// motion.confirmClearAll, motion.addLane over domain/StepEdits. Points themselves are step locks written through the
// ParamSource (the catalogue's and the FX key layer's setLock).
#include "app/views/track/FxKeys.h"
#include "app/views/track/TrackShared.h"

#include "domain/FxEdits.h"
#include "domain/StepEdits.h"
#include "engine/fx/FxModel.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/motion/MotionView.h"
#include "model/Project.h"
#include "params/Params.h"

#include <array>
#include <cstdio>
#include <memory>
#include <vector>

namespace app::track
{
namespace
{
constexpr int kFx1First = static_cast<int>(model::LockSlot::Fx1P1);
constexpr int kFx2First = static_cast<int>(model::LockSlot::Fx2P1);

bool midiType(model::TrackType t) noexcept
{
    return t == model::TrackType::Midi || t == model::TrackType::As1;
}

struct MotionPart
{
    explicit MotionPart(Shared& s) : sh(s)
    {
        for (int i = 0; i < params::kParamCount; ++i)
        {
            const auto& p = params::spec(static_cast<params::ParamId>(i));
            if (p.lockSlot)
                bySlot[static_cast<std::size_t>(*p.lockSlot)] = &p;
        }
    }
    Shared& sh;
    std::array<const params::ParamSpec*, model::kLockSlotCount> bySlot {};
    std::vector<gui::screens::MotionSlot> slots;
    gui::screens::MotionView view;
    // ADD PARAMETER lanes without a point yet, per (scene, pattern, track) they were added on.
    std::uint64_t added = 0;
    int addedAt = -1;

    int where() const noexcept { return (sh.scene() * base::kPatterns + sh.pattern()) * base::kTracks + sh.track(); }

    const gui::screens::MotionView* fill()
    {
        const auto& p = sh.project();
        const auto& scene = p.scenes[static_cast<std::size_t>(sh.scene())];
        const auto& pat = scene.patterns[static_cast<std::size_t>(sh.pattern())];
        const int t = sh.track();
        const auto& track = scene.tracks[static_cast<std::size_t>(t)];
        slots.clear();
        const bool midi = midiType(track.type);
        for (int s = 0; s < model::kLockSlotCount; ++s)
        {
            if (s >= kFx1First && s < kFx2First + base::kKnobs)
            {
                if (midi || sh.fx == nullptr)
                    continue;
                const int unit = s < kFx2First ? 0 : 1;
                const auto& fx = track.insertFx[static_cast<std::size_t>(unit)];
                const auto effect = engine::fxbank::effectIdOf(fx.type);
                if (effect.empty())
                    continue;
                const auto key = sh.fx->keyOfKnob(unit, effect, s - (unit == 0 ? kFx1First : kFx2First), fx.sync);
                if (! key.empty())
                    slots.push_back({s, key, unit == 0 ? std::string_view("FX1") : std::string_view("FX2")});
                continue;
            }
            const auto* spec = bySlot[static_cast<std::size_t>(s)];
            if (spec == nullptr)
                continue;
            const bool midiKey = spec->key.substr(0, 5) == "midi.";
            const bool chordNote = s >= static_cast<int>(model::LockSlot::Note2) && s <= static_cast<int>(model::LockSlot::Note4);
            if (midiKey != midi || (chordNote && track.type == model::TrackType::As1)) // AS-1 plays one note
                continue;
            slots.push_back({s, spec->key, spec->group});
        }
        view.length = pat.length;
        view.lanes = domain::lockedSlots(pat, t, &view.stepsMask);
        if (addedAt != where())
            added = 0, addedAt = where();
        added &= ~view.lanes; // a lane with a point is a recorded lane
        view.added = added;
        view.slots = slots;
        view.playStep = sh.playStep(pat.length);
        return &view;
    }

    domain::TrackPattern at(int track) const noexcept
    {
        return {sh.scene(), sh.pattern(), track & (base::kTracks - 1)};
    }

    void clearAll(int track)
    {
        const auto w = at(track);
        domain::clearAllLocks(sh.bus(), w);
        if (w.track == sh.track())
            added = 0;
    }
};
} // namespace

void registerMotion(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<MotionPart>(sh);
    r.addView(params::RouteId::Motion, [part] { return static_cast<const void*>(part->fill()); });
    r.addCommand("motion.clearStep", [part](const gui::UiCommand& c) {
        return domain::clearLocks(part->sh.bus(), part->at(c.a), c.b, c.c) > 0;
    });
    r.addCommand("motion.clear", [part](const gui::UiCommand& c) {
        domain::clearLocks(part->sh.bus(), part->at(c.a), c.b);
        if (c.b >= 0 && c.b < model::kLockSlotCount)
            part->added &= ~(std::uint64_t {1} << c.b);
        return true;
    });
    r.addCommand("motion.addLane", [part](const gui::UiCommand& c) {
        if (c.b < 0 || c.b >= model::kLockSlotCount)
            return false;
        part->fill(); // the lane list of the current selection
        part->added |= std::uint64_t {1} << c.b;
        return true;
    });
    r.addCommand("motion.confirmClearAll", [part](const gui::UiCommand& c) {
        const int track = c.a & (base::kTracks - 1);
        if (part->sh.ctx.host == nullptr)
        {
            part->clearAll(track);
            return true;
        }
        gui::MessageRequest m;
        m.icon = gui::glyph::Kind::Caution;
        m.title = "CLEAR ALL MOTION";
        char line[96];
        std::snprintf(line, sizeof line, "Clear the motion of %d parameter%s on track %d, this pattern?", c.b,
                      c.b == 1 ? "" : "s", track + 1);
        m.lines.emplace_back(line);
        m.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"CLEAR", gui::ButtonStyle::Destructive}};
        m.defaultButton = 0;
        m.onResult = [part, track](int button) {
            if (button == 1)
                part->clearAll(track);
        };
        part->sh.ctx.host->showMessage(std::move(m));
        return true;
    });
}
} // namespace app::track
