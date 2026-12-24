// SET SLICE (setslice/Commands.md): view "slices" — the selected track's slice grid in the current scene resolved
// against the buffer it plays (domain/SliceEdits slicePoints) — and the commands slice.add, slice.delete,
// slice.move (coarse: snapped to a zero crossing within ±5 ms, SLC-006), slice.moveFine, slice.area, and
// slice.setCount (GRID SLICE's choice: a = track, b = 2 … 64; the popup asks before discarding edited points).
// The engine's slice map follows through the sample hook (app/SampleHost installSlices).
#include "app/views/track/TrackShared.h"

#include "app/SampleHost.h"
#include "domain/SliceEdits.h"
#include "dsp/SampleBuffer.h"
#include "gui/screens/setslice/SliceView.h"
#include "model/Project.h"

#include <array>
#include <memory>

namespace app::track
{
namespace
{
struct SlicesPart
{
    explicit SlicesPart(Shared& s) : sh(s) {}
    Shared& sh;
    gui::screens::SliceView view;
    std::array<std::int64_t, domain::slice::kMaxSlices> starts{};

    const model::SliceSettings& settings(int track) const noexcept
    {
        return sh.project()
            .scenes[static_cast<std::size_t>(sh.scene())]
            .tracks[static_cast<std::size_t>(track & (base::kTracks - 1))]
            .slices;
    }
    std::int64_t frames(int track) const noexcept
    {
        const auto* b = sh.buffer(track);
        return b != nullptr ? b->frames : 0;
    }

    const gui::screens::SliceView* fill()
    {
        const int t = sh.track();
        const auto& s = settings(t);
        const auto n = frames(t);
        const auto pts = domain::slice::slicePoints(s, n);
        view = {};
        view.gridCount = domain::slice::gridCountOf(s);
        view.customPoints = false;
        for (int i = 0; i < pts.count; ++i)
        {
            const auto& p = pts.point[static_cast<std::size_t>(i)];
            starts[static_cast<std::size_t>(i)] = p.frame;
            if (i < static_cast<int>(view.colours.size()))
                view.colours[static_cast<std::size_t>(i)] = static_cast<std::int8_t>(domain::slice::sliceColour(s, i));
            if (p.grid < 0 || p.moved)
            {
                view.edited |= std::uint64_t{1} << i;
                view.customPoints = true;
            }
            if (p.grid < 0 && i > 0)
                view.deletable |= std::uint64_t{1} << i;
        }
        view.starts = {starts.data(), static_cast<std::size_t>(pts.count)};
        view.canAdd = domain::slice::canAdd(s, n);
        view.area = domain::slice::clampArea(s.windowOffset, pts.count > 0 ? pts.count : view.gridCount);
        return &view;
    }

    bool move(const gui::UiCommand& c, bool fine)
    {
        const int t = c.a & (base::kTracks - 1);
        return domain::slice::movePoint(sh.bus(), sh.scene(), t, c.b, c.c, frames(t), fine ? nullptr : sh.buffer(t));
    }
};
} // namespace

void registerSlices(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<SlicesPart>(sh);
    r.addView(params::RouteId::Slices, [part] { return static_cast<const void*>(part->fill()); });
    r.addCommand("slice.add",
                 [part](const gui::UiCommand& c)
                 {
                     const int t = c.a & (base::kTracks - 1);
                     const auto n = part->frames(t);
                     const auto at = domain::slice::addFrame(part->settings(t), c.b, c.c, n);
                     return domain::slice::addPoint(part->sh.bus(), part->sh.scene(), t, at, n);
                 });
    r.addCommand("slice.delete",
                 [part](const gui::UiCommand& c)
                 {
                     const int t = c.a & (base::kTracks - 1);
                     return domain::slice::deletePoint(part->sh.bus(), part->sh.scene(), t, c.b, part->frames(t));
                 });
    r.addCommand("slice.move", [part](const gui::UiCommand& c) { return part->move(c, false); });
    r.addCommand("slice.moveFine", [part](const gui::UiCommand& c) { return part->move(c, true); });
    r.addCommand("slice.area",
                 [part](const gui::UiCommand& c)
                 {
                     const int t = c.a & (base::kTracks - 1);
                     return domain::slice::setArea(part->sh.bus(), part->sh.scene(), t, c.b, part->frames(t));
                 });
    r.addCommand("slice.setCount",
                 [part](const gui::UiCommand& c)
                 {
                     const int t = c.a & (base::kTracks - 1);
                     return domain::slice::setCount(part->sh.bus(), part->sh.scene(), t, c.b, part->frames(t));
                 });
    r.addCommand("slice.setColour",
                 [part](const gui::UiCommand& c) {
                     return domain::slice::setSliceColour(part->sh.bus(), part->sh.scene(), c.a & (base::kTracks - 1),
                                                          c.b, c.c);
                 });
    r.addCommand("slice.auto",
                 [part](const gui::UiCommand& c)
                 {
                     const int s = c.a >= 0 ? (c.a & (base::kScenes - 1)) : part->sh.scene();
                     const int t = c.b >= 0 ? (c.b & (base::kTracks - 1)) : part->sh.track();
                     const dsp::SampleBuffer* buf =
                         part->sh.ctx.samples != nullptr ? part->sh.ctx.samples->currentSample(s, t) : nullptr;
                     if (buf == nullptr || buf->frames <= 0)
                         return false;
                     const int pct = c.c <= 0 ? 50 : std::clamp(c.c, 1, 100);
                     const float sensitivity = static_cast<float>(pct) / 100.0f;
                     return domain::slice::applyAutoSlice(part->sh.bus(), s, t, *buf, sensitivity);
                 });
}
} // namespace app::track
