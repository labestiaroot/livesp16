// RENDER AUDIO (07-ui-design/screens/project.md "Layout — RENDER AUDIO", UID-858…860; 03-ui/screens.md
// RENDER; REN-001…005, ARR-009). Screen id `project.renderAudio` (the PROJECT list's row 7 opens it; the id the
// PROJECT screen already used), template grid, breadcrumb HOME › PROJECT › RENDER AUDIO, slot A = BACK. Moved here from
// ui/screens/project (where it was laid out behind flag `render`) and wired to the offline render through
// RenderHost (the RenderService in the product).
//   - RENDERED TARGET: MIX (OUT1-2 MASTER on by default; OUT3-4 … OUT7-8 enabled via
//     RenderHost::availableMixOutputs(), falling back to OUT1-2 only when renderHost() == nullptr) and INDIVIDUAL
//     TRACKS 1–16 in pad order (empty tracks disabled). Each target that is on renders one file: MIX = the pattern
//     (or the song) on that stereo mix bus with the send / master FX; a track = that track through its insert FX on a
//     direct output (REN-001).
//   - RENDER MODE PATTERN | ARRANGEMENT (disabled while the arrangement is empty), REMAINDER CUT | WRAP | LEAVE
//     (render.remainder, REN-002), DESTINATION LIBRARY | EXTERNAL | TO TRACK (REN-003/004; TO TRACK needs one empty
//     track per file: the summary says so in `warn` and RENDER is disabled).
//   - Knobs: REPEATS (render.repeats walked 1×, 2×, 4×, 8×; disabled in ARRANGEMENT), BIT DEPTH (render.bitDepth,
//     `16-bit` / `24-bit` / `32-bit float`), NORMALIZE (render.normalize, REN-010).
//   - RENDER → the blocking Progress with CANCEL (live output muted meanwhile, REN-005); the end is a Toast with the
//     file count and the last file's analysis (peak, bars / BPM: REN-020/021); a failure or a cancel says so.
//   - Rotary: the tracks in pad order, then MIX, then the right column, then RENDER; push toggles / selects / renders.
#include "gui/screens/render/RenderColumns.h"
#include "gui/screens/render/RenderHost.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/FolderTabs.h"
#include "gui/widgets/Progress.h"
#include "gui/widgets/Segmented.h"

#include "base/Limits.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace gui::screens
{

namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr std::string_view kModes[] = {"PATTERN", "ARRANGEMENT"};
constexpr std::string_view kRemainders[] = {"CUT", "WRAP", "LEAVE"};
constexpr std::string_view kDestinations[] = {"SD / LIB", "USB", "TO TRACK"};
constexpr std::string_view kBitDepths[] = {"16-bit", "24-bit", "32-bit float"};
constexpr std::string_view kRepeatsText[] = {"1\xC3\x97", "2\xC3\x97", "4\xC3\x97", "8\xC3\x97"};
constexpr int kRepeats[] = {1, 2, 4, 8};

// PR-D2 D-15: Full-screen Two-Layer Multi-Rack Render Audio on strict 4 lpx grid (1248x528, y=128..656).
constexpr RectF kLeftPanel {16, L::contentTop, 776, L::contentH};   // FolderTabs [RACKS | TRACKS]
constexpr RectF kRightPanel {808, L::contentTop, 456, L::contentH}; // Settings + summary + RENDER
constexpr RectF kAllStemsBtn {624, L::contentTop, 80, 36};
constexpr RectF kClearStemsBtn {712, L::contentTop, 80, 36};
constexpr RectF kSummaryBox {824, 444, 424, 92};
constexpr RectF kFilesBox {824, 556, 220, 88};
constexpr RectF kRender {1056, 556, 192, 88}; // covers (1168, 587) for tapRender()
constexpr RectF mixToggle(int i) noexcept
{
    return {32 + 188 * static_cast<float>(i), 212, 180, 60};
}
constexpr RectF rackToggle(int r1) noexcept // 16 Racks in 4x4 pad order on RACKS tab
{
    const int col = (r1 - 1) % 4;
    const int row = 3 - (r1 - 1) / 4;
    return {32 + 188 * static_cast<float>(col), 316 + 84 * static_cast<float>(row), 180, 76};
}
constexpr RectF trackToggle(int t1) noexcept // 16 Tracks in 4x4 pad order on TRACKS tab
{
    const int col = (t1 - 1) % 4;
    const int row = 3 - (t1 - 1) / 4;
    return {32 + 188 * static_cast<float>(col), 212 + 108 * static_cast<float>(row), 180, 100};
}
constexpr RectF kSegments[3] = {{824, 176, 424, 56}, {824, 272, 424, 56}, {824, 368, 424, 56}};
constexpr FolderTabItem kLayerTabs[2] = {{"RACKS", 0, true}, {"TRACKS", 0, true}};
constexpr FolderTabsModel makeTabsModel(int active) noexcept
{
    return FolderTabsModel {kLeftPanel, 40.0f, 180.0f, 364.0f, 4.0f, kLayerTabs, active, -1, 0};
}
static_assert(L::onGrid(kLeftPanel) && L::onGrid(kRightPanel) && L::onGrid(kSummaryBox) && L::onGrid(kFilesBox) &&
              L::onGrid(kRender) && L::onGrid(kAllStemsBtn) && L::onGrid(kClearStemsBtn));
static_assert(L::onGrid(mixToggle(0)) && L::onGrid(mixToggle(3)) && L::onGrid(rackToggle(1)) &&
              L::onGrid(rackToggle(16)) && L::onGrid(trackToggle(1)) && L::onGrid(trackToggle(16)));
static_assert(L::onGrid(kSegments[0]) && L::onGrid(kSegments[1]) && L::onGrid(kSegments[2]));
static_assert(L::insideTemplate(BodyTemplate::Grid, kLeftPanel) && L::insideTemplate(BodyTemplate::Grid, kRightPanel));

constexpr const char* kTrackLabels[] = {"TRACK 1",  "TRACK 2",  "TRACK 3",  "TRACK 4",  "TRACK 5",  "TRACK 6",
                                        "TRACK 7",  "TRACK 8",  "TRACK 9",  "TRACK 10", "TRACK 11", "TRACK 12",
                                        "TRACK 13", "TRACK 14", "TRACK 15", "TRACK 16"};
constexpr const char* kRackLabels[] = {"RACK 01", "RACK 02", "RACK 03", "RACK 04", "RACK 05", "RACK 06",
                                       "RACK 07", "RACK 08", "RACK 09", "RACK 10", "RACK 11", "RACK 12",
                                       "RACK 13", "RACK 14", "RACK 15", "RACK 16"};
// Focus order: active tab 16 stems in pad order, then MIX (on RACKS tab), then right column, then RENDER.
constexpr int kFocusCount = base::kTracks + 4 + 3 + 1, kFocusMix = base::kTracks, kFocusMode = 20, kFocusRemainder = 21,
              kFocusDestination = 22, kFocusRender = 23;
constexpr int trackAtFocus(int f) noexcept // focus 0–15 → slot 1–16 in pad order
{
    return 13 - 4 * (f / 4) + f % 4;
}

class RenderAudio final : public Widget, public StripOwner
{
public:
    using Memory = gui::UiSessionMemory::Render;
    Memory& memory() const noexcept { return shell_->state().sessionMemory.render; }

    explicit RenderAudio(const BodyArgs& a) noexcept : shell_(a.host)
    {
        if (const auto* h = renderHost())
            seenFinished_ = h->status().finished;
    }
    ~RenderAudio() override
    {
        *alive_ = false;
        if (progress_ != nullptr)
        {
            progress_->done();
            progress_ = nullptr;
        }
    }
    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }
    int focus() const noexcept { return memory().focus; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const float rad = std::min(ctx.style.cornerRadius, 2.0f);
        auto& mem = memory();
        poll();
        if (! arrangementAvailable())
            mem.mode = 0;
        const int focus = mem.focus;
        const auto tabs = makeTabsModel(mem.layer);
        FolderTabs::draw(dl, ctx, tabs);
        Button::draw(dl, ctx, kAllStemsBtn, {"ALL", ButtonStyle::Plain});
        Button::draw(dl, ctx, kClearStemsBtn, {"NONE", ButtonStyle::Plain});

        if (mem.layer == 0)
        {
            caption(dl, ctx, 32, 192, 744, "MASTER / MIX BUSES", p.surface1);
            static constexpr std::string_view mix[4][2] = {
                {"OUT1-2", "MASTER"}, {"OUT3-4", {}}, {"OUT5-6", {}}, {"OUT7-8", {}}};
            const auto mixEnabled = mixEnabledMask();
            for (int i = 0; i < 4; ++i)
                ledToggle(dl, ctx, mixToggle(i), mix[i][0], mix[i][1], (mem.mix >> i & 1u) != 0,
                          (mixEnabled & (1u << i)) == 0, focus == kFocusMix + i, p.accent);

            caption(dl, ctx, 32, 296, 744, "16 RACKS STEMS", p.surface1);
            for (int f = 0; f < base::kRacks; ++f)
            {
                const int r1 = trackAtFocus(f);
                const std::string_view sub = rackSubLabel(r1);
                const std::uint32_t col = theme::sceneColour(r1);
                ledToggle(dl, ctx, rackToggle(r1), kRackLabels[r1 - 1], sub, (mem.racks >> (r1 - 1) & 1u) != 0,
                          rackEmpty(r1), focus == f, col);
            }
        }
        else
        {
            caption(dl, ctx, 32, 192, 744, "TRACKS STEMS", p.surface1);
            for (int f = 0; f < base::kTracks; ++f)
            {
                const int t = trackAtFocus(f);
                const std::string_view sub = trackSubLabel(t);
                const std::uint32_t col = shell_ != nullptr ? theme::trackColour(padColour(*shell_, t)) : p.accent;
                ledToggle(dl, ctx, trackToggle(t), kTrackLabels[t - 1], sub, (mem.tracks >> (t - 1) & 1u) != 0,
                          empty(t), focus == f, col);
            }
        }

        // Right settings & action container.
        dl.fill(kRightPanel, p.surface1, rad);
        dl.stroke(kRightPanel, p.borderStrong, ctx.style.outlineWidth, rad);
        static constexpr std::string_view captions[3] = {"RENDER MODE", "REMAINDER", "DESTINATION"};
        const std::span<const std::string_view> items[3] = {kModes, kRemainders, kDestinations};
        const int selected[3] = {mem.mode, remainder(), mem.destination};
        for (int k = 0; k < 3; ++k)
        {
            caption(dl, ctx, 824, kSegments[k].y - 16, 424, captions[k], p.surface1);
            SegmentedModel m {items[k], selected[k], k == 0 && ! arrangementAvailable() ? 2u : 0u, {}, p.surface1,
                              focus == kFocusMode + k};
            Segmented::draw(dl, ctx, kSegments[k], m);
        }

        const int mixFiles = mixTargetCount();
        const int rackFiles = rackTargetCount();
        const int trackFiles = trackTargetCount();
        const int files = mixFiles + rackFiles + trackFiles;
        const int free = freeTracks();
        bool blocked = files == 0;
        std::uint32_t ink = p.text2;
        if (files == 0)
            summary_.set("Choose at least one target");
        else if (mem.destination == 2 && free < files)
        {
            summary_.format("Needs %d empty track%s, %d free", files, files == 1 ? "" : "s", free);
            ink = p.warn;
            blocked = true;
        }
        else
        {
            const auto where = mem.destination == 2 ? std::string_view("empty tracks") : destination();
            summary_.format("%.*s", static_cast<int>(where.size()), where.data());
        }

        dl.fill(kSummaryBox, p.surface2, rad);
        dl.stroke(kSummaryBox, blocked ? p.warn : p.borderStrong, ctx.style.outlineWidth, rad);
        breakdown_.format("MIX %d \xC2\xB7 RACKS %d \xC2\xB7 TRACKS %d", mixFiles, rackFiles, trackFiles);
        dl.text(kSummaryBox.x + 16, kSummaryBox.y + 28, Align::Left, TextStyleId::Caption, p.text2, breakdown_.view());
        dl.text(kSummaryBox.x + 16, kSummaryBox.y + 60, Align::Left, TextStyleId::Body, ink, summary_.view());

        dl.fill(kFilesBox, p.surface2, rad);
        dl.stroke(kFilesBox, p.borderStrong, ctx.style.outlineWidth, rad);
        dl.text(kFilesBox.x + kFilesBox.w * 0.5f, kFilesBox.y + 24, Align::Centre, TextStyleId::Caption, p.text3,
                "OUTPUT FILES");
        filesCountText_.format("%d FILE%s", files, files == 1 ? "" : "S");
        dl.text(kFilesBox.x + kFilesBox.w * 0.5f, kFilesBox.y + 58, Align::Centre, TextStyleId::Title,
                files > 0 ? p.text1 : p.text3, filesCountText_.view());

        Button::draw(dl, ctx, kRender,
                     {"RENDER", ButtonStyle::Primary, blocked || busy(), false, focus == kFocusRender});
    }

    bool dirty(double) const override { return busy() || progress_ != nullptr; }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (shell_ == nullptr)
            return false;
        auto& mem = memory();
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            mem.focus = std::clamp(mem.focus + e.value, 0, kFocusCount - 1);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            activate(mem.focus, -1);
            return true;
        }
        if (! touch::isTouch(e) || e.value != touch::kDown)
            return false;
        const float x = touch::x(e), y = touch::y(e);
        if (const int tab = FolderTabs::hitTest(makeTabsModel(mem.layer), x, y); tab >= 0)
        {
            mem.layer = tab;
            return true;
        }
        if (contains(kAllStemsBtn, x, y))
        {
            selectAllInLayer(true);
            return true;
        }
        if (contains(kClearStemsBtn, x, y))
        {
            selectAllInLayer(false);
            return true;
        }
        if (mem.layer == 0)
        {
            for (int i = 0; i < 4; ++i)
                if (contains(mixToggle(i), x, y))
                {
                    activate(kFocusMix + i, -1);
                    return true;
                }
            for (int f = 0; f < base::kRacks; ++f)
                if (contains(rackToggle(trackAtFocus(f)), x, y))
                {
                    activate(f, -1);
                    return true;
                }
        }
        else
        {
            for (int f = 0; f < base::kTracks; ++f)
                if (contains(trackToggle(trackAtFocus(f)), x, y))
                {
                    activate(f, -1);
                    return true;
                }
        }
        for (int k = 0; k < 3; ++k)
            if (contains(kSegments[k], x, y))
            {
                const int n = k == 0 ? 2 : 3;
                activate(kFocusMode + k,
                         std::clamp(static_cast<int>((x - kSegments[k].x) / (kSegments[k].w / static_cast<float>(n))),
                                    0, n - 1));
                return true;
            }
        if (contains(kRender, x, y))
        {
            activate(kFocusRender, -1);
            return true;
        }
        return false;
    }

    // --- StripOwner: REPEATS as 1× / 2× / 4× / 8×, BIT DEPTH spelled out (project.md "Knob strip") -----------------
    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        if (c.spec == nullptr)
            return;
        if (column0 == 0)
        {
            c.valueText = kRepeatsText[repeatIndex()];
            c.stepped = true;
            c.disabled = memory().mode == 1; // ARRANGEMENT renders the song once
        }
        else if (column0 == 1)
            c.valueText = kBitDepths[std::clamp(static_cast<int>(std::lround(c.value)), 0, 2)];
    }
    bool stripTurn(int column0, const ColumnSpec&, int detents, bool) override
    {
        if (column0 != 0 || shell_ == nullptr)
            return false;
        const int i = std::clamp(repeatIndex() + detents, 0, 3);
        if (shell_->values().spec("render.repeats") != nullptr)
            shell_->values().set("render.repeats", 0, static_cast<float>(kRepeats[i]));
        return true;
    }

private:
    float value(std::string_view id) const { return renderValue(shell_, id); }
    const RenderHost* renderHost() const
    {
        const auto* v = shell_ != nullptr ? shell_->viewAs<RenderView>("render") : nullptr;
        return v != nullptr ? v->host : nullptr;
    }
    RenderHost* renderHost()
    {
        const auto* v = shell_ != nullptr ? shell_->viewAs<RenderView>("render") : nullptr;
        return v != nullptr ? v->host : nullptr;
    }
    std::uint8_t mixEnabledMask() const noexcept
    {
        const auto* h = renderHost();
        return h != nullptr ? static_cast<std::uint8_t>(h->availableMixOutputs() & 0x0Fu) : std::uint8_t {1};
    }
    int repeatIndex() const
    {
        const int r = static_cast<int>(std::lround(value("render.repeats")));
        return r >= 8 ? 3 : r >= 4 ? 2 : r >= 2 ? 1 : 0;
    }
    int remainder() const { return std::clamp(static_cast<int>(std::lround(value("render.remainder"))), 0, 2); }
    bool arrangementAvailable() const
    {
        const auto* v = shell_ != nullptr ? shell_->viewAs<ArrangerView>("arranger") : nullptr;
        return v != nullptr && ! v->rows.empty();
    }
    bool busy() const
    {
        const auto* h = renderHost();
        return h != nullptr && h->status().busy;
    }
    std::string_view destination() const
    {
        const auto* h = renderHost();
        if (h == nullptr)
            return memory().destination == 1 ? std::string_view("the chosen folder")
                                             : std::string_view("Library / RenderedAudio");
        return h->destinationName(memory().destination == 1);
    }
    bool empty(int t) const
    {
        return shell_ != nullptr && ! shell_->state().tracks[static_cast<std::size_t>(t - 1)].hasContent;
    }
    bool rackEmpty(int r1) const
    {
        if (shell_ == nullptr || r1 < 1 || r1 > base::kRacks)
            return true;
        const auto& rk = shell_->state().racks[static_cast<std::size_t>(r1 - 1)];
        return ! rk.hasContent && (r1 - 1) != shell_->state().activeScene();
    }
    std::string_view rackSubLabel(int r1) const
    {
        if (shell_ == nullptr || r1 < 1 || r1 > base::kRacks)
            return {};
        const auto& rk = shell_->state().racks[static_cast<std::size_t>(r1 - 1)];
        if (! rk.name.view().empty())
            return rk.name.view();
        return rk.hasContent ? std::string_view("ACTIVE") : std::string_view("EMPTY");
    }
    std::string_view trackSubLabel(int t1) const
    {
        if (shell_ == nullptr || t1 < 1 || t1 > base::kTracks)
            return {};
        const auto& tr = shell_->state().tracks[static_cast<std::size_t>(t1 - 1)];
        if (! tr.name.empty())
            return tr.name;
        return tr.hasContent ? tr.typeBadge : std::string_view("EMPTY");
    }
    int mixTargetCount() const
    {
        const auto& mem = memory();
        const auto mixEnabled = mixEnabledMask();
        int n = 0;
        for (int i = 0; i < 4; ++i)
            n += (mem.mix >> i & 1u) != 0 && (mixEnabled >> i & 1u) != 0 ? 1 : 0;
        return n;
    }
    int rackTargetCount() const
    {
        const auto& mem = memory();
        int n = 0;
        for (int r = 1; r <= base::kRacks; ++r)
            n += (mem.racks >> (r - 1) & 1u) != 0 && ! rackEmpty(r) ? 1 : 0;
        return n;
    }
    int trackTargetCount() const
    {
        const auto& mem = memory();
        int n = 0;
        for (int t = 1; t <= base::kTracks; ++t)
            n += (mem.tracks >> (t - 1) & 1u) != 0 && ! empty(t) ? 1 : 0;
        return n;
    }
    int targets() const { return mixTargetCount() + rackTargetCount() + trackTargetCount(); }
    void selectAllInLayer(bool on)
    {
        auto& mem = memory();
        if (mem.layer == 0)
        {
            mem.racks = 0;
            if (on)
                for (int r = 1; r <= base::kRacks; ++r)
                    if (! rackEmpty(r))
                        mem.racks = static_cast<std::uint16_t>(mem.racks | (1u << (r - 1)));
        }
        else
        {
            mem.tracks = 0;
            if (on)
                for (int t = 1; t <= base::kTracks; ++t)
                    if (! empty(t))
                        mem.tracks = static_cast<std::uint16_t>(mem.tracks | (1u << (t - 1)));
        }
    }
    // Empty SAMPLE tracks of the current scene: where TO TRACK puts the files (REN-004).
    int freeTracks() const
    {
        if (shell_ == nullptr)
            return 0;
        int n = 0;
        for (int t = 1; t <= base::kTracks; ++t)
            n += empty(t) && trackMode(*shell_, t) == 0 ? 1 : 0;
        return n;
    }
    void activate(int f, int segment)
    {
        auto& mem = memory();
        mem.focus = f;
        if (f < base::kTracks)
        {
            const int slot = trackAtFocus(f);
            if (mem.layer == 0)
            {
                if (! rackEmpty(slot))
                    mem.racks = static_cast<std::uint16_t>(mem.racks ^ (1u << (slot - 1)));
            }
            else if (! empty(slot))
                mem.tracks = static_cast<std::uint16_t>(mem.tracks ^ (1u << (slot - 1)));
        }
        else if (f < kFocusMode)
        {
            if ((mixEnabledMask() >> (f - kFocusMix) & 1u) != 0)
                mem.mix = static_cast<std::uint8_t>(mem.mix ^ (1u << (f - kFocusMix)));
        }
        else if (f == kFocusMode)
        {
            const int want = segment >= 0 ? segment : (mem.mode + 1) % 2;
            mem.mode = want == 1 && ! arrangementAvailable() ? 0 : want;
        }
        else if (f == kFocusRemainder)
        {
            if (shell_->values().spec("render.remainder") != nullptr)
                shell_->values().set("render.remainder", 0,
                                     static_cast<float>(segment >= 0 ? segment : (remainder() + 1) % 3));
        }
        else if (f == kFocusDestination)
            mem.destination = segment >= 0 ? segment : (mem.destination + 1) % 3;
        else
            render();
    }

    // The batch: MIX first, then the tracks in number order; one job each (REN-001). The domain builds the jobs.
    void render()
    {
        auto& mem = memory();
        const int files = targets();
        if (files == 0 || busy())
            return;
        auto* host = renderHost();
        if (host == nullptr)
        {
            toast("Rendering is not available");
            return;
        }
        if (mem.destination == 2 && freeTracks() < files)
            return;
        RenderRequest req;
        const std::uint8_t mask = static_cast<std::uint8_t>(mem.mix & mixEnabledMask());
        req.mixOutputs = mask;
        req.mix = (mask & 1u) != 0;
        req.arrangement = mem.mode == 1;
        for (int t = 1; t <= base::kTracks; ++t)
            if ((mem.tracks >> (t - 1) & 1u) != 0 && ! empty(t))
                req.tracks |= 1u << (t - 1);
        if (req.mixOutputs == 0 && req.tracks == 0 && rackTargetCount() > 0)
        {
            req.mixOutputs = 1u;
            req.mix = true;
        }
        req.repeats = kRepeats[repeatIndex()];
        req.destination = mem.destination;
        req.scene = shell_->state().activeScene();
        req.pattern = (shell_->state().pattern - 1) & (base::kPatterns - 1);
        if (! host->start(req))
        {
            toast(host->status().error.empty() ? std::string("Render refused") : host->status().error);
            return;
        }
        ProgressRequest pr;
        pr.title = "RENDERING";
        pr.detail = files == 1 ? std::string("1 file") : std::to_string(files) + " files";
        pr.cancellable = true;
        pr.onCancel = [alive = alive_, shell = shell_, progPtr = &progress_]
        {
            if (*alive)
                *progPtr = nullptr; // the popup closes itself
            if (shell != nullptr)
            {
                if (const auto* v = shell->viewAs<RenderView>("render"); v != nullptr && v->host != nullptr)
                    v->host->cancel();
            }
        };
        progress_ = shell_->showProgress(std::move(pr));
    }

    // Once per frame: the batch's progress into the popup, its end into a Toast.
    void poll() const
    {
        const auto* host = renderHost();
        if (host == nullptr)
            return;
        const auto& s = host->status();
        if (progress_ != nullptr && s.busy)
        {
            detail_.format("File %d of %d", s.index + 1, s.count);
            progress_->set(s.fraction, detail_.view());
        }
        if (s.finished == seenFinished_)
            return;
        seenFinished_ = s.finished;
        if (progress_ != nullptr)
        {
            progress_->done();
            progress_ = nullptr;
        }
        if (shell_ == nullptr)
            return;
        std::string text;
        if (s.cancelled)
            text = "Render cancelled";
        else if (s.failed)
            text = "Render failed: " + s.error;
        else
        {
            char buf[160];
            std::snprintf(buf, sizeof buf, "%d file%s rendered \xC2\xB7 peak %.1f dBFS \xC2\xB7 %.2f bars %.1f BPM",
                          s.written, s.written == 1 ? "" : "s", s.peakDb, s.bars, s.bpm);
            text = buf;
        }
        ToastRequest t;
        t.text = std::move(text);
        shell_->showToast(std::move(t));
    }
    void toast(std::string text) const
    {
        ToastRequest t;
        t.text = std::move(text);
        shell_->showToast(std::move(t));
    }
    void caption(DrawList& dl, const UiContext& ctx, float x, float y, float w, std::string_view text,
                 std::uint32_t bg) const
    {
        const float cw = ctx.measure ? ctx.measure(TextStyleId::Caption, text) : 8.0f * static_cast<float>(text.size());
        draw::captionLine(dl, ctx.palette, x, y, w, text, cw, bg);
    }
    // Rigid Pioneer LED toggle (PR-D2 D-18: radius <= 2 lpx, crisp outline, semantic/rack/track LED).
    static void ledToggle(DrawList& dl, const UiContext& ctx, RectF r, std::string_view l1, std::string_view l2,
                          bool on, bool disabled, bool focused, std::uint32_t ledColour)
    {
        const auto& p = ctx.palette;
        const float rad = std::min(ctx.style.cornerRadius, 2.0f);
        dl.fill(r, disabled ? p.surface1 : p.surface2, rad);
        dl.stroke(r, on && ! disabled ? ledColour : (disabled ? p.border : p.borderStrong),
                  on && ! disabled ? ctx.style.focusOutlineWidth : ctx.style.outlineWidth, rad);
        dl.fill({r.x + 12, r.y + 6, r.w - 24, 4}, on && ! disabled ? ledColour : (disabled ? p.border : p.borderStrong),
                1);
        const auto ink = disabled ? p.text3 : p.text1;
        const float cy = r.y + r.h / 2 + 4;
        if (l2.empty())
            dl.text(r.x + r.w / 2, cy, Align::Centre, TextStyleId::Label, ink, l1);
        else
        {
            dl.text(r.x + r.w / 2, cy - 10, Align::Centre, TextStyleId::Label, ink, l1);
            dl.text(r.x + r.w / 2, cy + 10, Align::Centre, TextStyleId::Caption, disabled ? p.text3 : p.text2, l2);
        }
        if (focused)
            draw::focusRing(dl, p, r, rad);
    }

    ScreenHost* shell_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    mutable Progress* progress_ = nullptr;
    mutable std::uint32_t seenFinished_ = 0;
    mutable FixedText<64> summary_;
    mutable FixedText<48> breakdown_;
    mutable FixedText<24> filesCountText_;
    mutable FixedText<32> detail_;
};

std::unique_ptr<Widget> makeRenderAudio(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<RenderAudio>(a);
}
} // namespace

void registerRender(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("RenderAudio", &makeRenderAudio);
    screens.add(ScreenSpec {.id = "project.renderAudio",
                            .title = "RENDER AUDIO",
                            .parent = "project",
                            .body = BodyTemplate::Grid,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "RenderAudio",
                            .strip = {"RENDER AUDIO", {"render.repeats", "render.bitDepth", "render.normalize"}, 0}});
}
} // namespace gui::screens
