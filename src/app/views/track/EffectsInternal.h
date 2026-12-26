// Private internal header for Effects decomposition (EffectsSpectrum, EffectsSlots, EffectsMatrix, EffectsDevice).
#pragma once

#include "app/FxPresetSource.h"
#include "app/views/track/FxKeys.h"
#include "app/views/track/PluginFx.h"
#include "app/views/track/TrackShared.h"
#include "domain/FxEdits.h"
#include "fx/EffectRegistry.h"
#include "gui/popups/FxSelectView.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "model/Project.h"
#include "viewmodel/FeedsView.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace app::track
{
struct EffectsPart
{
    static constexpr int kSlots = 4;
    static constexpr std::size_t kSpectrumWindow = 256;
    static constexpr int kSpectrumBins = gui::screens::FxLiveView::kSpectrumBins;
    static constexpr float kSpectrumMinHz = 40.0f;
    static constexpr float kSpectrumMaxHz = 18000.0f;
    static constexpr float kSpectrumFloorDb = -72.0f;
    static constexpr float kSpectrumDecay = 0.72f;
    static constexpr float kSpectrumAttack = 0.75f;
    static constexpr float kSpectrumSilenceEps = 1e-4f;

    struct DeviceSlotPageCache
    {
        domain::ChainTarget target = domain::ChainTarget::Track;
        int busIndex = -1;
        const fx::EffectDescriptor* desc = nullptr;
        bool sync = false;
    };

    explicit EffectsPart(Shared& s);

    Shared& sh;
    FxKeys keys;
    PluginFx plugins;
    gui::screens::FxSlotsView slots;
    gui::popups::FxSelectView select;
    // SELECT FX lists per slot kind (insert, send, master): NONE first, then fx::listFor's order.
    std::array<std::vector<const fx::EffectDescriptor*>, 3> lists;
    std::array<std::vector<gui::popups::FxChoice>, 3> choices;
    gui::popups::FxSlot busPage = gui::popups::FxSlot::Send;
    int busPageIdx = 0; // 0 = Send A, 1 = Master, 2 = Send B
    gui::screens::FxLiveView live;
    gui::screens::DeviceChainView deviceChain;
    gui::screens::DeviceMatrixView deviceMatrix;
    gui::screens::DeviceSlotView deviceSlot;
    std::array<std::array<gui::FixedText<64>, base::kTrackChainMax>, 5> devicePluginNames{};
    std::array<std::array<DeviceSlotPageCache, base::kTrackChainMax>, 5> deviceSlotPageCache{};
    // PRESETS of the four slots (FxPresetSource; a PLUGIN slot's through the plug-in's source).
    std::array<std::unique_ptr<FxPresetSource>, kSlots> presetSources;
    gui::screens::FxPresetsView presetsView;
    int metered = -1;     // logical slot (0..173) currently metered, -1 = none
    int meteredRack = -1; // rack/scene (0..15) for Track/Rack slots, 0 for global slots, -1 = none
    gui::screens::DeviceScope activeScope = gui::screens::DeviceScope::Track;
    int activeBus = -1; // -1 = follow sh.track() (Track) / effectiveRack() (Scene)
    int activeUnit = 0;
    std::string_view deviceCaller{}; // remembers "device.matrix" vs "device.fx" across fx.select

    std::array<float, kSpectrumWindow> spectrumRing{};
    std::array<float, kSpectrumWindow> hannWindow{};
    std::array<float, kSpectrumBins> goertzelCosW{};
    std::array<float, kSpectrumBins> goertzelCoeff{};
    std::array<float, kSpectrumBins> smoothedSpectrum{};
    std::size_t spectrumWrite = 0;
    double spectrumSampleRate = 0.0;
    int lastSpectrumSlot = -1;
    int lastSpectrumRack = -1;
    viewmodel::FxTelemetrySnapshot telemetrySnapshot{};
    std::uint32_t lastTelemetrySeq = 0;
    std::uint64_t lastTelemetryEpoch = 0;
    int lastTelemetryType = -2;

    // EffectsSpectrum.cpp
    int pinnedRackState() const noexcept;
    void setPinnedRack(int rack) noexcept;
    int effectiveRack() const noexcept;
    int effectiveMatrixRack() const noexcept;
    int effectiveTrack() const noexcept;
    int effectiveBus(gui::screens::DeviceScope scope) const noexcept;
    bool onHomeScreen() const noexcept;
    bool useDeviceTarget() const noexcept;
    bool useDeviceTarget(gui::screens::DeviceScope scope, int rack, int bus, int unit,
                         std::string_view caller = {}) noexcept;
    void resetSpectrum() noexcept;
    void ensureSpectrumPrepared(double sr) noexcept;
    void updateSpectrum() noexcept;
    void toastError(const std::string& err);
    bool meter(const gui::UiCommand& c);
    const gui::screens::FxLiveView* fillLive();
    const viewmodel::FxTelemetrySnapshot* fillTelemetry();

    // EffectsSlots.cpp
    static int kindOf(int slot) noexcept { return slot < 2 ? 0 : slot - 1; }
    static int kindOfTarget(domain::ChainTarget t) noexcept;
    static fx::SlotKind slotKind(int kind) noexcept;
    void buildLists();
    const fx::EffectDescriptor* descriptorOf(const model::EffectSlot& s) const noexcept;
    void fillSlot(gui::screens::FxSlotView& v, int slot, int scene, int track);
    void fillChainSlotView(gui::screens::FxSlotView& v, const domain::ChainAddress& addr, int scene);
    const gui::screens::FxSlotsView* fillSlots();
    const gui::screens::FxPresetsView* fillPresets();
    const gui::popups::FxSelectView* fillSelect();
    bool choose(const gui::UiCommand& c);
    bool setType(const gui::UiCommand& c);
    static bool resolveDeviceAddress(int scopeVal, int unitIndex, int scene, int track,
                                     domain::ChainAddress& out) noexcept;

    // EffectsMatrix.cpp
    void fillDeviceScopeView(gui::screens::DeviceChainScopeView& scopeView, int pluginCacheIdx,
                             domain::ChainTarget target, int busIndex, int capacity, int scene, std::uint32_t& h);
    const gui::screens::DeviceChainView* fillDeviceChain();
    void fillMatrixSlot(gui::screens::DeviceMatrixSlot& dst, const model::EffectSlot& s,
                        std::uint32_t& h) const noexcept;
    const gui::screens::DeviceMatrixView* fillDeviceMatrix() noexcept;
    bool resolveMatrixTarget(int scopeVal, int busOrRack, int unitIndex, int& outRack,
                             domain::ChainAddress& outAddr) const noexcept;
    bool matrixSelect(const gui::UiCommand& c) noexcept;
    bool matrixOpen(const gui::UiCommand& c);
    bool matrixToggleBypass(const gui::UiCommand& c);
    bool matrixMove(const gui::UiCommand& c);
    bool matrixSetRack(const gui::UiCommand& c) noexcept;
    bool matrixSetOutput(const gui::UiCommand& c);

    // EffectsDevice.cpp
    const gui::screens::DeviceSlotView* fillDeviceSlot();
    bool toggleDeviceBypass(const gui::UiCommand& c);
    bool selectDeviceFx(const gui::UiCommand& c);
    bool insertDeviceFx(const gui::UiCommand& c);
    bool setDeviceSidechain(const gui::UiCommand& c);
    bool openDeviceSlot(const gui::UiCommand& c);
    bool openDeviceGlobalSlot(const gui::UiCommand& c);
    bool openResolvedDeviceSlot(int scopeVal, int unitIndex, int rack, int pinnedRack, int track, int pinnedBus);
};
} // namespace app::track
