#pragma once

// The Bootstrap split (PR-F4): run() orchestration and teardown in Bootstrap.cpp, the
// audio/MIDI/sync/plugin start-up in BootstrapAudioMidi.cpp, and the GUI/console wiring plus the
// per-frame tick (telemetry, CPU-high rules) in BootstrapUi.cpp.
// This header carries what those modules share.

#include "app/Bootstrap.h"
#include "app/ControllerHost.h"
#include "app/DevConsole.h"
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/ExtAudioHost.h"
#include "app/GuiHost.h"
#include "app/Loop.h"
#include "app/MidiHost.h"
#include "app/PluginHost.h"
#include "app/PowerHost.h"
#include "app/SampleHost.h"
#include "app/SampleVolumes.h"
#include "app/Settings.h"
#include "app/StandbyHandoff.h"
#include "app/StripLive.h"
#include "app/SystemMonitor.h"
#include "app/Telemetry.h"
#include "app/TestTone.h"
#include "app/UtilitySync.h"
#include "audio/bridge/MasterRateConverter.h"
#include "base/Log.h"
#include "base/os/Os.h"
#include "base/os/Process.h"
#include "base/os/Time.h"
#include "base/threads/ThreadMap.h"
#include "domain/SystemSettings.h"
#include "hal/Input.h"
#include "hal/Platform.h"

#include <atomic>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace app::boot
{
// The platform settings are a string table; these read it as text or numbers.
inline std::string get(const hal::PlatformSettings& s, const std::string& key, std::string fallback = {})
{
    const auto it = s.find(key);
    return it == s.end() ? std::move(fallback) : it->second;
}

inline double getNumber(const hal::PlatformSettings& s, const std::string& key, double fallback)
{
    const auto it = s.find(key);
    if (it == s.end())
        return fallback;
    double v = fallback;
    const auto* b = it->second.data();
    const auto r = std::from_chars(b, b + it->second.size(), v);
    return r.ec == std::errc{} ? v : fallback;
}

inline base::LogLevel levelFrom(const std::string& name)
{
    if (name == "debug")
        return base::LogLevel::Debug;
    if (name == "warn")
        return base::LogLevel::Warn;
    if (name == "error")
        return base::LogLevel::Error;
    return base::LogLevel::Info;
}

inline std::string describeMidi(hal::Platform& platform)
{
    std::string out;
    for (const auto& p : platform.midi().list())
        out += p.id + "  " + p.name + (p.input ? "  in" : "") + (p.output ? "  out" : "") + "\n";
    return out.empty() ? std::string("no MIDI ports\n") : out;
}

// The glyph atlases: the "resources" setting, else resources/ next to the program or up to three levels above it (an
// installed tree, a build tree), else the working directory's.
inline std::string atlasDirectory(const hal::PlatformSettings& settings)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (const auto r = get(settings, "resources"); ! r.empty())
        return (fs::path(r) / "atlas").string();
    if (const auto exe = base::os::executablePath(); ! exe.empty())
    {
        auto dir = fs::path(exe).parent_path();
        for (int up = 0; up < 5 && ! dir.empty(); ++up, dir = dir.parent_path())
        {
            for (const char* sub : {"resources/atlas", "share/livesp16/resources/atlas"})
                if (fs::is_directory(dir / sub, ec))
                    return (dir / sub).string();
            if (dir == dir.parent_path())
                break;
        }
    }
    return "resources/atlas";
}

inline bool hasSavedSetting(const std::filesystem::path& file, std::string_view key)
{
    if (file.empty())
        return false;
    std::ifstream in(file);
    std::string line;
    while (std::getline(in, line))
    {
        if (line.size() > key.size() && line.compare(0, key.size(), key) == 0 &&
            (line[key.size()] == ' ' || line[key.size()] == '\t'))
            return true;
    }
    return false;
}
} // namespace app::boot

namespace app
{
// Audio/MIDI/sync/plugin subsystem initialisation (BootstrapAudioMidi.cpp). requestedPeriodFrames
// reports the period the device was asked for (the telemetry fallback without a device).
void bootstrapAudioMidi(hal::Platform& platform,
                        const hal::PlatformSettings& settings,
                        SettingsValues& utility,
                        base::threads::ThreadMap& map,
                        const hal::StoragePaths& paths,
                        const std::filesystem::path& settingsFile,
                        std::unique_ptr<hal::AudioDevice>& audio,
                        hal::AudioFormat& format,
                        std::unique_ptr<TestTone>& testTone,
                        std::unique_ptr<audio::MasterRateConverter>& converter,
                        std::unique_ptr<EngineHost>& engine,
                        SampleHost& samples,
                        std::unique_ptr<Document>& document,
                        std::unique_ptr<edit::CommandBus>& scratchBus,
                        edit::CommandBus*& busPtr,
                        std::unique_ptr<ExtAudioHost>& extAudio,
                        std::unique_ptr<MidiHost>& midi,
                        hal::KeyBindings*& keys,
                        std::uint64_t& keysSaved,
                        std::unique_ptr<PluginHost>& plugins,
                        plugin::clap::DsoRegistry& clapLibraries,
                        int& requestedPeriodFrames);

// The state the GUI bootstrap (BootstrapUi.cpp) and the frame tick (BootstrapFrame.cpp) share:
// every field is a reference to a local of run() (or a value fixed at start-up), so all the
// modules see one copy of it.
struct UiContext
{
    hal::Platform& platform;
    const hal::PlatformSettings& settings;
    SettingsValues& utility;
    base::threads::ThreadMap& map;
    const hal::StoragePaths& paths;
    const std::filesystem::path& settingsFile;

    std::unique_ptr<hal::AudioDevice>& audio;
    std::unique_ptr<EngineHost>& engine;
    SampleHost& samples;
    std::unique_ptr<Document>& document;
    edit::CommandBus*& bus;
    std::unique_ptr<ExtAudioHost>& extAudio;
    std::unique_ptr<MidiHost>& midi;
    ControllerHost& controllers;
    hal::KeyBindings*& keys;
    std::uint64_t& keysSaved;
    std::unique_ptr<PluginHost>& plugins;
    StripLive& strip;
    StandbyHandoff& standby;
    SystemMonitor& systemMonitor;
    PowerHost& power;
    DevConsole& console;
    std::unique_ptr<GuiHost>& gui;
    Loop& loop;
    UtilitySync& utilitySync;
    std::function<base::Result<void>()>& saveForStandby;
    bool guiEnabled;
    double idleFrameHz;
    int requestedPeriodFrames;

    // The crash reporter's screen id.
    std::atomic<const char*>& activeScreenId;
    char (*screenBuf)[64];
    int& screenSlot;
    const char*& prevScreenData;

    // The frame tick's counters and latches.
    double& lastTelemetryMs;
    double& lastLogSyncMs;
    int& prevDspMode;
    std::uint64_t& prevWindowXruns;
    std::uint64_t& prevWindowAuxDrops;
    std::uint64_t& prevWindowCaptureGaps;
    float& lastSampledLoad;
    std::uint64_t& lastSampledXruns;
    bool& audioLostLogged;
    std::uint64_t& prevSyncFailed;
    std::uint64_t& prevRtDropped;
    double& volumesAtMs;
    bool& idleInhibited;
    std::uint64_t& lastLimiterRev;
    bool consoleOn;
    bool& standbyByKey;
    bool& standbyWithoutWrites;
    bool& skippedStandbyWrites;
};

// GUI shell, screens, popups, surface/lamp/controller wiring and the console (BootstrapUi.cpp).
void bootstrapUi(UiContext& ctx);

// The per-frame tick: telemetry, CPU-high alert rules, standby (BootstrapUi.cpp).
void frameTick(UiContext& ctx);
} // namespace app
