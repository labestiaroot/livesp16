// The UTILITY lists (07-ui-design/screens/utility.md "Layout — UTILITY", UID-875…880, UI-326, SET-011/014; v1
// ui/screens/utility/SettingsList.cpp, Utility.cpp, SubPages.cpp): one body, "SettingsList", for every category page
// of the UTILITY panel (Categories.h, SettingsHub.cpp) and every sub-page (UID-880: CHANNEL MAPPING, MIDI PORTS, AUDIO
// DEVICE, OUTPUT CHANNEL MAP, LIBRARY LOCATIONS reuse the layout with the page name in the title band and the
// breadcrumb).
//
// Layout (template full): PanelTitle 16, 152, 1248, 48 (page name; right: "n sections" / the page's note); the list
// from y 200 to 608: section headers 36 tall (surface-3, caption, not focusable), rows 44 (zebra per section, name at
// x 56, value at x 664, a 1 lpx border divider at x 640 on value rows, › at x 1232 on rows that open a page), only
// whole rows drawn; Scrollbar 1256, 204, 4, 400. Editing (UID-877): the focused row's value cell becomes the inset
// box (ListRow editing: 648, y+4, 600 × 36, accent border, ‹ ›, value body-strong).
//
// Rows: v1's registrations (1.60 rows and Sixteen's, UID-220) regrouped by category, as tables here (v2 has no
// settings registry), and for the pages whose rows are data (CHANNEL MAPPING: 16 tracks;
// MIDI PORTS: one group per port; LIBRARY LOCATIONS: one row per location) from the UtilityView. A value row binds a
// key of the host's ParamSource (the UTILITY settings of SettingsColumns.h, or a catalogue parameter); the composite
// SYNC SOURCE (midi.syncSource + midi.syncPort), the value lists of a parameter (MIDI OUT MODE (DIN) / (USB) of
// midi.portMode, PATTERN QUANTIZE's STEP / BAR / PATTERN of project.patternQuantize), PITCH RANGE (ribbon.pitchTop /
// ribbon.pitchBottom) and AUDIO INTERFACE (the view's options) are resolved here. A row whose key the ParamSource does
// not know is disabled and shows "—".
//
// Input: turn = row focus (headers and disabled rows skipped); SHIFT + turn = first row of the next / previous section
// (UID-170); push on a value = edit: turn = change, live for preferences (BACK restores the value), shown only for
// project values (written on commit, one undo step); push = commit; BACK = cancel (a LeaveGuard: BACK stays on the
// page). v1 opened a ListPopup for a list of more than eight values (UID-878); PITCH RANGE opens its popup by id
// (utility.touchStrip.pitchRange), the other long lists edit inline until the popup layer takes list requests. Push on
// a › row opens its page (the focus is remembered: BACK returns to that row, UID-879); on an action row asks the
// popup layer (Commands.md); on an info row does nothing. Touch: tap a row = focus; tap the focused row = push; in
// editing, tap ‹ / › = step, elsewhere = commit.
#include "gui/screens/utility/SettingsList.h"

#include "gui/screens/utility/Categories.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/popups/SourcePicker.h"
#include "gui/screens/Screens.h"
#include "gui/screens/utility/UtilityView.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/ListRow.h"
#include "gui/widgets/Scrollbar.h"
#include "params/Ids.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace gui::screens
{
namespace utility
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr int kSyncProDjLink = -1; // syncPorts_ of the PRO DJ LINK option (midi.syncSource 2)
constexpr int kSyncAudioIn = -2;   // syncPorts_ of the AUDIO IN option (midi.syncSource 3, v2)
// PR-D2 D-16: Right live-settings pane inside 2-Pane Modal (kPaneRect {360, 136, 816, 552}, strict 4 lpx grid).
constexpr RectF kPaneHeader {kPaneRect.x, kPaneRect.y, kPaneRect.w, 44.0f};
constexpr float kX = kPaneRect.x, kW = kPaneRect.w - 12.0f, kListY = kPaneRect.y + 48.0f,
                kListBottom = kPaneRect.y + kPaneRect.h - 4.0f, kRowH = 44.0f, kHeaderH = 36.0f;
constexpr float kDividerX = 768.0f, kCellX = 772.0f, kValueX = 784.0f, kCellW = 384.0f;
constexpr RectF kScrollbarRect {kPaneRect.x + kPaneRect.w - 8.0f, kListY + 4.0f, 4.0f, kListBottom - kListY - 8.0f};
static_assert(L::onGrid(kPaneHeader) && L::onGrid(kScrollbarRect));
constexpr int kInlineMax = 8;  // UID-878: more values than this open a ListPopup
constexpr int kMaxPorts = 8;   // MIDI ports (DIN + USB on the unit; 8 is v1's)
constexpr int kUsbPort = 1;    // port 2 = USB (v1 core::midi::kUsbPort)
constexpr std::string_view kDash = "\xE2\x80\x94";

bool startsWith(std::string_view s, std::string_view p) noexcept
{
    return s.substr(0, p.size()) == p;
}

// ---- the pages' rows (v1 Utility.cpp / SubPages.cpp registrations, in their order keys' order) ----------------------
struct RowSpec
{
    enum class Kind : std::uint8_t
    {
        Value,
        Action,
        Info
    } kind;
    std::string_view label;
    std::string_view binds {}; // Value: the key ("id" or "id#scope", or a composite "settings.*")
    std::string_view opens {}; // Action: a screen id, or "action:<name>"
    std::string_view info {};  // Action / Info: the value source, or "needs:<condition>"
    bool devOnly = false;      // PR-D2 D-16: hidden unless state.developerMode == true
    bool disabled = false;     // PR-C0b: visibly greyed out and non-selectable / non-editable (unimplemented backend)
};
struct SectionSpec
{
    std::string_view title; // empty: no header
    std::span<const RowSpec> rows;
    bool devOnly = false; // PR-D2 D-16: entire section hidden unless developerMode == true
};
constexpr auto kValue = RowSpec::Kind::Value;
constexpr auto kAction = RowSpec::Kind::Action;
constexpr auto kInfo = RowSpec::Kind::Info;

// The category pages (Categories.h), Plug-and-Play SP-16 defaults with Developer Mode gating (PR-D2 D-16, D-19, PR-C0b).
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
    // AUDIO IN SOURCE (v2): the input AUDIO INPUT BPM and the AUDIO IN sync hear, whatever the SYNC SOURCE (push:
    // the SOURCE picker, inputs only). AUDIO IN OFFSET is listed while AUDIO IN is the SYNC SOURCE.
    {kAction, "AUDIO IN SOURCE", {}, "action:sync.audioSource", "sync.audioSource"},
    {kValue, "AUDIO IN OFFSET", "sync.audioOffset", {}, "needs:sync.audio"},
    {kValue, "LINK SETTING", "settings.linkStartStop", {}, "needs:sync.link", false, true},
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
    {kValue, "SENSITIVITY", "pads.sensitivity", {}, {}, false, true},
    {kValue, "MODE SELECT RESPONSE", "pads.modeSelectResponse"},
    {kValue, "PAD/BUTTON BRIGHTNESS", "lamps.brightness"},
    {kValue, "MUTE LED BRIGHTNESS", "lamps.mutedBrightness"}, // own: how bright a muted pad stays (OFF = dark)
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
    {kValue, "UI SCALE", "ui.scale", {}, {}, true, true},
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
    {kValue, "RESUME", "project.resume", {}, {}, false, true},
    {kValue, "AUTOSAVE", "settings.autosave", {}, {}, false, true},
};
constexpr SectionSpec kSystem[] = {{{}, kSystemRows}};

// INFORMATION (UI-328, UID-887): focusable, push does nothing.
constexpr RowSpec kInformation[] = {{kInfo, "Version No.", {}, {}, "version"},
                                   {kInfo, "DISK SPACE", {}, {}, "diskSpace"}};
constexpr SectionSpec kInfoPage[] = {{{}, kInformation}};
// The extension sections (EXTENSIONS, MIDI LEARN, v1 ext/ExtSettings.cpp) carry the feature flag ext.enabled, off by
// default: with SIXTEEN EXTENSIONS off they are empty and not shown (v1's plain UTILITY), so they are not listed here.

constexpr RowSpec kAllPorts[] = {
    {kValue, "CLOCK LOSS", "midi.clockLoss"},
    {kValue, "CLOCK WHILE STOPPED", "midi.clockWhileStopped"},
    {kValue, "OUTPUT LATENCY", "midi.outLatency", {}, {}, false, true},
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
    {kValue, "HYBRID", "audio.hybrid", {}, {}, true, true},
    {kValue, "PARITY MODE", "audio.parityMode", {}, {}, true, true},
};
constexpr SectionSpec kAudioDevice[] = {
    {"ENGINE", kAudioEngine},
    {"LIMITERS", kAudioLimiters},
    {"DEVELOPER", kAudioDev, true},
};

constexpr RowSpec kPorts[] = {
    {kValue, "AFS SEND", "audio.out.afsSend"},
    {kValue, "AFS RETURN", "audio.in.afsReturn"},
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

// MIDI OUT MODE (DIN) / (USB), manual 1.60 p.12 (midi.portMode: A = the DIN input "MIDI IN", B = USB IN).
struct ValueChoice
{
    int value;              // the parameter value
    std::string_view label; // what the row shows
};
constexpr ValueChoice kDinOutModes[] = {
    {0, "OUT"}, {1, "OUT+MIDI IN"}, {2, "OUT+USB IN"}, {3, "THRU (MIDI IN)"}, {4, "THRU (USB IN)"}};
constexpr ValueChoice kUsbOutModes[] = {{0, "OUT"}, {1, "OUT+MIDI IN"}};
// PATTERN QUANTIZE (UI-327): STEP / BAR / PATTERN of project.patternQuantize (OFF, STEP, BEAT, BAR, PATTERN); OFF and
// BEAT show as STEP (as v1's SceneSync mapped them).
constexpr ValueChoice kPatternQuantize[] = {{1, "STEP"}, {3, "BAR"}, {4, "PATTERN"}};
// PITCH RANGE (RIB-002): N Bipolar Semitones, N = 1…12, 24.
constexpr int kPitchOptions[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 24};
constexpr std::string_view kPitchRangePopup = "utility.touchStrip.pitchRange";

int legalPortMode(int port, int mode) noexcept // v1 core::midi::legalPortMode
{
    mode = std::clamp(mode, 0, 4);
    if (port != kUsbPort)
        return mode;
    return mode == 1 || mode == 3 ? 1 : 0;
}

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
    case params::SettingId::AudioHwLimiter:
    case params::SettingId::LiveInputLatency:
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

bool projectStored(std::optional<params::SettingId> settingId, std::string_view key) noexcept
{
    if (settingId)
        return isProjectSettingId(*settingId);
    return startsWith(key, "project.patternQuantize") || startsWith(key, "project.padStartsSequence") ||
           startsWith(key, "ribbon.pitch");
}

// ---- rows -----------------------------------------------------------------------------------------------------------
struct Binding
{
    enum class Store : std::uint8_t
    {
        None,
        Param,     // a ParamSource key (+ scope)
        Choice,    // the value list `choices` of a ParamSource key
        Sync,      // SYNC SOURCE: midi.syncSource + midi.syncPort
        Pitch,     // PITCH RANGE: ribbon.pitchTop / ribbon.pitchBottom
        Interface  // AUDIO INTERFACE: the view's options, the preference "audio.interface"
    } store = Store::None;
    std::optional<params::SettingId> settingId;
    std::string key; // the ParamSource key ("midi.portMode")
    const ColumnSpec* spec = nullptr;
    std::uint16_t scope = 0;
    std::span<const ValueChoice> choices {};
};

struct SettingsRow
{
    enum class Kind : std::uint8_t
    {
        Header,
        Value,
        Action,
        Info
    } kind = Kind::Info;
    std::string label;
    Binding bind {};
    std::string opens;  // Action: the screen it opens
    std::string action; // Action without a screen: "reset.midiIn" / "reset.midiOut" / "library.add" /
                        // "library.remove:<path>"
    std::string info;   // Info / Action value source: "version", "diskSpace", "audio.device", … or a fixed "=…"
    std::string needs {}; // "sync.link": disabled unless SYNC SOURCE = LINK
    bool disabled = false; // PR-C0b: declaratively disabled (visibly greyed out, non-selectable / non-editable)
    int track = 0;         // CHANNEL MAPPING: the track colour tick
};

Binding resolve(std::string_view binds, ParamSource& values)
{
    Binding b;
    if (binds.empty())
        return b;
    if (binds == "settings.midiOutModeDin" || binds == "settings.midiOutModeUsb")
    {
        const bool usb = binds == "settings.midiOutModeUsb";
        b.settingId = params::SettingId::MidiPortMode;
        b.key = std::string(params::toString(params::SettingId::MidiPortMode));
        b.spec = values.spec(b.key);
        if (b.spec == nullptr)
            return b;
        b.store = Binding::Store::Choice;
        b.scope = static_cast<std::uint16_t>(usb ? kUsbPort : 0); // DIN = port 1, USB = port 2
        b.choices = usb ? std::span<const ValueChoice>(kUsbOutModes) : std::span<const ValueChoice>(kDinOutModes);
        return b;
    }
    if (binds == "settings.patternQuantize")
    {
        b.key = "project.patternQuantize";
        b.spec = values.spec(b.key);
        if (b.spec != nullptr)
        {
            b.store = Binding::Store::Choice;
            b.choices = kPatternQuantize;
        }
        return b;
    }
    if (binds == "settings.audioInterface")
    {
        b.store = Binding::Store::Interface;
        return b;
    }
    if (binds == "settings.syncSource")
    {
        b.settingId = params::SettingId::MidiSyncSource;
        b.key = std::string(params::toString(params::SettingId::MidiSyncSource));
        b.spec = values.spec(b.key);
        if (b.spec != nullptr && values.spec(params::toString(params::SettingId::MidiSyncPort)) != nullptr)
            b.store = Binding::Store::Sync;
        return b;
    }
    if (binds == "settings.pitchRange")
    {
        b.key = "ribbon.pitchTop";
        b.spec = values.spec(b.key);
        if (b.spec != nullptr && values.spec("ribbon.pitchBottom") != nullptr)
            b.store = Binding::Store::Pitch;
        return b;
    }
    std::string_view base = binds;
    if (const auto hash = binds.find('#'); hash != std::string_view::npos)
    {
        b.scope = static_cast<std::uint16_t>(std::atoi(std::string(binds.substr(hash + 1)).c_str()));
        base = binds.substr(0, hash);
    }
    b.settingId = params::settingIdFromString(base);
    b.key = std::string(base);
    b.spec = values.spec(base);
    if (b.spec != nullptr)
        b.store = Binding::Store::Param;
    return b; // None: shown disabled
}

SettingsRow valueRow(std::string label, std::string_view binds, ParamSource& values)
{
    SettingsRow r;
    r.kind = SettingsRow::Kind::Value;
    r.label = std::move(label);
    r.bind = resolve(binds, values);
    return r;
}

SettingsRow header(std::string label)
{
    SettingsRow r;
    r.kind = SettingsRow::Kind::Header;
    r.label = std::move(label);
    return r;
}

// midi.syncSource: 0 INTERNAL, 1 MIDI CLOCK, 2 PRO DJ LINK, 3 AUDIO IN (−1: no such setting).
int syncSourceValue(ParamSource& values)
{
    const auto key = params::toString(params::SettingId::MidiSyncSource);
    if (values.spec(key) == nullptr)
        return -1;
    return static_cast<int>(std::lround(values.get(key, 0)));
}

void addSections(std::span<const SectionSpec> sections, std::vector<SettingsRow>& out, ParamSource& values,
                 const UtilityView* view, bool devMode)
{
    for (const auto& s : sections)
    {
        if (s.devOnly && ! devMode)
            continue;
        std::vector<SettingsRow> rows;
        for (const auto& spec : s.rows)
        {
            if (spec.devOnly && ! devMode)
                continue;
            if (spec.info == "needs:keyboard" && view != nullptr && ! view->keyboard)
                continue; // KEYBOARD MAP on a platform without a keyboard (the hardware)
            if (spec.info == "needs:backlight" && (view == nullptr || ! view->backlight))
                continue; // LCD BRIGHTNESS: only where the platform drives the backlight (the unit)
            if (spec.info == "needs:screen" && (view == nullptr || ! (view->backlight || view->standby)))
                continue; // SCREEN SAVER: the unit's (a desktop has its own)
            if (spec.info == "needs:standby" && (view == nullptr || ! view->standby))
                continue; // AUTO STANDBY: only where the platform has a standby (the unit)
            if (spec.info == "needs:touchCalibration" && (view == nullptr || ! view->touchCalibration))
                continue; // TOUCH PANEL CALIBRATION: the unit's touch panel (a desktop pointer needs none)
            if (spec.info == "needs:bootmenu" && (view == nullptr || ! view->bootmenu))
                continue; // EXIT TO BOOTMENU: only when launched from the bootmenu
            if (spec.info == "needs:massStorage" && (view == nullptr || ! view->massStorage))
                continue; // USB MASS STORAGE MODE: only on platforms that support it
            if (spec.info == "needs:analogLoop" && (view == nullptr || view->filter != "ANALOG (filter loop)"))
                continue; // ANALOG INPUT LIMITER: only on hardware with the analog filter loop board
            if (startsWith(spec.info, "audio.usb.") && (view == nullptr || view->interfaceState.empty()))
                continue; // the interface rows: only while an interface is chosen
            if (spec.info == "needs:sync.pdjl" && syncSourceValue(values) != 2)
                continue;
            if (spec.info == "needs:sync.audio" && syncSourceValue(values) != 3)
                continue;
            SettingsRow r;
            r.label = std::string(spec.label);
            r.disabled = spec.disabled;
            switch (spec.kind)
            {
            case RowSpec::Kind::Value:
                r.kind = SettingsRow::Kind::Value;
                r.bind = resolve(spec.binds, values);
                if (spec.info == "needs:sync.link")
                    r.needs = "sync.link";
                break;
            case RowSpec::Kind::Action:
                r.kind = SettingsRow::Kind::Action;
                if (startsWith(spec.opens, "action:"))
                    r.action = std::string(spec.opens.substr(7));
                else
                    r.opens = std::string(spec.opens);
                if (! startsWith(spec.info, "needs:")) // a condition, not a value to show
                    r.info = std::string(spec.info);
                break;
            case RowSpec::Kind::Info:
                r.kind = SettingsRow::Kind::Info;
                r.info = std::string(spec.info);
                break;
            }
            rows.push_back(std::move(r));
        }
        if (rows.empty())
            continue;
        if (! s.title.empty())
            out.push_back(header(std::string(s.title)));
        for (auto& r : rows)
            out.push_back(std::move(r));
    }
}

// The rows of a page (a category or a sub-page), headers included.
std::vector<SettingsRow> buildRows(std::string_view page, ParamSource& values, const UtilityView* view, bool devMode)
{
    std::vector<SettingsRow> out;
    if (page == "utility.channelMapIn" || page == "utility.channelMapOut")
    {
        const bool in = page == "utility.channelMapIn";
        for (int t = 0; t < base::kTracks; ++t)
        {
            auto r = valueRow("TRACK " + std::to_string(t + 1), in ? "midi.in.channel" : "midi.out.channel", values);
            r.bind.scope = static_cast<std::uint16_t>(t);
            r.track = t + 1;
            out.push_back(std::move(r));
        }
        return out;
    }
    if (page == "utility.midiPorts")
    {
        addSections(kMidiPorts, out, values, view, devMode);
        const auto ports =
            view != nullptr ? std::span<const std::string>(view->midiPorts) : std::span<const std::string>();
        if (ports.empty())
        {
            SettingsRow r;
            r.kind = SettingsRow::Kind::Info;
            r.label = "NO MIDI PORT";
            r.info = "=connect a MIDI device";
            out.push_back(header("PORTS"));
            out.push_back(std::move(r));
        }
        for (std::size_t p = 0; p < ports.size() && p < static_cast<std::size_t>(kMaxPorts); ++p)
        {
            const auto n = std::to_string(p);
            out.push_back(header(ports[p].empty() ? "PORT " + std::to_string(p + 1) : ports[p]));
            out.push_back(valueRow("IN", "midi.portIn#" + n, values));
            // DIN and USB: MACHINE SETTING's MIDI OUT MODE rows (the manual's values); further ports: every mode.
            out.push_back(valueRow("OUT MODE",
                                   p == 0   ? std::string("settings.midiOutModeDin")
                                   : p == 1 ? std::string("settings.midiOutModeUsb")
                                            : "midi.portMode#" + n,
                                   values));
            out.push_back(valueRow("CLOCK OFFSET", "midi.portOffset#" + n, values));
        }
        return out;
    }
    if (page == "utility.library")
    {
        int n = 0;
        if (view != nullptr)
            for (const auto& l : view->libraryLocations)
            {
                SettingsRow r;
                r.label = n == 0 ? std::string("LIBRARY ROOT")
                                 : (l.label.empty() ? "LOCATION " + std::to_string(n) : l.label);
                r.info = "=" + l.path;
                if (l.removable)
                {
                    r.kind = SettingsRow::Kind::Action;
                    r.action = "library.remove:" + l.path;
                }
                else
                    r.kind = SettingsRow::Kind::Info;
                out.push_back(std::move(r));
                ++n;
            }
        if (n == 0)
        {
            SettingsRow r;
            r.kind = SettingsRow::Kind::Info;
            r.label = "LIBRARY ROOT";
            r.info = "=" + std::string(kDash);
            out.push_back(std::move(r));
        }
        // Extra locations of the preference list that the view did not list (not mounted now).
        if (view != nullptr)
            for (const auto& path : view->savedLocations)
                if (std::none_of(view->libraryLocations.begin(), view->libraryLocations.end(),
                                 [&](const LibraryLocation& l) { return l.path == path; }))
                {
                    SettingsRow r;
                    r.kind = SettingsRow::Kind::Action;
                    r.label = "LOCATION " + std::to_string(n++);
                    r.info = "=" + path;
                    r.action = "library.remove:" + path;
                    out.push_back(std::move(r));
                }
        SettingsRow add;
        add.kind = SettingsRow::Kind::Action;
        add.label = "ADD LOCATION\xE2\x80\xA6";
        add.action = "library.add";
        out.push_back(std::move(add));
        return out;
    }
    if (page == "utility.audioDevice")
        addSections(kAudioDevice, out, values, view, devMode);
    else if (page == "utility.outputMap")
        addSections(kOutputMap, out, values, view, devMode);
    else
        addSections(categorySections(page), out, values, view, devMode);
    return out;
}

std::string_view pageNote(std::string_view page)
{
    if (page == "utility.channelMapIn")
        return "track \xE2\x86\x90 receive channel";
    if (page == "utility.channelMapOut")
        return "track \xE2\x86\x92 send channel";
    if (page == "utility.outputMap")
        return "interface channel pairs";
    return {};
}

// ---- the remembered focus (UI-009, UID-879), per host and page ------------------------------------------------------
std::map<std::pair<const void*, std::string>, int>& memory()
{
    static std::map<std::pair<const void*, std::string>, int> m; // rt-ok: message thread
    return m;
}

class SettingsBody final : public Widget, public LeaveGuard
{
public:
    SettingsBody(const ScreenSpec& screen, const BodyArgs& a, bool drawSidebar = true)
        : host_(a.host), page_(screen.id), title_(screen.title), drawSidebar_(drawSidebar)
    {
        if (host_ == nullptr)
            return;
        devMode_ = effectiveDevMode();
        rebuildRows();
        makeSyncOptions();
        focus_ = next(-1, 1);
        if (auto it = memory().find({host_, page_}); it != memory().end() && focusable(it->second))
            focus_ = it->second; // BACK from a sub-page lands on the row that opened it (UID-879)
        if (focus_ < 0)
            focus_ = 0;
        scroll();
    }
    ~SettingsBody() override
    {
        if (host_ != nullptr)
            memory()[{host_, page_}] = focus_;
    }

    RectF bounds() const noexcept override { return drawSidebar_ ? kModalInner : kPaneRect; }
    bool dirty(double) const override
    {
        const auto* v = view();
        if (host_ != nullptr && effectiveDevMode() != devMode_)
            return true;
        // DISK SPACE arrives from a worker; the interface's LATENCY / DRIFT / DROPS change while it runs.
        return v != nullptr && (v->diskBytes != drawnDisk_ || formatLiveText(*v).view() != drawnLive_.view());
    }
    static FixedText<256> formatLiveText(const UtilityView& v) noexcept
    {
        FixedText<256> out {};
        out.format("%.*s|%.*s|%.*s|%.*s|%.*s", static_cast<int>(v.interfaceState.size()), v.interfaceState.data(),
                   static_cast<int>(v.interfaceLatency.size()), v.interfaceLatency.data(),
                   static_cast<int>(v.interfaceDrift.size()), v.interfaceDrift.data(),
                   static_cast<int>(v.interfaceDrops.size()), v.interfaceDrops.data(),
                   static_cast<int>(v.interfaceRouting.size()), v.interfaceRouting.data());
        return out;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const float rad = std::min(ctx.style.cornerRadius, 2.0f);
        if (host_ != nullptr && effectiveDevMode() != devMode_)
            const_cast<SettingsBody*>(this)->refreshForDevMode();
        if (drawSidebar_)
            drawCategorySidebar(dl, ctx, categoryIndexFor(page_));
        if (const auto* v = view())
        {
            drawnDisk_ = v->diskBytes;
            drawnLive_ = formatLiveText(*v);
        }
        // Right pane header inside 2-Pane Modal.
        dl.fill(kPaneHeader, p.surface2, rad);
        dl.stroke(kPaneHeader, p.borderStrong, ctx.style.outlineWidth, rad);
        const float hdrCy = kPaneHeader.y + kPaneHeader.h * 0.5f;
        dl.text(kPaneHeader.x + 20, hdrCy, Align::Left, TextStyleId::Title, p.text1, title_);
        if (isCategory(page_))
            note_.format("%d setting%s", settings_, settings_ == 1 ? "" : "s");
        else
            note_.set(pageNote(page_));
        dl.text(kPaneHeader.right() - 20, hdrCy, Align::Right, TextStyleId::Caption, p.text2, note_.view());
        float y = kListY;
        int shown = 0;
        for (int i = first_; i < static_cast<int>(rows_.size()); ++i)
        {
            const auto& row = rows_[static_cast<std::size_t>(i)];
            const bool head = row.kind == SettingsRow::Kind::Header;
            const float h = head ? kHeaderH : kRowH;
            if (y + h > kListBottom + 0.5f)
                break;
            const RectF r {kX, y, kW, h};
            ListRowModel m;
            m.label = row.label;
            m.header = head;
            m.zebra = zebra_[static_cast<std::size_t>(i)]; // per section, so a row keeps its fill while scrolling
            m.disabled = ! head && ! available(row);
            m.focused = i == focus_ && ! head && ! m.disabled;
            m.opens = row.kind == SettingsRow::Kind::Action && ! row.opens.empty();
            m.labelX = 24;
            m.valueX = kCellX + 8 - kX; // the editing cell starts 8 lpx before this
            const bool editingHere = editing_ && i == focus_;
            char* buf = text_[static_cast<std::size_t>(shown % kMaxShown)];
            int len = 0;
            if (! head)
                len = valueText(row, editingHere ? editValue_ : currentValue(row), buf, kTextN);
            const std::string_view value(buf, static_cast<std::size_t>(std::clamp(len, 0, kTextN - 1)));
            if (editingHere)
            {
                m.editing = true;
                m.value = value;
            }
            ListRow::draw(dl, ctx, r, m);
            if (row.kind == SettingsRow::Kind::Value || row.kind == SettingsRow::Kind::Info)
                if (! editingHere)
                    draw::vline(dl, kDividerX, y + 8, y + h - 8, p.border);
            if (! editingHere && ! value.empty())
                dl.text(kValueX, y + h / 2, Align::Left, TextStyleId::Body,
                        m.disabled ? p.text3 : (m.focused ? p.text1 : p.text2), value);
            if (! head && experimental(row, editingHere ? editValue_ : currentValue(row)))
                dl.text(kX + kW - 16, y + h / 2, Align::Right, TextStyleId::Caption, p.warn, "EXPERIMENTAL");
            if (row.track > 0)
                dl.fill({kX + 12, y + 12, 4, 20}, theme::trackColour(row.track), 1);
            y += h;
            ++shown;
        }
        ScrollbarModel sm;
        sm.total = static_cast<float>(rows_.size());
        sm.visible = static_cast<float>(shown);
        sm.first = static_cast<float>(first_);
        Scrollbar::draw(dl, ctx, kScrollbarRect, sm);
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        const bool shift = host_->state().shift;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (editing_)
                editTurn(e.value, shift);
            else if (shift)
                jumpSection(e.value);
            else
                moveFocus(e.value);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            if (editing_)
                editCommit();
            else
                push();
            return true;
        }
        if (touch::isTouch(e) && e.value == touch::kDown)
        {
            const float x = touch::x(e), y = touch::y(e);
            if (drawSidebar_)
            {
                if (const int cat = hitCategorySidebar(x, y); cat >= 0)
                {
                    if (editing_)
                        editCancel();
                    const auto targetId = kCategories[static_cast<std::size_t>(cat)].id;
                    if (targetId != page_)
                        host_->open(targetId);
                    return true;
                }
            }
            if (editing_)
            {
                editTouch(x, y);
                return true;
            }
            if (! contains(kPaneRect, x, y))
                return false;
            const int i = rowAt(y);
            if (i < 0 || ! focusable(i))
                return false;
            if (i == focus_)
                push(); // a tap on the focused row = push (on its value: enter editing)
            else
            {
                focus_ = i;
                scroll();
            }
            return true;
        }
        return false;
    }

    // LeaveGuard: BACK while editing cancels the edit and stays (v1's EditCapture took BACK); HOME / another screen
    // cancels it and leaves.
    bool mayLeave(std::string_view target) override
    {
        if (! editing_)
            return true;
        editCancel();
        return ! target.empty();
    }

private:
    static constexpr int kMaxShown = 12, kTextN = 96;

    const UtilityView* view() const { return host_ != nullptr ? host_->viewAs<UtilityView>(kUtilityView) : nullptr; }
    ParamSource& values() const { return host_->values(); }
    // The EXPERIMENTAL tag (v2) at the right of the value, in the warning colour, also while the value is edited:
    // SYNC SOURCE SELECT on AUDIO IN, an external AUDIO INTERFACE, HYBRID on.
    bool experimental(const SettingsRow& row, float v) const
    {
        if (row.kind != SettingsRow::Kind::Value)
            return false;
        const int o = static_cast<int>(std::lround(v));
        switch (row.bind.store)
        {
        case Binding::Store::Sync:
            return o >= 0 && o < static_cast<int>(syncPorts_.size()) &&
                   syncPorts_[static_cast<std::size_t>(o)] == kSyncAudioIn;
        case Binding::Store::Interface: return o != 0;
        case Binding::Store::None:
        case Binding::Store::Param:
        case Binding::Store::Choice:
        case Binding::Store::Pitch:
            return o != 0 && row.bind.settingId == params::SettingId::AudioHybrid;
        }
        return false;
    }
    // AUDIO IN SOURCE's code (L+R summed is not offered to an input tap: LINE IN).
    int audioInSource() const
    {
        const auto key = params::toString(params::SettingId::SyncAudioSource);
        if (values().spec(key) == nullptr)
            return popups::kSourceLine;
        const int code = popups::clampSource(static_cast<int>(std::lround(values().get(key, 0))));
        return code == popups::kSourceLineSum ? popups::kSourceLine : code;
    }

    // SYNC SOURCE SELECT (manual 1.60 p.13): INTERNAL / PRO DJ LINK / AUDIO IN / DIN MIDI / USB MIDI whatever is
    // connected (SYNC PORT 1 = DIN, 2 = USB), then any further port by name (ours), and a SYNC PORT saved for a port
    // that is not there now. PRO DJ LINK (midi.syncSource 2) and AUDIO IN (3, v2: the beat of the monitored input)
    // are offered where the setting has those values (LINK, SYN-014, is P2).
    void makeSyncOptions()
    {
        syncOptions_.assign(1, "INTERNAL");
        syncPorts_.assign(1, 0);
        if (const auto* spec = values().spec("midi.syncSource"); spec != nullptr && spec->maxValue >= 2)
        {
            syncOptions_.push_back("PRO DJ LINK");
            syncPorts_.push_back(kSyncProDjLink);
        }
        if (const auto* spec = values().spec("midi.syncSource"); spec != nullptr && spec->maxValue >= 3)
        {
            syncOptions_.push_back("AUDIO IN");
            syncPorts_.push_back(kSyncAudioIn);
        }
        for (int p = 1; p <= 2; ++p)
        {
            syncOptions_.push_back(p == 1 ? "DIN MIDI" : "USB MIDI");
            syncPorts_.push_back(p);
        }
        const auto* v = view();
        int saved = 0;
        if (values().spec("midi.syncPort") != nullptr)
            saved = static_cast<int>(std::lround(values().get("midi.syncPort", 0)));
        for (int p = 3; p <= kMaxPorts; ++p)
        {
            const auto i = static_cast<std::size_t>(p - 1);
            const bool named = v != nullptr && i < v->midiPorts.size() && ! v->midiPorts[i].empty();
            if (! named && p != saved)
                continue;
            syncOptions_.push_back("MIDI CLOCK (" + (named ? v->midiPorts[i] : "PORT " + std::to_string(p)) + ")");
            syncPorts_.push_back(p);
        }
    }

    // AUDIO INTERFACE (external USB audio interface plan §4.1): INTERNAL, the connected interfaces by name, and the
    // saved one when it is not connected.
    int interfaceCount() const
    {
        const auto* v = view();
        if (v == nullptr || v->interfaces.empty())
            return 1;
        return static_cast<int>(v->interfaces.size()) + (v->interfaces.front().key.empty() ? 0 : 1);
    }
    std::string_view interfaceLabel(int i) const
    {
        const auto* v = view();
        if (v == nullptr || v->interfaces.empty())
            return "INTERNAL";
        const int offset = v->interfaces.front().key.empty() ? 0 : 1;
        if (i < offset)
            return "INTERNAL";
        const int last = static_cast<int>(v->interfaces.size()) - 1;
        return v->interfaces[static_cast<std::size_t>(std::clamp(i - offset, 0, last))].label;
    }
    int interfaceIndex() const
    {
        const auto* v = view();
        if (v == nullptr || v->interfaces.empty())
            return 0;
        const int offset = v->interfaces.front().key.empty() ? 0 : 1;
        for (std::size_t i = 0; i < v->interfaces.size(); ++i)
            if (v->interfaces[i].key == v->interfaceKey)
                return static_cast<int>(i) + offset;
        return 0;
    }

    bool available(const SettingsRow& row) const
    {
        if (row.disabled)
            return false;
        switch (row.kind)
        {
        case SettingsRow::Kind::Header:
            return false;
        case SettingsRow::Kind::Info:
            return true;
        case SettingsRow::Kind::Action:
            return ! row.opens.empty() || ! row.action.empty();
        case SettingsRow::Kind::Value:
            if (row.bind.store == Binding::Store::Interface)
                return true;
            if (row.bind.store == Binding::Store::None || row.bind.spec == nullptr)
                return false;
            if (row.needs == "sync.link")
                return false; // SYNC SOURCE has no LINK option yet (SYN-014, P2)
            return true;
        }
        return false;
    }
    bool focusable(int i) const
    {
        if (i < 0 || i >= static_cast<int>(rows_.size()))
            return false;
        return available(rows_[static_cast<std::size_t>(i)]);
    }

    // PITCH RANGE: the option of a symmetric ±N range, −1 for an asymmetric one (an imported project).
    int pitchOption() const
    {
        const long top = std::lround(values().get("ribbon.pitchTop", 0));
        const long bottom = std::lround(values().get("ribbon.pitchBottom", 0));
        if (top != -bottom || top % 100 != 0)
            return -1;
        for (int i = 0; i < static_cast<int>(std::size(kPitchOptions)); ++i)
            if (kPitchOptions[i] * 100 == top)
                return i;
        return -1;
    }

    float currentValue(const SettingsRow& row) const
    {
        const auto& b = row.bind;
        switch (b.store)
        {
        case Binding::Store::None:
            return 0;
        case Binding::Store::Interface:
            return static_cast<float>(interfaceIndex());
        case Binding::Store::Param:
            return values().get(b.key, b.scope);
        case Binding::Store::Pitch:
            return static_cast<float>(pitchOption());
        case Binding::Store::Choice:
        {
            int v = static_cast<int>(std::lround(values().get(b.key, b.scope)));
            if (b.settingId == params::SettingId::MidiPortMode) // a value the port cannot take shows as what it means
                v = legalPortMode(b.scope, v);
            for (std::size_t o = 0; o < b.choices.size(); ++o)
                if (b.choices[o].value == v)
                    return static_cast<float>(o);
            return 0;
        }
        case Binding::Store::Sync:
        {
            const float source = values().get(b.key, 0);
            if (source < 0.5f)
                return 0;
            const int pi =
                source > 2.5f   ? kSyncAudioIn
                : source > 1.5f ? kSyncProDjLink
                                : static_cast<int>(std::lround(values().get(params::toString(params::SettingId::MidiSyncPort), 0)));
            const auto it = std::find(syncPorts_.begin(), syncPorts_.end(), pi);
            return it != syncPorts_.end() ? static_cast<float>(it - syncPorts_.begin()) : 1.0f;
        }
        }
        return 0;
    }

    int optionCount(const SettingsRow& row) const
    {
        const auto& b = row.bind;
        switch (b.store)
        {
        case Binding::Store::Sync:
            return static_cast<int>(syncOptions_.size());
        case Binding::Store::Interface:
            return interfaceCount();
        case Binding::Store::Choice:
            return static_cast<int>(b.choices.size());
        case Binding::Store::Pitch:
            return static_cast<int>(std::size(kPitchOptions));
        case Binding::Store::Param:
        {
            const bool list = b.spec->kind == ColumnSpec::Kind::Enum || b.spec->kind == ColumnSpec::Kind::Bool ||
                              b.settingId == params::SettingId::MidiInChannel ||
                              b.settingId == params::SettingId::MidiOutChannel;
            return list ? static_cast<int>(std::lround(b.spec->maxValue - b.spec->minValue)) + 1 : 0;
        }
        case Binding::Store::None:
            break;
        }
        return 0;
    }

    float stepValue(const SettingsRow& row, float v, int detents, bool fine) const
    {
        const auto& b = row.bind;
        if (b.store == Binding::Store::Param)
            return b.spec->step(v, detents, fine);
        if (b.store == Binding::Store::Pitch && v < 0)
            v = 0; // an imported asymmetric range: the first turn lands on ±2 (option 1)
        return static_cast<float>(std::clamp(static_cast<int>(std::lround(v)) + detents, 0, optionCount(row) - 1));
    }

    int valueText(const SettingsRow& row, float v, char* buf, int n) const
    {
        buf[0] = 0;
        const auto size = static_cast<std::size_t>(n);
        if (row.kind == SettingsRow::Kind::Info || row.kind == SettingsRow::Kind::Action)
            return infoText(row.info, buf, n);
        if (row.kind != SettingsRow::Kind::Value)
            return 0;
        const auto& b = row.bind;
        auto put = [&](std::string_view s) {
            return std::snprintf(buf, size, "%.*s", static_cast<int>(s.size()), s.data());
        };
        switch (b.store)
        {
        case Binding::Store::Interface:
            return put(interfaceLabel(static_cast<int>(std::lround(v))));
        case Binding::Store::None:
            return put(kDash);
        case Binding::Store::Sync:
        {
            const auto i = static_cast<std::size_t>(
                std::clamp(static_cast<int>(std::lround(v)), 0, static_cast<int>(syncOptions_.size()) - 1));
            return put(syncOptions_[i]);
        }
        case Binding::Store::Choice:
        {
            const int last = static_cast<int>(b.choices.size()) - 1;
            return put(b.choices[static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(v)), 0, last))].label);
        }
        case Binding::Store::Pitch:
        {
            const int o = static_cast<int>(std::lround(v));
            if (o >= 0)
            {
                const int semis = kPitchOptions[std::clamp(o, 0, static_cast<int>(std::size(kPitchOptions)) - 1)];
                return std::snprintf(buf, size, semis == 1 ? "%d Bipolar Semitone" : "%d Bipolar Semitones", semis);
            }
            // An imported asymmetric range (utility.md): "−200 / +700 cents".
            return std::snprintf(buf, size, "\xE2\x88\x92%ld / +%ld cents",
                                 -std::lround(values().get("ribbon.pitchBottom", 0)),
                                 std::lround(values().get("ribbon.pitchTop", 0)));
        }
        case Binding::Store::Param:
            return std::max(0, b.spec->formatValue(v, buf, n));
        }
        return 0;
    }

    int infoText(const std::string& source, char* buf, int n) const
    {
        const auto size = static_cast<std::size_t>(n);
        const auto* v = view();
        auto put = [&](std::string_view s) {
            if (s.empty())
                s = kDash;
            return std::snprintf(buf, size, "%.*s", static_cast<int>(s.size()), s.data());
        };
        if (source.empty())
            return 0;
        if (source[0] == '=')
            return put(std::string_view(source).substr(1));
        if (source == "version")
            return put(v != nullptr ? std::string_view(v->version) : std::string_view());
        if (source == "diskSpace") // "212.4 GB", "850 MB", "—"
        {
            const double bytes = v != nullptr ? v->diskBytes : -1;
            if (bytes < 0)
                return put(kDash);
            return bytes >= 1e9 ? std::snprintf(buf, size, "%.1f GB", bytes / 1e9)
                                : std::snprintf(buf, size, "%.0f MB", bytes / 1e6);
        }
        if (source == "audio.device")
            return put(v != nullptr ? std::string_view(v->audioDevice) : std::string_view());
        if (source == "audio.format")
            return put(v != nullptr ? std::string_view(v->audioFormat) : std::string_view());
        if (source == "audio.inputs")
            return put(v != nullptr ? std::string_view(v->inputs) : std::string_view());
        if (source == "audio.filter")
            return put(v != nullptr ? std::string_view(v->filter) : std::string_view());
        if (source == "audio.usb.state")
            return put(v != nullptr ? std::string_view(v->interfaceState) : std::string_view());
        if (source == "audio.usb.latency")
            return put(v != nullptr ? std::string_view(v->interfaceLatency) : std::string_view());
        if (source == "audio.usb.drift")
            return put(v != nullptr ? std::string_view(v->interfaceDrift) : std::string_view());
        if (source == "audio.usb.drops")
            return put(v != nullptr ? std::string_view(v->interfaceDrops) : std::string_view());
        if (source == "audio.usb.routing")
            return put(v != nullptr ? std::string_view(v->interfaceRouting) : std::string_view());
        if (source == "sync.audioSource") // "LINE IN", "USB 3/4 · Scarlett 8i6 USB", "… (NOT CONNECTED)"
        {
            const int code = audioInSource();
            const auto* inputs = host_->viewAs<popups::InputSourcesView>(popups::kInputSourcesView);
            char shortText[24];
            popups::sourceShort(code, shortText, sizeof shortText, popups::SourceUse::Monitor);
            const bool usb = popups::decodeSource(code).usb;
            const bool present = popups::sourcePresent(inputs, code, popups::SourceUse::Monitor);
            const std::string_view device = usb && inputs != nullptr ? std::string_view(inputs->interfaceName) : "";
            return std::snprintf(buf, size, "%s%s%.*s%s", shortText, device.empty() ? "" : " \xC2\xB7 ",
                                 static_cast<int>(device.size()), device.data(), present ? "" : " (NOT CONNECTED)");
        }
        if (source == "controllers")
        {
            const int c = v != nullptr ? v->controllers : -1;
            return c < 0 ? put(kDash) : std::snprintf(buf, size, "%d connected", c);
        }
        if (source == "library.count")
        {
            const auto l = v != nullptr ? v->libraryLocations.size() : 0;
            return std::snprintf(buf, size, "%zu location%s", l, l == 1 ? "" : "s");
        }
        if (source == "midi.count")
        {
            const auto l = v != nullptr ? v->midiPorts.size() : 0;
            return std::snprintf(buf, size, "%zu port%s", l, l == 1 ? "" : "s");
        }
        return 0;
    }

    void write(const SettingsRow& row, float v)
    {
        const auto& b = row.bind;
        switch (b.store)
        {
        case Binding::Store::None:
            return;
        case Binding::Store::Interface: // the app switches the device (an option not connected falls back to INTERNAL)
            host_->command(
                {"audio.selectInterface", std::clamp(static_cast<int>(std::lround(v)), 0, interfaceCount() - 1)});
            rebuildRows(); // the interface's rows follow the choice (after this row)
            return;
        case Binding::Store::Pitch:
        {
            const int last = static_cast<int>(std::size(kPitchOptions)) - 1;
            const int o = std::clamp(static_cast<int>(std::lround(v)), 0, last);
            const float cents = static_cast<float>(kPitchOptions[o] * 100);
            values().set("ribbon.pitchTop", 0, cents);
            values().set("ribbon.pitchBottom", 0, -cents);
            return;
        }
        case Binding::Store::Param:
            values().set(b.key, b.scope, b.spec->clamp(v));
            if (b.settingId)
            {
                switch (*b.settingId)
                {
                case params::SettingId::UiTheme:
                    host_->state().dark = true; // PR-D2 D-19: TORAIZ PRO STUDIO dark-only canonical theme
                    break;
                case params::SettingId::PlaybackSequenceFollow:
                    host_->state().sequenceFollow = v >= 0.5f;
                    break;
                case params::SettingId::SystemDeveloperMode:
                    host_->state().developerMode = v >= 0.5f;
                    devMode_ = host_->state().developerMode;
                    rebuildRows();
                    break;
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
                case params::SettingId::SceneBpmPolicy:
                case params::SettingId::ProjectResume:
                case params::SettingId::SettingsAutosave:
                case params::SettingId::UiScale:
                case params::SettingId::UiEnvAutoZoom:
                case params::SettingId::UiShowDsp:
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
                case params::SettingId::AudioHwLimiter:
                case params::SettingId::LiveInputLatency:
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
                    break;
                }
            }
            return;
        case Binding::Store::Choice:
        {
            const auto o = static_cast<std::size_t>(
                std::clamp(static_cast<int>(std::lround(v)), 0, static_cast<int>(b.choices.size()) - 1));
            values().set(b.key, b.scope, static_cast<float>(b.choices[o].value));
            return;
        }
        case Binding::Store::Sync:
        {
            const int option = static_cast<int>(std::lround(v));
            const int port = option > 0 && option < static_cast<int>(syncPorts_.size())
                                 ? syncPorts_[static_cast<std::size_t>(option)]
                                 : 0;
            const float was = values().get(b.key, 0);
            const float source = port == kSyncAudioIn     ? 3.0f
                                 : port == kSyncProDjLink ? 2.0f
                                 : port > 0               ? 1.0f
                                                          : 0.0f;
            values().set(b.key, 0, source);
            if (port > 0)
                values().set("midi.syncPort", 0, static_cast<float>(port));
            if ((was > 1.5f || source > 1.5f) && std::lround(was) != std::lround(source))
                rebuildRows(); // PRO DJ LINK's / AUDIO IN's rows follow (after this row)
            return;
        }
        }
    }
    // Shown only while turning, written on commit (project values: one undo step; AUDIO INTERFACE: one switch).
    static bool commitOnly(const SettingsRow& row) noexcept
    {
        return row.bind.store == Binding::Store::Interface || row.bind.store == Binding::Store::Pitch ||
               projectStored(row.bind.settingId, row.bind.key);
    }

    // ---- editing ----
    void editTurn(int detents, bool fine)
    {
        const auto& row = rows_[static_cast<std::size_t>(focus_)];
        editValue_ = stepValue(row, editValue_, detents, fine);
        if (! commitOnly(row))
            write(row, editValue_); // live preview (BACK restores)
    }
    void editCommit()
    {
        editing_ = false;
        const auto& row = rows_[static_cast<std::size_t>(focus_)];
        if (editValue_ != savedValue_ || ! commitOnly(row))
            write(row, editValue_);
    }
    void editCancel()
    {
        editing_ = false;
        const auto& row = rows_[static_cast<std::size_t>(focus_)];
        if (! commitOnly(row))
            write(row, savedValue_);
    }
    // A touch while editing: ‹ / › step, anywhere else commits.
    void editTouch(float x, float y)
    {
        const int i = rowAt(y);
        if (i == focus_ && x >= kCellX && x < kCellX + 40)
            editTurn(-1, false);
        else if (i == focus_ && x >= kCellX + kCellW - 40 && x < kCellX + kCellW)
            editTurn(1, false);
        else
            editCommit();
    }

    // ---- navigation ----
    int next(int from, int dir) const
    {
        for (int i = from + dir; i >= 0 && i < static_cast<int>(rows_.size()); i += dir)
            if (focusable(i))
                return i;
        return -1;
    }
    void moveFocus(int detents)
    {
        const int dir = detents > 0 ? 1 : -1;
        for (int k = 0; k < std::abs(detents); ++k)
        {
            const int n = next(focus_, dir);
            if (n < 0)
                break;
            focus_ = n;
        }
        scroll();
    }
    bool isHeader(int i) const
    {
        return i >= 0 && i < static_cast<int>(rows_.size()) &&
               rows_[static_cast<std::size_t>(i)].kind == SettingsRow::Kind::Header;
    }
    void jumpSection(int detents)
    {
        // The first focusable row of the next (previous) section.
        const int dir = detents > 0 ? 1 : -1;
        for (int k = 0; k < std::abs(detents); ++k)
        {
            int h = focus_;
            if (dir < 0)
            {
                // the header of the focused row's section, then the one before it
                while (h >= 0 && ! isHeader(h))
                    --h;
                if (next(h, 1) != focus_ && h >= 0)
                {
                    focus_ = next(h, 1);
                    continue;
                }
                --h;
                while (h >= 0 && ! isHeader(h))
                    --h;
                const int n = next(std::max(-1, h), 1);
                if (n >= 0)
                    focus_ = n;
            }
            else
            {
                ++h;
                while (h < static_cast<int>(rows_.size()) && ! isHeader(h))
                    ++h;
                const int n = next(h, 1);
                if (n >= 0)
                    focus_ = n;
            }
        }
        scroll();
    }
    void numberRows()
    {
        zebra_.assign(rows_.size(), 0);
        int z = 0;
        for (std::size_t i = 0; i < rows_.size(); ++i)
            z = rows_[i].kind == SettingsRow::Kind::Header ? 0 : (zebra_[i] = z, z + 1);
    }
    float heightOf(int i) const { return isHeader(i) ? kHeaderH : kRowH; }
    // Keeps the focused row (and its section header, when it fits) in view.
    void scroll()
    {
        if (rows_.empty())
        {
            first_ = 0;
            return;
        }
        const int last = static_cast<int>(rows_.size()) - 1;
        focus_ = std::clamp(focus_, 0, last);
        first_ = std::clamp(first_, 0, last);
        if (focus_ < first_)
            first_ = focus_;
        if (first_ > 0 && first_ == focus_ && isHeader(first_ - 1))
            --first_;
        for (;;)
        {
            float y = kListY;
            for (int i = first_; i <= focus_; ++i)
                y += heightOf(i);
            if (y <= kListBottom + 0.5f || first_ >= focus_)
                break;
            ++first_;
        }
    }
    int rowAt(float y) const
    {
        float top = kListY;
        for (int i = first_; i < static_cast<int>(rows_.size()); ++i)
        {
            const float h = heightOf(i);
            if (top + h > kListBottom + 0.5f)
                break;
            if (y >= top && y < top + h)
                return i;
            top += h;
        }
        return -1;
    }

    void push()
    {
        if (! focusable(focus_))
            return;
        const auto& row = rows_[static_cast<std::size_t>(focus_)];
        switch (row.kind)
        {
        case SettingsRow::Kind::Header:
        case SettingsRow::Kind::Info:
            return; // info rows: push does nothing (utility.md)
        case SettingsRow::Kind::Action:
            if (! row.opens.empty())
            {
                memory()[{host_, page_}] = focus_;
                host_->open(row.opens);
            }
            else
                runAction(row);
            return;
        case SettingsRow::Kind::Value:
            break;
        }
        // UID-878: a list of more than kInlineMax values is a ListPopup. PITCH RANGE's is the popup layer's
        // (utility.touchStrip.pitchRange); the others edit inline until the popup layer takes list requests.
        if (optionCount(row) > kInlineMax && row.bind.store == Binding::Store::Pitch && host_->open(kPitchRangePopup))
            return;
        // Inline editing: the value cell becomes the inset box (UID-877).
        savedValue_ = editValue_ = currentValue(row);
        editing_ = true;
    }

    // Actions ask the popup layer (their questions are its popups) and the domain (Commands.md).
    void runAction(const SettingsRow& row)
    {
        if (row.action == "reset.midiIn" || row.action == "reset.midiOut") // SET-002: asks first
        {
            host_->open(row.action == "reset.midiIn" ? "utility.channelMapReset.in" : "utility.channelMapReset.out");
            return;
        }
        if (row.action == "sync.audioSource")
        {
            popups::openSourcePicker(*host_, {popups::SourceUse::Monitor, audioInSource(), "AUDIO IN SOURCE",
                                              [host = host_](int code) {
                                                  host->values().set("sync.audioSource", 0, static_cast<float>(code));
                                              }});
            return;
        }
        if (row.action == "system.exitBootmenu")
        {
            host_->command({"system.exitBootmenu"});
            return;
        }
        if (row.action == "system.massStorage") // asks first before switching USB gadget mode
        {
            host_->open("utility.confirm.massStorage");
            return;
        }
        if (row.action == "library.add")
        {
            host_->open("utility.library.add");
            return;
        }
        if (startsWith(row.action, "library.remove:"))
        {
            const auto* v = view();
            int index = 0;
            if (v != nullptr)
                for (std::size_t i = 0; i < v->savedLocations.size(); ++i)
                    if (row.action.substr(15) == v->savedLocations[i])
                        index = static_cast<int>(i);
            host_->command({"library.selectLocation", index});
            host_->open("utility.library.remove");
        }
    }

    bool effectiveDevMode() const
    {
        if (host_ == nullptr)
            return false;
        if (host_->state().developerMode)
            return true;
        const auto key = params::toString(params::SettingId::SystemDeveloperMode);
        return values().spec(key) != nullptr && values().get(key, 0) >= 0.5f;
    }
    void rebuildRows()
    {
        rows_ = buildRows(page_, host_->values(), view(), devMode_);
        numberRows();
        settings_ = 0;
        if (isCategory(page_))
            for (const auto& r : rows_)
                settings_ += r.kind == SettingsRow::Kind::Header ? 0 : 1;
        if (focus_ < 0 || focus_ >= static_cast<int>(rows_.size()) || ! focusable(focus_))
            focus_ = std::max(0, next(-1, 1));
        scroll();
    }
    void refreshForDevMode()
    {
        devMode_ = effectiveDevMode();
        rebuildRows();
    }

    ScreenHost* host_;
    std::string page_, title_;
    bool drawSidebar_ = true;
    bool devMode_ = false;
    std::vector<SettingsRow> rows_;
    std::vector<int> zebra_; // the zebra index of each row within its section
    std::vector<std::string> syncOptions_; // SYNC SOURCE values, read on entry
    std::vector<int> syncPorts_;           // the SYNC PORT of each SYNC SOURCE value (0 = INTERNAL)
    int settings_ = 0, focus_ = -1, first_ = 0;
    bool editing_ = false;
    float editValue_ = 0, savedValue_ = 0;
    mutable double drawnDisk_ = -1;
    mutable FixedText<256> drawnLive_ {};
    mutable char text_[kMaxShown][kTextN] {};
    mutable FixedText<48> note_;
};

std::unique_ptr<Widget> makeSettingsList(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<SettingsBody>(s, a, true);
}

constexpr ScreenSpec page(std::string_view id, std::string_view title, std::string_view tab,
                          std::string_view parent = "utility")
{
    return ScreenSpec {.id = id,
                       .title = title,
                       .parent = parent,
                       .body = BodyTemplate::Full,
                       .contextBar = ContextBarKind::Menu,
                       .rail = {},
                       .bodyComponent = "SettingsList",
                       .strip = {tab, {}},
                       .modal = true};
}
} // namespace

std::unique_ptr<Widget> makeSettingsPane(const ScreenSpec& s, const BodyArgs& a, bool drawSidebar)
{
    return std::make_unique<SettingsBody>(s, a, drawSidebar);
}

void forgetUtilityFocus() noexcept
{
    memory().clear();
    forgetHubFocus();
}

std::vector<std::string> rowLabels(std::string_view page, ParamSource& values, const UtilityView* view)
{
    const auto devKey = params::toString(params::SettingId::SystemDeveloperMode);
    const bool devMode = values.spec(devKey) != nullptr && values.get(devKey, 0) >= 0.5f;
    std::vector<std::string> out;
    for (const auto& r : buildRows(page, values, view, devMode))
        if (r.kind != SettingsRow::Kind::Header)
            out.push_back(r.label);
    return out;
}
} // namespace utility

void registerUtility(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("SettingsList", &utility::makeSettingsList);
    bodies.add("SettingsHub", &utility::makeSettingsHub);
    screens.add(ScreenSpec {.id = "utility",
                            .title = "UTILITY",
                            .parent = "home",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "SettingsHub",
                            .strip = {"UTILITY", {}},
                            .modal = true});
    for (const auto& c : utility::kCategories)
        screens.add(utility::page(c.id, c.title, c.title));
    screens.add(utility::page("utility.channelMapIn", "CHANNEL MAPPING (MIDI IN)", "CHANNEL MAPPING", "utility.midi"));
    screens.add(utility::page("utility.channelMapOut", "CHANNEL MAPPING (MIDI OUT)", "CHANNEL MAPPING", "utility.midi"));
    screens.add(utility::page("utility.midiPorts", "MIDI PORTS", "MIDI PORTS", "utility.midi"));
    screens.add(utility::page("utility.audioDevice", "AUDIO DEVICE", "AUDIO DEVICE", "utility.audio"));
    screens.add(utility::page("utility.outputMap", "OUTPUT CHANNEL MAP", "OUTPUT CHANNEL MAP", "utility.audio"));
    screens.add(utility::page("utility.library", "LIBRARY LOCATIONS", "LIBRARY LOCATIONS", "utility.system"));
}
} // namespace gui::screens
