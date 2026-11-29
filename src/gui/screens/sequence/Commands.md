# SEQUENCE commands (UiCommand ids; the current scene / pattern, one undo step each)

- `seq.showBar` — a = bar 0–3: the bar the screen shows (v1 `input::steps::setShownBar`): the step keys lock and toggle on it. Sent on entry (BAR1) and on every bar change.
- `seq.triggerType` — a = 0 FULL / 1 HALF / 2 PARAM: the type step entry writes (SEQ-011; v1 parameter `seq.triggerType`, no catalogue row yet; the screen also writes the value when the ParamSource knows the key).
- `seq.shift` — a = track 0–15, b = bar 0–3 (SHIFT AREA BAR) or −1 (ALL = the pattern), c = detents (±): rotates the track's triggers one step per detent, locks travel with the cells; consecutive detents one undo step (SEQ-036, v1 `core::perf::shiftSteps`).
- `seq.confirmClear` — a = track, b = bar 0–3, c = step mask of the bar (bit n = step n + 1; the targets, else all 16): asks the destructive message "CLEAR TRIGGERS" / "Clear N trigger(s) on track T, bar B?" with CANCEL (default) / CLEAR and, on CLEAR, clears those steps' triggers (undoable). Only sent when the steps hold at least one trigger (else the screen toasts "No triggers to clear").
- `seq.quantize` — a = track, b = bar, c = step mask as above: zeroes the steps' OFF SET (strength 100 %, v1 `quantizeOffsets`), undoable, no question. The screen toasts "Quantized N trigger(s)".

Target locks (columns 1–3 while targets exist) are written with `ParamSource::setLock(key, trackScope, step, value)`, step = the pattern step 1–64; v1 grouped one turn's writes into one undo step (the domain's to group).

View read: `sequence` (SequenceView.h): pattern length, the selected track's cells, the playing step.
