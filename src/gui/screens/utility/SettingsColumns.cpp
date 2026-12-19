#include "gui/screens/utility/SettingsColumns.h"

#include "base/Compiler.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <iterator>

namespace gui::screens::utility
{
namespace
{
using Kind = ColumnSpec::Kind;

int put(char* buf, int n, const char* fmt, ...) APP_PRINTF_FORMAT(3, 4);
int put(char* buf, int n, const char* fmt, ...)
{
    std::va_list args;
    va_start(args, fmt);
    const int r = std::vsnprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), fmt, args);
    va_end(args);
    return r;
}

// An enum's labels from value 0 (ColumnSpec::ctx of an Enum / Bool setting).
struct Labels
{
    const std::string_view* text;
    int count;
};

int formatLabel(const void* ctx, float v, char* buf, int n) noexcept
{
    const auto& l = *static_cast<const Labels*>(ctx);
    const long i = std::lround(v);
    if (i < 0 || i >= l.count)
        return put(buf, n, "%ld", i);
    const auto s = l.text[i];
    return put(buf, n, "%.*s", static_cast<int>(s.size()), s.data());
}
int formatInteger(const void*, float v, char* buf, int n) noexcept
{
    return put(buf, n, "%ld", std::lround(v));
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
int formatNudgePercent(const void*, float v, char* buf, int n) noexcept // "3%" (PR-C0b transport.nudgeAmount)
{
    return put(buf, n, "%ld%%", std::lround(v));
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
constexpr std::string_view kEnable[] = {"DISABLE", "ENABLE"};                                   // ProjectSettings.cpp
constexpr std::string_view kSyncSource[] = {"INTERNAL", "MIDI CLOCK", "PRO DJ LINK", "AUDIO IN"}; // SYN-010, A p.13; v2
constexpr std::string_view kPdjlMaster[] = {"AUTO", "PLAYER 1", "PLAYER 2", "PLAYER 3", "PLAYER 4"}; // A p.72
constexpr std::string_view kPdjlSync[] = {"BPM", "BEAT", "BAR"};                                 // A p.73
constexpr std::string_view kClockLoss[] = {"KEEP TEMPO", "STOP"};                               // SYN-013
constexpr std::string_view kPortMode[] = {"OUT", "OUT+MERGE A", "OUT+MERGE B", "THRU A", "THRU B"}; // MID-002
constexpr std::string_view kCcResend[] = {"EVERY TRIGGER", "ON CHANGE"};                            // PR-C0b midi.ccResend
constexpr std::string_view kLink[] = {"START/STOP SYNC OFF", "START/STOP SYNC ON"};             // SYN-014
constexpr std::string_view kCurve[] = {"HARD 3", "HARD 2", "HARD 1", "LINEAR", "SOFT 1", "SOFT 2", "SOFT 3", "FIXED"};
constexpr std::string_view kResponse[] = {"IMMEDIATELY", "OVER 1sec"};                          // SET-016
constexpr std::string_view kMonitor[] = {"Master + Headphones", "Master", "Headphones"};        // SEQ-045
constexpr std::string_view kPreCount[] = {"OFF", "1 BAR", "2 BARS"};                            // SEQ-044
constexpr std::string_view kBrightness[] = {"NORMAL", "DIMMED 1", "DIMMED 2", "DIMMED 3"};      // UI-159
constexpr std::string_view kMutedBrightness[] = {"OFF", "FAINT", "LOW", "MEDIUM", "HIGH"};      // own: mutedPadLevel
constexpr std::string_view kBpmPolicy[] = {"APPLY", "ASK", "IGNORE"};                           // SCN-005
constexpr std::string_view kAutosave[] = {"OFF", "1 min", "5 min"};                             // PRJ-030
constexpr std::string_view kTheme[] = {"TORAIZ PRO STUDIO"}; // PR-D2 D-19: canonical dark-only theme (light removed)
constexpr std::string_view kShowDsp[] = {"OFF", "DSP", "CPU", "BOTH"};
constexpr std::string_view kSwitchMode[] = {"RESTART", "CONTINUE"};                             // SCN-025
constexpr std::string_view kSongEnd[] = {"STOP", "LOOP"};                                       // ARR-005
constexpr std::string_view kApplyTo[] = {"HELD PADS", "SELECTED TRACK", "ALL TRACKS"};          // RIB-002
constexpr std::string_view kRepeatZones[] = {"4 (1/4-1/32)", "6 (+TRIPLET)", "8 (1/2-1/64)"};
constexpr std::string_view kRepeatPriority[] = {"HELD PADS", "STRIP ACTS ON"};
constexpr std::string_view kStretch[] = {"WSOLA", "PVOC", "NONE"};
constexpr std::string_view kBuffer[] = {"64", "128", "256", "512"};
constexpr std::string_view kPairs[] = {"OFF", "1/2", "3/4", "5/6", "7/8", "9/10", "11/12", "13/14", "15/16"}; // MIX-032

#define APP_LABELS(name, array) constexpr Labels name {array, static_cast<int>(std::size(array))};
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
APP_LABELS(lSwitchMode, kSwitchMode)
APP_LABELS(lSongEnd, kSongEnd)
APP_LABELS(lApplyTo, kApplyTo)
APP_LABELS(lRepeatZones, kRepeatZones)
APP_LABELS(lRepeatPriority, kRepeatPriority)
APP_LABELS(lStretch, kStretch)
APP_LABELS(lBuffer, kBuffer)
APP_LABELS(lPairs, kPairs)
#undef APP_LABELS

// An enum (v1 ParamType::Enum) or a switch (ParamType::Bool: OFF / ON) of `labels`, default `def`.
constexpr Setting choice(std::string_view key, std::string_view label, const Labels& l, float def,
                         Kind kind = Kind::Enum)
{
    Setting s {};
    s.key = key;
    s.column.label = label;
    s.column.kind = kind;
    s.column.minValue = 0;
    s.column.maxValue = static_cast<float>(l.count - 1);
    s.column.format = &formatLabel;
    s.column.ctx = &l;
    s.defaultValue = def;
    return s;
}
constexpr Setting integer(std::string_view key, std::string_view label, float lo, float hi, float def,
                          int (*format)(const void*, float, char*, int) noexcept = &formatInteger, float coarse = 1,
                          float fine = 1)
{
    Setting s {};
    s.key = key;
    s.column.label = label;
    s.column.kind = Kind::Integer;
    s.column.minValue = lo;
    s.column.maxValue = hi;
    s.column.coarseStep = coarse;
    s.column.fineStep = fine;
    s.column.format = format;
    s.defaultValue = def;
    return s;
}
constexpr Setting channelMap(std::string_view key, std::string_view label)
{
    auto s = integer(key, label, 0, base::kMidiChannels, 1, &formatChannel);
    s.trackDefault = true;
    return s;
}
constexpr Setting normalised(std::string_view key, std::string_view label, float def)
{
    Setting s {};
    s.key = key;
    s.column.label = label;
    s.column.kind = Kind::Continuous;
    s.column.minValue = 0;
    s.column.maxValue = 1;
    s.column.coarseStep = 0.01f;
    s.column.fineStep = 0.001f;
    s.column.format = &formatNormalised;
    s.defaultValue = def;
    return s;
}

constexpr Setting kSettings[] = {
    // ---- the project's MIDI switches and channel maps (v1 ProjectSettings: saved with the project, undoable)
    choice("midi.in.clock", "CLOCK", lEnable, 1),
    choice("midi.in.startStop", "START/STOP/CONTINUE", lEnable, 1),
    choice("midi.in.noteCc", "NOTE/CC", lEnable, 1),
    choice("midi.in.songPosition", "SONG POSITION", lEnable, 1),
    choice("midi.out.clock", "CLOCK", lEnable, 1),
    choice("midi.out.startStop", "START/STOP/CONTINUE", lEnable, 1),
    choice("midi.out.noteCc", "NOTE/CC", lEnable, 1),
    choice("midi.out.songPosition", "SONG POSITION", lEnable, 1),
    channelMap("midi.in.channel", "RECEIVE CH"),
    channelMap("midi.out.channel", "SEND CH"),
    // ---- MIDI / sync preferences (v1 midi.cpp, settings.cpp, Prefs.cpp)
    choice("midi.syncSource", "SYNC SOURCE", lSyncSource, 0),
    integer("midi.syncPort", "SYNC PORT", 1, 8, 1),
    choice("midi.clockLoss", "CLOCK LOSS", lClockLoss, 0),
    choice("midi.clockWhileStopped", "CLOCK WHILE STOPPED", lOffOn, 0, Kind::Bool),
    integer("midi.outLatency", "OUTPUT LATENCY", 0, 100, 12, &formatMs),
    choice("midi.portIn", "IN", lOffOn, 1),
    choice("midi.portMode", "PORT MODE", lPortMode, 0),
    choice("midi.ccResend", "CC RESEND", lCcResend, 0),
    integer("midi.portOffset", "PORT OFFSET", -50, 50, 0, &formatOffsetMs),
    choice("settings.linkStartStop", "LINK SETTING", lLink, 0),
    choice("pdjl.master", "MASTER PLAYER", lPdjlMaster, 0),
    choice("pdjl.syncMode", "PRO DJ LINK SYNC SETTING", lPdjlSync, 2),
    choice("pdjl.allowAllPlayers", "ALLOW ALL PLAYERS", lOffOn, 0, Kind::Bool),
    integer("sync.audioOffset", "AUDIO IN OFFSET", -50, 50, 0, &formatOffsetMs), // v2: AUDIO IN (app/AudioBeatSync)
    // v2: the input AUDIO INPUT BPM and the AUDIO IN sync hear (an input code, model/InputCodes.h; 0 = LINE IN).
    integer("sync.audioSource", "AUDIO IN SOURCE", 0, 51, 0),
    // ---- pads, metronome, lamps (v1 track.cpp, settings.cpp, transport.cpp)
    choice("pads.velocity", "PAD VELOCITY", lOffOn, 0),
    choice("pads.velocityCurve", "PAD CURVE", lCurve, 3),
    integer("pads.threshold", "PAD THRESHOLD", 1, 16, 5, &formatDefault5),
    integer("pads.sensitivity", "PAD SENSITIVITY", 1, 16, 5, &formatDefault5),
    choice("pads.modeSelectResponse", "PAD MODE SELECT RESPONSE", lResponse, 0),
    choice("transport.metronomeMonitor", "METRONOME MONITOR", lMonitor, 0),
    integer("transport.metronomeVolume", "METRONOME VOLUME", 0, 127, 100),
    choice("transport.preCount", "PRE-COUNT", lPreCount, 0),
    integer("transport.nudgeAmount", "NUDGE AMOUNT", 1, 10, 3, &formatNudgePercent),
    choice("lamps.brightness", "PAD/BUTTON BRIGHTNESS", lBrightness, 0),
    // Own, beside it: a muted pad OFF (the default) or a steady light in its track colour, under PAD/BUTTON BRIGHTNESS
    // like every lamp (surface::mutedPadLevel; app/SurfaceHost).
    choice("lamps.mutedBrightness", "MUTE LED BRIGHTNESS", lMutedBrightness, 0),
    // ---- the display and power (manual p.43–44; app/PowerHost, domain/PowerPolicy)
    integer("system.lcdBrightness", "LCD BRIGHTNESS", 1, 5, 3),
    choice("system.screenSaver", "SCREEN SAVER", lOffOn, 1, Kind::Bool),
    choice("system.autoStandby", "AUTO STANDBY", lOffOn, 1, Kind::Bool),
    choice("playback.sequenceFollow", "SEQUENCE FOLLOW", lOffOn, 0, Kind::Bool),
    choice("system.developerMode", "DEVELOPER MODE", lOffOn, 0, Kind::Bool),
    // ---- behaviour and display (v1 scene.cpp, project.cpp, settings.cpp, arrangement.cpp, ribbon.cpp, fx.cpp)
    choice("scene.bpmPolicy", "SCENE BPM", lBpmPolicy, 1),
    choice("project.resume", "RESUME", lOffOn, 1, Kind::Bool),
    choice("settings.autosave", "AUTOSAVE", lAutosave, 1),
    choice("ui.theme", "THEME", lTheme, 0),
    integer("ui.scale", "UI SCALE", 100, 200, 100, &formatPercent, 25, 5),
    choice("ui.envAutoZoom", "AMP ENV AUTO ZOOM", lOffOn, 0),
    choice("ui.showDsp", "DSP / CPU USAGE", lShowDsp, 0),
    choice("scene.switchMode", "SWITCH MODE", lSwitchMode, 0),
    choice("arrangement.loop", "ARRANGEMENT END", lSongEnd, 0),
    choice("ribbon.applyTo", "STRIP ACTS ON", lApplyTo, 1),
    choice("ribbon.repeatZones", "REPEAT ZONES", lRepeatZones, 0),
    choice("ribbon.repeatPriority", "REPEAT PRIORITY", lRepeatPriority, 0),
    choice("fx.restartLfoOnPlay", "RESTART FX LFOS ON PLAY", lOffOn, 1, Kind::Bool),
    choice("ext.enabled", "SIXTEEN EXTENSIONS", lOffOn, 0), // lint-ok: v1's preference key of SIXTEEN EXTENSIONS
    // ---- AUDIO DEVICE (v1 settings.cpp, sampling.cpp)
    choice("audio.hybrid", "HYBRID", lOffOn, 0),
    choice("audio.bufferSize", "BUFFER SIZE", lBuffer, 2),
    choice("audio.parityMode", "PARITY MODE", lOffOn, 0),
    choice("audio.masterLimiter", "MASTER LIMITER", lOffOn, 0, Kind::Bool),
    choice("audio.hwLimiter", "ANALOG INPUT LIMITER", lOffOn, 1, Kind::Bool),
    integer("live.inputLatency", "INPUT LATENCY", 0, 8192, 0, &formatSamples),
    choice("audio.stretchBackend", "STRETCH ENGINE", lStretch, 0),
    // ---- OUTPUT CHANNEL MAP (MIX-032): the interface channel pair of each port
    choice("audio.out.main", "MAIN", lPairs, 1),
    choice("audio.out.assign34", "ASSIGN 3/4", lPairs, 2),
    choice("audio.out.assign56", "ASSIGN 5/6", lPairs, 3),
    choice("audio.out.assign78", "ASSIGN 7/8", lPairs, 4),
    choice("audio.out.phones", "HEADPHONES", lPairs, 5),
    // The analog filter loop on a computer (the unit's codecs have their own): OFF until an interface pair is chosen
    // (the return then opens the device's inputs at the next start).
    choice("audio.out.afsSend", "AFS SEND", lPairs, 0),
    choice("audio.in.afsReturn", "AFS RETURN", lPairs, 0),
    // ---- TOUCH STRIP SETTING: the focused place's range, normalised (v1 ribbon.cpp; scope = set × 8 + place)
    normalised("ribbon.userBottom", "BOTTOM VALUE", 0),
    normalised("ribbon.userTop", "TOP VALUE", 1),
};
} // namespace

const Setting* findSetting(std::string_view key) noexcept
{
    for (const auto& s : kSettings)
        if (s.key == key)
            return &s;
    return nullptr;
}

std::span<const Setting> allSettings() noexcept
{
    return kSettings;
}
} // namespace gui::screens::utility
