// PR-B6B Forensic GUI QA (app::gui — tests_gui), following test_b5_gui_badges_mute_reset_highlight.cpp and
// test_mixer_screen.cpp:
//   - KnobStrip multi-step lock display: direct KnobStrip::build DrawList text (0 held shows the owner tab,
//     stepHeld 5 / stepHeldCount 1 shows "STEP 5", stepHeldCount 2 shows "STEPS x2", 16 shows "STEPS x16", the mod
//     fill + onAccent ink while held); Shell dispatch of Step1+Step5+Step9 draws STEPS x3, releasing Step5 STEPS x2,
//     releasing Step9 STEP 1, releasing Step1 the tab again, and all 16 keys STEPS x16 (UID-166).
//   - Shell::turnEncoder and SHIFT+knob push (resetEncoder) with >= 2 steps held call ParamSource::setLockMulti with
//     the patMask shifted by shownBar*16, falling back to per-step setLock when setLockMulti returns false; a single
//     held step writes its own setLock and never setLockMulti.
//   - MixerScreen ARM MUTE pill {360,128,184,44}: label "ARM MUTE" / "ARM MUTE (N)", tap dispatches
//     mixer.toggleArmMute, arm.mode routes Racks-layer taps to mixer.armRackMute and Tracks-layer taps to
//     mixer.armTrackMute, Solo beats arm.mode and arm.mode beats Mute, the ARM badge + warn stroke on armed
//     channels (differing from the unarmed state), readArmMuteState's UiState fallback vs the MixerView override,
//     and MixerBody::dirty on arm.mode / armedRackMuteMask / armedTrackMuteMask changes (false after a frame with
//     reduceMotion, true while the active layer is armed without it).
//
// Headless: no sleeps, no hardware, no private redefinitions.
#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/render/DrawList.h"
#include "gui/screens/Screens.h"
#include "gui/screens/mixer/MixerHelpers.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/KnobStrip.h"
#include "hal/Controls.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
using Kind = hal::ControlEvent::Kind;

bool rectEq(const gui::RectF& a, const gui::RectF& b) noexcept
{
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

// DrawList scans usable on a rig's frame list or a directly built widget list.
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

// A ParamSource over the real catalogue / settings tables that records every setLockMulti / setLock call so the
// shell's multi-step lock path is observable (setLockMulti's return value is configurable per sub-test).
class B6bParamSource final : public gui::ParamSource
{
public:
    struct MultiCall
    {
        std::string key;
        std::uint16_t scope = 0;
        std::uint64_t mask = 0;
        float value = 0.0f;
    };
    struct LockCall
    {
        std::string key;
        std::uint16_t scope = 0;
        int step = 0;
        float value = 0.0f;
    };

    bool multiResult = false; // what setLockMulti reports back to the shell
    std::vector<MultiCall> multiCalls;
    std::vector<LockCall> lockCalls;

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
        lockCalls.push_back({std::string(key), scope, step, value});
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

    bool setLockMulti(std::string_view key, std::uint16_t scope, std::uint64_t stepMask, float value) override
    {
        multiCalls.push_back({std::string(key), scope, stepMask, value});
        if (! multiResult)
            return false; // the shell falls back to one setLock per held step
        const auto sc = normalizeScope(key, scope);
        if (const auto* c = spec(key))
            value = c->clamp(value);
        auto& slots = locks_[{std::string(key), sc}];
        for (int i = 0; i < base::kStepsPerPattern; ++i)
            if ((stepMask >> i) != 0u)
                slots[static_cast<std::size_t>(i)] = value; // bit i = pattern step i + 1
        return true;
    }

    // Test-side helpers (not part of ParamSource).
    void clearLog()
    {
        multiCalls.clear();
        lockCalls.clear();
    }
    void resetLocks() { locks_.clear(); }

private:
    using Key = std::pair<std::string, std::uint16_t>;
    using StepLocks = std::array<std::optional<float>, base::kStepsPerPattern>;
    std::map<Key, float> vals_;
    std::map<Key, StepLocks> locks_;
};

struct B6bRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    B6bParamSource values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<gui::UiCommand> cmds;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 5000.0;

    B6bRig()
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
            if (c.id == "mixer.toggleLayer" && shell)
                shell->state().mixerLayer = (c.a != 0) ? 1 : 0;
            return true;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }
    ~B6bRig() { shell.reset(); }
    B6bRig(const B6bRig&) = delete;
    B6bRig& operator=(const B6bRig&) = delete;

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
        shell->dispatch({Kind::Press, ctrl, static_cast<std::int16_t>(val)}, now);
    }
    void release(hal::Control ctrl) { shell->dispatch({Kind::Release, ctrl, 0}, now); }
    void turn(hal::Control ctrl, int detents)
    {
        shell->dispatch({Kind::Turn, ctrl, static_cast<std::int16_t>(detents)}, now);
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
        shell->dispatch(e, now);
    }
    void tap(float cx, float cy)
    {
        touch(cx, cy, gui::touch::kDown);
        touch(cx, cy, gui::touch::kUp);
        frame();
    }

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

    int countTextExact(std::string_view needle) const
    {
        int n = 0;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == needle)
                ++n;
        return n;
    }
    const gui::DrawCmd* findTextExact(std::string_view needle) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == needle)
                return &c;
        return nullptr;
    }
    bool hasTextExact(std::string_view needle) const { return findTextExact(needle) != nullptr; }

    const gui::DrawCmd* findFill(const gui::RectF& r, std::uint32_t argb) const { return findFillIn(dl, r, argb); }
    const gui::DrawCmd* findStroke(const gui::RectF& r, std::uint32_t argb, float width) const
    {
        return findStrokeIn(dl, r, argb, width);
    }

    // The strip owner-bar tab is the only text drawn on the tab line (y = stripY + tabH/2 + 1).
    bool stripTabIs(std::string_view needle) const
    {
        const float tabY = gui::layout::stripY + gui::layout::tabH / 2 + 1.0f;
        int texts = 0;
        bool found = false;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && c.rect.y == tabY)
            {
                ++texts;
                found = dl.textOf(c) == needle;
            }
        return texts == 1 && found;
    }
};

// The sole text command a KnobStrip with all-empty columns draws: its owner-bar tab.
std::string_view soleStripText(const gui::DrawList& dl)
{
    std::string_view out{};
    int texts = 0;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text)
        {
            ++texts;
            out = dl.textOf(c);
        }
    REQUIRE(texts == 1);
    return out;
}
} // namespace

// =====================================================================================================================
// 1. KnobStrip multi-step lock display
// =====================================================================================================================

TEST_CASE("B6B GUI: KnobStrip tab shows the owner tab, STEP n and STEPS xN with mod fill and onAccent ink",
          "[gui][b6b][knobstrip]")
{
    const auto& pal = gui::theme::palette();
    gui::FocusState focus;
    const gui::UiContext ctx{pal, {}, 1000.0, focus};
    const gui::RectF ownerBar{0.0f, gui::layout::stripY, gui::layout::tabW, gui::layout::tabH};
    const gui::RectF accentBar{0.0f, gui::layout::stripY, 4.0f, gui::layout::tabH};

    // 0 held: the owner tab in text1 on the neutral surface2 bar.
    {
        gui::DrawList dl;
        gui::KnobStrip strip;
        strip.model().tab = "TRACK 1";
        strip.build(dl, ctx);
        CHECK(soleStripText(dl) == "TRACK 1");
        const gui::DrawCmd* text = nullptr;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text)
                text = &c;
        REQUIRE(text != nullptr);
        CHECK(text->argb == pal.text1);
        CHECK(findFillIn(dl, ownerBar, pal.surface2) != nullptr);
        CHECK(findFillIn(dl, accentBar, pal.accent) != nullptr);
    }

    // stepHeld 5, stepHeldCount 1: "STEP 5" on the mod fill with onAccent ink.
    {
        gui::DrawList dl;
        gui::KnobStrip strip;
        strip.model().tab = "TRACK 1";
        strip.model().stepHeld = 5;
        strip.model().stepHeldCount = 1;
        strip.build(dl, ctx);
        CHECK(soleStripText(dl) == "STEP 5");
        const gui::DrawCmd* text = nullptr;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text)
                text = &c;
        REQUIRE(text != nullptr);
        CHECK(text->argb == pal.onAccent);
        CHECK(findFillIn(dl, ownerBar, pal.mod) != nullptr);
        CHECK(findFillIn(dl, accentBar, pal.onAccent) != nullptr);
    }

    // stepHeldCount 2 and 16: "STEPS x2" / "STEPS x16" (a count > 1 wins over the single-step label).
    {
        gui::DrawList dl;
        gui::KnobStrip strip;
        strip.model().tab = "TRACK 1";
        strip.model().stepHeld = 2;
        strip.model().stepHeldCount = 2;
        strip.build(dl, ctx);
        CHECK(soleStripText(dl) == "STEPS x2");
    }
    {
        gui::DrawList dl;
        gui::KnobStrip strip;
        strip.model().tab = "TRACK 1";
        strip.model().stepHeld = 1;
        strip.model().stepHeldCount = base::kPads;
        strip.build(dl, ctx);
        CHECK(soleStripText(dl) == "STEPS x16");
    }
}

TEST_CASE("B6B GUI: Shell step-key chords draw STEPS x3, STEPS x2, STEP 1, the tab again and STEPS x16",
          "[gui][b6b][shell]")
{
    B6bRig rig;
    REQUIRE(rig.shell->open("track.sequence"));
    rig.frame(2);
    auto& st = rig.shell->state();

    // Nothing held: the SEQUENCE owner tab.
    REQUIRE(st.stepHeldMask == 0);
    rig.frame();
    CHECK(rig.stripTabIs("SEQUENCE"));

    // Step1 + Step5 + Step9 held: STEPS x3.
    rig.press(hal::Control::Step1);
    rig.press(hal::Control::Step5);
    rig.press(hal::Control::Step9);
    CHECK(st.stepHeldMask == static_cast<std::uint16_t>((1u << 0) | (1u << 4) | (1u << 8)));
    rig.frame();
    CHECK(rig.stripTabIs("STEPS x3"));

    // Releasing Step5: two held steps remain.
    rig.release(hal::Control::Step5);
    CHECK(st.stepHeldMask == static_cast<std::uint16_t>((1u << 0) | (1u << 8)));
    rig.frame();
    CHECK(rig.stripTabIs("STEPS x2"));

    // Releasing Step9 (the last pressed): the tab falls to the lowest still-held key.
    rig.release(hal::Control::Step9);
    CHECK(st.stepHeld == 1);
    rig.frame();
    CHECK(rig.stripTabIs("STEP 1"));

    // Releasing Step1 restores the owner tab at once (UID-166).
    rig.release(hal::Control::Step1);
    CHECK(st.stepHeldMask == 0);
    CHECK(st.stepHeld == 0);
    rig.frame();
    CHECK(rig.stripTabIs("SEQUENCE"));

    // All 16 step keys at once: STEPS x16.
    for (int n = 1; n <= base::kPads; ++n)
        rig.press(hal::step(n));
    CHECK(st.stepHeldMask == 0xFFFFu);
    rig.frame();
    CHECK(rig.stripTabIs("STEPS x16"));
    for (int n = 1; n <= base::kPads; ++n)
        rig.release(hal::step(n));
    CHECK(st.stepHeldMask == 0);
    rig.frame();
    CHECK(rig.stripTabIs("SEQUENCE"));
}

// =====================================================================================================================
// 2. turnEncoder / resetEncoder multi-step locks
// =====================================================================================================================

TEST_CASE("B6B GUI: turnEncoder and SHIFT+knob push write setLockMulti with the shownBar-shifted patMask",
          "[gui][b6b][multilock]")
{
    B6bRig rig;
    REQUIRE(rig.shell->open("track.sequence"));
    rig.frame(2);
    auto& st = rig.shell->state();
    st.shownBar = 2; // the patMask shifts by shownBar*16 = 32
    const int barOffset = (st.shownBar & 3) * (base::kStepsPerPattern / 4);
    REQUIRE(barOffset == 32);
    const auto scope = st.trackScope();

    const auto* offsetSpec = gui::columns::find("seq.offset");
    REQUIRE(offsetSpec != nullptr);
    REQUIRE(offsetSpec->lockable);
    float target = 0.0f; // resetEncoder's target: the default, else 0 of a bipolar range
    if (offsetSpec->hasDefault)
        target = offsetSpec->clamp(offsetSpec->defaultValue);
    else
    {
        REQUIRE(offsetSpec->bipolar);
        REQUIRE(offsetSpec->minValue <= 0.0f);
        REQUIRE(offsetSpec->maxValue >= 0.0f);
    }

    // --- turnEncoder, two steps held, setLockMulti true: one call, patMask shifted, no per-step setLock. ---
    rig.values.set("seq.offset", scope, 0.0f);
    rig.values.resetLocks();
    rig.values.clearLog();
    rig.values.multiResult = true;
    rig.press(hal::Control::Step1);
    rig.press(hal::Control::Step5);
    rig.turn(hal::Control::Knob1, 1);
    REQUIRE(rig.values.multiCalls.size() == 1);
    {
        const auto& call = rig.values.multiCalls.front();
        CHECK(call.key == "seq.offset");
        CHECK(call.scope == scope);
        CHECK(call.mask == (std::uint64_t{0x11u} << barOffset)); // steps 1 and 5 of the shown bar
        CHECK(call.value == Catch::Approx(1.0f));
    }
    CHECK(rig.values.lockCalls.empty());
    float lock33 = -1.0f, lock37 = -1.0f;
    CHECK(rig.values.lockOf("seq.offset", scope, barOffset + 1, lock33));
    CHECK(rig.values.lockOf("seq.offset", scope, barOffset + 5, lock37));
    CHECK(lock33 == Catch::Approx(1.0f));
    CHECK(lock37 == Catch::Approx(1.0f));
    CHECK(rig.values.get("seq.offset", scope) == Catch::Approx(0.0f)); // the track value stays

    // --- setLockMulti false: the per-step setLock fallback covers every held step. ---
    rig.values.multiResult = false;
    rig.values.resetLocks();
    rig.values.clearLog();
    rig.turn(hal::Control::Knob1, 1);
    REQUIRE(rig.values.multiCalls.size() == 1); // still consulted first
    REQUIRE(rig.values.lockCalls.size() == 2);
    CHECK(rig.values.lockCalls[0].key == "seq.offset");
    CHECK(rig.values.lockCalls[1].key == "seq.offset");
    CHECK(rig.values.lockCalls[0].step == barOffset + 1);
    CHECK(rig.values.lockCalls[1].step == barOffset + 5);
    CHECK(rig.values.lockCalls[0].value == Catch::Approx(1.0f));
    CHECK(rig.values.lockCalls[1].value == Catch::Approx(1.0f));
    CHECK(rig.values.lockOf("seq.offset", scope, barOffset + 5, lock37));
    CHECK(lock37 == Catch::Approx(1.0f));

    // --- a single held step writes its own setLock and never setLockMulti. ---
    rig.release(hal::Control::Step5);
    rig.release(hal::Control::Step1);
    rig.values.resetLocks();
    rig.values.clearLog();
    rig.press(hal::Control::Step3);
    rig.turn(hal::Control::Knob1, 1);
    CHECK(rig.values.multiCalls.empty());
    REQUIRE(rig.values.lockCalls.size() == 1);
    CHECK(rig.values.lockCalls.front().key == "seq.offset");
    CHECK(rig.values.lockCalls.front().step == barOffset + 3);
    CHECK(rig.values.lockCalls.front().value == Catch::Approx(1.0f));
    rig.release(hal::Control::Step3);

    // --- SHIFT + knob push (resetEncoder), two steps held, setLockMulti true. ---
    rig.values.multiResult = true;
    rig.values.resetLocks();
    rig.values.clearLog();
    rig.press(hal::Control::Step1);
    rig.press(hal::Control::Step5);
    rig.press(hal::Control::Shift);
    rig.press(hal::Control::Knob1);
    rig.release(hal::Control::Knob1);
    rig.release(hal::Control::Shift);
    REQUIRE(rig.values.multiCalls.size() == 1);
    {
        const auto& call = rig.values.multiCalls.front();
        CHECK(call.key == "seq.offset");
        CHECK(call.scope == scope);
        CHECK(call.mask == (std::uint64_t{0x11u} << barOffset));
        CHECK(call.value == Catch::Approx(target));
    }
    CHECK(rig.values.lockCalls.empty());
    CHECK(rig.values.lockOf("seq.offset", scope, barOffset + 1, lock33));
    CHECK(lock33 == Catch::Approx(target));

    // --- resetEncoder's per-step fallback. ---
    rig.values.multiResult = false;
    rig.values.resetLocks();
    rig.values.clearLog();
    rig.press(hal::Control::Shift);
    rig.press(hal::Control::Knob1);
    rig.release(hal::Control::Knob1);
    rig.release(hal::Control::Shift);
    REQUIRE(rig.values.multiCalls.size() == 1);
    REQUIRE(rig.values.lockCalls.size() == 2);
    CHECK(rig.values.lockCalls[0].step == barOffset + 1);
    CHECK(rig.values.lockCalls[1].step == barOffset + 5);
    CHECK(rig.values.lockCalls[0].value == Catch::Approx(target));
    CHECK(rig.values.lockCalls[1].value == Catch::Approx(target));

    // --- a plain (unshifted) knob push resets nothing. ---
    rig.values.clearLog();
    rig.press(hal::Control::Knob1);
    rig.release(hal::Control::Knob1);
    CHECK(rig.values.multiCalls.empty());
    CHECK(rig.values.lockCalls.empty());

    rig.release(hal::Control::Step1);
    rig.release(hal::Control::Step5);
}

// =====================================================================================================================
// 3. MixerScreen ARM MUTE pill, layer routing and precedence
// =====================================================================================================================

TEST_CASE("B6B GUI: MixerScreen ARM MUTE pill label, tap dispatch, layer routing and Solo/arm/Mute precedence",
          "[gui][b6b][mixer]")
{
    B6bRig rig;
    REQUIRE(rig.shell->open("mixer"));
    rig.frame(2);
    auto& st = rig.shell->state();
    REQUIRE(st.mixerLayer == 0); // RACKS

    // 0 armed: the plain label; the pill tap dispatches mixer.toggleArmMute.
    CHECK(rig.hasTextExact("ARM MUTE"));
    rig.cmds.clear();
    rig.tap(452.0f, 150.0f); // {360,128,184,44} centre
    CHECK(rig.countCmd("mixer.toggleArmMute") == 1);

    // readArmMuteState falls back to the UiState when no "mixer" view is installed.
    auto arm = gui::screens::readArmMuteState(rig.shell.get());
    CHECK_FALSE(arm.mode);
    CHECK(arm.racks == 0);
    CHECK(arm.tracks == 0);
    st.armedRackMuteMask = 0x0005;
    st.armedTrackMuteMask[0] = 0x0009;
    arm = gui::screens::readArmMuteState(rig.shell.get());
    CHECK(arm.racks == 0x0005);
    CHECK(arm.tracks == 0x0009);
    rig.frame();
    CHECK(rig.hasTextExact("ARM MUTE (4)")); // 2 racks + 2 tracks

    // arm.mode on: a Racks-layer channel tap dispatches mixer.armRackMute.
    st.armMuteMode = true;
    rig.cmds.clear();
    rig.tap(184.0f, 414.0f); // channel 3
    CHECK(rig.countCmd("mixer.armRackMute") == 1);
    CHECK(rig.lastCmd("mixer.armRackMute").a == 2);

    // Tracks layer (FolderTabs tab 1): mixer.armTrackMute.
    rig.tap(260.0f, 150.0f);
    REQUIRE(st.mixerLayer == 1);
    rig.cmds.clear();
    rig.tap(320.0f, 414.0f); // channel 5
    CHECK(rig.countCmd("mixer.armTrackMute") == 1);
    CHECK(rig.lastCmd("mixer.armTrackMute").a == 4);

    // Solo beats arm.mode.
    st.padMuteView = gui::UiState::PadMuteView::Solo;
    rig.cmds.clear();
    rig.tap(116.0f, 414.0f); // channel 2
    CHECK(rig.countCmd("track.toggleSolo") == 1);
    CHECK(rig.lastCmd("track.toggleSolo").a == 1);
    CHECK(rig.countCmd("mixer.armTrackMute") == 0);
    rig.tap(96.0f, 150.0f); // back to RACKS (tab 0)
    REQUIRE(st.mixerLayer == 0);
    rig.cmds.clear();
    rig.tap(184.0f, 414.0f);
    CHECK(rig.countCmd("rack.toggleSolo") == 1);
    CHECK(rig.lastCmd("rack.toggleSolo").a == 2);
    CHECK(rig.countCmd("mixer.armRackMute") == 0);

    // arm.mode beats Mute.
    st.padMuteView = gui::UiState::PadMuteView::Mute;
    rig.cmds.clear();
    rig.tap(184.0f, 414.0f);
    CHECK(rig.countCmd("mixer.armRackMute") == 1);
    CHECK(rig.countCmd("rack.toggleMute") == 0);

    // A plain Mute tap only without arm.mode.
    st.armMuteMode = false;
    rig.cmds.clear();
    rig.tap(184.0f, 414.0f);
    CHECK(rig.countCmd("rack.toggleMute") == 1);
    CHECK(rig.lastCmd("rack.toggleMute").a == 2);
    st.padMuteView = gui::UiState::PadMuteView::None;
}

TEST_CASE("B6B GUI: readArmMuteState prefers the MixerView override and the pill counts its armed channels",
          "[gui][b6b][mixer][armstate]")
{
    B6bRig rig;
    REQUIRE(rig.shell->open("mixer"));
    rig.frame(2);
    auto& st = rig.shell->state();

    // The MixerView override wins over the UiState fallback.
    gui::screens::MixerView mv{};
    mv.armMuteMode = true;
    mv.armedRackMuteMask = 0x0003;
    mv.armedTrackMuteMask = 0x0001;
    rig.views["mixer"] = &mv;
    auto arm = gui::screens::readArmMuteState(rig.shell.get());
    CHECK(arm.mode);
    CHECK(arm.racks == 0x0003);
    CHECK(arm.tracks == 0x0001);
    // The UiState holds different values and loses while the view is installed.
    st.armMuteMode = false;
    st.armedRackMuteMask = 0;
    st.armedTrackMuteMask[0] = 0;
    arm = gui::screens::readArmMuteState(rig.shell.get());
    CHECK(arm.mode);
    CHECK(arm.racks == 0x0003);
    CHECK(arm.tracks == 0x0001);
    rig.frame();
    CHECK(rig.hasTextExact("ARM MUTE (3)")); // 2 racks + 1 track from the view

    // Without the view the UiState fallback serves the focused rack's track mask.
    rig.views.erase("mixer");
    st.armedRackMuteMask = 0x0004;
    st.armedTrackMuteMask[0] = 0x0002;
    arm = gui::screens::readArmMuteState(rig.shell.get());
    CHECK_FALSE(arm.mode);
    CHECK(arm.racks == 0x0004);
    CHECK(arm.tracks == 0x0002);
    rig.frame();
    CHECK(rig.hasTextExact("ARM MUTE (2)"));
    st.armedRackMuteMask = 0;
    st.armedTrackMuteMask[0] = 0;
}

TEST_CASE("B6B GUI: armed channels draw the ARM badge and warn stroke, and MixerBody::dirty tracks the arm state",
          "[gui][b6b][mixer][armed]")
{
    const auto& pal = gui::theme::palette();
    B6bRig rig;
    REQUIRE(rig.shell->open("mixer"));
    rig.frame(2);
    auto& st = rig.shell->state();
    constexpr float kStripTop = 180.0f, kStripH = 468.0f; // SPEC-D2-08's channel band

    // --- armed visuals: reduceMotion pins the pulse at 1.0 so the stroke is exactly warn. ---
    st.reduceMotion = true;
    st.armedRackMuteMask = 0x0001; // rack 1 armed on the RACKS layer
    rig.frame();
    const auto sr1 = gui::ChannelStrip::d2Rect(1, kStripTop, kStripH);
    const auto sr2 = gui::ChannelStrip::d2Rect(2, kStripTop, kStripH);
    const auto warnFull = gui::theme::withOpacity(pal.warn, 1.0f);
    REQUIRE(rig.findStroke(sr1, warnFull, 2.5f) != nullptr);
    REQUIRE(rig.findTextExact("ARM") != nullptr);
    CHECK(rig.findTextExact("ARM")->argb == pal.onAccent);
    const gui::RectF badge{sr1.x + 4.0f, sr1.y + 62.0f, sr1.w - 8.0f, 18.0f};
    REQUIRE(rig.findFill(badge, pal.warn) != nullptr);
    // The unarmed neighbour has neither, and exactly one ARM badge is on screen.
    CHECK(rig.findStroke(sr2, warnFull, 2.5f) == nullptr);
    CHECK(rig.countTextExact("ARM") == 1);
    // Unarmed state: nothing at all.
    st.armedRackMuteMask = 0;
    rig.frame();
    CHECK(rig.countTextExact("ARM") == 0);
    CHECK(rig.findStroke(sr1, warnFull, 2.5f) == nullptr);

    // --- dirty(): arm.mode / armedRackMuteMask / armedTrackMuteMask changes redraw, reduceMotion settles. ---
    st.armMuteMode = false;
    st.armedTrackMuteMask[0] = 0;
    rig.frame();
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));
    st.armMuteMode = true;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));
    st.armedRackMuteMask = 0x0001;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    CHECK_FALSE(rig.shell->body()->dirty(rig.now)); // reduceMotion: no pulse to animate
    st.armedTrackMuteMask[0] = 0x0002;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));

    // reduceMotion off: an armed active layer keeps the body dirty frame after frame.
    st.reduceMotion = false;
    rig.frame();
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    CHECK(rig.shell->body()->dirty(rig.now));
    // Armed channels on the inactive layer only: the pulse does not run, the body settles.
    st.armedRackMuteMask = 0;
    rig.frame();
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));
}
