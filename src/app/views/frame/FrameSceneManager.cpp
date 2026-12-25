// FrameArea Scene Manager views and scene/pattern/steps/track copy-paste-swap-focus commands.
#include "app/views/frame/FrameAreaInternal.h"

#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "edit/Commands.h"
#include "viewmodel/TransportView.h"

#include <bit>
#include <cstdio>
#include <memory>
#include <string>

namespace app
{
namespace
{
namespace sc = domain::scenes;
using gui::UiCommand;

class SetScopeOnlyQuiet final : public edit::Command
{
public:
    explicit SetScopeOnlyQuiet(model::PatternScope scope) noexcept : Command(edit::CommandKind::Other), scope_(scope) {}
    std::string_view label() const override { return "PATTERN SCOPE"; }
    void apply(model::Project& p) override { p.settings.patternScope = scope_; }
    std::unique_ptr<edit::Command> inverse(const model::Project& before) const override
    {
        return std::make_unique<SetScopeOnlyQuiet>(before.settings.patternScope);
    }
    void collectChanges(edit::ChangeSet& cs) const override
    {
        cs.add(edit::StructuralChange{edit::Structure::TrackPattern, base::Scope::project(), {}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    model::PatternScope scope_;
};
} // namespace

void registerFrameSceneManager(UiRouter& r, const std::shared_ptr<FrameState>& s)
{
    r.addFrame(
        [s, lastSyncedRack = -1](double now) mutable
        {
            s->nowMs = now;
            if (s->inputBpm)
                s->inputBpm->idle(now); // the panel closed: the tap goes off
            s->follow();
            if (s->ctx.host != nullptr)
            {
                auto& st = s->ctx.host->state();
                if (s->ctx.engine != nullptr)
                {
                    const int playingIdx = s->ctx.engine->feed().scene & (base::kScenes - 1);
                    const viewmodel::RackCursorView cursor{st.focusedScene, st.previewRack, playingIdx};
                    const int effRack = cursor.effectiveRack();
                    if (effRack != lastSyncedRack)
                    {
                        lastSyncedRack = effRack;
                        s->ctx.engine->bridge().control(engine::bridge::ControlId::FocusedRack, 0.0f, false, effRack);
                    }
                }
                if (st.pendingNoticeToast)
                {
                    st.pendingNoticeToast = false;
                    if (! st.notice.view().empty() &&
                        (s->lastDspWarnToastMs < 0 || now - s->lastDspWarnToastMs >= 5000.0))
                    {
                        s->ctx.host->showToast(st.notice.view());
                        s->lastDspWarnToastMs = now;
                    }
                }
            }
        });
    s->selectSaved(); // the project opened before the GUI (resume)
    s->opened = s->ctx.bus->subscribe(
        [w = std::weak_ptr<FrameState>(s)](const edit::ChangeSet& c)
        {
            if (auto st = w.lock())
                st->opened_(c);
        });

    const auto sceneOf = [](int at) { return (at / base::kPatterns) & (base::kScenes - 1); };
    const auto patternOf = [](int at) { return at & (base::kPatterns - 1); };
    const auto showToast = [s](std::string_view msg)
    {
        if (s->ctx.host != nullptr)
            s->ctx.host->showToast(msg);
    };
    const auto hasUnsavedTakeTrack = [s, showToast](int scene, int track) -> bool
    {
        if (const auto* st = s->ctx.state())
        {
            const int curScene = st->focusedScene >= 0 ? (st->focusedScene & (base::kScenes - 1))
                                                       : ((st->scene - 1) & (base::kScenes - 1));
            if (scene == curScene && track >= 0 && track < base::kTracks && st->tracks[frameAt(track)].unsavedTake)
            {
                showToast("Save temporary take before copying");
                return true;
            }
        }
        return false;
    };
    const auto hasUnsavedTakeScene = [s, showToast](int scene) -> bool
    {
        if (const auto* st = s->ctx.state())
        {
            const int curScene = st->focusedScene >= 0 ? (st->focusedScene & (base::kScenes - 1))
                                                       : ((st->scene - 1) & (base::kScenes - 1));
            if (scene == curScene)
                for (int t = 0; t < base::kTracks; ++t)
                    if (st->tracks[frameAt(t)].unsavedTake)
                    {
                        showToast("Save temporary take before copying");
                        return true;
                    }
        }
        return false;
    };
    r.addCommand("scene.queue", [s](const UiCommand& c) { return s->queue(c.a, c.b); });
    r.addCommand("scene.copy",
                 [s, hasUnsavedTakeScene](const UiCommand& c)
                 {
                     if (c.a < 0 || c.a >= base::kScenes || hasUnsavedTakeScene(c.a))
                         return false;
                     if (s->ctx.plugins != nullptr)
                         s->ctx.plugins->snapshotSceneStates(c.a);
                     return s->clip.copyScene(s->project(), c.a);
                 });
    r.addCommand("scene.copyTo",
                 [s, hasUnsavedTakeScene, showToast](const UiCommand& c)
                 {
                     if (c.a < 0 || c.a >= base::kScenes || c.b < 0 || c.b >= base::kScenes || c.a == c.b ||
                         hasUnsavedTakeScene(c.a))
                         return false;
                     if (s->ctx.plugins != nullptr)
                         s->ctx.plugins->snapshotSceneStates(c.a);
                     std::string warning;
                     if (! s->run(sc::copySceneTo(s->project(), c.a, c.b, &warning)))
                         return false;
                     if (! warning.empty())
                         showToast(warning);
                     else
                     {
                         char buf[64]{};
                         std::snprintf(buf, sizeof(buf), "Copied R%02d -> R%02d", c.a + 1, c.b + 1);
                         showToast(buf);
                     }
                     return true;
                 });
    r.addCommand("scene.paste",
                 [s, showToast](const UiCommand& c)
                 {
                     std::string warning;
                     if (! s->run(s->clip.pasteScene(s->project(), c.a, &warning)))
                         return false;
                     if (! warning.empty())
                         showToast(warning);
                     return true;
                 });
    r.addCommand("scene.swap", [s](const UiCommand& c) { return s->run(sc::swapScenes(s->project(), c.a, c.b)); });
    r.addCommand("scene.delete",
                 [s](const UiCommand& c)
                 {
                     if (s->ctx.host != nullptr && s->ctx.host->state().deviceMatrixRack == c.a)
                         s->ctx.host->state().deviceMatrixRack =
                             -1; // the pinned rack is gone: follow the active scene again
                     return s->run(sc::resetScene(s->project(), c.a));
                 });
    r.addCommand("pattern.copy", [s](const UiCommand& c) { return s->clip.copyPattern(s->project(), c.a, c.b); });
    r.addCommand("pattern.paste",
                 [s](const UiCommand& c) { return s->run(s->clip.pastePattern(s->project(), c.a, c.b)); });
    r.addCommand(
        "pattern.swap", [=](const UiCommand& c)
        { return s->run(sc::swapPatterns(s->project(), sceneOf(c.a), patternOf(c.a), sceneOf(c.b), patternOf(c.b))); });
    r.addCommand("pattern.delete",
                 [s](const UiCommand& c) { return s->run(sc::resetPattern(s->project(), c.a, c.b)); });
    constexpr int kByte = 8, kByteMask = 0xFF; // lint-ok: c packs first step << 8 | count
    r.addCommand("steps.copy",
                 [=](const UiCommand& c)
                 {
                     return s->clip.copySteps(s->project(), sceneOf(c.a), patternOf(c.a), c.b,
                                              (c.c >> kByte) & kByteMask, c.c & kByteMask);
                 });
    r.addCommand("steps.paste", [=](const UiCommand& c)
                 { return s->run(s->clip.pasteSteps(s->project(), sceneOf(c.a), patternOf(c.a), c.b, c.c)); });
    r.addCommand("steps.delete",
                 [=](const UiCommand& c)
                 {
                     return s->run(sc::clearSteps(s->project(), sceneOf(c.a), patternOf(c.a), c.b,
                                                  (c.c >> kByte) & kByteMask, c.c & kByteMask));
                 });
    r.addCommand("track.copy",
                 [s, hasUnsavedTakeTrack](const UiCommand& c)
                 {
                     if (c.a < 0 || c.a >= base::kScenes || c.b < 0 || c.b >= base::kTracks ||
                         hasUnsavedTakeTrack(c.a, c.b))
                         return false;
                     if (s->ctx.plugins != nullptr)
                         s->ctx.plugins->snapshotTrackStates(c.a, c.b);
                     return s->clip.copyTrack(s->project(), c.a, c.b, c.c != 0);
                 });
    r.addCommand("track.copyTo",
                 [s, hasUnsavedTakeTrack, showToast](const UiCommand& c)
                 {
                     constexpr int kSlots = base::kScenes * base::kTracks;
                     if (c.a < 0 || c.a >= kSlots || c.b < 0 || c.b >= kSlots)
                         return false;
                     const int srcScene = c.a / base::kTracks, srcTrack = c.a % base::kTracks;
                     const int dstScene = c.b / base::kTracks, dstTrack = c.b % base::kTracks;
                     if ((srcScene == dstScene && srcTrack == dstTrack) || hasUnsavedTakeTrack(srcScene, srcTrack))
                         return false;
                     if (s->ctx.plugins != nullptr)
                         s->ctx.plugins->snapshotTrackStates(srcScene, srcTrack);
                     const bool afsNotice =
                         sc::copyTrackAfsNotice(s->project(), srcScene, srcTrack, dstScene, dstTrack);
                     std::string warning;
                     if (! s->run(sc::copyTrackTo(s->project(), srcScene, srcTrack, dstScene, dstTrack, c.c != 0,
                                                  &warning)))
                         return false;
                     if (! warning.empty())
                         showToast(warning);
                     else
                     {
                         char buf[80]{};
                         std::snprintf(buf, sizeof(buf), "Copied R%02d>T%02d -> R%02d>T%02d%s", srcScene + 1,
                                       srcTrack + 1, dstScene + 1, dstTrack + 1, afsNotice ? " (AFS bypassed)" : "");
                         showToast(buf);
                     }
                     return true;
                 });
    r.addCommand("track.copyToScenes",
                 [s, hasUnsavedTakeTrack, showToast](const UiCommand& c)
                 {
                     constexpr int kSlots = base::kScenes * base::kTracks;
                     if (c.a < 0 || c.a >= kSlots || c.b <= 0 || c.b > 0xFFFF)
                         return false;
                     const int srcScene = c.a / base::kTracks, srcTrack = c.a % base::kTracks;
                     const auto rawMask = static_cast<std::uint16_t>(c.b);
                     const auto targetMask = static_cast<std::uint16_t>(rawMask & ~(std::uint16_t{1} << srcScene));
                     if (targetMask == 0 || hasUnsavedTakeTrack(srcScene, srcTrack))
                         return false;
                     if (s->ctx.plugins != nullptr)
                         s->ctx.plugins->snapshotTrackStates(srcScene, srcTrack);
                     bool afsNotice = false;
                     for (int dstScene = 0; dstScene < base::kScenes; ++dstScene)
                         if ((targetMask & (std::uint16_t{1} << dstScene)) != 0 &&
                             sc::copyTrackAfsNotice(s->project(), srcScene, srcTrack, dstScene, srcTrack))
                         {
                             afsNotice = true;
                             break;
                         }
                     std::string warning;
                     if (! s->run(sc::copyTrackToScenes(s->project(), srcScene, srcTrack, targetMask, c.c != 0,
                                                        &warning)))
                         return false;
                     if (! warning.empty())
                         showToast(warning);
                     else
                     {
                         const int count = std::popcount(targetMask);
                         char buf[80]{};
                         std::snprintf(buf, sizeof(buf), "Copied R%02d>T%02d to %d rack%s%s", srcScene + 1, srcTrack + 1,
                                       count, count == 1 ? "" : "s", afsNotice ? " (AFS bypassed)" : "");
                         showToast(buf);
                     }
                     return true;
                 });
    r.addCommand("track.paste",
                 [s, showToast](const UiCommand& c)
                 {
                     const bool dstOwnedAfs = sc::trackOwnsAfs(s->project(), c.a, c.b);
                     std::string warning;
                     if (! s->run(s->clip.pasteTrack(s->project(), c.a, c.b, c.c != 0, &warning)))
                         return false;
                     if (! warning.empty())
                         showToast(warning);
                     else if (dstOwnedAfs && ! sc::trackOwnsAfs(s->project(), c.a, c.b))
                         showToast("AFS bypassed on destination track");
                     return true;
                 });
    r.addCommand("track.delete",
                 [s](const UiCommand& c) { return s->run(sc::resetTrack(s->project(), c.a, c.b, c.c != 0)); });
    r.addCommand("track.toggleMute",
                 [s](const UiCommand& c)
                 {
                     const int scene = s->current().first;
                     const int track = c.a & (base::kTracks - 1);
                     const bool on = s->project().scenes[frameAt(scene)].tracks[frameAt(track)].mute;
                     const auto scope = base::Scope::ofTrack(base::SceneIndex{scene}, base::TrackIndex{track});
                     return s->run(std::make_unique<edit::SetParam>(params::ParamId::TrackMute, scope, on ? 0.0 : 1.0,
                                                                    edit::Coalesce::No));
                 });
    r.addCommand("track.toggleSolo",
                 [s](const UiCommand& c)
                 {
                     const int scene = s->current().first;
                     const int track = c.a & (base::kTracks - 1);
                     const bool on = s->project().scenes[frameAt(scene)].tracks[frameAt(track)].solo;
                     const auto scope = base::Scope::ofTrack(base::SceneIndex{scene}, base::TrackIndex{track});
                     return s->run(std::make_unique<edit::SetParam>(params::ParamId::TrackSolo, scope, on ? 0.0 : 1.0,
                                                                    edit::Coalesce::No));
                 });
    r.addCommand("track.toggleMuteInRack",
                 [s](const UiCommand& c)
                 {
                     if (c.a < 0 || c.a >= base::kScenes || c.b < 0 || c.b >= base::kTracks)
                         return false;
                     const int scene = c.a;
                     const int track = c.b;
                     const bool on = s->project().scenes[frameAt(scene)].tracks[frameAt(track)].mute;
                     const auto scope = base::Scope::ofTrack(base::SceneIndex{scene}, base::TrackIndex{track});
                     return s->run(std::make_unique<edit::SetParam>(params::ParamId::TrackMute, scope, on ? 0.0 : 1.0,
                                                                    edit::Coalesce::No));
                 });
    r.addCommand("track.toggleSoloInRack",
                 [s](const UiCommand& c)
                 {
                     if (c.a < 0 || c.a >= base::kScenes || c.b < 0 || c.b >= base::kTracks)
                         return false;
                     const int scene = c.a;
                     const int track = c.b;
                     const bool on = s->project().scenes[frameAt(scene)].tracks[frameAt(track)].solo;
                     const auto scope = base::Scope::ofTrack(base::SceneIndex{scene}, base::TrackIndex{track});
                     return s->run(std::make_unique<edit::SetParam>(params::ParamId::TrackSolo, scope, on ? 0.0 : 1.0,
                                                                    edit::Coalesce::No));
                 });
    r.addCommand("scene.focus",
                 [s](const UiCommand& c)
                 {
                     // Sole owner of focusedScene (PR-B): always updates focusedScene and pushes FocusedRack even while
                     // playing; only queue() + state.scene update when stopped so pendingScene queued launch is never
                     // clobbered. Entering a focused rack clears the Global UI-only preview; returning to Global keeps
                     // the preview set by the caller (e.g. RACKS header / BACK) so TRACKS keeps showing that rack
                     // immediately.
                     if (c.a < 0)
                     {
                         int previewRack = -1;
                         if (s->ctx.host != nullptr)
                         {
                             auto& st = s->ctx.host->state();
                             st.focusedScene = -1;
                             if (c.b >= 0 && c.b < base::kScenes)
                                 st.previewRack = c.b;
                             st.deviceMatrixRack = -1;
                             previewRack = st.previewRack;
                         }
                         if (s->ctx.engine != nullptr)
                         {
                             const int playingIdx = s->ctx.engine->feed().scene & (base::kScenes - 1);
                             const viewmodel::RackCursorView cursor{-1, previewRack, playingIdx};
                             s->ctx.engine->bridge().control(engine::bridge::ControlId::FocusedRack, 0.0f, false,
                                                             cursor.effectiveRack());
                         }
                         return true;
                     }
                     const int target = c.a & (base::kScenes - 1);
                     if (s->ctx.host != nullptr)
                     {
                         s->ctx.host->state().focusedScene = target;
                         s->ctx.host->state().previewRack = -1;
                         s->ctx.host->state().deviceMatrixRack = -1;
                     }
                     if (s->ctx.engine != nullptr)
                         s->ctx.engine->bridge().control(engine::bridge::ControlId::FocusedRack, 0.0f, false, target);
                     if (! s->playing())
                     {
                         s->queue(target, s->current().second);
                         if (s->ctx.host != nullptr)
                             s->ctx.host->state().scene = target + 1;
                     }
                     return true;
                 });
    r.addCommand("scene.selectGlobal",
                 [s](const UiCommand& c)
                 {
                     // Sole owner of focusedScene (PR-B): Global View keeps focusedScene = -1, pushes FocusedRack even
                     // while playing, and only queues / updates state.scene when stopped so a pending queued launch is
                     // never clobbered. The UI-only preview follows the target so TRACKS refreshes immediately with
                     // zero focus change.
                     const int target = c.a & (base::kScenes - 1);
                     if (s->ctx.host != nullptr)
                     {
                         s->ctx.host->state().focusedScene = -1;
                         s->ctx.host->state().previewRack = target;
                         s->ctx.host->state().deviceMatrixRack = -1;
                     }
                     if (s->ctx.engine != nullptr)
                     {
                         // DD-P1-06: the FocusedRack push goes through the cursor view (focusedScene = -1, the preview
                         // target), the same single source of truth as the scene.focus global branch.
                         const int playingIdx = s->ctx.engine->feed().scene & (base::kScenes - 1);
                         const viewmodel::RackCursorView cursor{-1, target, playingIdx};
                         s->ctx.engine->bridge().control(engine::bridge::ControlId::FocusedRack, 0.0f, false,
                                                         cursor.effectiveRack());
                     }
                     if (! s->playing())
                     {
                         s->queue(target, s->current().second);
                         if (s->ctx.host != nullptr)
                             s->ctx.host->state().scene = target + 1;
                     }
                     return true;
                 });
    r.addCommand("pattern.cycleScope",
                 [s](const UiCommand&)
                 {
                     const int next = (static_cast<int>(s->project().settings.patternScope) + 1) % 3;
                     s->run(std::make_unique<SetScopeOnlyQuiet>(static_cast<model::PatternScope>(next)));
                     if (s->ctx.host != nullptr)
                         s->ctx.host->state().patternScope = next;
                     return true;
                 });
}
} // namespace app
