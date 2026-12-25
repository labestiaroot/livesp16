#include "domain/SceneOps.h"

#include "domain/FxEdits.h"
#include "edit/ChangeSet.h"
#include "edit/Commands.h"

#include <algorithm>
#include <optional>
#include <utility>

namespace domain::scenes
{
namespace
{
using model::Pattern;
using model::Project;
using model::Scene;
using model::Track;

std::size_t at(int i) noexcept
{
    return static_cast<std::size_t>(i);
}
bool sceneOk(int s) noexcept
{
    return s >= 0 && s < base::kScenes;
}
bool patternOk(int p) noexcept
{
    return p >= 0 && p < base::kPatterns;
}
bool trackOk(int t) noexcept
{
    return t >= 0 && t < base::kTracks;
}
base::SceneIndex sceneIx(int s) noexcept
{
    return base::SceneIndex{s};
}

const Pattern& patternOf(const Project& p, int s, int pat) noexcept
{
    return p.scenes[at(s)].patterns[at(pat)];
}

// Every sample a track refers to is in the project's pool (EDT-011: a clip from another project is refused).
bool samplesKnown(const Project& p, const Track& t) noexcept
{
    return t.playback.sample.empty() || p.sample(t.playback.sample) != nullptr;
}

// Re-announces a change without changing anything (its own inverse): what an exchange does not name, e.g. the motion
// lanes a pasted track brings along.
class Touch final : public edit::Command
{
public:
    explicit Touch(edit::StructuralChange change) noexcept : Command(edit::CommandKind::Other), change_(change) {}
    std::string_view label() const override { return "TOUCH"; }
    void apply(Project&) override {}
    std::unique_ptr<edit::Command> inverse(const Project&) const override { return std::make_unique<Touch>(change_); }
    void collectChanges(edit::ChangeSet& c) const override { c.add(change_); }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    edit::StructuralChange change_;
};

class SetName final : public edit::Command
{
public:
    SetName(int scene, std::string name) : Command(edit::CommandKind::Other), scene_(scene), name_(std::move(name)) {}
    std::string_view label() const override { return "SCENE NAME"; }
    void apply(Project& p) override { p.scenes[at(scene_)].name = name_; }
    std::unique_ptr<edit::Command> inverse(const Project& before) const override
    {
        return std::make_unique<SetName>(scene_, before.scenes[at(scene_)].name);
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange{edit::Structure::Name, base::Scope::ofScene(sceneIx(scene_)), {}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this) + name_.size(); }

private:
    int scene_;
    std::string name_;
};

// Selecting a pattern of a scene with a SCENE BPM sets the tempo to it (manual addendum 1.6, 2.3 SCENE BPM).
class SetCurrent final : public edit::Command
{
public:
    SetCurrent(int scene, int pattern, std::optional<double> tempo) noexcept
        : Command(edit::CommandKind::Other), scene_(scene), pattern_(pattern), tempo_(tempo)
    {
    }
    std::string_view label() const override { return "SELECT"; }
    void apply(Project& p) override
    {
        p.settings.currentScene = scene_;
        p.settings.currentPattern = pattern_;
        if (tempo_.has_value() && scene_ >= 0 && scene_ < base::kScenes &&
            p.scenes[at(scene_)].bus.launchMode == model::LaunchMode::Exclusive)
        {
            p.settings.tempo = *tempo_;
        }
    }
    std::unique_ptr<edit::Command> inverse(const Project&) const override { return nullptr; }
    void collectChanges(edit::ChangeSet& c) const override
    {
        if (tempo_)
            c.add(edit::ParamChange{params::ParamId::ProjectTempo, base::Scope::project()});
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int scene_, pattern_;
    std::optional<double> tempo_;
};

// A track's motion lanes, one undo step (SWAP / PASTE / DELETE PATTERN carry the lanes of the pattern they move).
class SetMotion final : public edit::Command
{
public:
    SetMotion(int scene, int track, std::vector<model::MotionLane> lanes)
        : Command(edit::CommandKind::Other), scene_(scene), track_(track), lanes_(std::move(lanes))
    {
    }
    std::string_view label() const override { return "MOTION"; }
    void apply(Project& p) override { p.scenes[at(scene_)].tracks[at(track_)].motion = lanes_; }
    std::unique_ptr<edit::Command> inverse(const Project& before) const override
    {
        return std::make_unique<SetMotion>(scene_, track_, before.scenes[at(scene_)].tracks[at(track_)].motion);
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange{
            edit::Structure::Motion, base::Scope::ofTrack(sceneIx(scene_), base::TrackIndex{track_}), {}});
    }
    std::size_t sizeBytes() const override
    {
        std::size_t n = sizeof(*this);
        for (const auto& l : lanes_)
            n += sizeof(l) + l.param.size() + l.points.size() * sizeof(model::MotionPoint);
        return n;
    }

private:
    int scene_, track_;
    std::vector<model::MotionLane> lanes_;
};

// Active pattern index of a track inside a scene (Scene::trackPatterns[track]), emitting Structure::TrackPattern so
// EngineSync re-installs SceneImage without rebuilding all patterns, motions, or samples.
class SetTrackPattern final : public edit::Command
{
public:
    SetTrackPattern(int scene, int track, std::uint8_t pattern) noexcept
        : Command(edit::CommandKind::Other), scene_(scene), track_(track), pattern_(pattern)
    {
    }
    std::string_view label() const override { return "TRACK PATTERN"; }
    void apply(Project& p) override { p.scenes[at(scene_)].trackPatterns[at(track_)] = pattern_; }
    std::unique_ptr<edit::Command> inverse(const Project& before) const override
    {
        return std::make_unique<SetTrackPattern>(scene_, track_, before.scenes[at(scene_)].trackPatterns[at(track_)]);
    }
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange{edit::Structure::TrackPattern,
                                     base::Scope::ofTrack(sceneIx(scene_), base::TrackIndex{track_}),
                                     base::PatternIndex{pattern_}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int scene_, track_;
    std::uint8_t pattern_;
};

// Project-global AFS clearance uses edit::SetProjectAfs (CTRL-MR-08).

using Lanes = std::vector<model::MotionLane>;

// The lanes of `pattern` on a track.
Lanes lanesOf(const Track& t, int pattern)
{
    Lanes out;
    for (const auto& l : t.motion)
        if (l.pattern == pattern)
            out.push_back(l);
    return out;
}

// `all` with the lanes of `pattern` replaced by `lanes` (re-tagged to it), the others kept in their order.
Lanes withLanes(const Lanes& all, int pattern, const Lanes& lanes)
{
    Lanes out;
    for (const auto& l : all)
        if (l.pattern != pattern)
            out.push_back(l);
    for (auto l : lanes)
    {
        l.pattern = pattern;
        out.push_back(std::move(l));
    }
    return out;
}

void addMotion(edit::CommandGroup& g, const Project& p, int scene, int track, Lanes next)
{
    if (next != p.scenes[at(scene)].tracks[at(track)].motion)
        g.add(std::make_unique<SetMotion>(scene, track, std::move(next)));
}

// The same lanes, whichever pattern they are tagged with.
bool sameLanes(const Lanes& a, const Lanes& b)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const model::MotionLane& x, const model::MotionLane& y)
                      { return x.param == y.param && x.points == y.points && x.unknown == y.unknown; });
}

// Every track's lanes of (scene, pattern) replaced by `lanes[track]` (missing = none), when they differ.
void putPatternMotion(edit::CommandGroup& g, const Project& p, int scene, int pattern, const std::vector<Lanes>& lanes)
{
    static const Lanes kNone;
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto& track = p.scenes[at(scene)].tracks[at(t)];
        const Lanes& want = at(t) < lanes.size() ? lanes[at(t)] : kNone;
        if (! sameLanes(lanesOf(track, pattern), want))
            addMotion(g, p, scene, t, withLanes(track.motion, pattern, want));
    }
}

std::vector<Lanes> patternMotion(const Project& p, int scene, int pattern)
{
    std::vector<Lanes> out;
    for (const auto& t : p.scenes[at(scene)].tracks)
        out.push_back(lanesOf(t, pattern));
    return out;
}

std::unique_ptr<edit::Command> exchangePattern(std::string_view label, int s, int pat, Pattern value)
{
    return edit::makeExchange(label, edit::patternSlot(sceneIx(s), base::PatternIndex{pat}),
                              std::make_unique<Pattern>(std::move(value)));
}

// The group, or null when it holds nothing.
std::unique_ptr<edit::Command> finish(std::unique_ptr<edit::CommandGroup> g)
{
    if (g->empty())
        return nullptr;
    return g;
}

// EDT-005 / EDT-006: where copied step i lands; wraps at the target length when the span fits so non-64 lengths
// stay in range, else keeps its matrix position (mod 64).
int place(int first, int i, int count, int length) noexcept
{
    const int len = std::clamp(length, 1, base::kStepsPerPattern);
    if (count <= len)
        return (first + i) % len;
    return (first + i) % base::kStepsPerPattern;
}

void clearLocksAt(Pattern& pat, int step, int track)
{
    std::erase_if(pat.locks, [&](const model::StepLock& l) { return l.step == step && l.track == track; });
}

void clearOverrideAt(Pattern& pat, int step, int track)
{
    std::erase_if(pat.stepExtras.overrides,
                  [&](const model::StepModifier& ov) { return ov.step == step && ov.track == track; });
}

bool trackReaches(const Scene& scene, int startTrack, int targetTrack) noexcept
{
    if (! trackOk(startTrack) || ! trackOk(targetTrack))
        return false;
    std::uint16_t visited = 0;
    std::uint16_t frontier = static_cast<std::uint16_t>(1u << startTrack);
    while (frontier != 0)
    {
        int cur = 0;
        while ((frontier & static_cast<std::uint16_t>(1u << cur)) == 0)
            ++cur;
        frontier = static_cast<std::uint16_t>(frontier & ~(1u << cur));
        if (cur == targetTrack)
            return true;
        if ((visited & static_cast<std::uint16_t>(1u << cur)) != 0)
            continue;
        visited = static_cast<std::uint16_t>(visited | (1u << cur));
        const auto& tr = scene.tracks[at(cur)];
        for (int u = 0; u < base::kTrackChainMax; ++u)
        {
            const auto& sc = tr.chainSlot(u).sidechain;
            if (sc.kind != model::BusKind::Track || sc.index >= base::kTracks)
                continue;
            const int next = static_cast<int>(sc.index);
            if (next == targetTrack)
                return true;
            if ((visited & static_cast<std::uint16_t>(1u << next)) == 0)
                frontier = static_cast<std::uint16_t>(frontier | (1u << next));
        }
    }
    return false;
}

bool sanitizeTrackSidechainsAgainst(const Scene& scene, Track& track, int trackIndex) noexcept
{
    if (! trackOk(trackIndex))
        return false;
    bool changed = false;
    for (int u = 0; u < base::kTrackChainMax; ++u)
    {
        auto& sc = track.chainSlot(u).sidechain;
        const auto before = sc;
        const auto kindVal = static_cast<std::uint8_t>(sc.kind);
        const auto tapVal = static_cast<std::uint8_t>(sc.tap);
        if (kindVal > static_cast<std::uint8_t>(model::BusKind::Master) ||
            tapVal > static_cast<std::uint8_t>(model::SidechainTap::PostInsert))
        {
            sc = {};
        }
        else
        {
            switch (sc.kind)
            {
            case model::BusKind::None:
                sc = {};
                break;
            case model::BusKind::Track:
                if (sc.index >= base::kTracks || sc.rack < -1 || sc.rack >= base::kRacks ||
                    (sc.rack == -1 && (static_cast<int>(sc.index) == trackIndex ||
                                       trackReaches(scene, static_cast<int>(sc.index), trackIndex))))
                {
                    sc = {};
                }
                break;
            case model::BusKind::Rack:
                if (sc.index >= base::kRackBuses)
                    sc = {};
                else
                    sc.rack = -1;
                break;
            case model::BusKind::Send:
                if (sc.index >= base::kSendBuses)
                    sc = {};
                else
                    sc.rack = -1;
                break;
            case model::BusKind::Master:
                if (sc.index != 0)
                    sc.index = 0;
                sc.rack = -1;
                break;
            }
        }
        if (sc != before)
            changed = true;
    }
    return changed;
}

bool rackOwnsAfs(const Project& p, int scene) noexcept
{
    if (! sceneOk(scene))
    {
        return false;
    }
    const auto& afs = p.settings.afs;
    if (! afs.enabled || afs.routeMode == model::AfsRouteMode::Off || afs.routeMode == model::AfsRouteMode::Master)
    {
        return false;
    }
    if (afs.targetKind == model::AfsTargetKind::Rack && afs.targetRack == scene)
    {
        return true;
    }
    if (afs.targetKind == model::AfsTargetKind::Track && afs.targetRack == scene && trackOk(afs.sendTrack))
    {
        return true;
    }
    return false;
}

void sanitizeSceneTrackSidechains(const Project& p, int scene, Scene& next)
{
    for (int t = 0; t < base::kTracks; ++t)
    {
        sanitizeTrackSidechainsAgainst(next, next.tracks[at(t)], t);
    }
    model::Project tmp = p;
    tmp.scenes[at(scene)] = next;
    for (int t = 0; t < base::kTracks; ++t)
    {
        auto& track = next.tracks[at(t)];
        auto& tmpTrack = tmp.scenes[at(scene)].tracks[at(t)];
        for (int u = 0; u < base::kTrackChainMax; ++u)
        {
            auto& sidechain = track.chainSlot(u).sidechain;
            if (! sidechain.isActive())
            {
                continue;
            }
            const ChainAddress address{ChainTarget::Track, static_cast<std::uint8_t>(t), static_cast<std::uint8_t>(u)};
            if (wouldCreateSidechainCycle(tmp, scene, address, sidechain))
            {
                sidechain = {};
                tmpTrack.chainSlot(u).sidechain = {};
            }
        }
    }
}

void sanitizeSceneRackBusSidechains(const Project& p, int scene, Scene& next)
{
    model::Project tmp = p;
    tmp.scenes[at(scene)] = next;
    for (int u = 0; u < base::kRackChainMax; ++u)
    {
        auto& sc = next.bus.chainSlot(u).sidechain;
        if (! sc.isActive())
            continue;
        const auto kindVal = static_cast<std::uint8_t>(sc.kind);
        const auto tapVal = static_cast<std::uint8_t>(sc.tap);
        if (kindVal > static_cast<std::uint8_t>(model::BusKind::Master) ||
            tapVal > static_cast<std::uint8_t>(model::SidechainTap::PostInsert))
        {
            sc = {};
            tmp.scenes[at(scene)].bus.chainSlot(u).sidechain = {};
            continue;
        }
        if ((sc.kind == model::BusKind::Track &&
             (sc.index >= base::kTracks || sc.rack < -1 || sc.rack >= base::kRacks)) ||
            (sc.kind == model::BusKind::Rack && sc.index >= base::kRackBuses) ||
            (sc.kind == model::BusKind::Send && sc.index >= base::kSendBuses) ||
            (sc.kind == model::BusKind::Master && sc.index != 0))
        {
            sc = {};
            tmp.scenes[at(scene)].bus.chainSlot(u).sidechain = {};
            continue;
        }
        const ChainAddress addr{ChainTarget::Rack, static_cast<std::uint8_t>(scene), static_cast<std::uint8_t>(u)};
        if (wouldCreateSidechainCycle(tmp, scene, addr, sc))
        {
            sc = {};
            tmp.scenes[at(scene)].bus.chainSlot(u).sidechain = {};
        }
    }
}

model::AfsSettings clearedRackAfs(const Project& p)
{
    model::AfsSettings cleared = p.settings.afs;
    cleared.enabled = false;
    cleared.routeMode = model::AfsRouteMode::Off;
    cleared.targetKind = model::AfsTargetKind::Master;
    cleared.targetRack = 0;
    cleared.sendTrack = -1;
    return cleared;
}

void appendCopyTrack(edit::CommandGroup& g, std::string_view label, const Project& p, int /*srcScene*/,
                     const Track& srcTrack, bool srcOwnsAfs, std::uint8_t srcTrackPattern,
                     const std::vector<Column>* srcColumns, int dstScene, int dstTrack, bool withSequence,
                     int& remainingTrackFxBudget, std::string* warningOut)
{
    const auto& dstSceneObj = p.scenes[at(dstScene)];
    const auto& old = dstSceneObj.tracks[at(dstTrack)];
    auto next = std::make_unique<Track>(srcTrack);
    if (! withSequence)
        next->motion = old.motion; // the lanes belong to the patterns: without them they stay

    const bool srcHasFx = trackHasActiveFxChain(*next);
    const bool dstHasFx = trackHasActiveFxChain(old);
    if (srcHasFx && ! dstHasFx)
    {
        if (remainingTrackFxBudget <= 0)
        {
            next->insertFx = {};
            next->extraInsertFx = {};
            if (warningOut != nullptr)
                *warningOut =
                    std::to_string(base::kMaxActiveTrackChains) + "-track FX chain limit reached: Track FX omitted";
        }
        else
        {
            --remainingTrackFxBudget;
        }
    }
    else if (! srcHasFx && dstHasFx)
    {
        ++remainingTrackFxBudget;
    }

    sanitizeTrackSidechainsAgainst(dstSceneObj, *next, dstTrack);
    for (int u = 0; u < base::kTrackChainMax; ++u)
    {
        auto& sc = next->chainSlot(u).sidechain;
        if (! sc.isActive())
            continue;
        const ChainAddress cAddr{ChainTarget::Track, static_cast<std::uint8_t>(dstTrack), static_cast<std::uint8_t>(u)};
        if (wouldCreateSidechainCycle(p, dstScene, cAddr, sc))
            sc = {};
    }
    if (*next != old)
    {
        g.add(
            edit::makeExchange(label, edit::trackSlot(sceneIx(dstScene), base::TrackIndex{dstTrack}), std::move(next)));
        g.add(std::make_unique<Touch>(edit::StructuralChange{
            edit::Structure::Motion, base::Scope::ofTrack(sceneIx(dstScene), base::TrackIndex{dstTrack}), {}}));
    }
    if (withSequence && srcColumns != nullptr)
    {
        for (int pat = 0; pat < base::kPatterns; ++pat)
        {
            Pattern np = patternOf(p, dstScene, pat);
            putColumn(np, dstTrack, (*srcColumns)[at(pat)]);
            if (np != patternOf(p, dstScene, pat))
                g.add(exchangePattern(label, dstScene, pat, std::move(np)));
        }
        if (p.scenes[at(dstScene)].trackPatterns[at(dstTrack)] != srcTrackPattern)
            g.add(std::make_unique<SetTrackPattern>(dstScene, dstTrack, srcTrackPattern));
    }
    if (const bool dstOwnsAfs = trackOwnsAfs(p, dstScene, dstTrack); srcOwnsAfs != dstOwnsAfs && dstOwnsAfs)
    {
        model::AfsSettings cleared = p.settings.afs;
        cleared.enabled = false;
        cleared.routeMode = model::AfsRouteMode::Off;
        cleared.targetKind = model::AfsTargetKind::Master;
        cleared.targetRack = 0;
        cleared.sendTrack = -1;
        g.add(std::make_unique<edit::SetProjectAfs>(cleared));
    }
}
} // namespace

Scene defaultScene(int scene)
{
    Scene s;
    s.colour = scene % model::kPaletteColours;
    for (int t = 0; t < base::kTracks; ++t)
        s.tracks[at(t)].colour = t % model::kPaletteColours;
    return s;
}

Track defaultTrack(int track)
{
    Track t;
    t.colour = track % model::kPaletteColours;
    return t;
}

bool hasContent(const Pattern& p) noexcept
{
    for (const auto& col : p.cells)
        for (const auto& c : col)
            if (! c.empty())
                return true;
    return false;
}

bool hasContent(const Project& p, int scene) noexcept
{
    if (! sceneOk(scene))
        return false;
    const auto& s = p.scenes[at(scene)];
    if (! s.name.empty())
        return true;
    for (const auto& t : s.tracks)
        if (! t.playback.sample.empty() || t.type != model::TrackType::Sample)
            return true;
    return std::any_of(s.patterns.begin(), s.patterns.end(), [](const Pattern& x) { return hasContent(x); });
}

Column columnOf(const Pattern& p, int track)
{
    Column c;
    const auto t = at(track);
    c.cells = p.cells[t];
    for (auto l : p.locks)
        if (l.track == track)
        {
            l.track = 0;
            c.locks.push_back(l);
        }
    for (auto ov : p.stepExtras.overrides)
        if (ov.track == track)
        {
            ov.track = 0;
            c.overrides.push_back(ov);
        }
    c.loopStart = p.trackLoops.start[t];
    c.loopLength = p.trackLoops.length[t];
    c.loopRate = p.trackLoops.rate[t];
    c.trackProb = p.stepExtras.trackProb[t];
    c.trackCond = p.stepExtras.trackCond[t];
    c.mute = p.trackMutes[t];
    c.solo = p.trackSolos[t];
    return c;
}

void putColumn(Pattern& p, int track, const Column& c)
{
    const auto t = at(track);
    p.cells[t] = c.cells;
    std::erase_if(p.locks, [&](const model::StepLock& l) { return l.track == track; });
    for (auto l : c.locks)
    {
        l.track = static_cast<std::uint8_t>(track);
        p.setLock(l);
    }
    p.trackLoops.start[t] = c.loopStart;
    p.trackLoops.length[t] = c.loopLength;
    p.trackLoops.rate[t] = c.loopRate;
    p.stepExtras.trackProb[t] = c.trackProb;
    p.stepExtras.trackCond[t] = c.trackCond;
    std::erase_if(p.stepExtras.overrides, [&](const model::StepModifier& ov) { return ov.track == track; });
    for (const auto& ov : c.overrides)
        p.stepExtras.setOverride(ov.step, track, ov.prob, ov.cond);
    p.trackMutes[t] = c.mute;
    p.trackSolos[t] = c.solo;
}

// ---- the clipboard
void Clipboard::clear()
{
    kind_ = Kind::None;
    scene_.reset();
    pattern_.reset();
    track_.reset();
    columns_.clear();
    motion_.clear();
    sceneSource_ = -1;
    trackScene_ = -1;
    trackPattern_ = 0;
    trackOwnsAfs_ = false;
}

bool Clipboard::copyScene(const Project& p, int scene)
{
    if (! sceneOk(scene))
        return false;
    clear();
    scene_ = std::make_unique<Scene>(p.scenes[at(scene)]);
    sceneSource_ = scene;
    kind_ = Kind::Scene;
    return true;
}

bool Clipboard::copyPattern(const Project& p, int scene, int pattern)
{
    if (! sceneOk(scene) || ! patternOk(pattern))
        return false;
    clear();
    pattern_ = std::make_unique<Pattern>(patternOf(p, scene, pattern));
    motion_ = patternMotion(p, scene, pattern);
    kind_ = Kind::Pattern;
    return true;
}

bool Clipboard::copySteps(const Project& p, int scene, int pattern, int track, int first, int count)
{
    if (! sceneOk(scene) || ! patternOk(pattern) || (track != -1 && ! trackOk(track)) || first < 0 || count < 1 ||
        first + count > base::kStepsPerPattern)
        return false;
    clear();
    const auto& pat = patternOf(p, scene, pattern);
    if (track >= 0)
        columns_.push_back(columnOf(pat, track));
    else
        for (int t = 0; t < base::kTracks; ++t)
            columns_.push_back(columnOf(pat, t));
    stepsTrack_ = track;
    stepsFirst_ = first;
    stepsCount_ = count;
    kind_ = Kind::Steps;
    return true;
}

bool Clipboard::copyTrack(const Project& p, int scene, int track, bool withSequence)
{
    if (! sceneOk(scene) || ! trackOk(track))
        return false;
    clear();
    track_ = std::make_unique<Track>(p.scenes[at(scene)].tracks[at(track)]);
    trackScene_ = scene;
    trackPattern_ = p.scenes[at(scene)].trackPatterns[at(track)];
    trackOwnsAfs_ = trackOwnsAfs(p, scene, track);
    withSequence_ = withSequence;
    if (withSequence)
        for (const auto& pat : p.scenes[at(scene)].patterns)
            columns_.push_back(columnOf(pat, track));
    kind_ = Kind::Track;
    return true;
}

std::unique_ptr<edit::Command> Clipboard::pasteScene(const Project& p, int scene, std::string* warningOut) const
{
    if (warningOut != nullptr)
        warningOut->clear();
    if (kind_ != Kind::Scene || ! sceneOk(scene))
        return nullptr;
    for (const auto& t : scene_->tracks)
        if (! samplesKnown(p, t))
            return nullptr;
    auto next = std::make_unique<Scene>(*scene_);
    int budget = base::kMaxActiveTrackChains - activeTrackFxChainCount(p);
    for (const auto& t : p.scenes[at(scene)].tracks)
        if (trackHasActiveFxChain(t))
            ++budget;
    for (auto& t : next->tracks)
    {
        if (! trackHasActiveFxChain(t))
            continue;
        if (budget > 0)
            --budget;
        else
        {
            t.insertFx = {};
            t.extraInsertFx = {};
            if (warningOut != nullptr)
                *warningOut =
                    std::to_string(base::kMaxActiveTrackChains) + "-track FX chain limit reached: Track FX omitted";
        }
    }
    sanitizeSceneTrackSidechains(p, scene, *next);
    sanitizeSceneRackBusSidechains(p, scene, *next);
    if (*next == p.scenes[at(scene)])
    {
        return nullptr;
    }
    if (rackOwnsAfs(p, scene))
    {
        auto group = std::make_unique<edit::CommandGroup>("PASTE SCENE");
        group->add(edit::makeExchange("PASTE SCENE", edit::sceneSlot(sceneIx(scene)), std::move(next)));
        group->add(std::make_unique<edit::SetProjectAfs>(clearedRackAfs(p)));
        return group;
    }
    return edit::makeExchange("PASTE SCENE", edit::sceneSlot(sceneIx(scene)), std::move(next));
}

std::unique_ptr<edit::Command> Clipboard::pastePattern(const Project& p, int scene, int pattern) const
{
    if (kind_ != Kind::Pattern || ! sceneOk(scene) || ! patternOk(pattern))
        return nullptr;
    auto g = std::make_unique<edit::CommandGroup>("PASTE PATTERN");
    if (*pattern_ != patternOf(p, scene, pattern))
        g->add(exchangePattern("PASTE PATTERN", scene, pattern, *pattern_));
    putPatternMotion(*g, p, scene, pattern, motion_);
    return finish(std::move(g));
}

std::unique_ptr<edit::Command> Clipboard::pasteSteps(const Project& p, int scene, int pattern, int track,
                                                     int first) const
{
    if (kind_ != Kind::Steps || ! sceneOk(scene) || ! patternOk(pattern) || (track != -1 && ! trackOk(track)) ||
        first < 0 || first >= base::kStepsPerPattern)
        return nullptr;
    Pattern next = patternOf(p, scene, pattern);
    for (std::size_t k = 0; k < columns_.size(); ++k)
    {
        const int src = stepsTrack_ >= 0 ? stepsTrack_ : static_cast<int>(k);
        const int dst = stepsTrack_ >= 0 ? (track >= 0 ? track : src) : src;
        const auto& col = columns_[k];
        for (int i = 0; i < stepsCount_; ++i)
        {
            const int from = stepsFirst_ + i, to = place(first, i, stepsCount_, next.length);
            next.cells[at(dst)][at(to)] = col.cells[at(from)];
            clearLocksAt(next, to, dst);
            for (auto l : col.locks)
                if (l.step == from)
                {
                    l.step = static_cast<std::uint8_t>(to);
                    l.track = static_cast<std::uint8_t>(dst);
                    next.setLock(l);
                }
            clearOverrideAt(next, to, dst);
            for (const auto& ov : col.overrides)
                if (ov.step == from)
                {
                    next.stepExtras.setOverride(to, dst, ov.prob, ov.cond);
                    break;
                }
        }
    }
    if (next == patternOf(p, scene, pattern))
        return nullptr;
    return exchangePattern("PASTE STEPS", scene, pattern, std::move(next));
}

std::unique_ptr<edit::Command> Clipboard::pasteTrack(const Project& p, int scene, int track, bool withSequence,
                                                     std::string* warningOut) const
{
    if (warningOut != nullptr)
        warningOut->clear();
    if (kind_ != Kind::Track || ! sceneOk(scene) || ! trackOk(track) || ! samplesKnown(p, *track_))
        return nullptr;
    const bool sequences = withSequence && withSequence_;
    int remainingBudget = base::kMaxActiveTrackChains - activeTrackFxChainCount(p);
    auto g = std::make_unique<edit::CommandGroup>("PASTE TRACK");
    appendCopyTrack(*g, "PASTE TRACK", p, trackScene_, *track_, trackOwnsAfs_, trackPattern_,
                    sequences ? &columns_ : nullptr, scene, track, sequences, remainingBudget, warningOut);
    return finish(std::move(g));
}

bool trackOwnsAfs(const Project& p, int scene, int track) noexcept
{
    if (! sceneOk(scene) || ! trackOk(track))
        return false;
    const auto& a = p.settings.afs;
    return a.enabled && a.targetKind == model::AfsTargetKind::Track && a.routeMode != model::AfsRouteMode::Master &&
           a.routeMode != model::AfsRouteMode::Off && a.targetRack == scene && a.sendTrack == track;
}

bool copyTrackAfsNotice(const Project& p, int srcScene, int srcTrack, int dstScene, int dstTrack) noexcept
{
    if (! sceneOk(srcScene) || ! trackOk(srcTrack) || ! sceneOk(dstScene) || ! trackOk(dstTrack) ||
        (srcScene == dstScene && srcTrack == dstTrack))
        return false;
    return trackOwnsAfs(p, srcScene, srcTrack) != trackOwnsAfs(p, dstScene, dstTrack);
}

bool trackSamplesKnown(const Project& p, int scene, int track) noexcept
{
    return sceneOk(scene) && trackOk(track) && samplesKnown(p, p.scenes[at(scene)].tracks[at(track)]);
}

bool sceneSamplesKnown(const Project& p, int scene) noexcept
{
    if (! sceneOk(scene))
        return false;
    for (const auto& t : p.scenes[at(scene)].tracks)
        if (! samplesKnown(p, t))
            return false;
    return true;
}

bool sanitizeTrackSidechains(model::Scene& scene, int trackIndex) noexcept
{
    if (! trackOk(trackIndex))
        return false;
    return sanitizeTrackSidechainsAgainst(scene, scene.tracks[at(trackIndex)], trackIndex);
}

std::unique_ptr<edit::Command> copyTrackTo(const Project& p, int srcScene, int srcTrack, int dstScene, int dstTrack,
                                           bool withSequence, std::string* warningOut)
{
    if (warningOut != nullptr)
        warningOut->clear();
    if (! sceneOk(srcScene) || ! trackOk(srcTrack) || ! sceneOk(dstScene) || ! trackOk(dstTrack) ||
        (srcScene == dstScene && srcTrack == dstTrack) || ! trackSamplesKnown(p, srcScene, srcTrack))
        return nullptr;
    std::vector<Column> cols;
    if (withSequence)
        for (const auto& pat : p.scenes[at(srcScene)].patterns)
            cols.push_back(columnOf(pat, srcTrack));
    int remainingBudget = base::kMaxActiveTrackChains - activeTrackFxChainCount(p);
    auto g = std::make_unique<edit::CommandGroup>("COPY TRACK");
    appendCopyTrack(*g, "COPY TRACK", p, srcScene, p.scenes[at(srcScene)].tracks[at(srcTrack)],
                    trackOwnsAfs(p, srcScene, srcTrack), p.scenes[at(srcScene)].trackPatterns[at(srcTrack)],
                    withSequence ? &cols : nullptr, dstScene, dstTrack, withSequence, remainingBudget, warningOut);
    return finish(std::move(g));
}

std::unique_ptr<edit::Command> copyTrackToScenes(const Project& p, int srcScene, int srcTrack,
                                                 std::uint16_t dstSceneMask, bool withSequence, std::string* warningOut)
{
    if (warningOut != nullptr)
        warningOut->clear();
    if (! sceneOk(srcScene) || ! trackOk(srcTrack) || ! trackSamplesKnown(p, srcScene, srcTrack))
        return nullptr;
    std::vector<Column> cols;
    if (withSequence)
        for (const auto& pat : p.scenes[at(srcScene)].patterns)
            cols.push_back(columnOf(pat, srcTrack));
    const auto& srcTrackObj = p.scenes[at(srcScene)].tracks[at(srcTrack)];
    const bool srcOwnsAfs = trackOwnsAfs(p, srcScene, srcTrack);
    const std::uint8_t srcTrackPat = p.scenes[at(srcScene)].trackPatterns[at(srcTrack)];
    int remainingBudget = base::kMaxActiveTrackChains - activeTrackFxChainCount(p);
    auto g = std::make_unique<edit::CommandGroup>("COPY TRACK TO SCENES");
    for (int dstScene = 0; dstScene < base::kScenes; ++dstScene)
    {
        if ((dstSceneMask & (std::uint16_t{1} << dstScene)) == 0 || dstScene == srcScene)
            continue;
        appendCopyTrack(*g, "COPY TRACK TO SCENES", p, srcScene, srcTrackObj, srcOwnsAfs, srcTrackPat,
                        withSequence ? &cols : nullptr, dstScene, srcTrack, withSequence, remainingBudget, warningOut);
    }
    return finish(std::move(g));
}

std::unique_ptr<edit::Command> copySceneTo(const Project& p, int srcScene, int dstScene, std::string* warningOut)
{
    if (warningOut != nullptr)
        warningOut->clear();
    if (! sceneOk(srcScene) || ! sceneOk(dstScene) || srcScene == dstScene || ! sceneSamplesKnown(p, srcScene))
        return nullptr;
    auto next = std::make_unique<Scene>(p.scenes[at(srcScene)]);
    int budget = base::kMaxActiveTrackChains - activeTrackFxChainCount(p);
    for (const auto& t : p.scenes[at(dstScene)].tracks)
        if (trackHasActiveFxChain(t))
            ++budget;
    for (auto& t : next->tracks)
    {
        if (! trackHasActiveFxChain(t))
            continue;
        if (budget > 0)
            --budget;
        else
        {
            t.insertFx = {};
            t.extraInsertFx = {};
            if (warningOut != nullptr)
                *warningOut =
                    std::to_string(base::kMaxActiveTrackChains) + "-track FX chain limit reached: Track FX omitted";
        }
    }
    sanitizeSceneTrackSidechains(p, dstScene, *next);
    sanitizeSceneRackBusSidechains(p, dstScene, *next);
    if (*next == p.scenes[at(dstScene)])
    {
        return nullptr;
    }
    if (rackOwnsAfs(p, dstScene))
    {
        auto group = std::make_unique<edit::CommandGroup>("COPY SCENE");
        group->add(edit::makeExchange("COPY SCENE", edit::sceneSlot(sceneIx(dstScene)), std::move(next)));
        group->add(std::make_unique<edit::SetProjectAfs>(clearedRackAfs(p)));
        return group;
    }
    return edit::makeExchange("COPY SCENE", edit::sceneSlot(sceneIx(dstScene)), std::move(next));
}

// ---- swaps and resets
std::unique_ptr<edit::Command> swapScenes(const Project& p, int a, int b)
{
    if (! sceneOk(a) || ! sceneOk(b) || a == b)
        return nullptr;
    auto intoA = std::make_unique<Scene>(p.scenes[at(b)]);
    auto intoB = std::make_unique<Scene>(p.scenes[at(a)]);
    model::Project swapped = p;
    swapped.scenes[at(a)] = *intoA;
    swapped.scenes[at(b)] = *intoB;
    sanitizeSceneTrackSidechains(swapped, a, *intoA);
    swapped.scenes[at(a)] = *intoA;
    sanitizeSceneTrackSidechains(swapped, b, *intoB);
    swapped.scenes[at(b)] = *intoB;
    sanitizeSceneRackBusSidechains(swapped, a, *intoA);
    swapped.scenes[at(a)] = *intoA;
    sanitizeSceneRackBusSidechains(swapped, b, *intoB);
    if (*intoA == p.scenes[at(a)] && *intoB == p.scenes[at(b)] && p.settings.afs.targetRack != a &&
        p.settings.afs.targetRack != b)
        return nullptr;
    auto g = std::make_unique<edit::CommandGroup>("SWAP SCENE");
    if (*intoA != p.scenes[at(a)])
        g->add(edit::makeExchange("SWAP SCENE", edit::sceneSlot(sceneIx(a)), std::move(intoA)));
    if (*intoB != p.scenes[at(b)])
        g->add(edit::makeExchange("SWAP SCENE", edit::sceneSlot(sceneIx(b)), std::move(intoB)));
    const auto& afs = p.settings.afs;
    if (afs.enabled && afs.routeMode != model::AfsRouteMode::Off && afs.routeMode != model::AfsRouteMode::Master &&
        (afs.targetKind == model::AfsTargetKind::Rack || afs.targetKind == model::AfsTargetKind::Track) &&
        (afs.targetRack == a || afs.targetRack == b))
    {
        model::AfsSettings remapped = afs;
        remapped.targetRack = afs.targetRack == a ? b : a;
        g->add(std::make_unique<edit::SetProjectAfs>(remapped));
    }
    if (g->empty())
        return nullptr;
    return g;
}

std::unique_ptr<edit::Command> swapPatterns(const Project& p, int sa, int pa, int sb, int pb)
{
    if (! sceneOk(sa) || ! sceneOk(sb) || ! patternOk(pa) || ! patternOk(pb) || (sa == sb && pa == pb))
        return nullptr;
    auto g = std::make_unique<edit::CommandGroup>("SWAP PATTERN");
    if (patternOf(p, sa, pa) != patternOf(p, sb, pb))
    {
        g->add(exchangePattern("SWAP PATTERN", sa, pa, patternOf(p, sb, pb)));
        g->add(exchangePattern("SWAP PATTERN", sb, pb, patternOf(p, sa, pa)));
    }
    const auto ma = patternMotion(p, sa, pa), mb = patternMotion(p, sb, pb);
    if (sa == sb)
    {
        for (int t = 0; t < base::kTracks; ++t)
        {
            const auto& all = p.scenes[at(sa)].tracks[at(t)].motion;
            if (sameLanes(ma[at(t)], mb[at(t)]))
                continue;
            addMotion(*g, p, sa, t, withLanes(withLanes(all, pa, mb[at(t)]), pb, ma[at(t)]));
        }
    }
    else
    {
        putPatternMotion(*g, p, sa, pa, mb);
        putPatternMotion(*g, p, sb, pb, ma);
    }
    return finish(std::move(g));
}

std::unique_ptr<edit::Command> resetScene(const Project& p, int scene)
{
    if (! sceneOk(scene))
        return nullptr;
    auto fresh = std::make_unique<Scene>(defaultScene(scene));
    const auto& afs = p.settings.afs;
    const bool clearAfs = afs.enabled && afs.routeMode != model::AfsRouteMode::Master &&
                          afs.targetKind != model::AfsTargetKind::Master && afs.targetRack == scene;
    auto g = std::make_unique<edit::CommandGroup>("DELETE SCENE");
    if (*fresh != p.scenes[at(scene)])
        g->add(edit::makeExchange("DELETE SCENE", edit::sceneSlot(sceneIx(scene)), std::move(fresh)));
    if (clearAfs)
        g->add(std::make_unique<edit::SetProjectAfs>(clearedRackAfs(p)));
    return finish(std::move(g));
}

std::unique_ptr<edit::Command> resetPattern(const Project& p, int scene, int pattern)
{
    if (! sceneOk(scene) || ! patternOk(pattern))
        return nullptr;
    auto g = std::make_unique<edit::CommandGroup>("DELETE PATTERN");
    if (patternOf(p, scene, pattern) != Pattern{})
        g->add(exchangePattern("DELETE PATTERN", scene, pattern, Pattern{}));
    putPatternMotion(*g, p, scene, pattern, {});
    return finish(std::move(g));
}

std::unique_ptr<edit::Command> clearSteps(const Project& p, int scene, int pattern, int track, int first, int count)
{
    if (! sceneOk(scene) || ! patternOk(pattern) || (track != -1 && ! trackOk(track)) || first < 0 || count < 1 ||
        first + count > base::kStepsPerPattern)
        return nullptr;
    Pattern next = patternOf(p, scene, pattern);
    for (int t = 0; t < base::kTracks; ++t)
    {
        if (track >= 0 && t != track)
            continue;
        for (int s = first; s < first + count; ++s)
        {
            next.cells[at(t)][at(s)] = model::StepCell{};
            clearLocksAt(next, s, t);
            clearOverrideAt(next, s, t);
        }
    }
    if (next == patternOf(p, scene, pattern))
        return nullptr;
    return exchangePattern("DELETE STEPS", scene, pattern, std::move(next));
}

std::unique_ptr<edit::Command> resetTrack(const Project& p, int scene, int track, bool withSequence)
{
    if (! sceneOk(scene) || ! trackOk(track))
        return nullptr;
    auto g = std::make_unique<edit::CommandGroup>("DELETE TRACK");
    const auto& old = p.scenes[at(scene)].tracks[at(track)];
    auto fresh = std::make_unique<Track>(defaultTrack(track));
    if (! withSequence)
        fresh->motion = old.motion;
    if (*fresh != old)
    {
        g->add(edit::makeExchange("DELETE TRACK", edit::trackSlot(sceneIx(scene), base::TrackIndex{track}),
                                  std::move(fresh)));
        g->add(std::make_unique<Touch>(edit::StructuralChange{
            edit::Structure::Motion, base::Scope::ofTrack(sceneIx(scene), base::TrackIndex{track}), {}}));
    }
    if (withSequence)
    {
        for (int pat = 0; pat < base::kPatterns; ++pat)
        {
            Pattern np = patternOf(p, scene, pat);
            putColumn(np, track, Column{});
            if (np != patternOf(p, scene, pat))
                g->add(exchangePattern("DELETE TRACK", scene, pat, std::move(np)));
        }
        if (p.scenes[at(scene)].trackPatterns[at(track)] != 0)
            g->add(std::make_unique<SetTrackPattern>(scene, track, 0));
    }
    const auto& afs = p.settings.afs;
    if (afs.enabled && afs.routeMode != model::AfsRouteMode::Master &&
        afs.targetKind == model::AfsTargetKind::Track && afs.targetRack == scene && afs.sendTrack == track)
    {
        g->add(std::make_unique<edit::SetProjectAfs>(clearedRackAfs(p)));
    }
    return finish(std::move(g));
}

std::unique_ptr<edit::Command> renameScene(const Project& p, int scene, std::string_view name)
{
    if (! sceneOk(scene))
        return nullptr;
    if (name.size() > kMaxSceneName)
    {
        std::size_t n = kMaxSceneName;
        while (n > 0 && (static_cast<unsigned char>(name[n]) & 0xC0u) == 0x80u) // lint-ok: UTF-8 continuation bits
            --n;                                                                // not inside a UTF-8 sequence
        name = name.substr(0, n);
    }
    if (p.scenes[at(scene)].name == name)
        return nullptr;
    return std::make_unique<SetName>(scene, std::string(name));
}

std::unique_ptr<edit::Command> setCurrent(const Project& p, int scene, int pattern)
{
    if (! sceneOk(scene) || ! patternOk(pattern) ||
        (p.settings.currentScene == scene && p.settings.currentPattern == pattern))
        return nullptr;
    std::optional<double> tempo;
    if (p.scenes[at(scene)].bus.launchMode == model::LaunchMode::Exclusive)
    {
        tempo = p.scenes[at(scene)].bpm;
    }
    return std::make_unique<SetCurrent>(scene, pattern, tempo);
}
} // namespace domain::scenes
