// SEQUENCE (sequence/Commands.md): view "sequence" (the selected track's cells of the current pattern, the playing
// step) and the commands seq.showBar, seq.triggerType, seq.shift, seq.confirmClear, seq.quantize over
// domain/StepEdits.
#include "app/views/track/TrackShared.h"

#include "domain/StepEdits.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/sequence/SequenceView.h"
#include "model/Project.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>

namespace app::track
{
namespace
{
using gui::StepKind;

gui::StepKind kindOf(model::Trig t) noexcept
{
    switch (t)
    {
    case model::Trig::Full:
        return StepKind::Full;
    case model::Trig::Half:
        return StepKind::Half;
    case model::Trig::Param:
        return StepKind::Param;
    case model::Trig::Off:
        break;
    }
    return StepKind::Empty;
}

struct SequencePart
{
    explicit SequencePart(Shared& s) : sh(s) {}
    Shared& sh;
    gui::screens::SequenceView view;

    const gui::screens::SequenceView* fill()
    {
        const auto& p = sh.project();
        const auto& scene = p.scenes[static_cast<std::size_t>(sh.scene())];
        const auto& pat = scene.patterns[static_cast<std::size_t>(sh.pattern())];
        const int t = sh.track();
        const auto& seq = scene.tracks[static_cast<std::size_t>(t)].seq;
        view.length = std::clamp(pat.length, base::kMinPatternSteps, base::kStepsPerPattern);
        const auto& cells = pat.cells[static_cast<std::size_t>(t)];
        for (int s = 0; s < base::kStepsPerPattern; ++s)
        {
            const auto& c = cells[static_cast<std::size_t>(s)];
            auto& v = view.cells[static_cast<std::size_t>(s)];
            v = {};
            v.kind = kindOf(c.trig);
            v.offset24 = c.offset;
            v.retrigCount = c.retrig > 0 ? c.retrig : seq.retriggerCount;
            v.retrigSpeed = seq.retriggerSpeed;
        }
        for (const auto& l : pat.locks) // sorted by step: one pass
        {
            if (l.track != t)
                continue;
            auto& v = view.cells[l.step & (base::kStepsPerPattern - 1)];
            v.locked = true;
            const int value = static_cast<int>(std::lround(l.value));
            if (l.slot == model::LockSlot::Offset)
                v.offset24 = value;
            else if (l.slot == model::LockSlot::RetriggerCount)
                v.retrigCount = value;
            else if (l.slot == model::LockSlot::RetriggerSpeed)
                v.retrigSpeed = value;
        }
        view.playStep = sh.playStep(view.length, &view.playFraction);
        return &view;
    }

    domain::TrackPattern at(int track) const noexcept
    {
        return {sh.scene(), sh.pattern(), track & (base::kTracks - 1)};
    }

    bool confirmClear(const gui::UiCommand& c)
    {
        const auto where = at(c.a);
        const int bar = std::clamp(c.b, 0, 3);
        const std::uint32_t mask = c.c != 0 ? static_cast<std::uint32_t>(c.c) : 0xFFFFu;
        const auto steps = domain::barSteps(bar, mask);
        const auto& pat = sh.project().scenes[static_cast<std::size_t>(where.scene)]
                              .patterns[static_cast<std::size_t>(where.pattern)];
        const int n = domain::countTriggers(pat, where.track, steps);
        if (n == 0)
            return false;
        auto run = [this, where, steps] { domain::clearTriggers(sh.bus(), where, steps); };
        if (sh.ctx.host == nullptr) // no shell to ask (tests, the console): the question is answered CLEAR
        {
            run();
            return true;
        }
        gui::MessageRequest m;
        m.icon = gui::glyph::Kind::Caution;
        m.title = "CLEAR TRIGGERS";
        char line[96];
        std::snprintf(line, sizeof line, "Clear %d trigger%s on track %d, bar %d?", n, n == 1 ? "" : "s",
                      where.track + 1, bar + 1);
        m.lines.emplace_back(line);
        m.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"CLEAR", gui::ButtonStyle::Destructive}};
        m.defaultButton = 0; // CANCEL is the default of a destructive question
        m.onResult = [run](int button) {
            if (button == 1)
                run();
        };
        sh.ctx.host->showMessage(std::move(m));
        return true;
    }
};
} // namespace

void registerSequence(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<SequencePart>(sh);
    r.addView("sequence", [part] { return static_cast<const void*>(part->fill()); });
    r.addCommand("seq.showBar", [part](const gui::UiCommand& c) {
        part->sh.shownBar = std::clamp(c.a, 0, 3);
        if (part->sh.ctx.host != nullptr)
            part->sh.ctx.host->state().shownBar = part->sh.shownBar;
        return true;
    });
    r.addCommand("seq.triggerType", [part](const gui::UiCommand& c) {
        static constexpr model::Trig kTypes[] = {model::Trig::Full, model::Trig::Half, model::Trig::Param};
        part->sh.entryType = kTypes[std::clamp(c.a, 0, 2)];
        return true;
    });
    r.addCommand("seq.shift", [part](const gui::UiCommand& c) {
        domain::shiftSteps(part->sh.bus(), part->at(c.a), c.b < 0 ? -1 : std::clamp(c.b, 0, 3), c.c);
        return true;
    });
    r.addCommand("seq.confirmClear", [part](const gui::UiCommand& c) { return part->confirmClear(c); });
    r.addCommand("seq.quantize", [part](const gui::UiCommand& c) {
        const std::uint32_t mask = c.c != 0 ? static_cast<std::uint32_t>(c.c) : 0xFFFFu;
        domain::quantizeOffsets(part->sh.bus(), part->at(c.a), domain::barSteps(std::clamp(c.b, 0, 3), mask));
        return true;
    });
}
} // namespace app::track
