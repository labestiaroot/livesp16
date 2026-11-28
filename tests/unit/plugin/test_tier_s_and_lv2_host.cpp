// SPEC-ZYN-05 & SPEC-LV2-PIT-05/06/07:
//   - TierSNativeEngines (Acid303, MacroOsc, DrumSynth808909, AirwindowsCoreFx, ElasticStretch,
//   SoundFontProcessorConfig)
//   - Lv2AudioNode real .so dlopen without liblilv, jalv -D defaults, time:Position, state:makePath/mapPath,
//     LV2_Worker off-thread scheduling + 2 ms micro-fade, Sidechain, MidiFxSlot, DspBudgetGovernor
#include "core/util/Realtime.h"
#include "engine/DspBudgetGovernor.h"
#include "engine/dsp/ElasticStretch.h"
#include "engine/fx/airwindows/AirwindowsCoreFx.h"
#include "services/plugin/Lv2HostAdapter.h"
#include "services/plugin/TierSNativeEngines.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <thread>
#include <vector>

using namespace services::plugin;

TEST_CASE("plugin: Tier S native engines render RT-safe and SoundFontProcessorConfig clamps headless constraints",
          "[plugin][zyn05]")
{
    const auto& cat = tierSNativeCatalogue();
    REQUIRE(cat.size() >= 4);

    for (TierSEngineId id : {TierSEngineId::Acid303, TierSEngineId::MacroOsc, TierSEngineId::DrumSynth808909,
                             TierSEngineId::AirwindowsCoreFx})
    {
        auto node = createTierSNativeNode(id, 44100.0);
        REQUIRE(node != nullptr);

        std::array<float, 64> outL{}, outR{};
        const std::size_t violBefore = core::rt::violationCount();
        {
            core::rt::ScopedRealtimeThread rt;
            core::audio::PluginProcessContext ctx{};
            ctx.frames = 64;
            ctx.sampleRate = 44100.0;
            if (id == TierSEngineId::AirwindowsCoreFx)
            {
                outL.fill(0.5f);
                outR.fill(-0.5f);
                node->processEffect(ctx, outL.data(), outR.data());
            }
            else
            {
                node->noteOn(0, 48, 1.0f);
                CHECK(node->process(ctx, outL.data(), outR.data()));
            }
        }
        CHECK(core::rt::violationCount() == violBefore);
    }

    // AirwindowsCoreFx & ElasticStretch direct smoke
    engine::fx::airwindows::AirwindowsCoreFx aw;
    aw.prepare(44100.0);
    std::array<float, 64> awL{}, awR{};
    awL.fill(0.4f);
    awR.fill(0.4f);
    aw.process(awL.data(), awR.data(), 64);
    CHECK(std::isfinite(awL[0]));

    auto stretch = engine::dsp::ElasticStretch::make();
    REQUIRE(stretch != nullptr);
    stretch->prepare(44100.0, 256, 2);
    auto* elastic = dynamic_cast<engine::dsp::ElasticStretch*>(stretch.get());
    REQUIRE(elastic != nullptr);
    CHECK(elastic->transientResets() == 0);

    // SoundFontProcessorConfig clamps preload [16 KiB, 32 KiB], voices [1, 32] & headless safety
    SoundFontProcessorConfig sfCfg;
    sfCfg.preloadSizeBytes = 4096;
    sfCfg.maxVoices = 128;
    const auto clean = sfCfg.sanitized();
    CHECK(clean.preloadSizeBytes == SoundFontProcessorConfig::kMinPreloadBytes);
    CHECK(clean.maxVoices == SoundFontProcessorConfig::kMaxVoicesLimit);
    CHECK(clean.isHeadlessSafe());

    SoundFontProcessorConfig unsafeCfg = clean;
    unsafeCfg.disableAudioDriver = false;
    CHECK_FALSE(unsafeCfg.isHeadlessSafe());

    sfCfg.preloadSizeBytes = 1024u * 1024u;
    sfCfg.maxVoices = 0;
    const auto cleanHi = sfCfg.sanitized();
    CHECK(cleanHi.preloadSizeBytes == SoundFontProcessorConfig::kMaxPreloadBytes);
    CHECK(cleanHi.maxVoices == 1);
}

TEST_CASE("plugin: Lv2AudioNode loads real .so without liblilv, sets jalv-D defaults, runs LV2_Worker & MidiFx",
          "[plugin][pit05][pit06][pit07][zyn02]")
{
    const auto tmpRoot = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("lv2-host-test-" + juce::String(::getpid()));
    tmpRoot.deleteRecursively();
    const auto zynDir = tmpRoot.getChildFile("zyn");
    const auto stateDir = tmpRoot.getChildFile("state");
    zynDir.createDirectory();
    stateDir.createDirectory();

    const std::string soPath =
        juce::File(LV2_FIXTURE_DIR).getChildFile("lv2_test_fixture.so").getFullPathName().toStdString();

    Lv2CreateConfig fxCfg{};
    fxCfg.soPath = soPath;
    fxCfg.bundlePath = LV2_FIXTURE_DIR;
    fxCfg.uri = "urn:host:test:lv2_fx";
    fxCfg.sampleRate = 44100.0;
    fxCfg.effect = true;
    fxCfg.pathResolver =
        ZynthianPathResolver({zynDir.getFullPathName().toStdString(), stateDir.getFullPathName().toStdString(), {}});
    fxCfg.catalogEntry.uri = fxCfg.uri;
    fxCfg.catalogEntry.name = "LV2 Test FX";
    fxCfg.catalogEntry.cpuTier = "S";
    fxCfg.catalogEntry.allowInRack64 = true;
    fxCfg.catalogEntry.hasSidechain = true;
    fxCfg.catalogEntry.controlPorts = {
        {.index = 0, .symbol = "gain", .name = "Gain", .defaultValue = 0.5, .minValue = 0.0, .maxValue = 2.0},
        {.index = 1, .symbol = "workTrig", .name = "Work", .defaultValue = 0.0, .minValue = 0.0, .maxValue = 1.0},
    };
    fxCfg.portLayout.audioInPorts = {2, 3};
    fxCfg.portLayout.audioOutPorts = {4, 5};
    fxCfg.portLayout.sidechainInPorts = {6};
    fxCfg.portLayout.atomInPort = 7;

    std::string err;
    std::unique_ptr<Lv2AudioNode> fx(Lv2AudioNode::create(fxCfg, err));
    REQUIRE(fx != nullptr);
    CHECK(fx->controlValue(0) == Catch::Approx(0.5)); // jalv -D default
    CHECK(fx->supportsSidechain());
    CHECK(fx->hasWorkerInterface());

    const auto feats = fx->advertisedFeatureUris();
    CHECK(feats.size() >= 6);

    // State save & restore via state:makePath / mapPath
    const std::string savedState = fx->saveStateBase64();
    CHECK_FALSE(savedState.empty());
    REQUIRE(fx->setControlValue(0, 1.25));
    REQUIRE(fx->loadStateBase64(savedState));
    CHECK(fx->controlValue(0) == Catch::Approx(0.5));

    // Process block with Sidechain & trigger off-thread LV2_Worker
    // loadStateBase64 armed the 2 ms (88-sample) micro-fade: sample 0 ramps up cleanly from 1/88,
    // and once past 88 samples reaches full steady-state 0.4 * 0.5 + 0.2 * 0.5 = 0.3.
    REQUIRE(fx->setControlValue(1, 1.0));
    std::array<float, 64> l{}, r{}, sc{};
    l.fill(0.4f);
    r.fill(0.4f);
    sc.fill(0.2f);
    core::audio::PluginProcessContext ctx{};
    ctx.frames = 64;
    ctx.sampleRate = 44100.0;
    ctx.bpm = 128.0;
    ctx.playing = true;
    ctx.sidechainL = sc.data();
    fx->processEffect(ctx, l.data(), r.data());
    CHECK(l[0] == Catch::Approx(0.3f / 88.0f).margin(1e-4f));

    l.fill(0.4f);
    r.fill(0.4f);
    fx->processEffect(ctx, l.data(), r.data());
    CHECK(l[63] == Catch::Approx(0.3f).margin(1e-4f));

    // Wait briefly for Core 1 LV2_Worker thread to execute job
    for (int i = 0; i < 50 && fx->workerJobsExecuted() == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK(fx->workerJobsExecuted() >= 1);

    // 2 ms micro-fade check
    fx->requestMicroFade();
    l.fill(1.0f);
    r.fill(1.0f);
    ctx.sidechainL = nullptr;
    fx->processEffect(ctx, l.data(), r.data());
    CHECK(std::fabs(l[0]) < std::fabs(l[63]));

    // MIDI FX transposition test
    Lv2CreateConfig midiCfg{};
    midiCfg.soPath = soPath;
    midiCfg.bundlePath = LV2_FIXTURE_DIR;
    midiCfg.uri = "urn:host:test:lv2_midifx";
    midiCfg.midiEffect = true;
    midiCfg.catalogEntry.uri = midiCfg.uri;
    midiCfg.catalogEntry.name = "LV2 MIDI FX";
    midiCfg.catalogEntry.midiFxCapable = true;
    midiCfg.catalogEntry.controlPorts = {
        {.index = 0, .symbol = "shift", .name = "Shift", .defaultValue = 7.0, .minValue = 0.0, .maxValue = 12.0},
    };
    midiCfg.portLayout.atomInPort = 1;
    midiCfg.portLayout.atomOutPort = 2;

    std::unique_ptr<Lv2AudioNode> mfx(Lv2AudioNode::create(midiCfg, err));
    REQUIRE(mfx != nullptr);
    CHECK(mfx->isMidiEffect());
    core::audio::PluginMidiBuffer mbuf;
    REQUIRE(mbuf.push(0, 0x90u, 60u, 100u));
    mfx->processMidi(ctx, mbuf);
    REQUIRE(mbuf.count == 1);
    CHECK(mbuf.events[0].data1 == 67u);

    // DspBudgetGovernor (Pitfall #7): blocks Tier B/C in Rack64 and throttles > 80% DSP ceiling
    engine::DspBudgetGovernor gov(
        {.dspCeilingPercent = 80.0, .warnPercent = 70.0, .maxGlobalVoices = 48, .maxActivePlugins = 8});
    CHECK(gov.validatePluginInstantiation(engine::PluginCpuTier::B, true, false, false, 10.0, 0) ==
          engine::DspBudgetError::CellMachineExceedsDspBudget);
    CHECK(gov.validatePluginInstantiation(engine::PluginCpuTier::A, false, true, false, 85.0, 2) ==
          engine::DspBudgetError::DspBudgetExceeded);
    const auto snap = gov.evaluate(85.0, 32, 4, 3);
    CHECK(snap.overBudget);
    CHECK(snap.throttleQuality);
    CHECK_FALSE(snap.allowNewVoices);

    tmpRoot.deleteRecursively();
}
