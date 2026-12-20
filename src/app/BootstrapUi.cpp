#include "BootstrapInternal.h"

#include "app/SampleVolumes.h"
#include "base/Log.h"
#include "base/Thresholds.h"
#include "base/os/Os.h"
#include "base/os/Signals.h"
#include "domain/SystemSettings.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace app
{
void bootstrapUi(UiContext& ctx)
{
    auto& platform = ctx.platform;
    auto& settings = ctx.settings;
    auto& utility = ctx.utility;
    auto& paths = ctx.paths;
    auto& audio = ctx.audio;
    auto& engine = ctx.engine;
    auto& samples = ctx.samples;
    auto& document = ctx.document;
    auto& bus = *ctx.bus;
    auto& extAudio = ctx.extAudio;
    auto& midi = ctx.midi;
    auto& controllers = ctx.controllers;
    auto& keys = ctx.keys;
    auto& plugins = ctx.plugins;
    auto& strip = ctx.strip;
    auto& power = ctx.power;
    auto& gui = ctx.gui;
    auto& settingsFile = ctx.settingsFile;
    auto& loop = ctx.loop;
    auto& lastSampledLoad = ctx.lastSampledLoad;
    auto& lastSampledXruns = ctx.lastSampledXruns;
    auto& log = base::Log::instance();

    if (ctx.guiEnabled)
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
        gui = std::make_unique<GuiHost>(bus, engine.get(), boot::atlasDirectory(settings), settingsFile, context);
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
        if (ctx.idleFrameHz > 0.0)
            loop.setIdlePredicate(
                [&gui, &engine] { return gui && gui->idle() && (! engine || ! engine->feed().playing); });
        gui->shell().setDspLoadSource(
            [&lastSampledLoad, &lastSampledXruns]
            {
                return gui::Shell::DspLoad {lastSampledLoad, lastSampledXruns};
            });
    }
}

void frameTick(UiContext& ctx)
{
    auto& platform = ctx.platform;
    auto& utility = ctx.utility;
    auto& paths = ctx.paths;
    auto& audio = ctx.audio;
    auto& engine = ctx.engine;
    auto& samples = ctx.samples;
    auto& document = ctx.document;
    auto& bus = *ctx.bus;
    auto& extAudio = ctx.extAudio;
    auto& midi = ctx.midi;
    auto& controllers = ctx.controllers;
    auto& keys = ctx.keys;
    auto& keysSaved = ctx.keysSaved;
    auto& plugins = ctx.plugins;
    auto& strip = ctx.strip;
    auto& standby = ctx.standby;
    auto& systemMonitor = ctx.systemMonitor;
    auto& power = ctx.power;
    auto& console = ctx.console;
    auto& gui = ctx.gui;
    auto& loop = ctx.loop;
    auto& utilitySync = ctx.utilitySync;
    auto& saveForStandby = ctx.saveForStandby;
    const int requestedPeriodFrames = ctx.requestedPeriodFrames;
    auto& activeScreenId = ctx.activeScreenId;
    auto& screenBuf = ctx.screenBuf;
    auto& screenSlot = ctx.screenSlot;
    auto& prevScreenData = ctx.prevScreenData;
    auto& lastTelemetryMs = ctx.lastTelemetryMs;
    auto& lastLogSyncMs = ctx.lastLogSyncMs;
    auto& prevDspMode = ctx.prevDspMode;
    auto& prevWindowXruns = ctx.prevWindowXruns;
    auto& prevWindowAuxDrops = ctx.prevWindowAuxDrops;
    auto& prevWindowCaptureGaps = ctx.prevWindowCaptureGaps;
    auto& lastSampledLoad = ctx.lastSampledLoad;
    auto& lastSampledXruns = ctx.lastSampledXruns;
    auto& audioLostLogged = ctx.audioLostLogged;
    auto& prevSyncFailed = ctx.prevSyncFailed;
    auto& prevRtDropped = ctx.prevRtDropped;
    auto& volumesAtMs = ctx.volumesAtMs;
    auto& idleInhibited = ctx.idleInhibited;
    auto& lastLimiterRev = ctx.lastLimiterRev;
    auto& consoleOn = ctx.consoleOn;
    auto& standbyByKey = ctx.standbyByKey;
    auto& standbyWithoutWrites = ctx.standbyWithoutWrites;
    auto& skippedStandbyWrites = ctx.skippedStandbyWrites;
    auto& log = base::Log::instance();
    (void) consoleOn;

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
            utility.flushIfDue(nowMs);
            if (const auto rev = utility.revision(); rev != lastLimiterRev)
            {
                lastLimiterRev = rev;
                if (auto* analog = audio ? audio->analogLoop() : nullptr)
                    analog->setLimiter(utility.get(domain::system::kHwLimiterKey, 0) >= 0.5f);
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
                snap.periodFrames = audio ? audio->format().periodFrames : requestedPeriodFrames;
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
                        st.cpuHigh = (dspPct >= base::kCpuHighDspPercent || xrunInWindow);
                        break;
                    case 2:
                        st.cpu.format("CPU %d%%", cpuPct);
                        st.cpuHigh = (cpuPct >= base::kCpuHighCpuPercent);
                        break;
                    case 3:
                        st.cpu.format("DSP %d%% CPU %d%%", dspPct, cpuPct);
                        st.cpuHigh = (dspPct >= base::kCpuHighDspPercent || xrunInWindow ||
                                      cpuPct >= base::kCpuHighCpuPercent);
                        break;
                    default:
                        st.cpu.set({});
                        st.cpuHigh = false;
                        break;
                }
            }
}
} // namespace app
