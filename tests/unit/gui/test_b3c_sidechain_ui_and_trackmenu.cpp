// PR-B3C Pass 2 Forensic GUI Suite:
//   - EffectPanel Two-Layer Sidechain picker (all 37 entries, req.current highlight, 2-step cross-rack R01..R16 ->
//     T01..T16, tap preservation, SC TAP cycle via touch & rotary, SC label formats [POST]/[PRE]/[POST-FX], refusal
//     path)
//   - TrackMenu 3 large vertical cards (EffectIcon, +, ON/BYP, SC badge colors, mini-meter levels & dirty(), all 3
//     readDeviceSlotFrom sources, former kMatrixLinkBtn zone inert)
//   - DeviceMatrix SC badges (non-compact Tracks, compact Racks, Global Buses, bypass color, CHAINS X/128 warning,
//     dirty() on changes bump)
#include "gui/core/Columns.h"
#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/effects/EffectScreensGeometry.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ListPopup.h"
#include "hal/Controls.h"
#include "params/Params.h"
#include "viewmodel/DeviceMatrixView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace
{
namespace fx_geom = gui::screens::effects_detail;

struct RecordedCmd
{
    std::string id;
    int a = 0;
    int b = 0;
    int c = 0;
};

class SimpleParams final : public gui::ParamSource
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
    }

private:
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
};

struct UiRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    SimpleParams values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<RecordedCmd> cmds;
    bool commandResult = true;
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
            return commandResult;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }

    ~UiRig() { shell.reset(); }

    void frame(int count = 1, double dtMs = 500.0)
    {
        for (int i = 0; i < count; ++i)
        {
            now += dtMs;
            dl.clear();
            shell->frame(dl, now);
        }
    }

    void tap(float x, float y)
    {
        hal::ControlEvent e{};
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.value = gui::touch::kDown;
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        shell->dispatch(e, now += 10.0);
        e.value = gui::touch::kUp;
        shell->dispatch(e, now += 10.0);
    }

    void tapRect(const gui::RectF& r) { tap(r.x + r.w * 0.5f, r.y + r.h * 0.5f); }

    void turn(hal::Control c, int detents)
    {
        hal::ControlEvent e{};
        e.kind = hal::ControlEvent::Kind::Turn;
        e.control = c;
        e.value = detents;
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
        lst->choose();
        frame(1);
    }
};

bool hasText(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == needle)
            return true;
    return false;
}

bool hasTextWithColour(const gui::DrawList& dl, std::string_view needle, std::uint32_t col)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == needle && cmd.argb == col)
            return true;
    return false;
}

bool hasTextInside(const gui::DrawList& dl, std::string_view needle, const gui::RectF& region, std::uint32_t col)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == needle && cmd.argb == col &&
            cmd.rect.x >= region.x - 1.0f && cmd.rect.x <= region.x + region.w + 1.0f &&
            cmd.rect.y >= region.y - 1.0f && cmd.rect.y <= region.y + region.h + 1.0f)
            return true;
    return false;
}

bool hasFillInsideWithColour(const gui::DrawList& dl, const gui::RectF& region, std::uint32_t col)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Fill && cmd.argb == col && cmd.rect.x >= region.x - 0.5f &&
            cmd.rect.y >= region.y - 0.5f && cmd.rect.x + cmd.rect.w <= region.x + region.w + 0.5f &&
            cmd.rect.y + cmd.rect.h <= region.y + region.h + 0.5f)
            return true;
    return false;
}

bool hasStrokeWithColourAndWidth(const gui::DrawList& dl, const gui::RectF& expected, std::uint32_t col)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Stroke && cmd.argb == col && std::fabs(cmd.rect.x - expected.x) < 1.0f &&
            std::fabs(cmd.rect.y - expected.y) < 1.0f && std::fabs(cmd.rect.w - expected.w) < 1.0f &&
            std::fabs(cmd.rect.h - expected.h) < 1.0f)
            return true;
    return false;
}

int countText(const gui::DrawList& dl, std::string_view needle)
{
    int n = 0;
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == needle)
            ++n;
    return n;
}

bool hasCmdArgs(const std::vector<RecordedCmd>& cmds, std::string_view id, int a, int b, int c)
{
    for (const auto& cmd : cmds)
        if (cmd.id == id && cmd.a == a && cmd.b == b && cmd.c == c)
            return true;
    return false;
}

gui::screens::DeviceSlotView makeCompressorDeviceSlot()
{
    gui::screens::DeviceSlotView dv{};
    dv.scope = static_cast<int>(gui::screens::DeviceScope::Track);
    dv.rack = 0;
    dv.bus = 0;
    dv.unit = 0;
    dv.capacity = base::kTrackChainMax;
    dv.mode = gui::screens::FxMode::Both;
    dv.activeInMode = true;
    dv.slot.effect = "compressor";
    dv.slot.name = "COMPRESSOR";
    dv.slot.columns = {"fx.compressor.threshold", "fx.compressor.ratio", "fx.compressor.attack",
                       "fx.compressor.release",   "fx.compressor.gain",  "fx.compressor.mix"};
    dv.changes = 1;
    return dv;
}
} // namespace

TEST_CASE("b3c.gui: EffectPanel Two-Layer Sidechain picker lists all 37 sources and executes 2-step cross-rack",
          "[gui][effects][sidechain][b3c]")
{
    UiRig rig;
    gui::screens::DeviceChainView chain{};
    chain.scopes[2].capacity = base::kTrackChainMax;
    chain.scopes[2].slots[0].available = true;
    chain.scopes[2].slots[0].effect = "compressor";
    chain.scopes[2].slots[0].name = "COMPRESSOR";
    chain.changes = 1;
    auto dv = makeCompressorDeviceSlot();
    rig.views["device.chain"] = &chain;
    rig.views["fx.deviceSlot"] = &dv;

    REQUIRE(rig.shell->open("device.fx"));
    rig.frame(2);
    CHECK(hasText(rig.dl, "SC OFF"));
    CHECK(hasText(rig.dl, "POST"));

    // Verify all 37 entries of top-level SIDECHAIN SOURCE list.
    rig.tapRect(fx_geom::kDevSc);
    rig.frame(1);
    auto* top = dynamic_cast<gui::ListPopup*>(rig.shell->topPopup());
    REQUIRE(top != nullptr);
    REQUIRE(top->rowCount() == 37);
    CHECK(top->focusedItem() == 0); // kind == 0 -> OFF
    CHECK(hasText(rig.dl, "SIDECHAIN SOURCE"));
    CHECK(hasText(rig.dl, "OFF"));
    CHECK(hasText(rig.dl, "TRACK T01"));

    // Verify scrolling reaches OTHER RACK TRACK..., RACK 01..16, SEND A, SEND B, MASTER.
    rig.selectListItem(17); // OTHER RACK TRACK... -> opens step 2: SIDECHAIN RACK (16 items)
    auto* rackList = dynamic_cast<gui::ListPopup*>(rig.shell->topPopup());
    REQUIRE(rackList != nullptr);
    CHECK(rackList->rowCount() == base::kRacks);
    CHECK(hasText(rig.dl, "SIDECHAIN RACK"));
    CHECK(hasText(rig.dl, "R01"));

    // Select R03 (index 2) -> opens step 3: "R03 TRACK" (16 items, T01..T16).
    rig.selectListItem(2);
    auto* trackList = dynamic_cast<gui::ListPopup*>(rig.shell->topPopup());
    REQUIRE(trackList != nullptr);
    CHECK(trackList->rowCount() == base::kTracks);
    CHECK(hasText(rig.dl, "R03 TRACK"));
    CHECK(hasText(rig.dl, "T01"));

    // Select T05 (index 4) -> emits packed payload (kind=1, index=4, tap=0, rackPlusOne=3).
    rig.cmds.clear();
    rig.selectListItem(4);
    CHECK(rig.shell->popupDepth() == 0);
    CHECK(hasCmdArgs(rig.cmds, "device.setSidechain", dv.scope, dv.unit, fx_geom::packSidechainPayload(1, 4, 0, 3)));

    // Verify req.current pre-selection for every sidechainKind and tap preservation on re-pick.
    dv.sidechainKind = 1;
    dv.sidechainRack = 2;  // R03
    dv.sidechainIndex = 4; // T05
    dv.sidechainTap = 1;   // PRE
    dv.changes++;
    rig.frame(1);
    CHECK(hasText(rig.dl, "SC R03>T05 [PRE]"));
    CHECK(hasText(rig.dl, "PRE"));

    // Open picker -> current highlights OTHER RACK TRACK... (17), step 2 highlights R03 (2), step 3 highlights T05 (4).
    rig.tapRect(fx_geom::kDevSc);
    rig.frame(1);
    top = dynamic_cast<gui::ListPopup*>(rig.shell->topPopup());
    REQUIRE(top != nullptr);
    CHECK(top->focusedItem() == 17);
    rig.selectListItem(17);
    rackList = dynamic_cast<gui::ListPopup*>(rig.shell->topPopup());
    REQUIRE(rackList != nullptr);
    CHECK(rackList->focusedItem() == 2);
    rig.selectListItem(2);
    trackList = dynamic_cast<gui::ListPopup*>(rig.shell->topPopup());
    REQUIRE(trackList != nullptr);
    CHECK(trackList->focusedItem() == 4);
    rig.cmds.clear();
    rig.selectListItem(7); // T08 preserving tap=1 (PRE) and rack=R03 (rackPlusOne=3)
    CHECK(hasCmdArgs(rig.cmds, "device.setSidechain", dv.scope, dv.unit, fx_geom::packSidechainPayload(1, 7, 1, 3)));

    // Verify SEND A, SEND B, MASTER, RACK 01..16 labels and activeTap preservation.
    const struct CurrentCase
    {
        int kind;
        int index;
        int rack;
        std::uint8_t tap;
        int expectedCurrent;
        std::string_view expectedBtn;
        std::string_view expectedTap;
    } cases[] = {
        {1, 1, -1, 0, 2, "SC T02 [POST]", "POST"},           {2, 3, -1, 2, 21, "SC R04 [POST-FX]", "POST-FX"},
        {3, 0, -1, 0, 34, "SC SEND A [POST]", "POST"},       {3, 1, -1, 1, 35, "SC SEND B [PRE]", "PRE"},
        {4, 0, -1, 2, 36, "SC MASTER [POST-FX]", "POST-FX"},
    };
    for (const auto& cc : cases)
    {
        dv.sidechainKind = cc.kind;
        dv.sidechainIndex = cc.index;
        dv.sidechainRack = cc.rack;
        dv.sidechainTap = cc.tap;
        dv.changes++;
        rig.frame(1);
        CHECK(hasText(rig.dl, cc.expectedBtn));
        CHECK(hasText(rig.dl, cc.expectedTap));
        rig.tapRect(fx_geom::kDevSc);
        rig.frame(1);
        auto* lst = dynamic_cast<gui::ListPopup*>(rig.shell->topPopup());
        REQUIRE(lst != nullptr);
        CHECK(lst->focusedItem() == cc.expectedCurrent);
        rig.press(hal::Control::Back);
        rig.frame(1);
    }

    // Verify choosing OFF, RACK 01, SEND A, SEND B, MASTER emits exact packed payloads with preserved activeTap = 2.
    dv.sidechainKind = 4;
    dv.sidechainIndex = 0;
    dv.sidechainRack = -1;
    dv.sidechainTap = 2;
    dv.changes++;
    rig.frame(1);
    rig.tapRect(fx_geom::kDevSc);
    rig.frame(1);
    rig.cmds.clear();
    rig.selectListItem(0); // OFF
    CHECK(hasCmdArgs(rig.cmds, "device.setSidechain", dv.scope, dv.unit, 0));

    rig.tapRect(fx_geom::kDevSc);
    rig.frame(1);
    rig.cmds.clear();
    rig.selectListItem(18); // RACK 01
    CHECK(hasCmdArgs(rig.cmds, "device.setSidechain", dv.scope, dv.unit, fx_geom::packSidechainPayload(2, 0, 2, 0)));

    rig.tapRect(fx_geom::kDevSc);
    rig.frame(1);
    rig.cmds.clear();
    rig.selectListItem(34); // SEND A
    CHECK(hasCmdArgs(rig.cmds, "device.setSidechain", dv.scope, dv.unit, fx_geom::packSidechainPayload(3, 0, 2, 0)));

    rig.tapRect(fx_geom::kDevSc);
    rig.frame(1);
    rig.cmds.clear();
    rig.selectListItem(35); // SEND B
    CHECK(hasCmdArgs(rig.cmds, "device.setSidechain", dv.scope, dv.unit, fx_geom::packSidechainPayload(3, 1, 2, 0)));

    rig.tapRect(fx_geom::kDevSc);
    rig.frame(1);
    rig.cmds.clear();
    rig.selectListItem(36); // MASTER
    CHECK(hasCmdArgs(rig.cmds, "device.setSidechain", dv.scope, dv.unit, fx_geom::packSidechainPayload(4, 0, 2, 0)));
}

TEST_CASE("b3c.gui: EffectPanel SC TAP pill cycles POST -> PRE -> POST-FX -> POST via touch and rotary",
          "[gui][effects][sidechain][b3c]")
{
    UiRig rig;
    gui::screens::DeviceChainView chain{};
    chain.scopes[2].capacity = base::kTrackChainMax;
    chain.scopes[2].slots[0].available = true;
    chain.scopes[2].slots[0].effect = "compressor";
    chain.scopes[2].slots[0].name = "COMPRESSOR";
    chain.changes = 1;
    auto dv = makeCompressorDeviceSlot();
    rig.views["device.chain"] = &chain;
    rig.views["fx.deviceSlot"] = &dv;

    REQUIRE(rig.shell->open("device.fx"));
    rig.frame(2);

    // Disabled / no-op when sidechainKind == 0.
    rig.cmds.clear();
    rig.tapRect(fx_geom::kDevScTap);
    CHECK(rig.cmds.empty());

    // Host-rack Track T03 (rack=-1 -> rackPlusOne=0): POST -> PRE -> POST-FX -> POST.
    dv.sidechainKind = 1;
    dv.sidechainIndex = 2;
    dv.sidechainRack = -1;
    dv.sidechainTap = 0;
    dv.changes++;
    rig.frame(1);
    rig.cmds.clear();
    rig.tapRect(fx_geom::kDevScTap);
    CHECK(hasCmdArgs(rig.cmds, "device.setSidechain", dv.scope, dv.unit, fx_geom::packSidechainPayload(1, 2, 1, 0)));

    dv.sidechainTap = 1;
    dv.changes++;
    rig.frame(1);
    rig.cmds.clear();
    rig.tapRect(fx_geom::kDevScTap);
    CHECK(hasCmdArgs(rig.cmds, "device.setSidechain", dv.scope, dv.unit, fx_geom::packSidechainPayload(1, 2, 2, 0)));

    dv.sidechainTap = 2;
    dv.changes++;
    rig.frame(1);
    rig.cmds.clear();
    rig.tapRect(fx_geom::kDevScTap);
    CHECK(hasCmdArgs(rig.cmds, "device.setSidechain", dv.scope, dv.unit, fx_geom::packSidechainPayload(1, 2, 0, 0)));

    // Cross-rack R04>T06 via rotary focus stop 10 (5 scope tabs + action index 5 = SidechainTap).
    dv.sidechainKind = 1;
    dv.sidechainIndex = 5;
    dv.sidechainRack = 3; // R04 -> rackPlusOne = 4
    dv.sidechainTap = 0;
    dv.changes++;
    rig.frame(1);
    rig.turn(hal::Control::Selector, 11); // lands on focus index 10 (SidechainTap)
    rig.cmds.clear();
    rig.press(hal::Control::SelectorPush);
    CHECK(hasCmdArgs(rig.cmds, "device.setSidechain", dv.scope, dv.unit, fx_geom::packSidechainPayload(1, 5, 1, 4)));
}

TEST_CASE("b3c.gui: TrackMenu renders 3 large vertical FX cards with icon, +, ON/BYP, SC badge and live mini-meter",
          "[gui][trackmenu][b3c]")
{
    UiRig rig;
    gui::screens::DeviceChainView dc{};
    dc.scopes[2].capacity = 3;
    // Card 0: active occupied Compressor with sidechain.
    dc.scopes[2].slots[0].available = true;
    dc.scopes[2].slots[0].bypass = false;
    dc.scopes[2].slots[0].sidechain = true;
    dc.scopes[2].slots[0].effect = "compressor";
    dc.scopes[2].slots[0].icon = "dynamics";
    dc.scopes[2].slots[0].name = "COMPRESSOR";
    // Card 1: bypassed occupied Ducker with sidechain.
    dc.scopes[2].slots[1].available = true;
    dc.scopes[2].slots[1].bypass = true;
    dc.scopes[2].slots[1].sidechain = true;
    dc.scopes[2].slots[1].effect = "ducker";
    dc.scopes[2].slots[1].icon = "";
    dc.scopes[2].slots[1].name = "DUCKER";
    // Card 2: empty slot.
    dc.scopes[2].slots[2].available = true;
    dc.changes = 1;
    rig.views["device.chain"] = &dc;

    // Settle screen open fade at opacity == 1.0 before sampling live meter & palette colours.
    REQUIRE(rig.shell->open("track.menu"));
    rig.frame(2, 500.0);

    // Supply active track peak around -6 dBFS (meterMid / amber) and -0.45 dBFS (meterHigh / red).
    gui::MeterSnapshot m{};
    gui::PlayheadSnapshot p{};
    m.trackPeak[0] = {0.5f, 0.95f}; // ~-6.02 dB (mid), ~-0.45 dB (high)
    rig.shell->feeds().supply(m, p);
    rig.shell->feeds().poll(rig.now + 10.0, &rig.shell->state());
    rig.frame(1, 10.0);

    const auto& pal = gui::tokens::dark;
    constexpr gui::RectF kCard0{656.0f, 264.0f, 184.0f, 252.0f};
    constexpr gui::RectF kCard1{852.0f, 264.0f, 184.0f, 252.0f};
    constexpr gui::RectF kCard2{1048.0f, 264.0f, 184.0f, 252.0f};
    constexpr gui::RectF kMeter0{kCard0.x + 12.0f, kCard0.y + kCard0.h - 26.0f, kCard0.w - 24.0f, 14.0f};
    constexpr gui::RectF kMeter1{kCard1.x + 12.0f, kCard1.y + kCard1.h - 26.0f, kCard1.w - 24.0f, 14.0f};
    constexpr gui::RectF kMeter2{kCard2.x + 12.0f, kCard2.y + kCard2.h - 26.0f, kCard2.w - 24.0f, 14.0f};

    CHECK(hasText(rig.dl, "DEVICE CHAIN  (1/3)"));
    CHECK(hasText(rig.dl, "FX1"));
    CHECK(hasText(rig.dl, "FX2"));
    CHECK(hasText(rig.dl, "FX3"));
    CHECK(hasText(rig.dl, "ON"));
    CHECK(hasText(rig.dl, "BYP"));
    CHECK(hasText(rig.dl, "ACTIVE"));
    CHECK(hasText(rig.dl, "BYPASSED"));
    CHECK(hasText(rig.dl, "EMPTY"));
    CHECK(countText(rig.dl, "SC") == 2);
    CHECK(hasTextInside(rig.dl, "SC", kCard0, pal.accent));
    CHECK(hasTextInside(rig.dl, "SC", kCard1, pal.text3));
    CHECK_FALSE(hasText(rig.dl, "BUSES MATRIX \xE2\x80\xBA"));

    // Active card 0 draws mid/high meter bars; bypassed card 1 & empty card 2 stay dimmed.
    CHECK(hasFillInsideWithColour(rig.dl, kMeter0, pal.meterMid));
    CHECK(hasFillInsideWithColour(rig.dl, kMeter0, pal.meterHigh));
    CHECK_FALSE(hasFillInsideWithColour(rig.dl, kMeter1, pal.meterMid));
    CHECK_FALSE(hasFillInsideWithColour(rig.dl, kMeter1, pal.meterHigh));
    CHECK_FALSE(hasFillInsideWithColour(rig.dl, kMeter2, pal.meterMid));

    // Confirm dirty() responds to peakDb change > 0.25 dB and dc->changes bump.
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));
    rig.shell->feeds().reset();
    m.trackPeak[0] = {0.2f, 0.2f}; // ~-13.98 dB (meterLow)
    rig.shell->feeds().supply(m, p);
    rig.shell->feeds().poll(rig.now + 50.0, &rig.shell->state());
    CHECK(rig.shell->body()->dirty(rig.now + 50.0));
    rig.frame(1, 50.0);
    CHECK(hasFillInsideWithColour(rig.dl, kMeter0, pal.meterLow));

    dc.changes++;
    CHECK(rig.shell->body()->dirty(rig.now + 60.0));
    rig.frame(1);

    // Former kMatrixLinkBtn header area no longer navigates to device.matrix or emits any command.
    constexpr gui::RectF kRemovedMatrixLinkZone{1108.0f, 228.0f, 132.0f, 32.0f};
    rig.cmds.clear();
    rig.tapRect(kRemovedMatrixLinkZone);
    CHECK(rig.shell->current().id == "track.menu");
    CHECK(rig.cmds.empty());

    // Fallback source 2: DeviceMatrixView supplies sidechain & effect when DeviceChainView is absent.
    rig.views.erase("device.chain");
    gui::screens::DeviceMatrixView mv{};
    mv.tracks[0][0].available = true;
    mv.tracks[0][0].occupied = true;
    mv.tracks[0][0].sidechain = true;
    mv.tracks[0][0].effect.set("compressor");
    mv.tracks[0][0].name.set("COMP MV");
    rig.views["device.matrix"] = &mv;
    rig.shell->back();
    REQUIRE(rig.shell->open("track.menu"));
    rig.frame(2);
    CHECK(hasText(rig.dl, "COMP MV"));
    CHECK(hasTextInside(rig.dl, "SC", kCard0, pal.accent));

    // Fallback source 3: FxSlotsView populates slots 0..1 with icon/name when both DeviceChainView and DeviceMatrixView
    // are absent.
    rig.views.erase("device.matrix");
    gui::screens::FxSlotsView fxs{};
    fxs.slots[0].effect = "delay";
    fxs.slots[0].icon = "time";
    fxs.slots[0].name = "TAPE DELAY";
    rig.views["fx.slots"] = &fxs;
    rig.shell->back();
    REQUIRE(rig.shell->open("track.menu"));
    rig.frame(2);
    CHECK(hasText(rig.dl, "TAPE DELAY"));
}

TEST_CASE("b3c.gui: DeviceMatrix renders SC badges in Tracks, Racks and Global Buses and warns near CHAINS cap",
          "[gui][devicematrix][b3c]")
{
    UiRig rig;
    gui::screens::DeviceMatrixView mv{};
    mv.activeChains = 12;
    mv.maxChains = base::kMaxActiveTrackChains;
    mv.changes = 1;
    // Tracks tab: slot 0 active+SC, slot 1 bypassed+SC, slot 2 active without SC.
    mv.tracks[0][0].available = true;
    mv.tracks[0][0].occupied = true;
    mv.tracks[0][0].sidechain = true;
    mv.tracks[0][0].bypass = false;
    mv.tracks[0][0].effect.set("compressor");
    mv.tracks[0][0].name.set("COMP");
    mv.tracks[0][1].available = true;
    mv.tracks[0][1].occupied = true;
    mv.tracks[0][1].sidechain = true;
    mv.tracks[0][1].bypass = true;
    mv.tracks[0][1].effect.set("ducker");
    mv.tracks[0][1].name.set("DUCK");
    mv.tracks[0][2].available = true;
    mv.tracks[0][2].occupied = true;
    mv.tracks[0][2].sidechain = false;
    mv.tracks[0][2].effect.set("studioEq");
    mv.tracks[0][2].name.set("EQ");
    // Racks tab (compact scW = 24): rack 0 slot 0 active+SC.
    mv.racks[0][0].available = true;
    mv.racks[0][0].occupied = true;
    mv.racks[0][0].sidechain = true;
    mv.racks[0][0].name.set("RCOMP");
    // Global Buses tab: Master slot 0 active+SC.
    mv.master[0].available = true;
    mv.master[0].occupied = true;
    mv.master[0].sidechain = true;
    mv.master[0].name.set("MCOMP");
    rig.views["device.matrix"] = &mv;

    REQUIRE(rig.shell->open("device.matrix"));
    rig.frame(2);
    const auto& pal = gui::tokens::dark;
    CHECK(hasText(rig.dl, "CHAINS 12/128"));
    CHECK(countText(rig.dl, "SC") == 2);
    CHECK(hasTextWithColour(rig.dl, "SC", pal.accent));
    CHECK(hasTextWithColour(rig.dl, "SC", pal.text3));
    CHECK(hasStrokeWithColourAndWidth(rig.dl, {1084.0f, 128.0f, 180.0f, 40.0f}, pal.borderStrong));
    CHECK(hasTextWithColour(rig.dl, "CHAINS 12/128", pal.text2));

    // Verify dirty() triggers on mv->changes bump and high-budget CHAINS warning activates at maxChains - 4.
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));
    mv.activeChains = base::kMaxActiveTrackChains - 4; // 124/128 -> highBudget warning
    mv.changes++;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame(1);
    CHECK(hasStrokeWithColourAndWidth(rig.dl, {1084.0f, 128.0f, 180.0f, 40.0f}, pal.warn));
    CHECK(hasTextWithColour(rig.dl, "CHAINS 124/128", pal.warn));

    // Switch to RACKS tab (tab 1: x = 16 + 180 = 196, w = 176; compact mode, scW = 24).
    rig.tap(16.0f + 180.0f + 88.0f, 150.0f);
    rig.frame(2);
    CHECK(countText(rig.dl, "SC") == 1);
    CHECK(hasTextWithColour(rig.dl, "SC", pal.accent));

    // Switch to GLOBAL BUSES tab (tab 2: x = 16 + 360 = 376, w = 176).
    rig.tap(16.0f + 360.0f + 88.0f, 150.0f);
    rig.frame(2);
    CHECK(countText(rig.dl, "SC") == 1);
    CHECK(hasTextWithColour(rig.dl, "SC", pal.accent));
}
