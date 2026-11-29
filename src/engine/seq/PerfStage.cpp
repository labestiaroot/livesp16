#include "engine/seq/PerfStage.h"

#include "engine/seq/Sequencer.h"

namespace engine::seq
{
namespace
{
using notes::NoteKind;
using notes::NoteSource;

std::uint8_t roundClamp(float v, int lo, int hi) noexcept
{
    if (! (v == v))
        return static_cast<std::uint8_t>(lo);
    const int i = static_cast<int>(v < 0.0f ? v - 0.5f : v + 0.5f);
    return static_cast<std::uint8_t>(i < lo ? lo : (i > hi ? hi : i));
}

bool isStep(const notes::NoteEvent& e) noexcept
{
    return e.source == NoteSource::Sequencer && (e.kind == NoteKind::On || e.kind == NoteKind::Half);
}

// The router and the sequencer's Off heap as one RepeatSink.
struct Sink
{
    notes::NoteRouter& router;
    Sequencer* seq;
    bool push(const notes::NoteEvent& e) noexcept { return router.push(e); }
    std::int32_t newNoteId() noexcept { return router.newNoteId(); }
    void scheduleOff(int track, std::int32_t id, std::int64_t at) noexcept
    {
        if (seq != nullptr)
            seq->scheduleOff(track, id, at, router);
    }
};
static_assert(RepeatSink<Sink>);
} // namespace

void PerfStage::setRetrig(int scene, int track, int count, int speedIndex) noexcept
{
    auto& s = tracks_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)];
    s.count = static_cast<std::uint8_t>(count < 1 ? 1 : (count > kMaxRetrigCount ? kMaxRetrigCount : count));
    s.speedIndex = static_cast<std::uint8_t>(speedIndex < 0 ? 0 : (speedIndex >= kRetrigSpeeds ? kRetrigSpeeds - 1 : speedIndex));
}

RetrigSpec PerfStage::specOf(int scene, const notes::NoteEvent& step) const noexcept
{
    RetrigSpec s = trackRetrig(scene, step.track);
    if (step.locks != nullptr && step.locks->values != nullptr)
    {
        float v = 0.0f;
        if (step.locks->get(kLockSlotRetrigCount, v))
            s.count = roundClamp(v, 1, kMaxRetrigCount);
        if (step.locks->get(kLockSlotRetrigSpeed, v))
            s.speedIndex = roundClamp(v, 0, kRetrigSpeeds - 1);
    }
    return s;
}

// An On hit of `e.track` stops the other tracks of its choke group (TRK-020): their repeats due before it still fire,
// the rest are cancelled.
void PerfStage::cutGroup(const notes::NoteRouter& router, int scene, const notes::NoteEvent& e) noexcept
{
    const int t = e.track & kTrackMask;
    const int group = router.settings(scene, t).chokeGroup;
    if (group == 0)
        return;
    const std::uint32_t others = router.chokeMask(scene, group) & ~(1u << t) & retrig.pendingMask();
    for (std::uint32_t m = others; m != 0; m &= m - 1)
        retrig.cancel(__builtin_ctz(m));
}

void PerfStage::process(const BlockContext& ctx, const BlockBuffers::Timing& timing, notes::NoteRouter& router) noexcept
{
    emitted_ = 0;
    armedAt_.fill(-1);
    const int scene = timing.scene & kSceneMask;
    // A scene switch replaces the tracks (their sources follow the new scene): the old scene's ratchets end at the
    // switch (our choice) — at the boundary frame when it falls inside this block, else at the block start.
    int sceneCut = -1;
    if (scene != scene_)
    {
        scene_ = scene;
        sceneCut = timing.boundary.has ? timing.boundary.frame : 0;
    }
    if (! ctx.playing || ctx.stoppedThisBlock)
    {
        retrig.cancelAll(); // STOP / pause end every ratchet (the sequencer flushes the Offs of those that sounded)
        retrig.endBlock();
        return;
    }
    if (ctx.startedThisBlock)
        retrig.cancelAll();

    // The block's step and choke points, in frame order (stable: push order within a frame). The pending events are
    // the sequencer's steps and the live hits; repeats pushed below land after this snapshot.
    const auto events = router.pendingEvents();
    const auto count = events.size();
    std::array<std::uint8_t, notes::NoteRouter::kMaxEvents> order; // written before read
    int n = 0;
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto& e = events[i];
        const bool step = isStep(e);
        if (! step && e.kind != NoteKind::On && e.kind != NoteKind::Choke)
            continue;
        if (! step && retrig.pendingMask() == 0)
            continue; // nothing to choke
        int j = n++;
        while (j > 0 && events[order[static_cast<std::size_t>(j - 1)]].frame > e.frame)
        {
            order[static_cast<std::size_t>(j)] = order[static_cast<std::size_t>(j - 1)];
            --j;
        }
        order[static_cast<std::size_t>(j)] = static_cast<std::uint8_t>(i);
    }

    Sink sink {router, seq_};
    const double stepSamples = stepSamplesAt(ctx.sampleRate > 0.0 ? ctx.sampleRate : sampleRate_, ctx.bpm);
    const int routerScene = router.scene();
    auto cutScene = [&] {
        for (std::uint32_t m = retrig.pendingMask(); m != 0; m &= m - 1)
            emitted_ += retrig.emitUntil(__builtin_ctz(m), sceneCut, sink);
        retrig.cancelAll();
        sceneCut = -1;
    };
    for (int k = 0; k < n; ++k)
    {
        // A copy: the pushes below may append to the router's pending list.
        const notes::NoteEvent e = router.pendingEvents()[order[static_cast<std::size_t>(k)]];
        const int t = e.track & kTrackMask;
        if (sceneCut >= 0 && e.frame >= sceneCut)
            cutScene(); // the old pattern's steps come before the boundary, the new scene's from it on
        if (e.kind == NoteKind::Choke)
        {
            emitted_ += retrig.emitUntil(t, e.frame, sink);
            retrig.cancel(t);
            continue;
        }
        if (e.kind == NoteKind::On && retrig.pendingMask() != 0)
        {
            // Repeats of the other group members due before this hit still fire (the router chokes them in order).
            const int group = router.settings(routerScene, t).chokeGroup;
            if (group != 0)
                for (std::uint32_t m = router.chokeMask(routerScene, group) & ~(1u << t) & retrig.pendingMask(); m != 0;
                     m &= m - 1)
                    emitted_ += retrig.emitUntil(__builtin_ctz(m), e.frame, sink);
            cutGroup(router, routerScene, e);
        }
        if (isStep(e))
        {
            emitted_ += retrig.emitUntil(t, e.frame, sink); // the previous step's repeats before this one
            const std::int64_t gate = seq_ != nullptr && e.noteId != notes::kNoNote ? seq_->gateFrames(e) : 0;
            const std::int64_t first = retrig.onStep(e, specOf(scene_, e), stepSamples, gate);
            if (first >= 0 && gate > 0)
                seq_->clampOff(e.noteId, first); // the step's own note ends at its first repeat at the latest
            armedAt_[static_cast<std::size_t>(t)] = static_cast<std::int8_t>(e.frame);
        }
    }
    if (sceneCut >= 0)
        cutScene();
    emitted_ += retrig.emitBlock(sink);
}

void PerfStage::afterRouter(const notes::NoteRouter& router) noexcept
{
    if (emitted_ == 0 || retrig.pendingMask() == 0)
        return;
    const int scene = router.scene();
    for (const auto& e : router.blockEvents())
    {
        if (e.source != NoteSource::Retrigger || e.kind != NoteKind::On)
            continue;
        const int t = e.track & kTrackMask;
        const int group = router.settings(scene, t).chokeGroup;
        if (group == 0)
            continue;
        for (std::uint32_t m = router.chokeMask(scene, group) & ~(1u << t) & retrig.pendingMask(); m != 0; m &= m - 1)
        {
            const int u = __builtin_ctz(m);
            if (armedAt_[static_cast<std::size_t>(u)] <= e.frame) // re-armed after this repeat: keep
                retrig.cancel(u);
        }
    }
}
} // namespace engine::seq
