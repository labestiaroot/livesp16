#include "params/Ids.h"

#include <array>

namespace params
{
namespace
{
struct SettingMeta
{
    SettingId id;
    std::string_view key;
    std::string_view label;
};

constexpr std::array<SettingMeta, kSettingCount> kSettings = {{
    {SettingId::MidiInClock, "midi.in.clock", "CLOCK"},
    {SettingId::MidiInStartStop, "midi.in.startStop", "START/STOP/CONTINUE"},
    {SettingId::MidiInNoteCc, "midi.in.noteCc", "NOTE/CC"},
    {SettingId::MidiInSongPosition, "midi.in.songPosition", "SONG POSITION"},
    {SettingId::MidiOutClock, "midi.out.clock", "CLOCK"},
    {SettingId::MidiOutStartStop, "midi.out.startStop", "START/STOP/CONTINUE"},
    {SettingId::MidiOutNoteCc, "midi.out.noteCc", "NOTE/CC"},
    {SettingId::MidiOutSongPosition, "midi.out.songPosition", "SONG POSITION"},
    {SettingId::MidiInChannel, "midi.in.channel", "RECEIVE CH"},
    {SettingId::MidiOutChannel, "midi.out.channel", "SEND CH"},
    {SettingId::MidiSyncSource, "midi.syncSource", "SYNC SOURCE"},
    {SettingId::MidiSyncPort, "midi.syncPort", "SYNC PORT"},
    {SettingId::MidiClockLoss, "midi.clockLoss", "CLOCK LOSS"},
    {SettingId::MidiClockWhileStopped, "midi.clockWhileStopped", "CLOCK WHILE STOPPED"},
    {SettingId::MidiOutLatency, "midi.outLatency", "OUTPUT LATENCY"},
    {SettingId::MidiPortIn, "midi.portIn", "IN"},
    {SettingId::MidiPortMode, "midi.portMode", "PORT MODE"},
    {SettingId::MidiCcResend, "midi.ccResend", "CC RESEND"},
    {SettingId::MidiPortOffset, "midi.portOffset", "PORT OFFSET"},
    {SettingId::SettingsLinkStartStop, "settings.linkStartStop", "LINK SETTING"},
    {SettingId::PdjlMaster, "pdjl.master", "MASTER PLAYER"},
    {SettingId::PdjlSyncMode, "pdjl.syncMode", "PRO DJ LINK SYNC SETTING"},
    {SettingId::PdjlAllowAllPlayers, "pdjl.allowAllPlayers", "ALLOW ALL PLAYERS"},
    {SettingId::PdjlLatency, "pdjl.latency", "PDJL LATENCY"},
    {SettingId::SyncAudioOffset, "sync.audioOffset", "AUDIO IN OFFSET"},
    {SettingId::SyncAudioSource, "sync.audioSource", "AUDIO IN SOURCE"},
    {SettingId::PadsVelocity, "pads.velocity", "PAD VELOCITY"},
    {SettingId::PadsVelocityCurve, "pads.velocityCurve", "PAD CURVE"},
    {SettingId::PadsThreshold, "pads.threshold", "PAD THRESHOLD"},
    {SettingId::PadsSensitivity, "pads.sensitivity", "PAD SENSITIVITY"},
    {SettingId::PadsModeSelectResponse, "pads.modeSelectResponse", "PAD MODE SELECT RESPONSE"},
    {SettingId::TransportMetronomeMonitor, "transport.metronomeMonitor", "METRONOME MONITOR"},
    {SettingId::TransportMetronomeVolume, "transport.metronomeVolume", "METRONOME VOLUME"},
    {SettingId::TransportPreCount, "transport.preCount", "PRE-COUNT"},
    {SettingId::TransportNudgeAmount, "transport.nudgeAmount", "NUDGE AMOUNT"},
    {SettingId::LampsBrightness, "lamps.brightness", "PAD/BUTTON BRIGHTNESS"},
    {SettingId::LampsMutedBrightness, "lamps.mutedBrightness", "MUTE LED BRIGHTNESS"},
    {SettingId::SystemLcdBrightness, "system.lcdBrightness", "LCD BRIGHTNESS"},
    {SettingId::SystemScreenSaver, "system.screenSaver", "SCREEN SAVER"},
    {SettingId::SystemAutoStandby, "system.autoStandby", "AUTO STANDBY"},
    {SettingId::PlaybackSequenceFollow, "playback.sequenceFollow", "SEQUENCE FOLLOW"},
    {SettingId::SystemDeveloperMode, "system.developerMode", "DEVELOPER MODE"},
    {SettingId::SceneBpmPolicy, "scene.bpmPolicy", "SCENE BPM"},
    {SettingId::ProjectResume, "project.resume", "RESUME"},
    {SettingId::SettingsAutosave, "settings.autosave", "AUTOSAVE"},
    {SettingId::UiTheme, "ui.theme", "THEME"},
    {SettingId::UiScale, "ui.scale", "UI SCALE"},
    {SettingId::UiEnvAutoZoom, "ui.envAutoZoom", "AMP ENV AUTO ZOOM"},
    {SettingId::UiShowDsp, "ui.showDsp", "DSP / CPU USAGE"},
    {SettingId::TouchPickupMode, "touch.pickupMode", "TOUCH PICKUP"},
    {SettingId::WaveformStyle, "display.waveformStyle", "WAVEFORM STYLE"},
    {SettingId::ScrollNames, "display.scrollNames", "SCROLL NAMES"},
    {SettingId::SceneSwitchMode, "scene.switchMode", "SWITCH MODE"},
    {SettingId::ArrangementLoop, "arrangement.loop", "ARRANGEMENT END"},
    {SettingId::RibbonApplyTo, "ribbon.applyTo", "STRIP ACTS ON"},
    {SettingId::RibbonRepeatZones, "ribbon.repeatZones", "REPEAT ZONES"},
    {SettingId::RibbonRepeatPriority, "ribbon.repeatPriority", "REPEAT PRIORITY"},
    {SettingId::FxRestartLfoOnPlay, "fx.restartLfoOnPlay", "RESTART FX LFOS ON PLAY"},
    {SettingId::ExtEnabled, "ext.enabled", "SIXTEEN EXTENSIONS"}, // lint-ok: v1's preference key of SIXTEEN EXTENSIONS
    {SettingId::AudioHybrid, "audio.hybrid", "HYBRID"},
    {SettingId::AudioBufferSize, "audio.bufferSize", "BUFFER SIZE"},
    {SettingId::AudioParityMode, "audio.parityMode", "PARITY MODE"},
    {SettingId::AudioMasterLimiter, "audio.masterLimiter", "MASTER LIMITER"},
    {SettingId::AudioOutputTrim, "audio.outputTrim", "OUTPUT TRIM"},
    {SettingId::AudioHwLimiter, "audio.hwLimiter", "ANALOG INPUT LIMITER"},
    {SettingId::LiveInputLatency, "live.inputLatency", "INPUT LATENCY"},
    {SettingId::SamplingPreRoll, "sampling.preRoll", "SAMPLING PRE-ROLL"},
    {SettingId::AudioStretchBackend, "audio.stretchBackend", "STRETCH ENGINE"},
    {SettingId::AudioOutMain, "audio.out.main", "MAIN"},
    {SettingId::AudioOutAssign34, "audio.out.assign34", "ASSIGN 3/4"},
    {SettingId::AudioOutAssign56, "audio.out.assign56", "ASSIGN 5/6"},
    {SettingId::AudioOutAssign78, "audio.out.assign78", "ASSIGN 7/8"},
    {SettingId::AudioOutPhones, "audio.out.phones", "HEADPHONES"},
    {SettingId::AudioOutAfsSend, "audio.out.afsSend", "AFS SEND"},
    {SettingId::AudioInAfsReturn, "audio.in.afsReturn", "AFS RETURN"},
    {SettingId::RibbonUserBottom, "ribbon.userBottom", "BOTTOM VALUE"},
    {SettingId::RibbonUserTop, "ribbon.userTop", "TOP VALUE"},
    {SettingId::BrowseSort, "browse.sort", "SORT"},
    {SettingId::BrowsePreview, "browse.preview", "PREVIEW"},
    {SettingId::BrowsePreviewVolume, "browse.previewVolume", "PREVIEW VOLUME"},
    {SettingId::BrowsePreviewMonitor, "browse.previewMonitor", "PREVIEW MONITOR"},
    {SettingId::BrowseLoadTo, "browse.loadTo", "LOAD TO"},
}};

struct RouteMeta
{
    RouteId id;
    std::string_view name;
};

constexpr std::array<RouteMeta, kRouteCount> kRoutes = {{
    {RouteId::Arranger, "arranger"},
    {RouteId::SceneManager, "sceneManager"},
    {RouteId::Mixer, "mixer"},
    {RouteId::BpmQuantize, "bpmQuantize"},
    {RouteId::XyFx, "xyfx"},
    {RouteId::Utility, "utility"},
    {RouteId::UtilityTouchStrip, "utility.touchStrip"},
    {RouteId::AudioInputs, "audio.inputs"},
    {RouteId::Project, "project"},
    {RouteId::Render, "render"},
    {RouteId::UtilityControllers, "utility.controllers"},
    {RouteId::UtilityKeyboardMap, "utility.keyboardMap"},
    {RouteId::Browse, "browse"},
    {RouteId::FxSlots, "fx.slots"},
    {RouteId::FxSelect, "fx.select"},
    {RouteId::FxPresets, "fx.presets"},
    {RouteId::FxLive, "fx.live"},
    {RouteId::DeviceChain, "device.chain"},
    {RouteId::DeviceMatrix, "device.matrix"},
    {RouteId::FxDeviceSlot, "fx.deviceSlot"},
    {RouteId::LfoTargets, "lfo.targets"},
    {RouteId::Motion, "motion"},
    {RouteId::FxPluginSelect, "fx.pluginSelect"},
    {RouteId::FxPlugin, "fx.plugin"},
    {RouteId::PluginPresets, "plugin.presets"},
    {RouteId::PluginPage, "plugin.page"},
    {RouteId::PluginSelect, "plugin.select"},
    {RouteId::Sampling, "sampling"},
    {RouteId::Sequence, "sequence"},
    {RouteId::Slices, "slices"},
    {RouteId::Samples, "samples"},
    {RouteId::MidiOutChannels, "midi.outChannels"},
}};

struct MeterBusMeta
{
    MeterBusId id;
    std::string_view name;
};

constexpr std::array<MeterBusMeta, kMeterBusCount> kMeterBuses = {{
    {MeterBusId::Master, "master"},
    {MeterBusId::Send, "send"},
    {MeterBusId::SendB, "sendB"},
    {MeterBusId::Headphone, "headphone"},
}};

consteval bool tablesAligned() noexcept
{
    for (std::size_t i = 0; i < kSettingCount; ++i)
        if (static_cast<std::size_t>(kSettings[i].id) != i)
            return false;
    for (std::size_t i = 0; i < kRouteCount; ++i)
        if (static_cast<std::size_t>(kRoutes[i].id) != i)
            return false;
    for (std::size_t i = 0; i < kMeterBusCount; ++i)
        if (static_cast<std::size_t>(kMeterBuses[i].id) != i)
            return false;
    return true;
}
static_assert(tablesAligned(), "Ids.cpp metadata tables must match enum class order");
} // namespace

std::string_view toString(SettingId id) noexcept
{
    const auto idx = static_cast<std::size_t>(id);
    return idx < kSettingCount ? kSettings[idx].key : std::string_view{};
}

std::string_view toString(RouteId id) noexcept
{
    const auto idx = static_cast<std::size_t>(id);
    return idx < kRouteCount ? kRoutes[idx].name : std::string_view{};
}

std::string_view toString(MeterBusId id) noexcept
{
    const auto idx = static_cast<std::size_t>(id);
    return idx < kMeterBusCount ? kMeterBuses[idx].name : std::string_view{};
}

std::optional<SettingId> settingIdFromString(std::string_view s) noexcept
{
    for (const auto& entry : kSettings)
        if (entry.key == s)
            return entry.id;
    // Legacy alias preserved for SettingsValues::load()/save() compatibility.
    if (s == "theme")
        return SettingId::UiTheme;
    return std::nullopt;
}

std::optional<RouteId> routeIdFromString(std::string_view s) noexcept
{
    for (const auto& entry : kRoutes)
        if (entry.name == s)
            return entry.id;
    return std::nullopt;
}

std::optional<MeterBusId> meterBusIdFromString(std::string_view s) noexcept
{
    for (const auto& entry : kMeterBuses)
        if (entry.name == s)
            return entry.id;
    return std::nullopt;
}

std::string_view settingLabel(SettingId id) noexcept
{
    const auto idx = static_cast<std::size_t>(id);
    return idx < kSettingCount ? kSettings[idx].label : std::string_view{};
}
} // namespace params
