#include "app/Bootstrap.h"

#include "app/ControllerHost.h"
#include "app/DevConsole.h"
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/ExtAudioHost.h"
#include "app/PowerHost.h"
#include "audio/bridge/MasterRateConverter.h"
#include "app/GuiHost.h"
#include "app/MidiHost.h"
#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "app/SampleVolumes.h"
#include "app/StripLive.h"
#include "app/Loop.h"
#include "app/Settings.h"
#include "app/TestTone.h"
#include "app/UtilitySync.h"
#include "base/Log.h"
#include "base/os/Cpu.h"
#include "base/os/Os.h"
#include "base/os/Process.h"
#include "base/os/Signals.h"
#include "base/os/Thread.h"
#include "base/os/Time.h"
#include "base/simd/F32x4.h"
#include "base/threads/Spawn.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <cstdio>
#include <string>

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
    return r.ec == std::errc {} ? v : fallback;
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
    if (! paths.logs.empty() && settings.contains("log_file"))
        log.openFile(get(settings, "log_file") == "1" ? paths.logs + "/livesp16.log" : get(settings, "log_file"));

    APP_LOG_INFO("app", "livesp16 %s on %s: %s", APP_VERSION, base::os::osName(), platform.describe().c_str());
    APP_LOG_INFO("app", "cpu: %s, %d cores, simd %s", base::os::cpuModel().c_str(), base::os::coreCount(),
                 base::simd::backendName());

    if (settings.contains("list_audio"))
    {
        listAudio(platform);
        return 0;
    }
    if (settings.contains("list_midi"))
    {
        std::fputs(describeMidi(platform).c_str(), stdout);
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
        text = nl == std::string_view::npos ? std::string_view {} : text.substr(nl + 1);
    }
    APP_LOG_DEBUG("tuning", "thread map: %s", map.describe().c_str());

    // The UTILITY settings (machine preferences; the project-stored ones through the bus), shared by the GUI and the
    // subsystems that follow them (read before the audio opens: AFS RETURN asks for inputs).
    const auto settingsFile = paths.data.empty() || get(settings, "document", "1") == "0"
                                  ? std::filesystem::path {}
                                  : std::filesystem::path(paths.data) / "System" / "settings.txt"; // document=0: none
    SettingsValues utility(settingsFile);

    // Audio.
    hal::AudioRequest request;
    request.id = get(settings, "audio_device", defaultAudioDevice(platform));
    request.rate = getNumber(settings, "audio_rate", 44100.0);
    if (settings.contains("audio_period"))
        request.periodFrames = static_cast<int>(getNumber(settings, "audio_period", 256));
    else
    {
        constexpr int kBufferFrames[] = {64, 128, 256, 512};
        const float bufChoice = utility.get("audio.bufferSize", 2.0f);
        const int idx = std::isfinite(bufChoice) ? std::clamp(static_cast<int>(std::lround(bufChoice)), 0, 3) : 2;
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
                       [&document]
                       { return document ? document->bundle() : std::filesystem::path {}; });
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
    // A master off 44.1 kHz (a 48 kHz-only card, a JACK server at 48/96 kHz) gets the fixed-ratio converter in front of
    // the engine (plan §8.6), which then runs at 44.1 kHz as everywhere.
    std::unique_ptr<audio::MasterRateConverter> converter;
    const bool convert = audio && audio::MasterRateConverter::needed(format.rate);
    // Without a device the engine still runs the model (the GUI's state), only not the sound.
    // The unit's own codecs (a device with the analog filter loop) carry PHONES, FILTER SEND and the return too.
    const auto channelMap = audio && audio->analogLoop() != nullptr ? EngineHost::ChannelMap::UnitCodecs
                                                                    : EngineHost::ChannelMap::Desktop;
    engine = std::make_unique<EngineHost>(audio ? format.outputChannels : 2, audio ? format.inputChannels : 0,
                                          convert ? base::kEngineRate : (audio ? format.rate : request.rate),
                                          channelMap);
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
        hal::AudioCallback& callback = toneHz > 0   ? static_cast<hal::AudioCallback&>(tone)
                                       : converter ? static_cast<hal::AudioCallback&>(*converter)
                                                   : *engine;
        if (auto started = audio->start(callback))
        {
            APP_LOG_INFO("audio", "%s: %.0f Hz, %d frames x %d, in %d out %d", audio->info().name.c_str(),
                         format.rate, format.periodFrames, format.periods, format.inputChannels, format.outputChannels);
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
    LoopOptions loopOptions;
    loopOptions.runSeconds = getNumber(settings, "run_seconds", 0.0);
    const auto renderPref = get(settings, "render", platform.caps().analogLoop ? "gles2" : "soft");
    loopOptions.backend = renderPref == "gles2" ? hal::RenderBackend::Gles2 : hal::RenderBackend::Soft;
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
        // <data>/Plugins first (PR #16's folder; on the unit the data folder is on the stick), then the CLAP paths.
        if (! paths.data.empty())
        {
            const auto folder = std::filesystem::path(paths.data) / "Plugins";
            std::error_code ec;
            std::filesystem::create_directories(folder, ec);
            o.installFolder = folder.string();
            o.searchPaths.insert(o.searchPaths.begin(), o.installFolder);
        }
        if (! settingsFile.empty())
            o.scan.cacheFile = (settingsFile.parent_path() / "plugin-scan.cache").string();
        plugins = std::make_unique<PluginHost>(
            clapLibraries, engine->bridge(), engine->engine().sampleRate(), bus,
            [&document] { return document ? document->bundle() : std::filesystem::path {}; }, std::move(o));
    }

    // The GUI (gui=0: none, the loop's plain frame).
    StripLive strip; // the strip's live contact, for TOUCH STRIP SETTING
    // SCREEN SAVER / AUTO STANDBY / LCD BRIGHTNESS (declared before the GUI, which calls it).
    PowerHost power(&platform, &utility, static_cast<double>(base::os::monotonicNs()) / 1e6);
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
        {}, // USB MASS STORAGE MODE: not on these platforms yet
    });
    bool powerOff = false;
    std::unique_ptr<GuiHost> gui;
    if (get(settings, "gui", "1") != "0")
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
        context.analogLoop = audio ? audio->analogLoop() : nullptr;
        context.audio = audio.get();
        if (const auto stick = base::os::environment("BOOTMENU_STICK"); stick && ! stick->empty())
            context.exitToBootmenu = [&loop, &powerOff]
            {
                APP_LOG_INFO("app", "EXIT TO BOOTMENU: saving and returning to menu");
                powerOff = false;
                loop.quit();
            };
        gui = std::make_unique<GuiHost>(bus, engine.get(), atlasDirectory(settings), settingsFile, context);
        const auto now = [] { return static_cast<double>(base::os::monotonicNs()) / 1e6; };
        if (extAudio)
            extAudio->setNotice([&gui](const std::string& text) { gui->shell().showToast(text); });
        loop.setTouchHook([&gui, now](const hal::TouchEvent& t) { gui->touch(t, now()); });
        loop.setDrawHook([&gui, now](hal::RenderSurface& s) { return gui->frame(s, now()); });
    }

    // Every control event from the loop (panel, keyboard map, the board's strip). The unit's POWER key (a platform with
    // a standby) ends the program: the shut-down below saves everything, then answers the panel with the standby
    // handshake. Elsewhere Control::Power goes to the GUI like any key (nothing binds it).
    const bool powerKey = platform.caps().standby;
    loop.setControlHook(
        [&gui, &strip, &loop, &powerOff, powerKey](const hal::ControlEvent& e)
        {
            if (powerKey && e.control == hal::Control::Power && e.kind == hal::ControlEvent::Kind::Press)
            {
                APP_LOG_INFO("app", "POWER key: saving, then standby");
                powerOff = true;
                loop.quit();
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
    console.add("quit", "quit the program", [&](std::string_view) {
        loop.quit();
        return std::string("bye\n");
    });
    console.add("audio", "the audio device and its counters", [&](std::string_view) {
        if (! audio)
            return std::string("no audio device\n");
        const auto s = audio->stats();
        char text[256];
        std::snprintf(text, sizeof text, "%s: %.0f Hz, %d x %d, periods %llu, xruns %llu, load %.1f %%%s\n",
                      audio->info().id.c_str(), audio->format().rate, audio->format().periodFrames,
                      audio->format().periods, static_cast<unsigned long long>(s.periods),
                      static_cast<unsigned long long>(s.xruns), static_cast<double>(s.load) * 100.0, audio->lost() ? " (lost)" : "");
        return std::string(text);
    });
    base::os::ProcStatSample prevCpuStat {};
    bool hasPrevCpuStat = base::os::readProcStat(prevCpuStat);
    console.add("cpu", "audio DSP load and per-core CPU usage", [&](std::string_view) {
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
        base::os::ProcStatSample cur {};
        if (base::os::readProcStat(cur))
        {
            if (! hasPrevCpuStat)
            {
                prevCpuStat = cur;
                hasPrevCpuStat = true;
            }
            const auto loads = base::os::computeCoreLoads(prevCpuStat, cur);
            prevCpuStat = cur;
            std::snprintf(buf, sizeof buf, ", total %d%%", loads.overall);
            out += buf;
            for (int i = 0; i < loads.count; ++i)
            {
                std::snprintf(buf, sizeof buf, " C%d:%d%%", i, loads.percent[static_cast<std::size_t>(i)]);
                out += buf;
            }
        }
        out += '\n';
        return out;
    });
    console.add("devices", "list the audio devices", [&](std::string_view) {
        std::string out;
        for (const auto& d : platform.audio().list())
            out += d.id + "  " + d.name + "\n";
        return out;
    });
    console.add("midi", "the MIDI ports", [&](std::string_view) {
        return midi ? midi->describe() : describeMidi(platform);
    });
    console.add("doc", "the open project", [&](std::string_view) {
        return document ? document->describe() : std::string("no document\n");
    });
    console.add("save", "save the project", [&](std::string_view) {
        if (! document)
            return std::string("no document\n");
        const auto r = document->save();
        return r ? "saved " + document->bundle().string() + "\n" : r.error().message + "\n";
    });
    console.add("engine", "the engine's sync counters", [&](std::string_view) {
        const auto st = engine->sync().stats();
        const auto f = engine->feed();
        char text[256];
        std::snprintf(text, sizeof text,
                      "blocks %llu, %s, %.2f bpm, scene %d pattern %d, dsp=%d; sent params %llu scenes %llu patterns %llu "
                      "failed %llu\n",
                      static_cast<unsigned long long>(f.blocks), f.playing ? "playing" : "stopped",
                      static_cast<double>(f.bpm), f.scene + 1, f.pattern + 1,
                      engine->dspHelperActive() ? 1 : 0,
                      static_cast<unsigned long long>(st.params), static_cast<unsigned long long>(st.scenes),
                      static_cast<unsigned long long>(st.patterns), static_cast<unsigned long long>(st.failed));
        return std::string(text);
    });
    console.add("shot", "shot <file.ppm>: write the last GUI frame", [&](std::string_view file) {
        if (! gui)
            return std::string("no GUI\n");
        return gui->writeScreenshot(std::string(file)) ? std::string("ok\n") : std::string("failed\n");
    });
    console.add("threads", "the thread map in use", [&](std::string_view) { return map.describe() + "\n"; });
    console.add("log", "log <debug|info|warn|error>: set the log level", [&](std::string_view level) {
        log.setLevel(levelFrom(std::string(level)));
        return std::string("ok\n");
    });
    const bool consoleOn = get(settings, "console") == "1";
    if (consoleOn)
        if (auto r = console.start(map); ! r)
            APP_LOG_WARN("console", "%s", r.error().message.c_str());
    bool idleInhibited = false; // the screensaver is held off while the transport runs (plan §13.2 Power)
    loop.setFrameHook(
        [&]
        {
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
            // Controller ports first: their taps follow into this frame's MIDI settings.
            controllers.frame([&gui, &strip, nowMs](const hal::ControlEvent& e) {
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
        });

    const auto result = loop.run();
    if (const auto shot = get(settings, "screenshot"); gui && ! shot.empty())
    {
        if (gui->writeScreenshot(shot))
            APP_LOG_INFO("gui", "screenshot %s", shot.c_str());
        else
            APP_LOG_WARN("gui", "screenshot %s: no frame or not writable", shot.c_str());
    }
    console.stop();
    crashContext = "shut-down";
    if (plugins)
        plugins->save(); // the changed plug-in states, recorded in the project before it is autosaved
    if (document)
        document->shutdown(); // quit, window closed or a termination signal: unsaved changes are autosaved
    if (powerOff)
    {
        // Everything is saved: the outputs mute, the file systems sync and the panel's microcontroller is told it may
        // cut the power (plan §13.1). The panel link still runs here (before panel->stop()).
        if (auto r = platform.power().enterStandby(); ! r)
            APP_LOG_WARN("app", "standby: %s", r.error().message.c_str());
    }

    if (auto* s = platform.strip())
        s->stop();
    if (idleInhibited)
        platform.power().inhibitIdle(false);
    if (auto* panel = platform.panel())
        panel->stop();
    if (audio)
    {
        const auto s = audio->stats();
        audio->stop();
        APP_LOG_INFO("audio", "stopped after %llu periods, %llu xruns", static_cast<unsigned long long>(s.periods),
                     static_cast<unsigned long long>(s.xruns));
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
    engine.reset();
    APP_LOG_INFO("app", "quit (%s) after %llu frames",
                 result.signal != 0 ? "signal" : (result.windowClosed ? "window closed" : "done"),
                 static_cast<unsigned long long>(result.frames));
    platform.tuning().restore();
    log.drainRealtime();
    log.sync();
    return 0;
}
} // namespace app
