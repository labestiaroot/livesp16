// SEQUENCE (sequence/Commands.md): view "sequence" (the selected track's cells of the current pattern, the playing
// step) and the commands seq.shift, seq.confirmClear, seq.quantize over
// domain/StepEdits.
#include "app/EngineHost.h"
#include "app/SurfaceHost.h"
#include "app/views/track/TrackShared.h"

#include "domain/Performer.h"
#include "domain/SliceEdits.h"
#include "domain/StepEdits.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/sequence/SequenceView.h"
#include "model/Project.h"
#include "model/TrackLoop.h"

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

    int resolvedPattern(int track) const noexcept
    {
        const int tr = track & (base::kTracks - 1);
        return sh.ctx.surface != nullptr ? sh.ctx.surface->router().steps().editPatternFor(sh.scene(), tr)
                                         : sh.pattern();
    }

    const gui::screens::SequenceView* fill()
    {
        const auto& p = sh.project();
        const auto& scene = p.scenes[static_cast<std::size_t>(sh.scene())];
        const int t = sh.track();
        const int patIdx = resolvedPattern(t);
        const auto& pat = scene.patterns[static_cast<std::size_t>(patIdx)];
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
        const auto grid = model::trackloop::makeGrid(pat.trackLoops, t, view.length);
        if (grid.isOwn)
        {
            view.playStep = 0;
            view.playFraction = 0.0f;
            engine::UiFeed liveFeed{};
            const engine::UiFeed* feed = sh.ctx.frameFeed;
            if (feed == nullptr && sh.ctx.engine != nullptr)
            {
                liveFeed = sh.ctx.engine->feed();
                feed = &liveFeed;
            }
            const bool patPlaying =
                feed != nullptr &&
                (feed->pattern == patIdx ||
                 (sh.ctx.surface != nullptr && sh.ctx.surface->performer().activePatternFor(sh.scene(), t) == patIdx));
            if (feed != nullptr && feed->playing && feed->ppq >= 0.0 &&
                static_cast<int>(feed->focusedRack) == sh.scene() && patPlaying)
            {
                const double heardPpq =
                    (feed->heardPpq > 0.0 || feed->patternStartPpq > 0.0) ? feed->heardPpq : feed->ppq;
                const double relPpq = heardPpq - feed->focusedTrackOriginPpq;
                const int ownStep = model::trackloop::stepAt(grid, relPpq);
                view.playStep = ownStep + 1;
                const double sPpq = grid.stepPpq > 0.0 ? grid.stepPpq : 0.25;
                const double per =
                    grid.periodPpq > 0.0 ? grid.periodPpq : static_cast<double>(std::max(1, grid.len)) * sPpq;
                const std::int64_t cycle = model::trackloop::floorDivNear(relPpq, per);
                const double inCycle = relPpq - static_cast<double>(cycle) * per;
                const std::int64_t k = std::clamp<std::int64_t>(model::trackloop::floorDivNear(inCycle, sPpq), 0,
                                                                std::max<std::int64_t>(1, grid.pointsPerPeriod) - 1);
                const double frac = (inCycle - static_cast<double>(k) * sPpq) / sPpq;
                view.playFraction = static_cast<float>(std::clamp(frac, 0.0, 1.0));
            }
        }
        else
            view.playStep = sh.playStep(view.length, &view.playFraction);
        const auto ti = static_cast<std::size_t>(t);
        const auto span = model::trackloop::effectiveLoop(static_cast<int>(pat.trackLoops.start[ti]),
                                                          static_cast<int>(pat.trackLoops.length[ti]), view.length);
        view.trackLoopStart = span.start;
        view.trackLoopLen = span.len;
        const auto rate = pat.trackLoops.rate[ti];
        view.trackRate = static_cast<std::uint8_t>(rate) <= static_cast<std::uint8_t>(model::TrackRate::Div4)
                             ? static_cast<int>(rate)
                             : static_cast<int>(model::TrackRate::Div16);
        const auto reset = pat.trackLoops.reset;
        view.phaseReset = static_cast<std::uint8_t>(reset) <= static_cast<std::uint8_t>(model::PhaseReset::Bars16)
                              ? static_cast<int>(reset)
                              : static_cast<int>(model::PhaseReset::Free);
        view.trackCond = static_cast<std::uint8_t>(pat.stepExtras.trackCond[ti]);
        view.trackProb = pat.stepExtras.trackProb[ti];
        view.hasTrackDefaults = true;
        for (int s = 0; s < base::kStepsPerPattern; ++s)
        {
            const auto si = static_cast<std::size_t>(s);
            view.stepCond[si] = static_cast<std::uint8_t>(pat.stepExtras.effectiveCond(s, t));
            view.stepProb[si] = pat.stepExtras.effectiveProb(s, t);
        }
        bool canRand = false;
        if (sh.ctx.surface != nullptr)
            canRand = sh.ctx.surface->performer().canRandomizeSlices(sh.scene(), patIdx, t);
        else if (scene.tracks[ti].type == model::TrackType::Sample &&
                 domain::slice::sliceCount(scene.tracks[ti].slices) >= 2)
        {
            for (int s = 0; s < view.length; ++s)
            {
                const auto trig = cells[static_cast<std::size_t>(s)].trig;
                if (trig == model::Trig::Full || trig == model::Trig::Half)
                {
                    canRand = true;
                    break;
                }
            }
        }
        view.canRandomizeSlices = canRand;
        return &view;
    }

    domain::TrackPattern at(int track) const noexcept
    {
        const int tr = track & (base::kTracks - 1);
        return {sh.scene(), resolvedPattern(tr), tr};
    }

    domain::TrackPattern resolveEdit(int trackArg) const noexcept
    {
        const int tr = (trackArg >= 0 ? trackArg : sh.track()) & (base::kTracks - 1);
        return {sh.scene(), resolvedPattern(tr), tr};
    }

    template <class Fn> auto withPerformer(Fn&& fn) const
    {
        if (sh.ctx.surface != nullptr)
            return fn(sh.ctx.surface->performer());
        domain::Performer perf(sh.bus(), nullptr);
        return fn(perf);
    }

    bool confirmClear(const gui::UiCommand& c)
    {
        const auto where = at(c.a);
        const int bar = std::clamp(c.b, 0, 3);
        const std::uint32_t mask = c.c != 0 ? static_cast<std::uint32_t>(c.c) : 0xFFFFu;
        const auto steps = domain::barSteps(bar, mask);
        const auto& pat = sh.project()
                              .scenes[static_cast<std::size_t>(where.scene)]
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
        m.onResult = [run](int button)
        {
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
    r.addView(params::RouteId::Sequence, [part] { return static_cast<const void*>(part->fill()); });
    r.addCommand("seq.shift",
                 [part](const gui::UiCommand& c)
                 {
                     domain::shiftSteps(part->sh.bus(), part->at(c.a), c.b < 0 ? -1 : std::clamp(c.b, 0, 3), c.c);
                     return true;
                 });
    r.addCommand("seq.confirmClear", [part](const gui::UiCommand& c) { return part->confirmClear(c); });
    r.addCommand("seq.quantize",
                 [part](const gui::UiCommand& c)
                 {
                     const std::uint32_t mask = c.c != 0 ? static_cast<std::uint32_t>(c.c) : 0xFFFFu;
                     domain::quantizeOffsets(part->sh.bus(), part->at(c.a),
                                             domain::barSteps(std::clamp(c.b, 0, 3), mask));
                     return true;
                 });
    r.addCommand("seq.randomizeSlices",
                 [part](const gui::UiCommand& c)
                 {
                     const auto where = part->resolveEdit(c.a);
                     const int n =
                         part->withPerformer([&](domain::Performer& perf)
                                             { return perf.randomizeSlices(where.scene, where.pattern, where.track); });
                     if (n <= 0)
                         return false;
                     char msg[64];
                     std::snprintf(msg, sizeof msg, "Randomized %d slices", n);
                     part->sh.toast(msg);
                     return true;
                 });
    r.addCommand("seq.setStepCond",
                 [part](const gui::UiCommand& c)
                 {
                     const auto where = part->resolveEdit(c.a);
                     const auto cond =
                         static_cast<model::StepCondition>(std::clamp(c.c, 0, model::kStepConditionCount - 1));
                     if (c.b < 0)
                         return part->withPerformer(
                             [&](domain::Performer& perf)
                             { return perf.setTrackCondition(where.scene, where.pattern, where.track, cond); });
                     if (c.b >= base::kStepsPerPattern)
                         return false;
                     return part->withPerformer(
                         [&](domain::Performer& perf)
                         { return perf.setStepCondition(where.scene, where.pattern, where.track, c.b, cond); });
                 });
    r.addCommand("seq.setStepProb",
                 [part](const gui::UiCommand& c)
                 {
                     const auto where = part->resolveEdit(c.a);
                     const auto prob = static_cast<std::uint8_t>(std::clamp(c.c, 0, 100));
                     if (c.b < 0)
                         return part->withPerformer(
                             [&](domain::Performer& perf)
                             { return perf.setTrackProbability(where.scene, where.pattern, where.track, prob); });
                     if (c.b >= base::kStepsPerPattern)
                         return false;
                     return part->withPerformer(
                         [&](domain::Performer& perf)
                         { return perf.setStepProbability(where.scene, where.pattern, where.track, c.b, prob); });
                 });
    r.addCommand("seq.setPhaseReset",
                 [part](const gui::UiCommand& c)
                 {
                     const auto where = part->resolveEdit(-1);
                     const auto reset = static_cast<model::PhaseReset>(
                         std::clamp(c.a, 0, static_cast<int>(model::PhaseReset::Bars16)));
                     return part->withPerformer([&](domain::Performer& perf)
                                                { return perf.setPhaseReset(where.scene, where.pattern, reset); });
                 });
    r.addCommand("seq.setTrackRate",
                 [part](const gui::UiCommand& c)
                 {
                     const auto where = part->resolveEdit(c.a);
                     const auto rate =
                         static_cast<model::TrackRate>(std::clamp(c.b, 0, static_cast<int>(model::TrackRate::Div4)));
                     return part->withPerformer(
                         [&](domain::Performer& perf)
                         { return perf.setTrackRate(where.scene, where.pattern, where.track, rate); });
                 });
    r.addCommand("seq.setTrackLoop",
                 [part](const gui::UiCommand& c)
                 {
                     const auto where = part->resolveEdit(c.a);
                     const int start = std::clamp(c.b, 0, base::kStepsPerPattern - 1);
                     const int len = std::clamp(c.c, 0, base::kStepsPerPattern);
                     return part->withPerformer(
                         [&](domain::Performer& perf)
                         { return perf.setTrackLoop(where.scene, where.pattern, where.track, start, len); });
                 });
}
} // namespace app::track
