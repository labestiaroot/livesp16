# SET SLICE commands (UiCommand ids; the current scene, one undo step each)

- `slice.add` — a = track 0–15, b = current slice 0–63, c = play frame (−1 = not playing): adds a point inside the current slice (at the playhead when it is inside, else the slice's mid-point; v1 sc::addFrame).
- `slice.delete` — a = track, b = point 1–63: deletes an added point (grid points and slice 1 are not deletable).
- `slice.move` — a = track, b = point, c = target frame: moves the point's start (coarse: the domain snaps to a zero crossing within ±5 ms, SLC-006).
- `slice.moveFine` — as `slice.move`, without the zero-crossing snap (SHIFT, 1 frame a detent).
- `slice.area` — a = track, b = AREA 0–3: which 16 slices the pads play.
- `slice.setCount` — a = track, b = 2 … 64: GRID SLICE's choice (the popup has asked before discarding edited points).
- `slice.auto` — a = scene (−1 = current), b = track (−1 = current), c = sensitivityPct (1–100; <= 0 defaults to 50): transient-based AUTO SLICE (via `slice.grid` `AUTO SLICE` row or `SHIFT + ADD SLICE`).

Popup ids opened: `slice.grid` (GRID SLICE: 2, 4, 8, 16, 32, 64, AUTO SLICE; current ✓; "Reset N moved slice points?" before a count/auto change discards edited points).
