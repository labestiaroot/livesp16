// L3 Wire-to-Glass E2E UI Tests & EffectPanel Use-After-Free Regression (Shell + DrawList + Touch/Encoder Events):
//   - EffectPanel UAF regression when effect_->id == "plugin" with a mounted FX plugin
//   - NestedRackScreen: 16x4 ALL vs 4x4 BANK toggle, Bank A..D switching, Cell Machine modal,
//     ERR_CELL_MACHINE_EXCEEDS_DSP_BUDGET banner, L2 -> L1 Panic Exit
//   - PluginScreen & PluginSlots: empty state, SELECT PLUGIN popup (Tier-S + LV2), mounting real Tier-S Acid303,
//     real macro cards (not "--"), knob turn mutation, presets & sidechain popups
//   - MotionScreen & ScatterScreen: open, touch/encoder interaction, parameter updates & rendered state
//   - MixerScreen + MagneticDragLock: toggle Mutant FaderMatrix (Bar4) & 0.25x Fine-Scrub (|dx| > 40 px)
//   - BrowseScreen: FILTER TYPE = TEXT header tap opens SoftwareKeyboard search dialog
//   - SubPages (TouchCalibrationView) & SystemStatusScreen: calibration flow, ADC out-of-range, xruns > 0,
//     Tab 3 kResetBtn, and PING LOOP tap at {488, 566, 128, 34}.
#include "core/params/ParamRegistry.h"
#include "services/plugin/PluginCoordinator.h"
#include "tests/fakes/FakeEngineBridge.h"
#include "tests/unit/fxui/FxuiTest.h"
#include "ui/screens/diag/SystemStatusAccess.h"
#include "ui/screens/home/TrackInfo.h"
#include "ui/screens/plugin/PluginSlots.h"
#include "ui/screens/rack/NestedRackAccess.h"
#include "ui/screens/sequence/M2Session.h"
#include "ui/screens/utility/UtilityEnv.h"
#include "ui/shell/Shell.h"
#include "ui/widgets/Dialog.h"
#include "ui/widgets/ListPopup.h"
#include "ui/widgets/ListTable.h"
#include "ui/widgets/MagneticDragLock.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace
{
ui::TextMeasure fixedMetrics()
{
    return [](ui::TextStyleId, std::string_view t) { return 8.0f * static_cast<float>(t.size()); };
}

struct E2eShell
{
    std::unique_ptr<ui::Shell> shell;
    ui::DrawList dl;
    double now = 10000.0;

    E2eShell()
    {
        ui::ScreenRegistry::builtin();
        ui::ShellConfig cfg{core::builtinParams(), fixedMetrics()};
        shell = std::make_unique<ui::Shell>(std::move(cfg));
        dl.reserve(8192, 65536);
        settle();
    }

    ui::DrawList& frame(double advanceMs = 100.0)
    {
        now += advanceMs;
        dl.clear();
        shell->frame(dl, now);
        return dl;
    }

    ui::DrawList& settle(int n = 2)
    {
        for (int i = 0; i < n; ++i)
            frame(200.0);
        return dl;
    }

    void send(io::ControlEvent::Kind k, io::Control c, int v = 0)
    {
        shell->dispatch({k, c, static_cast<std::int16_t>(v), io::kSourceVirtual, now});
    }
    void press(io::Control c, int v = 100) { send(io::ControlEvent::Kind::Press, c, v); }
    void release(io::Control c) { send(io::ControlEvent::Kind::Release, c, 0); }
    void tapControl(io::Control c)
    {
        press(c);
        release(c);
    }
    void turn(io::Control c, int d) { send(io::ControlEvent::Kind::Turn, c, d); }

    void touchAt(float cx, float cy, std::int16_t phase)
    {
        io::ControlEvent e{io::ControlEvent::Kind::Touch, io::Control::Screen, phase, io::kSourceVirtual, now};
        e.x = static_cast<std::int16_t>(std::lround(cx / ui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(cy / ui::touch::kToCanvas));
        shell->dispatch(e);
    }

    void tap(float cx, float cy)
    {
        touchAt(cx, cy, ui::touch::kDown);
        touchAt(cx, cy, ui::touch::kUp);
    }

    bool drewText(std::string_view exact) const
    {
        for (const auto& c : dl.commands())
            if (c.op == ui::DrawCmd::Op::Text && dl.textOf(c) == exact)
                return true;
        return false;
    }

    bool drewTextContains(std::string_view sub) const
    {
        for (const auto& c : dl.commands())
            if (c.op == ui::DrawCmd::Op::Text && dl.textOf(c).find(sub) != std::string_view::npos)
                return true;
        return false;
    }
};

// Real PluginAccess bridge backed by services::plugin::PluginCoordinator for Wire-to-Glass PluginScreen tests.
class CoordinatorPluginAccess final : public ui::plugin::PluginAccess
{
public:
    explicit CoordinatorPluginAccess(services::plugin::PluginCoordinator& coord) : coord_(coord) {}

    std::vector<ui::plugin::PluginEntry> catalogue() const override
    {
        std::vector<ui::plugin::PluginEntry> out;
        for (const auto& e : coord_.catalogue())
        {
            ui::plugin::PluginEntry pe;
            pe.id = e.id;
            pe.name = e.name;
            pe.vendor = e.vendor;
            pe.path = e.path;
            pe.backend = e.backend;
            pe.cpuTier = e.cpuTier;
            pe.allowInRack64 = e.allowInRack64;
            pe.hasCustomScreen = e.hasCustomScreen;
            pe.trackCompatible = e.trackCompatible;
            pe.effectCompatible = e.effectCompatible;
            pe.midiFxCapable = e.midiFxCapable;
            pe.hasSidechain = e.hasSidechain;
            out.push_back(std::move(pe));
        }
        return out;
    }
    void rescan() override { coord_.rescan(); }

    bool hasLoaded(int scene, int track) const noexcept override
    {
        return coord_.mountedNode(scene - 1, track - 1) != nullptr;
    }
    std::string loadedName(int scene, int track) const noexcept override
    {
        return coord_.loadedName(scene - 1, track - 1);
    }
    std::string loadedVendor(int scene, int track) const noexcept override
    {
        return coord_.loadedVendor(scene - 1, track - 1);
    }
    std::string loadedId(int scene, int track) const noexcept override { return coord_.loadedId(scene - 1, track - 1); }
    std::string loadedPath(int scene, int track) const noexcept override
    {
        return coord_.loadedPath(scene - 1, track - 1);
    }
    std::string loadedBackend(int scene, int track) const noexcept override
    {
        return coord_.loadedBackend(scene - 1, track - 1);
    }
    std::string loadedCpuTier(int scene, int track) const noexcept override
    {
        const auto& s = coord_.mountedSpec(scene - 1, track - 1);
        return s.cpuTier.empty() ? "S" : s.cpuTier;
    }

    bool selectPlugin(int scene, int track, std::string_view path, std::string_view pluginId) override
    {
        core::model::PluginTrack spec;
        spec.path = std::string(path);
        spec.uri = std::string(pluginId);
        spec.pluginId = std::string(pluginId);
        for (const auto& e : coord_.catalogue())
            if (e.id == pluginId)
            {
                spec.backend = e.backend;
                spec.cpuTier = e.cpuTier;
                spec.allowInRack64 = e.allowInRack64;
                spec.name = e.name;
                break;
            }
        const bool ok = coord_.mount(scene - 1, track - 1, spec);
        if (ok)
            coord_.bumpChanges();
        return ok;
    }

    ui::plugin::EffectPluginView effectPlugin(ui::fx::Slot, int, int) const override { return effectView_; }
    void setEffectView(ui::plugin::EffectPluginView v) { effectView_ = std::move(v); }

    void clearPlugin(int scene, int track) override
    {
        coord_.unmount(scene - 1, track - 1);
        coord_.bumpChanges();
    }
    bool bypass(int scene, int track) const noexcept override { return coord_.bypass(scene - 1, track - 1); }
    void setBypass(int scene, int track, bool on) override
    {
        coord_.setBypass(scene - 1, track - 1, on);
        coord_.bumpChanges();
    }
    std::vector<ui::plugin::PluginPresetEntry> presets(int, int, std::optional<ui::fx::Slot>) const override
    {
        return {{"init", "Init Patch", false}};
    }
    std::string_view currentPreset(int, int, std::optional<ui::fx::Slot>) const noexcept override { return preset_; }
    bool loadPreset(int, int, const ui::plugin::PluginPresetEntry& p, std::optional<ui::fx::Slot>) override
    {
        preset_ = p.key;
        coord_.bumpChanges();
        return true;
    }
    bool readKnobs(int scene, int track, ui::plugin::PluginKnobBank& out,
                   std::optional<ui::fx::Slot> = {}) const noexcept override
    {
        std::array<services::plugin::UnifiedKnobReadout, 6> raw{};
        char tab[24]{};
        if (! coord_.readKnobs(scene - 1, track - 1, raw, tab))
            return false;
        out.tab.set(tab);
        for (int i = 0; i < 6; ++i)
        {
            auto& dst = out.columns[static_cast<std::size_t>(i)];
            const auto& src = raw[static_cast<std::size_t>(i)];
            dst.active = src.active;
            dst.stepped = src.stepped;
            dst.bipolar = src.bipolar;
            dst.paramId = src.paramId;
            dst.norm = src.norm;
            dst.label.set(src.label);
            dst.valueText.set(src.valueText);
        }
        return true;
    }
    bool turnKnob(int scene, int track, int col0, int detents, bool fine, std::optional<ui::fx::Slot>) noexcept override
    {
        const bool ok = coord_.turnKnob(scene - 1, track - 1, col0, detents, fine);
        if (ok)
            coord_.bumpChanges();
        return ok;
    }
    bool pushKnob(int scene, int track, int col0, std::optional<ui::fx::Slot>) noexcept override
    {
        const bool ok = coord_.pushKnob(scene - 1, track - 1, col0);
        if (ok)
            coord_.bumpChanges();
        return ok;
    }
    int pageCount(int scene, int track, std::optional<ui::fx::Slot>) const noexcept override
    {
        return coord_.pageCount(scene - 1, track - 1);
    }
    int currentPage(int scene, int track, std::optional<ui::fx::Slot>) const noexcept override
    {
        return coord_.currentPage(scene - 1, track - 1);
    }
    void setPage(int scene, int track, int page, std::optional<ui::fx::Slot>) noexcept override
    {
        coord_.setPage(scene - 1, track - 1, page);
        coord_.bumpChanges();
    }
    bool hasCustomScreen(int, int, std::optional<ui::fx::Slot>) const noexcept override { return false; }
    ui::plugin::PluginScreenFrame screenRender(int, int, std::uint32_t, std::optional<ui::fx::Slot>) noexcept override
    {
        return {};
    }
    bool screenTouch(int, int, int, int, int, std::optional<ui::fx::Slot>) noexcept override { return false; }
    bool screenSelectorTurn(int, int, int, std::optional<ui::fx::Slot>) noexcept override { return false; }
    bool screenSelectorPush(int, int, std::optional<ui::fx::Slot>) noexcept override { return false; }
    std::uint32_t changes() const noexcept override { return coord_.changes(); }
    engine::DspBudgetError lastBudgetError() const noexcept override { return coord_.lastBudgetError(); }

private:
    services::plugin::PluginCoordinator& coord_;
    ui::plugin::EffectPluginView effectView_{};
    std::string preset_{"init"};
};
} // namespace

TEST_CASE("ui.l3: EffectPanel renders mounted FX plugin name cleanly without use-after-free", "[ui][fxui][regression]")
{
    fakes::FakeEngineBridge bridge;
    services::plugin::PluginCoordinator coord(bridge, {.sampleRate = 44100.0});
    CoordinatorPluginAccess access(coord);
    access.setEffectView({"native.airwindows", "native.airwindows", "Airwindows Core FX", true});
    ui::plugin::ScopedPluginEnvironment scopedPlugin({&access});

    ui::fx::LocalFxSlots slots;
    slots.selectEffect(ui::fx::Slot::Fx1, 1, 1, "plugin");
    ui::fx::FxEnvironment fxEnv;
    fxEnv.slots = &slots;
    ui::fx::ScopedFxEnvironment scopedFx(fxEnv);

    E2eShell app;
    REQUIRE(app.shell->open("track.fx1"));
    app.settle();

    // Verify DrawList contains the exact real plugin name cleanly (UAF fix keeps loadedNameStorage alive)
    CHECK(app.drewText("Airwindows Core FX"));
    CHECK_FALSE(app.drewText("PLUGIN UNAVAILABLE"));

    // Verify unloaded plugin state draws "PLUGIN UNAVAILABLE"
    access.setEffectView({"native.airwindows", "native.airwindows", "Missing FX", false});
    app.frame();
    CHECK(app.drewText("Missing FX"));
    CHECK(app.drewText("PLUGIN UNAVAILABLE"));
}

TEST_CASE(
    "ui.l3: NestedRackScreen supports 16x4/4x4 toggle, Bank A-D, Cell Machine modal, DSP error banner & Panic Exit",
    "[ui][rack][l3]")
{
    ui::m2::Session::instance().reset();
    ui::rack::environment() = {};

    E2eShell app;
    REQUIRE(app.shell->open("track.nestedRack"));
    app.settle();

    // Default sealed mode (devMode == false) exposes user-facing Drum Rack labels and hides diagnostic text
    REQUIRE_FALSE(app.shell->state().devMode);
    CHECK(app.drewText("DRUM RACK"));
    CHECK(app.drewText("EXIT RACK"));
    CHECK(app.drewTextContains("VOICES"));
    CHECK(app.drewText("PAD ENGINE"));
    CHECK_FALSE(app.drewTextContains("PANIC EXIT -> L1"));
    CHECK_FALSE(app.drewTextContains("LED: AMBER [BANK A]"));
    CHECK_FALSE(app.drewTextContains("ERR_CELL_MACHINE_EXCEEDS_DSP_BUDGET"));

    // Opt-in Dev Mode unlocks full L2 RACK diagnostics & badges
    app.shell->state().devMode = true;
    app.frame();

    const auto* vs = ui::rack::nestedRackViewState(app.shell->body());
    REQUIRE(vs != nullptr);
    CHECK(vs->panorama16x4);
    CHECK(vs->bank == 0);
    CHECK(app.drewText("VIEW: 16x4 ALL"));
    CHECK(app.drewText("HOME > TRACK > L2 RACK"));
    CHECK(app.drewText("LED: AMBER [BANK A]"));
    CHECK(app.drewText("CELL MACHINE"));
    CHECK(app.drewText("PANIC EXIT -> L1"));

    // Toggle 16x4 ALL -> 4x4 BANK view (kViewToggleRect {492, 212, 144, 44})
    app.tap(560.0f, 234.0f);
    app.frame();
    vs = ui::rack::nestedRackViewState(app.shell->body());
    REQUIRE(vs != nullptr);
    CHECK_FALSE(vs->panorama16x4);
    CHECK(app.drewText("VIEW: 4x4 BANK"));

    // Toggle back to 16x4 ALL
    app.tap(560.0f, 234.0f);
    app.frame();
    CHECK(ui::rack::nestedRackViewState(app.shell->body())->panorama16x4);

    // Switch Banks A -> B -> C -> D via bank buttons (bankButtonRect: x = 24 + b*116, y = 212, w = 108, h = 44)
    app.tap(24.0f + 1.0f * 116.0f + 50.0f, 234.0f); // Bank B
    app.frame();
    CHECK(ui::rack::nestedRackViewState(app.shell->body())->bank == 1);
    CHECK(app.drewText("LED: CYAN [BANK B]"));

    app.tap(24.0f + 2.0f * 116.0f + 50.0f, 234.0f); // Bank C
    app.frame();
    CHECK(ui::rack::nestedRackViewState(app.shell->body())->bank == 2);
    CHECK(app.drewText("LED: MAGENTA [BANK C]"));

    app.tap(24.0f + 3.0f * 116.0f + 50.0f, 234.0f); // Bank D
    app.frame();
    CHECK(ui::rack::nestedRackViewState(app.shell->body())->bank == 3);
    CHECK(app.drewText("LED: EMERALD [BANK D]"));

    // Open Cell Machine modal via kMachineBtnRect {644, 212, 172, 44}
    app.tap(720.0f, 234.0f);
    app.frame();
    REQUIRE(app.shell->topPopup() != nullptr);
    CHECK(app.drewText("CELL MACHINE"));

    // Choose WarpedStem (#3, index 3) -> deterministic ERR_CELL_MACHINE_EXCEEDS_DSP_BUDGET banner
    app.turn(io::Control::Selector, 3);
    app.tapControl(io::Control::SelectorPush);
    app.frame();
    CHECK(app.shell->topPopup() == nullptr);
    CHECK(ui::rack::nestedRackViewState(app.shell->body())->lastError ==
          engine::DspBudgetError::CellMachineExceedsDspBudget);
    CHECK(app.drewTextContains("ERR_CELL_MACHINE_EXCEEDS_DSP_BUDGET"));

    // Dismiss error banner (kErrorDismissRect {1120, 260, 136, 44})
    app.tap(1180.0f, 282.0f);
    app.frame();
    CHECK(ui::rack::nestedRackViewState(app.shell->body())->lastError == engine::DspBudgetError::Ok);

    // L2 -> L1 Panic Exit (kPanicExitRect {1080, 158, 176, 44})
    app.tap(1160.0f, 180.0f);
    app.frame();
    CHECK(app.shell->router().current().id == "home");
}

TEST_CASE("ui.l3: PluginScreen & PluginSlots render empty state, mount Tier-S Acid303 with real knobs & popups",
          "[ui][plugin][l3]")
{
    const auto tmpDir = juce::File(APP_ARTIFACT_DIR)
                            .getChildFile("ui-plugin-e2e-" + juce::String(juce::Random::getSystemRandom().nextInt()));
    tmpDir.deleteRecursively();
    tmpDir.createDirectory();
    const auto catFile = tmpDir.getChildFile("zyn-catalog.json");
    REQUIRE(catFile.replaceWithText(R"({
      "schemaVersion": 1,
      "plugins": [
        {"uri": "urn:lv2:dexed", "name": "Dexed FM", "backend": "lv2", "category": "Synth", "cpuTier": "S", "allowInRack64": true}
      ]
    })"));

    fakes::FakeEngineBridge bridge;
    services::plugin::PluginCoordinator coord(
        bridge, {.pluginsDir = tmpDir.getFullPathName().toStdString(), .sampleRate = 44100.0});
    REQUIRE(coord.loadZynCatalog(catFile));
    CoordinatorPluginAccess access(coord);
    ui::plugin::ScopedPluginEnvironment scopedPlugin({&access});

    E2eShell app;
    REQUIRE(app.shell->open("track.plugin"));
    app.settle();

    // 1. Default sealed mode (includeUninstalledCatalog == false, devMode == false):
    //    tapping SELECT PLUGIN opens SELECT INSTRUMENT popup listing Acid 303 Bass and hiding uninstalled Dexed FM /
    //    TIER S
    CHECK_FALSE(access.hasLoaded(1, 1));
    REQUIRE_FALSE(app.shell->state().devMode);
    app.tap(480.0f, 424.0f);
    app.frame();
    REQUIRE(app.shell->topPopup() != nullptr);
    CHECK(app.drewTextContains("SELECT INSTRUMENT"));
    CHECK(app.drewTextContains("Acid 303 Bass"));
    CHECK_FALSE(app.drewTextContains("Dexed FM"));
    CHECK_FALSE(app.drewTextContains("TIER S"));

    // 2. Mount Tier-S Acid303 via the ListPopup selection
    auto* popup = dynamic_cast<ui::ListPopup*>(app.shell->topPopup());
    REQUIRE(popup != nullptr);
    // Find the item corresponding to Acid 303 Bass by turning selector until focused or choosing directly
    const auto& cat = access.catalogue();
    int acidItemIdx = -1;
    int visibleIdx = 1; // 0 is NONE
    for (const auto& e : cat)
    {
        if (! e.trackCompatible)
            continue;
        if (e.id == "native.acid303")
        {
            acidItemIdx = visibleIdx;
            break;
        }
        ++visibleIdx;
    }
    REQUIRE(acidItemIdx > 0);
    app.turn(io::Control::Selector, acidItemIdx);
    app.tapControl(io::Control::SelectorPush);
    app.settle();
    CHECK(app.shell->topPopup() == nullptr);
    REQUIRE(access.hasLoaded(1, 1));
    CHECK(access.loadedId(1, 1) == "native.acid303");

    // 3. Macro cards show REAL Acid303 parameter labels and values (NOT "--") and hide TIER S badge in sealed mode
    CHECK(app.drewText("Acid 303 Bass"));
    CHECK(app.drewText("WAVE"));
    CHECK(app.drewText("CUTOFF"));
    CHECK(app.drewText("RESO"));
    CHECK(app.drewText("SAW")); // real formatted value for WAVE
    CHECK_FALSE(app.drewText("TIER S"));

    // 4. Turn Knob 2 (CUTOFF) and verify value updates cleanly in both coordinator and DrawList
    ui::plugin::PluginKnobBank beforeBank{};
    REQUIRE(access.readKnobs(1, 1, beforeBank));
    const float cutoffBefore = beforeBank.columns[1].norm;
    app.turn(io::Control::Knob2, 6);
    app.frame();
    ui::plugin::PluginKnobBank afterBank{};
    REQUIRE(access.readKnobs(1, 1, afterBank));
    CHECK(std::fabs(afterBank.columns[1].norm - cutoffBefore) > 1e-4f);
    CHECK(app.drewText(afterBank.columns[1].valueText.view()));

    // 5. Open PRESETS popup (kBtnPresets {954, 164, 100, 48})
    app.tap(1000.0f, 188.0f);
    app.frame();
    REQUIRE(app.shell->topPopup() != nullptr);
    CHECK(app.drewText("PRESETS"));
    app.tapControl(io::Control::Back);
    app.frame();
    CHECK(app.shell->topPopup() == nullptr);

    // 6. Open SIDECHAIN popup (kBtnSidechain {806, 164, 68, 48})
    app.tap(840.0f, 188.0f);
    app.frame();
    REQUIRE(app.shell->topPopup() != nullptr);
    CHECK(app.drewTextContains("SIDECHAIN"));
    app.tapControl(io::Control::Back);
    app.frame();

    // 6b. Enabling devMode reveals TIER S badge on mounted PluginScreen; includeUninstalledCatalog=true exposes Dexed
    // FM
    app.shell->state().devMode = true;
    app.frame();
    CHECK(app.drewText("TIER S"));
    {
        services::plugin::PluginCoordinator devCoord(bridge, {.pluginsDir = tmpDir.getFullPathName().toStdString(),
                                                              .sampleRate = 44100.0,
                                                              .includeUninstalledCatalog = true});
        REQUIRE(devCoord.loadZynCatalog(catFile));
        CoordinatorPluginAccess devAccess(devCoord);
        ui::plugin::ScopedPluginEnvironment devScoped({&devAccess});

        E2eShell devApp;
        devApp.shell->state().devMode = true;
        REQUIRE(devApp.shell->open("track.plugin"));
        devApp.settle();
        devApp.tap(480.0f, 424.0f);
        devApp.frame();
        REQUIRE(devApp.shell->topPopup() != nullptr);
        CHECK(devApp.drewTextContains("SELECT PLUGIN"));
        CHECK(devApp.drewTextContains("Acid 303 Bass"));
        CHECK(devApp.drewTextContains("Dexed FM"));
    }

    // 7. Exercise LocalPluginAccess directly (PluginSlots.cpp coverage)
    ui::plugin::LocalPluginAccess local;
    local.setCatalogue({{.id = "loc.synth", .name = "LocalSynth", .backend = "tier_s", .cpuTier = "S"}});
    REQUIRE(local.selectPlugin(1, 1, "loc.synth", "loc.synth"));
    CHECK(local.hasLoaded(1, 1));
    CHECK(local.loadedName(1, 1) == "LocalSynth");
    ui::plugin::PluginKnobBank localBank{};
    CHECK(local.readKnobs(1, 1, localBank));
    CHECK(local.turnKnob(1, 1, 0, 2, false));
    CHECK(local.pushKnob(1, 1, 0));
    local.setSidechainSource(1, 1, 3);
    CHECK(local.sidechainSource(1, 1) == 3);
    local.setBypass(1, 1, true);
    CHECK(local.bypass(1, 1));
    local.clearPlugin(1, 1);
    CHECK_FALSE(local.hasLoaded(1, 1));

    tmpDir.deleteRecursively();
}

TEST_CASE("ui.l3: MotionScreen and ScatterScreen handle touch/encoder interaction and update state", "[ui][l3]")
{
    ui::m2::Session::instance().reset();
    E2eShell app;

    // 1. MotionScreen ("track.motion")
    REQUIRE(app.shell->open("track.motion"));
    app.settle();
    CHECK(app.drewText("8x MOTION"));
    CHECK(app.drewText("MOTION RECORD: OFF"));

    // Tap MOTION RECORD toggle (kRecToggle {1056, 152, 208, 44})
    app.tap(1160.0f, 174.0f);
    app.frame();
    CHECK(ui::m1::trackFlag(*app.shell, "track.motionRec", 1));
    CHECK(app.drewText("MOTION RECORD: ON"));

    // Tap ADD PARAMETER button (buttonRect(0) = {16, 560, 300, 48}) -> opens parameter picker
    app.tap(160.0f, 584.0f);
    app.frame();
    CHECK(app.shell->topPopup() != nullptr);
    app.tapControl(io::Control::Back);
    app.frame();

    // 2. ScatterScreen ("scatter")
    REQUIRE(app.shell->open("scatter"));
    app.settle();
    CHECK(app.drewTextContains("READY"));

    // Press Pad 3 -> engages Scatter pad 3; turn Selector -> changes pattern; toggle HOLD
    app.press(io::pad(3));
    app.frame();
    CHECK(app.drewTextContains("ENGAGED PAD 03"));
    app.release(io::pad(3));
    app.frame();
    CHECK(app.drewTextContains("READY"));

    // Tap HOLD button (kBtnHold {568, 160, 136, 52}), then press & release Pad 5 -> stays engaged!
    app.tap(636.0f, 186.0f);
    app.press(io::pad(5));
    app.release(io::pad(5));
    app.frame();
    CHECK(app.drewTextContains("ENGAGED PAD 05"));

    // Tap OFF / PANIC button (kBtnPanic {1096, 160, 152, 52}) -> disengages
    app.tap(1172.0f, 186.0f);
    app.frame();
    CHECK(app.drewTextContains("READY"));
}

TEST_CASE("ui.l3: MixerScreen toggles Mutant FaderMatrix (Bar4) and engages 0.25x Fine-Scrub when |dx| > 40px",
          "[ui][mixer][l3]")
{
    E2eShell app;
    REQUIRE(app.shell->open("mixer"));
    app.settle();
    CHECK(app.drewText("MATRIX"));

    // Toggle Mutant FaderMatrix via Bar4
    app.tapControl(io::Control::Bar4);
    app.frame();
    CHECK(app.drewText("STRIPS"));

    // Track 1 initial volume = 100 -> start vertical drag on Track 1 matrix lane
    // matrixLaneRect(1): x = ChannelStrip::kX0 (168), y = 208, w = ChannelStrip::kW (56), h = 268
    ui::m1::setTrackParam(*app.shell, "track.volume", 1, 64.0f);
    const float laneCenterX = 196.0f;
    const float laneMidY = 340.0f;

    // Coarse drag 40 lpx up without lateral drift
    app.touchAt(laneCenterX, laneMidY, ui::touch::kDown);
    app.touchAt(laneCenterX, laneMidY - 40.0f, ui::touch::kDrag);
    app.frame();
    const float coarseVol = ui::m1::trackParam(*app.shell, "track.volume", 1, 64.0f);
    app.touchAt(laneCenterX, laneMidY - 40.0f, ui::touch::kUp);
    CHECK(coarseVol > 64.0f);
    const float coarseDelta = coarseVol - 64.0f;

    // Fine-Scrub drag: lateral drift |dx| = 96 lpx (60 px physical > 40 px threshold!) engages 0.25x Fine-Scrub
    ui::m1::setTrackParam(*app.shell, "track.volume", 1, 64.0f);
    app.touchAt(laneCenterX, laneMidY, ui::touch::kDown);
    app.touchAt(laneCenterX + 96.0f, laneMidY, ui::touch::kDrag); // engage fine-scrub horizontally
    app.touchAt(laneCenterX + 96.0f, laneMidY - 40.0f, ui::touch::kDrag);
    app.frame();
    const float fineVol = ui::m1::trackParam(*app.shell, "track.volume", 1, 64.0f);
    CHECK((app.drewTextContains("FINE") || app.drewTextContains("0.25x")));
    app.touchAt(laneCenterX + 96.0f, laneMidY - 40.0f, ui::touch::kUp);
    const float fineDelta = fineVol - 64.0f;
    CHECK(fineDelta > 0.0f);
    CHECK(fineDelta < coarseDelta * 0.5f); // ~0.25x of coarse delta!
}

TEST_CASE("ui.l3: BrowseScreen FILTER TYPE = TEXT opens SoftwareKeyboard search dialog on header tap",
          "[ui][browse][l3]")
{
    E2eShell app;
    REQUIRE(app.shell->open("track.browse"));
    app.settle();

    // Set FILTER TYPE = TEXT (1.0f) for track 1
    ui::m1::setTrackParam(*app.shell, "browse.filterType", 1, 1.0f);
    app.frame();
    CHECK(app.drewText("TEXT (TAP TO SEARCH)"));

    // Tap the 48 lpx header band of ListTable::kPanel {224, 152, 1040, 48}
    app.tap(ui::ListTable::kPanel.x + 120.0f, ui::ListTable::kPanel.y + 24.0f);
    app.frame();

    REQUIRE(app.shell->topPopup() != nullptr);
    auto* dlg = dynamic_cast<ui::Dialog*>(app.shell->topPopup());
    REQUIRE(dlg != nullptr);
    CHECK(app.drewTextContains("SEARCH"));

    app.tapControl(io::Control::Back);
    app.frame();
    CHECK(app.shell->topPopup() == nullptr);
}

TEST_CASE(
    "ui.l3: TouchCalibrationView and SystemStatusScreen exercise calibration, ADC alerts, xruns, reset & PING LOOP",
    "[ui][diag][utility][l3]")
{
    // --- Part A: TouchCalibrationView ("utility.touchCalibration") ---
    ui::utility::utilityEnv() = {};
    int calAppliedCount = 0;
    ui::utility::utilityEnv().applyTouchCalibration =
        [&](const std::array<ui::utility::TouchCalPoint, 4>&, std::string& msg)
    {
        ++calAppliedCount;
        msg = "Calibration saved";
        return true;
    };

    E2eShell app;
    REQUIRE(app.shell->open("utility.touchCalibration"));
    app.settle();
    CHECK(app.drewText("TOUCH CALIBRATION"));
    CHECK(app.drewTextContains("TAP TARGET 1 OF 4"));

    // 1. Narrow spread rejected cleanly when SAVE is tapped
    for (int i = 0; i < 4; ++i)
        app.tap(600.0f, 350.0f);
    app.frame();
    CHECK(app.drewText("CALIBRATION CAPTURED"));
    app.tap(776.0f, 488.0f); // kSaveBtn {656, 464, 240, 48}
    app.frame();
    CHECK(calAppliedCount == 0);
    CHECK(app.drewTextContains("Spread too narrow"));

    // 2. Valid 4-corner capture -> RETRY resets -> re-capture -> SAVE applies and navigates back
    const std::array<std::pair<float, float>, 4> corners{
        {{128.0f, 256.0f}, {1152.0f, 256.0f}, {1152.0f, 552.0f}, {128.0f, 552.0f}}};
    for (auto [x, y] : corners)
        app.tap(x, y);
    app.frame();
    CHECK(app.drewText("CALIBRATION CAPTURED"));

    app.tap(504.0f, 488.0f); // kRetryBtn {384, 464, 240, 48}
    app.frame();
    CHECK(app.drewTextContains("TAP TARGET 1 OF 4"));

    for (auto [x, y] : corners)
        app.tap(x, y);
    app.frame();
    app.tap(776.0f, 488.0f); // kSaveBtn
    app.frame();
    CHECK(calAppliedCount == 1);
    ui::utility::utilityEnv() = {};

    // --- Part B: SystemStatusScreen ("utility.status") ---
    ui::diag::resetInputTelemetry();
    ui::diag::SystemStatusSnapshot mockSnap;
    mockSnap.audioXruns = 3;
    mockSnap.audioPeriods = 1000;
    mockSnap.audioDevice = "hw:test";
    mockSnap.sampleRate = 44100;
    mockSnap.periodFrames = 64;
    mockSnap.padAdcRaw.fill(200);
    mockSnap.padAdcRaw[0] = 650; // > 504 high-hit out-of-valid-window
    mockSnap.padAdcRaw[1] = 20;  // < 48 below valid window
    mockSnap.panelRunning = true;
    mockSnap.panelBadCrc = 2;

    bool sweepActiveSeen = false;
    ui::diag::systemStatusEnv() = {};
    ui::diag::systemStatusEnv().snapshot = [&mockSnap]() { return mockSnap; };
    ui::diag::systemStatusEnv().setLedSweep = [&sweepActiveSeen](bool en, std::string& info)
    {
        sweepActiveSeen = en;
        info = en ? "SWEEP ON" : "SWEEP OFF";
        return true;
    };

    REQUIRE(app.shell->open("utility.status"));
    app.settle();

    // Tab 1: xruns > 0 rendered in alert state + PING LOOP button tap at {488, 566, 128, 34}
    CHECK(app.drewTextContains("3  (periods 1000)"));
    CHECK(app.drewText("PING LOOP"));
    const auto* afsPing = core::builtinParams().find("afs.ping");
    REQUIRE(afsPing != nullptr);
    const float pingBefore = app.shell->values().get(*afsPing, 0);
    app.tap(488.0f + 64.0f, 566.0f + 17.0f); // exact center of kAfsPingBtn {488, 566, 128, 34}
    app.frame();
    const float pingAfter = app.shell->values().get(*afsPing, 0);
    CHECK(pingAfter != pingBefore);

    // Tab 2: PAD, TOUCH & HAL -> ADC values out of valid 48..504 range rendered cleanly
    app.tapControl(io::Control::Bar2);
    app.frame();
    CHECK(app.drewText("16 PADS RAW ADC"));
    CHECK(app.drewText("650"));
    CHECK(app.drewText("20"));
    CHECK(app.drewText("CRC 2  |  DROP 0"));

    // Tab 3: LED & ENCODER -> turn Knob 1, verify non-zero delta, tap kResetBtn {1052, 544, 192, 48}, toggle sweep
    app.tapControl(io::Control::Bar3);
    app.frame();
    app.turn(io::Control::Knob1, 5);
    app.frame();
    CHECK(app.drewText("+5"));
    CHECK(app.drewText("TOT +5"));

    // Tap kResetBtn {1052, 544, 192, 48}
    app.tap(1052.0f + 96.0f, 544.0f + 24.0f);
    app.frame();
    CHECK(app.drewText("WAITING FOR INPUT"));
    CHECK(app.drewText("TOT +0"));

    // Tap kSweepBtn {768, 544, 272, 48}
    app.tap(768.0f + 136.0f, 544.0f + 24.0f);
    app.frame();
    CHECK(sweepActiveSeen);
    CHECK(app.drewText("STOP LED SWEEP"));

    // Cleanup global env before teardown
    app.tap(768.0f + 136.0f, 544.0f + 24.0f);
    app.frame();
    CHECK_FALSE(sweepActiveSeen);
    ui::diag::systemStatusEnv() = {};
}

TEST_CASE("ui.l3: AfsProcessorScreen hides POLARITY, RED-01 and INVERT 180° in sealed mode and shows them in devMode",
          "[ui][afs][l3]")
{
    E2eShell app;
    REQUIRE(app.shell->open("mixer.afs"));
    app.settle();

    REQUIRE_FALSE(app.shell->state().devMode);
    CHECK(app.drewText("PROCESSOR"));
    CHECK_FALSE(app.drewTextContains("POLARITY"));
    CHECK_FALSE(app.drewTextContains("RED-01"));
    CHECK_FALSE(app.drewTextContains("INVERT 180\xC2\xB0"));

    app.shell->state().devMode = true;
    app.frame();
    CHECK(app.drewText("POLARITY"));
    CHECK(app.drewTextContains("RED-01"));
    CHECK(app.drewText("INVERT 180\xC2\xB0"));
}
