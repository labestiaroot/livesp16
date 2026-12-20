#include "BootstrapInternal.h"
#include "app/Bootstrap.h"
#include "base/os/Cpu.h"
#include "base/os/Process.h"
#include "base/os/Signals.h"
#include "base/os/Thread.h"
#include "base/simd/F32x4.h"
#include "base/threads/Spawn.h"
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <utility>
namespace app
{
namespace
{
void listAudio(hal::Platform& platform)
{
    for (const auto& d : platform.audio().list())
    {
        std::printf("%-32s %s\n", d.id.c_str(), d.name.c_str());
        for (const auto& l : d.layouts)
            std::printf("    %8.0f Hz  in %2d  out %2d\n", l.rate, l.inputChannels, l.outputChannels);
    }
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
    if (const auto config = boot::get(settings, "config"); ! config.empty())
        if (auto r = mergeConfigFile(config, settings); ! r)
        {
            std::fprintf(stderr, "livesp16: %s: %s\n", r.error().message.c_str(), config.c_str());
            return 2;
        }
    // Before any thread exists: termination signals become a pollable handle for the UI loop.
    base::os::TerminationRequests termination;
    auto& log = base::Log::instance();
    log.setLevel(boot::levelFrom(boot::get(settings, "log_level", "info")));
    const char* crashContext = "start-up";
    base::os::installCrashReporter(2, &crashContext);

    auto created = hal::createPlatform(settings);
    if (! created)
    {
        APP_LOG_ERROR("app", "%s (%s)", created.error().message.c_str(), created.error().detail.c_str());
        return 1;
    }
    auto& platform = *created.value();
    const auto paths = platform.storage().paths();
    const bool documentEnabled = boot::get(settings, "document", "1") != "0";
    const std::string logFileSetting =
        settings.contains("log_file")
            ? boot::get(settings, "log_file")
            : ((! paths.logs.empty() && documentEnabled) ? std::string("1") : std::string("0"));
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
    const bool mirrorWanted = bootStick && ! bootStick->empty() && boot::get(settings, "log_mirror", "1") != "0" &&
                              logFileSetting != "0";
    std::string mirrorLogPath;
    if (mirrorWanted)
    {
        mirrorLogPath = *bootStick + "/livesp16.log";
        if (! log.openMirrorFile(mirrorLogPath))
            APP_LOG_WARN("app", "could not open mirror log: %s", mirrorLogPath.c_str());
    }

    std::atomic<const char*> activeScreenId {"none"};
    char screenBuf[2][64] {};
    int screenSlot = 0;
    const char* prevScreenData = nullptr;
    activeScreenId.store("none", std::memory_order_release);
    prevScreenData = nullptr;

    std::string primaryCrashPath = ! paths.logs.empty() ? (paths.logs + "/livesp16-crash.log") : std::string{};
    std::string mirrorCrashPath =
        (bootStick && ! bootStick->empty() && boot::get(settings, "log_mirror", "1") != "0")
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
        std::fputs(boot::describeMidi(platform).c_str(), stdout);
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
    const auto settingsFile = paths.data.empty() || boot::get(settings, "document", "1") == "0"
                                  ? std::filesystem::path {}
                                  : std::filesystem::path(paths.data) / "System" / "settings.txt"; // document=0: none
    SettingsValues utility(settingsFile, /*deferWrites=*/true);
    // PR-D2 D-16 / H-3: enforce fail-closed developerMode lock-off whenever environment/CLI disables dev mode.
    if (app::isDevModeDisabled(settings))
        utility.setDevModeLockedOff(true);
    // H-2: on the unit (imx6), factory default BUFFER SIZE is index 1 (128 frames x 3) without altering host default.
    if (platform.caps().analogLoop && ! boot::hasSavedSetting(settingsFile, "audio.bufferSize"))
        utility.set("audio.bufferSize", 0, 1.0f);

    std::unique_ptr<TestTone> testTone;
    std::unique_ptr<hal::AudioDevice> audio;
    hal::AudioFormat format{};
    std::unique_ptr<audio::MasterRateConverter> converter;
    std::unique_ptr<EngineHost> engine;
    std::unique_ptr<Document> document;
    std::unique_ptr<edit::CommandBus> scratchBus;
    edit::CommandBus* busPtr = nullptr;
    SampleHost samples(map, std::filesystem::path(paths.data),
                       [&document] { return document ? document->bundle() : std::filesystem::path{}; });
    plugin::clap::DsoRegistry clapLibraries;
    std::unique_ptr<ExtAudioHost> extAudio;
    std::unique_ptr<MidiHost> midi;
    hal::KeyBindings* keys = nullptr;
    std::uint64_t keysSaved = 0;
    std::unique_ptr<PluginHost> plugins;
    int requestedPeriodFrames = 0;

    bootstrapAudioMidi(platform, settings, utility, map, paths, settingsFile, audio, format, testTone, converter, engine,
                       samples, document, scratchBus, busPtr, extAudio, midi, keys, keysSaved, plugins, clapLibraries,
                       requestedPeriodFrames);

    crashContext = "running";
    const bool guiEnabled = boot::get(settings, "gui", "1") != "0";
    LoopOptions loopOptions;
    loopOptions.runSeconds = boot::getNumber(settings, "run_seconds", 0.0);
    const auto renderPref = boot::get(settings, "render", platform.caps().analogLoop ? "gles2" : "soft");
    loopOptions.backend = renderPref == "gles2" ? hal::RenderBackend::Gles2 : hal::RenderBackend::Soft;
    if (guiEnabled && loopOptions.runSeconds == 0.0)
        loopOptions.idleFrameHz = 12.0;
    Loop loop(platform, loopOptions, &termination);

    utility.attachProject(busPtr);
    UtilitySync utilitySync(engine->bridge(), utility, busPtr); // the strip's USER sets, metronome volume, …
    ControllerHost controllers(midi.get(), utility);
    // KEYBOARD MAP already restored inside bootstrapAudioMidi.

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
    DevConsole console;
    bool standbyWithoutWrites = false; // SWITCH OFF chosen: the next request skips the writes
    bool skippedStandbyWrites = false;  // set once SWITCH OFF succeeds so shutdown skips the stick's telemetry
    bool idleInhibited = false;         // the screensaver is held off while the transport runs (plan §13.2 Power)
    double volumesAtMs = 0.0;
    std::uint64_t lastLimiterRev = utility.revision();
    const bool consoleOn = boot::get(settings, "console") == "1" && ! app::isDevModeDisabled(settings);
    bool standbyByKey = false; // the request came from the POWER key (not AUTO STANDBY)
    // Everything a standby writes, each write checked: the plug-in states into the project, the unsaved changes and
    // the resume state (Document::prepareStandby), the preferences.
    std::function<base::Result<void>()> saveForStandby = [&]() -> base::Result<void>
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
    UiContext uiCtx{
        .platform = platform,
        .settings = settings,
        .utility = utility,
        .map = map,
        .paths = paths,
        .settingsFile = settingsFile,
        .audio = audio,
        .engine = engine,
        .samples = samples,
        .document = document,
        .bus = busPtr,
        .extAudio = extAudio,
        .midi = midi,
        .controllers = controllers,
        .keys = keys,
        .keysSaved = keysSaved,
        .plugins = plugins,
        .strip = strip,
        .standby = standby,
        .systemMonitor = systemMonitor,
        .power = power,
        .console = console,
        .gui = gui,
        .loop = loop,
        .utilitySync = utilitySync,
        .saveForStandby = saveForStandby,
        .guiEnabled = guiEnabled,
        .idleFrameHz = loopOptions.idleFrameHz,
        .requestedPeriodFrames = requestedPeriodFrames,
        .activeScreenId = activeScreenId,
        .screenBuf = screenBuf,
        .screenSlot = screenSlot,
        .prevScreenData = prevScreenData,
        .lastTelemetryMs = lastTelemetryMs,
        .lastLogSyncMs = lastLogSyncMs,
        .prevDspMode = prevDspMode,
        .prevWindowXruns = prevWindowXruns,
        .prevWindowAuxDrops = prevWindowAuxDrops,
        .prevWindowCaptureGaps = prevWindowCaptureGaps,
        .lastSampledLoad = lastSampledLoad,
        .lastSampledXruns = lastSampledXruns,
        .audioLostLogged = audioLostLogged,
        .prevSyncFailed = prevSyncFailed,
        .prevRtDropped = prevRtDropped,
        .volumesAtMs = volumesAtMs,
        .idleInhibited = idleInhibited,
        .lastLimiterRev = lastLimiterRev,
        .consoleOn = consoleOn,
        .standbyByKey = standbyByKey,
        .standbyWithoutWrites = standbyWithoutWrites,
        .skippedStandbyWrites = skippedStandbyWrites,
    };
    bootstrapUi(uiCtx);

    // Every control event from the loop (panel, keyboard map, the board's strip). The unit's POWER key (a platform with
    // a standby) asks for the standby, which the frame hook runs. Elsewhere Control::Power goes to the GUI like any key
    // (nothing binds it).
    const bool powerKey = platform.caps().standby;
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

    console.add("quit", "quit the program", [&](std::string_view) { loop.quit(); return std::string("bye\n"); });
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
    console.add("devices", "list the audio devices", [&](std::string_view) { std::string out; for (const auto& d : platform.audio().list()) out += d.id + "  " + d.name + "\n"; return out; });
    console.add("midi", "the MIDI ports", [&](std::string_view) { return midi ? midi->describe() : app::boot::describeMidi(platform); });
    console.add("doc", "the open project", [&](std::string_view) { return document ? document->describe() : std::string("no document\n"); });
    console.add("save", "save the project", [&](std::string_view) {
        if (!document) return std::string("no document\n");
        const auto r = document->save();
        return r ? "saved " + document->bundle().string() + "\n" : r.error().message + "\n"; });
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
    console.add("shot", "shot <file.ppm>: write the last GUI frame", [&](std::string_view file) { if (!gui) return std::string("no GUI\n"); return gui->writeScreenshot(std::string(file)) ? std::string("ok\n") : std::string("failed\n"); });
    console.add("threads", "the thread map in use", [&](std::string_view) { return map.describe() + "\n"; });
    console.add("log", "log <debug|info|warn|error>: set the log level", [&](std::string_view level) { log.setLevel(app::boot::levelFrom(std::string(level))); return std::string("ok\n"); });
    if (consoleOn)
        if (auto r = console.start(map); !r)
            APP_LOG_WARN("console", "%s", r.error().message.c_str());
    loop.setFrameHook([&] { frameTick(uiCtx); });

    const auto result = loop.run();
    // The boot menu switches the unit off only on the receipt and exit status 76 (a signal since then: a plain quit).
    const bool powerOff = standby.ready() && result.signal == 0;
    if (powerOff)
        platform.power().muteOutputs(true); // silent before anything stops: no click when the power goes
    if (const auto shot = boot::get(settings, "screenshot"); gui && ! shot.empty())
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
    utility.flush();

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
    testTone.reset();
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
