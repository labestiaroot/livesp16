// The model and its reflection table.
#include "model/Reflect.h"

#include <catch_amalgamated.hpp>

#include <set>
#include <string>

TEST_CASE("model: the reflection table covers every struct with unique, stable tags", "[model]")
{
    STATIC_REQUIRE(model::reflectionComplete<model::Project>());
    STATIC_REQUIRE(model::reflectionComplete<model::ProjectSettings>());
    STATIC_REQUIRE(model::fieldCount<model::ProjectSettings>() == 16);
    STATIC_REQUIRE(model::reflectionComplete<model::Scene>());
    STATIC_REQUIRE(model::fieldCount<model::Scene>() == 14);
    STATIC_REQUIRE(model::reflectionComplete<model::RackBus>());
    STATIC_REQUIRE(model::fieldCount<model::RackBus>() == 11);
    STATIC_REQUIRE(model::reflectionComplete<model::Track>());
    STATIC_REQUIRE(model::fieldCount<model::Track>() == 29);
    STATIC_REQUIRE(model::reflectionComplete<model::EffectSlot>());
    STATIC_REQUIRE(model::fieldCount<model::EffectSlot>() == 11);
    STATIC_REQUIRE(model::reflectionComplete<model::SidechainSource>());
    STATIC_REQUIRE(model::fieldCount<model::SidechainSource>() == 3);
    std::set<std::string_view> names;
    model::forEachField<model::Track>([&](const auto& f) { names.insert(f.name); });
    CHECK(names.size() == 29);
    CHECK(names.contains("insertFx"));
    CHECK(names.contains("extraInsertFx"));
    CHECK(names.contains("rackBus"));
    std::set<std::string_view> sceneNames;
    model::forEachField<model::Scene>([&](const auto& f) { sceneNames.insert(f.name); });
    CHECK(sceneNames.size() == 14);
    CHECK(sceneNames.contains("rackBuses"));
    CHECK(sceneNames.contains("scenePattern"));
    CHECK(sceneNames.contains("trackPatterns"));
    CHECK(sceneNames.contains("extraSendFx"));
    CHECK(sceneNames.contains("extraMasterFx"));
    std::set<std::string_view> settingsNames;
    model::forEachField<model::ProjectSettings>([&](const auto& f) { settingsNames.insert(f.name); });
    CHECK(settingsNames.size() == 16);
    CHECK(settingsNames.contains("patternScope"));
    std::set<std::string_view> rackBusNames;
    model::forEachField<model::RackBus>([&](const auto& f) { rackBusNames.insert(f.name); });
    CHECK(rackBusNames.size() == 11);
    CHECK(rackBusNames.contains("launchQuantize"));
    CHECK(rackBusNames.contains("deviceChain"));
    CHECK(model::structName<model::Scene>() == "Scene");
    CHECK(model::structName<model::RackBus>() == "RackBus");
    CHECK(model::structName<model::SidechainSource>() == "SidechainSource");
}

TEST_CASE("model: a new project has the manual's defaults", "[model]")
{
    const auto p = model::newProject();
    CHECK(p->settings.tempo == 120.0);
    CHECK(p->scenes[0].tracks[0].type == model::TrackType::Sample);
    CHECK(p->scenes[0].tracks[0].midi.notes[0] == 60);
    CHECK(p->scenes[0].tracks[0].midi.cc1[0].cc == 7);
    CHECK(p->scenes[0].tracks[0].midi.cc2[5].cc == 76);
    CHECK(p->scenes[0].tracks[0].midi.program == 0); // no OFF (plan §9.5)
    CHECK(p->scenes[15].patterns[15].length == 16);
    CHECK(p->scenes[3].patterns[2].cells[15][63].empty());
    CHECK(p->midi.output.channels[15] == 16);
    CHECK_FALSE(p->scenes[0].bpm.has_value());
}

TEST_CASE("model: step locks stay sorted and unique", "[model]")
{
    model::Pattern p;
    p.setLock({3, 1, model::LockSlot::Pitch, 1.0, {}});
    p.setLock({0, 5, model::LockSlot::MidiNote, 64.0, {}});
    p.setLock({3, 1, model::LockSlot::Volume, 90.0, model::LockChange::Glide});
    p.setLock({3, 1, model::LockSlot::Pitch, -2.0, {}}); // replaces
    REQUIRE(p.locks.size() == 3);
    CHECK(p.locks[0].slot == model::LockSlot::MidiNote);
    CHECK(p.locks[1].slot == model::LockSlot::Volume);
    REQUIRE(p.lock(3, 1, model::LockSlot::Pitch) != nullptr);
    CHECK(p.lock(3, 1, model::LockSlot::Pitch)->value == -2.0);
    CHECK(p.lock(3, 2, model::LockSlot::Pitch) == nullptr);
    CHECK(p.clearLock(0, 5, model::LockSlot::MidiNote));
    CHECK_FALSE(p.clearLock(0, 5, model::LockSlot::MidiNote));
    CHECK(p.locks.size() == 2);
}
