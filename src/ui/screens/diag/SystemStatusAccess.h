// Access contract for the System Status & Service Test Mode diagnostic screen (`utility.status`).
// Connects SystemStatusScreen (ui/screens/diag/) to Document/PluginCoordinator/ProDjLink and App/Platform
// telemetry without violating module DAG rules (tools/check-deps.py: ui/** never includes platform/**).
// Message thread only.
#pragma once

#include "io/controllers/ControlSurface.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace ui::diag
{
struct SystemStatusSnapshot
{
    // System & CPU / LoadMeter / Memory / Thermal
    float systemCpuPercent = -1.0f; // -1 = unavailable / awaiting baseline
    double engineLoadPercent = 0.0;
    double engineAvgCycles = 0.0;
    double engineP95Cycles = 0.0;
    double engineMaxCycles = 0.0;
    std::uint64_t engineBlocks = 0;
    std::uint64_t engineOverruns = 0;
    long rssKb = -1;
    long peakRssKb = -1;
    long memTotalKb = -1;
    long memAvailKb = -1;
    float thermalC = -1000.0f;
    long cpuFreqKhz = -1;

    // Audio & AFS Loop
    std::string audioDevice{};
    unsigned sampleRate = 0;
    unsigned periodFrames = 0;
    std::uint64_t audioPeriods = 0;
    std::uint64_t audioXruns = 0;
    bool audioRealtime = false;
    std::int64_t afsLoopFrames = -1; // -1 = no physical send/return loop
    std::uint64_t afsLoopDrops = 0;
    bool afsLoopLive = false;
    float afsSendPeak = 0.0f;
    float afsReturnPeak = 0.0f;

    // Plugins (CLAP + LV2 + Tier S) & NestedRack64
    int activeClapPlugins = 0;
    int activeLv2Plugins = 0;
    int activeTierSPlugins = 0;
    int totalCataloguePlugins = 0;
    int rackActiveVoices = 0;
    std::uint64_t rackActiveCellMask = 0;

    // Network: Pro DJ Link (LS_L_250_1) & Ableton Link
    bool proDjLinkRunning = false;
    bool ethUp = false;
    bool autoIp = false;
    std::size_t proDjPeers = 0;
    double proDjMasterBpm = 0.0;
    bool abletonLinkActive = false;
    int abletonLinkPeers = 0;
    std::string netInterface{};
    std::string netIp{};
    std::string netMac{};

    // HAL: 16 Pads raw ADC, Touch RX[0x2c..0x2f], Pots, TouchStrip, PanelStats, H-05 RAM Shadow
    bool halAvailable = false;
    std::array<int, 16> padAdcRaw{-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    int touchRawX = -1;
    int touchRawY = -1;
    bool touchPressed = false;
    float potMaster = -1.0f;
    float potDrive = -1.0f;
    float potHpf = -1.0f;
    float stripPos = -1.0f;
    bool stripTouched = false;
    long panelFrames = 0;
    long panelBadCrc = 0;
    long panelDropped = 0;
    bool panelRunning = false;
    int gpio134LmtShadow = -1; // LMT_xOFF/ON (GPIO5_IO06) [RAM SHADOW RO]
    int gpio133SelShadow = -1; // SEL_xDSF/THRU (GPIO5_IO05) [RAM SHADOW RO]
};

struct InputTelemetry
{
    std::uint64_t seq = 0;
    std::uint64_t eventCount = 0;
    std::array<int, 6> encoderLastDelta{};
    std::array<long, 6> encoderTotal{};
    int selectorLastDelta = 0;
    long selectorTotal = 0;
    bool hasLast = false;
    io::Control lastControl = io::Control::Count;
    io::ControlEvent::Kind lastKind = io::ControlEvent::Kind::Press;
    std::int16_t lastValue = 0;
    std::uint8_t lastSource = 0;
};

struct SystemStatusEnv
{
    std::function<SystemStatusSnapshot()> snapshot{};
    std::function<void(SystemStatusSnapshot&)> platformOverlay{};
    std::function<bool(bool enabled, std::string& info)> setLedSweep{};
};

inline SystemStatusEnv& systemStatusEnv() noexcept
{
    static SystemStatusEnv env;
    return env;
}

inline InputTelemetry& inputTelemetry() noexcept
{
    static InputTelemetry state;
    return state;
}

inline void recordInputTelemetry(const io::ControlEvent& e) noexcept
{
    auto& st = inputTelemetry();
    ++st.seq;
    ++st.eventCount;
    if (e.kind == io::ControlEvent::Kind::Turn)
    {
        if (io::isKnob(e.control))
        {
            const int idx = io::indexOf(e.control) - 1;
            if (idx >= 0 && idx < 6)
            {
                st.encoderLastDelta[static_cast<std::size_t>(idx)] = e.value;
                st.encoderTotal[static_cast<std::size_t>(idx)] += e.value;
            }
        }
        else if (e.control == io::Control::Selector)
        {
            st.selectorLastDelta = e.value;
            st.selectorTotal += e.value;
        }
    }
    if (e.control != io::Control::Screen)
    {
        st.hasLast = true;
        st.lastControl = e.control;
        st.lastKind = e.kind;
        st.lastValue = e.value;
        st.lastSource = e.source;
    }
}

inline void resetInputTelemetry() noexcept
{
    auto& st = inputTelemetry();
    const auto seq = st.seq;
    st = {};
    st.seq = seq + 1;
}
} // namespace ui::diag
