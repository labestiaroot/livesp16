// Typed identifiers and single-source-of-truth string/label tables for UTILITY settings,
// UiRouter views, and EngineFeeds/Meter audio buses (PR-R1).
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace params
{
enum class SettingId : std::uint16_t
{
    // Project-stored MIDI switches and channel maps
    MidiInClock = 0,
    MidiInStartStop,
    MidiInNoteCc,
    MidiInSongPosition,
    MidiOutClock,
    MidiOutStartStop,
    MidiOutNoteCc,
    MidiOutSongPosition,
    MidiInChannel,
    MidiOutChannel,
    // MIDI / sync preferences
    MidiSyncSource,
    MidiSyncPort,
    MidiClockLoss,
    MidiClockWhileStopped,
    MidiOutLatency,
    MidiPortIn,
    MidiPortMode,
    MidiCcResend,
    MidiPortOffset,
    SettingsLinkStartStop,
    PdjlMaster,
    PdjlSyncMode,
    PdjlAllowAllPlayers,
    PdjlLatency,
    SyncAudioOffset,
    SyncAudioSource,
    // Pads, metronome, lamps
    PadsVelocity,
    PadsVelocityCurve,
    PadsThreshold,
    PadsSensitivity,
    PadsModeSelectResponse,
    TransportMetronomeMonitor,
    TransportMetronomeVolume,
    TransportPreCount,
    TransportNudgeAmount,
    LampsBrightness,
    LampsMutedBrightness,
    // Display and power
    SystemLcdBrightness,
    SystemScreenSaver,
    SystemAutoStandby,
    PlaybackSequenceFollow,
    SystemDeveloperMode,
    // Behaviour and display
    SceneBpmPolicy,
    ProjectResume,
    SettingsAutosave,
    UiTheme,
    UiScale,
    UiEnvAutoZoom,
    UiShowDsp,
    TouchPickupMode,
    WaveformStyle,
    ScrollNames,
    SceneSwitchMode,
    ArrangementLoop,
    RibbonApplyTo,
    RibbonRepeatZones,
    RibbonRepeatPriority,
    FxRestartLfoOnPlay,
    ExtEnabled,
    // Audio device
    AudioHybrid,
    AudioBufferSize,
    AudioParityMode,
    AudioMasterLimiter,
    AudioOutputTrim,
    AudioHwLimiter,
    LiveInputLatency,
    SamplingPreRoll,
    AudioStretchBackend,
    // Output channel map
    AudioOutMain,
    AudioOutAssign34,
    AudioOutAssign56,
    AudioOutAssign78,
    AudioOutPhones,
    AudioOutAfsSend,
    AudioInAfsReturn,
    // Touch strip user ranges
    RibbonUserBottom,
    RibbonUserTop,
    // Backend-owned browse preferences
    BrowseSort,
    BrowsePreview,
    BrowsePreviewVolume,
    BrowsePreviewMonitor,
    BrowseLoadTo,
    Count_
};

enum class RouteId : std::uint16_t
{
    Arranger = 0,
    SceneManager,
    Mixer,
    BpmQuantize,
    XyFx,
    Utility,
    UtilityTouchStrip,
    AudioInputs,
    Project,
    Render,
    UtilityControllers,
    UtilityKeyboardMap,
    Browse,
    FxSlots,
    FxSelect,
    FxPresets,
    FxLive,
    DeviceChain,
    DeviceMatrix,
    FxDeviceSlot,
    LfoTargets,
    Motion,
    FxPluginSelect,
    FxPlugin,
    PluginPresets,
    PluginPage,
    PluginSelect,
    Sampling,
    Sequence,
    Slices,
    Samples,
    MidiOutChannels,
    Count_
};

enum class MeterBusId : std::uint8_t
{
    Master = 0,
    Send,
    SendB,
    Headphone,
    Count_
};

inline constexpr std::size_t kSettingCount = static_cast<std::size_t>(SettingId::Count_);
inline constexpr std::size_t kRouteCount = static_cast<std::size_t>(RouteId::Count_);
inline constexpr std::size_t kMeterBusCount = static_cast<std::size_t>(MeterBusId::Count_);

std::string_view toString(SettingId id) noexcept;
std::string_view toString(RouteId id) noexcept;
inline std::string_view routeName(RouteId id) noexcept
{
    return toString(id);
}
std::string_view toString(MeterBusId id) noexcept;

std::optional<SettingId> settingIdFromString(std::string_view s) noexcept;
std::optional<RouteId> routeIdFromString(std::string_view s) noexcept;
std::optional<MeterBusId> meterBusIdFromString(std::string_view s) noexcept;

template <typename Id> std::optional<Id> fromString(std::string_view s) noexcept = delete;

template <> inline std::optional<SettingId> fromString<SettingId>(std::string_view s) noexcept
{
    return settingIdFromString(s);
}

template <> inline std::optional<RouteId> fromString<RouteId>(std::string_view s) noexcept
{
    return routeIdFromString(s);
}

template <> inline std::optional<MeterBusId> fromString<MeterBusId>(std::string_view s) noexcept
{
    return meterBusIdFromString(s);
}

// Canonical display label for a UTILITY/backend setting (single SSOT shared by SettingsColumns and SettingsValues).
std::string_view settingLabel(SettingId id) noexcept;
} // namespace params
