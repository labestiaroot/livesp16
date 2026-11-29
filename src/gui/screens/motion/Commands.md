# MOTION commands (UiCommand ids; the current scene / pattern, one undo step each)

- `motion.clearStep` — a = track 0–15, b = lock slot, c = step 0–63: removes that step's point (CLEAR STEP; a push on the zoomed lane's point).
- `motion.clear` — a = track, b = lock slot: removes the lane's every point and its ADD PARAMETER entry (CLEAR PARAMETER; v1 `clearMotion` with one slot). The screen toasts "MOTION CLEARED".
- `motion.confirmClearAll` — a = track, b = the lane count: asks the destructive message "CLEAR ALL MOTION" / "Clear the motion of N parameter(s) on track T, this pattern?" (CANCEL default / CLEAR) and, on CLEAR, clears every slot and the added lanes.
- `motion.addLane` — sent by the `motion.addParameter` popup (owned by the popups lane), a = track, b = lock slot: the domain sets the slot's bit in `MotionView::added` until a point is drawn; the screen selects the new lane.

Points are written with `ParamSource::setLock(key, trackScope, step 1–64, value)` (drawing, the strip's lane column, a push on an empty zoomed step); v1's `editMotion` coalesced one stroke into one undo step (the domain's to group). MOTION RECORD writes `track.motionRec`.

Popup ids opened: `motion.addParameter` (grouped list of `MotionView::slots` without a lane, track groups then FX1 / FX2; title ADD PARAMETER).

View read: `motion` (MotionView.h).
