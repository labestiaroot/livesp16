// The key chords of the panel (plan §12.3): the single place for the manual's Appendix 2 combinations (A p.89) and the
// freesp16 extras. A chord is a held modifier (SHIFT, PATTERN, the MUTE mode key) plus a pressed control, valid in a
// context (a lit mode key, the pad mode, what the screen captures). surface::InputRouter looks every press up here
// first; the most specific matching row (highest std::popcount(ch.held)) wins, breaking ties by table order. Rows whose
// action is Shell are the shell's own chords (fine adjust, folder jump, zoom, SHIFT + HOME …): the router passes the
// event on and does nothing else.
#pragma once

#include "domain/Performer.h"
#include "hal/Controls.h"

#include <cstdint>
#include <string_view>

namespace surface
{
enum Held : std::uint8_t
{
    kHeldNone = 0,
    kHeldShift = 1u << 0,
    kHeldPattern = 1u << 1, // the PATTERN key
    kHeldMute = 1u << 2,    // the MUTE pad-mode key (SOLO while held)
};

enum class When : std::uint8_t
{
    Always,
    ScaleLit,    // the SCALE pad mode is on
    SliceLit,    // the SLICE pad mode is on
    MuteMode,    // the pads are in MUTE mode (the key lit)
    NotMuteMode, // any other pad mode
    RecFree,     // the screen does not take REC (the samplers do)
};

enum class ChordAction : std::uint8_t
{
    SceneManager,      // open SCENE MANAGER (shown: close it)
    SetScale,          // open SET SCALE of the selected track
    SetSlice,          // open SET SLICE of the selected track
    LiveSampling,      // open LIVE SAMPLING
    UndoRecordingPass, // undo the last dynamic-recording pass
    PatternLength,     // pattern-length mode on the step keys
    ClearTriggers,     // clear that pad's track's triggers in the current pattern
    Solo,              // toggle that pad's track's solo
    MuteOthers,        // mute every other track; the same again unmutes all
    PauseTrack,        // that pad's track pauses (the engine: SHIFT + pad)
    ExitToBootmenu,    // held 1.5 s: exit to the boot menu (SHIFT + USB STOP)
    SafeEject,         // held 2 s: safe eject of the removable media
    Undo,              // SHIFT + BACK: global undo
    RedoOrUtility,     // SHIFT + HOME: tap = global redo, hold >= 600 ms = UTILITY
    Shell,             // the shell's own chord: passed on unchanged
};

enum class Target : std::uint8_t
{
    Control, // exactly `control`
    AnyPad,
    AnyKnob,
};

struct Chord
{
    std::uint8_t held; // Held bits that must be down
    Target target;
    hal::Control control; // Target::Control
    When when;
    ChordAction action;
    std::string_view source; // manual page or "freesp16"
};

using hal::Control;
// clang-format off
inline constexpr Chord kChords[] = {
    {kHeldMute | kHeldShift,    Target::AnyPad,  Control::Count,          When::Always,      ChordAction::MuteOthers,        "A p.89"},
    {kHeldPattern | kHeldShift, Target::AnyPad,  Control::Count,          When::Always,      ChordAction::ClearTriggers,     "A p.23"},
    {kHeldMute,                 Target::AnyPad,  Control::Count,          When::Always,      ChordAction::Solo,              "freesp16"},
    {kHeldShift,                Target::AnyPad,  Control::Count,          When::MuteMode,    ChordAction::MuteOthers,        "A p.89"},
    {kHeldShift,             Target::AnyPad,  Control::Count,          When::NotMuteMode, ChordAction::PauseTrack,        "A p.89"},
    {kHeldShift,             Target::AnyKnob, Control::Count,          When::Always,      ChordAction::Shell,             "A p.89"}, // fine adjust
    {kHeldShift,             Target::Control, Control::Selector,       When::Always,      ChordAction::Shell,             "A p.89"}, // folder jump, zoom, 0.1 BPM
    {kHeldShift,             Target::Control, Control::SelectorPush,   When::Always,      ChordAction::Shell,             "A p.89"}, // ARRANGER start from
    {kHeldShift,             Target::Control, Control::Rec,            When::RecFree,     ChordAction::UndoRecordingPass, "A p.23, p.89"},
    {kHeldShift,             Target::Control, Control::Pattern,        When::Always,      ChordAction::PatternLength,     "A p.89"},
    {kHeldShift,             Target::Control, Control::Home,           When::Always,      ChordAction::RedoOrUtility,     "livesp16"}, // tap=Redo, hold 600ms=UTILITY
    {kHeldShift,             Target::Control, Control::Back,           When::Always,      ChordAction::Undo,              "livesp16"}, // global undo
    {kHeldShift,             Target::Control, Control::PadModeTrack,   When::Always,      ChordAction::LiveSampling,      "A p.89"},
    {kHeldShift,             Target::Control, Control::Scene,          When::Always,      ChordAction::SceneManager,      "freesp16"},
    {kHeldShift,             Target::Control, Control::PadModeScale,   When::ScaleLit,    ChordAction::SetScale,          "freesp16"},
    {kHeldShift,             Target::Control, Control::PadModeSlice,   When::SliceLit,    ChordAction::SetSlice,          "freesp16"},
    {kHeldShift,             Target::Control, Control::ExtCopy,        When::Always,      ChordAction::Shell,             "freesp16"}, // duplicate
    {kHeldShift,             Target::Control, Control::ExtClear,       When::Always,      ChordAction::Shell,             "freesp16"}, // clear
    {kHeldShift,             Target::Control, Control::ExtPaste,       When::Always,      ChordAction::Shell,             "freesp16"}, // swap
    {kHeldShift,             Target::Control, Control::ExtTap,         When::Always,      ChordAction::Shell,             "freesp16"}, // BPM/QUANTIZE
    {kHeldShift,             Target::Control, Control::UsbStop,        When::Always,      ChordAction::ExitToBootmenu,    "livesp16"},
    {kHeldNone,              Target::Control, Control::UsbStop,        When::Always,      ChordAction::SafeEject,         "BM"},
};
// clang-format on

// What a chord's context is made of at the moment of a press.
struct ChordContext
{
    std::uint8_t held = kHeldNone;
    domain::PadMode mode = domain::PadMode::Play;
    std::uint32_t captures = 0; // surface::Capture bits of the current screen
};

// The most specific row (highest std::popcount(ch.held)) that matches a press of `c` in `ctx`, null = none.
const Chord* findChord(hal::Control c, const ChordContext& ctx) noexcept;
} // namespace surface
