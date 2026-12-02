// Dynamic recording into the document (plan §3 domain/Recording; v1 StepController's recording part, spec SEQ-013/041/
// 046, EDT-U3): the engine's sequencer records while REC is armed and the transport runs, and reports each recorded
// hit (EngineEvent::RecordedHit: track, step, velocity, micro-timing, a pitched hit's semitones) and each step ERASE
// removed (ErasedStep). This class writes them into the current pattern as step edits, all of one recording pass in
// one CommandGroup labelled "RECORD" — one undo step (EDT-U3), the one SHIFT + REC undoes (A p.23, p.89). The pass
// closes when the transport stops or REC goes off (update()).
//
//   RecordedHit   the step's cell: FULL, the hit's velocity, its offset (−23…+23 of 1/24 step); a pitched hit locks
//                 PITCH to the track's pitch + the semitones played on a sample track, NOTE to NOTE 1 + the semitones
//                 on a MIDI / AS-1 track (SEQ-041: the step replays what was heard)
//   ErasedStep    the step's trigger is removed (its locks stay)
//
// Message thread only.
#pragma once

#include <cstdint>

namespace edit
{
class CommandBus;
}
namespace engine
{
struct EngineEvent;
}

namespace domain
{
class Recorder
{
public:
    explicit Recorder(edit::CommandBus& bus) noexcept : bus_(bus) {}

    // True when the event was a recording event (written into scene / pattern, the engine's current ones).
    bool onEvent(const engine::EngineEvent& e, int scene, int pattern);
    // Once per UI frame: the pass ends when REC is off or the transport is not running.
    void update(bool armed, bool running);

    bool passOpen() const noexcept { return open_; }
    std::uint64_t recorded() const noexcept { return recorded_; }
    std::uint64_t erased() const noexcept { return erased_; }

private:
    void begin();

    edit::CommandBus& bus_;
    bool open_ = false;
    std::uint64_t recorded_ = 0, erased_ = 0;
};
} // namespace domain
