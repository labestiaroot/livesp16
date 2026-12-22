// All 24 built-in FX descriptors render cleanly in the EffectPanel and through EffectIcon (PR-B2 catalog regression).
#include "fx/EffectRegistry.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/effects/visuals/VisualModel.h"
#include "gui/widgets/EffectIcon.h"
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace
{
bool finiteRect(const gui::RectF& r) noexcept
{
    return std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.w) && std::isfinite(r.h);
}

bool hasNonFiniteCommand(const gui::DrawList& dl)
{
    for (const auto& c : dl.commands())
        if (! finiteRect(c.rect) || ! std::isfinite(c.radius) || ! std::isfinite(c.strokeWidth))
            return true;
    return false;
}

bool hasLitPixel(const snapshot::Image& img)
{
    return std::any_of(img.px.begin(), img.px.end(), [](std::uint32_t p) { return (p & 0x00ffffffu) != 0; });
}
} // namespace

TEST_CASE("fx visuals all: builtin registry has 24 descriptors with valid visual mappings", "[snapshot][fx][catalog]")
{
    const auto& reg = fx::EffectRegistry::builtin();
    const auto& all = reg.all();
    REQUIRE(all.size() == 24);

    for (const auto& d : all)
    {
        INFO("fx id=" << d.id << " visual=" << d.visual);
        CHECK(! d.id.empty());
        CHECK(! d.name.empty());
        CHECK(reg.find(d.id) == &d);

        // Visual adapter mapping: "none"/empty => no renderer; every other kind has one.
        if (d.visual.empty() || d.visual == "none")
            CHECK(gui::screens::fxvis::makeFxVisual(d.visual) == nullptr);
        else
            CHECK(gui::screens::fxvis::makeFxVisual(d.visual) != nullptr);

        // The adapter is never null and always yields finite engineering units.
        const auto adapter = gui::screens::fxvis::visualAdapter(d.visual);
        REQUIRE(adapter != nullptr);
        gui::screens::fxvis::VisualInputs in;
        in.effect = d.id;
        in.slotColour = 0xff336699u;
        in.bpm = 120.0;
        for (int i = 0; i < 6; ++i)
            in.knob01[static_cast<std::size_t>(i)] = static_cast<float>(i) / 5.0f;
        gui::screens::fxvis::VisualModel model;
        adapter(in, model);
        CHECK(std::isfinite(model.depth));
        CHECK(std::isfinite(model.cycles));
        CHECK(std::isfinite(model.threshold));
        CHECK(std::isfinite(model.ratio));
        CHECK(std::isfinite(model.pitchRatio));

        // EffectIcon mapping: the descriptor's icon resolves and draws primitives.
        const auto icon = gui::iconIdFor(d.id);
        CHECK(! icon.empty());
        CHECK(gui::findEffectIcon(icon) != nullptr);
        CHECK(gui::EffectIcon::primitives(icon, 48) > 0);
        gui::DrawList icons;
        gui::EffectIcon::draw(icons, icon, 0, 0, 48, 0xff336699u);
        CHECK(! icons.commands().empty());
    }
}

TEST_CASE("fx visuals all: every builtin effect renders in EffectPanel without NaN", "[snapshot][fx][catalog]")
{
    const auto& all = fx::EffectRegistry::builtin().all();
    REQUIRE(all.size() == 24);

    for (const auto& d : all)
    {
        INFO("fx id=" << d.id << " visual=" << d.visual);
        snapshot::ShellFixture fx;
        gui::screens::FxSlotsView slots;
        auto& s = slots.slots[0];
        s.effect = d.id;
        s.name = d.name;
        s.icon = d.id; // EffectIcon mapping: the effect id's own icon.
        s.visual = d.visual;
        slots.changes = 1;
        fx.views["fx.slots"] = &slots;

        REQUIRE(fx.shell->open("track.fx1"));
        const auto& dl = fx.settle();
        CHECK(! dl.commands().empty());
        CHECK(! hasNonFiniteCommand(dl));

        // The panel must render (body present) and produce a finite, non-blank offscreen frame.
        REQUIRE(fx.shell->body() != nullptr);
        const auto img = snapshot::render(dl);
        REQUIRE(img.w == 1280);
        REQUIRE(img.h == 768);
        REQUIRE(static_cast<int>(img.px.size()) == img.w * img.h);
        CHECK(hasLitPixel(img));
    }
}
