#include "gui/screens/utility/SettingsColumns.h"

#include "base/Compiler.h"
#include "params/Formatters.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <iterator>

namespace gui::screens::utility
{
namespace
{
using Kind = ColumnSpec::Kind;
using Labels = params::EnumLabels;

int put(char* buf, int n, const char* fmt, ...) APP_PRINTF_FORMAT(3, 4);
int put(char* buf, int n, const char* fmt, ...)
{
    std::va_list args;
    va_start(args, fmt);
    const int r = std::vsnprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), fmt,
                                 args); // NOLINT(clang-analyzer-valist.Uninitialized)
    va_end(args);
    return r;
}

// v1 ParamSpec::formatValue + " unit" (SettingsList valueText).
int formatMs(const void*, float v, char* buf, int n) noexcept
{
    return put(buf, n, "%ld ms", std::lround(v));
}
int formatSamples(const void*, float v, char* buf, int n) noexcept
{
    return put(buf, n, "%ld smp", std::lround(v));
}
int formatPercent(const void*, float v, char* buf, int n) noexcept // "100 %" (v1 settings.cpp formatPercent)
{
    return put(buf, n, "%ld %%", std::lround(v));
}
int formatDefault5(const void*, float v, char* buf, int n) noexcept // "5 (Default)" (utility.md)
{
    const long i = std::lround(v);
    return i == 5 ? put(buf, n, "%ld (Default)", i) : put(buf, n, "%ld", i);
}
int formatOffsetMs(const void*, float v, char* buf, int n) noexcept // CLOCK OFFSET "+0 ms" (v1 midi.cpp formatMs)
{
    return put(buf, n, "%+d ms", static_cast<int>(v < 0 ? v - 0.5f : v + 0.5f));
}
int formatChannel(const void*, float v, char* buf, int n) noexcept // CHANNEL MAPPING "OFF" / "CH 3"
{
    const long c = std::lround(v);
    return c <= 0 ? put(buf, n, "OFF") : put(buf, n, "CH %ld", c);
}
int formatNormalised(const void*, float v, char* buf, int n) noexcept // ribbon.userTop / userBottom (0–1, v1 "%.1f")
{
    return put(buf, n, "%.1f", static_cast<double>(v));
}

// ---- labels (v1 catalogue wording) ----
constexpr std::string_view kOffOn[] = {"OFF", "ON"};
constexpr std::string_view kEnable[] = {"DISABLE", "ENABLE"};                                     // ProjectSettings.cpp
constexpr std::string_view kSyncSource[] = {"INTERNAL", "MIDI CLOCK", "PRO DJ LINK", "AUDIO IN"}; // SYN-010, A p.13; v2
constexpr std::string_view kPdjlMaster[] = {"AUTO", "PLAYER 1", "PLAYER 2", "PLAYER 3", "PLAYER 4"}; // A p.72
constexpr std::string_view kPdjlSync[] = {"BPM", "BEAT", "BAR"};                                     // A p.73
constexpr std::string_view kClockLoss[] = {"KEEP TEMPO", "STOP"};                                    // SYN-013
constexpr std::string_view kPortMode[] = {"OUT", "OUT+MERGE A", "OUT+MERGE B", "THRU A", "THRU B"};  // MID-002
constexpr std::string_view kCcResend[] = {"EVERY TRIGGER", "ON CHANGE"};            // PR-C0b midi.ccResend
constexpr std::string_view kLink[] = {"START/STOP SYNC OFF", "START/STOP SYNC ON"}; // SYN-014
constexpr std::string_view kCurve[] = {"HARD 3", "HARD 2", "HARD 1", "LINEAR", "SOFT 1", "SOFT 2", "SOFT 3", "FIXED"};
constexpr std::string_view kResponse[] = {"IMMEDIATELY", "OVER 1sec"};                     // SET-016
constexpr std::string_view kMonitor[] = {"Master + Headphones", "Master", "Headphones"};   // SEQ-045
constexpr std::string_view kPreCount[] = {"OFF", "1 BAR", "2 BARS"};                       // SEQ-044
constexpr std::string_view kBrightness[] = {"NORMAL", "DIMMED 1", "DIMMED 2", "DIMMED 3"}; // UI-159
constexpr std::string_view kMutedBrightness[] = {"OFF", "FAINT", "LOW", "MEDIUM", "HIGH"}; // own: mutedPadLevel
constexpr std::string_view kBpmPolicy[] = {"APPLY", "ASK", "IGNORE"};                      // SCN-005
constexpr std::string_view kAutosave[] = {"OFF", "1 min", "5 min"};                        // PRJ-030
constexpr std::string_view kTheme[] = {"TORAIZ PRO STUDIO"}; // PR-D2 D-19: canonical dark-only theme (light removed)
constexpr std::string_view kShowDsp[] = {"OFF", "DSP", "CPU", "BOTH"};
constexpr std::string_view kTouchPickupMode[] = {"RELATIVE", "CATCH"};
constexpr std::string_view kWaveformStyle[] = {"TWO TONE", "STANDARD"};
constexpr std::string_view kSwitchMode[] = {"RESTART", "CONTINUE"};                    // SCN-025
constexpr std::string_view kSongEnd[] = {"STOP", "LOOP"};                              // ARR-005
constexpr std::string_view kApplyTo[] = {"HELD PADS", "SELECTED TRACK", "ALL TRACKS"}; // RIB-002
constexpr std::string_view kRepeatZones[] = {"4 (1/4-1/32)", "6 (+TRIPLET)", "8 (1/2-1/64)"};
constexpr std::string_view kRepeatPriority[] = {"HELD PADS", "STRIP ACTS ON"};
constexpr std::string_view kStretch[] = {"WSOLA", "PVOC", "NONE"};
constexpr std::string_view kBuffer[] = {"64", "128", "256", "512"};
constexpr std::string_view kPairs[] = {"OFF", "1/2", "3/4", "5/6", "7/8", "9/10", "11/12", "13/14", "15/16"}; // MIX-032
constexpr std::string_view kMidiMapMode[] = {"BY TRACK", "BY RACK"};

#define APP_LABELS(name, array) constexpr Labels name{array, static_cast<int>(std::size(array))};
APP_LABELS(lOffOn, kOffOn)
APP_LABELS(lEnable, kEnable)
APP_LABELS(lSyncSource, kSyncSource)
APP_LABELS(lClockLoss, kClockLoss)
APP_LABELS(lPdjlMaster, kPdjlMaster)
APP_LABELS(lPdjlSync, kPdjlSync)
APP_LABELS(lPortMode, kPortMode)
APP_LABELS(lCcResend, kCcResend)
APP_LABELS(lLink, kLink)
APP_LABELS(lCurve, kCurve)
APP_LABELS(lResponse, kResponse)
APP_LABELS(lMonitor, kMonitor)
APP_LABELS(lPreCount, kPreCount)
APP_LABELS(lBrightness, kBrightness)
APP_LABELS(lMutedBrightness, kMutedBrightness)
APP_LABELS(lBpmPolicy, kBpmPolicy)
APP_LABELS(lAutosave, kAutosave)
APP_LABELS(lTheme, kTheme)
APP_LABELS(lShowDsp, kShowDsp)
APP_LABELS(lTouchPickupMode, kTouchPickupMode)
APP_LABELS(lWaveformStyle, kWaveformStyle)
APP_LABELS(lSwitchMode, kSwitchMode)
APP_LABELS(lSongEnd, kSongEnd)
APP_LABELS(lApplyTo, kApplyTo)
APP_LABELS(lRepeatZones, kRepeatZones)
APP_LABELS(lRepeatPriority, kRepeatPriority)
APP_LABELS(lStretch, kStretch)
APP_LABELS(lBuffer, kBuffer)
APP_LABELS(lPairs, kPairs)
APP_LABELS(lMidiMapMode, kMidiMapMode)
#undef APP_LABELS

// An enum (v1 ParamType::Enum) or a switch (ParamType::Bool: OFF / ON) of `labels`, default `def`.
Setting choice(params::SettingId id, const Labels& l, float def, Kind kind = Kind::Enum) noexcept
{
    Setting s{};
    s.id = id;
    s.key = params::toString(id);
    s.column.label = params::settingLabel(id);
    s.column.kind = kind;
    s.column.minValue = 0;
    s.column.maxValue = static_cast<float>(l.count - 1);
    s.column.format = &params::formatLabel;
    s.column.ctx = &l;
    s.defaultValue = def;
    return s;
}
Setting integer(params::SettingId id, float lo, float hi, float def,
                int (*format)(const void*, float, char*, int) noexcept = &params::formatInteger, float coarse = 1,
                float fine = 1) noexcept
{
    Setting s{};
    s.id = id;
    s.key = params::toString(id);
    s.column.label = params::settingLabel(id);
    s.column.kind = Kind::Integer;
    s.column.minValue = lo;
    s.column.maxValue = hi;
    s.column.coarseStep = coarse;
    s.column.fineStep = fine;
    s.column.format = format;
    s.defaultValue = def;
    return s;
}
Setting channelMap(params::SettingId id) noexcept
{
    auto s = integer(id, 0, base::kMidiChannels, 1, &formatChannel);
    s.trackDefault = true;
    return s;
}
Setting normalised(params::SettingId id, float def) noexcept
{
    Setting s{};
    s.id = id;
    s.key = params::toString(id);
    s.column.label = params::settingLabel(id);
    s.column.kind = Kind::Continuous;
    s.column.minValue = 0;
    s.column.maxValue = 1;
    s.column.coarseStep = 0.01f;
    s.column.fineStep = 0.001f;
    s.column.format = &formatNormalised;
    s.defaultValue = def;
    return s;
}

Setting extChoice(std::string_view key, std::string_view label, const Labels& l, float def) noexcept
{
    Setting s{};
    s.id = params::SettingId::Count_;
    s.key = key;
    s.column.label = label;
    s.column.kind = Kind::Enum;
    s.column.minValue = 0;
    s.column.maxValue = static_cast<float>(l.count - 1);
    s.column.format = &params::formatLabel;
    s.column.ctx = &l;
    s.defaultValue = def;
    return s;
}
Setting extChannelMap(std::string_view key, std::string_view label) noexcept
{
    Setting s{};
    s.id = params::SettingId::Count_;
    s.key = key;
    s.column.label = label;
    s.column.kind = Kind::Integer;
    s.column.minValue = 0;
    s.column.maxValue = base::kMidiChannels;
    s.column.coarseStep = 1;
    s.column.fineStep = 1;
    s.column.format = &formatChannel;
    s.defaultValue = 1;
    s.trackDefault = true;
    return s;
}

std::span<const Setting> extendedMidiSettings() noexcept
{
    static const Setting kExt[] = {
        extChoice("midi.in.mapMode", "MAPPING MODE", lMidiMapMode, 0),
        extChoice("midi.out.mapMode", "MAPPING MODE", lMidiMapMode, 0),
        extChannelMap("midi.in.rackChannel", "RACK CHANNEL"),
        extChannelMap("midi.out.rackChannel", "RACK CHANNEL"),
        extChannelMap("midi.in.rackTrackChannel", "TRACK CHANNEL"),
        extChannelMap("midi.out.rackTrackChannel", "TRACK CHANNEL"),
    };
    return kExt;
}

const std::span<const Setting> settingsTable() noexcept
{
    using S = params::SettingId;
    static const Setting kSettings[] = {
        // ---- the project's MIDI switches and channel maps (v1 ProjectSettings: saved with the project, undoable)
        choice(S::MidiInClock, lEnable, 1),
        choice(S::MidiInStartStop, lEnable, 1),
        choice(S::MidiInNoteCc, lEnable, 1),
        choice(S::MidiInSongPosition, lEnable, 1),
        choice(S::MidiOutClock, lEnable, 1),
        choice(S::MidiOutStartStop, lEnable, 1),
        choice(S::MidiOutNoteCc, lEnable, 1),
        choice(S::MidiOutSongPosition, lEnable, 1),
        channelMap(S::MidiInChannel),
        channelMap(S::MidiOutChannel),
        // ---- MIDI / sync preferences (v1 midi.cpp, settings.cpp, Prefs.cpp)
        choice(S::MidiSyncSource, lSyncSource, 0),
        integer(S::MidiSyncPort, 1, 8, 1),
        choice(S::MidiClockLoss, lClockLoss, 0),
        choice(S::MidiClockWhileStopped, lOffOn, 0, Kind::Bool),
        integer(S::MidiOutLatency, 0, 100, 12, &formatMs),
        choice(S::MidiPortIn, lOffOn, 1),
        choice(S::MidiPortMode, lPortMode, 0),
        choice(S::MidiCcResend, lCcResend, 0),
        integer(S::MidiPortOffset, -50, 50, 0, &formatOffsetMs),
        choice(S::SettingsLinkStartStop, lLink, 0),
        choice(S::PdjlMaster, lPdjlMaster, 0),
        choice(S::PdjlSyncMode, lPdjlSync, 2),
        choice(S::PdjlAllowAllPlayers, lOffOn, 0, Kind::Bool),
        integer(S::PdjlLatency, 0, 1000, 0, &formatMs),
        integer(S::SyncAudioOffset, -50, 50, 0, &formatOffsetMs), // v2: AUDIO IN (app/AudioBeatSync)
        // v2: the input AUDIO INPUT BPM and the AUDIO IN sync hear (an input code, model/InputCodes.h; 0 = LINE IN).
        integer(S::SyncAudioSource, 0, 51, 0),
        // ---- pads, metronome, lamps (v1 track.cpp, settings.cpp, transport.cpp)
        choice(S::PadsVelocity, lOffOn, 0),
        choice(S::PadsVelocityCurve, lCurve, 3),
        integer(S::PadsThreshold, 1, 16, 5, &formatDefault5),
        integer(S::PadsSensitivity, 1, 16, 5, &formatDefault5),
        choice(S::PadsModeSelectResponse, lResponse, 0),
        choice(S::TransportMetronomeMonitor, lMonitor, 0),
        integer(S::TransportMetronomeVolume, 0, 127, 100),
        choice(S::TransportPreCount, lPreCount, 0),
        integer(S::TransportNudgeAmount, 1, 10, 3, &params::formatNudgePercent),
        choice(S::LampsBrightness, lBrightness, 0),
        // Own, beside it: a muted pad OFF (the default) or a steady light in its track colour, under PAD/BUTTON
        // BRIGHTNESS
        // like every lamp (surface::mutedPadLevel; app/SurfaceHost).
        choice(S::LampsMutedBrightness, lMutedBrightness, 0),
        // ---- the display and power (manual p.43–44; app/PowerHost, domain/PowerPolicy)
        integer(S::SystemLcdBrightness, 1, 5, 3),
        choice(S::SystemScreenSaver, lOffOn, 1, Kind::Bool),
        choice(S::SystemAutoStandby, lOffOn, 1, Kind::Bool),
        choice(S::PlaybackSequenceFollow, lOffOn, 0, Kind::Bool),
        choice(S::SystemDeveloperMode, lOffOn, 0, Kind::Bool),
        // ---- behaviour and display (v1 scene.cpp, project.cpp, settings.cpp, arrangement.cpp, ribbon.cpp, fx.cpp)
        choice(S::SceneBpmPolicy, lBpmPolicy, 1),
        choice(S::ProjectResume, lOffOn, 1, Kind::Bool),
        choice(S::SettingsAutosave, lAutosave, 1),
        choice(S::UiTheme, lTheme, 0),
        integer(S::UiScale, 100, 200, 100, &formatPercent, 25, 5),
        choice(S::UiEnvAutoZoom, lOffOn, 0),
        choice(S::UiShowDsp, lShowDsp, 0),
        choice(S::TouchPickupMode, lTouchPickupMode, 0),
        choice(S::WaveformStyle, lWaveformStyle, 0),
        choice(S::ScrollNames, lOffOn, 1, Kind::Bool),
        choice(S::SceneSwitchMode, lSwitchMode, 0),
        choice(S::ArrangementLoop, lSongEnd, 0),
        choice(S::RibbonApplyTo, lApplyTo, 1),
        choice(S::RibbonRepeatZones, lRepeatZones, 0),
        choice(S::RibbonRepeatPriority, lRepeatPriority, 0),
        choice(S::FxRestartLfoOnPlay, lOffOn, 1, Kind::Bool),
        choice(S::ExtEnabled, lOffOn, 0),
        // ---- AUDIO DEVICE (v1 settings.cpp, sampling.cpp)
        choice(S::AudioHybrid, lOffOn, 0),
        choice(S::AudioBufferSize, lBuffer, 2),
        choice(S::AudioParityMode, lOffOn, 0),
        choice(S::AudioMasterLimiter, lOffOn, 0, Kind::Bool),
        integer(S::AudioOutputTrim, 0, 1023, 1023),
        choice(S::AudioHwLimiter, lOffOn, 1, Kind::Bool),
        integer(S::LiveInputLatency, 0, 8192, 0, &formatSamples),
        integer(S::SamplingPreRoll, 0, 100, 0, &formatMs),
        choice(S::AudioStretchBackend, lStretch, 0),
        // ---- OUTPUT CHANNEL MAP (MIX-032): the interface channel pair of each port
        choice(S::AudioOutMain, lPairs, 1),
        choice(S::AudioOutAssign34, lPairs, 2),
        choice(S::AudioOutAssign56, lPairs, 3),
        choice(S::AudioOutAssign78, lPairs, 4),
        choice(S::AudioOutPhones, lPairs, 5),
        // The analog filter loop on a computer (the unit's codecs have their own): OFF until an interface pair is
        // chosen
        // (the return then opens the device's inputs at the next start).
        choice(S::AudioOutAfsSend, lPairs, 0),
        choice(S::AudioInAfsReturn, lPairs, 0),
        // ---- TOUCH STRIP SETTING: the focused place's range, normalised (v1 ribbon.cpp; scope = set × 8 + place)
        normalised(S::RibbonUserBottom, 0),
        normalised(S::RibbonUserTop, 1),
    };
    return kSettings;
}
} // namespace

const Setting* findSetting(params::SettingId id) noexcept
{
    const auto table = settingsTable();
    switch (id)
    {
    case params::SettingId::MidiInClock:
    case params::SettingId::MidiInStartStop:
    case params::SettingId::MidiInNoteCc:
    case params::SettingId::MidiInSongPosition:
    case params::SettingId::MidiOutClock:
    case params::SettingId::MidiOutStartStop:
    case params::SettingId::MidiOutNoteCc:
    case params::SettingId::MidiOutSongPosition:
    case params::SettingId::MidiInChannel:
    case params::SettingId::MidiOutChannel:
    case params::SettingId::MidiSyncSource:
    case params::SettingId::MidiSyncPort:
    case params::SettingId::MidiClockLoss:
    case params::SettingId::MidiClockWhileStopped:
    case params::SettingId::MidiOutLatency:
    case params::SettingId::MidiPortIn:
    case params::SettingId::MidiPortMode:
    case params::SettingId::MidiCcResend:
    case params::SettingId::MidiPortOffset:
    case params::SettingId::SettingsLinkStartStop:
    case params::SettingId::PdjlMaster:
    case params::SettingId::PdjlSyncMode:
    case params::SettingId::PdjlAllowAllPlayers:
    case params::SettingId::PdjlLatency:
    case params::SettingId::SyncAudioOffset:
    case params::SettingId::SyncAudioSource:
    case params::SettingId::PadsVelocity:
    case params::SettingId::PadsVelocityCurve:
    case params::SettingId::PadsThreshold:
    case params::SettingId::PadsSensitivity:
    case params::SettingId::PadsModeSelectResponse:
    case params::SettingId::TransportMetronomeMonitor:
    case params::SettingId::TransportMetronomeVolume:
    case params::SettingId::TransportPreCount:
    case params::SettingId::TransportNudgeAmount:
    case params::SettingId::LampsBrightness:
    case params::SettingId::LampsMutedBrightness:
    case params::SettingId::SystemLcdBrightness:
    case params::SettingId::SystemScreenSaver:
    case params::SettingId::SystemAutoStandby:
    case params::SettingId::PlaybackSequenceFollow:
    case params::SettingId::SystemDeveloperMode:
    case params::SettingId::SceneBpmPolicy:
    case params::SettingId::ProjectResume:
    case params::SettingId::SettingsAutosave:
    case params::SettingId::UiTheme:
    case params::SettingId::UiScale:
    case params::SettingId::UiEnvAutoZoom:
    case params::SettingId::UiShowDsp:
    case params::SettingId::TouchPickupMode:
    case params::SettingId::WaveformStyle:
    case params::SettingId::ScrollNames:
    case params::SettingId::SceneSwitchMode:
    case params::SettingId::ArrangementLoop:
    case params::SettingId::RibbonApplyTo:
    case params::SettingId::RibbonRepeatZones:
    case params::SettingId::RibbonRepeatPriority:
    case params::SettingId::FxRestartLfoOnPlay:
    case params::SettingId::ExtEnabled:
    case params::SettingId::AudioHybrid:
    case params::SettingId::AudioBufferSize:
    case params::SettingId::AudioParityMode:
    case params::SettingId::AudioMasterLimiter:
    case params::SettingId::AudioOutputTrim:
    case params::SettingId::AudioHwLimiter:
    case params::SettingId::LiveInputLatency:
    case params::SettingId::SamplingPreRoll:
    case params::SettingId::AudioStretchBackend:
    case params::SettingId::AudioOutMain:
    case params::SettingId::AudioOutAssign34:
    case params::SettingId::AudioOutAssign56:
    case params::SettingId::AudioOutAssign78:
    case params::SettingId::AudioOutPhones:
    case params::SettingId::AudioOutAfsSend:
    case params::SettingId::AudioInAfsReturn:
    case params::SettingId::RibbonUserBottom:
    case params::SettingId::RibbonUserTop:
        return &table[static_cast<std::size_t>(id)];
    case params::SettingId::BrowseSort:
    case params::SettingId::BrowsePreview:
    case params::SettingId::BrowsePreviewVolume:
    case params::SettingId::BrowsePreviewMonitor:
    case params::SettingId::BrowseLoadTo:
    case params::SettingId::Count_:
        return nullptr;
    }
    return nullptr;
}

const Setting* findSetting(std::string_view key) noexcept
{
    if (const auto id = params::settingIdFromString(key))
        return findSetting(*id);
    for (const auto& s : extendedMidiSettings())
        if (s.key == key)
            return &s;
    return nullptr;
}

std::span<const Setting> allSettings() noexcept
{
    return settingsTable();
}
} // namespace gui::screens::utility
