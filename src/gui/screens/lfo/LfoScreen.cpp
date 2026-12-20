// LFO (07-ui-design/screens/amp-envelope-lfo.md "LFO"; UID-732…739; LFO-001…013; v1 ui/screens/lfo). Template
// rail+content, context bar trackContext, breadcrumb HOME › TRACK MENU › LFO. Rail DESTINATION (OptionSelector, value =
// the target's name), SHAPE (OptionSelector), SETTING (Button), SYNC (Toggle, lfo.sync); body LfoGraph; strip SPEED,
// DEPTH, PHASE OFFSET (the 1.60 columns 1–3, CC 60–62) and DESTINATION, SHAPE mirroring the rail (UID-737).
//   - DESTINATION: the generated target list of the selected track comes from the "lfo.targets" view (NONE first,
//     the groups' rows in popup order); the rail opens the popup `lfo.destination`, column 4 walks the list and sets
//     the target with the `lfo.setDestination` command (lfo/Commands.md).
//   - A destination whose effect left its slot (LFO-013, UID-739): the stored name in text-3 with ⚠ (warn), rail and
//     column; the engine applies nothing.
//   - SHAPE popup `lfo.shape` (a glyph per row, UID-735); SETTING popup `lfo.setting` (Mode, Trigger On, Random Start).
//   - SYNC on: SPEED shows the division of the active SYNC TABLE (STEPS: the manual's step counts; MUSICAL: v1's
//     musical divisions) and column 1 steps division by division; the window is 2 bars. The rail's SYNC TABLE item
//     shows the active table and toggles it (lfo.setSyncTable); off: Hz over a 4 s window.
//   - Step held: the locked SPEED / DEPTH / PHASE waveform as a mod dashed overlay.
//   - NONE: waveform at 40 % + NO DESTINATION; TRACK MENU BYPASS (lfo.bypass): 40 % + BYPASS badge.
//   - Live value (UID-738) while the transport runs: the UI's reconstruction with the engine's laws from the UI clock
//     (restart at the transport start; TRIGGER / ONE SHOT also at the track's hits, EngineFeeds::lastHitMs).
#include "gui/screens/lfo/LfoView.h"

#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/LfoGraph.h"
#include "gui/widgets/OptionSelector.h"
#include "gui/widgets/Toggle.h"

#include "params/Display.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
namespace lfo = ::params::display::lfo;
constexpr int kRailDestination = 0, kRailShape = 1, kRailSetting = 2, kRailTable = 3;
constexpr int kColSpeed = 0, kColDestination = 3;
constexpr int kModeFree = 0, kModeOneShot = 2;

// PR-D2 D-12/D-13: Centered floating modal over dimmed surface (inner {104,188,1072,464} above KnobStrip).
constexpr RectF kModalInner {104, 188, 1072, 464};
constexpr RectF kModalGraph {280, 188, 896, 464};
constexpr RectF modalRailItem(int index) noexcept
{
    return {104.0f, 188.0f + 120.0f * static_cast<float>(index), 160.0f, 104.0f};
}
static_assert(L::onGrid(kModalInner) && L::onGrid(kModalGraph) && L::onGrid(modalRailItem(0)) &&
              L::onGrid(modalRailItem(3)));

int formatDestination(const void*, float v, char* buf, int n) noexcept // the screen shows the target's name instead
{
    if (v < 0.0f)
        return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "NONE");
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%d", static_cast<int>(v + 0.5f));
}
// Column 4: v1's lfo.destination (the target's ParamId; the model keeps it without a catalogue row).
const ColumnSpec kDestinationColumn = [] {
    ColumnSpec c;
    c.label = "DESTINATION";
    c.kind = ColumnSpec::Kind::Integer;
    c.minValue = -1;
    c.maxValue = 2047;
    c.format = &formatDestination;
    return c;
}();

class LfoBody final : public Widget, public RailOwner, public StripOwner
{
public:
    explicit LfoBody(const BodyArgs& a) noexcept : host_(a.host) { graph_.setBounds(kModalGraph); }
    RectF bounds() const noexcept override { return kModalInner; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        if (host_ == nullptr)
            return;
        if (! focusSet_) // the rail holds the focus on entry (mockup lfo.svg: DESTINATION)
        {
            focusSet_ = true;
            if (ctx.focus.focused < 0)
                ctx.focus.focused = kRailDestination;
        }
        update(ctx.nowMs);
        graph_.build(dl, ctx);
    }

    bool dirty(double) const override { return graph_.liveOn(); }

    // --- rail ---
    void railState(int index, const RailItemSpec&, RailItemState& st) const override
    {
        if (host_ != nullptr && index == kRailDestination)
            st.value = destinationName();
        if (host_ != nullptr && index == kRailTable)
            st.value = syncTable() == lfo::SyncTable::Musical ? "MUSICAL" : "STEPS";
    }
    bool railRect(int index, const RailItemSpec&, RectF& rect) const override
    {
        rect = modalRailItem(index);
        return true;
    }
    bool railDraw(int index, const RailItemSpec& item, const RailItemState& st, DrawList& dl,
                  const UiContext& ctx) const override
    {
        const auto r = modalRailItem(index);
        if (index == kRailDestination && stale())
        {
            OptionSelector::draw(dl, ctx, r, {item.label, {}, st.disabled, st.pressed, st.focused});
            const auto& p = ctx.palette;
            dl.text(r.x + tk::space[4], r.y + r.h - 28, Align::Left, TextStyleId::BodyStrong, p.text3, st.value);
            glyph::draw(dl, glyph::Kind::Caution, r.x + r.w - 40, r.y + r.h - 38, 20, p.warn);
            return true;
        }
        switch (item.kind)
        {
        case RailItemSpec::Kind::Option:
            OptionSelector::draw(dl, ctx, r, {item.label, st.value, st.disabled, st.pressed, st.focused});
            break;
        case RailItemSpec::Kind::Toggle:
            Toggle::draw(dl, ctx, r, {item.label, st.on, st.disabled, st.pressed, st.focused, st.onColour});
            break;
        case RailItemSpec::Kind::Button:
            Button::draw(dl, ctx, r, {item.label, ButtonStyle::Plain, st.disabled, st.pressed, st.focused});
            break;
        }
        return true;
    }
    bool railActivate(int index, const RailItemSpec&, float, float) override
    {
        if (host_ == nullptr)
            return false;
        switch (index)
        {
        case kRailDestination:
            host_->open("lfo.destination"); // the grouped target list (current ✓, SHIFT + turn jumps by group)
            return true;
        case kRailShape:
            host_->open("lfo.shape"); // the shape list with a 24 lpx glyph per row
            return true;
        case kRailSetting:
            host_->open("lfo.setting"); // Mode, Trigger On, Random Start (UID-736)
            return true;
        case kRailTable:
            host_->command({"lfo.setSyncTable", syncTable() == lfo::SyncTable::Musical ? 0 : 1});
            return true;
        default:
            return false; // SYNC: the shell toggles lfo.sync
        }
    }

    // --- strip ---
    const ColumnSpec* stripSpec(std::string_view key) const override
    {
        return key == "lfo.destination" ? &kDestinationColumn : nullptr;
    }
    void stripColumn(int column, ParamColumnModel& c) const override
    {
        if (host_ == nullptr || c.spec == nullptr)
            return;
        if (column == kColSpeed && sync())
            c.valueText = lfo::divisions(syncTable())[static_cast<std::size_t>(lfo::syncDivisionIndex(c.value, syncTable()))]
                              .label;
        else if (column == kColDestination)
        {
            const auto* v = targets();
            c.value = v != nullptr && v->current >= 0 && v->current < static_cast<int>(v->targets.size())
                          ? static_cast<float>(v->targets[static_cast<std::size_t>(v->current)].id)
                          : -1.0f;
            c.valueText = destinationName();
            c.stepped = true;
            c.inactive = stale();
        }
    }
    bool stripTurn(int column, const ColumnSpec&, int detents, bool) override
    {
        if (host_ == nullptr || host_->state().stepHeld > 0)
            return false; // a held step: the shell's lock write
        const int t = host_->state().selectedTrack;
        if (column == kColSpeed && sync())
        {
            const auto n = static_cast<int>(lfo::divisions(syncTable()).size());
            const int i = lfo::syncDivisionIndex(param("lfo.speed", 21), syncTable());
            setTrackParam(*host_, "lfo.speed", t, lfo::syncDivisionKnob(std::clamp(i + detents, 0, n - 1), syncTable()));
            return true;
        }
        if (column == kColDestination)
        {
            const auto* v = targets();
            if (v == nullptr || v->targets.empty())
                return true;
            const int next = std::clamp(v->current + detents, 0, static_cast<int>(v->targets.size()) - 1);
            host_->command({"lfo.setDestination", t - 1, v->targets[static_cast<std::size_t>(next)].id, 0});
            return true;
        }
        return false;
    }

private:
    const LfoTargetsView* targets() const { return host_->viewAs<LfoTargetsView>("lfo.targets"); }
    float param(std::string_view key, float fallback) const
    {
        return trackParam(*host_, key, host_->state().selectedTrack, fallback);
    }
    bool sync() const { return param("lfo.sync", 0) >= 0.5f; }
    lfo::SyncTable syncTable() const
    {
        return param("lfo.syncTable", 0) >= 0.5f ? lfo::SyncTable::Musical : lfo::SyncTable::Steps;
    }
    bool hasDestination() const
    {
        const auto* v = targets();
        return v != nullptr && ! v->none;
    }
    std::string_view destinationName() const
    {
        const auto* v = targets();
        return v == nullptr || v->name.empty() ? std::string_view("NONE") : v->name;
    }
    bool stale() const
    {
        const auto* v = targets();
        return v != nullptr && v->stale;
    }
    double bpm() const { return std::max(20.0, std::strtod(host_->state().bpm.text, nullptr)); }

    // The view of one set of SPEED / DEPTH / PHASE values (the base or a held step's locks).
    static LfoView viewOf(float speed, float depth, float phase, int shape, bool syncOn, int randomStart, int mode,
                          lfo::SyncTable table)
    {
        LfoView v;
        v.shape = shape;
        v.depth01 = lfo::depth01(depth);
        v.phase01 = lfo::phase01(phase);
        v.cycles = syncOn ? static_cast<float>(static_cast<double>(LfoGraph::kWindowQuarters) /
                                               lfo::syncQuarters(speed, table))
                          : lfo::speedHz(speed) * LfoGraph::kWindowSeconds;
        v.seed = lfo::seedOf(randomStart);
        v.oneShot = mode == kModeOneShot;
        return v;
    }

    void update(double nowMs) const
    {
        auto& h = *host_;
        const auto& st = h.state();
        const int t = st.selectedTrack;
        const float speed = param("lfo.speed", 21), depth = param("lfo.depth", 63), phase = param("lfo.phase", 0);
        const int shape = static_cast<int>(std::lround(param("lfo.shape", 0)));
        const int mode = static_cast<int>(std::lround(param("lfo.triggerMode", 1)));
        const int random = static_cast<int>(std::lround(param("lfo.randomSeeds", 0)));
        const bool syncOn = sync();
        const auto base = viewOf(speed, depth, phase, shape, syncOn, random, mode, syncTable());
        graph_.setShape(base.shape, base.depth01, base.phase01, syncOn, bpm(), base.cycles, base.seed, base.oneShot);
        graph_.setStyle(theme::trackColour(padColour(h, t)), static_cast<int>(std::lround(depth)), ! hasDestination(),
                        param("lfo.bypass", 0) >= 0.5f);
        // Step held: the locked waveform (UID-166 / amp-envelope-lfo.md "Step held").
        bool locked = false;
        float lv[3] = {speed, depth, phase};
        if (st.stepHeld > 0)
        {
            static constexpr std::string_view keys[3] = {"lfo.speed", "lfo.depth", "lfo.phase"};
            for (int k = 0; k < 3; ++k)
                locked |= h.values().lockOf(keys[k], st.trackScope(), st.heldPatternStep(), lv[k]);
        }
        if (locked)
        {
            const auto v = viewOf(lv[0], lv[1], lv[2], shape, syncOn, random, mode, syncTable());
            graph_.setLocked(&v);
        }
        else
            graph_.setLocked(nullptr);
        live(nowMs, base, syncOn, speed, mode);
    }

    // The live dot (see the file comment: the UI's reconstruction of the engine's LFO phase).
    void live(double nowMs, const LfoView& v, bool syncOn, float speed, int mode) const
    {
        const auto& st = host_->state();
        const bool playing = st.playing;
        if (playing && ! wasPlaying_)
            anchorMs_ = nowMs;
        wasPlaying_ = playing;
        const double hit = host_->feeds().lastHitMs(st.selectedTrack);
        if (mode != kModeFree && hit != lastHit_ && hit > anchorMs_ && hit <= nowMs)
            anchorMs_ = hit;
        lastHit_ = hit;
        if (! playing || v.cycles <= 0)
        {
            graph_.setLive(0, 0, false);
            return;
        }
        const double quarters = lfo::syncQuarters(speed, syncTable());
        double e = syncOn ? (nowMs - anchorMs_) / 60000.0 * bpm() / quarters
                          : static_cast<double>(lfo::speedHz(speed)) * (nowMs - anchorMs_) / 1000.0;
        e = std::max(0.0, e);
        if (v.oneShot)
            e = std::min(e, 1.0);
        const double inWindow = std::fmod(e, static_cast<double>(v.cycles));
        graph_.setLive(static_cast<float>(inWindow / static_cast<double>(v.cycles)),
                       LfoGraph::shapeValue(v.shape, static_cast<double>(v.phase01) + e, v.seed), true);
    }

    ScreenHost* host_;
    mutable LfoGraph graph_ {};
    mutable bool focusSet_ = false, wasPlaying_ = false;
    mutable double anchorMs_ = 0, lastHit_ = -1e9;
};

std::unique_ptr<Widget> makeLfoGraph(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<LfoBody>(a);
}

constexpr RailItemSpec kLfoRail[] = {{RailItemSpec::Kind::Option, "DESTINATION", {}, "lfo.destination"},
                                     {RailItemSpec::Kind::Option, "SHAPE", {}, "lfo.shape"},
                                     {RailItemSpec::Kind::Button, "SETTING"},
                                     {RailItemSpec::Kind::Toggle, "SYNC", {}, "lfo.sync"},
                                     {RailItemSpec::Kind::Option, "SYNC TABLE"}};
} // namespace

void registerLfo(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("LfoGraph", &makeLfoGraph);
    screens.add(ScreenSpec {.id = "track.lfo",
                            .title = "LFO",
                            .parent = "track.menu",
                            .body = BodyTemplate::RailContent,
                            .contextBar = ContextBarKind::TrackContext,
                            .rail = kLfoRail,
                            .bodyComponent = "LfoGraph",
                            .strip = {"LFO", {"lfo.speed", "lfo.depth", "lfo.phase", "lfo.destination", "lfo.shape", ""}},
                            .modal = true});
}
} // namespace gui::screens
