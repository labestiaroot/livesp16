// EffectsPart core target state, live spectrum analyzer (Goertzel) and FX metering.
#include "app/views/track/EffectsInternal.h"

#include "app/EngineHost.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/fx/FxModel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace app::track
{
EffectsPart::EffectsPart(Shared& s) : sh(s), keys(sh), plugins(sh)
{
    plugins.setDeviceContext([this]() -> PluginFx::DeviceContext {
        const int rack = effectiveRack();
        const int track = effectiveTrack();
        domain::ChainAddress addr {};
        if (! resolveDeviceAddress(static_cast<int>(activeScope), activeUnit, rack, track, addr))
            return {};
        return {true, rack, addr};
    });
}

int EffectsPart::pinnedRackState() const noexcept
{
    return sh.ctx.host != nullptr ? sh.ctx.host->state().deviceMatrixRack : -1;
}

void EffectsPart::setPinnedRack(int rack) noexcept
{
    if (sh.ctx.host != nullptr)
        sh.ctx.host->state().deviceMatrixRack = rack;
}

int EffectsPart::effectiveRack() const noexcept
{
    return effectiveMatrixRack();
}

int EffectsPart::effectiveMatrixRack() const noexcept
{
    // PR-R1 (S1-RACK): UiState::deviceMatrixRack is the sole pinned-rack SSOT (no EffectsPart::activeRack shadow).
    const int pinned = pinnedRackState();
    if (pinned >= 0 && pinned < base::kRacks)
        return pinned;
    return std::clamp(sh.scene(), 0, base::kRacks - 1);
}

int EffectsPart::effectiveTrack() const noexcept
{
    return (activeScope == gui::screens::DeviceScope::Track && activeBus >= 0 && activeBus < base::kTracks)
               ? activeBus
               : std::clamp(sh.track(), 0, base::kTracks - 1);
}

int EffectsPart::effectiveBus(gui::screens::DeviceScope scope) const noexcept
{
    switch (scope)
    {
    case gui::screens::DeviceScope::Track: return effectiveTrack();
    case gui::screens::DeviceScope::Scene: return effectiveRack();
    case gui::screens::DeviceScope::SendA: return 0;
    case gui::screens::DeviceScope::SendB: return 1;
    case gui::screens::DeviceScope::Master: return 0;
    }
    return 0;
}

bool EffectsPart::onHomeScreen() const noexcept
{
    return sh.ctx.host != nullptr && sh.ctx.host->current().id == "home";
}

bool EffectsPart::useDeviceTarget() const noexcept
{
    const auto curId = sh.ctx.host != nullptr ? sh.ctx.host->current().id : std::string_view {};
    return curId.empty() || curId == "device.fx" || curId == "device.matrix";
}

bool EffectsPart::useDeviceTarget(gui::screens::DeviceScope scope, int rack, int bus, int unit,
                                  std::string_view caller) noexcept
{
    if (rack < 0 || rack >= base::kRacks || unit < 0)
        return false;
    switch (scope)
    {
    case gui::screens::DeviceScope::Master:
        if (unit >= base::kMasterChainMax)
            return false;
        bus = 0;
        break;
    case gui::screens::DeviceScope::Scene:
        if (bus < 0 || bus >= base::kRacks || unit >= base::kRackChainMax)
            return false;
        rack = bus;
        break;
    case gui::screens::DeviceScope::Track:
        if (bus < 0 || bus >= base::kTracks || unit >= base::kTrackChainMax)
            return false;
        break;
    case gui::screens::DeviceScope::SendA:
        if (unit >= base::kSendChainMax)
            return false;
        bus = 0;
        break;
    case gui::screens::DeviceScope::SendB:
        if (unit >= base::kSendChainMax)
            return false;
        bus = 1;
        break;
    default: return false;
    }
    activeScope = scope;
    setPinnedRack(rack);
    activeBus = (scope == gui::screens::DeviceScope::Track) ? bus : -1;
    activeUnit = unit;
    std::string_view resolvedCaller = caller;
    if (resolvedCaller.empty() && sh.ctx.host != nullptr)
    {
        const auto cur = sh.ctx.host->current().id;
        if (cur == "device.matrix" || cur == "device.fx")
            resolvedCaller = cur;
    }
    if (! resolvedCaller.empty())
        deviceCaller = resolvedCaller;
    if (sh.ctx.host != nullptr && ! deviceCaller.empty())
        sh.ctx.host->state().deviceReturnScreen = deviceCaller;
    return true;
}

void EffectsPart::resetSpectrum() noexcept
{
    spectrumRing.fill(0.0f);
    smoothedSpectrum.fill(0.0f);
    spectrumWrite = 0;
}

void EffectsPart::ensureSpectrumPrepared(double sr) noexcept
{
    if (sr <= 0.0)
        sr = base::kEngineRate;
    if (spectrumSampleRate == sr)
        return;
    spectrumSampleRate = sr;
    for (std::size_t n = 0; n < kSpectrumWindow; ++n)
    {
        const double phase = 2.0 * std::numbers::pi * static_cast<double>(n) / static_cast<double>(kSpectrumWindow);
        hannWindow[n] = static_cast<float>(0.5 * (1.0 - std::cos(phase)));
    }
    const double ratio = static_cast<double>(kSpectrumMaxHz) / static_cast<double>(kSpectrumMinHz);
    for (int b = 0; b < kSpectrumBins; ++b)
    {
        const double t = static_cast<double>(b) / static_cast<double>(kSpectrumBins - 1);
        const double freq = static_cast<double>(kSpectrumMinHz) * std::pow(ratio, t);
        const double omega = 2.0 * std::numbers::pi * freq / sr;
        const double cosW = std::cos(omega);
        goertzelCosW[static_cast<std::size_t>(b)] = static_cast<float>(cosW);
        goertzelCoeff[static_cast<std::size_t>(b)] = static_cast<float>(2.0 * cosW);
    }
}

void EffectsPart::updateSpectrum() noexcept
{
    if (sh.ctx.engine == nullptr)
        return;
    if (lastSpectrumSlot != metered || lastSpectrumRack != meteredRack)
    {
        resetSpectrum();
        lastSpectrumSlot = metered;
        lastSpectrumRack = meteredRack;
    }
    auto& tap = sh.ctx.engine->engine().spectrumTap();
    ensureSpectrumPrepared(sh.ctx.engine->engine().sampleRate());

    engine::fxbank::SpectrumTap::Block blk {};
    bool hasNewBlock = false;
    while (tap.popBlock(blk))
    {
        hasNewBlock = true;
        for (int i = 0; i < base::kBlockFrames; ++i)
        {
            spectrumRing[spectrumWrite] = blk[static_cast<std::size_t>(i)];
            spectrumWrite = (spectrumWrite + 1) & (kSpectrumWindow - 1);
        }
    }

    if (hasNewBlock)
    {
        std::array<float, kSpectrumWindow> windowed {};
        float maxAbs = 0.0f;
        for (std::size_t n = 0; n < kSpectrumWindow; ++n)
        {
            const float s = spectrumRing[(spectrumWrite + n) & (kSpectrumWindow - 1)] * hannWindow[n];
            windowed[n] = s;
            maxAbs = std::max(maxAbs, std::abs(s));
        }
        if (maxAbs > 1e-7f)
        {
            constexpr float kInvScale = 4.0f / static_cast<float>(kSpectrumWindow);
            for (int b = 0; b < kSpectrumBins; ++b)
            {
                const auto bi = static_cast<std::size_t>(b);
                const float coeff = goertzelCoeff[bi];
                float s1 = 0.0f;
                float s2 = 0.0f;
                for (std::size_t n = 0; n < kSpectrumWindow; ++n)
                {
                    const float s0 = windowed[n] + coeff * s1 - s2;
                    s2 = s1;
                    s1 = s0;
                }
                const float magSq = std::max(0.0f, s1 * s1 + s2 * s2 - coeff * s1 * s2);
                const float mag = std::sqrt(magSq) * kInvScale;
                const float prev = smoothedSpectrum[bi];
                smoothedSpectrum[bi] =
                    (mag > prev) ? (prev + kSpectrumAttack * (mag - prev)) : std::max(mag, prev * kSpectrumDecay);
            }
        }
        else
        {
            for (float& v : smoothedSpectrum)
                v *= kSpectrumDecay;
        }
    }
    else
    {
        for (float& v : smoothedSpectrum)
            v *= kSpectrumDecay;
    }

    float maxBin = 0.0f;
    for (float v : smoothedSpectrum)
        maxBin = std::max(maxBin, v);

    if (maxBin <= kSpectrumSilenceEps)
    {
        smoothedSpectrum.fill(0.0f);
        live.spectrum.fill(0.0f);
        live.spectrumValid = false;
        return;
    }

    for (int b = 0; b < kSpectrumBins; ++b)
    {
        const auto bi = static_cast<std::size_t>(b);
        const float v = smoothedSpectrum[bi];
        const float db = (v > 1e-5f) ? (20.0f * std::log10(v)) : kSpectrumFloorDb;
        live.spectrum[bi] = std::clamp((db - kSpectrumFloorDb) / (-kSpectrumFloorDb), 0.0f, 1.0f);
    }
    live.spectrumValid = true;
}

void EffectsPart::toastError(const std::string& err)
{
    if (err.empty())
        return;
    sh.toast(err);
    if (sh.ctx.host != nullptr)
        sh.ctx.host->state().notice.set(err);
}

// fx.meter: a = FxSlot (0..3, when c >= 0) or global logical slot (0..173, when a >= 4 or c < 0),
// b = rack/scene (0..15, <0 = current), c = track (0..15) or <0 to disambiguate globalSlot 0..3 from FxSlot.
// Resolves (rack, logicalSlot) to the 462-slot sparse physical index so Track & Rack FX on non-focused Racks
// as well as Send A (160..163), Send B (164..167), and Master (168..173) meter cleanly.
bool EffectsPart::meter(const gui::UiCommand& c)
{
    if (sh.ctx.engine == nullptr)
        return false;
    if (c.a < 0)
    {
        if (metered >= 0)
            sh.ctx.engine->bridge().control(engine::bridge::ControlId::FxMeteredSlot, -1.0f);
        metered = -1;
        meteredRack = -1;
        lastSpectrumSlot = -1;
        lastSpectrumRack = -1;
        resetSpectrum();
        return true;
    }

    int rack = (c.b >= 0 && c.b < base::kRacks) ? c.b : sh.scene();
    int logical = -1;
    if (c.c >= 0 && c.a <= 3)
    {
        const int slot = c.a;
        const int track = c.c & (base::kTracks - 1);
        logical = slot < 2 ? engine::fxbank::insertSlot(track, slot)
                           : (slot == 2 ? engine::fxbank::kSendASlotBase : engine::fxbank::kMasterSlotBase);
    }
    else if (c.a < engine::fxbank::kFxSlots)
    {
        logical = c.a;
        if (domain::isRackBusFxSlot(logical))
            rack = (logical - engine::fxbank::kRackSlotBase) / engine::fxbank::kRackUnits;
    }
    else
    {
        return false;
    }
    if (logical >= engine::fxbank::kSendASlotBase)
        rack = 0;

    if (logical != metered || rack != meteredRack)
    {
        if (! sh.ctx.engine->bridge().control(engine::bridge::ControlId::FxMeteredSlot,
                                              static_cast<float>(logical), true, rack))
            return false;
    }
    metered = logical;
    meteredRack = rack;
    return true;
}

const gui::screens::FxLiveView* EffectsPart::fillLive()
{
    live = {};
    if (sh.ctx.engine == nullptr || metered < 0)
        return nullptr;
    live.afsActive = sh.project().settings.afs.enabled;
    const auto feed = sh.ctx.engine->feed();
    if (feed.fx.meteredSlot != metered || feed.fx.meteredRack != meteredRack)
    {
        // Drain pre-switch blocks so stale samples from the previous slot never bleed into the new slot.
        engine::fxbank::SpectrumTap::Block discard {};
        auto& tap = sh.ctx.engine->engine().spectrumTap();
        while (tap.popBlock(discard))
        {
        }
        return &live; // the engine has not switched yet
    }
    live.valid = true;
    live.in = {feed.fx.inPeak, feed.fx.inPeak};
    live.out = {feed.fx.outPeak, feed.fx.outPeak};
    live.telemetry = {feed.fx.telemetry[0], feed.fx.telemetry[1]};
    live.triggerMask = feed.fx.triggerFlash;
    updateSpectrum();
    return &live;
}
} // namespace app::track
