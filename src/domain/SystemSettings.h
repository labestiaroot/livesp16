// The project-stored UTILITY settings (plan §12.2; v1 ProjectSettings and RibbonData): the MIDI IN / OUT switches and
// channel maps (Appendix A.1, model::MidiSettings) and the touch strip's user sets (TOUCH STRIP SETTING,
// model::RibbonSettings). Every edit goes through the CommandBus as one undo step; consecutive edits of the same value
// coalesce (an encoder turned through a range is one step). The GUI reaches them by the UTILITY keys of
// gui/screens/utility/SettingsColumns.h (projectSetting / setProjectSetting); the rest of the UTILITY keys are machine
// preferences (app::SettingsValues).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace edit
{
class CommandBus;
}

namespace model
{
struct Project;
struct RibbonItem;
} // namespace model

namespace domain::system
{
// ---- MIDI settings ----
enum class MidiField : unsigned char
{
    Clock,
    StartStop,
    NoteCc,
    SongPosition,
    Channel,          // legacy Rack 0 per track: IN 0 = OFF / 1–16, OUT 1–16 (A p.48: no OFF)
    MapMode,          // 0 = ByTrack (default), 1 = ByRack
    RackChannel,      // per rack (0..15): 0 = OFF, 1..16 = CH 1..16
    RackTrackChannel, // per (rack, track): 0 = OFF, 1..16 = CH 1..16
};

struct MidiTarget
{
    bool output = false;
    MidiField field = MidiField::Clock;
    int track = 0; // Channel / RackTrackChannel
    int rack = 0;  // RackChannel / RackTrackChannel (default 0 for backward compat)
};

int midiValue(const model::Project& p, const MidiTarget& t) noexcept;
// Clamps, does nothing when the value is already set; true when an edit was made.
bool setMidiValue(edit::CommandBus& bus, const MidiTarget& t, int value);
// Two-layer MIDI channel mapping convenience accessors/mutators (0 = ByTrack, 1 = ByRack; ch 0 = OFF, 1..16).
std::uint8_t midiMapMode(const model::Project& p, bool output) noexcept;
bool setMidiMapMode(edit::CommandBus& bus, bool output, std::uint8_t mode);
std::uint8_t midiRackChannel(const model::Project& p, bool output, int rack) noexcept;
bool setMidiRackChannel(edit::CommandBus& bus, bool output, int rack, int channel);
std::uint8_t midiRackTrackChannel(const model::Project& p, bool output, int rack, int track) noexcept;
bool setMidiRackTrackChannel(edit::CommandBus& bus, bool output, int rack, int track, int channel);
// CHANNEL MAPPING RESET: resets all MIDI channel tables (legacy + BY RACK + BY TRACK) for one direction — one undo
// step.
bool resetMidiChannels(edit::CommandBus& bus, bool output);
// Layer/rack-scoped CHANNEL MAPPING RESET: rack < 0 resets BY RACK layer; 0..15 resets BY TRACK layer for `rack` (and
// keeps legacy `channels` synced when rack == 0) — one undo step.
bool resetMidiChannels(edit::CommandBus& bus, bool output, int rack);

// ---- touch strip user sets (USER1 / USER2 × 8 places) ----
// The places in use are the front of the set (an empty target ends the list).
int ribbonItems(const model::Project& p, int set) noexcept;
double ribbonRange(const model::Project& p, int set, int place, bool top) noexcept;
// BOTTOM / TOP VALUE 0–1 of a place in use; true when changed.
bool setRibbonRange(edit::CommandBus& bus, int set, int place, bool top, double value);
// Puts `target` (a catalogue key) on `place`; a place past the list's end appends; a new target starts at the full
// range. An empty target deletes. True when changed.
bool assignRibbonItem(edit::CommandBus& bus, int set, int place, const std::string& target);
// Overload for typed RibbonItem targets (Catalogue, ClapTrack, ClapFx, MidiCc) with strict field validation.
bool assignRibbonItem(edit::CommandBus& bus, int set, int place, const model::RibbonItem& spec);
// Removes the item; the later ones move up. True when there was one.
bool deleteRibbonItem(edit::CommandBus& bus, int set, int place);
// TOUCH STRIP SETTING (PITCH RANGE): ±cents as one undo step.
bool setPitchRange(edit::CommandBus& bus, int bottomCents, int topCents);

// ---- the UTILITY keys stored in the project ----
bool isProjectSetting(std::string_view key) noexcept;
std::optional<float> projectSetting(const model::Project& p, std::string_view key, unsigned scope) noexcept;
// False when `key` is not a project setting.
bool setProjectSetting(edit::CommandBus& bus, std::string_view key, unsigned scope, float value);

// ---- machine preference keys owned by audio/hardware ----
// DWX3865 IC5202 analog input limiter (GPIO 134 LMT_xOFF/ON): stock firmware starts with limiter ON (1).
inline constexpr std::string_view kHwLimiterKey = "audio.hwLimiter";
inline constexpr bool kHwLimiterDefault = true;
// Master bus digital soft limiter (Mixer GlobalParam::MasterLimiter, MIX-021): default OFF (0).
inline constexpr std::string_view kMasterLimiterKey = "audio.masterLimiter";
inline constexpr bool kMasterLimiterDefault = false;
// PRO DJ LINK flexible compatibility: accept any valid player (outside kCompatible[]) in AUTO master selection.
inline constexpr std::string_view kPdjlAllowAllPlayersKey = "pdjl.allowAllPlayers";
inline constexpr bool kPdjlAllowAllPlayersDefault = false;
// PR-D2 (D-14): SEQUENCE FOLLOW — keep editing bar fixed while playing when OFF (default OFF).
inline constexpr std::string_view kSequenceFollowKey = "playback.sequenceFollow";
inline constexpr bool kSequenceFollowDefault = false;
// PR-D2 (D-16): DEVELOPER MODE — fail-closed OFF by default; gates desktop/diagnostic UTILITY pages.
inline constexpr std::string_view kDeveloperModeKey = "system.developerMode";
inline constexpr bool kDeveloperModeDefault = false;
// Live sampling input latency compensation in frames (0..8192, default 0): synced to ControlId::SamplingLatency.
inline constexpr std::string_view kLiveInputLatencyKey = "live.inputLatency";
inline constexpr int kLiveInputLatencyDefault = 0;
inline constexpr int kLiveInputLatencyMax = 8192;
} // namespace domain::system
