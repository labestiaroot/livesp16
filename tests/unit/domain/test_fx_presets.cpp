// domain/FxPresets: every factory preset of every effect loads on each slot kind that can hold it, as one undo step
// naming the preset; the slot is marked modified once a knob moves away from it and clean again when it moves back; a
// payload means the same steps on an insert and a bus slot (grids differ); a SEND keeps MIX at its default for a
// factory preset; an insert DUCKER keeps its SOURCE; another effect's preset is refused; SAVE PRESET names the
// current settings; the preset comes back with its settings when the slot switches types (FX-007).
#include "domain/FxEdits.h"
#include "domain/FxPresets.h"

#include "edit/CommandBus.h"
#include "engine/fx/FxModel.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

using model::EffectType;
using model::PresetOrigin;

TEST_CASE("domain: every factory preset loads on every slot kind that holds its effect", "[domain][presets]")
{
    for (int t = 1; t < static_cast<int>(EffectType::Plugin); ++t)
    {
        const auto type = static_cast<EffectType>(t);
        const auto family = domain::fxPresetFamily(type);
        INFO(std::string(family));
        const auto presets = domain::fxFactoryPresets(family);
        CHECK(presets.size() >= 3);
        for (int slot = 0; slot < 4; ++slot)
        {
            if (! domain::fxTypeAllowed(slot, type))
                continue;
            edit::CommandBus bus;
            REQUIRE(domain::selectFxType(bus, slot, 0, 3, type));
            for (const auto& p : presets)
            {
                INFO(std::string(p.name));
                std::string why;
                const bool changed =
                    domain::loadFxPreset(bus, slot, 0, 3, p.payload, std::string(p.name), PresetOrigin::Factory, &why);
                CHECK(why.empty());
                const auto& s = domain::fxSlotOf(bus.project(), slot, 0, 3);
                CHECK(s.preset.name == p.name);
                CHECK(s.preset.origin == PresetOrigin::Factory);
                CHECK_FALSE(domain::fxPresetModified(s, slot));
                (void)changed;
            }
        }
    }
}

TEST_CASE("domain: an FX preset is one undo step, marked modified until the slot matches it again", "[domain][presets]")
{
    edit::CommandBus bus;
    REQUIRE(domain::selectFxType(bus, 0, 0, 2, EffectType::InsertDelay));
    const auto& fx1 = bus.project().scenes[0].tracks[2].insertFx[0];
    const auto before = fx1;
    const auto dub = domain::fxFactoryPresets("delay")[1];
    REQUIRE(dub.name == "Dub Echo");
    REQUIRE(domain::loadFxPreset(bus, 0, 0, 2, dub.payload, "Dub Echo", PresetOrigin::Factory));
    CHECK(fx1.type1 == 1); // TAPE
    CHECK(domain::fxPresetPayload(fx1, 0) == "fx-v1;effect=delay;sync=0;type1=1;time=375;feedback=62;hiCut=35;mix=35");
    CHECK_FALSE(domain::fxPresetModified(fx1, 0));

    const double feedback = fx1.params[1];
    REQUIRE(domain::setFxKnob(bus, 0, 0, 2, 1, 0.2));
    CHECK(domain::fxPresetModified(fx1, 0));
    REQUIRE(domain::setFxKnob(bus, 0, 0, 2, 1, feedback));
    CHECK_FALSE(domain::fxPresetModified(fx1, 0)); // back where the preset put it

    for (int k = 0; k < 4 && ! fx1.preset.name.empty(); ++k) // the knob turns (one step when they coalesce), the preset
        REQUIRE(bus.undo());
    CHECK(fx1 == before);

    REQUIRE(domain::initFxPreset(bus, 0, 0, 2));
    CHECK(fx1.preset.origin == PresetOrigin::Init);
    CHECK(fx1.params[1] == Catch::Approx(0.7)); // the defaults

    // SAVE PRESET names what the slot holds now.
    REQUIRE(domain::setFxKnob(bus, 0, 0, 2, 0, 0.25));
    REQUIRE(domain::markFxPreset(bus, 0, 0, 2, "Mine", PresetOrigin::User));
    CHECK(fx1.preset.name == "Mine");
    CHECK_FALSE(domain::fxPresetModified(fx1, 0));

    // Another type and back: the preset returns with its settings (FX-007).
    REQUIRE(domain::selectFxType(bus, 0, 0, 2, EffectType::Reverb));
    CHECK(fx1.preset.name.empty());
    REQUIRE(domain::selectFxType(bus, 0, 0, 2, EffectType::InsertDelay));
    CHECK(fx1.preset.name == "Mine");
    CHECK_FALSE(domain::fxPresetModified(fx1, 0));

    std::string why;
    CHECK_FALSE(domain::loadFxPreset(bus, 0, 0, 2, "fx-v1;effect=reverb;mix=10", "R", PresetOrigin::User, &why));
    CHECK(why == "The preset is for another effect");
    CHECK_FALSE(domain::loadFxPreset(bus, 0, 0, 2, "fx-v1;effect=delay;time", "R", PresetOrigin::User, &why));
    CHECK(why == "The preset is damaged");
}

TEST_CASE("domain: a preset keeps its steps across slot kinds; SEND stays wet; DUCKER keeps its SOURCE",
          "[domain][presets]")
{
    edit::CommandBus bus;
    // A user preset saved on an insert delay, loaded on the SEND's bus delay (another grid for TIME).
    REQUIRE(domain::selectFxType(bus, 0, 0, 0, EffectType::InsertDelay));
    REQUIRE(domain::loadFxPreset(bus, 0, 0, 0, domain::fxFactoryPresets("delay")[2].payload, "Long Tape",
                                 PresetOrigin::Factory));
    const auto payload = domain::fxPresetPayload(domain::fxSlotOf(bus.project(), 0, 0, 0), 0);
    REQUIRE(domain::selectFxType(bus, 2, 0, 0, EffectType::SendDelay));
    REQUIRE(domain::loadFxPreset(bus, 2, 0, 0, payload, "Copied", PresetOrigin::User));
    const auto& send = bus.project().scenes[0].sendFx;
    CHECK(domain::fxPresetPayload(send, 2).find(";time=750;") != std::string::npos);
    CHECK(send.params[5] == Catch::Approx(0.3)); // a user preset sets MIX too

    REQUIRE(domain::loadFxPreset(bus, 2, 0, 0, domain::fxFactoryPresets("delay")[1].payload, "Dub Echo",
                                 PresetOrigin::Factory));
    CHECK(send.params[5] == Catch::Approx(1.0)); // FX-092: a factory preset leaves the send fully wet

    REQUIRE(domain::selectFxType(bus, 1, 0, 6, EffectType::Ducker));
    REQUIRE(domain::loadFxPreset(bus, 1, 0, 6, "fx-v1;effect=ducker;type1=2;depth=40", "D", PresetOrigin::User));
    const auto& d = bus.project().scenes[0].tracks[6].insertFx[1];
    CHECK(d.type1 == 6); // its own track, not the preset's
    CHECK(d.params[5] == Catch::Approx(0.4));
}
