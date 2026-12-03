# SAMPLING/EDIT and LIVE SAMPLING commands

v1 called the sampler directly (`m5::SamplingHost`). In v2 the screens send `UiCommand`s, and the app's sampling
session answers them. It publishes what the screens read in view `"sampling"` (`SamplingView.h`): the capture hub,
the unsaved takes, the live take, the transport and the session values. Tracks and scenes are 0-based. When the
session refuses a REC or an arm (for example, no memory for the capture ring), it shows its own toast.

| id | a | b | c | what |
|---|---|---|---|---|
| `sampling.screen` | 1 open / 0 closed | | | SAMPLING/EDIT opened or closed: `sampling.screenOpen` (SMP-008: scene switching blocked, MIDI remote selection ignored) and the input monitor (`routing.monitor`, MIX-050) follow it |
| `sampling.record` | track | scene | | REC, or a pad hit: standby on that track (the ring is allocated on first use) |
| `sampling.stop` | track | scene | | REC again: stop the take and keep it, or leave standby. Also sent when the screen closes during a take |
| `sampling.drop` | track | scene | | the take's own pad again: the take is thrown away (standby or recording) and its part file deleted |
| `sampling.discard` | track | scene | | sent by the `sampling.discard` popup's DISCARD: the unsaved take is thrown away and the replaced sample comes back (SMP-010) |
| `sampling.keep` | track | scene | | sent by the `sampling.discard` popup's SAVE…: the take (already written to `Recordings/`) stays on the track and is no longer unsaved |
| `sampling.normalize` / `sampling.fadeIn` / `sampling.fadeOut` | track | scene | | EDIT: the selection (START … START + LENGTH) brought to full scale / faded in / out; the whole sample is written to `Recordings/` as a new file and the track plays it with its region kept (undoable) |
| `sampling.saveSelection.<name>` | track | scene | 1 = SAVE & REPLACE | SAVE SELECTION: the selection written to `Recordings/<name>.wav` (the name rides on the id: UiCommand carries no text); SAVE & REPLACE also loads it onto the track |
| `sampling.autoTrim` | threshold dB (0 = -48 dB) | snapZero (> 0 = on; default on when a=0,b=0) | | AUTO TRIM: trims leading/trailing silence below threshold and snaps boundaries to zero-crossing |
| `sampling.autoNormalize` | target 0.1 dB (0 = -0.3 dB) | | | NORMALIZE: peak-normalizes the active take buffer to target dBFS |
| `sampling.zeroCross` | 0 both / 1 start / 2 end | | | Z-CROSS: snaps selection start/end boundaries to nearest zero-crossing within ±5 ms |
| `sampling.selectTake` | takeIndex (`0..takeCount-1`) | | | TAKE M/N: installs the selected take from multi-take history onto its track |
| `sampling.set` | setting (`SamplingSetting`) | value | | a session value changed (SOURCE, REC THRESHOLD, REC LENGTH, REC QUANTIZE, live TRACK, REC LENGTH, LOOP AFTER REC, NUDGE, SAVE TO). These have no catalogue row; the session keeps them and mirrors them in `SamplingView::settings` |
| `live.screen` | 1 open / 0 closed | | | LIVE SAMPLING opened or closed: `live.mode` (the live sampler listens) and the input monitor follow it |
| `live.arm` | scene | track | | REC: arm the track; recording starts at the next pattern-quantize boundary (SMP-022) |
| `live.disarm` | scene | track | | REC again: disarm, or abort the take |
| `live.retro` | 1 on / 0 off | | | RETRO: continuous ring-capture mode (mutually exclusive with overdub) |
| `live.overdub` | 1 on / 0 off / -1 toggle | scene | track | OVERDUB: arm or disarm a synced overdub pass on the active live take |
| `live.undoLayer` | | | | UNDO LAYER: restore the previous overdub layer onto the active live take's track |
| `live.nudge` | frames | | | NUDGE turned: the take window slides and the loop follows (SMP-024) |
| `live.unload` | scene | track | | UNLOAD: the live take leaves the track (undoable, SMP-025) |
| `live.save` | SAVE TO | | | SAVE: the live take goes to SAVE TO (LIBRARY = `<library>/Recordings`). The session toasts `Saved to Recordings/` or the failure |

SELECTION START and SELECTION END are written straight to the track's `playback.start`, `playback.loopStart` and
`playback.length` through the ParamSource, as v1 did.

## Popups (by id; another lane draws them)

- `sampling.editList`: the EDIT list (UID-781). BAR and BPM follow each other (REN-021); then SAVE SELECTION ›,
  NORMALIZE ›, FADE IN › and FADE OUT ›, applied to the selected track's selection.
- `sampling.saveSelection`: SAVE SELECTION (UID-780, SMP-009): `Save selection as:` with the proposed name, then
  CANCEL · SAVE & REPLACE (primary) · SAVE.
- `sampling.discard`: `Unsaved recording`, `Discard the recording?`, CANCEL / DISCARD / SAVE… (UID-784). The screen's
  LeaveGuard opens it when the selected track plays an unsaved take. DISCARD discards the take and SAVE… opens
  `sampling.saveSelection`. Unlike v1, the popup does not navigate on: once the take is gone, the next BACK or HOME
  leaves the screen.
