// PR-B3D Pass 2 Forensic GUI Suite (app::gui only — tests_gui):
//   - LfoScreen: 2-panel layout (LfoGraph + summary card + T1..T4 MOD MATRIX), empty/active/stale visual states,
//     auto-discover ListPopup per slot, bipolar depth bar tap/drag/clamp (-100..+100), clear [x] button,
//     Touch-to-Learn [+ MAP] toggle/retarget/LeaveGuard disarm, non-zero track index.
//   - XyFxScreen: TARGET: MASTER / R01..R16 pill rendering (including OOB fallback), ListPopup selection emitting
//     xyfx.setTargetRack, and ADVANCED page persistence.
//   - TouchStripScreen: TRACK | RACK | SEND pills rendering, layer switching (no spurious commands), per-layer
//     ListPopup titles and filtered targets/extraTargets with exact unfiltered assign indices.
//   - MotionScreen: TRK | RCK | SND pills emitting motion.setLayer, layer badge updates, disabled REC/buttons on
//     live Rack/Send layers, and non-lockable live-lane writes routed to set() instead of setLock().
#include "gui/core/Columns.h"
#include "gui/core/CommandIds.h"
#include "gui/core/Popup.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/touchstrip/TouchStripView.h"
#include "gui/widgets/ListPopup.h"
#include "hal/Controls.h"
#include "params/Params.h"
#include "viewmodel/XyFxView.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace
{
struct RecordedCmd
{
    std::string id;
    int a = 0;
    int b = 0;
    int c = 0;
};

class RecordingParams final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override { return gui::columns::find(key); }

    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (const auto it = vals_.find({std::string(key), scope}); it != vals_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        return 0.0f;
    }

    void set(std::string_view key, std::uint16_t scope, float value) override
    {
        vals_[{std::string(key), scope}] = value;
        ++setCount_;
        lastSetKey_ = std::string(key);
        lastSetValue_ = value;
    }

    bool lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const override
    {
        const auto it = locks_.find({std::string(key), scope, step});
        if (it == locks_.end())
            return false;
        value = it->second;
        return true;
    }

    void setLock(std::string_view key, std::uint16_t scope, int step, float value) override
    {
        locks_[{std::string(key), scope, step}] = value;
        ++setLockCount_;
    }

    void resetCounters() noexcept
    {
        setCount_ = 0;
        setLockCount_ = 0;
        lastSetKey_.clear();
        lastSetValue_ = 0.0f;
    }

    int setCount() const noexcept { return setCount_; }
    int setLockCount() const noexcept { return setLockCount_; }
    const std::string& lastSetKey() const noexcept { return lastSetKey_; }
    float lastSetValue() const noexcept { return lastSetValue_; }

private:
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
    std::map<std::tuple<std::string, std::uint16_t, int>, float> locks_;
    int setCount_ = 0;
    int setLockCount_ = 0;
    std::string lastSetKey_;
    float lastSetValue_ = 0.0f;
};

struct UiRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    RecordingParams values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<RecordedCmd> cmds;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    UiRig()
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
            cmds.push_back({std::string(c.id), c.a, c.b, c.c});
            return true;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }

    ~UiRig() { shell.reset(); }

    void frame(int count = 1, double dtMs = 100.0)
    {
        for (int i = 0; i < count; ++i)
        {
            now += dtMs;
            dl.clear();
            shell->frame(dl, now);
        }
    }

    void touchEvent(float x, float y, int phase)
    {
        hal::ControlEvent e{};
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.value = static_cast<std::int16_t>(phase);
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        shell->dispatch(e, now += 10.0);
    }

    void tap(float x, float y)
    {
        touchEvent(x, y, gui::touch::kDown);
        touchEvent(x, y, gui::touch::kUp);
    }

    void turn(hal::Control c, int detents)
    {
        hal::ControlEvent e{};
        e.kind = hal::ControlEvent::Kind::Turn;
        e.control = c;
        e.value = static_cast<std::int16_t>(detents);
        shell->dispatch(e, now += 10.0);
    }

    void press(hal::Control c)
    {
        hal::ControlEvent e{};
        e.kind = hal::ControlEvent::Kind::Press;
        e.control = c;
        e.value = 100;
        shell->dispatch(e, now += 10.0);
        e.kind = hal::ControlEvent::Kind::Release;
        e.value = 0;
        shell->dispatch(e, now += 10.0);
    }

    void selectListItem(int targetIndex)
    {
        auto* lst = dynamic_cast<gui::ListPopup*>(shell->topPopup());
        REQUIRE(lst != nullptr);
        int guard = 0;
        while (lst->focusedItem() != targetIndex && guard++ < 64)
            turn(hal::Control::Selector, lst->focusedItem() < targetIndex ? 1 : -1);
        REQUIRE(lst->focusedItem() == targetIndex);
        press(hal::Control::SelectorPush);
        frame();
    }
};

bool hasText(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == needle)
            return true;
    return false;
}

bool hasTextContaining(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd).find(needle) != std::string_view::npos)
            return true;
    return false;
}

const gui::DrawCmd* findTextCmd(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == needle)
            return &cmd;
    return nullptr;
}

int countCommandsInRect(const gui::DrawList& dl, const gui::RectF& r)
{
    int count = 0;
    for (const auto& cmd : dl.commands())
    {
        const float cx = cmd.rect.x + cmd.rect.w * 0.5f;
        const float cy = cmd.rect.y + cmd.rect.h * 0.5f;
        if (cx >= r.x && cx <= r.right() && cy >= r.y && cy <= r.bottom())
            ++count;
    }
    return count;
}

bool hasBarFill(const gui::DrawList& dl, const gui::RectF& bar, bool rightOfMid)
{
    const float midX = bar.x + bar.w * 0.5f;
    for (const auto& cmd : dl.commands())
    {
        if (cmd.op != gui::DrawCmd::Op::Fill)
            continue;
        const bool verticalInside = cmd.rect.y >= bar.y + 4.0f && cmd.rect.bottom() <= bar.bottom() - 4.0f;
        const bool barHeight = cmd.rect.h >= 20.0f && cmd.rect.h <= bar.h - 8.0f && cmd.rect.w > 4.0f;
        if (! verticalInside || ! barHeight)
            continue;
        if (rightOfMid && cmd.rect.x >= midX - 1.0f && cmd.rect.right() > midX + 20.0f)
            return true;
        if (! rightOfMid && cmd.rect.right() <= midX + 1.0f && cmd.rect.x < midX - 20.0f)
            return true;
    }
    return false;
}

constexpr gui::RectF lfoDestRect(int slot) noexcept
{
    return {772.0f, 244.0f + 104.0f * static_cast<float>(slot), 356.0f, 44.0f};
}
constexpr gui::RectF lfoDepthBarRect(int slot) noexcept
{
    return {724.0f, 292.0f + 104.0f * static_cast<float>(slot), 376.0f, 44.0f};
}
constexpr gui::RectF lfoBadgeRect(int slot) noexcept
{
    return {724.0f, 244.0f + 104.0f * static_cast<float>(slot), 44.0f, 44.0f};
}
constexpr gui::RectF lfoClearRect(int slot) noexcept
{
    return {1132.0f, 244.0f + 104.0f * static_cast<float>(slot), 44.0f, 44.0f};
}
} // namespace

TEST_CASE("b3d ui: LfoScreen 2-panel layout, T1..T4 states, bipolar depth drag, clear & Touch-to-Learn",
          "[gui][lfo][b3d]")
{
    UiRig rig;
    rig.shell->selectTrack(3); // t0 == 2

    const std::array<gui::screens::LfoTarget, 5> targets{{
        {"NONE", -1, {}, {}, 0, 0},
        {"PITCH", 7, "PLAYBACK", "playback.pitch", 0, 0},
        {"SEND B", 30, "MIXER", "send.amountB", 0, 0},
        {"FX3: FILTER CUTOFF", 90, "FX3", "fx3.p1", 2, 0},
        {"INST: Gain", -1, "INST", "clap.inst:1", 0, 1},
    }};
    gui::screens::LfoTargetsView tv{};
    tv.targets = targets;
    tv.current = 1;
    tv.name = "PITCH";
    tv.none = false;
    // T1 active (+63%), T2 active (-50%), T3 stale (+25%), T4 empty.
    tv.slots[0] = {"playback.pitch", "PITCH", 63, 1, true, false, false};
    tv.slots[1] = {"send.amountB", "SEND B", -50, 2, true, false, false};
    tv.slots[2] = {"fx2.p1", "FX2 P1", 25, 0, true, true, false};
    tv.slots[3] = {"", "NONE", 0, 0, false, false, false};
    rig.views["lfo.targets"] = &tv;

    REQUIRE(rig.shell->open("track.lfo"));
    rig.frame(2, 500.0); // settle screen slide transition before inspecting exact canvas geometry

    // Left panel: graph area has rendered primitives + parameter summary card labels.
    CHECK(countCommandsInRect(rig.dl, {280.0f, 188.0f, 432.0f, 344.0f}) > 10);
    CHECK(hasText(rig.dl, "SHAPE"));
    CHECK(hasText(rig.dl, "SPEED"));
    CHECK(hasText(rig.dl, "SYNC"));
    CHECK(hasText(rig.dl, "MODE"));
    CHECK(hasText(rig.dl, "PHASE"));
    CHECK(hasText(rig.dl, "STATUS"));
    CHECK(hasText(rig.dl, "ACTIVE"));

    // Right panel header, learn button, badges, active/stale/empty visual states, bipolar fills.
    CHECK(hasText(rig.dl, "MOD MATRIX \xC2\xB7 R01 T03"));
    CHECK(hasText(rig.dl, "+ MAP"));
    CHECK(hasText(rig.dl, "T1"));
    CHECK(hasText(rig.dl, "T2"));
    CHECK(hasText(rig.dl, "T3"));
    CHECK(hasText(rig.dl, "T4"));
    CHECK(hasText(rig.dl, "PITCH"));
    CHECK(hasText(rig.dl, "SEND B"));
    CHECK(hasText(rig.dl, "FX2 P1"));
    CHECK(hasText(rig.dl, "+ ASSIGN"));
    CHECK(hasText(rig.dl, "+63%"));
    CHECK(hasText(rig.dl, "-50%"));
    CHECK(hasText(rig.dl, "\xE2\x80\x94"));
    CHECK(hasBarFill(rig.dl, lfoDepthBarRect(0), true));
    CHECK(hasBarFill(rig.dl, lfoDepthBarRect(1), false));

    const auto* activeCmd = findTextCmd(rig.dl, "SEND B");
    const auto* staleCmd = findTextCmd(rig.dl, "FX2 P1");
    REQUIRE(activeCmd != nullptr);
    REQUIRE(staleCmd != nullptr);
    CHECK(staleCmd->argb != activeCmd->argb);
    CHECK(countCommandsInRect(rig.dl, lfoDestRect(2)) > countCommandsInRect(rig.dl, lfoDestRect(1)));

    // Bypass summary flips to BYPASS.
    rig.values.set("lfo.bypass", rig.shell->state().trackScope(), 1.0f);
    rig.frame();
    CHECK(hasText(rig.dl, "BYPASS"));
    rig.values.set("lfo.bypass", rig.shell->state().trackScope(), 0.0f);

    // Bipolar depth zero-jump on kDown, clean tap no-op, relative drag on active slot T1 (track0 == 2, depth +63 ->
    // 0.815), with clamping past bar edges.
    rig.cmds.clear();
    const float barY = lfoDepthBarRect(0).y + 22.0f;
    rig.tap(724.0f, barY); // clean tap: ZERO-JUMP on kDown, no depth write
    CHECK(rig.cmds.empty());

    rig.touchEvent(912.0f, barY, gui::touch::kDown);
    rig.touchEvent(918.0f, barY, gui::touch::kDrag); // < 10 lpx threshold: ignored
    CHECK(rig.cmds.empty());
    rig.touchEvent(912.0f, barY, gui::touch::kUp);
    rig.cmds.clear();

    rig.touchEvent(912.0f, barY, gui::touch::kDown);
    rig.touchEvent(724.0f, barY, gui::touch::kDrag);  // -188 lpx (-0.5): 0.815 - 0.5 = 0.315 -> -37
    rig.touchEvent(1160.0f, barY, gui::touch::kDrag); // clamped +100
    rig.touchEvent(650.0f, barY, gui::touch::kDrag);  // clamped -100
    rig.touchEvent(650.0f, barY, gui::touch::kUp);
    rig.touchEvent(1000.0f, barY, gui::touch::kDrag); // after release: ignored
    REQUIRE(rig.cmds.size() == 3);
    for (const auto& c : rig.cmds)
    {
        CHECK(c.id == gui::cmd::kLfoSetTargetDepth);
        CHECK(c.a == 2);
        CHECK(c.b == 0);
    }
    CHECK(rig.cmds[0].c == -37);
    CHECK(rig.cmds[1].c == 100);
    CHECK(rig.cmds[2].c == -100);

    // Inactive slot T4 depth bar ignores pointer drag.
    rig.cmds.clear();
    const float emptyBarY = lfoDepthBarRect(3).y + 22.0f;
    rig.touchEvent(1000.0f, emptyBarY, gui::touch::kDown);
    rig.touchEvent(1050.0f, emptyBarY, gui::touch::kDrag);
    rig.touchEvent(1050.0f, emptyBarY, gui::touch::kUp);
    CHECK(rig.cmds.empty());

    // Clear button [x]: active slot emits lfo.clearTarget; inactive slot emits nothing.
    rig.cmds.clear();
    rig.tap(lfoClearRect(1).x + 22.0f, lfoClearRect(1).y + 22.0f);
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == gui::cmd::kLfoClearTarget);
    CHECK(rig.cmds[0].a == 2);
    CHECK(rig.cmds[0].b == 1);
    CHECK(rig.cmds[0].c == 0);

    rig.cmds.clear();
    rig.tap(lfoClearRect(3).x + 22.0f, lfoClearRect(3).y + 22.0f);
    CHECK(rig.cmds.empty());

    // Destination picker opens ListPopup titled "LFO T2 TARGET" and emits lfo.setTarget with exact slot/index.
    rig.cmds.clear();
    rig.tap(lfoDestRect(1).x + 100.0f, lfoDestRect(1).y + 22.0f);
    rig.frame();
    REQUIRE(rig.shell->popupDepth() == 1);
    CHECK(rig.shell->topPopup()->stripTitle() == "LFO T2 TARGET");
    rig.selectListItem(4); // "INST: Gain"
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == gui::cmd::kLfoSetTarget);
    CHECK(rig.cmds[0].a == 2);
    CHECK(rig.cmds[0].b == 1);
    CHECK(rig.cmds[0].c == 4);

    // Touch-to-Learn [+ MAP]: toggles armed state for selectedSlot_ (slot 1 from picker tap above).
    rig.cmds.clear();
    rig.tap(1102.0f, 210.0f);
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == gui::cmd::kLfoToggleLearn);
    CHECK(rig.cmds[0].a == 2);
    CHECK(rig.cmds[0].b == 1);
    CHECK(rig.cmds[0].c == -1);

    // Armed visual banner + retarget by tapping T4 badge + LeaveGuard disarms on exit.
    tv.learnActive = true;
    tv.learnSlot = 1;
    tv.slots[1].learnArmed = true;
    rig.frame();
    CHECK(hasText(rig.dl, "CANCEL"));
    CHECK(hasText(rig.dl, "LEARN: TURN KNOB / SELECT PARAM"));
    CHECK(hasText(rig.dl, "R01 T03 \xC2\xB7 ARMED ON T2"));

    rig.cmds.clear();
    rig.tap(lfoBadgeRect(3).x + 22.0f, lfoBadgeRect(3).y + 22.0f);
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == gui::cmd::kLfoToggleLearn);
    CHECK(rig.cmds[0].a == 2);
    CHECK(rig.cmds[0].b == 3);
    CHECK(rig.cmds[0].c == 1);

    rig.cmds.clear();
    rig.press(hal::Control::Back);
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == gui::cmd::kLfoToggleLearn);
    CHECK(rig.cmds[0].a == 2);
    CHECK(rig.cmds[0].b == 1);
    CHECK(rig.cmds[0].c == 0);
}

TEST_CASE("b3d ui: XyFxScreen TARGET pill, ListPopup selection & xyfx.setTargetRack", "[gui][xyfx][b3d]")
{
    UiRig rig;
    viewmodel::XyFxView xv{};
    xv.effect = 0;
    xv.effectName = "LOW PASS";
    xv.targetRack = -1;
    rig.views["xyfx"] = &xv;

    REQUIRE(rig.shell->open("xyfx"));
    rig.frame();
    CHECK(hasText(rig.dl, "TARGET: MASTER"));

    xv.targetRack = 0;
    rig.frame();
    CHECK(hasText(rig.dl, "TARGET: R01"));

    xv.targetRack = 4;
    rig.frame();
    CHECK(hasText(rig.dl, "TARGET: R05"));

    xv.targetRack = 15;
    rig.frame();
    CHECK(hasText(rig.dl, "TARGET: R16"));

    // Out-of-range fallback renders MASTER.
    xv.targetRack = 25;
    rig.frame();
    CHECK(hasText(rig.dl, "TARGET: MASTER"));

    // Open ListPopup from kTargetPill center (1100, 150) while on R05.
    xv.targetRack = 4;
    rig.frame();
    rig.tap(1100.0f, 150.0f);
    rig.frame();
    REQUIRE(rig.shell->popupDepth() == 1);
    CHECK(rig.shell->topPopup()->stripTitle() == "XY FX TARGET");
    auto* lst = dynamic_cast<gui::ListPopup*>(rig.shell->topPopup());
    REQUIRE(lst != nullptr);
    CHECK(lst->focusedItem() == 5);

    rig.cmds.clear();
    rig.selectListItem(12); // RACK 12 -> targetRack 11
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == gui::cmd::kXyFxSetTargetRack);
    CHECK(rig.cmds[0].a == 11);
    CHECK(rig.cmds[0].b == 0);
    CHECK(rig.cmds[0].c == 0);

    // Select MASTER (index 0 -> targetRack -1).
    rig.tap(1100.0f, 150.0f);
    rig.frame();
    rig.cmds.clear();
    rig.selectListItem(0);
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == gui::cmd::kXyFxSetTargetRack);
    CHECK(rig.cmds[0].a == -1);
    CHECK(rig.cmds[0].b == 0);
    CHECK(rig.cmds[0].c == 0);

    // Target pill stays visible and interactive on ADVANCED page.
    rig.tap(864.0f, 616.0f); // kPageAdvanced center
    rig.frame();
    CHECK(hasText(rig.dl, "TARGET: R05"));
    rig.tap(1100.0f, 150.0f);
    rig.frame();
    REQUIRE(rig.shell->popupDepth() == 1);
    CHECK(rig.shell->topPopup()->stripTitle() == "XY FX TARGET");
}

TEST_CASE("b3d ui: TouchStripScreen TRACK/RACK/SEND pills filter ListPopup destinations per layer",
          "[gui][touchstrip][b3d]")
{
    UiRig rig;
    gui::screens::touchstrip::TouchStripView tv{};
    tv.targets = {
        {"playback.pitch", "PITCH", "PLAYBACK", 0},
        {"rack.volume", "RACK VOLUME", "RACK", 1},
        {"project.sendVolume", "SEND VOL", "MIXER", 2},
    };
    tv.extraTargets = {
        {"midi.cc.74", "CC 74", "MIDI", 0},
        {"clap.fx.48.42", "RFX GAIN", "FX", 1},
        {"clap.fx.98.42", "SB GAIN", "FX", 2},
    };
    rig.views[std::string(gui::screens::touchstrip::kTouchStripView)] = &tv;

    REQUIRE(rig.shell->open("utility.touchStrip.user1"));
    rig.frame();
    CHECK(hasText(rig.dl, "TRACK"));
    CHECK(hasText(rig.dl, "RACK"));
    CHECK(hasText(rig.dl, "SEND"));

    // Layer 0 (TRACK): default layer, shows only layer 0 entries.
    rig.cmds.clear();
    rig.press(hal::Control::SelectorPush);
    rig.frame();
    REQUIRE(rig.shell->popupDepth() == 1);
    CHECK(rig.shell->topPopup()->stripTitle() == "SELECT PARAMETER \xC2\xB7 TRACK");
    CHECK(hasText(rig.dl, "PITCH"));
    CHECK(hasText(rig.dl, "CC 74"));
    CHECK_FALSE(hasText(rig.dl, "RACK VOLUME"));
    CHECK_FALSE(hasText(rig.dl, "RFX GAIN"));
    CHECK_FALSE(hasText(rig.dl, "SEND VOL"));
    CHECK_FALSE(hasText(rig.dl, "SB GAIN"));
    rig.cmds.clear();
    rig.selectListItem(2); // CC 74 -> extraTargets index 0
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == "ribbon.assignExtra");
    CHECK(rig.cmds[0].c == 0);

    // Layer 1 (RACK): tap pill (724, 174) — no command emitted; filters strictly to layer 1.
    rig.cmds.clear();
    rig.tap(724.0f, 174.0f);
    CHECK(rig.cmds.empty());
    rig.press(hal::Control::SelectorPush);
    rig.frame();
    REQUIRE(rig.shell->popupDepth() == 1);
    CHECK(rig.shell->topPopup()->stripTitle() == "SELECT PARAMETER \xC2\xB7 RACK");
    CHECK(hasText(rig.dl, "RACK VOLUME"));
    CHECK(hasText(rig.dl, "RFX GAIN"));
    CHECK_FALSE(hasText(rig.dl, "PITCH"));
    CHECK_FALSE(hasText(rig.dl, "CC 74"));
    CHECK_FALSE(hasText(rig.dl, "SEND VOL"));
    CHECK_FALSE(hasText(rig.dl, "SB GAIN"));
    rig.cmds.clear();
    rig.selectListItem(1); // RACK VOLUME -> unfiltered targets index 1
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == "ribbon.assignItem");
    CHECK(rig.cmds[0].c == 1);

    // Layer 2 (SEND): tap pill (812, 174) — no command emitted; filters strictly to layer 2.
    rig.cmds.clear();
    rig.tap(812.0f, 174.0f);
    CHECK(rig.cmds.empty());
    rig.press(hal::Control::SelectorPush);
    rig.frame();
    REQUIRE(rig.shell->popupDepth() == 1);
    CHECK(rig.shell->topPopup()->stripTitle() == "SELECT PARAMETER \xC2\xB7 SEND");
    CHECK(hasText(rig.dl, "SEND VOL"));
    CHECK(hasText(rig.dl, "SB GAIN"));
    CHECK_FALSE(hasText(rig.dl, "PITCH"));
    CHECK_FALSE(hasText(rig.dl, "RACK VOLUME"));
    rig.cmds.clear();
    rig.selectListItem(2); // SB GAIN -> unfiltered extraTargets index 2
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == "ribbon.assignExtra");
    CHECK(rig.cmds[0].c == 2);

    // Returning to TRACK pill (636, 174) restores layer 0 popup filtering.
    rig.tap(636.0f, 174.0f);
    rig.press(hal::Control::SelectorPush);
    rig.frame();
    REQUIRE(rig.shell->popupDepth() == 1);
    CHECK(rig.shell->topPopup()->stripTitle() == "SELECT PARAMETER \xC2\xB7 TRACK");
    rig.press(hal::Control::Back);
}

TEST_CASE("b3d ui: MotionScreen TRK/RCK/SND pills emit motion.setLayer & isolate live lanes", "[gui][motion][b3d]")
{
    const std::array<gui::screens::MotionSlot, 1> trackSlots{{
        {0, "track.volume", "MIXER", true, {}},
    }};
    const std::array<gui::screens::MotionSlot, 2> rackSlots{{
        {0, "rack.volume", "RACK", false, "RACK VOLUME"},
        {1, "rack.pan", "RACK", false, "RACK PAN"},
    }};
    const std::array<gui::screens::MotionSlot, 2> sendSlots{{
        {0, "project.sendVolume", "SEND", false, "SEND A VOL"},
        {1, "project.sendBVolume", "SEND", false, "SEND B VOL"},
    }};

    gui::screens::MotionView mv{};
    mv.length = 16;
    mv.layer = 0;
    mv.lanes = 1u;
    mv.slots = trackSlots;

    UiRig rig;
    rig.views["motion"] = &mv;
    REQUIRE(rig.shell->open("track.motion"));
    rig.frame();

    CHECK(hasText(rig.dl, "R01 T01 MOT"));
    CHECK(hasText(rig.dl, "TRK"));
    CHECK(hasText(rig.dl, "RCK"));
    CHECK(hasText(rig.dl, "SND"));

    // Switch to RACK layer via pill tap (190, 148).
    rig.cmds.clear();
    rig.tap(190.0f, 148.0f);
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == gui::cmd::kMotionSetLayer);
    CHECK(rig.cmds[0].a == 1);
    CHECK(rig.cmds[0].b == 0);
    CHECK(rig.cmds[0].c == 0);

    mv.layer = 1;
    mv.lanes = 0b11u;
    mv.slots = rackSlots;
    rig.frame();
    CHECK(hasText(rig.dl, "R01 MOT"));
    CHECK(hasText(rig.dl, "RACK VOLUME"));
    CHECK(hasText(rig.dl, "RACK PAN"));
    CHECK(hasTextContaining(rig.dl, "LIVE: "));

    // Toolbar buttons and REC toggle are disabled on RACK layer.
    rig.cmds.clear();
    rig.tap(666.0f, 148.0f);  // ADD PARAM
    rig.tap(808.0f, 148.0f);  // CLR STEP
    rig.tap(936.0f, 148.0f);  // CLEAR
    rig.tap(1058.0f, 148.0f); // CLR ALL
    rig.tap(1194.0f, 148.0f); // REC
    CHECK(rig.cmds.empty());
    CHECK(rig.values.get("track.motionRec", rig.shell->state().trackScope()) == Catch::Approx(0.0f));

    // Zero-jump on kDown: tap on non-lockable live lane selects without writing; drag >= 10 lpx writes via set() only.
    rig.values.resetCounters();
    rig.tap(600.0f, 220.0f);
    CHECK(rig.values.setCount() == 0);
    CHECK(rig.values.setLockCount() == 0);
    rig.touchEvent(600.0f, 220.0f, gui::touch::kDown);
    rig.touchEvent(600.0f, 244.0f, gui::touch::kDrag);
    rig.touchEvent(600.0f, 244.0f, gui::touch::kUp);
    CHECK(rig.values.setCount() == 1);
    CHECK(rig.values.setLockCount() == 0);
    CHECK(rig.values.lastSetKey() == "rack.volume");

    // Switch to SEND layer via pill tap (246, 148).
    rig.cmds.clear();
    rig.tap(246.0f, 148.0f);
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == gui::cmd::kMotionSetLayer);
    CHECK(rig.cmds[0].a == 2);
    CHECK(rig.cmds[0].b == 0);
    CHECK(rig.cmds[0].c == 0);

    mv.layer = 2;
    mv.lanes = 0b11u;
    mv.slots = sendSlots;
    rig.frame();
    CHECK(hasText(rig.dl, "SND MOT"));
    CHECK(hasText(rig.dl, "SEND A VOL"));
    CHECK(hasText(rig.dl, "SEND B VOL"));
    CHECK(hasTextContaining(rig.dl, "LIVE: "));

    // Switch back to TRACK layer via pill tap (134, 148) — lockable lanes write via setLock().
    rig.cmds.clear();
    rig.tap(134.0f, 148.0f);
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == gui::cmd::kMotionSetLayer);
    CHECK(rig.cmds[0].a == 0);
    CHECK(rig.cmds[0].b == 0);
    CHECK(rig.cmds[0].c == 0);

    mv.layer = 0;
    mv.lanes = 1u;
    mv.slots = trackSlots;
    rig.frame();
    CHECK(hasText(rig.dl, "R01 T01 MOT"));
    rig.values.resetCounters();
    rig.tap(600.0f, 220.0f); // zero-jump on kDown: tap selects without writing a lock
    CHECK(rig.values.setLockCount() == 0);
    rig.touchEvent(600.0f, 220.0f, gui::touch::kDown);
    rig.touchEvent(600.0f, 244.0f, gui::touch::kDrag);
    rig.touchEvent(600.0f, 244.0f, gui::touch::kUp);
    CHECK(rig.values.setLockCount() == 1);
}
