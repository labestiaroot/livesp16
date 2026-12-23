// All 24 built-in FX descriptors render cleanly in the EffectPanel and through EffectIcon (PR-B2 catalog regression).
#include "app/GuiHost.h"
#include "base/Limits.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "engine/fx/FxModel.h"
#include "fx/EffectRegistry.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/effects/visuals/VisualModel.h"
#include "gui/widgets/EffectIcon.h"
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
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
        gui::screens::DeviceSlotView dv;
        dv.scope = 2; // Track
        dv.rack = 0;
        dv.bus = 0;
        dv.unit = 0;
        dv.capacity = base::kTrackChainMax;
        dv.activeInMode = true;
        auto& s = dv.slot;
        s.effect = d.id;
        s.name = d.name;
        s.icon = d.id; // EffectIcon mapping: the effect id's own icon.
        s.visual = d.visual;
        dv.changes = 1;
        fx.views["fx.deviceSlot"] = &dv;

        REQUIRE(fx.shell->open("device.fx"));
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

TEST_CASE("fx visuals all: fx.type command reaches every slot kind and reports refusals",
          "[snapshot][fx][catalog][router]")
{
    edit::CommandBus bus;
    app::GuiHost host{bus, nullptr, ""};
    auto& router = host.router();
    gui::DrawList dl;
    double now = 1000.0;
    auto render = [&]
    {
        dl.clear();
        host.shell().frame(dl, now += 20.0);
        CHECK(! dl.commands().empty());
    };
    const auto& all = fx::EffectRegistry::builtin().all();
    REQUIRE(all.size() == 24);
    constexpr int scene = 0, track = 0;
    const int packed = (scene << 4) | track;

    SECTION("registry indices outside the catalog are refused")
    {
        CHECK_FALSE(router.command({"fx.type", 0, packed, -1}));
        CHECK_FALSE(router.command({"fx.type", 0, packed, static_cast<int>(all.size())}));
        CHECK_FALSE(router.command({"fx.type", 3, packed, std::numeric_limits<int>::min()}));
    }

    SECTION("every slot kind accepts a registry index, updates its EffectType and renders")
    {
        for (int slot = 0; slot < 4; ++slot)
        {
            int tried = 0;
            for (std::size_t i = 0; i < all.size() && tried < 2; ++i)
            {
                const auto type = engine::fxbank::effectTypeOf(all[i].id);
                if (type == model::EffectType::Off || type == model::EffectType::Plugin ||
                    ! domain::fxTypeAllowed(slot, type))
                    continue;
                INFO("slot " << slot << " registry index " << i << " effect " << all[i].id);
                CHECK(router.command({"fx.type", slot, packed, static_cast<int>(i)}));
                CHECK(domain::fxSlotOf(bus.project(), slot, scene, track).type == type);
                render();
                ++tried;
            }
            CHECK(tried == 2);
        }
    }

    SECTION("an effect the slot kind cannot hold leaves the slot unchanged")
    {
        int incompatible = -1;
        for (std::size_t i = 0; i < all.size(); ++i)
        {
            const auto type = engine::fxbank::effectTypeOf(all[i].id);
            if (type != model::EffectType::Off && domain::fxTypeAllowed(0, type) && ! domain::fxTypeAllowed(2, type))
            {
                incompatible = static_cast<int>(i);
                break;
            }
        }
        REQUIRE(incompatible >= 0);
        const auto before = domain::fxSlotOf(bus.project(), 2, scene, track);
        // selectFxType refuses the pair with an empty error, so the command reports success but changes nothing.
        CHECK(router.command({"fx.type", 2, packed, incompatible}));
        CHECK(domain::fxSlotOf(bus.project(), 2, scene, track).type == before.type);
        render();
    }

    SECTION("device.select reaches Track, Rack, Send and Master")
    {
        for (int scope = 0; scope <= 4; ++scope) // Master, Scene, Track, Send A, Send B
        {
            INFO("device scope " << scope);
            CHECK(router.command({"device.setScope", scope, 0, 0}));
            CHECK(router.command({"device.select", scope, 0, 0}));
            render();
        }
    }

    SECTION("the 64 active Track FX chains limit is reported as a refusal")
    {
        int insertIndex = -1;
        for (std::size_t i = 0; i < all.size(); ++i)
        {
            const auto type = engine::fxbank::effectTypeOf(all[i].id);
            if (type != model::EffectType::Off && domain::fxTypeAllowed(0, type))
            {
                insertIndex = static_cast<int>(i);
                break;
            }
        }
        REQUIRE(insertIndex >= 0);
        int filled = 0;
        bool refused = false;
        for (int s = 0; s < base::kRacks && ! refused; ++s)
            for (int t = 0; t < base::kTracks && ! refused; ++t)
            {
                const int p = (s << 4) | t;
                const bool ok = router.command({"fx.type", 0, p, insertIndex});
                bus.history().clear(); // the fill is setup: keep only the document's memory
                if (! ok)
                {
                    refused = true;
                    break;
                }
                ++filled;
            }
        CHECK(filled == base::kMaxActiveTrackChains);
        CHECK(refused);
        CHECK(domain::activeTrackFxChainCount(bus.project()) == base::kMaxActiveTrackChains);
    }
}
