#include "gui/screens/utility/SettingsBody.h"

#include <algorithm>

namespace gui::screens::utility
{
namespace
{
constexpr auto kValue = RowSpec::Kind::Value;
constexpr auto kAction = RowSpec::Kind::Action;
constexpr auto kInfo = RowSpec::Kind::Info;

// The category pages (Categories.h), Plug-and-Play SP-16 defaults with Developer Mode gating (PR-D2 D-16, D-19,
// PR-C0b).
constexpr RowSpec kSequence[] = {
    {kValue, "SEQUENCE FOLLOW", "playback.sequenceFollow"},
    {kValue, "PATTERN QUANTIZE", "settings.patternQuantize"},
    {kValue, "PAD STARTS SEQUENCE", "project.padStartsSequence"},
    {kValue, "PATTERN SWITCH", "scene.switchMode"},
    {kValue, "SCENE BPM", "scene.bpmPolicy"},
    {kValue, "SONG END", "arrangement.loop"},
    {kValue, "RESTART FX LFOS ON PLAY", "fx.restartLfoOnPlay"},
    {kValue, "NUDGE AMOUNT", "transport.nudgeAmount"},
};
constexpr RowSpec kMetronome[] = {
    {kValue, "MONITOR", "transport.metronomeMonitor"},
    {kValue, "VOLUME", "transport.metronomeVolume"},
    {kValue, "COUNT IN", "transport.preCount"},
};
constexpr SectionSpec kPlayback[] = {
    {"SEQUENCE", kSequence},
    {"METRONOME", kMetronome},
};

constexpr RowSpec kSyncRows[] = {
    {kValue, "SYNC SOURCE SELECT", "settings.syncSource"},
    // PRO DJ LINK's own settings (A p.72–73), listed while it is the SYNC SOURCE.
    {kValue, "MASTER PLAYER", "pdjl.master", {}, "needs:sync.pdjl"},
    {kValue, "PRO DJ LINK SYNC SETTING", "pdjl.syncMode", {}, "needs:sync.pdjl"},
    {kValue, "ALLOW ALL PLAYERS", "pdjl.allowAllPlayers", {}, "needs:sync.pdjl"},
    {kValue, "PDJL LATENCY", "pdjl.latency", {}, "needs:sync.pdjl", true},
    // AUDIO IN SOURCE (v2): the input AUDIO INPUT BPM and the AUDIO IN sync hear, whatever the SYNC SOURCE (push:
    // the SOURCE picker, inputs only). AUDIO IN OFFSET is listed while AUDIO IN is the SYNC SOURCE.
    {kAction, "AUDIO IN SOURCE", {}, "action:sync.audioSource", "sync.audioSource"},
    {kValue, "AUDIO IN OFFSET", "sync.audioOffset", {}, "needs:sync.audio"},
    {kValue, "LINK SETTING", "settings.linkStartStop", {}, "needs:sync.link", false, false, true},
};
constexpr SectionSpec kSync[] = {{{}, kSyncRows}};

constexpr RowSpec kMidiIn[] = {
    {kValue, "CLOCK", "midi.in.clock"},
    {kValue, "START/STOP/CONTINUE", "midi.in.startStop"},
    {kValue, "NOTE/CC", "midi.in.noteCc"},
    {kAction, "CHANNEL MAPPING", {}, "utility.channelMapIn"},
    {kAction, "CHANNEL MAPPING RESET", {}, "action:reset.midiIn"},
    {kValue, "SONG POSITION", "midi.in.songPosition"},
};
constexpr RowSpec kMidiOut[] = {
    {kValue, "CLOCK", "midi.out.clock"},
    {kValue, "START/STOP/CONTINUE", "midi.out.startStop"},
    {kValue, "NOTE/CC", "midi.out.noteCc"},
    {kAction, "CHANNEL MAPPING RESET", {}, "action:reset.midiOut"},
    {kValue, "SONG POSITION", "midi.out.songPosition"},
    {kAction, "CHANNEL MAPPING", {}, "utility.channelMapOut"}, // MID-011, appended
};
constexpr RowSpec kMidiConnections[] = {
    {kValue, "MIDI OUT MODE (DIN)", "settings.midiOutModeDin"},
    {kValue, "MIDI OUT MODE (USB)", "settings.midiOutModeUsb"},
    {kValue, "CC RESEND", "midi.ccResend"},
    {kAction, "MIDI PORTS", {}, "utility.midiPorts", "midi.count"},
    {kAction, "CONTROLLERS", {}, "utility.controllers", "controllers"},
};
constexpr SectionSpec kMidi[] = {
    {"PROJECT SETTING (MIDI IN)", kMidiIn},
    {"PROJECT SETTING (MIDI OUT)", kMidiOut},
    {"PORTS", kMidiConnections},
};

constexpr RowSpec kPadRows[] = {
    {kValue, "VELOCITY", "pads.velocity"},
    {kValue, "CURVE", "pads.velocityCurve"},
    {kValue, "THRESHOLD", "pads.threshold"},
    {kValue, "SENSITIVITY", "pads.sensitivity", {}, {}, false, false, true},
    {kValue, "MODE SELECT RESPONSE", "pads.modeSelectResponse"},
    {kValue, "PAD/BUTTON BRIGHTNESS", "lamps.brightness"},
    {kValue, "MUTE LED BRIGHTNESS", "lamps.mutedBrightness"}, // own: how bright a muted pad stays (OFF = dark)
    {kValue, "TOUCH PICKUP", "touch.pickupMode"},
};
constexpr RowSpec kStripRows[] = {
    {kAction, "USER1 SETTING", {}, "utility.touchStrip.user1"},
    {kAction, "USER2 SETTING", {}, "utility.touchStrip.user2"},
    {kValue, "PITCH RANGE", "settings.pitchRange"},
    {kValue, "STRIP ACTS ON", "ribbon.applyTo"},
    {kValue, "REPEAT ZONES", "ribbon.repeatZones"},
    {kValue, "REPEAT PRIORITY", "ribbon.repeatPriority"},
};
constexpr SectionSpec kPads[] = {{"PADS", kPadRows}, {"TOUCH STRIP", kStripRows}};

constexpr RowSpec kDisplayRows[] = {
    {kValue, "LCD BRIGHTNESS", "system.lcdBrightness", {}, "needs:backlight"},
    {kValue, "SCREEN SAVER", "system.screenSaver", {}, "needs:screen"},
    {kValue, "AMP ENV AUTO ZOOM", "ui.envAutoZoom"},
    {kValue, "DSP / CPU USAGE", "ui.showDsp"},
    {kAction, "TOUCH PANEL CALIBRATION", {}, "utility.touchCalibration", "needs:touchCalibration"},
    {kValue, "THEME", "ui.theme", {}, {}, false, true},
    {kValue, "UI SCALE", "ui.scale", {}, {}, true, false, true},
};
constexpr SectionSpec kDisplay[] = {{{}, kDisplayRows}};

constexpr RowSpec kSystemRows[] = {
    {kValue, "AUTO STANDBY", "system.autoStandby", {}, "needs:standby"},
    {kAction, "LIBRARY LOCATIONS", {}, "utility.library", "library.count"},
    {kValue, "DEVELOPER MODE", "system.developerMode"},
    {kAction, "USB MASS STORAGE MODE", {}, "action:system.massStorage", "needs:massStorage"},
    {kAction, "EXIT TO BOOTMENU", {}, "action:system.exitBootmenu", "needs:bootmenu"},
    {kAction, "KEYBOARD MAP", {}, "utility.keyboardMap", "needs:keyboard", true},
    {kValue, "SIXTEEN EXTENSIONS", "ext.enabled", {}, {}, true}, // lint-ok: v1's preference key of SIXTEEN EXTENSIONS
    {kValue, "RESUME", "project.resume"},
    {kValue, "AUTOSAVE", "settings.autosave"},
};
constexpr SectionSpec kSystem[] = {{{}, kSystemRows}};

// INFORMATION (UI-328, UID-887): focusable, push does nothing.
constexpr RowSpec kInformation[] = {{kInfo, "Version No.", {}, {}, "version"},
                                    {kInfo, "DISK SPACE", {}, {}, "diskSpace"}};
constexpr SectionSpec kInfoPage[] = {{{}, kInformation}};

constexpr RowSpec kAllPorts[] = {
    {kValue, "CLOCK LOSS", "midi.clockLoss"},
    {kValue, "CLOCK WHILE STOPPED", "midi.clockWhileStopped"},
    // Output latency compensation is wired (app/MidiHost → engine OutScheduler); it is editable while a MIDI output
    // port exists. Without one, the row keeps v1's greyed frame (the snapshot golden has no port).
    {kValue, "OUTPUT LATENCY", "midi.outLatency", {}, "needs:midi.port"},
};
constexpr SectionSpec kMidiPorts[] = {{"ALL PORTS", kAllPorts}};

// PR-D2 D-16 / PR-C0b: Plug-and-Play SP-16 audio controls, musician-friendly limiter group, hardware promotion.
constexpr RowSpec kAudioEngine[] = {
    {kValue, "BUFFER SIZE", "audio.bufferSize"},
    {kValue, "AUDIO INTERFACE", "settings.audioInterface"},
    // External USB interface telemetry (shown only while an external USB interface is active).
    {kInfo, "INTERFACE STATE", {}, {}, "audio.usb.state"},
    {kInfo, "LATENCY", {}, {}, "audio.usb.latency"},
    {kInfo, "DRIFT", {}, {}, "audio.usb.drift"},
    {kInfo, "DROPS", {}, {}, "audio.usb.drops"},
    {kInfo, "USB ROUTING", {}, {}, "audio.usb.routing"},
    {kValue, "STRETCH ENGINE", "audio.stretchBackend"},
    {kValue, "INPUT LATENCY", "live.inputLatency"},
};
constexpr RowSpec kAudioLimiters[] = {
    {kValue, "MASTER LIMITER", "audio.masterLimiter"},
    {kValue, "SOFT LIMITER", "project.softLimiter"},
    {kValue, "ANALOG INPUT LIMITER", "audio.hwLimiter", {}, "needs:analogLoop"},
};
constexpr RowSpec kAudioDev[] = {
    {kInfo, "DEVICE", {}, {}, "audio.device", true},
    {kInfo, "SAMPLE RATE", {}, {}, "audio.format", true},
    {kInfo, "INPUT CHANNELS", {}, {}, "audio.inputs", true},
    {kInfo, "FILTER", {}, {}, "audio.filter", true},
    {kValue, "OUTPUT TRIM", "audio.outputTrim", {}, {}, true},
    {kValue, "SAMPLING PRE-ROLL", "sampling.preRoll", {}, {}, true},
    {kValue, "HYBRID", "audio.hybrid", {}, {}, true, false, true},
    {kValue, "PARITY MODE", "audio.parityMode", {}, {}, true, false, true},
};
constexpr SectionSpec kAudioDevice[] = {
    {"ENGINE", kAudioEngine},
    {"LIMITERS", kAudioLimiters},
    {"DEVELOPER", kAudioDev, true},
};

constexpr RowSpec kPorts[] = {
    {kValue, "AFS SEND", "audio.out.afsSend"},
    {kValue, "AFS RETURN", "audio.in.afsReturn"},
    // Kept visible but non-selectable: no backend consumer yet. The v1 golden frame of this page is frozen
    // (tests/snapshot/test_utility.cpp), so these rows stay "disabled" instead of carrying the DEV STAGE value.
    {kValue, "MAIN", "audio.out.main", {}, {}, false, true},
    {kValue, "ASSIGN 3/4", "audio.out.assign34", {}, {}, false, true},
    {kValue, "ASSIGN 5/6", "audio.out.assign56", {}, {}, false, true},
    {kValue, "ASSIGN 7/8", "audio.out.assign78", {}, {}, false, true},
    {kValue, "HEADPHONES", "audio.out.phones", {}, {}, false, true},
};
constexpr SectionSpec kOutputMap[] = {{{}, kPorts}};

// AUDIO: Engine, Limiters, Routing always available; developer diagnostics revealed when developerMode == true.
constexpr SectionSpec kAudio[] = {
    {"ENGINE", kAudioEngine},
    {"LIMITERS", kAudioLimiters},
    {"ROUTING", kPorts},
    {"DEVELOPER", kAudioDev, true},
};

// Values the project holds (saved with it, undoable: v1's ProjectSettings fields): written on commit, not while
// turning.
bool isProjectSettingId(params::SettingId id) noexcept
{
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
        return true;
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
    case params::SettingId::BrowseSort:
    case params::SettingId::BrowsePreview:
    case params::SettingId::BrowsePreviewVolume:
    case params::SettingId::BrowsePreviewMonitor:
    case params::SettingId::BrowseLoadTo:
    case params::SettingId::Count_:
        return false;
    }
    return false;
}
} // namespace

std::span<const SectionSpec> categorySections(std::string_view page) noexcept
{
    if (page == "utility.playback")
        return kPlayback;
    if (page == "utility.sync")
        return kSync;
    if (page == "utility.midi")
        return kMidi;
    if (page == "utility.pads")
        return kPads;
    if (page == "utility.audio")
        return kAudio;
    if (page == "utility.display")
        return kDisplay;
    if (page == "utility.system")
        return kSystem;
    if (page == "utility.info")
        return kInfoPage;
    return {};
}

std::span<const SectionSpec> midiPortsSections() noexcept
{
    return kMidiPorts;
}
std::span<const SectionSpec> audioDeviceSections() noexcept
{
    return kAudioDevice;
}
std::span<const SectionSpec> outputMapSections() noexcept
{
    return kOutputMap;
}

int legalPortMode(int port, int mode) noexcept // v1 core::midi::legalPortMode
{
    mode = std::clamp(mode, 0, 4);
    if (port != kUsbPort)
        return mode;
    return mode == 1 || mode == 3 ? 1 : 0;
}

bool projectStored(std::optional<params::SettingId> settingId, std::string_view key) noexcept
{
    if (settingId)
        return isProjectSettingId(*settingId);
    return startsWith(key, "project.patternQuantize") || startsWith(key, "project.padStartsSequence") ||
           startsWith(key, "ribbon.pitch") || startsWith(key, "midi.in.rack") || startsWith(key, "midi.out.rack");
}
} // namespace gui::screens::utility
