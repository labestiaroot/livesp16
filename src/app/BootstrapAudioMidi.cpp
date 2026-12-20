#include "BootstrapInternal.h"

#include "app/TestTone.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace app
{
namespace
{
const char* defaultAudioDevice(const hal::Platform& platform)
{
    return platform.id() == "headless" ? "null" : "default";
}
} // namespace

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
                        int& requestedPeriodFrames)
{
    // Audio.
    hal::AudioRequest request;
    request.id = boot::get(settings, "audio_device", defaultAudioDevice(platform));
    request.rate = boot::getNumber(settings, "audio_rate", 44100.0);
    if (settings.contains("audio_period"))
        request.periodFrames = static_cast<int>(boot::getNumber(settings, "audio_period", 256));
    else
    {
        constexpr int kBufferFrames[] = {64, 128, 256, 512};
        const int defaultBufIdx = platform.caps().analogLoop ? 1 : 2;
        const float bufChoice = utility.get("audio.bufferSize", 0);
        const int idx = std::isfinite(bufChoice) ? std::clamp(static_cast<int>(std::lround(bufChoice)), 0, 3) : defaultBufIdx;
        request.periodFrames = kBufferFrames[idx];
    }
    request.periods = static_cast<int>(boot::getNumber(settings, "audio_periods", 3));
    // Inputs: on the unit (a board with LINE IN) all of them (LINE IN, the filter's return); on a desktop (a
    // microphone) only when asked for.
    const bool boardInputs = platform.board().has(hal::InputPort::LineIn) && platform.board().analogLoop;
    // On a computer the analog filter's return (UTILITY AFS RETURN with AFS SEND, both set) needs them too.
    const bool loopInputs = utility.get("audio.in.afsReturn", 0) > 0.5f && utility.get("audio.out.afsSend", 0) > 0.5f;
    request.inputChannels = static_cast<int>(boot::getNumber(settings, "audio_inputs", boardInputs || loopInputs ? -1 : 0));
    request.outputChannels = static_cast<int>(boot::getNumber(settings, "audio_outputs", -1));
    requestedPeriodFrames = request.periodFrames;
    // The device callback: the engine, or a sine for a quick output check (test_tone=<Hz>).
    const double toneHz = boot::getNumber(settings, "test_tone", 0.0);
    if (toneHz > 0.0)
        testTone = std::make_unique<TestTone>(toneHz);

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

    if (auto* panel = platform.panel())
        if (auto r = engine->attachPanel(*panel); ! r) // the pads' fast path to the engine (plan §7.3)
            APP_LOG_WARN("input", "panel: %s", r.error().message.c_str());

    // The document: the last project (resume), autosave, the save at shutdown. Every applied change reaches the engine
    // (EngineSync), the opened project first. Without a document (document=0): a new project in a bare command bus.
    const auto engineHook = [&](edit::CommandBus& bus)
    {
        bus.setApplyHook([sync = &engine->sync()](const edit::ChangeSet& c, const model::Project& p)
                         { sync->apply(c, p); });
    };
    if (boot::get(settings, "document", "1") != "0" && ! paths.data.empty())
    {
        const bool resumeDefault = utility.get("project.resume", 0) >= 0.5f;
        const bool autosaveDefault = utility.get("settings.autosave", 0) >= 0.5f;
        // AUTOSAVE: 0 = OFF, 1 = 60 s, 2 = 300 s.
        const int autosaveMode = static_cast<int>(std::lround(utility.get("settings.autosave", 0)));
        Document::Config dc;
        dc.dataDir = paths.data;
        dc.resume = boot::get(settings, "resume", resumeDefault ? "1" : "0") != "0";
        dc.autosave = boot::get(settings, "autosave", autosaveDefault ? "1" : "0") != "0";
        dc.autosaveIdleMs = boot::getNumber(settings, "autosave_interval", autosaveMode == 2 ? 300.0 : 60.0) * 1000.0;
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
    busPtr = &bus;
    if (! document)
        engineHook(bus);
    if (engine->sync().stats().scenes == 0) // start() opened nothing through the bus: install the project as it is
        engine->sync().installProject(bus.project());

    if (audio && toneHz <= 0.0)
    {
        const std::string dspPref = boot::get(settings, "dsp_threads", base::os::coreCount() >= 2 ? "1" : "0");
        if (dspPref != "0")
        {
            const bool ok = engine->startDspHelper(map);
            APP_LOG_INFO("audio", "dsp fork-join helper: %s", ok ? "active (Role::Dsp)" : "disabled (fallback)");
        }
    }

    if (audio)
    {
        hal::AudioCallback& callback = testTone    ? static_cast<hal::AudioCallback&>(*testTone)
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

    // The external audio interface as a secondary of the master device (only with a master).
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
    if (boot::get(settings, "midi", "1") != "0")
        midi = std::make_unique<MidiHost>(platform.midi(), *engine, map, utility, &bus);
    // KEYBOARD MAP: the user's key bindings live in the preferences.
    keys = platform.keyBindings();
    if (keys != nullptr)
        keys->restore(utility.text("keyboard.map"));
    keysSaved = keys != nullptr ? keys->revision() : 0;

    // PLUGIN tracks' CLAP plug-ins (plugins=0: none). The scan runs when the first PLUGIN track needs it.
    if (boot::get(settings, "plugins", "1") != "0")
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
            std::vector<std::string> searchPaths;
            searchPaths.reserve(o.searchPaths.size() + 1);
            searchPaths.push_back(o.installFolder);
            for (auto& existing : o.searchPaths)
                searchPaths.push_back(std::move(existing));
            o.searchPaths = std::move(searchPaths);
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
}
} // namespace app
