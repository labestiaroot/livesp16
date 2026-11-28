// Coverage Gap Closure & Bug Regression Suite for PluginCoordinator:
//   - Unified catalogue compatibility flags (Synth/Drum/Sampler -> trackCompatible, Effect -> effectCompatible,
//     MidiFX -> midiFxCapable)
//   - Tier-S native engines (Acid303, MacroOsc, DrumSynth808909, AirwindowsCoreFx) mounted via PluginCoordinator:
//     readKnobs() real non-empty labels/values, turnKnob()/pushKnob() mutation, loadedName()/loadedVendor()/bypass(),
//     and DspBudgetGovernor rejection of Tier-C / Tier-B-in-Rack64 / over-budget mounts.
#include "core/commands/Command.h"
#include "core/model/ModelOps.h"
#include "engine/DspBudgetGovernor.h"
#include "services/plugin/PluginCoordinator.h"
#include "tests/fakes/FakeEngineBridge.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>

using namespace services::plugin;

TEST_CASE("plugin: PluginCoordinator rebuildCatalogue classifies Synth/Drum/Sampler, Effect and MidiFX accurately",
          "[plugin][coordinator]")
{
    const auto tmpDir = juce::File(APP_ARTIFACT_DIR)
                            .getChildFile("plug-coord-cat-" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tmpDir.deleteRecursively();
    tmpDir.createDirectory();

    const auto catFile = tmpDir.getChildFile("zyn-catalog.json");
    REQUIRE(catFile.replaceWithText(R"({
      "schemaVersion": 1,
      "plugins": [
        {"uri": "urn:cat:synth", "name": "PolySynth", "backend": "lv2", "category": "Synth", "cpuTier": "S", "allowInRack64": true, "midiFxCapable": false},
        {"uri": "urn:cat:drum", "name": "DrumBox", "backend": "lv2", "category": "Drum", "cpuTier": "S", "allowInRack64": true, "midiFxCapable": false},
        {"uri": "urn:cat:sampler", "name": "MiniSampler", "backend": "lv2", "category": "Sampler", "cpuTier": "S", "allowInRack64": true, "midiFxCapable": false},
        {"uri": "urn:cat:reverb", "name": "HallReverb", "backend": "lv2", "category": "Reverb", "cpuTier": "S", "allowInRack64": true, "midiFxCapable": false},
        {"uri": "urn:cat:effect", "name": "TapeDelay", "backend": "lv2", "category": "Effect", "cpuTier": "A", "allowInRack64": false, "midiFxCapable": false},
        {"uri": "urn:cat:midifx", "name": "ArpGen", "backend": "lv2", "category": "MidiFX", "cpuTier": "S", "allowInRack64": true, "midiFxCapable": true}
      ]
    })"));

    fakes::FakeEngineBridge bridge;
    PluginCoordinatorConfig cfg;
    cfg.pluginsDir = tmpDir.getFullPathName().toStdString();
    cfg.sampleRate = 44100.0;
    PluginCoordinator coord(bridge, std::move(cfg));
    REQUIRE(coord.loadZynCatalog(catFile));

    auto findEntry = [&](std::string_view id) -> const UnifiedPluginEntry*
    {
        for (const auto& e : coord.catalogue())
            if (e.id == id)
                return &e;
        return nullptr;
    };

    // LV2 instruments: trackCompatible=true, midiFxCapable=false
    for (const char* uri : {"urn:cat:synth", "urn:cat:drum", "urn:cat:sampler"})
    {
        const auto* e = findEntry(uri);
        REQUIRE(e != nullptr);
        CHECK(e->trackCompatible);
        CHECK_FALSE(e->midiFxCapable);
        CHECK_FALSE(e->effectCompatible);
    }

    // LV2 effects: effectCompatible=true, midiFxCapable=false
    for (const char* uri : {"urn:cat:reverb", "urn:cat:effect"})
    {
        const auto* e = findEntry(uri);
        REQUIRE(e != nullptr);
        CHECK(e->effectCompatible);
        CHECK_FALSE(e->midiFxCapable);
        CHECK_FALSE(e->trackCompatible);
    }

    // LV2 MidiFX: midiFxCapable=true, trackCompatible=false, effectCompatible=false
    {
        const auto* e = findEntry("urn:cat:midifx");
        REQUIRE(e != nullptr);
        CHECK(e->midiFxCapable);
        CHECK_FALSE(e->trackCompatible);
        CHECK_FALSE(e->effectCompatible);
    }

    // Tier-S built-in synths and AirwindowsCoreFx
    for (const char* slug : {"native.acid303", "native.macroosc", "native.drumsynth808909"})
    {
        const auto* e = findEntry(slug);
        REQUIRE(e != nullptr);
        CHECK(e->backend == "tier_s");
        CHECK(e->trackCompatible);
        CHECK_FALSE(e->midiFxCapable);
    }
    {
        const auto* aw = findEntry("native.airwindows");
        REQUIRE(aw != nullptr);
        CHECK(aw->backend == "tier_s");
        CHECK(aw->effectCompatible);
        CHECK_FALSE(aw->midiFxCapable);
    }

    tmpDir.deleteRecursively();
}

TEST_CASE("plugin: PluginCoordinator mounts Tier-S native engines with real knobs, bypass & DspBudgetGovernor guards",
          "[plugin][coordinator][tier_s]")
{
    fakes::FakeEngineBridge bridge;
    double simulatedDspLoad = 20.0;
    PluginCoordinatorConfig cfg;
    cfg.sampleRate = 44100.0;
    cfg.dspCeilingPercent = 80.0;
    cfg.maxActivePlugins = 4;
    cfg.dspLoadPercent = [&simulatedDspLoad]() { return simulatedDspLoad; };

    PluginCoordinator coord(bridge, std::move(cfg));

    // Mount all 3 Tier-S synth/drum engines on tracks 0..2 and verify real knob descriptors, values, turns & pushes
    const std::array<const char*, 3> synthSlugs = {"native.acid303", "native.macroosc", "native.drumsynth808909"};
    for (int t = 0; t < 3; ++t)
    {
        core::model::PluginTrack spec;
        spec.backend = "tier_s";
        spec.cpuTier = "S";
        spec.allowInRack64 = true;
        spec.uri = synthSlugs[static_cast<std::size_t>(t)];
        spec.path = spec.uri;
        spec.pluginId = spec.uri;

        REQUIRE(coord.mount(0, t, spec));
        REQUIRE(coord.mountedNode(0, t) != nullptr);
        CHECK(coord.loadedBackend(0, t) == "tier_s");
        CHECK_FALSE(coord.loadedName(0, t).empty());
        CHECK_FALSE(coord.loadedVendor(0, t).empty());
        CHECK(coord.loadedId(0, t) == synthSlugs[static_cast<std::size_t>(t)]);
        CHECK(coord.pageCount(0, t) >= 1);

        std::array<UnifiedKnobReadout, 6> knobs{};
        char tab[24]{};
        REQUIRE(coord.readKnobs(0, t, knobs, tab));
        CHECK(tab[0] != '\0');
        CHECK(knobs[0].active);
        CHECK(knobs[0].label[0] != '\0');
        CHECK(knobs[0].valueText[0] != '\0');
        CHECK(std::string_view(knobs[0].valueText) != "--");

        const float normBefore = knobs[0].norm;
        const std::string textBefore(knobs[0].valueText);
        REQUIRE(coord.turnKnob(0, t, 0, 5, false));

        std::array<UnifiedKnobReadout, 6> knobsAfter{};
        char tabAfter[24]{};
        REQUIRE(coord.readKnobs(0, t, knobsAfter, tabAfter));
        CHECK(
            (std::fabs(knobsAfter[0].norm - normBefore) > 1e-4f || std::string(knobsAfter[0].valueText) != textBefore));

        // Fine turn and pushKnob execute cleanly
        CHECK(coord.turnKnob(0, t, 0, -2, true));
        CHECK(coord.pushKnob(0, t, 0));

        // Page switching when > 1 page
        if (coord.pageCount(0, t) > 1)
        {
            coord.setPage(0, t, 1);
            CHECK(coord.currentPage(0, t) == 1);
            std::array<UnifiedKnobReadout, 6> p2Knobs{};
            char p2Tab[24]{};
            REQUIRE(coord.readKnobs(0, t, p2Knobs, p2Tab));
            CHECK(p2Knobs[0].active);
            coord.setPage(0, t, 0);
            CHECK(coord.currentPage(0, t) == 0);
        }

        // Bypass toggle round-trip
        CHECK_FALSE(coord.bypass(0, t));
        coord.setBypass(0, t, true);
        CHECK(coord.bypass(0, t));
        coord.setBypass(0, t, false);
        CHECK_FALSE(coord.bypass(0, t));
    }

    // Mount AirwindowsCoreFx on effect slot 0 and verify knobs, loadedName, loadedVendor, turnKnob, pushKnob, bypass
    {
        core::model::PluginTrack fxSpec;
        fxSpec.backend = "tier_s";
        fxSpec.cpuTier = "S";
        fxSpec.allowInRack64 = true;
        fxSpec.uri = "native.airwindows";
        fxSpec.path = "native.airwindows";
        fxSpec.pluginId = "native.airwindows";

        REQUIRE(coord.mountEffect(0, 0, fxSpec));
        REQUIRE(coord.mountedEffectNode(0, 0) != nullptr);
        CHECK(coord.loadedBackend(0, 0, 0) == "tier_s");
        CHECK_FALSE(coord.loadedName(0, 0, 0).empty());
        CHECK_FALSE(coord.loadedVendor(0, 0, 0).empty());

        std::array<UnifiedKnobReadout, 6> fxKnobs{};
        char fxTab[24]{};
        REQUIRE(coord.readKnobs(0, 0, fxKnobs, fxTab, 0));
        CHECK(fxKnobs[0].active);
        CHECK(fxKnobs[0].label[0] != '\0');
        CHECK(fxKnobs[0].valueText[0] != '\0');

        const float fxBefore = fxKnobs[0].norm;
        // Airwindows param 0 (MODE) defaults to 4.0f (max "STRIP"), so turn negative to step down cleanly.
        REQUIRE(coord.turnKnob(0, 0, 0, -2, false, 0));
        std::array<UnifiedKnobReadout, 6> fxAfter{};
        REQUIRE(coord.readKnobs(0, 0, fxAfter, fxTab, 0));
        CHECK(std::fabs(fxAfter[0].norm - fxBefore) > 1e-4f);
        CHECK(coord.pushKnob(0, 0, 0, 0));

        // Also turn continuous param 1 (DRIVE) positive and verify change
        const float driveBefore = fxKnobs[1].norm;
        REQUIRE(coord.turnKnob(0, 0, 1, 4, false, 0));
        REQUIRE(coord.readKnobs(0, 0, fxAfter, fxTab, 0));
        CHECK(std::fabs(fxAfter[1].norm - driveBefore) > 1e-4f);

        coord.setBypass(0, 0, true, 0);
        CHECK(coord.bypass(0, 0, 0));
        coord.setBypass(0, 0, false, 0);
        CHECK_FALSE(coord.bypass(0, 0, 0));
    }

    // Now activePluginCount == 4 (== maxActivePlugins): Tier-A mount rejected by DspBudgetGovernor!
    CHECK(coord.activePluginCount() == 4);
    {
        core::model::PluginTrack extraTierA;
        extraTierA.backend = "tier_s";
        extraTierA.cpuTier = "A";
        extraTierA.uri = "native.acid303";
        CHECK_FALSE(coord.mount(0, 5, extraTierA));
        CHECK(coord.lastBudgetError() == engine::DspBudgetError::DspBudgetExceeded);
    }

    // Unmount 1 slot, then verify Tier-C, Tier-B-in-Rack64, and >80% DSP load are all rejected cleanly
    coord.unmount(0, 2);
    CHECK(coord.activePluginCount() == 3);

    {
        core::model::PluginTrack tierC;
        tierC.backend = "tier_s";
        tierC.cpuTier = "C";
        tierC.uri = "native.acid303";
        CHECK(coord.validateBudget(tierC, false, true) == engine::DspBudgetError::DspBudgetExceeded);
        CHECK_FALSE(coord.mount(0, 4, tierC));
        CHECK(coord.lastBudgetError() == engine::DspBudgetError::DspBudgetExceeded);
    }
    {
        core::model::PluginTrack tierBRack;
        tierBRack.backend = "tier_s";
        tierBRack.cpuTier = "B";
        tierBRack.allowInRack64 = false;
        tierBRack.uri = "native.acid303";
        CHECK(coord.validateBudget(tierBRack, true, false) == engine::DspBudgetError::CellMachineExceedsDspBudget);
        CHECK_FALSE(coord.mount(0, 4, tierBRack, true));
        CHECK(coord.lastBudgetError() == engine::DspBudgetError::CellMachineExceedsDspBudget);
    }
    {
        simulatedDspLoad = 85.0; // > 80% ceiling
        core::model::PluginTrack overBudget;
        overBudget.backend = "tier_s";
        overBudget.cpuTier = "S";
        overBudget.uri = "native.acid303";
        CHECK(coord.validateBudget(overBudget, false, true) == engine::DspBudgetError::DspBudgetExceeded);
        CHECK_FALSE(coord.mount(0, 4, overBudget));
        CHECK(coord.lastBudgetError() == engine::DspBudgetError::DspBudgetExceeded);
    }

    coord.unmountAll();
    CHECK(coord.activePluginCount() == 0);
}

TEST_CASE(
    "plugin: DspBudgetGovernor validatePluginInstantiation enforces Tier C, maxActivePlugins, Tier B warn & happy path",
    "[plugin][governor][mutation]")
{
    engine::DspBudgetGovernor gov(
        {.dspCeilingPercent = 80.0, .warnPercent = 70.0, .maxGlobalVoices = 48, .maxActivePlugins = 8});

    // 1. Tier C is always rejected even at low load and 0 active plugins
    CHECK(gov.validatePluginInstantiation(engine::PluginCpuTier::C, false, false, false, 10.0, 0) ==
          engine::DspBudgetError::DspBudgetExceeded);

    // 2. activePlugins >= config.maxActivePlugins (exact boundary 8 and > 8) rejected for Tier A at low load
    CHECK(gov.validatePluginInstantiation(engine::PluginCpuTier::A, false, false, true, 10.0, 8) ==
          engine::DspBudgetError::DspBudgetExceeded);
    CHECK(gov.validatePluginInstantiation(engine::PluginCpuTier::A, false, false, true, 10.0, 9) ==
          engine::DspBudgetError::DspBudgetExceeded);
    // Boundary below maxActivePlugins (7 < 8) succeeds
    CHECK(gov.validatePluginInstantiation(engine::PluginCpuTier::A, false, false, true, 10.0, 7) ==
          engine::DspBudgetError::Ok);

    // 3. Tier B rejected at exact warnPercent (70.0) and above, allowed below warnPercent (69.9)
    CHECK(gov.validatePluginInstantiation(engine::PluginCpuTier::B, false, false, false, 70.0, 0) ==
          engine::DspBudgetError::DspBudgetExceeded);
    CHECK(gov.validatePluginInstantiation(engine::PluginCpuTier::B, false, false, false, 75.0, 0) ==
          engine::DspBudgetError::DspBudgetExceeded);
    CHECK(gov.validatePluginInstantiation(engine::PluginCpuTier::B, false, false, false, 69.9, 0) ==
          engine::DspBudgetError::Ok);

    // 4. Happy path: Tier A under budget (10.0% load, 0 active plugins, not in rack cell) -> Ok
    CHECK(gov.validatePluginInstantiation(engine::PluginCpuTier::A, false, true, false, 10.0, 0) ==
          engine::DspBudgetError::Ok);

    // 5. Ceiling & non-finite load boundary checks
    CHECK(gov.validatePluginInstantiation(engine::PluginCpuTier::S, false, false, true, 80.0, 0) ==
          engine::DspBudgetError::DspBudgetExceeded);
    CHECK(gov.validatePluginInstantiation(engine::PluginCpuTier::S, false, false, true, 79.9, 0) ==
          engine::DspBudgetError::Ok);
    CHECK(gov.validatePluginInstantiation(engine::PluginCpuTier::S, false, false, true,
                                          std::numeric_limits<double>::quiet_NaN(),
                                          0) == engine::DspBudgetError::DspBudgetExceeded);
    CHECK(gov.validatePluginInstantiation(engine::PluginCpuTier::S, false, false, true,
                                          std::numeric_limits<double>::infinity(),
                                          0) == engine::DspBudgetError::DspBudgetExceeded);
}

TEST_CASE("plugin: RT-03 ClapHostService enforces pluginsDir jail against /tmp/evil.so, ../escape.clap, non-.clap & "
          "symlinks",
          "[plugin][clap][security][rt03]")
{
    const auto tmpRoot = juce::File(APP_ARTIFACT_DIR)
                             .getChildFile("clap-rt03-jail-" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tmpRoot.deleteRecursively();
    const auto jailDir = tmpRoot.getChildFile("plugins");
    const auto outsideDir = tmpRoot.getChildFile("outside");
    REQUIRE(jailDir.createDirectory());
    REQUIRE(outsideDir.createDirectory());

    // Create a non-.clap file inside jailDir, and a real .clap binary outside jailDir + symlink escaping jailDir
    const auto nonClapInside = jailDir.getChildFile("not_a_plugin.so");
    REQUIRE(nonClapInside.replaceWithText("not-clap"));

    const std::filesystem::path fixtureClap = std::filesystem::path(CLAP_FIXTURE_DIR) / "clap_effect_fixture.clap";
    REQUIRE(std::filesystem::exists(fixtureClap));
    const std::filesystem::path outsideClap =
        std::filesystem::path(outsideDir.getFullPathName().toStdString()) / "escape.clap";
    std::filesystem::copy_file(fixtureClap, outsideClap, std::filesystem::copy_options::overwrite_existing);

    const std::filesystem::path symlinkInside =
        std::filesystem::path(jailDir.getFullPathName().toStdString()) / "linked_escape.clap";
    std::error_code ec;
    std::filesystem::create_symlink(outsideClap, symlinkInside, ec);
    REQUIRE(! ec);

    fakes::FakeEngineBridge bridge;
    ClapHostService host(bridge, jailDir.getFullPathName().toStdString(), 44100.0);
    host.rescan();

    // Symlink pointing outside pluginsDir MUST NOT appear in scanned catalogue
    CHECK(host.catalogue().empty());

    // 1. /tmp/evil.so rejected
    {
        core::model::PluginTrack spec;
        spec.backend = "clap";
        spec.path = "/tmp/evil.so";
        spec.pluginId = "org.evil.test";
        CHECK_FALSE(host.mount(0, 0, spec));
        CHECK(host.mounted(0, 0) == nullptr);
    }
    // 2. ../outside/escape.clap traversal rejected
    {
        core::model::PluginTrack spec;
        spec.backend = "clap";
        spec.path = "../outside/escape.clap";
        spec.pluginId = "org.test.gain";
        CHECK_FALSE(host.mount(0, 0, spec));
        CHECK(host.mounted(0, 0) == nullptr);
    }
    // 3. Absolute path outside jail rejected
    {
        core::model::PluginTrack spec;
        spec.backend = "clap";
        spec.path = outsideClap.string();
        spec.pluginId = "org.test.gain";
        CHECK_FALSE(host.mount(0, 0, spec));
        CHECK(host.mounted(0, 0) == nullptr);
    }
    // 4. Non-.clap extension inside jail rejected
    {
        core::model::PluginTrack spec;
        spec.backend = "clap";
        spec.path = "not_a_plugin.so";
        spec.pluginId = "org.evil.nonclap";
        CHECK_FALSE(host.mount(0, 0, spec));
        CHECK(host.mounted(0, 0) == nullptr);
    }
    // 5. Symlink inside jail pointing outside jail rejected
    {
        core::model::PluginTrack spec;
        spec.backend = "clap";
        spec.path = "linked_escape.clap";
        spec.pluginId = "org.test.gain";
        CHECK_FALSE(host.mount(0, 0, spec));
        CHECK(host.mounted(0, 0) == nullptr);
    }

    tmpRoot.deleteRecursively();
}

TEST_CASE(
    "plugin: RT-04 PluginCoordinator syncFromProject, syncChanges & recallPreset enforce Tier C & maxActivePlugins",
    "[plugin][coordinator][security][rt04]")
{
    fakes::FakeEngineBridge bridge;
    PluginCoordinatorConfig cfg;
    cfg.sampleRate = 44100.0;
    cfg.dspCeilingPercent = 80.0;
    cfg.maxActivePlugins = 2;
    PluginCoordinator coord(bridge, std::move(cfg));

    auto makeSpec = [](const char* tier)
    {
        core::model::PluginTrack s;
        s.backend = "tier_s";
        s.cpuTier = tier;
        s.uri = "native.acid303";
        s.path = "native.acid303";
        s.pluginId = "native.acid303";
        return s;
    };

    // 1. syncFromProject rejects Tier-C plugin and refuses to exceed maxActivePlugins (2) for Tier-A plugins
    {
        auto proj = core::model::newDefaultProject();
        // Track 0: Tier C -> MUST NOT mount
        proj->scenes[0].tracks[0].mode = core::model::TrackMode::Plugin;
        proj->scenes[0].tracks[0].plugin = makeSpec("C");
        // Tracks 1..4: 4 Tier-A plugins -> at most 2 (maxActivePlugins) may mount
        for (int t = 1; t <= 4; ++t)
        {
            proj->scenes[0].tracks[static_cast<std::size_t>(t)].mode = core::model::TrackMode::Plugin;
            proj->scenes[0].tracks[static_cast<std::size_t>(t)].plugin = makeSpec("A");
        }

        coord.syncFromProject(*proj);
        CHECK(coord.mountedNode(0, 0) == nullptr);
        CHECK(coord.activePluginCount() == 2);
        CHECK(coord.mountedNode(0, 1) != nullptr);
        CHECK(coord.mountedNode(0, 2) != nullptr);
        CHECK(coord.mountedNode(0, 3) == nullptr);
        CHECK(coord.mountedNode(0, 4) == nullptr);

        // 2. syncChanges rejects Tier-C plugin and refuses to exceed maxActivePlugins via incremental change path
        proj->scenes[0].tracks[5].mode = core::model::TrackMode::Plugin;
        proj->scenes[0].tracks[5].plugin = makeSpec("C");
        proj->scenes[0].tracks[6].mode = core::model::TrackMode::Plugin;
        proj->scenes[0].tracks[6].plugin = makeSpec("A");
        core::ChangeSet changes;
        changes.add("scene[0].track[5].plugin");
        changes.add("scene[0].track[6].plugin");
        coord.syncChanges(changes, *proj);

        CHECK(coord.mountedNode(0, 5) == nullptr);
        CHECK(coord.mountedNode(0, 6) == nullptr);
        CHECK(coord.activePluginCount() == 2);
    }

    // 3. recallPreset rejects Tier-C plugin (even into occupied slot) and rejects Tier-A over maxActivePlugins
    {
        CHECK_FALSE(coord.recallPreset(0, 1, std::nullopt, makeSpec("C")));
        CHECK(coord.lastBudgetError() == engine::DspBudgetError::DspBudgetExceeded);

        // Active count is already 2 (tracks 1 & 2); recalling a Tier-A preset into unoccupied track 7 must fail
        CHECK_FALSE(coord.recallPreset(0, 7, std::nullopt, makeSpec("A")));
        CHECK(coord.lastBudgetError() == engine::DspBudgetError::DspBudgetExceeded);
        CHECK(coord.mountedNode(0, 7) == nullptr);
        CHECK(coord.activePluginCount() == 2);
    }

    coord.unmountAll();
    CHECK(coord.activePluginCount() == 0);
}
