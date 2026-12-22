// The model and its reflection table.
#include "model/LfoLaw.h"
#include "model/Reflect.h"

#include <catch_amalgamated.hpp>

#include <set>
#include <string>

TEST_CASE("model: the reflection table covers every struct with unique, stable tags", "[model]")
{
    STATIC_REQUIRE(model::reflectionComplete<model::Project>());
    STATIC_REQUIRE(model::fieldCount<model::Project>() == 16);
    STATIC_REQUIRE(model::reflectionComplete<model::ProjectSettings>());
    STATIC_REQUIRE(model::fieldCount<model::ProjectSettings>() == 19);
    STATIC_REQUIRE(model::reflectionComplete<model::AfsSettings>());
    STATIC_REQUIRE(model::fieldCount<model::AfsSettings>() == 6);
    STATIC_REQUIRE(model::reflectionComplete<model::Scene>());
    STATIC_REQUIRE(model::fieldCount<model::Scene>() == 8);
    STATIC_REQUIRE(model::reflectionComplete<model::RackBus>());
    STATIC_REQUIRE(model::fieldCount<model::RackBus>() == 14);
    STATIC_REQUIRE(model::reflectionComplete<model::Section>());
    STATIC_REQUIRE(model::fieldCount<model::Section>() == 5);
    STATIC_REQUIRE(model::reflectionComplete<model::Track>());
    STATIC_REQUIRE(model::fieldCount<model::Track>() == 28);
    STATIC_REQUIRE(model::reflectionComplete<model::EffectSlot>());
    STATIC_REQUIRE(model::fieldCount<model::EffectSlot>() == 11);
    STATIC_REQUIRE(model::reflectionComplete<model::SidechainSource>());
    STATIC_REQUIRE(model::fieldCount<model::SidechainSource>() == 4);
    STATIC_REQUIRE(model::reflectionComplete<model::Send>());
    STATIC_REQUIRE(model::fieldCount<model::Send>() == 5);
    std::set<std::string_view> names;
    model::forEachField<model::Track>([&](const auto& f) { names.insert(f.name); });
    CHECK(names.size() == 28);
    CHECK(names.contains("insertFx"));
    CHECK(names.contains("extraInsertFx"));
    CHECK_FALSE(names.contains("rackBus"));
    std::set<std::string_view> sceneNames;
    model::forEachField<model::Scene>([&](const auto& f) { sceneNames.insert(f.name); });
    CHECK(sceneNames.size() == 8);
    CHECK(sceneNames.contains("bus"));
    CHECK(sceneNames.contains("scenePattern"));
    CHECK(sceneNames.contains("trackPatterns"));
    CHECK_FALSE(sceneNames.contains("rackBuses"));
    std::set<std::string_view> projectNames;
    model::forEachField<model::Project>([&](const auto& f) { projectNames.insert(f.name); });
    CHECK(projectNames.size() == 16);
    CHECK(projectNames.contains("sendFx"));
    CHECK(projectNames.contains("sendBFx"));
    CHECK(projectNames.contains("masterFx"));
    CHECK(projectNames.contains("extraSendFx"));
    CHECK(projectNames.contains("extraSendBFx"));
    CHECK(projectNames.contains("extraMasterFx"));
    CHECK(projectNames.contains("routing"));
    std::set<std::string_view> settingsNames;
    model::forEachField<model::ProjectSettings>([&](const auto& f) { settingsNames.insert(f.name); });
    CHECK(settingsNames.size() == 19);
    CHECK(settingsNames.contains("patternScope"));
    CHECK(settingsNames.contains("sendBReturnVolume"));
    CHECK(settingsNames.contains("sendAOutput"));
    CHECK(settingsNames.contains("sendBOutput"));
    std::set<std::string_view> sendNames;
    model::forEachField<model::Send>([&](const auto& f) { sendNames.insert(f.name); });
    CHECK(sendNames.size() == 5);
    CHECK(sendNames.contains("amountB"));
    CHECK(sendNames.contains("preFader"));
    CHECK(sendNames.contains("preFaderB"));
    std::set<std::string_view> sidechainNames;
    model::forEachField<model::SidechainSource>([&](const auto& f) { sidechainNames.insert(f.name); });
    CHECK(sidechainNames.size() == 4);
    CHECK(sidechainNames.contains("rack"));
    std::set<std::string_view> rackBusNames;
    model::forEachField<model::RackBus>([&](const auto& f) { rackBusNames.insert(f.name); });
    CHECK(rackBusNames.size() == 14);
    CHECK(rackBusNames.contains("launchQuantize"));
    CHECK(rackBusNames.contains("deviceChain"));
    CHECK(rackBusNames.contains("launchMode"));
    CHECK(rackBusNames.contains("sendAPreFader"));
    CHECK(rackBusNames.contains("sendBPreFader"));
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

TEST_CASE("model.lfo: syncDivisionKnob clamps out-of-range indices and round-trips both tables", "[model][lfo]")
{
    using model::lfo::divisions;
    using model::lfo::syncDivisionIndex;
    using model::lfo::syncDivisionKnob;
    using model::lfo::SyncTable;

    static_assert(syncDivisionKnob(0, SyncTable::Steps) == 0.0f);
    static_assert(syncDivisionKnob(-1, SyncTable::Steps) == 0.0f);
    static_assert(syncDivisionKnob(999, SyncTable::Musical) <= model::lfo::kKnobMax);

    for (const auto table : {SyncTable::Steps, SyncTable::Musical})
    {
        const int n = static_cast<int>(divisions(table).size());
        REQUIRE(n > 0);
        CHECK(syncDivisionKnob(-10, table) == 0.0f);
        CHECK(syncDivisionKnob(0, table) == 0.0f);
        CHECK(syncDivisionKnob(n, table) == syncDivisionKnob(n - 1, table));
        CHECK(syncDivisionKnob(1000, table) == syncDivisionKnob(n - 1, table));
        for (int i = 0; i < n; ++i)
        {
            const float knob = syncDivisionKnob(i, table);
            CHECK(knob >= 0.0f);
            CHECK(knob <= model::lfo::kKnobMax);
            CHECK(syncDivisionIndex(knob, table) == i);
        }
    }
}
