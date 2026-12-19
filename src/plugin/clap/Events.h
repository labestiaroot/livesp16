// CLAP event lists of one block, fixed-size (the BlockEventList of PR #16, extended), and the conversion of the
// engine's notes into the plug-in's note dialect (plan §5.3, §10.2).
//
//   InputEvents    clap_input_events of one process()/flush() call; push keeps the list sorted by time (stable),
//                  as CLAP requires. Full = the event is dropped and counted.
//   OutputEvents   clap_output_events: keeps parameter values / gestures (the value cache, plan §10.2 "plugin output
//                  events update the value cache") and note ends; everything else is accepted and ignored.
//   NoteDialect    CLAP (note events with note ids, expressions) or MIDI (1.0 channel messages), from note-ports.
//   pushNote()     one engine NoteEvent in the chosen dialect at its frame.
//
// Audio thread (and the main thread for a flush while inactive): no allocation.
#pragma once

#include "engine/notes/NoteEvent.h"

#include <clap/events.h>

#include <array>
#include <cstdint>

namespace plugin::clap
{
enum class NoteDialect : std::uint8_t { None, Clap, Midi };

class InputEvents
{
public:
    static constexpr std::uint32_t kCapacity = 256;

    InputEvents() noexcept;
    InputEvents(const InputEvents&) = delete;
    InputEvents& operator= (const InputEvents&) = delete;

    const clap_input_events_t* list() const noexcept { return &iface_; }
    std::uint32_t size() const noexcept { return count_; }
    const clap_event_header_t* at(std::uint32_t i) const noexcept { return i < count_ ? &items_[i].header : nullptr; }
    void clear() noexcept { count_ = 0; }
    std::uint64_t dropped() const noexcept { return dropped_; }

    bool note(std::uint16_t type, std::uint32_t time, std::int32_t noteId, std::int16_t port, std::int16_t channel,
              std::int16_t key, double velocity) noexcept;
    bool expression(std::int32_t expressionId, std::uint32_t time, std::int32_t noteId, std::int16_t port,
                    std::int16_t channel, std::int16_t key, double value) noexcept;
    bool midi(std::uint32_t time, std::uint16_t port, std::uint8_t status, std::uint8_t d1, std::uint8_t d2) noexcept;
    bool paramValue(std::uint32_t time, clap_id id, double value, void* cookie) noexcept;
    bool paramGesture(std::uint16_t type, std::uint32_t time, clap_id id) noexcept;
    bool paramMod(std::uint32_t time, clap_id id, double amount, void* cookie) noexcept;

private:
    union Item
    {
        clap_event_header_t header;
        clap_event_note_t note;
        clap_event_note_expression_t expression;
        clap_event_midi_t midi;
        clap_event_param_value_t param;
        clap_event_param_gesture_t gesture;
        clap_event_param_mod_t mod;
    };
    Item* slot(std::uint32_t time) noexcept; // the place for an event at `time` (later ones moved up), or null

    std::array<Item, kCapacity> items_ {};
    std::uint32_t count_ = 0;
    std::uint64_t dropped_ = 0;
    clap_input_events_t iface_ {};
};

class OutputEvents
{
public:
    static constexpr std::uint32_t kCapacity = 256;
    struct Param
    {
        enum Kind : std::uint8_t { Value, Begin, End } kind;
        clap_id id;
        double value;
    };

    OutputEvents() noexcept;
    OutputEvents(const OutputEvents&) = delete;
    OutputEvents& operator= (const OutputEvents&) = delete;

    const clap_output_events_t* list() const noexcept { return &iface_; }
    void clear() noexcept
    {
        params_ = 0;
        noteEnds_ = 0;
    }
    std::uint32_t paramCount() const noexcept { return params_; }
    const Param& param(std::uint32_t i) const noexcept { return param_[i]; }
    std::uint32_t noteEnds() const noexcept { return noteEnds_; }
    const clap_event_note_t& noteEnd(std::uint32_t i) const noexcept { return noteEnd_[i]; }
    std::uint64_t dropped() const noexcept { return dropped_; }

private:
    static bool tryPush(const clap_output_events_t* list, const clap_event_header_t* e) noexcept;

    std::array<Param, kCapacity> param_ {};
    std::array<clap_event_note_t, kCapacity> noteEnd_ {};
    std::uint32_t params_ = 0, noteEnds_ = 0;
    std::uint64_t dropped_ = 0;
    clap_output_events_t iface_ {};
};

// Pushes one engine note event in `dialect` onto `out` (frame = e.frame, clamped to the block; key = 60 + the event's
// semitones, the pitch the router resolved: MIDI key, scale pad, transpose). On / Off carry the
// event's noteId (CLAP dialect; -1 for one that names no note: an Off of every held note of its key) so a plug-in's
// voice is released by the note that started it; a Choke with an id chokes that note, one without and AllOff are
// the wildcards of sp16plugins 4.5, port, channel, key and id all -1: NOTE_CHOKE / NOTE_OFF of every note (CLAP) or
// CC 120 / CC 123 (MIDI). Bend: `value` in semitones (±2 = MIDI 0…16383; CLAP:
// a TUNING expression of every note), Pressure 0–1, Cc (key = controller, value 0–127, MIDI only). Half / LockOnly
// are sample-track kinds: ignored. False = dropped (list full, or the dialect cannot carry it).
bool pushNote(InputEvents& out, NoteDialect dialect, std::int16_t port, const engine::notes::NoteEvent& e,
              std::uint32_t frames) noexcept;
} // namespace plugin::clap
