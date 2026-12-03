// What BPM/QUANTIZE shows that is not a catalogue parameter (view "bpmQuantize"): the record quantise grid of the
// QUANTIZE row (OFF, 1/32, 1/16T, 1/16, 1/8T, 1/8: the model's QuantizeUnit cannot hold it yet, a known model gap) and
// the metronome, and the AUDIO INPUT BPM reading (domain/InputBpm, polled while the view is read). Null view: 1/16
// (SEQ-042 default), metronome off, no reading. Edits are commands (Commands.md); SET writes project.tempo itself.
#pragma once

namespace gui::screens
{
struct BpmQuantizeView
{
    int recordQuantize = 3; // index into OFF, 1/32, 1/16T, 1/16, 1/8T, 1/8
    bool metronome = false;
    // AUDIO INPUT BPM (manual A p.16): the monitored input's tempo while the panel is open; invalid = "– – –".
    bool audioValid = false;
    float audioBpm = 0;
    // AUDIO IN sync (v2, app/AudioBeatSync) while it is the SYNC SOURCE: the box shows the followed grid's tempo
    // (state 0 searching, 1 locked, 2 holding) and TAP marks the beat heard now as beat 1 (command sync.beatOne).
    bool audioSync = false;
    int syncState = 0;
    float syncBpm = 0;
    bool barMarked = false;
    // External clock sync nudge phase offset in milliseconds (0.0f when centered or on internal sync).
    float nudgeOffsetMs = 0.0f;
};
} // namespace gui::screens
