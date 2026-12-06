// domain/FxEdits for PLUGIN slots: SELECT EFFECT PLUGIN makes an FX slot PLUGIN hosting a plug-in from its defaults
// (MIX 100 %), one undo step, in every slot kind; NONE = Off; the plug-in stays in the slot while it holds another type
// and comes back, with its state, when the same plug-in is chosen again; the autosave's state record is no undo step,
// setFxPluginState is one; the engine slot index mapping.
#include "domain/FxEdits.h"

#include "edit/CommandBus.h"
#include "engine/fx/FxSlotState.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

TEST_CASE("domain: SELECT EFFECT PLUGIN in FX1, FX2, SEND and MASTER", "[domain][fx][plugin]")
{
    for (int slot = 0; slot < 4; ++slot)
    {
        INFO("slot " << slot);
        edit::CommandBus bus;
        const auto& fx = domain::fxSlotOf(bus.project(), slot, 2, 5);
        REQUIRE(domain::selectFxPlugin(bus, slot, 2, 5, "org.example.gain", "Gain", "/p/gain.clap"));
        CHECK(fx.type == model::EffectType::Plugin);
        CHECK(fx.plugin.id == "org.example.gain");
        CHECK(fx.plugin.name == "Gain");
        CHECK(fx.plugin.path == "/p/gain.clap");
        CHECK(fx.plugin.state.empty());
        CHECK(fx.params[5] == 1.0); // MIX 100 % in every slot kind
        if (slot < 2)
        {
            CHECK(domain::fxSlotOf(bus.project(), slot, 1, 5).type == model::EffectType::Off); // per scene
        }
        else
        {
            CHECK(domain::fxSlotOf(bus.project(), slot, 1, 5).type == model::EffectType::Plugin); // project-global
        }
        CHECK_FALSE(domain::selectFxPlugin(bus, slot, 2, 5, "org.example.gain", "Gain", "/p/gain.clap")); // unchanged
        REQUIRE(bus.undo());
        CHECK(fx.type == model::EffectType::Off);
        CHECK(fx.plugin.id.empty());
        REQUIRE(bus.redo());
        CHECK(fx.plugin.id == "org.example.gain");
    }
}

TEST_CASE("domain: a PLUGIN slot keeps its plug-in under another type; the state record is no undo step",
          "[domain][fx][plugin]")
{
    edit::CommandBus bus;
    const auto& fx = domain::fxSlotOf(bus.project(), 0, 0, 3);
    CHECK_FALSE(domain::recordFxPluginState(bus, 0, 0, 3, "sha256:aa")); // not a PLUGIN slot
    REQUIRE(domain::selectFxPlugin(bus, 0, 0, 3, "org.example.gain", "Gain", ""));
    REQUIRE(domain::setFxKnob(bus, 0, 0, 3, 5, 0.25)); // MIX
    REQUIRE(domain::recordFxPluginState(bus, 0, 0, 3, "sha256:aa"));
    CHECK(fx.plugin.state == "sha256:aa");
    CHECK(bus.dirty());
    CHECK_FALSE(domain::recordFxPluginState(bus, 0, 0, 3, "sha256:aa")); // unchanged
    REQUIRE(bus.undo());                                                 // the last undo step is still the MIX turn
    CHECK(fx.params[5] == 1.0);
    CHECK(fx.plugin.state == "sha256:aa");
    REQUIRE(bus.redo());

    // CHORUS, then PLUGIN with the same plug-in again: its state and MIX come back (FX-007).
    REQUIRE(domain::selectFxType(bus, 0, 0, 3, model::EffectType::Chorus));
    CHECK(fx.type == model::EffectType::Chorus);
    CHECK(fx.plugin.id == "org.example.gain");
    REQUIRE(domain::selectFxPlugin(bus, 0, 0, 3, "org.example.gain", "Gain", ""));
    CHECK(fx.plugin.state == "sha256:aa");
    CHECK(fx.params[5] == 0.25);
    // Another plug-in starts from its defaults.
    REQUIRE(domain::selectFxPlugin(bus, 0, 0, 3, "org.example.verb", "Verb", ""));
    CHECK(fx.plugin.state.empty());
    REQUIRE(bus.undo());
    CHECK(fx.plugin.id == "org.example.gain");
    CHECK(fx.plugin.state == "sha256:aa");

    // A preset or state loaded: one undo step back to the old state.
    REQUIRE(domain::setFxPluginState(bus, 0, 0, 3, "sha256:bb"));
    CHECK(fx.plugin.state == "sha256:bb");
    REQUIRE(bus.undo());
    CHECK(fx.plugin.state == "sha256:aa");
    // A bundled preset: its state and its reference in one undo step; both come back on undo, both again on redo.
    REQUIRE(domain::setFxPluginState(bus, 0, 0, 3, "sha256:cc", "plugin:warm", "LOAD PRESET"));
    CHECK(fx.plugin.state == "sha256:cc");
    CHECK(fx.plugin.preset == "plugin:warm");
    CHECK_FALSE(domain::setFxPluginState(bus, 0, 0, 3, "sha256:cc", "plugin:warm")); // names both already
    REQUIRE(domain::recordFxPluginState(bus, 0, 0, 3, "sha256:dd")); // autosave: the preset reference stays
    CHECK(fx.plugin.preset == "plugin:warm");
    REQUIRE(domain::setFxKnob(bus, 0, 0, 3, 5, 0.5));
    REQUIRE(bus.undo()); // undoing a MIX turn keeps the plug-in's state and preset
    CHECK(fx.plugin.state == "sha256:dd");
    CHECK(fx.plugin.preset == "plugin:warm");
    REQUIRE(bus.undo()); // the preset load
    CHECK(fx.plugin.state == "sha256:aa");
    CHECK(fx.plugin.preset.empty());
    REQUIRE(bus.redo()); // what undo took: the preset's state as last recorded, and its reference
    CHECK(fx.plugin.state == "sha256:dd");
    CHECK(fx.plugin.preset == "plugin:warm");
    REQUIRE(domain::setFxPluginState(bus, 0, 0, 3, "sha256:aa")); // a user preset or INIT: no reference
    CHECK(fx.plugin.preset.empty());
    // A new plug-in starts without a preset; the one the slot kept keeps its own.
    REQUIRE(domain::setFxPluginState(bus, 0, 0, 3, "sha256:aa", "plugin:warm"));
    REQUIRE(domain::selectFxPlugin(bus, 0, 0, 3, "org.example.verb", "Verb", ""));
    CHECK(fx.plugin.preset.empty());
    REQUIRE(bus.undo());
    CHECK(fx.plugin.preset == "plugin:warm");

    // NONE: Off.
    REQUIRE(domain::selectFxPlugin(bus, 0, 0, 3, "", "", ""));
    CHECK(fx.type == model::EffectType::Off);
    CHECK_FALSE(domain::setFxPluginState(bus, 0, 0, 3, "sha256:cc")); // not PLUGIN
}

TEST_CASE("domain: the engine's FX slot index of an FX slot", "[domain][fx][plugin]")
{
    CHECK(domain::fxEngineSlot(0, 5) == engine::fxbank::insertSlot(5, 0));
    CHECK(domain::fxEngineSlot(1, 5) == engine::fxbank::insertSlot(5, 1));
    CHECK(domain::fxEngineSlot(2, 9) == engine::fxbank::kSendSlot);
    CHECK(domain::fxEngineSlot(3, 9) == engine::fxbank::kMasterSlot);
    for (int e = 0; e < engine::fxbank::kFxSlots; ++e)
    {
        const auto addr = domain::fxChainAddressOfEngine(e);
        CHECK(domain::fxEngineSlot(addr) == e);
    }
    for (int t = 0; t < base::kTracks; ++t)
        for (int u = 0; u < base::kInsertsPerTrack; ++u)
        {
            const int e = engine::fxbank::insertSlot(t, u);
            int slot = -1, track = -1;
            domain::fxSlotOfEngine(e, slot, track);
            CHECK(domain::fxEngineSlot(slot, track) == e);
        }
    for (int e : {engine::fxbank::kSendSlot, engine::fxbank::kMasterSlot})
    {
        int slot = -1, track = -1;
        domain::fxSlotOfEngine(e, slot, track);
        CHECK(domain::fxEngineSlot(slot, track) == e);
    }
}
