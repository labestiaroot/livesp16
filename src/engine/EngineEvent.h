// Lossless audio → message-thread events (plan §5.1 step 14): recorded steps, erased steps, switch done,
// live-sampling marks, overloads. Trivially copyable; an SPSC queue carries them, drained once per UI frame.
#pragma once

#include <cstdint>
#include <type_traits>

namespace engine
{
struct EngineEvent
{
    enum class Kind : std::uint8_t
    {
        RecordedHit,
        ErasedStep,
        SwitchDone,
        LiveSampleMark,
        Overload,
        // The MIDI stage (engine/midi_rt, plan §9.4): what MIDI IN changed, for the model and the display.
        MidiParam,  // a received CC set a parameter: value = params::ParamId, step = scene, track; amount = the value
                    // in parameter units (already applied in the engine: the domain updates the model, no repost)
        SyncTempo,  // the followed tempo (MIDI clock / PRO DJ LINK) for BPM/QUANTIZE: amount = BPM (0 = none/lost)
        MidiActivity // input on port `track` (at most every 50 ms per port): the MIDI indicator
    } kind = Kind::RecordedHit;
    std::uint8_t track = 0, step = 0;
    std::int16_t value = 0;   // velocity, scene × kPatterns + pattern, mark index … per kind
    std::int8_t offset24 = 0; // micro-timing of a recorded hit, −24…+24 = ±1 step (SEQ-005)
    std::uint8_t origin = 0;  // RecordedHit: kOriginLive (a pad / MIDI hit) or kOriginRepeat (touch strip REPEAT)
    static constexpr std::uint8_t kOriginLive = 0, kOriginRepeat = 1;
    // RecordedHit: a pitched hit (a MIDI note, a SCALE pad) and the semitones it played at (NoteEvent::semitones);
    // the recorder stores them as the step's PITCH lock (SEQ-041: the step replays what was heard).
    std::int8_t semitones = 0;
    bool pitched = false;
    std::int8_t slice = -1; // RecordedHit: slice lock index (0–63) of a SLICE-mode hit; −1 = none
    // RecordedHit / ErasedStep: the pattern the engine recorded into (−1 = not said: the UI's current one). A hit heard
    // before a pattern switch goes to the pattern that was playing.
    std::int8_t scene = -1, pattern = -1;
    float amount = 0.0f; // MidiParam / SyncTempo
};
static_assert(std::is_trivially_copyable_v<EngineEvent>);

// Where the engine's stages push events (the bridge's queue; tests use a vector). False = the queue is full (the
// event is dropped and counted by the queue).
class EventSink
{
public:
    virtual bool pushEvent(const EngineEvent&) noexcept = 0;

protected:
    ~EventSink() = default;
};
} // namespace engine
