#include "engine/seq/ScenePatternSwitcher.h"

#include <cmath>

namespace engine::seq
{
namespace
{
constexpr double kEps = 1e-9; // quarter notes: double rounding of exact grid positions

bool validScene(int i) noexcept
{
    return i >= 0 && i < kScenes;
}
bool validTrack(int i) noexcept
{
    return i >= 0 && i < kTracks;
}
bool validPattern(int i) noexcept
{
    return i >= 0 && i < kPatterns;
}
} // namespace

void ScenePatternSwitcher::reset() noexcept
{
    state_ = {0, 0, -1, -1, 0.0};
    previous_ = state_;
    applyBpm_ = atPassEnd_ = false;
    switchable_ = true;
    continue_ = false;
    followBpm_ = true;
    masksDirty_ = true;
    unit_ = SwitchUnit::Pattern;
    sceneBpm_.fill(0.0f);
    for (auto& scene : length_)
        for (auto& l : scene)
            l = kDefaultLength;
    for (int s = 0; s < kScenes; ++s)
        for (int p = 0; p < kPatterns; ++p)
            mute_[s][p] = solo_[s][p] = 0;
    for (auto& row : activeTrackPattern_)
        row.fill(0);
    for (auto& row : queuedTrackPattern_)
        row.fill(-1);
    scopedPendingTrackMask_.fill(0);
    scopedPendingScenesMask_ = 0;
    playingRacksMask_ = 0xFFFFu;
    ++patternVersion_;
    ++mapGeneration_;
    lastSwitchFrame_ = 0;
    armedRackMuteMask_ = 0;
    armedTrackMuteMask_.fill(0);
    lastWrapPpq_ = -1.0;
}

void ScenePatternSwitcher::request(int scene, int pattern, bool applyBpm) noexcept
{
    if (! switchable_ || ! validScene(scene) || ! validPattern(pattern))
        return; // SCN-023 / SCN-051: ignored while switching is blocked
    if (scene == state_.scene && pattern == state_.pattern)
    {
        cancel(); // the current pattern again (SCN-021); stopped: nothing to do
        return;
    }
    state_.pendingScene = static_cast<std::int8_t>(scene);
    state_.pendingPattern = static_cast<std::int8_t>(pattern);
    applyBpm_ = applyBpm;
    atPassEnd_ = false;
}

void ScenePatternSwitcher::requestAtPassEnd(int scene, int pattern) noexcept
{
    request(scene, pattern, false);
    atPassEnd_ = state_.pendingPattern >= 0;
}

void ScenePatternSwitcher::cancel() noexcept
{
    state_.pendingScene = state_.pendingPattern = -1;
    applyBpm_ = false;
    atPassEnd_ = false;
    cancelScoped(model::PatternScope::Global, 0, 0);
}

void ScenePatternSwitcher::installScenePatterns(int scene, std::uint8_t scenePattern,
                                                const std::array<std::uint8_t, kTracks>& trackPatterns) noexcept
{
    if (! validScene(scene))
        return;
    const auto si = static_cast<std::size_t>(scene);
    const std::uint8_t fallback = validPattern(scenePattern) ? scenePattern : std::uint8_t{0};
    for (int t = 0; t < kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        const std::uint8_t p = trackPatterns[ti];
        activeTrackPattern_[si][ti] = validPattern(p) ? p : fallback;
    }
    ++patternVersion_;
    ++mapGeneration_;
}

void ScenePatternSwitcher::requestForScope(model::PatternScope scope, int scene, int track, int pattern) noexcept
{
    if (! switchable_ || ! validPattern(pattern))
        return;
    const auto pat = static_cast<std::int8_t>(pattern);
    constexpr auto kAllTracksMask = static_cast<std::uint16_t>((1u << kTracks) - 1u);
    constexpr auto kAllScenesMask = static_cast<std::uint16_t>((1u << kScenes) - 1u);
    switch (scope)
    {
    case model::PatternScope::Global:
        for (auto& row : queuedTrackPattern_)
            row.fill(pat);
        scopedPendingTrackMask_.fill(kAllTracksMask);
        scopedPendingScenesMask_ = kAllScenesMask;
        break;
    case model::PatternScope::Scene:
        if (! validScene(scene))
            return;
        queuedTrackPattern_[static_cast<std::size_t>(scene)].fill(pat);
        scopedPendingTrackMask_[static_cast<std::size_t>(scene)] = kAllTracksMask;
        scopedPendingScenesMask_ = static_cast<std::uint16_t>(scopedPendingScenesMask_ | (1u << scene));
        break;
    case model::PatternScope::Track:
        if (! validScene(scene) || ! validTrack(track))
            return;
        queuedTrackPattern_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)] = pat;
        scopedPendingTrackMask_[static_cast<std::size_t>(scene)] =
            static_cast<std::uint16_t>(scopedPendingTrackMask_[static_cast<std::size_t>(scene)] | (1u << track));
        scopedPendingScenesMask_ = static_cast<std::uint16_t>(scopedPendingScenesMask_ | (1u << scene));
        break;
    }
    ++mapGeneration_;
}

void ScenePatternSwitcher::cancelScoped(model::PatternScope scope, int scene, int track) noexcept
{
    switch (scope)
    {
    case model::PatternScope::Global:
        for (auto& row : queuedTrackPattern_)
            row.fill(-1);
        scopedPendingTrackMask_.fill(0);
        scopedPendingScenesMask_ = 0;
        break;
    case model::PatternScope::Scene:
        if (! validScene(scene))
            return;
        queuedTrackPattern_[static_cast<std::size_t>(scene)].fill(-1);
        scopedPendingTrackMask_[static_cast<std::size_t>(scene)] = 0;
        scopedPendingScenesMask_ = static_cast<std::uint16_t>(scopedPendingScenesMask_ & ~(1u << scene));
        break;
    case model::PatternScope::Track:
        if (! validScene(scene) || ! validTrack(track))
            return;
        {
            const auto si = static_cast<std::size_t>(scene);
            queuedTrackPattern_[si][static_cast<std::size_t>(track)] = -1;
            scopedPendingTrackMask_[si] = static_cast<std::uint16_t>(scopedPendingTrackMask_[si] & ~(1u << track));
            if (scopedPendingTrackMask_[si] == 0)
                scopedPendingScenesMask_ = static_cast<std::uint16_t>(scopedPendingScenesMask_ & ~(1u << scene));
        }
        break;
    }
    ++mapGeneration_;
}

std::uint8_t ScenePatternSwitcher::activePatternFor(int scene, int track) const noexcept
{
    if (! validScene(scene) || ! validTrack(track))
        return 0;
    return activeTrackPattern_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)];
}

std::int8_t ScenePatternSwitcher::queuedPatternFor(int scene, int track) const noexcept
{
    if (! validScene(scene) || ! validTrack(track))
        return -1;
    return queuedTrackPattern_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)];
}

std::uint16_t ScenePatternSwitcher::applyScopedQueue() noexcept
{
    std::uint16_t switchedMask = 0;
    for (std::uint32_t m = scopedPendingScenesMask_; m != 0; m &= m - 1)
    {
        const int s = __builtin_ctz(m);
        const auto si = static_cast<std::size_t>(s);
        bool sceneSwitched = false;
        for (std::uint32_t tm = scopedPendingTrackMask_[si]; tm != 0; tm &= tm - 1)
        {
            const int t = __builtin_ctz(tm);
            const auto ti = static_cast<std::size_t>(t);
            const std::int8_t q = queuedTrackPattern_[si][ti];
            if (q >= 0 && validPattern(q))
            {
                activeTrackPattern_[si][ti] = static_cast<std::uint8_t>(q);
                sceneSwitched = true;
            }
            queuedTrackPattern_[si][ti] = -1;
        }
        if (sceneSwitched)
            switchedMask = static_cast<std::uint16_t>(switchedMask | (1u << (si & (kScenes - 1))));
        scopedPendingTrackMask_[si] = 0;
    }
    scopedPendingScenesMask_ = 0;
    ++patternVersion_;
    ++mapGeneration_;
    return switchedMask;
}

void ScenePatternSwitcher::applyQueue(float value) noexcept
{
    const int v = static_cast<int>(value < 0.0f ? value - 0.5f : value + 0.5f);
    switch (v)
    {
    case kQueueCancel:
        cancel();
        return;
    case kQueueBlock:
        setSwitchable(false);
        return;
    case kQueueUnblock:
        setSwitchable(true);
        return;
    default:
        break;
    }
    if (v < 0 || v >= 2 * kQueueApplyBpm)
        return;
    const int target = v & (kQueueApplyBpm - 1);
    request(target / kPatterns, target % kPatterns, (v & kQueueApplyBpm) != 0);
}

void ScenePatternSwitcher::setSwitchable(bool on) noexcept
{
    switchable_ = on;
}

void ScenePatternSwitcher::setUnit(SwitchUnit u) noexcept
{
    unit_ = u;
}

void ScenePatternSwitcher::setContinue(bool on) noexcept
{
    continue_ = on;
}

void ScenePatternSwitcher::setSceneBpm(int scene, float bpm) noexcept
{
    if (validScene(scene))
        sceneBpm_[static_cast<std::size_t>(scene)] = bpm > 0.0f ? bpm : 0.0f;
}

void ScenePatternSwitcher::setFollowSceneBpm(bool on) noexcept
{
    followBpm_ = on;
}

void ScenePatternSwitcher::setPatternLength(int scene, int pattern, int steps) noexcept
{
    if (! validScene(scene) || ! validPattern(pattern))
        return;
    length_[scene][pattern] = static_cast<std::uint8_t>(steps < 1 ? 1 : (steps > kMaxSteps ? kMaxSteps : steps));
    ++patternVersion_; // W9: a length edit is a pattern-grid change — Sequencer::syncPatternsFrom re-syncs cleanly
}

void ScenePatternSwitcher::setPatternMuteSolo(int scene, int pattern, std::uint16_t mute, std::uint16_t solo) noexcept
{
    if (! validScene(scene) || ! validPattern(pattern))
        return;
    if (mute_[scene][pattern] == mute && solo_[scene][pattern] == solo)
        return;
    mute_[scene][pattern] = mute;
    solo_[scene][pattern] = solo;
    ++patternVersion_; // W9: a mask edit is a pattern-grid change — Sequencer::syncPatternsFrom re-syncs cleanly
    if (scene == state_.scene && pattern == state_.pattern)
        masksDirty_ = true; // an edit of the playing pattern: the mixer hears it at the next block start
}

void ScenePatternSwitcher::setArmedMutes(std::uint16_t rackMask,
                                         const std::array<std::uint16_t, base::kRacks>& trackMask) noexcept
{
    armedRackMuteMask_ = rackMask;
    armedTrackMuteMask_ = trackMask;
}

bool ScenePatternSwitcher::hasArmedMutes() const noexcept
{
    if (armedRackMuteMask_ != 0u)
        return true;
    for (const auto m : armedTrackMuteMask_)
        if (m != 0u)
            return true;
    return false;
}

double ScenePatternSwitcher::nextBoundary(double p0) const noexcept
{
    const double start = state_.patternStartPpq;
    const double lenQ = lengthQuarters(state_.scene, state_.pattern);
    const SwitchUnit u = atPassEnd_ ? SwitchUnit::Pattern : unit_;
    if (u == SwitchUnit::Off)
        return p0 > start ? p0 : start; // the next block start
    const double unit = unitQuarters(u, lenQ);
    double k = std::ceil((p0 - start) / unit - kEps);
    if (k < 0.0)
        k = 0.0;
    const double b = start + k * unit;
    return b > start + lenQ ? start + lenQ : b; // BEAT / BAR: a pattern ends its last beat or bar early
}

void ScenePatternSwitcher::switchTo(double at, int frame, SwitchResult& r) noexcept
{
    const int scene = state_.pendingScene, pattern = state_.pendingPattern;
    double& start = state_.patternStartPpq;
    if (continue_)
    {
        // SCN-025 CONTINUE: the step position within the pass, kept modulo the new length.
        double pos = at - start;
        pos = pos > 0.0 ? std::fmod(pos, lengthQuarters(state_.scene, state_.pattern)) : 0.0;
        pos = std::fmod(pos, lengthQuarters(scene, pattern));
        start = at - pos;
    }
    else
        start = at; // RESTART: the new pattern's step 1 sits on the boundary
    r.switched = true;
    r.switchedRacksMask =
        static_cast<std::uint16_t>(r.switchedRacksMask | (1u << (static_cast<unsigned>(scene) & (kScenes - 1))));
    r.sceneChanged = scene != state_.scene;
    r.frame = frame;
    lastSwitchFrame_ = static_cast<std::uint8_t>(frame);
    if (sceneBpm_[static_cast<std::size_t>(scene)] > 0.0f && (followBpm_ || applyBpm_))
        r.tempo = sceneBpm_[static_cast<std::size_t>(scene)]; // SCN-004: any pattern of a scene with a SCENE BPM
    state_.scene = static_cast<std::uint8_t>(scene);
    state_.pattern = static_cast<std::uint8_t>(pattern);
    activeTrackPattern_[state_.scene].fill(state_.pattern);
    ++patternVersion_;
    ++mapGeneration_;
    state_.pendingScene = state_.pendingPattern = -1;
    applyBpm_ = atPassEnd_ = false;
    masksDirty_ = true; // SCN-012: the new pattern's masks, from the switch frame
}

SwitchResult ScenePatternSwitcher::advance(const BlockContext& ctx, BlockBuffers::Timing& timing) noexcept
{
    previous_ = state_;
    SwitchResult r;
    timing.boundary = {};
    const bool validPpq = std::isfinite(ctx.ppqStart) && std::isfinite(ctx.ppqEnd) && ctx.ppqEnd >= ctx.ppqStart;
    const bool running = ctx.playing && ! timing.preCount && validPpq;
    const bool legacyPending = state_.pendingPattern >= 0 && switchable_;
    const bool scopedPending = hasScopedPending() && switchable_;
    const bool pending = legacyPending || scopedPending;
    const double p0 = std::isfinite(ctx.ppqStart) ? ctx.ppqStart : 0.0;
    const double p1 = std::isfinite(ctx.ppqEnd) ? ctx.ppqEnd : p0;
    double& start = state_.patternStartPpq;

    if (ctx.startedThisBlock && validPpq && p0 <= kEps)
    {
        start = 0.0; // PLAY from the top, or the pre-count (PPQ −4 × bars … 0): the pass starts at PPQ 0
        lastWrapPpq_ = -1.0;
    }
    bool wrapOccurred = false;
    int wrapFrame = 0;
    if (running)
    {
        const double lenQ = lengthQuarters(state_.scene, state_.pattern);
        if (p0 >= 0.0 && p0 < start - kEps) // located backwards: step back whole passes, keep the phase
        {
            start -= std::ceil((start - p0) / lenQ - kEps) * lenQ;
            lastWrapPpq_ = -1.0;
        }
        const double startBeforeAdvance = start;
        if (p0 >= start + lenQ - kEps) // passes completed before this block (wraps, a shortened pattern, a locate)
            start += std::floor((p0 - start) / lenQ + kEps) * lenQ;
        if (start > startBeforeAdvance + kEps && start > lastWrapPpq_ + kEps)
        {
            wrapOccurred = true;
            wrapFrame = 0;
            lastWrapPpq_ = start;
        }
        const double frames = ctx.frames > 0 ? static_cast<double>(ctx.frames) : static_cast<double>(kBlockFrames);
        const double ppqPerFrame = (p1 - p0) / frames;
        if (pending)
        {
            const double b = nextBoundary(p0);
            // In this block iff its frame is < kBlockFrames (the same rounding as frameAt; the next block finds it at
            // frame 0).
            if (ppqPerFrame > 0.0 && (b - p0) / ppqPerFrame + 1e-6 < frames)
            {
                const int frame = frameAt(b, p0, ppqPerFrame);
                if (legacyPending)
                    switchTo(b, frame, r);
                if (scopedPending)
                {
                    const std::uint16_t scopedMask = applyScopedQueue();
                    r.switchedRacksMask = static_cast<std::uint16_t>(r.switchedRacksMask | scopedMask);
                    if (! legacyPending && scopedMask != 0)
                    {
                        r.switched = true;
                        r.frame = frame;
                        lastSwitchFrame_ = static_cast<std::uint8_t>(frame);
                    }
                }
                timing.boundary.has = true;
                timing.boundary.frame = static_cast<std::uint8_t>(frame);
                timing.boundary.ppq = b;
                wrapOccurred = true;
                wrapFrame = frame;
                lastWrapPpq_ = b;
            }
        }
        if (! r.switched && ! wrapOccurred)
        {
            const double passEnd = start + lenQ;
            if (ppqPerFrame > 0.0 && passEnd > lastWrapPpq_ + kEps && (passEnd - p0) / ppqPerFrame + 1e-6 < frames)
            {
                wrapOccurred = true;
                wrapFrame = frameAt(passEnd, p0, ppqPerFrame);
                lastWrapPpq_ = passEnd;
            }
        }
        if (wrapOccurred && hasArmedMutes())
        {
            r.muteLatchCommitted = true;
            r.committedRackMuteMask = armedRackMuteMask_;
            r.committedTrackMuteMask = armedTrackMuteMask_;
            if (! r.switched)
                r.frame = wrapFrame;
            armedRackMuteMask_ = 0;
            armedTrackMuteMask_.fill(0);
        }
    }
    else if (pending && ! (ctx.playing && ! timing.preCount))
    {
        if (legacyPending)
            switchTo(p0 > 0.0 ? p0 : 0.0, 0, r); // SCN-024: stopped (or counting in) — immediate, at the block start
        if (scopedPending)
        {
            const std::uint16_t scopedMask = applyScopedQueue();
            r.switchedRacksMask = static_cast<std::uint16_t>(r.switchedRacksMask | scopedMask);
            if (! legacyPending && scopedMask != 0)
            {
                r.switched = true;
                r.frame = 0;
                lastSwitchFrame_ = 0;
            }
        }
    }

    if (masksDirty_)
    {
        r.masksChanged = true;
        masksDirty_ = false;
    }
    timing.scene = state_.scene;
    timing.pattern = state_.pattern;
    timing.patternStartPpq = start;
    timing.sceneChanged = r.sceneChanged;
    timing.activeTrackPattern = activeTrackPattern_[state_.scene];
    return r;
}

int ScenePatternSwitcher::stepAt(double ppq) const noexcept
{
    const double x = ppq - state_.patternStartPpq;
    if (x < 0.0)
        return 0;
    const int step = static_cast<int>(x / kQuartersPerStep + kEps);
    return step % currentLength();
}
} // namespace engine::seq
