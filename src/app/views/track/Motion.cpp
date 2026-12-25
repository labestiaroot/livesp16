// MOTION (motion/Commands.md, PR-B3D Two-Layer Track/Rack/Send): view "motion" —
//   - Layer 0 (Track): selected track's lock slots (catalogue params + active FX1/FX2 knobs), step masks, and added
//     lanes, plus commands motion.clearStep, motion.clear, motion.confirmClearAll, motion.addLane.
//   - Layer 1 (Rack): live Rack bus params (rack.volume, rack.pan, rack.send, rack.sendB) and active Rack FX1..3 knobs.
//   - Layer 2 (Send): live Send return params (project.sendVolume, project.sendBVolume) and active Send A/B FX1..2
//   knobs.
//   - Command motion.setLayer switches the active layer (0 = Track, 1 = Rack, 2 = Send).
#include "app/SurfaceHost.h"
#include "app/views/track/FxKeys.h"
#include "app/views/track/TrackShared.h"

#include "domain/FrameOps.h"
#include "domain/FxEdits.h"
#include "domain/StepEdits.h"
#include "engine/fx/FxModel.h"
#include "gui/core/CommandIds.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/motion/MotionView.h"
#include "model/Project.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace app::track
{
namespace
{
constexpr int kFx1First = static_cast<int>(model::LockSlot::Fx1P1);
constexpr int kFx2First = static_cast<int>(model::LockSlot::Fx2P1);
constexpr int kMaxSyntheticSlots = 64;

bool midiType(model::TrackType t) noexcept
{
    return t == model::TrackType::Midi || t == model::TrackType::As1;
}

struct PendingSlot
{
    std::string_view key{};
    std::string_view group{};
    std::string label{};
};

std::uint64_t maskForCount(std::size_t n) noexcept
{
    if (n == 0)
        return 0;
    if (n >= kMaxSyntheticSlots)
        return ~std::uint64_t{0};
    return (std::uint64_t{1} << n) - 1u;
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
    std::array<const params::ParamSpec*, model::kLockSlotCount> bySlot{};
    std::vector<std::string> ownedLabels;
    std::vector<gui::screens::MotionSlot> slots;
    gui::screens::MotionView view;
    int layer = 0; // 0 = Track, 1 = Rack, 2 = Send
    // ADD PARAMETER lanes without a point yet, per (scene, pattern, track) they were added on.
    std::uint64_t added = 0;
    int addedAt = -1;

    int resolvedPattern(int track) const noexcept
    {
        const int tr = track & (base::kTracks - 1);
        return sh.ctx.surface != nullptr ? sh.ctx.surface->router().steps().editPatternFor(sh.scene(), tr)
                                         : sh.pattern();
    }

    int where() const noexcept
    {
        const int tr = sh.track();
        return (sh.scene() * base::kPatterns + resolvedPattern(tr)) * base::kTracks + tr;
    }

    void appendChainFxSlots(std::vector<PendingSlot>& out, domain::ChainTarget target, int busIndex, int unit,
                            const model::EffectSlot& fx, params::ParamId baseParamId, std::string_view group,
                            std::string_view prefix) const
    {
        if (fx.type == model::EffectType::Off)
            return;
        const auto effect = engine::fxbank::effectIdOf(fx.type);
        const std::string effName(domain::frame::effectName(fx.type));
        for (int k = 0; k < base::kKnobs && static_cast<int>(out.size()) < kMaxSyntheticSlots; ++k)
        {
            std::string knobLabel;
            if (sh.fx != nullptr && ! effect.empty())
            {
                const auto fxKey = sh.fx->keyOfChainKnob(target, busIndex, unit, effect, k, fx.sync);
                const auto* spec = fxKey.empty() ? nullptr : sh.fx->spec(fxKey);
                if (spec == nullptr)
                    continue;
                knobLabel = std::string(spec->label);
            }
            else
            {
                knobLabel = "P" + std::to_string(k + 1);
            }
            const auto& catSpec = params::spec(static_cast<params::ParamId>(static_cast<int>(baseParamId) + k));
            out.push_back({catSpec.key, group, std::string(prefix) + ": " + effName + " " + knobLabel});
        }
    }

    void commitSyntheticSlots(const std::vector<PendingSlot>& pending)
    {
        ownedLabels.clear();
        ownedLabels.reserve(pending.size());
        for (const auto& item : pending)
            ownedLabels.push_back(item.label);
        slots.clear();
        slots.reserve(pending.size());
        for (std::size_t i = 0; i < pending.size(); ++i)
            slots.push_back({static_cast<int>(i), pending[i].key, pending[i].group, false, ownedLabels[i]});
        view.lanes = maskForCount(slots.size());
        view.stepsMask = 0;
        view.added = 0;
    }

    const gui::screens::MotionView* fill()
    {
        const auto& p = sh.project();
        const auto& scene = p.scenes[static_cast<std::size_t>(sh.scene())];
        const int t = sh.track();
        const auto& pat = scene.patterns[static_cast<std::size_t>(resolvedPattern(t))];
        const auto& track = scene.tracks[static_cast<std::size_t>(t)];

        view.length = pat.length;
        view.playStep = sh.playStep(pat.length);
        view.layer = layer;

        if (layer == static_cast<int>(gui::screens::MotionLayer::Rack))
        {
            std::vector<PendingSlot> pending;
            pending.reserve(24);
            pending.push_back({"rack.volume", "RACK", "RACK VOLUME"});
            pending.push_back({"rack.pan", "RACK", "RACK PAN"});
            pending.push_back({"rack.send", "RACK", "RACK SEND A"});
            pending.push_back({"rack.sendB", "RACK", "RACK SEND B"});
            static constexpr std::array<params::ParamId, 3> kRackFxBases{
                params::ParamId::RackFx1P1, params::ParamId::RackFx2P1, params::ParamId::RackFx3P1};
            static constexpr std::array<std::string_view, 3> kRackFxGroups{"RACK FX1", "RACK FX2", "RACK FX3"};
            static constexpr std::array<std::string_view, 3> kRackFxPrefix{"RFX1", "RFX2", "RFX3"};
            for (int u = 0; u < 3 && u < base::kRackChainMax; ++u)
            {
                const auto ui = static_cast<std::size_t>(u);
                appendChainFxSlots(pending, domain::ChainTarget::Rack, 0, u, scene.bus.deviceChain[ui],
                                   kRackFxBases[ui], kRackFxGroups[ui], kRackFxPrefix[ui]);
            }
            commitSyntheticSlots(pending);
            view.slots = slots;
            return &view;
        }

        if (layer == static_cast<int>(gui::screens::MotionLayer::Send))
        {
            std::vector<PendingSlot> pending;
            pending.reserve(28);
            pending.push_back({"project.sendVolume", "SEND", "SEND A VOL"});
            pending.push_back({"project.sendBVolume", "SEND", "SEND B VOL"});
            static constexpr std::array<params::ParamId, 2> kSendAFxBases{params::ParamId::SendAFx1P1,
                                                                          params::ParamId::SendAFx2P1};
            static constexpr std::array<params::ParamId, 2> kSendBFxBases{params::ParamId::SendBFx1P1,
                                                                          params::ParamId::SendBFx2P1};
            static constexpr std::array<std::string_view, 2> kSendAPrefix{"SA1", "SA2"};
            static constexpr std::array<std::string_view, 2> kSendBPrefix{"SB1", "SB2"};
            for (int u = 0; u < 2 && u < p.sendChainCount(); ++u)
            {
                const auto ui = static_cast<std::size_t>(u);
                appendChainFxSlots(pending, domain::ChainTarget::Send, 0, u, p.sendChainSlot(u), kSendAFxBases[ui],
                                   "SEND A FX", kSendAPrefix[ui]);
            }
            for (int u = 0; u < 2 && u < p.sendBChainCount(); ++u)
            {
                const auto ui = static_cast<std::size_t>(u);
                appendChainFxSlots(pending, domain::ChainTarget::Send, 1, u, p.sendBChainSlot(u), kSendBFxBases[ui],
                                   "SEND B FX", kSendBPrefix[ui]);
            }
            commitSyntheticSlots(pending);
            view.slots = slots;
            return &view;
        }

        // Layer 0 (Track): existing lockable Track slots.
        ownedLabels.clear();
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
                    slots.push_back({s, key, unit == 0 ? std::string_view("FX1") : std::string_view("FX2"), true, {}});
                continue;
            }
            const auto* spec = bySlot[static_cast<std::size_t>(s)];
            if (spec == nullptr)
                continue;
            const bool midiKey = spec->key.substr(0, 5) == "midi.";
            const bool chordNote =
                s >= static_cast<int>(model::LockSlot::Note2) && s <= static_cast<int>(model::LockSlot::Note4);
            if (midiKey != midi || (chordNote && track.type == model::TrackType::As1)) // AS-1 plays one note
                continue;
            slots.push_back({s, spec->key, spec->group, true, {}});
        }
        view.lanes = domain::lockedSlots(pat, t, &view.stepsMask);
        if (addedAt != where())
            added = 0, addedAt = where();
        added &= ~view.lanes; // a lane with a point is a recorded lane
        view.added = added;
        view.slots = slots;
        return &view;
    }

    domain::TrackPattern at(int track) const noexcept
    {
        const int tr = track & (base::kTracks - 1);
        return {sh.scene(), resolvedPattern(tr), tr};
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
    r.addCommand(gui::cmd::kMotionSetLayer,
                 [part](const gui::UiCommand& c)
                 {
                     part->layer = std::clamp(c.a, 0, 2);
                     return true;
                 });
    r.addCommand("motion.clearStep", [part](const gui::UiCommand& c)
                 { return domain::clearLocks(part->sh.bus(), part->at(c.a), c.b, c.c) > 0; });
    r.addCommand("motion.clear",
                 [part](const gui::UiCommand& c)
                 {
                     domain::clearLocks(part->sh.bus(), part->at(c.a), c.b);
                     if (c.b >= 0 && c.b < model::kLockSlotCount)
                         part->added &= ~(std::uint64_t{1} << c.b);
                     return true;
                 });
    r.addCommand("motion.addLane",
                 [part](const gui::UiCommand& c)
                 {
                     if (c.b < 0 || c.b >= model::kLockSlotCount)
                         return false;
                     part->fill(); // the lane list of the current selection
                     part->added |= std::uint64_t{1} << c.b;
                     return true;
                 });
    r.addCommand("motion.confirmClearAll",
                 [part](const gui::UiCommand& c)
                 {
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
                     std::snprintf(line, sizeof line, "Clear the motion of %d parameter%s on track %d, this pattern?",
                                   c.b, c.b == 1 ? "" : "s", track + 1);
                     m.lines.emplace_back(line);
                     m.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"CLEAR", gui::ButtonStyle::Destructive}};
                     m.defaultButton = 0;
                     m.onResult = [part, track](int button)
                     {
                         if (button == 1)
                             part->clearAll(track);
                     };
                     part->sh.ctx.host->showMessage(std::move(m));
                     return true;
                 });
}
} // namespace app::track
