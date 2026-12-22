// PR-D2 SPEC-D2-24: TrackMenu calm 3-band Pioneer Signal Flow layout, 16 compact step LEDs grouped 4+4+4+4,
// all 5 track types (SAMPLE / MIDI / THRU / AS-1 / PLUGIN), and Rename Dialog 8 quick-name chips.
#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/widgets/Dialog.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
namespace L = gui::layout;
using Kind = hal::ControlEvent::Kind;

class TrackMenuParamSource final : public gui::ParamSource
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
    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (const auto it = vals_.find({std::string(key), scope}); it != vals_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        return 0.0f;
    }
    void set(std::string_view key, std::uint16_t scope, float v) override { vals_[{std::string(key), scope}] = v; }

private:
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
};
} // namespace

TEST_CASE("SPEC-D2-24: TrackMenu renders 3 proportional bands, 16 step LEDs (4+4+4+4), all 5 track types & Rename 8 "
          "quick-chips",
          "[gui][prd2][spec-d2-24]")
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    TrackMenuParamSource values;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    gui::Shell shell(std::move(cfg));

    gui::DrawList dl;
    double now = 5000.0;
    auto frame = [&]
    {
        now += 500.0;
        dl.clear();
        shell.frame(dl, now);
    };
    auto hasText = [&](std::string_view t)
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return true;
        return false;
    };

    REQUIRE(shell.open("track.menu"));
    frame();
    frame(); // settle initial open transition

    // 1. SAMPLE mode: Band 1 actions (BROWSE/SAMPLING/EDIT/LIVE SAMPLING), Band 2 Signal Flow + 2x3 Device Chain,
    //    Band 3 16 step LEDs (44x40 at y=596 grouped 4+4+4+4) + MOTION block.
    CHECK(hasText("BROWSE"));
    CHECK(hasText("PLAYBACK"));
    CHECK(hasText("AMP ENV"));
    CHECK(hasText("LFO"));
    CHECK(hasText("DEVICE CHAIN  (0/3)"));
    CHECK(hasText("MOTION"));

    // Verify exactly 16 square step LEDs at y=596, w=44, h=40 grouped 4+4+4+4 (208 lpx group pitch, 48 lpx
    // intra-group).
    std::vector<float> ledXs;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.rect.y == 596.0f && c.rect.w == 44.0f && c.rect.h == 40.0f)
            ledXs.push_back(c.rect.x);
    std::sort(ledXs.begin(), ledXs.end());
    ledXs.erase(std::unique(ledXs.begin(), ledXs.end()), ledXs.end());
    REQUIRE(ledXs.size() == 16u);
    CHECK(ledXs[1] - ledXs[0] == 48.0f); // within group 1
    CHECK(ledXs[4] - ledXs[3] == 64.0f); // group gap between 4 and 5 (4+4+4+4 grouping)

    // 2. MIDI mode (catalogue track.type = 2 -> MIDI): wide 4-card layout (MIDI NOTE, CC 1, CC 2, LFO).
    values.set("track.type", shell.state().trackScope(), 2.0f);
    frame();
    CHECK(hasText("MIDI NOTE"));
    CHECK(hasText("CC 1"));
    CHECK(hasText("CC 2"));
    CHECK(hasText("LFO"));

    // 3. THRU mode (catalogue track.type = 1 -> THRU): THRU SOURCE + LFO + DEVICE CHAIN.
    values.set("track.type", shell.state().trackScope(), 1.0f);
    frame();
    CHECK(hasText("THRU SOURCE"));
    CHECK(hasText("DEVICE CHAIN  (0/3)"));

    // 4. AS-1 mode (track.type = 3): MIDI NOTE + CC 1 + CC 2 + LFO.
    values.set("track.type", shell.state().trackScope(), 3.0f);
    frame();
    CHECK(hasText("MIDI NOTE"));
    CHECK(hasText("CC 1"));

    // 5. PLUGIN mode (track.type = 4): PLUGIN INSTRUMENT + LFO + DEVICE CHAIN.
    values.set("track.type", shell.state().trackScope(), 4.0f);
    frame();
    CHECK(hasText("PLUGIN INSTRUMENT"));
    CHECK(hasText("DEVICE CHAIN  (0/3)"));

    // 6. Rename Dialog 8 quick-name chips (KICK, SNARE, HAT, BASS, LEAD, PAD, VOX, FX): 1-tap injects chip text.
    std::string committed;
    gui::DialogRequest req;
    req.title = "RENAME TRACK";
    req.text = "Track 01";
    req.onResult = [&](int btn, std::string_view text)
    {
        if (btn == req.primary)
            committed = std::string(text);
    };
    auto dlg = std::make_unique<gui::Dialog>(std::move(req));
    REQUIRE(dlg->hasQuickNames());
    REQUIRE(dlg->quickNames().size() == 8u);
    CHECK(dlg->quickNames()[0] == "KICK");
    CHECK(dlg->quickNames()[7] == "FX");

    gui::FocusState focus;
    gui::UiContext ctx{gui::theme::palette(), {}, 6000.0, focus};
    // Tap chip 0 (KICK) then confirm button (dialogButton(1)).
    const auto chip0 = L::dialogQuickChip(0);
    hal::ControlEvent tapChip{
        Kind::Touch,
        hal::Control::Screen,
        gui::touch::kDown,
        0,
        0,
        static_cast<std::int16_t>(std::lround((chip0.x + chip0.w * 0.5f) / gui::touch::kToCanvas)),
        static_cast<std::int16_t>(std::lround((chip0.y + chip0.h * 0.5f) / gui::touch::kToCanvas))};
    CHECK(dlg->handle(tapChip, ctx));
    const auto okBtn = L::dialogButton(1);
    hal::ControlEvent tapOk{Kind::Touch,
                            hal::Control::Screen,
                            gui::touch::kDown,
                            0,
                            0,
                            static_cast<std::int16_t>(std::lround((okBtn.x + okBtn.w * 0.5f) / gui::touch::kToCanvas)),
                            static_cast<std::int16_t>(std::lround((okBtn.y + okBtn.h * 0.5f) / gui::touch::kToCanvas))};
    CHECK(dlg->handle(tapOk, ctx));
    CHECK(committed == "KICK");
}
