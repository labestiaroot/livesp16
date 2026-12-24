#include "domain/SliceEdits.h"

#include "domain/ModelSlots.h"
#include "dsp/SampleBuffer.h"
#include "dsp/SampleOps.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "model/Project.h"

#include <algorithm>
#include <climits>
#include <cmath>

namespace domain::slice
{
namespace
{
const model::SliceSettings& settingsOf(const model::Project& p, int scene, int track) noexcept
{
    return p.scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))]
        .tracks[static_cast<std::size_t>(track & (base::kTracks - 1))]
        .slices;
}

void commit(edit::CommandBus& bus, int scene, int track, model::SliceSettings next, std::string_view label,
            edit::Coalesce c)
{
    bus.execute(edit::makeSetValue(label, sliceValue(scene & (base::kScenes - 1), track & (base::kTracks - 1)),
                                   std::move(next), c));
}

// The stored (tag, frame) pair of a point (its index in pairs), −1 for an unmoved grid point.
int storedPair(const model::SliceSettings& s, const SlicePoint& pt) noexcept
{
    for (std::size_t i = 0; i + 1 < s.grids.size(); i += 2)
    {
        if (pt.grid >= 0 && s.grids[i] == pt.grid)
            return static_cast<int>(i / 2);
        if (pt.grid < 0 && s.grids[i] == kAddedTag && s.grids[i + 1] == pt.frame)
            return static_cast<int>(i / 2);
    }
    return -1;
}

void erasePair(model::SliceSettings& s, int pair)
{
    const auto at = s.grids.begin() + 2 * pair;
    s.grids.erase(at, at + 2);
}

float valueAt(const dsp::SampleBuffer& b, std::int64_t i) noexcept
{
    return b.channels > 1 ? b.sampleAt(0, i) + b.sampleAt(1, i) : b.sampleAt(0, i);
}
} // namespace

int validCount(int count) noexcept
{
    if (count <= 0)
        return kDefaultCount;
    int best = kGridCounts[0];
    for (const int c : kGridCounts)
        if (std::abs(c - count) < std::abs(best - count))
            best = c;
    return best;
}

int gridCountOf(const model::SliceSettings& s) noexcept
{
    return s.gridCount >= 1 && s.gridCount <= kMaxSlices ? s.gridCount : validCount(s.gridCount);
}

int sliceCount(const model::SliceSettings& s) noexcept
{
    int added = 0;
    for (std::size_t i = 0; i + 1 < s.grids.size(); i += 2)
        if (s.grids[i] == kAddedTag)
            ++added;
    return std::clamp(gridCountOf(s) + added, 1, kMaxSlices);
}

int sliceColour(const model::SliceSettings& s, int slice) noexcept
{
    if (slice >= 0 && slice < static_cast<int>(s.colours.size()) && s.colours[static_cast<std::size_t>(slice)] >= 0)
        return static_cast<int>(s.colours[static_cast<std::size_t>(slice)] & (base::kTracks - 1));
    return slice >= 0 ? (slice & (base::kTracks - 1)) : 0;
}

SlicePoints slicePoints(const model::SliceSettings& s, std::int64_t frames) noexcept
{
    SlicePoints out;
    out.frames = std::max<std::int64_t>(frames, 0);
    if (frames <= 0)
        return out;
    const int n = gridCountOf(s);
    std::int64_t start0 = 0;
    for (std::size_t i = 0; i + 1 < s.grids.size(); i += 2)
        if (s.grids[i] == 0)
            start0 = s.grids[i + 1];
    const bool hasStart0 = start0 > 0 && start0 < frames;
    const bool useSubdividedGrid = hasStart0 && n > 1 && gridFrame(1, n, frames) <= start0;
    // Candidates: the grid with its moved points, then the added points.
    std::array<SlicePoint, 2 * kMaxSlices> cand{};
    std::array<bool, kMaxSlices> hasExplicitOverride{};
    int m = 0;
    for (int g = 0; g < n; ++g)
    {
        std::int64_t frame = gridFrame(g, n, frames);
        if (useSubdividedGrid && g > 0)
            frame = start0 + (static_cast<std::int64_t>(g) * (frames - start0)) / static_cast<std::int64_t>(n);
        cand[static_cast<std::size_t>(m++)] = {frame, static_cast<std::int8_t>(g), false};
    }
    for (std::size_t i = 0; i + 1 < s.grids.size(); i += 2)
    {
        const std::int64_t tag = s.grids[i], frame = s.grids[i + 1];
        if (tag >= 0 && tag < n)
        {
            auto& p = cand[static_cast<std::size_t>(tag)];
            p.frame = frame;
            p.moved = frame != gridFrame(static_cast<int>(tag), n, frames);
            hasExplicitOverride[static_cast<std::size_t>(tag)] = true;
        }
        else if (tag == kAddedTag && m < static_cast<int>(cand.size()))
            cand[static_cast<std::size_t>(m++)] = {frame, -1, false};
    }
    if (hasStart0)
    {
        for (int g = 1; g < n; ++g)
        {
            auto& p = cand[static_cast<std::size_t>(g)];
            if (! hasExplicitOverride[static_cast<std::size_t>(g)] && p.frame <= start0)
                p.frame = -1;
        }
    }
    // Stable by frame: a grid point before an added point on the same frame.
    std::stable_sort(cand.begin(), cand.begin() + m,
                     [](const SlicePoint& a, const SlicePoint& b) { return a.frame < b.frame; });
    for (int i = 0; i < m && out.count < kMaxSlices; ++i)
    {
        const SlicePoint& p = cand[static_cast<std::size_t>(i)];
        if (p.frame < 0 || p.frame >= frames)
            continue;
        if (out.count > 0 && p.frame <= out.point[static_cast<std::size_t>(out.count - 1)].frame)
            continue; // a slice is never empty
        out.point[static_cast<std::size_t>(out.count++)] = p;
    }
    return out;
}

int areaCount(int slices) noexcept
{
    return slices <= base::kPads ? 1 : (slices + base::kPads - 1) / base::kPads;
}

int clampArea(int area, int slices) noexcept
{
    return std::clamp(area, 0, areaCount(slices) - 1);
}

model::slice::SliceTable buildTable(const model::SliceSettings& s, std::int64_t frames) noexcept
{
    const SlicePoints pts = slicePoints(s, frames);
    model::slice::SliceTable t;
    t.slices = pts.count;
    t.window = clampArea(s.windowOffset, pts.count);
    t.frames = pts.frames;
    for (int i = 0; i < pts.count; ++i)
        t.points[static_cast<std::size_t>(i)] = pts.start(i);
    t.points[static_cast<std::size_t>(pts.count)] = pts.frames;
    return t;
}

int editedPoints(const model::SliceSettings& s) noexcept
{
    return static_cast<int>(s.grids.size() / 2);
}

bool canAdd(const model::SliceSettings& s, std::int64_t frames) noexcept
{
    return frames > 1 && slicePoints(s, frames).count < kMaxSlices;
}

bool canDelete(const model::SliceSettings& s, int slice, std::int64_t frames) noexcept
{
    const SlicePoints pts = slicePoints(s, frames);
    return slice > 0 && slice < pts.count && pts.point[static_cast<std::size_t>(slice)].grid < 0;
}

std::int64_t addFrame(const model::SliceSettings& s, int slice, std::int64_t playhead, std::int64_t frames) noexcept
{
    const SlicePoints pts = slicePoints(s, frames);
    if (pts.count == 0)
        return 0;
    slice = std::clamp(slice, 0, pts.count - 1);
    const std::int64_t a = pts.start(slice), b = pts.end(slice);
    if (playhead > a && playhead < b)
        return playhead;
    return a + (b - a) / 2;
}

int windowFrames(const dsp::SampleBuffer& b, double ms) noexcept
{
    const double rate = b.sampleRate > 0.0 ? b.sampleRate : 44100.0;
    return static_cast<int>(std::lround(ms * 0.001 * rate));
}

std::int64_t nearestZeroCrossing(const dsp::SampleBuffer& b, std::int64_t frame, int window) noexcept
{
    if (b.frames < 2 || (b.ch[0] == nullptr && b.ch16[0] == nullptr))
        return std::max<std::int64_t>(frame, 0);
    const std::int64_t last = b.frames - 1;
    const std::int64_t at = std::clamp<std::int64_t>(frame, 0, last);
    const std::int64_t w = std::max(window, 0);
    const std::int64_t lo = std::max<std::int64_t>(at - w, 1), hi = std::min(at + w, last);
    std::int64_t best = at, bestDist = INT64_MAX;
    for (std::int64_t f = lo; f <= hi; ++f)
        if (std::signbit(valueAt(b, f - 1)) != std::signbit(valueAt(b, f)))
            if (const std::int64_t d = f > at ? f - at : at - f; d < bestDist)
                best = f, bestDist = d;
    return best;
}

bool setCount(edit::CommandBus& bus, int scene, int track, int count, std::int64_t frames)
{
    const auto& now = settingsOf(bus.project(), scene, track);
    model::SliceSettings s = now;
    const int n = validCount(count);
    s.gridCount = n;

    std::int64_t start0 = 0;
    if (frames > 0)
    {
        const SlicePoints curPts = slicePoints(now, frames);
        start0 = curPts.count > 0 ? curPts.start(0) : 0;
        start0 = frames > n ? std::clamp<std::int64_t>(start0, 0, frames - n - 1) : 0;
    }
    else
    {
        for (std::size_t i = 0; i + 1 < now.grids.size(); i += 2)
        {
            if (now.grids[i] == 0 && now.grids[i + 1] > 0)
            {
                start0 = now.grids[i + 1];
                break;
            }
        }
    }

    s.grids.clear();
    if (start0 > 0)
    {
        if (frames > n)
        {
            const std::int64_t span = frames - start0;
            for (int g = 0; g < n; ++g)
            {
                const std::int64_t pt = start0 + static_cast<std::int64_t>(g) * span / n;
                if (pt != gridFrame(g, n, frames))
                    s.grids.insert(s.grids.end(), {static_cast<std::int64_t>(g), pt});
            }
        }
        else
        {
            s.grids.insert(s.grids.end(), {std::int64_t{0}, start0});
        }
    }
    s.windowOffset = clampArea(s.windowOffset, s.gridCount);
    if (s == now)
        return false;
    commit(bus, scene, track, std::move(s), "GRID SLICE", edit::Coalesce::No);
    return true;
}

bool movePoint(edit::CommandBus& bus, int scene, int track, int slice, std::int64_t frame, std::int64_t frames,
               const dsp::SampleBuffer* buffer)
{
    const auto& cur = settingsOf(bus.project(), scene, track);
    const SlicePoints pts = slicePoints(cur, frames);
    if (slice < 0 || slice >= pts.count)
        return false;
    if (buffer != nullptr && buffer->frames == frames)
        if (const auto z = nearestZeroCrossing(*buffer, frame, windowFrames(*buffer)); z != pts.start(slice))
            frame = z;
    const std::int64_t lo = slice > 0 ? pts.start(slice - 1) + 1 : 0;
    const std::int64_t hi = pts.end(slice) - 1;
    if (hi < lo)
        return false;
    frame = std::clamp(frame, lo, hi);
    const auto& pt = pts.point[static_cast<std::size_t>(slice)];
    if (frame == pt.frame)
        return false;
    model::SliceSettings s = cur;
    if (const int pair = storedPair(s, pt); pair >= 0)
        erasePair(s, pair);
    if (pt.grid >= 0)
    {
        if (frame != gridFrame(pt.grid, gridCountOf(s), frames)) // back on the grid = not moved
            s.grids.insert(s.grids.end(), {static_cast<std::int64_t>(pt.grid), frame});
    }
    else
        s.grids.insert(s.grids.end(), {kAddedTag, frame});
    commit(bus, scene, track, std::move(s), "POSITION", edit::Coalesce::Yes);
    return true;
}

bool addPoint(edit::CommandBus& bus, int scene, int track, std::int64_t frame, std::int64_t frames)
{
    const auto& cur = settingsOf(bus.project(), scene, track);
    if (! canAdd(cur, frames) || frame <= 0 || frame >= frames)
        return false;
    const SlicePoints pts = slicePoints(cur, frames);
    for (int i = 0; i < pts.count; ++i)
        if (pts.start(i) == frame)
            return false; // already a point: a slice is never empty
    model::SliceSettings s = cur;
    s.grids.insert(s.grids.end(), {kAddedTag, frame});
    commit(bus, scene, track, std::move(s), "ADD SLICE", edit::Coalesce::No);
    return true;
}

bool deletePoint(edit::CommandBus& bus, int scene, int track, int slice, std::int64_t frames)
{
    const auto& cur = settingsOf(bus.project(), scene, track);
    if (! canDelete(cur, slice, frames))
        return false;
    const SlicePoints pts = slicePoints(cur, frames);
    model::SliceSettings s = cur;
    const int pair = storedPair(s, pts.point[static_cast<std::size_t>(slice)]);
    if (pair < 0)
        return false;
    erasePair(s, pair);
    s.windowOffset = clampArea(s.windowOffset, pts.count - 1);
    commit(bus, scene, track, std::move(s), "DELETE SLICE", edit::Coalesce::No);
    return true;
}

bool setArea(edit::CommandBus& bus, int scene, int track, int area, std::int64_t frames)
{
    const auto& cur = settingsOf(bus.project(), scene, track);
    model::SliceSettings s = cur;
    const int count = frames > 0 ? slicePoints(s, frames).count : gridCountOf(s);
    s.windowOffset = clampArea(area, count);
    if (s == cur)
        return false;
    commit(bus, scene, track, std::move(s), "AREA", edit::Coalesce::Yes);
    return true;
}

bool setSliceColour(edit::CommandBus& bus, int scene, int track, int slice, int colourIndex)
{
    if (slice < 0 || slice >= kMaxSlices)
        return false;
    const int colour = ((colourIndex % base::kTracks) + base::kTracks) % base::kTracks;
    const auto& cur = settingsOf(bus.project(), scene, track);
    if (sliceColour(cur, slice) == colour && slice < static_cast<int>(cur.colours.size()) &&
        cur.colours[static_cast<std::size_t>(slice)] == colour)
        return false;
    model::SliceSettings s = cur;
    if (static_cast<int>(s.colours.size()) <= slice)
        s.colours.resize(static_cast<std::size_t>(slice + 1), -1);
    s.colours[static_cast<std::size_t>(slice)] = colour;
    commit(bus, scene, track, std::move(s), "SLICE COLOUR", edit::Coalesce::No);
    return true;
}

bool applyAutoSlice(edit::CommandBus& bus, int scene, int track, const dsp::SampleBuffer& buffer, float sensitivity01,
                    int maxSlices)
{
    if (buffer.frames <= 0)
        return false;
    const int cap = std::clamp(maxSlices, 1, kMaxSlices);
    const auto rawPts = dsp::detectTransientSlices(buffer, sensitivity01, cap);
    if (rawPts.empty())
        return false;

    const auto& cur = settingsOf(bus.project(), scene, track);
    const SlicePoints curPts = slicePoints(cur, buffer.frames);
    const std::int64_t start0 = curPts.count > 0 ? curPts.start(0) : 0;

    std::vector<std::int64_t> pts;
    if (start0 > 0 && buffer.frames > 1)
    {
        const std::int64_t clampedStart = std::min<std::int64_t>(start0, buffer.frames - 2);
        pts.push_back(clampedStart);
        for (const std::int64_t p : rawPts)
        {
            if (static_cast<int>(pts.size()) >= cap)
                break;
            if (p > pts.back() && p < buffer.frames)
                pts.push_back(p);
        }
    }
    else
    {
        pts = rawPts;
    }

    model::SliceSettings next = cur;
    const int n = static_cast<int>(pts.size());
    next.gridCount = n;
    next.grids.clear();
    for (int g = 0; g < n; ++g)
    {
        const std::int64_t pt = pts[static_cast<std::size_t>(g)];
        if (pt != gridFrame(g, n, buffer.frames))
            next.grids.insert(next.grids.end(), {static_cast<std::int64_t>(g), pt});
    }
    next.windowOffset = clampArea(next.windowOffset, n);
    if (next == cur)
        return false;
    commit(bus, scene, track, std::move(next), "AUTO SLICE", edit::Coalesce::No);
    return true;
}
} // namespace domain::slice
