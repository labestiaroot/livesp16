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
#include "app/SystemMonitor.h"
#include "app/SampleVolumes.h"
#include "app/Settings.h"
#include "app/StandbyHandoff.h"
#include "app/StripLive.h"
#include "app/Telemetry.h"
#include "app/TestTone.h"
#include "app/UtilitySync.h"
#include "audio/bridge/MasterRateConverter.h"
#include "base/Log.h"
#include "base/os/Cpu.h"
#include "base/os/Os.h"
#include "base/os/Process.h"
#include "base/os/Signals.h"
#include "base/os/Thread.h"
#include "base/os/Time.h"
#include "base/simd/F32x4.h"
#include "base/threads/Spawn.h"
#include "domain/SystemSettings.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

namespace app
{
namespace
{
std::string get(const hal::PlatformSettings& s, const std::string& key, std::string fallback = {})
{
    const auto it = s.find(key);
    return it == s.end() ? std::move(fallback) : it->second;
}

double getNumber(const hal::PlatformSettings& s, const std::string& key, double fallback)
{
    const auto it = s.find(key);
    if (it == s.end())
        return fallback;
    double v = fallback;
    const auto* b = it->second.data();
    const auto r = std::from_chars(b, b + it->second.size(), v);
    return r.ec == std::errc{} ? v : fallback;
}

base::LogLevel levelFrom(const std::string& name)
{
    if (name == "debug")
        return base::LogLevel::Debug;
    if (name == "warn")
        return base::LogLevel::Warn;
    if (name == "error")
        return base::LogLevel::Error;
    return base::LogLevel::Info;
}

void listAudio(hal::Platform& platform)
{
    for (const auto& d : platform.audio().list())
    {
        std::printf("%-32s %s\n", d.id.c_str(), d.name.c_str());
        for (const auto& l : d.layouts)
            std::printf("    %8.0f Hz  in %2d  out %2d\n", l.rate, l.inputChannels, l.outputChannels);
    }
}

std::string describeMidi(hal::Platform& platform)
{
    std::string out;
    for (const auto& p : platform.midi().list())
        out += p.id + "  " + p.name + (p.input ? "  in" : "") + (p.output ? "  out" : "") + "\n";
    return out.empty() ? std::string("no MIDI ports\n") : out;
}

const char* defaultAudioDevice(const hal::Platform& platform)
{
    return platform.id() == "headless" ? "null" : "default";
}

// The glyph atlases: the "resources" setting, else resources/ next to the program or up to three levels above it (an
// installed tree, a build tree), else the working directory's.
std::string atlasDirectory(const hal::PlatformSettings& settings)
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

bool hasSavedSetting(const std::filesystem::path& file, std::string_view key)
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
} // namespace

int run(hal::PlatformSettings settings)
{
    if (settings.contains("help"))
    {
        std::fputs(usage(), stdout);
        return 0;
    }
    // LIVESP16_<KEY> variables (the boot menu's prefix for the app's id when it started us), under the command line.
    {
        const auto appId = base::os::environment("BOOTMENU_APP_ID");
        const auto prefix = environmentPrefix(appId && ! appId->empty() ? *appId : "livesp16");
        mergeEnvironment(base::os::environmentWithPrefix(prefix), prefix, settings);
    }
    if (const auto config = get(settings, "config"); ! config.empty())
        if (auto r = mergeConfigFile(config, settings); ! r)
        {
            std::fprintf(stderr, "livesp16: %s: %s\n", r.error().message.c_str(), config.c_str());
            return 2;
        }

    // Before any thread exists: termination signals become a pollable handle for the UI loop.
    base::os::TerminationRequests termination;
    auto& log = base::Log::instance();
    log.setLevel(levelFrom(get(settings, "log_level", "info")));
    static const char* crashContext = "start-up";
    base::os::installCrashReporter(2, &crashContext);

    auto created = hal::createPlatform(settings);
    if (! created)
    {
        APP_LOG_ERROR("app", "%s (%s)", created.error().message.c_str(), created.error().detail.c_str());
        return 1;
    }
    auto& platform = *created.value();
    const auto paths = platform.storage().paths();
    const bool documentEnabled = get(settings, "document", "1") != "0";
    const std::string logFileSetting = settings.contains("log_file")
                                           ? get(settings, "log_file")
                                           : ((! paths.logs.empty() && documentEnabled) ? std::string("1")
                                                                                        : std::string("0"));
    std::string primaryLogPath;
    if (logFileSetting != "0" && ! logFileSetting.empty())
    {
        primaryLogPath = (logFileSetting == "1") ? (paths.logs + "/livesp16.log") : logFileSetting;
        if (const auto parent = std::filesystem::path(primaryLogPath).parent_path(); ! parent.empty())
        {
            std::error_code ec;
            std::filesystem::create_directories(parent, ec);
        }
        if (! log.openFile(primaryLogPath))
            APP_LOG_WARN("app", "could not open log file: %s", primaryLogPath.c_str());
    }
    const auto bootStick = base::os::environment("BOOTMENU_STICK");
    const bool mirrorWanted = bootStick && ! bootStick->empty() && get(settings, "log_mirror", "1") != "0" &&
                              logFileSetting != "0";
    std::string mirrorLogPath;
    if (mirrorWanted)
    {
        mirrorLogPath = *bootStick + "/livesp16.log";
        if (! log.openMirrorFile(mirrorLogPath))
            APP_LOG_WARN("app", "could not open mirror log: %s", mirrorLogPath.c_str());
    }

    static std::atomic<const char*> activeScreenId {"none"};
    static char screenBuf[2][64] {};
    static int screenSlot = 0;
    static const char* prevScreenData = nullptr;
    activeScreenId.store("none", std::memory_order_release);
    prevScreenData = nullptr;

    std::string primaryCrashPath = ! paths.logs.empty() ? (paths.logs + "/livesp16-crash.log") : std::string{};
    std::string mirrorCrashPath =
        (bootStick && ! bootStick->empty() && get(settings, "log_mirror", "1") != "0")
            ? (*bootStick + "/livesp16-crash.log")
            : std::string{};
    base::os::CrashReporterConfig cfg;
    cfg.stderrFd = 2;
    cfg.version = APP_VERSION;
    cfg.phase = &crashContext;
    cfg.screen = &activeScreenId;
    cfg.primaryLogFd = log.primaryFdAtomic();
    cfg.mirrorLogFd = log.mirrorFdAtomic();
    cfg.primaryCrashPath = primaryCrashPath.empty() ? nullptr : primaryCrashPath.c_str();
    cfg.mirrorCrashPath = mirrorCrashPath.empty() ? nullptr : mirrorCrashPath.c_str();
    cfg.dumpRecent = [](int fd) noexcept { base::Log::instance().dumpRecentToFd(fd); };
    base::os::installCrashReporter(cfg);
    APP_LOG_INFO("app", "log: %s%s", log.primaryFd() >= 0 ? primaryLogPath.c_str() : "stderr-only",
                 log.mirrorFd() >= 0 ? (" (mirror: " + mirrorLogPath + ")").c_str() : "");

    APP_LOG_INFO("app", "livesp16 %s on %s: %s", APP_VERSION, base::os::osName(), platform.describe().c_str());
    APP_LOG_INFO("app", "cpu: %s, %d cores, simd %s", base::os::cpuModel().c_str(), base::os::coreCount(),
                 base::simd::backendName());

    if (settings.contains("list_audio"))
    {
        listAudio(platform);
        log.closeFiles();
        return 0;
    }
    if (settings.contains("list_midi"))
    {
        std::fputs(describeMidi(platform).c_str(), stdout);
        log.closeFiles();
        return 0;
    }

    // System tuning, then every thread is spawned with the fitted map.
    auto& map = platform.threadMap();
    map = platform.tuning().threadMap();
    const auto tuning = platform.tuning().apply(map);
    if (map[base::threads::Role::Ui].cores != 0)
    {
        const auto ui = base::threads::adopt(map, base::threads::Role::Ui);
        APP_LOG_DEBUG("tuning", "ui thread adopted (pinned=%d niced=%d prio=%d)", ui.pinned ? 1 : 0,
                      ui.niced ? 1 : 0, ui.priority);
    }
    for (std::string_view text = tuning.text; ! text.empty();)
    {
        const auto nl = text.find('\n');
        const auto line = text.substr(0, nl);
        APP_LOG_INFO("tuning", "%.*s", static_cast<int>(line.size()), line.data());
        text = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
    }
    APP_LOG_DEBUG("tuning", "thread map: %s", map.describe().c_str());

    // The UTILITY settings (machine preferences; the project-stored ones through the bus), shared by the GUI and the
    // subsystems that follow them (read before the audio opens: AFS RETURN asks for inputs).
    const auto settingsFile = paths.data.empty() || get(settings, "document", "1") == "0"
                                  ? std::filesystem::path {}
                                  : std::filesystem::path(paths.data) / "System" / "settings.txt"; // document=0: none
    SettingsValues utility(settingsFile);
    // PR-D2 D-16 / H-3: enforce fail-closed developerMode lock-off whenever environment/CLI disables dev mode.
    if (app::isDevModeDisabled(settings))
        utility.setDevModeLockedOff(true);
    // H-2: on the unit (imx6), factory default BUFFER SIZE is index 1 (128 frames x 3) without altering host default.
    if (platform.caps().analogLoop && ! hasSavedSetting(settingsFile, "audio.bufferSize"))
        utility.set("audio.bufferSize", 0, 1.0f);

    // Audio.
    hal::AudioRequest request;
    request.id = get(settings, "audio_device", defaultAudioDevice(platform));
    request.rate = getNumber(settings, "audio_rate", 44100.0);
    if (settings.contains("audio_period"))
        request.periodFrames = static_cast<int>(getNumber(settings, "audio_period", 256));
    else
    {
        constexpr int kBufferFrames[] = {64, 128, 256, 512};
        const int defaultBufIdx = platform.caps().analogLoop ? 1 : 2;
        const float bufChoice = utility.get("audio.bufferSize", 0);
        const int idx = std::isfinite(bufChoice) ? std::clamp(static_cast<int>(std::lround(bufChoice)), 0, 3) : defaultBufIdx;
        request.periodFrames = kBufferFrames[idx];
    }
    request.periods = static_cast<int>(getNumber(settings, "audio_periods", 3));
    // Inputs: on the unit (a board with LINE IN) all of them (LINE IN, the filter's return); on a desktop (a
    // microphone) only when asked for.
    const bool boardInputs = platform.board().has(hal::InputPort::LineIn) && platform.board().analogLoop;
    // On a computer the analog filter's return (UTILITY AFS RETURN with AFS SEND, both set) needs them too.
    const bool loopInputs = utility.get("audio.in.afsReturn", 0) > 0.5f && utility.get("audio.out.afsSend", 0) > 0.5f;
    request.inputChannels = static_cast<int>(getNumber(settings, "audio_inputs", boardInputs || loopInputs ? -1 : 0));
    request.outputChannels = static_cast<int>(getNumber(settings, "audio_outputs", -1));
    // The device callback: the engine, or a sine for a quick output check (test_tone=<Hz>).
    const double toneHz = getNumber(settings, "test_tone", 0.0);
    TestTone tone(toneHz);
    std::unique_ptr<hal::AudioDevice> audio;
    // The samples (declared before the engine: the pool outlives the engine's references). $Bundle follows the
    // document, which exists only further down.
    std::unique_ptr<Document> document;
    SampleHost samples(map, std::filesystem::path(paths.data), // $Lib = the data root (Samples/, Recordings/, …)
                       [&document] { return document ? document->bundle() : std::filesystem::path{}; });
    // The CLAP libraries (app/PluginHost) outlive the engine: its queues may still hold plug-ins to release.
    plugin::clap::DsoRegistry clapLibraries;
    std::unique_ptr<EngineHost> engine;
    hal::AudioFormat format;
    if (auto opened = platform.audio().open(request))
    {
        audio = std::move(opened.value());
        format = audio->format();
    }
    else
        APP_LOG_ERROR("audio", "%s: %s (%s) — running without sound", request.id.c_str(),
                      opened.error().message.c_str(), opened.error().detail.c_str());
    if (auto* analog = audio ? audio->analogLoop() : nullptr)
    {
        analog->selectLoop();
        analog->setLimiter(utility.get(domain::system::kHwLimiterKey, 0) >= 0.5f);
    }
    // A master off 44.1 kHz (a 48 kHz-only card, a JACK server at 48/96 kHz) gets the fixed-ratio converter in front of
    // the engine (plan §8.6), which then runs at 44.1 kHz as everywhere.
    std::unique_ptr<audio::MasterRateConverter> converter;
    const bool convert = audio && audio::MasterRateConverter::needed(format.rate);
    // Without a device the engine still runs the model (the GUI's state), only not the sound.
    // The unit's own codecs (a device with the analog filter loop) carry PHONES, FILTER SEND and the return too.
    const auto channelMap =
        audio && audio->analogLoop() != nullptr ? EngineHost::ChannelMap::UnitCodecs : EngineHost::ChannelMap::Desktop;
    engine =
        std::make_unique<EngineHost>(audio ? format.outputChannels : 2, audio ? format.inputChannels : 0,
                                     convert ? base::kEngineRate : (audio ? format.rate : request.rate), channelMap);
    if (convert)
    {
        converter = std::make_unique<audio::MasterRateConverter>(*engine);
        APP_LOG_INFO("audio", "the device runs at %.0f Hz: fixed-ratio converter to the %.0f Hz engine", format.rate,
                     base::kEngineRate);
    }
    samples.attach(*engine);
    // BROWSE's INTERNAL and USB sample folders (the unit's stock disk, sticks), before the resumed project loads its
    // samples; the frame below follows plugged / pulled volumes.
    samples.setVolumes(sampleLocations(platform.storage().volumes(), paths.data), nullptr);
    double volumesAtMs = 0;

    if (auto* panel = platform.panel())
        if (auto r = engine->attachPanel(*panel); ! r) // the pads' fast path to the engine (plan §7.3)
            APP_LOG_WARN("input", "panel: %s", r.error().message.c_str());

    // The document: the last project (resume), autosave, the save at shutdown. Every applied change reaches the engine
    // (EngineSync), the opened project first. Without a document (document=0): a new project in a bare command bus.
    std::unique_ptr<edit::CommandBus> scratchBus;
    const auto engineHook = [&](edit::CommandBus& bus)
    {
        bus.setApplyHook([sync = &engine->sync()](const edit::ChangeSet& c, const model::Project& p)
                         { sync->apply(c, p); });
    };
    if (get(settings, "document", "1") != "0" && ! paths.data.empty())
    {
        Document::Config dc;
        dc.dataDir = paths.data;
        dc.resume = get(settings, "resume", "1") != "0";
        dc.autosave = get(settings, "autosave", "1") != "0";
        dc.autosaveIdleMs = getNumber(settings, "autosave_interval", 60.0) * 1000.0;
        dc.threads = &map;
        document = std::make_unique<Document>(std::move(dc));
        engineHook(document->bus());
        const auto nowMs = static_cast<double>(base::os::monotonicNs()) / 1e6;
        for (const auto& line : document->start(nowMs))
            APP_LOG_INFO("doc", "%s", line.c_str());
    }
    else
        scratchBus = std::make_unique<edit::CommandBus>();
    auto& bus = document ? document->bus() : *scratchBus;
    if (! document)
        engineHook(bus);
    if (engine->sync().stats().scenes == 0) // start() opened nothing through the bus: install the project as it is
        engine->sync().installProject(bus.project());
    bool lastMasterLimiter = utility.masterLimiter();
    (void) engine->bridge().control(engine::bridge::ControlId::MasterLimiter, 0.0f, lastMasterLimiter);

    if (audio && toneHz <= 0.0)
    {
        const std::string dspPref = get(settings, "dsp_threads", base::os::coreCount() >= 2 ? "1" : "0");
        if (dspPref != "0")
        {
            const bool ok = engine->startDspHelper(map);
            APP_LOG_INFO("audio", "dsp fork-join helper: %s", ok ? "active (Role::Dsp)" : "disabled (fallback)");
        }
    }

    if (audio)
    {
        hal::AudioCallback& callback = toneHz > 0  ? static_cast<hal::AudioCallback&>(tone)
                                       : converter ? static_cast<hal::AudioCallback&>(*converter)
                                                   : *engine;
        if (auto started = audio->start(callback))
        {
            APP_LOG_INFO("audio", "%s: %.0f Hz, %d frames x %d, in %d out %d", audio->info().name.c_str(), format.rate,
                         format.periodFrames, format.periods, format.inputChannels, format.outputChannels);
            // The frames from a rendered frame to the speaker: the playhead and a pad hit's recorded step use it.
            engine->setOutputLatency(static_cast<int>(audio->stats().outputLatencyFrames));
        }
        else
        {
            APP_LOG_ERROR("audio", "%s: %s (%s)", request.id.c_str(), started.error().message.c_str(),
                          started.error().detail.c_str());
            audio.reset();
            engine->stopDspHelper();
        }
    }

    crashContext = "running";
    const bool guiEnabled = get(settings, "gui", "1") != "0";
    LoopOptions loopOptions;
    loopOptions.runSeconds = getNumber(settings, "run_seconds", 0.0);
    const auto renderPref = get(settings, "render", platform.caps().analogLoop ? "gles2" : "soft");
    loopOptions.backend = renderPref == "gles2" ? hal::RenderBackend::Gles2 : hal::RenderBackend::Soft;
    if (guiEnabled && loopOptions.runSeconds == 0.0)
        loopOptions.idleFrameHz = 12.0;
    Loop loop(platform, loopOptions, &termination);

    utility.attachProject(&bus);
    UtilitySync utilitySync(engine->bridge(), utility, &bus); // the strip's USER sets, metronome volume, …
    // The external audio interface as a secondary of the master device (only with a master).
    std::unique_ptr<ExtAudioHost> extAudio;
    if (audio)
    {
        audio::MasterInfo master;
        master.rate = format.rate;
        master.period = format.periodFrames;
        if (converter) // the bridges run inside the engine's callback: the engine's rate, ~ the period in its frames
        {
            master.rate = base::kEngineRate;
            master.period = static_cast<int>(std::lround(format.periodFrames * base::kEngineRate / format.rate));
        }
        extAudio = std::make_unique<ExtAudioHost>(platform.audio(), *engine, utility, &bus, master, audio->info().id);
        extAudio->describeMaster({audio->info().id, audio->info().name, format, audio->analogLoop() != nullptr});
    }
    // MIDI ports and PRO DJ LINK (midi=0: none).
    std::unique_ptr<MidiHost> midi;
    if (get(settings, "midi", "1") != "0")
        midi = std::make_unique<MidiHost>(platform.midi(), *engine, map, utility, &bus);
    // The MIDI controllers (ports whose ROLE is CONTROLLER drive the logical controls).
    ControllerHost controllers(midi.get(), utility);
    // KEYBOARD MAP: the user's key bindings live in the preferences.
    auto* keys = platform.keyBindings();
    if (keys != nullptr)
        keys->restore(utility.text("keyboard.map"));
    std::uint64_t keysSaved = keys != nullptr ? keys->revision() : 0;

    // PLUGIN tracks' CLAP plug-ins (plugins=0: none). The scan runs when the first PLUGIN track needs it.
    std::unique_ptr<PluginHost> plugins;
    if (get(settings, "plugins", "1") != "0")
    {
        PluginHost::Options o;
        o.scan.probeExe = base::os::executablePath(); // Main.cpp answers the probe flag
        o.scan.workDir = paths.temp;                  // the probes' result files: the platform's temp, not /tmp
        // <shared>/Plugins first (named after no app: on the unit the stick's root under the boot menu, else
        // /root/data; the desktop's data folder), then the CLAP paths. User presets: <shared>/Presets/Plugins (the
        // same standard, created when the first one is saved).
        if (const auto& root = paths.shared.empty() ? paths.data : paths.shared; ! root.empty())
        {
            const auto folder = std::filesystem::path(root) / "Plugins";
            std::error_code ec;
            std::filesystem::create_directories(folder, ec);
            o.installFolder = folder.string();
            o.searchPaths.insert(o.searchPaths.begin(), o.installFolder);
            o.presetsFolder = (std::filesystem::path(root) / "Presets" / "Plugins").string();
        }
        if (! settingsFile.empty())
            o.scan.cacheFile = (settingsFile.parent_path() / "plugin-scan.cache").string();
        if (document) // the states the session writes, beside the document's autosave and resume state
            o.sessionFolder = (document->systemDir() / "plugin-session").string();
        plugins = std::make_unique<PluginHost>(
            clapLibraries, engine->bridge(), engine->engine().sampleRate(), bus,
            [&document] { return document ? document->bundle() : std::filesystem::path{}; }, std::move(o));
        if (document) // a user SAVE writes the live plug-in states first, then the bundle gets the ones it names
            plugins->attach(*document);
    }

    // The GUI (gui=0: none, the loop's plain frame).
    StripLive strip; // the strip's live contact, for TOUCH STRIP SETTING
    // The standby (the POWER key, AUTO STANDBY): saved and checked, then the boot menu switches the unit off.
    StandbyHandoff standby(base::os::environment(StandbyHandoff::kVariable).value_or(""));
    // RED-09: wire slave-first ALSA teardown into platform power so standalone standby never cuts DMA mid-period.
    platform.power().setAudioDrain([&audio]
                                   {
                                       if (audio)
                                           audio->stop();
                                   });
    // SCREEN SAVER / AUTO STANDBY / LCD BRIGHTNESS (declared before the GUI, which calls it).
    app::SystemMonitor systemMonitor(&platform);
    PowerHost power(&platform, &utility, static_cast<double>(base::os::monotonicNs()) / 1e6);
    power.setSystemMonitor(&systemMonitor);
    power.setStandbyHook([&standby] { standby.request(); });
    power.setSources({
        [&midi] { return midi && midi->wanted().pdjl; },
        [&platform, &extAudio]
        {
            for (const auto& v : platform.storage().volumes())
                if (v.removable)
                    return true;
            if (extAudio)
                for (const auto& c : extAudio->choices())
                    if (c.connected)
                        return true;
            return false;
        },
        [&platform] { return platform.midi().usbDeviceMode() == hal::UsbDeviceMode::MassStorage; },
    });
    double lastTelemetryMs = -1e9;
    double lastLogSyncMs = -1e9;
    int prevDspMode = -1;
    std::uint64_t prevWindowXruns = audio ? audio->stats().xruns : 0;
    std::uint64_t prevWindowAuxDrops = audio ? audio->stats().auxDrops : 0;
    std::uint64_t prevWindowCaptureGaps = audio ? audio->stats().captureGaps : 0;
    float lastSampledLoad = -1.0f;
    std::uint64_t lastSampledXruns = prevWindowXruns;
    bool audioLostLogged = false;
    std::uint64_t prevSyncFailed = 0;
    std::uint64_t prevRtDropped = 0;
    std::unique_ptr<GuiHost> gui;
    if (guiEnabled)
    {
        AppContext context;
        context.samples = &samples;
        context.document = document.get();
        context.platform = &platform;
        context.settings = &utility;
        context.midi = midi.get();
        context.extAudio = extAudio.get();
        context.controllers = &controllers;
        context.keys = keys;
        context.strip = &strip;
        context.power = &power;
        context.plugins = plugins.get();
        // The effects' user presets beside the plug-ins' (domain/FxPresets; created when the first one is saved).
        if (const auto& root = paths.shared.empty() ? paths.data : paths.shared; ! root.empty())
            context.fxPresetsFolder = (std::filesystem::path(root) / "Presets" / "FX").string();
        context.analogLoop = audio ? audio->analogLoop() : nullptr;
        context.audio = audio.get();
        if (const auto stick = base::os::environment("BOOTMENU_STICK"); stick && ! stick->empty())
            context.exitToBootmenu = [&loop]
            {
                APP_LOG_INFO("app", "EXIT TO BOOTMENU: saving and returning to menu");
                loop.quit();
            };
        gui = std::make_unique<GuiHost>(bus, engine.get(), atlasDirectory(settings), settingsFile, context);
        gui->router().addCommand(
            "system.massStorage",
            [&platform, &utility, &document, &gui, &log, &settingsFile](const gui::UiCommand&)
            {
                if (const auto stick = base::os::environment("BOOTMENU_STICK"); stick && ! stick->empty())
                {
                    APP_LOG_WARN("app", "USB MASS STORAGE MODE blocked while running from USB stick (%s)",
                                 stick->c_str());
                    if (gui)
                        gui->shell().showToast("Eject blocked: running from USB stick");
                    return false;
                }
                const auto cur = platform.midi().usbDeviceMode();
                if (cur == hal::UsbDeviceMode::Unavailable)
                {
                    if (gui)
                        gui->shell().showToast("USB mass storage unavailable");
                    return false;
                }
                const auto next = cur == hal::UsbDeviceMode::MassStorage ? hal::UsbDeviceMode::Midi
                                                                         : hal::UsbDeviceMode::MassStorage;
                if (! utility.save())
                    APP_LOG_WARN("app", "USB MASS STORAGE MODE: could not write the preferences: %s",
                                 settingsFile.string().c_str());
                if (next == hal::UsbDeviceMode::MassStorage)
                {
                    if (document)
                    {
                        document->waitForSave();
                        // PR-SSOT-LOOP-1: never hand the stick an unsaved or stale bundle — a failed save
                        // refuses the switch instead.
                        const auto saved = document->save();
                        if (! saved)
                        {
                            APP_LOG_WARN("app", "USB MASS STORAGE MODE: %s (%s), not entering",
                                         saved.error().message.c_str(), saved.error().detail.c_str());
                            if (gui)
                                gui->shell().showToast("Save failed: " + saved.error().message);
                            return false;
                        }
                    }
                    log.drainRealtime();
                    log.sync();
                    log.closeMirrorFile();
                }
                if (auto r = platform.midi().setUsbDeviceMode(next); ! r)
                {
                    APP_LOG_WARN("app", "USB MASS STORAGE MODE failed: %s (%s)", r.error().message.c_str(),
                                 r.error().detail.c_str());
                    if (gui)
                        gui->shell().showToast(r.error().message);
                    return false;
                }
                if (gui)
                    gui->shell().showToast(next == hal::UsbDeviceMode::MassStorage ? "USB MASS STORAGE MODE ON"
                                                                                   : "USB MASS STORAGE MODE OFF");
                return true;
            });
        const auto now = [] { return static_cast<double>(base::os::monotonicNs()) / 1e6; };
        if (extAudio)
            extAudio->setNotice([&gui](const std::string& text) { gui->shell().showToast(text); });
        power.setCautionHook([&gui](std::string_view text) {
            if (gui)
                gui->shell().showToast(text);
        });
        loop.setTouchHook([&gui, now](const hal::TouchEvent& t) { gui->touch(t, now()); });
        loop.setDrawHook([&gui, now](hal::RenderSurface& s) { return gui->frame(s, now()); });
        if (loopOptions.idleFrameHz > 0.0)
            loop.setIdlePredicate(
                [&gui, &engine] { return gui && gui->idle() && (! engine || ! engine->feed().playing); });
        gui->shell().setDspLoadSource(
            [&lastSampledLoad, &lastSampledXruns]
            {
                return gui::Shell::DspLoad {lastSampledLoad, lastSampledXruns};
            });
    }

    // Every control event from the loop (panel, keyboard map, the board's strip). The unit's POWER key (a platform with
    // a standby) asks for the standby, which the frame hook runs. Elsewhere Control::Power goes to the GUI like any key
    // (nothing binds it).
    const bool powerKey = platform.caps().standby;
    bool standbyByKey = false; // the request came from the POWER key (not AUTO STANDBY)
    loop.setControlHook(
        [&gui, &strip, &standby, &standbyByKey, powerKey](const hal::ControlEvent& e)
        {
            if (powerKey && e.control == hal::Control::Power && e.kind == hal::ControlEvent::Kind::Press)
            {
                APP_LOG_INFO("app", "POWER key: saving, then standby");
                standbyByKey = true;
                standby.request();
                return;
            }
            strip.observe(e);
            if (gui)
                gui->control(e, static_cast<double>(base::os::monotonicNs()) / 1e6);
        });
    if (auto* s = platform.strip())
        if (auto r = s->start(); ! r)
            APP_LOG_WARN("input", "touch strip: %s", r.error().message.c_str());

    DevConsole console;
    console.add("quit", "quit the program",
                [&](std::string_view)
                {
                    loop.quit();
                    return std::string("bye\n");
                });
    console.add("audio", "the audio device and its counters",
                [&](std::string_view)
                {
                    if (! audio)
                        return std::string("no audio device\n");
                    const auto s = audio->stats();
                    char text[256];
                    std::snprintf(text, sizeof text,
                                  "%s: %.0f Hz, %d x %d, periods %llu, xruns %llu, aux drops %llu, capture gaps %llu, "
                                  "load %.1f %%%s\n",
                                  audio->info().id.c_str(), audio->format().rate, audio->format().periodFrames,
                                  audio->format().periods, static_cast<unsigned long long>(s.periods),
                                  static_cast<unsigned long long>(s.xruns), static_cast<unsigned long long>(s.auxDrops),
                                  static_cast<unsigned long long>(s.captureGaps),
                                  static_cast<double>(s.load) * 100.0, audio->lost() ? " (lost)" : "");
                    return std::string(text);
                });
    console.add("cpu", "audio DSP load and per-core CPU usage",
                [&](std::string_view)
                {
                    std::string out;
                    char buf[128];
                    if (audio)
                    {
                        const auto s = audio->stats();
                        std::snprintf(buf, sizeof buf, "audio load %.1f%%, xruns %llu, dsp=%d",
                                      static_cast<double>(s.load) * 100.0, static_cast<unsigned long long>(s.xruns),
                                      engine->dspHelperActive() ? 1 : 0);
                    }
                    else
                        std::snprintf(buf, sizeof buf, "audio none, dsp=%d", engine->dspHelperActive() ? 1 : 0);
                    out = buf;
                    const auto loads = systemMonitor.snapshot();
                    std::snprintf(buf, sizeof buf, ", total %d%%", loads.cpuPct);
                    out += buf;
                    for (int i = 0; i < loads.coreCount; ++i)
                    {
                        std::snprintf(buf, sizeof buf, " C%d:%d%%", i, loads.corePct[static_cast<std::size_t>(i)]);
                        out += buf;
                    }
                    out += '\n';
                    return out;
                });
    console.add("devices", "list the audio devices",
                [&](std::string_view)
                {
                    std::string out;
                    for (const auto& d : platform.audio().list())
                        out += d.id + "  " + d.name + "\n";
                    return out;
                });
    console.add("midi", "the MIDI ports",
                [&](std::string_view) { return midi ? midi->describe() : describeMidi(platform); });
    console.add("doc", "the open project",
                [&](std::string_view) { return document ? document->describe() : std::string("no document\n"); });
    console.add("save", "save the project",
                [&](std::string_view)
                {
                    if (! document)
                        return std::string("no document\n");
                    const auto r = document->save();
                    return r ? "saved " + document->bundle().string() + "\n" : r.error().message + "\n";
                });
    console.add("engine", "the engine's sync counters",
                [&](std::string_view)
                {
                    const auto st = engine->sync().stats();
                    const auto f = engine->feed();
                    char text[256];
                    std::snprintf(
                        text, sizeof text,
                        "blocks %llu, %s, %.2f bpm, scene %d pattern %d, dsp=%d; sent params %llu scenes %llu patterns "
                        "%llu failed %llu\n",
                        static_cast<unsigned long long>(f.blocks), f.playing ? "playing" : "stopped",
                        static_cast<double>(f.bpm), f.scene + 1, f.pattern + 1, engine->dspHelperActive() ? 1 : 0,
                        static_cast<unsigned long long>(st.params), static_cast<unsigned long long>(st.scenes),
                        static_cast<unsigned long long>(st.patterns), static_cast<unsigned long long>(st.failed));
                    return std::string(text);
                });
    console.add("shot", "shot <file.ppm>: write the last GUI frame",
                [&](std::string_view file)
                {
                    if (! gui)
                        return std::string("no GUI\n");
                    return gui->writeScreenshot(std::string(file)) ? std::string("ok\n") : std::string("failed\n");
                });
    console.add("threads", "the thread map in use", [&](std::string_view) { return map.describe() + "\n"; });
    console.add("log", "log <debug|info|warn|error>: set the log level",
                [&](std::string_view level)
                {
                    log.setLevel(levelFrom(std::string(level)));
                    return std::string("ok\n");
                });
    const bool consoleOn = get(settings, "console") == "1" && ! app::isDevModeDisabled(settings);
    if (consoleOn)
        if (auto r = console.start(map); ! r)
            APP_LOG_WARN("console", "%s", r.error().message.c_str());
    // Everything a standby writes, each write checked: the plug-in states into the project, the unsaved changes and
    // the resume state (Document::prepareStandby), the preferences.
    const auto saveForStandby = [&]() -> base::Result<void>
    {
        if (document)
            document->waitForSave(); // a SAVE in flight first (its result, then the standby's own writes)
        if (plugins)
            plugins->save(true);
        if (document)
            if (auto r = document->prepareStandby(); ! r)
                return r;
        if (! utility.save())
            return base::Result<void>::failure("Could not write the preferences", settingsFile.string());
        return {};
    };
    // A standby the POWER key asked for, refused because a write failed (a stick the kernel made read-only after a
    // FAT error, a full or failing stick): the screen asks whether to switch off anyway, without those writes. Nothing
    // more could be written, and the boot menu still releases and unmounts the stick before the power goes; without
    // it, pulling the plug was the only way out, which damages the stick further.
    bool standbyWithoutWrites = false; // SWITCH OFF chosen: the next request skips the writes
    bool skippedStandbyWrites = false; // set once SWITCH OFF succeeds so shutdown skips writing telemetry to the stick
    bool idleInhibited = false; // the screensaver is held off while the transport runs (plan §13.2 Power)
    std::uint64_t lastLimiterRev = utility.revision();
    loop.setFrameHook(
        [&]
        {
            if (gui)
            {
                const auto curId = gui->shell().current().id;
                if (curId.data() != prevScreenData)
                {
                    prevScreenData = curId.data();
                    const int nextSlot = 1 - screenSlot;
                    const std::size_t n = std::min<std::size_t>(curId.size(), sizeof(screenBuf[0]) - 1);
                    if (n > 0)
                        std::memcpy(screenBuf[nextSlot], curId.data(), n);
                    screenBuf[nextSlot][n] = '\0';
                    activeScreenId.store(screenBuf[nextSlot], std::memory_order_release);
                    screenSlot = nextSlot;
                }
            }
            if (const bool playing = engine->feed().playing; playing != idleInhibited)
            {
                idleInhibited = playing;
                platform.power().inhibitIdle(playing);
            }
            if (consoleOn)
                console.poll();
            if (document)
                document->frame(static_cast<double>(base::os::monotonicNs()) / 1e6, false);
            const double nowMs = static_cast<double>(base::os::monotonicNs()) / 1e6;
            if (nowMs - lastLogSyncMs >= 2000.0)
            {
                lastLogSyncMs = nowMs;
                log.syncIfDirty();
            }
            // A standby: saved and checked, then quit for the boot menu; refused, the unit stays on and says why.
            if (standby.takeRequest())
            {
                const bool byKey = std::exchange(standbyByKey, false);
                const bool force = std::exchange(standbyWithoutWrites, false);
                const auto persist = force ? StandbyHandoff::Persist {} : saveForStandby;
                const auto r = standby.offered()
                                   ? standby.prepare(persist)
                                   : standby.prepareStandalone(persist, [&platform]
                                                               { return platform.power().enterStandbyStandalone(); });
                if (r)
                {
                    if (force)
                    {
                        skippedStandbyWrites = true;
                        APP_LOG_WARN("app", "standby without saving: chosen after a failed write");
                    }
                    loop.quit();
                }
                else
                {
                    APP_LOG_WARN("app", "standby cancelled: %s (%s)", r.error().message.c_str(),
                                 r.error().detail.c_str());
                    if (gui && byKey && ! force && standby.offered())
                    {
                        gui::MessageRequest m;
                        m.icon = gui::glyph::Kind::Caution;
                        m.title = "POWER";
                        m.lines = {"Could not save before switching off:", r.error().message,
                                   "Switch off anyway? Unsaved changes will be lost."};
                        m.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"SWITCH OFF", gui::ButtonStyle::Destructive}};
                        m.defaultButton = 0; // the safe one
                        m.onResult = [&standby, &standbyWithoutWrites](int button)
                        {
                            if (button != 1)
                                return;
                            standbyWithoutWrites = true;
                            standby.request();
                        };
                        gui->shell().showMessage(std::move(m));
                    }
                    else if (gui)
                        gui->shell().showToast(r.error().message);
                    power.woke(nowMs); // AUTO STANDBY's four hours start again
                }
            }
            // Controller ports first: their taps follow into this frame's MIDI settings.
            controllers.frame(
                [&gui, &strip, nowMs](const hal::ControlEvent& e)
                {
                    strip.observe(e);
                    if (gui)
                        gui->control(e, nowMs);
                });
            if (keys != nullptr && keys->revision() != keysSaved)
            {
                keysSaved = keys->revision();
                utility.setText("keyboard.map", keys->save());
            }
            if (midi)
                midi->frame(nowMs);
            if (extAudio)
                extAudio->frame(nowMs);
            utilitySync.frame();
            if (const auto rev = utility.revision(); rev != lastLimiterRev)
            {
                lastLimiterRev = rev;
                if (auto* analog = audio ? audio->analogLoop() : nullptr)
                    analog->setLimiter(utility.get(domain::system::kHwLimiterKey, 0) >= 0.5f);
                const bool masterLimiter = utility.masterLimiter();
                if (masterLimiter != lastMasterLimiter &&
                    engine->bridge().control(engine::bridge::ControlId::MasterLimiter, 0.0f, masterLimiter))
                    lastMasterLimiter = masterLimiter;
            }
            if (plugins)
            {
                const auto f = engine->feed();
                plugins->frame(static_cast<std::uint32_t>(static_cast<std::uint64_t>(nowMs)), f.scene, f.pendingScene);
            }
            if (! gui)
                engine->collect(); // the GUI's frame collects otherwise
            if (nowMs - volumesAtMs >= 2000.0)
            {
                volumesAtMs = nowMs;
                samples.setVolumes(sampleLocations(platform.storage().volumes(), paths.data), &bus.project());
            }
            samples.frame();

            // Contract 1 (ui.showDsp 0=OFF,1=DSP,2=CPU,3=BOTH) + H-6 telemetry (1 Hz in tmpfs).
            const int dspMode =
                gui ? std::clamp(static_cast<int>(std::lround(utility.get("ui.showDsp", 0))), 0, 3) : 0;
            const bool modeChanged = (dspMode != prevDspMode);
            const bool due1Hz = (nowMs - lastTelemetryMs >= 1000.0) ||
                                (modeChanged && dspMode != 0 && nowMs - lastTelemetryMs >= 250.0);
            bool xrunInWindow = false;
            if (due1Hz)
            {
                lastTelemetryMs = nowMs;
                lastSampledLoad = audio ? audio->takeLoad() : -1.0f;
                const hal::AudioStats audioStats = audio ? audio->stats() : hal::AudioStats {};
                const std::uint64_t curXruns = audioStats.xruns;
                const std::uint64_t deltaXruns = curXruns > prevWindowXruns ? (curXruns - prevWindowXruns) : 0;
                xrunInWindow = audio && (curXruns != prevWindowXruns);
                prevWindowXruns = curXruns;
                lastSampledXruns = curXruns;
                // W6: the codec group's non-blocking PHONES/FILTER-SEND drops and LINE-IN/FILTER-RETURN gaps were
                // invisible before; sample them with the same 1 Hz window so bursts hit the log.
                const std::uint64_t curAuxDrops = audioStats.auxDrops;
                const std::uint64_t deltaAuxDrops = curAuxDrops > prevWindowAuxDrops ? (curAuxDrops - prevWindowAuxDrops) : 0;
                prevWindowAuxDrops = curAuxDrops;
                const std::uint64_t curCaptureGaps = audioStats.captureGaps;
                const std::uint64_t deltaCaptureGaps =
                    curCaptureGaps > prevWindowCaptureGaps ? (curCaptureGaps - prevWindowCaptureGaps) : 0;
                prevWindowCaptureGaps = curCaptureGaps;

                const std::uint64_t poolBytes = samples.pool().residentBytes() > 0
                                                  ? static_cast<std::uint64_t>(samples.pool().residentBytes())
                                                  : 0u;
                systemMonitor.sample(poolBytes, static_cast<std::uint64_t>(engine->feed().onDemandBytes));
                power.pollSensors(nowMs);

                const auto f = engine->feed();
                const auto sysSnap = systemMonitor.snapshot();
                app::TelemetrySnapshot snap;
                for (int c = 0; c < 4; ++c)
                    snap.cores[static_cast<std::size_t>(c)] = sysSnap.corePct[static_cast<std::size_t>(c)];
                snap.cpuOverall = sysSnap.cpuPct;
                snap.dspLoad = lastSampledLoad;
                snap.xruns = lastSampledXruns;
                snap.periods = audioStats.periods;
                snap.periodFrames = audio ? audio->format().periodFrames : request.periodFrames;
                snap.auxDrops = curAuxDrops;
                snap.captureGaps = curCaptureGaps;
                snap.rssKb = sysSnap.rssKb;
                snap.tempC = static_cast<double>(sysSnap.tempC);
                snap.scene = f.scene + 1;
                snap.pattern = f.pattern + 1;
                // SSOT-05: read the real 48-lane voice pool (where sample voices run), not the legacy 16-track bank.
                snap.ampEnvelopeDropped = engine->engine().voicePool().envelopes().droppedEvents();
                snap.cmdDropped = engine->bridge().cmdDropped();
                snap.installDropped = engine->bridge().installDropped();
                snap.noteDropped = engine->bridge().noteDropped();
                {
                    const auto& pool = engine->engine().fx().devicePool();
                    snap.devicePoolRetireFull = pool.retireFullCount();
                    snap.devicePoolFullDrops = pool.poolFullDrops();
                    snap.devicePoolPooled = static_cast<std::uint64_t>(pool.pooledCount());
                }
                snap.bridgeCmdDropped = engine->bridge().cmdDropped();
                snap.bridgeInstallDropped = engine->bridge().installDropped();
                snap.bridgeNoteDropped = engine->bridge().noteDropped();
                snap.voiceDroppedEvents = engine->engine().voicePool().droppedVoiceEvents();
                snap.stretchLaneFallbacks = engine->engine().voicePool().stretchLaneFallbacks();
                snap.samplePoolBytes = sysSnap.samplePoolBytes;
                snap.onDemandFxBytes = sysSnap.onDemandFxBytes;
                (void) app::writeTelemetryJson(app::kTelemetryTmpPath, snap);

                const double dspPctLog = (lastSampledLoad >= 0.0f && std::isfinite(lastSampledLoad))
                                             ? static_cast<double>(lastSampledLoad) * 100.0
                                             : -1.0;
                if (deltaXruns > 0)
                    APP_LOG_WARN("audio",
                                 "xrun burst: +%llu (total %llu, periods=%llu, period %d, dsp %.1f%%, cpu %d%%, rss "
                                 "%llu KiB, temp %.1f C, S%d P%d)",
                                 static_cast<unsigned long long>(deltaXruns),
                                 static_cast<unsigned long long>(curXruns),
                                 static_cast<unsigned long long>(snap.periods), snap.periodFrames, dspPctLog,
                                 snap.cpuOverall, static_cast<unsigned long long>(snap.rssKb), snap.tempC, snap.scene,
                                 snap.pattern);
                if (deltaAuxDrops > 0 || deltaCaptureGaps > 0)
                    APP_LOG_WARN("audio",
                                 "stream drops: aux +%llu (total %llu), capture gaps +%llu (total %llu, periods=%llu)",
                                 static_cast<unsigned long long>(deltaAuxDrops),
                                 static_cast<unsigned long long>(curAuxDrops),
                                 static_cast<unsigned long long>(deltaCaptureGaps),
                                 static_cast<unsigned long long>(curCaptureGaps),
                                 static_cast<unsigned long long>(snap.periods));
                if (audio && audio->lost() && ! audioLostLogged)
                {
                    audioLostLogged = true;
                    const auto st = audio->stats();
                    APP_LOG_ERROR("audio", "audio device lost (periods=%llu, xruns=%llu)",
                                  static_cast<unsigned long long>(st.periods),
                                  static_cast<unsigned long long>(st.xruns));
                }
                const std::uint64_t syncFailed = engine->sync().stats().failed;
                if (syncFailed > prevSyncFailed)
                {
                    APP_LOG_WARN("engine", "bridge sync drops: +%llu (total %llu, S%d P%d)",
                                 static_cast<unsigned long long>(syncFailed - prevSyncFailed),
                                 static_cast<unsigned long long>(syncFailed), snap.scene, snap.pattern);
                    prevSyncFailed = syncFailed;
                }
                const std::uint64_t rtDropped = log.droppedRealtime();
                if (rtDropped > prevRtDropped)
                {
                    APP_LOG_WARN("log", "rt log queue overflow: +%llu dropped (total %llu)",
                                 static_cast<unsigned long long>(rtDropped - prevRtDropped),
                                 static_cast<unsigned long long>(rtDropped));
                    prevRtDropped = rtDropped;
                }
            }
            if (gui && (modeChanged || due1Hz))
            {
                prevDspMode = dspMode;
                auto& st = gui->shell().state();
                const int dspPct = (lastSampledLoad >= 0.0f && std::isfinite(lastSampledLoad))
                                       ? std::clamp(static_cast<int>(std::lround(lastSampledLoad * 100.0f)), 0, 999)
                                       : 0;
                const int cpuPct = std::clamp(systemMonitor.snapshot().cpuPct, 0, 100);
                switch (dspMode)
                {
                    case 1:
                        st.cpu.format("DSP %d%%", dspPct);
                        st.cpuHigh = (dspPct >= 80 || xrunInWindow);
                        break;
                    case 2:
                        st.cpu.format("CPU %d%%", cpuPct);
                        st.cpuHigh = (cpuPct >= 85);
                        break;
                    case 3:
                        st.cpu.format("DSP %d%% CPU %d%%", dspPct, cpuPct);
                        st.cpuHigh = (dspPct >= 80 || xrunInWindow || cpuPct >= 85);
                        break;
                    default:
                        st.cpu.set({});
                        st.cpuHigh = false;
                        break;
                }
            }
        });

    const auto result = loop.run();
    // The boot menu switches the unit off only on the receipt and exit status 76 (a signal since then: a plain quit).
    const bool powerOff = standby.ready() && result.signal == 0;
    if (powerOff)
        platform.power().muteOutputs(true); // silent before anything stops: no click when the power goes
    if (const auto shot = get(settings, "screenshot"); gui && ! shot.empty())
    {
        if (gui->writeScreenshot(shot))
            APP_LOG_INFO("gui", "screenshot %s", shot.c_str());
        else
            APP_LOG_WARN("gui", "screenshot %s: no frame or not writable", shot.c_str());
    }
    console.stop();
    crashContext = "shut-down";
    if (document)
        document->waitForSave(); // a SAVE in flight first (the GUI is still there for its completion)
    if (plugins)
        plugins->save(true); // the changed plug-in states (knob turns still queued too), recorded before the autosave
    if (document)
    {
        document->shutdown(); // unsaved changes are autosaved (after a standby's checked writes: nothing is left)
        if (plugins)
            plugins->detach(*document); // the plug-in host goes before the document
    }

    if (auto* s = platform.strip())
        s->stop();
    if (idleInhibited)
        platform.power().inhibitIdle(false);
    if (auto* panel = platform.panel())
        panel->stop();
    platform.power().setAudioDrain({}); // detach audio drain hook before destroying audio
    if (audio)
    {
        const auto s = audio->stats();
        audio->stop();
        APP_LOG_INFO("audio", "stopped after %llu periods, %llu xruns, %llu aux drops, %llu capture gaps",
                     static_cast<unsigned long long>(s.periods), static_cast<unsigned long long>(s.xruns),
                     static_cast<unsigned long long>(s.auxDrops), static_cast<unsigned long long>(s.captureGaps));
    }
    audio.reset(); // the device is closed before the engine it called goes
    engine->stopDspHelper();
    extAudio.reset(); // the master is stopped: the bridges can go, then the secondaries close
    plugins.reset();  // nothing renders them now
    converter.reset();
    gui.reset();
    midi.reset(); // the port threads end before the engine's MIDI hub goes
    samples.detach();
    if (document)
        document->bus().setApplyHook({});
    else
        scratchBus->setApplyHook({});
    // SSOT-05: the 48-lane pool the sample voices run in (the sources' 16-lane bank is the untouched fallback).
    APP_LOG_INFO("engine", "drop counters: amp_envelope=%llu cmd=%llu install=%llu note=%llu",
                 static_cast<unsigned long long>(engine->engine().voicePool().envelopes().droppedEvents()),
                 static_cast<unsigned long long>(engine->bridge().cmdDropped()),
                 static_cast<unsigned long long>(engine->bridge().installDropped()),
                 static_cast<unsigned long long>(engine->bridge().noteDropped()));
    engine.reset();
    const char* why = result.signal != 0    ? "signal"
                      : result.windowClosed ? "window closed"
                      : powerOff            ? "standby"
                                            : "done";
    APP_LOG_INFO("app", "quit (%s) after %llu frames", why, static_cast<unsigned long long>(result.frames));
    platform.tuning().restore();
    if (! skippedStandbyWrites && result.signal == 0 &&
        platform.midi().usbDeviceMode() != hal::UsbDeviceMode::MassStorage)
        if (const auto stick = base::os::environment("BOOTMENU_STICK"); stick && ! stick->empty())
            (void) app::copyTelemetryToStick(app::kTelemetryTmpPath, *stick);
    log.drainRealtime();
    log.sync();
    log.closeFiles();
    return powerOff ? StandbyHandoff::kExitCode : 0;
}
} // namespace app
