// PR-B6B Forensic Domain QA (app::domain + app::gui — tests_domain), following test_b6a_performer_polymeter.cpp,
// test_slice_edits.cpp and tests/unit/gui/test_cov3_sampling_sequence_touchstrip.cpp:
//   - Performer::canRandomizeSlices / randomizeSlices: eligibility (a Sample track with >= 2 slices and a FULL step
//     inside pat.length); rejects Thru/Midi/As1/Plugin, < 2 slices, no FULL steps (Off/Half/Param only or past
//     pat.length) and out-of-bounds indices (return 0, undoDepth unchanged, the pattern bit-identical); the splitmix32
//     seeding of src/domain/Performer.cpp (two fresh Performers agree; the next call reseeds); atomicity (one undo
//     step labelled RANDOMIZE SLICES, undo restores the exact pre-state, redo the exact post-state) and 16x16 rack
//     isolation across all 16 scenes/racks when randomizing racks 0, 7 and 15.
//   - Slice 1 START (grids[0]): domain::slice::movePoint clamps slice 1 into [0, end(0)-1] for negative, zero, valid,
//     end(0)-1, end(0), frames+1000 and INT64_MAX frames plus the zero-crossing snap (SLC-006); start(0) survives
//     setCount (2..64, frames > 0 and frames == 0, clamped near the sample end) and applyAutoSlice (Float32 and Int16,
//     single-step undo); canDelete / deletePoint refuse slice 1 even when start(0) > 0.
//   - app::gui Shell: SET SLICE keeps slice 1 editable (Knob 3 slice.move / SHIFT slice.moveFine with b == 0, END
//     read-only, DELETE disabled, the marker drag), the SEQUENCE SHIFT layer (K1..K6 commands, track-wide b == -1 vs
//     per-step targets/held steps, the em dash on mixed values, boundary clamping), StepGrid::draw out-of-loop dimming
//     (alpha 0.28 vs 1.0) and SHIFT cond/prob pills, and the RAND SLICES button RectF {468,592,132,64} (disabled when
//     canRandomizeSlices is false, else seq.randomizeSlices with selectedTrack - 1, by tap and Selector x3 + push).
//
// Headless: no sleeps, no hardware, no private redefinitions.
#include "domain/Performer.h"
#include "domain/SliceEdits.h"

#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/render/DrawList.h"
#include "gui/screens/Screens.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/StepGrid.h"
#include "gui/widgets/WaveformEditor.h"
#include "hal/Controls.h"
#include "model/Project.h"
#include "params/Ids.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
namespace L = gui::layout;
namespace sl = domain::slice;
using Kind = hal::ControlEvent::Kind;

// ---- model accessors (the document the bus owns; direct writes only arrange the fixture) ----
model::Project& projectOf(edit::CommandBus& bus)
{
    return const_cast<model::Project&>(bus.project());
}
model::SliceSettings& slicesOf(edit::CommandBus& bus, int scene, int track)
{
    return projectOf(bus).scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].slices;
}
model::Pattern& patternOf(edit::CommandBus& bus, int scene, int pattern)
{
    return projectOf(bus).scenes[static_cast<std::size_t>(scene)].patterns[static_cast<std::size_t>(pattern)];
}

void setFullSteps(model::Pattern& pat, int track, const std::vector<int>& steps)
{
    for (const int s : steps)
        pat.cells[static_cast<std::size_t>(track)][static_cast<std::size_t>(s)].trig = model::Trig::Full;
}

// The stateful splitmix32 of src/domain/Performer.cpp's randomizeSlices (state += golden, then mix).
std::uint32_t splitmix32Step(std::uint32_t& state) noexcept
{
    state += 0x9E3779B9u;
    std::uint32_t z = state;
    z = (z ^ (z >> 16)) * 0x85EBCA6Bu;
    z = (z ^ (z >> 13)) * 0xC2B2AE35u;
    return z ^ (z >> 16);
}

// The slice lock randomizeSlices assigns to each FULL step, in step order, for the seq-th call on a Performer
// (sliceRngCounter_ starts at 0, so the first call draws seq == 1).
std::vector<int> expectedRandomizedSlices(const std::vector<int>& fullSteps, int count, std::uint32_t seq, int scene,
                                          int pattern, int track)
{
    std::uint32_t rng = (seq * 0x9E3779B9u) ^ (static_cast<std::uint32_t>(scene) << 24) ^
                        (static_cast<std::uint32_t>(pattern) << 16) ^ (static_cast<std::uint32_t>(track) << 8) ^
                        0x6D2B79F5u;
    std::vector<int> out;
    out.reserve(fullSteps.size());
    for (std::size_t i = 0; i < fullSteps.size(); ++i)
        out.push_back(static_cast<int>(splitmix32Step(rng) % static_cast<std::uint32_t>(count)));
    return out;
}

// ---- DrawList scans (a rig's frame list or a directly built widget list) ----
bool rectEq(const gui::RectF& a, const gui::RectF& b) noexcept
{
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}
const gui::DrawCmd* findFillIn(const gui::DrawList& dl, const gui::RectF& r, std::uint32_t argb)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && rectEq(c.rect, r) && c.argb == argb)
            return &c;
    return nullptr;
}
const gui::DrawCmd* findStrokeIn(const gui::DrawList& dl, const gui::RectF& r, std::uint32_t argb, float width)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Stroke && rectEq(c.rect, r) && c.argb == argb && c.strokeWidth == width)
            return &c;
    return nullptr;
}
const gui::DrawCmd* findTextExactIn(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == needle)
            return &c;
    return nullptr;
}

// A ParamSource over the real catalogue / settings tables (the Cov3ParamSource pattern, trimmed to what these
// screens read: strip columns, defaults and the step locks the shell writes while a step key is held).
class B6bGuiValues final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto* c = gui::columns::find(key))
            return c;
        if (const auto* s = gui::screens::utility::findSetting(key))
            return &s->column;
        return nullptr;
    }

    static std::uint16_t normalizeScope(std::string_view key, std::uint16_t scope) noexcept
    {
        if (key.starts_with("ui.") || key.starts_with("sampling.") || key.starts_with("live."))
            return 0u;
        if (const auto* p = params::find(key))
            if (p->scope == params::ParamScope::Project)
                return 0u;
        return scope;
    }

    float get(std::string_view key, std::uint16_t scope) const override
    {
        const auto sc = normalizeScope(key, scope);
        if (const auto it = vals_.find({std::string(key), sc}); it != vals_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        if (const auto* s = gui::screens::utility::findSetting(key))
            return s->defaultAt(sc);
        return 0.0f;
    }

    void set(std::string_view key, std::uint16_t scope, float value) override
    {
        const auto sc = normalizeScope(key, scope);
        if (const auto* p = params::find(key))
        {
            vals_[{std::string(key), sc}] = static_cast<float>(p->clamp(static_cast<double>(value)));
            return;
        }
        if (const auto* c = spec(key))
        {
            vals_[{std::string(key), sc}] = c->clamp(value);
            return;
        }
        vals_[{std::string(key), sc}] = value;
    }

    void setLock(std::string_view key, std::uint16_t scope, int step, float value) override
    {
        if (step < 1 || step > base::kStepsPerPattern)
            return;
        const auto sc = normalizeScope(key, scope);
        if (const auto* c = spec(key))
            value = c->clamp(value);
        locks_[{std::string(key), sc}][static_cast<std::size_t>(step - 1)] = value;
    }

    bool lockOf(std::string_view key, std::uint16_t scope, int step, float& out) const override
    {
        if (step < 1 || step > base::kStepsPerPattern)
            return false;
        const auto sc = normalizeScope(key, scope);
        const auto it = locks_.find({std::string(key), sc});
        if (it == locks_.end())
            return false;
        const auto& slot = it->second[static_cast<std::size_t>(step - 1)];
        if (! slot.has_value())
            return false;
        out = *slot;
        return true;
    }

private:
    using Key = std::pair<std::string, std::uint16_t>;
    using StepLocks = std::array<std::optional<float>, base::kStepsPerPattern>;
    std::map<Key, float> vals_;
    std::map<Key, StepLocks> locks_;
};

struct GuiRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    B6bGuiValues values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<gui::UiCommand> cmds;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    GuiRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.views = [this](std::string_view name) -> const void*
        {
            const auto it = views.find(name);
            return it == views.end() ? nullptr : it->second;
        };
        cfg.commands = [this](const gui::UiCommand& c)
        {
            cmds.push_back(c);
            return true;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }
    ~GuiRig() { shell.reset(); }
    GuiRig(const GuiRig&) = delete;
    GuiRig& operator=(const GuiRig&) = delete;

    void frame(int count = 1, double dtMs = 500.0)
    {
        for (int i = 0; i < count; ++i)
        {
            now += dtMs;
            dl.clear();
            shell->frame(dl, now);
        }
    }

    void press(hal::Control ctrl, int val = 100)
    {
        shell->dispatch({Kind::Press, ctrl, static_cast<std::int16_t>(val)}, now += 20.0);
    }
    void release(hal::Control ctrl) { shell->dispatch({Kind::Release, ctrl, 0}, now += 20.0); }
    void turn(hal::Control ctrl, int detents)
    {
        shell->dispatch({Kind::Turn, ctrl, static_cast<std::int16_t>(detents)}, now += 20.0);
    }
    void knob(int knob1Based, int detents)
    {
        turn(static_cast<hal::Control>(static_cast<int>(hal::Control::Knob1) + (knob1Based - 1)), detents);
    }

    void touch(float cx, float cy, std::int16_t phase)
    {
        hal::ControlEvent e{};
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.value = phase;
        e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
        shell->dispatch(e, now += 20.0);
    }
    void tap(float cx, float cy)
    {
        touch(cx, cy, gui::touch::kDown);
        touch(cx, cy, gui::touch::kUp);
        frame();
    }
    void tapRect(const gui::RectF& r) { tap(r.x + r.w * 0.5f, r.y + r.h * 0.5f); }

    int countCmd(std::string_view id) const
    {
        int n = 0;
        for (const auto& c : cmds)
            if (c.id == id)
                ++n;
        return n;
    }
    const gui::UiCommand& lastCmd(std::string_view id) const
    {
        for (std::size_t i = cmds.size(); i > 0; --i)
            if (cmds[i - 1].id == id)
                return cmds[i - 1];
        FAIL("command not found: " << std::string(id));
        return cmds.back();
    }

    gui::ParamColumnModel stripCol(int column0) const
    {
        REQUIRE(column0 >= 0);
        REQUIRE(column0 < base::kKnobs);
        return shell->strip().model().columns[static_cast<std::size_t>(column0)];
    }

    bool hasTextExact(std::string_view needle) const { return findTextExactIn(dl, needle) != nullptr; }
    const gui::DrawCmd* findFill(const gui::RectF& r, std::uint32_t argb) const { return findFillIn(dl, r, argb); }
    const gui::DrawCmd* findStroke(const gui::RectF& r, std::uint32_t argb, float width) const
    {
        return findStrokeIn(dl, r, argb, width);
    }
};
} // namespace

// =====================================================================================================================
// 1. Performer::canRandomizeSlices / randomizeSlices — eligibility
// =====================================================================================================================

TEST_CASE("b6b domain: canRandomizeSlices gates on track type, slice count and FULL steps inside the length",
          "[domain][performer][b6b]")
{
    edit::CommandBus bus;
    domain::Performer perf{bus, nullptr}; // no engine: the document edits still work (Performer.h)
    auto& proj = projectOf(bus);

    // An eligible Sample track: the default grid of 16 slices and FULL steps inside the length.
    std::vector<int> fullSteps;
    fullSteps.reserve(3);
    fullSteps.push_back(1);
    fullSteps.push_back(5);
    fullSteps.push_back(9);
    auto& pat = patternOf(bus, 0, 0);
    pat.length = 16;
    setFullSteps(pat, 0, fullSteps);
    CHECK(perf.canRandomizeSlices(0, 0, 0));
    CHECK(perf.randomizeSlices(0, 0, 0) == 3);

    // Thru / Midi / As1 / Plugin tracks are refused even with steps and slices.
    const std::array<model::TrackType, 4> rejected{{
        model::TrackType::Thru,
        model::TrackType::Midi,
        model::TrackType::As1,
        model::TrackType::Plugin,
    }};
    for (std::size_t k = 0; k < rejected.size(); ++k)
    {
        const int track = static_cast<int>(k) + 1;
        proj.scenes[0].tracks[static_cast<std::size_t>(track)].type = rejected[k];
        setFullSteps(pat, track, fullSteps);
        CHECK_FALSE(perf.canRandomizeSlices(0, 0, track));
        CHECK(perf.randomizeSlices(0, 0, track) == 0);
    }

    // Fewer than 2 slices (gridCount 1 -> sliceCount 1).
    proj.scenes[0].tracks[5].slices.gridCount = 1;
    setFullSteps(pat, 5, fullSteps);
    CHECK(perf.sliceCount(0, 5) == 1);
    CHECK_FALSE(perf.canRandomizeSlices(0, 0, 5));
    CHECK(perf.randomizeSlices(0, 0, 5) == 0);

    // No FULL steps: all Off (the default), or only Param (Half is a valid note trigger, P2-22).
    CHECK_FALSE(perf.canRandomizeSlices(0, 0, 6));
    CHECK(perf.randomizeSlices(0, 0, 6) == 0);
    setFullSteps(pat, 7, fullSteps);
    for (const int s : fullSteps)
        pat.cells[7][static_cast<std::size_t>(s)].trig = model::Trig::Half;
    CHECK(perf.canRandomizeSlices(0, 0, 7));
    setFullSteps(pat, 8, fullSteps);
    for (const int s : fullSteps)
        pat.cells[8][static_cast<std::size_t>(s)].trig = model::Trig::Param;
    CHECK_FALSE(perf.canRandomizeSlices(0, 0, 8));
    CHECK(perf.randomizeSlices(0, 0, 8) == 0);

    // FULL steps past pat.length never count; one inside a length-4 pattern does.
    std::vector<int> pastLength;
    pastLength.reserve(2);
    pastLength.push_back(4);
    pastLength.push_back(10);
    patternOf(bus, 0, 3).length = 4;
    setFullSteps(patternOf(bus, 0, 3), 0, pastLength);
    CHECK_FALSE(perf.canRandomizeSlices(0, 3, 0));
    CHECK(perf.randomizeSlices(0, 3, 0) == 0);
    std::vector<int> insideLength;
    insideLength.reserve(1);
    insideLength.push_back(3);
    patternOf(bus, 0, 4).length = 4;
    setFullSteps(patternOf(bus, 0, 4), 0, insideLength);
    CHECK(perf.canRandomizeSlices(0, 4, 0));
    CHECK(perf.randomizeSlices(0, 4, 0) == 1);

    // Out-of-bounds indices: refused, no command, the document and the history untouched.
    const auto depth = bus.history().undoDepth();
    const auto before = patternOf(bus, 0, 0);
    for (const int scene : {-1, 0, base::kScenes})
        for (const int pattern : {-1, 0, base::kPatterns})
            for (const int track : {-1, 0, base::kTracks})
            {
                const bool inBounds = scene >= 0 && scene < base::kScenes && pattern >= 0 &&
                                      pattern < base::kPatterns && track >= 0 && track < base::kTracks;
                if (inBounds)
                    continue; // the eligible (0, 0, 0) is covered above
                CHECK_FALSE(perf.canRandomizeSlices(scene, pattern, track));
                CHECK(perf.randomizeSlices(scene, pattern, track) == 0);
            }
    CHECK(bus.history().undoDepth() == depth);
    CHECK(patternOf(bus, 0, 0) == before);
}

// =====================================================================================================================
// 2. randomizeSlices — determinism, atomicity, exact undo/redo
// =====================================================================================================================

TEST_CASE("b6b domain: randomizeSlices is splitmix32-deterministic, atomic and exactly undoable/redoable",
          "[domain][performer][b6b][determinism]")
{
    constexpr int kScene = 3, kPattern = 5, kTrack = 2;
    std::vector<int> fullSteps;
    fullSteps.reserve(6);
    for (const int s : {0, 2, 5, 7, 10, 13})
        fullSteps.push_back(s);
    auto makeProject = [&]
    {
        auto p = model::newProject();
        auto& pat = p->scenes[static_cast<std::size_t>(kScene)].patterns[static_cast<std::size_t>(kPattern)];
        pat.length = 16;
        setFullSteps(pat, kTrack, fullSteps);
        p->scenes[static_cast<std::size_t>(kScene)].tracks[static_cast<std::size_t>(kTrack)].slices.gridCount = 4;
        return p;
    };

    // Two fresh Performers over identical projects: their first calls agree (both draw seq == 1).
    edit::CommandBus busA;
    busA.replaceProject(makeProject());
    domain::Performer a{busA, nullptr};
    edit::CommandBus busB;
    busB.replaceProject(makeProject());
    domain::Performer b{busB, nullptr};

    const int count = a.sliceCount(kScene, kTrack);
    REQUIRE(count == 4);
    const auto expected1 = expectedRandomizedSlices(fullSteps, count, 1u, kScene, kPattern, kTrack);
    const auto pre = patternOf(busA, kScene, kPattern);
    const auto depth = busA.history().undoDepth();

    CHECK(a.randomizeSlices(kScene, kPattern, kTrack) == 6);
    CHECK(b.randomizeSlices(kScene, kPattern, kTrack) == 6);
    for (std::size_t i = 0; i < fullSteps.size(); ++i)
    {
        const int s = fullSteps[i];
        CHECK(a.stepSlice(kScene, kPattern, kTrack, s) == b.stepSlice(kScene, kPattern, kTrack, s));
        CHECK(a.stepSlice(kScene, kPattern, kTrack, s) == expected1[i]);
    }
    // A step without a FULL trigger keeps no slice lock, and every assigned slice is a valid index.
    CHECK(a.stepSlice(kScene, kPattern, kTrack, 1) == -1);
    for (const int s : fullSteps)
    {
        const int slice = a.stepSlice(kScene, kPattern, kTrack, s);
        CHECK(slice >= 0);
        CHECK(slice < count);
    }

    // Atomicity: exactly one undo step labelled RANDOMIZE SLICES; undo and redo restore exact states.
    CHECK(busA.history().undoDepth() == depth + 1);
    CHECK(a.undoLabel() == "RANDOMIZE SLICES");
    const auto post = patternOf(busA, kScene, kPattern);
    CHECK(post != pre);
    REQUIRE(busA.undo());
    CHECK(patternOf(busA, kScene, kPattern) == pre);
    REQUIRE(busA.redo());
    CHECK(patternOf(busA, kScene, kPattern) == post);

    // The RNG counter is runtime state, not document state: the next call reseeds (seq == 2) and still matches.
    const auto expected2 = expectedRandomizedSlices(fullSteps, count, 2u, kScene, kPattern, kTrack);
    CHECK(a.randomizeSlices(kScene, kPattern, kTrack) == 6);
    for (std::size_t i = 0; i < fullSteps.size(); ++i)
        CHECK(a.stepSlice(kScene, kPattern, kTrack, fullSteps[i]) == expected2[i]);
}

// =====================================================================================================================
// 3. randomizeSlices — 16x16 rack isolation
// =====================================================================================================================

TEST_CASE("b6b domain: randomizeSlices on racks 0, 7 and 15 leaves every other rack bit-identical",
          "[domain][performer][b6b][isolation]")
{
    std::vector<int> fullSteps;
    fullSteps.reserve(3);
    fullSteps.push_back(1);
    fullSteps.push_back(6);
    fullSteps.push_back(11);
    auto makeProject = [&]
    {
        auto p = model::newProject();
        for (int sc = 0; sc < base::kScenes; ++sc)
        {
            auto& scene = p->scenes[static_cast<std::size_t>(sc)];
            auto& pat = scene.patterns[2];
            pat.length = 16;
            setFullSteps(pat, 5, fullSteps);
            scene.tracks[5].slices.gridCount = 8;
            scene.patterns[0].length = 16;
            setFullSteps(scene.patterns[0], 5, fullSteps); // an untouched pattern proves pattern isolation
        }
        return p;
    };

    edit::CommandBus bus;
    bus.replaceProject(makeProject());
    domain::Performer perf{bus, nullptr};

    std::vector<model::Pattern> snapP2;
    snapP2.reserve(base::kScenes);
    std::vector<model::Pattern> snapP0;
    snapP0.reserve(base::kScenes);
    for (int sc = 0; sc < base::kScenes; ++sc)
    {
        snapP2.push_back(patternOf(bus, sc, 2));
        snapP0.push_back(patternOf(bus, sc, 0));
    }
    const auto depth = bus.history().undoDepth();

    // Three calls on one Performer draw seq 1, 2 and 3.
    CHECK(perf.randomizeSlices(0, 2, 5) == 3);
    CHECK(perf.randomizeSlices(7, 2, 5) == 3);
    CHECK(perf.randomizeSlices(15, 2, 5) == 3);
    CHECK(bus.history().undoDepth() == depth + 3);

    const int count = perf.sliceCount(0, 5);
    REQUIRE(count == 8);
    const auto expectedRack0 = expectedRandomizedSlices(fullSteps, count, 1u, 0, 2, 5);
    const auto expectedRack7 = expectedRandomizedSlices(fullSteps, count, 2u, 7, 2, 5);
    const auto expectedRack15 = expectedRandomizedSlices(fullSteps, count, 3u, 15, 2, 5);
    for (std::size_t i = 0; i < fullSteps.size(); ++i)
    {
        const int s = fullSteps[i];
        CHECK(perf.stepSlice(0, 2, 5, s) == expectedRack0[i]);
        CHECK(perf.stepSlice(7, 2, 5, s) == expectedRack7[i]);
        CHECK(perf.stepSlice(15, 2, 5, s) == expectedRack15[i]);
    }

    // The other 13 racks keep their patterns bit-identical, and no rack's other pattern changed.
    for (int sc = 0; sc < base::kScenes; ++sc)
    {
        CHECK(patternOf(bus, sc, 0) == snapP0[static_cast<std::size_t>(sc)]);
        if (sc == 0 || sc == 7 || sc == 15)
            continue;
        CHECK(patternOf(bus, sc, 2) == snapP2[static_cast<std::size_t>(sc)]);
    }
    CHECK(perf.stepSlice(0, 0, 5, 1) == -1);
    CHECK(perf.stepSlice(15, 0, 5, 11) == -1);
}

// =====================================================================================================================
// 4. Slice 1 START — movePoint clamping and the zero-crossing snap
// =====================================================================================================================

TEST_CASE("b6b domain: movePoint clamps slice 1 into [0, end(0)-1] for every adversarial frame",
          "[domain][slice][b6b][slice1]")
{
    edit::CommandBus bus;
    constexpr std::int64_t kFrames = 1000;
    auto& s = slicesOf(bus, 0, 0);
    s.gridCount = 4; // points 0, 250, 500, 750: slice 1 spans [0, 250)
    auto start0 = [&] { return sl::slicePoints(slicesOf(bus, 0, 0), kFrames).start(0); };

    CHECK(sl::movePoint(bus, 0, 0, 0, 100, kFrames)); // a valid interior move first
    CHECK(start0() == 100);
    CHECK(sl::movePoint(bus, 0, 0, 0, 0, kFrames)); // zero
    CHECK(start0() == 0);
    CHECK(sl::movePoint(bus, 0, 0, 0, 137, kFrames)); // valid
    CHECK(start0() == 137);
    CHECK(sl::movePoint(bus, 0, 0, 0, 249, kFrames)); // end(0) - 1
    CHECK(start0() == 249);
    CHECK_FALSE(sl::movePoint(bus, 0, 0, 0, 250, kFrames)); // end(0) clamps back onto end(0) - 1
    CHECK(start0() == 249);
    CHECK(sl::movePoint(bus, 0, 0, 0, -5, kFrames)); // negative
    CHECK(start0() == 0);
    CHECK(sl::movePoint(bus, 0, 0, 0, kFrames + 1000, kFrames)); // past the sample
    CHECK(start0() == 249);
    CHECK_FALSE(sl::movePoint(bus, 0, 0, 0, INT64_MAX, kFrames)); // INT64_MAX clamps onto the same frame
    CHECK(start0() == 249);

    // The zero-crossing snap (SLC-006) runs before the clamp: a snap past end(0)-1 lands on end(0)-1.
    constexpr std::int64_t kZFrames = 2000;
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> buf(dsp::allocateSampleBuffer(kZFrames, 1, 48000.0));
    REQUIRE(buf);
    float* x = dsp::writableChannel(buf.get(), 0);
    for (std::int64_t i = 0; i < kZFrames; ++i)
        x[i] = i < 510 ? 0.5f : (i < 1010 ? -0.5f : 0.5f); // crossings at 510 and 1010
    CHECK(sl::windowFrames(*buf) == 240);                  // +-5 ms at 48 kHz
    edit::CommandBus bus2;
    auto& s2 = slicesOf(bus2, 0, 0);
    s2.gridCount = 2; // points 0 and 1000: slice 1 spans [0, 1000)
    auto start0b = [&] { return sl::slicePoints(slicesOf(bus2, 0, 0), kZFrames).start(0); };
    CHECK(sl::movePoint(bus2, 0, 0, 0, 490, kZFrames, buf.get())); // snaps to the 510 crossing
    CHECK(start0b() == 510);
    CHECK(sl::movePoint(bus2, 0, 0, 0, 990, kZFrames, buf.get())); // snaps to 1010, clamps to 999
    CHECK(start0b() == 999);
}

// =====================================================================================================================
// 5. Slice 1 START — preserved across setCount
// =====================================================================================================================

TEST_CASE("b6b domain: setCount keeps slice 1's moved start across 2..64 (frames > 0, frames == 0, near the end)",
          "[domain][slice][b6b][setcount]")
{
    // frames > 0: the stored start survives every grid count of the popup's list.
    {
        edit::CommandBus bus;
        constexpr std::int64_t kFrames = 1000;
        slicesOf(bus, 0, 1).gridCount = 4;
        REQUIRE(sl::movePoint(bus, 0, 1, 0, 100, kFrames));
        CHECK(sl::slicePoints(slicesOf(bus, 0, 1), kFrames).start(0) == 100);
        for (const int n : sl::kGridCounts)
        {
            REQUIRE(sl::setCount(bus, 0, 1, n, kFrames));
            CHECK(slicesOf(bus, 0, 1).gridCount == n);
            CHECK(sl::slicePoints(slicesOf(bus, 0, 1), kFrames).start(0) == 100);
        }
    }

    // Near the sample end the start clamps to frames - n - 1 (100 frames, count 64 -> 35; count 32 keeps 49).
    {
        edit::CommandBus bus;
        constexpr std::int64_t kFrames = 100;
        slicesOf(bus, 0, 1).gridCount = 2; // points 0 and 50: slice 1 spans [0, 50)
        REQUIRE(sl::movePoint(bus, 0, 1, 0, 49, kFrames));
        CHECK(sl::slicePoints(slicesOf(bus, 0, 1), kFrames).start(0) == 49);
        REQUIRE(sl::setCount(bus, 0, 1, 32, kFrames)); // clamp(49, 0, 100 - 32 - 1): keeps it
        CHECK(sl::slicePoints(slicesOf(bus, 0, 1), kFrames).start(0) == 49);
        REQUIRE(sl::setCount(bus, 0, 1, 64, kFrames)); // clamp(49, 0, 100 - 64 - 1): pulls it to 35
        CHECK(sl::slicePoints(slicesOf(bus, 0, 1), kFrames).start(0) == 35);
    }

    // frames == 0: the stored (tag 0, start) pair survives every count.
    {
        edit::CommandBus bus;
        auto& s = slicesOf(bus, 0, 2);
        s.gridCount = 4;
        std::vector<std::int64_t> moved;
        moved.reserve(2);
        moved.push_back(0);   // tag: grid point 0
        moved.push_back(100); // frame: slice 1's moved start (grids[0])
        s.grids = moved;
        for (const int n : sl::kGridCounts)
        {
            REQUIRE(sl::setCount(bus, 0, 2, n, 0));
            CHECK(slicesOf(bus, 0, 2).gridCount == n);
            CHECK(sl::slicePoints(slicesOf(bus, 0, 2), 1000).start(0) == 100);
        }
    }
}

// =====================================================================================================================
// 6. Slice 1 START — preserved across applyAutoSlice
// =====================================================================================================================

TEST_CASE("b6b domain: applyAutoSlice keeps slice 1's start on Float32 and Int16 with single-step undo",
          "[domain][slice][b6b][autoslice]")
{
    for (const auto storage : {dsp::SampleStorage::Float32, dsp::SampleStorage::Int16})
    {
        INFO("storage=" << (storage == dsp::SampleStorage::Int16 ? "Int16" : "Float32"));
        constexpr std::int64_t kFrames = 44100;
        std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> buf(
            dsp::allocateSampleBuffer(kFrames, 1, 44100.0, storage));
        REQUIRE(buf);
        const std::int64_t hits[3] = {8000, 20000, 32000};
        for (const std::int64_t h : hits)
        {
            for (int k = 0; k < 400; ++k)
            {
                const float v = 0.8f * (1.0f - static_cast<float>(k) / 400.0f) *
                                static_cast<float>(std::sin(0.2 * static_cast<double>(k)));
                if (storage == dsp::SampleStorage::Int16)
                    dsp::writableChannel16(buf.get(), 0)[h + k] = static_cast<std::int16_t>(v * 32767.0f);
                else
                    dsp::writableChannel(buf.get(), 0)[h + k] = v;
            }
        }

        edit::CommandBus bus;
        REQUIRE(sl::setCount(bus, 0, 3, 8, kFrames));
        REQUIRE(sl::movePoint(bus, 0, 3, 0, 4000, kFrames)); // slice 1 START at frame 4000
        const auto before = slicesOf(bus, 0, 3);
        const auto depth = bus.history().undoDepth();

        REQUIRE(sl::applyAutoSlice(bus, 0, 3, *buf, 0.6f, sl::kMaxSlices));
        const auto after = sl::slicePoints(slicesOf(bus, 0, 3), kFrames);
        CHECK(after.start(0) == 4000); // preserved (start0 <= frames - 2)
        CHECK(after.count >= 3);
        CHECK(after.count <= sl::kMaxSlices);
        CHECK(bus.history().undoDepth() == depth + 1); // one undo step

        REQUIRE(bus.undo());
        CHECK(slicesOf(bus, 0, 3) == before);
        REQUIRE(bus.redo());
        const auto redone = sl::slicePoints(slicesOf(bus, 0, 3), kFrames);
        CHECK(redone.count == after.count);
        for (int i = 0; i < after.count; ++i)
            CHECK(redone.start(i) == after.start(i));
    }

    // An empty buffer is refused cleanly.
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> empty(
        dsp::allocateSampleBuffer(0, 1, 44100.0, dsp::SampleStorage::Float32));
    edit::CommandBus bus;
    CHECK_FALSE(sl::applyAutoSlice(bus, 0, 0, *empty));
}

// =====================================================================================================================
// 7. Slice 1 — DELETE refuses it even when its start moved off 0
// =====================================================================================================================

TEST_CASE("b6b domain: canDelete and deletePoint refuse slice 1 even when its start moved off 0",
          "[domain][slice][b6b][delete]")
{
    edit::CommandBus bus;
    constexpr std::int64_t kFrames = 1000;
    auto& s = slicesOf(bus, 0, 4);
    s.gridCount = 4;                                    // points 0, 250, 500, 750
    REQUIRE(sl::movePoint(bus, 0, 4, 0, 200, kFrames)); // slice 1 START at 200 (> 0)
    CHECK(sl::slicePoints(s, kFrames).start(0) == 200);
    CHECK(sl::slicePoints(s, kFrames).count == 4);

    CHECK_FALSE(sl::canDelete(s, 0, kFrames));
    CHECK_FALSE(sl::deletePoint(bus, 0, 4, 0, kFrames));
    CHECK(sl::slicePoints(slicesOf(bus, 0, 4), kFrames).count == 4); // nothing dropped

    // A control: an added point at 600 is deletable (the sorted points' index 3), proving the refusal is slice 1's.
    REQUIRE(sl::addPoint(bus, 0, 4, 600, kFrames));
    CHECK(sl::slicePoints(slicesOf(bus, 0, 4), kFrames).count == 5);
    CHECK_FALSE(sl::canDelete(slicesOf(bus, 0, 4), 0, kFrames));
    CHECK(sl::canDelete(slicesOf(bus, 0, 4), 3, kFrames));
    CHECK(sl::deletePoint(bus, 0, 4, 3, kFrames));
    CHECK(sl::slicePoints(slicesOf(bus, 0, 4), kFrames).count == 4);
}

// =====================================================================================================================
// 8. app::gui Shell — SET SLICE on slice 1
// =====================================================================================================================

TEST_CASE("b6b gui: SET SLICE keeps slice 1 editable (START unlocked, END read-only, DELETE disabled)",
          "[domain][b6b][setslice]")
{
    GuiRig h;
    gui::screens::SampleViews samples{};
    gui::screens::SliceView sliceView{};
    h.views["samples"] = &samples;
    h.views["slices"] = &sliceView;
    REQUIRE(h.shell->open("track.playback.setSlice"));
    h.frame(2);

    // A loaded sample of 44100 frames with 8 slices; slice 1 starts at frame 0.
    static constexpr std::array<float, 8> mins = {-1.0f, -0.8f, -0.6f, -0.4f, -0.6f, -0.8f, -0.4f, -0.2f};
    static constexpr std::array<float, 8> maxs = {1.0f, 0.8f, 0.6f, 0.4f, 0.6f, 0.8f, 0.4f, 0.2f};
    std::array<gui::WaveOverview::Level, 1> levels{};
    levels[0] = {mins.data(), maxs.data(), 8, 5512.5};
    gui::WaveOverview ov{};
    ov.levels = levels;
    ov.frames = 44100;
    samples.tracks[0].overview = &ov;
    samples.tracks[0].frames = 44100;
    samples.tracks[0].sampleRate = 44100.0;
    std::vector<std::int64_t> starts;
    starts.reserve(8);
    for (int i = 0; i < 8; ++i)
        starts.push_back(static_cast<std::int64_t>(i) * 5512);
    sliceView.starts = starts;
    sliceView.gridCount = 8;
    sliceView.canAdd = true;
    // Pin the touch pickup to Relative so the marker drag is deterministic.
    h.values.set(params::toString(params::SettingId::TouchPickupMode), 0, 0.0f);
    h.frame();

    // Slice 1 is selected: START (column 2) stays editable, END (column 3) is a read-only readout.
    CHECK(std::string(h.stripCol(0).valueText) == "1");
    CHECK_FALSE(h.stripCol(2).readOnly);
    CHECK(h.stripCol(3).readOnly);

    // Knob 3 (START) emits slice.move coarse and slice.moveFine with SHIFT, both with b == 0 (slice 1).
    h.cmds.clear();
    h.knob(3, 1);
    REQUIRE(h.countCmd("slice.move") == 1);
    CHECK(h.lastCmd("slice.move").b == 0);
    CHECK(h.lastCmd("slice.move").c == 344); // starts[0] + 44100/128 coarse frames
    h.cmds.clear();
    h.press(hal::Control::Shift);
    h.knob(3, 1);
    h.release(hal::Control::Shift);
    REQUIRE(h.countCmd("slice.moveFine") == 1);
    CHECK(h.lastCmd("slice.moveFine").b == 0);
    CHECK(h.lastCmd("slice.moveFine").c == 1); // starts[0] + 1 fine frame

    // Knob 4 (END) is read-only: turning emits nothing at all.
    h.cmds.clear();
    h.knob(4, 1);
    h.knob(4, -1);
    CHECK(h.cmds.empty());

    // DELETE SLICE is disabled for slice 1 (no deletable point): the tap emits nothing.
    h.cmds.clear();
    h.tapRect(L::railItem(1));
    CHECK(h.countCmd("slice.delete") == 0);
    CHECK(h.cmds.empty());

    // A touch drag on slice 1's marker (frame 0 -> plot x 200) emits slice.move with b == 0...
    h.cmds.clear();
    h.touch(212.0f, 350.0f, gui::touch::kDown);
    h.touch(320.0f, 350.0f, gui::touch::kDrag);
    h.touch(320.0f, 350.0f, gui::touch::kUp);
    h.frame();
    REQUIRE(h.countCmd("slice.move") == 1);
    CHECK(h.lastCmd("slice.move").b == 0);

    // ...and the same drag with SHIFT emits slice.moveFine with b == 0.
    h.cmds.clear();
    h.press(hal::Control::Shift);
    h.touch(212.0f, 350.0f, gui::touch::kDown);
    h.touch(320.0f, 350.0f, gui::touch::kDrag);
    h.touch(320.0f, 350.0f, gui::touch::kUp);
    h.release(hal::Control::Shift);
    h.frame();
    REQUIRE(h.countCmd("slice.moveFine") >= 1);
    CHECK(h.lastCmd("slice.moveFine").b == 0);
    CHECK(h.countCmd("slice.move") == 0);
}

// =====================================================================================================================
// 9. app::gui Shell — the SEQUENCE SHIFT layer
// =====================================================================================================================

TEST_CASE("b6b gui: SEQUENCE SHIFT layer strip values, mixed em dash and track-wide K2..K6 with clamping",
          "[domain][b6b][sequence]")
{
    GuiRig h;
    gui::screens::SequenceView sv{};
    sv.length = 16;
    sv.trackRate = 2;
    sv.phaseReset = 0;
    sv.trackLoopStart = 0;
    sv.trackLoopLen = 16;
    for (int i = 0; i < base::kStepsPerPattern; ++i)
    {
        sv.stepCond[static_cast<std::size_t>(i)] = 1;
        sv.stepProb[static_cast<std::size_t>(i)] = 50;
    }
    h.views["sequence"] = &sv;
    REQUIRE(h.shell->open("track.sequence"));
    h.frame(2);

    // The SHIFT strip binds the SEQ SHIFT layer with its formatted per-column values.
    h.press(hal::Control::Shift);
    h.frame();
    CHECK(h.hasTextExact("SEQ SHIFT"));
    CHECK(std::string(h.stripCol(1).valueText) == "1ST"); // every condition agrees: 1ST
    CHECK(std::string(h.stripCol(2).valueText) == "50%"); // every probability agrees: 50%
    CHECK(std::string(h.stripCol(3).valueText) == "FREE");
    CHECK(std::string(h.stripCol(4).valueText) == "1/16");
    CHECK(std::string(h.stripCol(5).valueText) == "16 ST");

    // Mixed values across the pattern show the em dash (UID-760).
    sv.stepCond[3] = 5;
    sv.stepProb[4] = 100;
    h.frame();
    CHECK(std::string(h.stripCol(1).valueText) == "\xE2\x80\x94");
    CHECK(std::string(h.stripCol(2).valueText) == "\xE2\x80\x94");
    sv.stepCond[3] = 1;
    sv.stepProb[4] = 50;
    h.frame();

    // K2 CONDITION: track-wide b == -1, from stepCond[0], clamped to [0, 37].
    h.cmds.clear();
    h.knob(2, 1);
    REQUIRE(h.countCmd("seq.setStepCond") == 1);
    CHECK(h.lastCmd("seq.setStepCond").a == 0);
    CHECK(h.lastCmd("seq.setStepCond").b == -1);
    CHECK(h.lastCmd("seq.setStepCond").c == 2); // 1 + 1
    sv.stepCond[0] = 37;
    h.cmds.clear();
    h.knob(2, 1);
    CHECK(h.lastCmd("seq.setStepCond").c == 37); // clamped at the top
    sv.stepCond[0] = 0;
    h.cmds.clear();
    h.knob(2, -1);
    CHECK(h.lastCmd("seq.setStepCond").c == 0); // clamped at the bottom
    sv.stepCond[0] = 1;

    // K3 PROBABILITY: track-wide, clamped to [0, 100].
    h.cmds.clear();
    h.knob(3, 1);
    REQUIRE(h.countCmd("seq.setStepProb") == 1);
    CHECK(h.lastCmd("seq.setStepProb").b == -1);
    CHECK(h.lastCmd("seq.setStepProb").c == 51); // 50 + 1
    sv.stepProb[0] = 100;
    h.cmds.clear();
    h.knob(3, 1);
    CHECK(h.lastCmd("seq.setStepProb").c == 100);
    sv.stepProb[0] = 0;
    h.cmds.clear();
    h.knob(3, -1);
    CHECK(h.lastCmd("seq.setStepProb").c == 0);
    sv.stepProb[0] = 50;

    // K4 PHASE RESET: a = the clamped reset enum (0..6), and the unshifted SHIFT column never fires.
    h.cmds.clear();
    h.knob(4, 1);
    REQUIRE(h.countCmd("seq.setPhaseReset") == 1);
    CHECK(h.lastCmd("seq.setPhaseReset").a == 1);
    CHECK(h.countCmd("seq.shift") == 0);
    sv.phaseReset = 6;
    h.cmds.clear();
    h.knob(4, 1);
    CHECK(h.lastCmd("seq.setPhaseReset").a == 6);
    sv.phaseReset = 0;
    h.cmds.clear();
    h.knob(4, -1);
    CHECK(h.lastCmd("seq.setPhaseReset").a == 0);

    // K5 RATE: a = the track, b = the clamped rate (0..5).
    sv.trackRate = 2;
    h.cmds.clear();
    h.knob(5, 1);
    REQUIRE(h.countCmd("seq.setTrackRate") == 1);
    CHECK(h.lastCmd("seq.setTrackRate").a == 0);
    CHECK(h.lastCmd("seq.setTrackRate").b == 3);
    sv.trackRate = 5;
    h.cmds.clear();
    h.knob(5, 1);
    CHECK(h.lastCmd("seq.setTrackRate").b == 5);
    sv.trackRate = 0;
    h.cmds.clear();
    h.knob(5, -1);
    CHECK(h.lastCmd("seq.setTrackRate").b == 0);
    sv.trackRate = 2;

    // K6 TRACK LOOP: a = track, b = trackLoopStart, c clamped to [1, length - start].
    h.cmds.clear();
    h.knob(6, 1);
    REQUIRE(h.countCmd("seq.setTrackLoop") == 1);
    CHECK(h.lastCmd("seq.setTrackLoop").a == 0);
    CHECK(h.lastCmd("seq.setTrackLoop").b == 0);
    CHECK(h.lastCmd("seq.setTrackLoop").c == 16); // 16 + 1 clamps to the pattern length
    sv.trackLoopLen = 4;
    h.cmds.clear();
    h.knob(6, 1);
    CHECK(h.lastCmd("seq.setTrackLoop").c == 5);
    sv.trackLoopStart = 8;
    sv.trackLoopLen = 4;
    h.cmds.clear();
    h.knob(6, 10);
    CHECK(h.lastCmd("seq.setTrackLoop").b == 8);
    CHECK(h.lastCmd("seq.setTrackLoop").c == 8); // clamp(14, 1, 16 - 8)
    h.cmds.clear();
    h.knob(6, -10);
    CHECK(h.lastCmd("seq.setTrackLoop").c == 1); // clamped to the minimum
    sv.trackLoopStart = 0;
    sv.trackLoopLen = 16;

    h.release(hal::Control::Shift);
}

TEST_CASE("b6b gui: SEQUENCE SHIFT layer writes per-step commands for targets and held steps, and K1 locks",
          "[domain][b6b][sequence][steps]")
{
    GuiRig h;
    gui::screens::SequenceView sv{};
    sv.length = 16;
    sv.trackRate = 2;
    sv.trackLoopStart = 0;
    sv.trackLoopLen = 16;
    for (int i = 0; i < base::kStepsPerPattern; ++i)
    {
        sv.stepCond[static_cast<std::size_t>(i)] = 1;
        sv.stepProb[static_cast<std::size_t>(i)] = 50;
    }
    h.views["sequence"] = &sv;
    REQUIRE(h.shell->open("track.sequence"));
    h.frame(2);
    const auto scope = h.shell->state().trackScope();
    const auto* offsetSpec = gui::columns::find("seq.offset");
    REQUIRE(offsetSpec != nullptr);
    h.press(hal::Control::Shift);

    // A toggled target (step key 2 press + release) is the per-step mask: K3 writes exactly that step.
    h.cmds.clear();
    h.press(hal::Control::Step2);
    h.release(hal::Control::Step2);
    h.frame();
    h.cmds.clear();
    h.knob(3, 1);
    REQUIRE(h.countCmd("seq.setStepProb") == 1);
    CHECK(h.lastCmd("seq.setStepProb").b == 1);
    CHECK(h.lastCmd("seq.setStepProb").c == 51); // stepProb[1] = 50 + 1
    // Untoggle the target again.
    h.press(hal::Control::Step2);
    h.release(hal::Control::Step2);
    h.frame();

    // K1 OFF SET with a held step: the screen defers to the shell, which writes the step's lock (no command).
    h.values.set("seq.offset", scope, 0.0f);
    h.cmds.clear();
    h.press(hal::Control::Step2);
    h.knob(1, 1);
    h.release(hal::Control::Step2);
    h.frame();
    CHECK(h.cmds.empty());
    const float fine = offsetSpec->step(0.0f, 1, true); // SHIFT: the fine step
    REQUIRE(fine != 0.0f);
    float locked = -1.0f;
    REQUIRE(h.values.lockOf("seq.offset", scope, 2, locked));
    CHECK(locked == Catch::Approx(fine));
    CHECK(h.values.get("seq.offset", scope) == Catch::Approx(0.0f)); // the track value stays

    // Held steps are the per-step mask: K2 writes both, b = 0 and 2, from the first held step's base.
    h.cmds.clear();
    h.press(hal::Control::Step1);
    h.press(hal::Control::Step3);
    h.knob(2, 1);
    REQUIRE(h.countCmd("seq.setStepCond") == 2);
    {
        int seenB0 = 0, seenB2 = 0;
        for (const auto& c : h.cmds)
            if (c.id == "seq.setStepCond")
            {
                CHECK(c.a == 0);
                CHECK(c.c == 2); // stepCond[0] = 1 + 1
                if (c.b == 0)
                    ++seenB0;
                if (c.b == 2)
                    ++seenB2;
            }
        CHECK(seenB0 == 1);
        CHECK(seenB2 == 1);
    }
    h.release(hal::Control::Step1);
    h.release(hal::Control::Step3);
    h.release(hal::Control::Shift);
}

// =====================================================================================================================
// 10. app::gui — StepGrid::draw dimming and SHIFT badges
// =====================================================================================================================

TEST_CASE("b6b gui: StepGrid draws out-of-loop cells at 0.28 alpha and SHIFT cond/prob pills only on live cells",
          "[domain][b6b][stepgrid]")
{
    const auto& pal = gui::theme::palette();
    gui::FocusState focus;
    const gui::UiContext ctx{pal, {}, 1000.0, focus};

    // A 16-step pattern with a 4-step track loop: steps 1..4 stay at alpha 1.0, steps 5..16 dim to 0.28.
    {
        gui::DrawList dl;
        gui::StepGridModel m;
        m.length = 16;
        m.bar = 1;
        m.trackLoopStart = 0;
        m.trackLoopLen = 4;
        m.colour = 0xFF2E7DD1u;
        m.cells[0].kind = gui::StepKind::Full; // step 1, inside the loop
        m.cells[4].kind = gui::StepKind::Full; // step 5, past the loop
        gui::StepGrid::draw(dl, ctx, m);
        const auto inLoop = gui::theme::withOpacity(m.colour, 1.0f);
        const auto outLoop = gui::theme::withOpacity(m.colour, 0.28f);
        REQUIRE(findFillIn(dl, gui::StepGrid::cell(1), inLoop) != nullptr);
        REQUIRE(findFillIn(dl, gui::StepGrid::cell(5), outLoop) != nullptr);
        CHECK(findFillIn(dl, gui::StepGrid::cell(5), inLoop) == nullptr);
        CHECK(findFillIn(dl, gui::StepGrid::cell(1), outLoop) == nullptr);
    }

    // Both badges stack on step 2: the prob pill above (warn border), the cond pill below (mod border).
    gui::StepGridModel both;
    both.length = 16;
    both.bar = 1;
    both.shiftHeld = true;
    both.cells[1].kind = gui::StepKind::Full; // step 2
    both.stepCond[1] = 1;                     // 1ST
    both.stepProb[1] = 50;                    // 50%
    const auto r2 = gui::StepGrid::cell(2);
    const gui::RectF probPill{r2.x + 2.0f, r2.y + r2.h - 42.0f, r2.w - 4.0f, 18.0f};
    const gui::RectF lowPill{r2.x + 2.0f, r2.y + r2.h - 22.0f, r2.w - 4.0f, 18.0f};
    {
        gui::DrawList dl;
        gui::StepGrid::draw(dl, ctx, both);
        REQUIRE(findTextExactIn(dl, "50%") != nullptr);
        REQUIRE(findTextExactIn(dl, "1ST") != nullptr);
        REQUIRE(findStrokeIn(dl, probPill, pal.warn, 1.0f) != nullptr);
        REQUIRE(findStrokeIn(dl, lowPill, pal.mod, 1.0f) != nullptr);
        REQUIRE(findFillIn(dl, probPill, gui::theme::withOpacity(pal.surface1, 0.88f)) != nullptr);
    }

    // Cond only: one mod pill on the bottom line, no prob text or pill.
    {
        gui::DrawList dl;
        gui::StepGridModel m = both;
        m.stepProb[1] = 100;
        gui::StepGrid::draw(dl, ctx, m);
        CHECK(findTextExactIn(dl, "1ST") != nullptr);
        CHECK(findTextExactIn(dl, "50%") == nullptr);
        CHECK(findStrokeIn(dl, probPill, pal.warn, 1.0f) == nullptr);
        CHECK(findStrokeIn(dl, lowPill, pal.mod, 1.0f) != nullptr);
    }

    // Prob only: one warn pill on the bottom line, no cond text.
    {
        gui::DrawList dl;
        gui::StepGridModel m = both;
        m.stepCond[1] = 0;
        gui::StepGrid::draw(dl, ctx, m);
        CHECK(findTextExactIn(dl, "50%") != nullptr);
        CHECK(findTextExactIn(dl, "1ST") == nullptr);
        CHECK(findStrokeIn(dl, lowPill, pal.warn, 1.0f) != nullptr);
    }

    // Hidden without SHIFT, and on an Empty cell even with it.
    {
        gui::DrawList dl;
        gui::StepGridModel m = both;
        m.shiftHeld = false;
        gui::StepGrid::draw(dl, ctx, m);
        CHECK(findTextExactIn(dl, "1ST") == nullptr);
        CHECK(findTextExactIn(dl, "50%") == nullptr);
    }
    {
        gui::DrawList dl;
        gui::StepGridModel m = both;
        m.cells[1].kind = gui::StepKind::Empty;
        gui::StepGrid::draw(dl, ctx, m);
        CHECK(findTextExactIn(dl, "1ST") == nullptr);
        CHECK(findTextExactIn(dl, "50%") == nullptr);
    }
}

// =====================================================================================================================
// 11. app::gui Shell — the RAND SLICES button
// =====================================================================================================================

TEST_CASE("b6b gui: RAND SLICES stays disabled unless the view allows it, then emits seq.randomizeSlices",
          "[domain][b6b][randslices]")
{
    GuiRig h;
    gui::screens::SequenceView sv{};
    sv.length = 16;
    h.views["sequence"] = &sv;
    REQUIRE(h.shell->open("track.sequence"));
    h.frame(2);
    const gui::RectF button{468.0f, 592.0f, 132.0f, 64.0f};
    const auto& pal = gui::theme::palette();

    // Disabled: the plain surface fill with text3 ink; neither a tap nor Selector x3 + push emits anything.
    sv.canRandomizeSlices = false;
    h.frame();
    CHECK(h.findFill(button, pal.surface1) != nullptr);
    CHECK(h.findFill(button, pal.accent) == nullptr);
    const auto* label = findTextExactIn(h.dl, "RAND SLICES");
    REQUIRE(label != nullptr);
    CHECK(label->argb == pal.text3);
    h.cmds.clear();
    h.tap(534.0f, 624.0f);
    CHECK(h.countCmd("seq.randomizeSlices") == 0);
    h.turn(hal::Control::Selector, 1);
    h.turn(hal::Control::Selector, 1);
    h.turn(hal::Control::Selector, 1);
    h.press(hal::Control::SelectorPush);
    h.release(hal::Control::SelectorPush);
    CHECK(h.countCmd("seq.randomizeSlices") == 0);

    // Enabled: the Primary accent fill and stroke; the tap emits selectedTrack - 1.
    sv.canRandomizeSlices = true;
    h.frame();
    CHECK(h.findFill(button, pal.accent) != nullptr);
    CHECK(h.findStroke(button, pal.accent, gui::theme::defaultStyle().focusOutlineWidth) != nullptr);
    const auto* on = findTextExactIn(h.dl, "RAND SLICES");
    REQUIRE(on != nullptr);
    CHECK(on->argb == pal.onAccent);
    h.cmds.clear();
    h.tap(534.0f, 624.0f);
    REQUIRE(h.countCmd("seq.randomizeSlices") == 1);
    CHECK(h.lastCmd("seq.randomizeSlices").a == 0);

    // Another selected track emits its own index, and the Selector path (focus 3) activates it too.
    h.shell->selectTrack(4);
    h.cmds.clear();
    h.tap(534.0f, 624.0f);
    CHECK(h.lastCmd("seq.randomizeSlices").a == 3);
    h.cmds.clear();
    h.press(hal::Control::SelectorPush);
    h.release(hal::Control::SelectorPush);
    REQUIRE(h.countCmd("seq.randomizeSlices") == 1);
    CHECK(h.lastCmd("seq.randomizeSlices").a == 3);
}
