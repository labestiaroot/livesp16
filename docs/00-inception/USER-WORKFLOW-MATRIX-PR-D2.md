# User Workflow Matrix E2E: `SP16:LIVE` `PR-D2` — UI Overhaul & `Devices Matrix` (`WF-D2-01` .. `WF-D2-18`)

> **Document ID:** `USER-WORKFLOW-MATRIX-PR-D2` · **Product:** `SP16:LIVE` (`projects/livesp16/`, `AGPL-3.0-only`, Pure C++20, **`0% JUCE`**)  
> **Branch / PR Target:** `feat/d2-ui-overhaul-matrix` (base `two-layer @ ce740378`) → **`PR #49`** · **Wave:** `Wave 0 (Inception & Spec-First)`  
> **Parent Specification:** [`PRD-PR-D2-UI-OVERHAUL.md`](./PRD-PR-D2-UI-OVERHAUL.md) · **Baseline Companion:** [`USER-WORKFLOW-MATRIX-V5-MULTIRACK.md`](./USER-WORKFLOW-MATRIX-V5-MULTIRACK.md)  
> **Wire-to-Glass Architecture (`ADR-011`):** 5-Phase Deterministic Trace (**Gesto** → **Surface/Shell** → **Bridge/Wire** → **Engine/Model/HW** → **Vidrio/LEDs**) on `800×480 px` (`1280×768 lpx`, `4 lpx` grid), `GlesRenderer`/`SoftRasterizer`, `hal::ControlEvent`, `EngineBridge` SPSC/MPSC, `UiFeed`, and `subucom_spi0.1` LEDs  
> **Clean-Room & Safety Policy:** `INV-FW-03` (zero dm-crypt key names/bytes, zero RFC 1918 IPs, zero absolute host paths — repo-relative or `${WORKSPACE_ROOT}` only)

---

## 1. Workflow Coverage Index (`WF-D2-01` .. `WF-D2-18`)

| ID | Workflow Title | Tied Decisions & Invariants | Target Epic(s) |
| :---: | :--- | :--- | :---: |
| **`WF-D2-01`** | Compact Chrome (`208 lpx`), Unified `ContextBar` (`[XY FX]` Reserved) & Auto-Collapse `KnobStrip` | `D-01`, `D-02`, `D-03`, `INV-D2-01..03` | `E2` |
| **`WF-D2-02`** | `SceneView` Dual `4×4` Asymmetric (`RACKS 44% \| TRACKS 56%`), Fade-Out Focus & `SHIFT` Edit Overlay | `D-04`, `INV-D2-04` | `E3` |
| **`WF-D2-03`** | `Mixer` `FolderTabs` (`[RACKS \| TRACKS]`), Actions, Direct-Over-VU Drag (`16` Channels), Frame-Only Selection & `Peak dB` | `D-07`, `D-18`, `INV-D2-07` | `E1`, `E3` |
| **`WF-D2-04`** | `Mixer` Widened Bus Return Faders (`SND A` / `SND B` / `MST`, `48 lpx`, `markerOver = true`) & Legacy `mixer.afs` | `D-07`, `INV-D2-07`, `INV-D2-08` | `E3` |
| **`WF-D2-05`** | `BUSES` (`device.matrix`) — `TRACKS` Touch Scroll (`0` `T1-8`/`T9-16`) & `RACKS 1-16` (`16×4` Matrix) | `D-06`, `D-18`, `INV-D2-06` | `E1`, `E3` |
| **`WF-D2-06`** | `BUSES` (`device.matrix`) — `GLOBAL BUSES` (`Send A/B`, `Master`, `Prophet-6 AFS`) & `fx.select` Round-Trip | `D-06`, `INV-D2-06`, `INV-MR-05` | `E1`, `E3` |
| **`WF-D2-07`** | `BUSES` (`device.matrix`) — `OUTPUTS` (`O1` 1-Tap Patchbay Matrix) & Zero Dev/Debug Subtitles | `D-06`, `D-07`, `D-18`, `INV-D2-06` | `E1`, `E3` |
| **`WF-D2-08`** | `DeviceView` (`device.fx`) — Zero Redundant Circular Knobs, Expanded Visuals & `FolderTabs` Scopes | `D-05`, `D-18`, `INV-D2-05` | `E3` |
| **`WF-D2-09`** | `TrackMenu` Calm Signal-Flow (`Sample`/`MIDI`/`Thru`/`AS-1`/`Plugin`), `16`-LED Footer & Rename `8` Quick-Chips | `D-10`, `D-17`, `INV-D2-10` | `E4` |
| **`WF-D2-10`** | `Playback` (`track.playback`) Restored Stock Edit Bar (`[TRIM\|NORM\|FADE IN\|FADE OUT\|REV]`), `Rail 160`, `ZoomGauge` & `Overview 44` | `D-09`, `Lote 4+`, `INV-D2-11` | `E2`, `E4` |
| **`WF-D2-11`** | `Sequence` & `Motion` — Physical `Bar1..4` Contextual Focus, Zero Touch `BAR1..4` & `SEQUENCE FOLLOW` (`OFF` → `ON`) | `D-11`, `D-14`, `INV-D2-10` | `E1`, `E4` |
| **`WF-D2-12`** | `MIDI Note`, `CC1`/`CC2` Floating Modals (`1:1`), `Plugin` (`HDSLAVE`) & `Sampling` (`Left Rail 160`) | `D-09`, `D-14`, `D-15`, `INV-D2-09` | `E4` |
| **`WF-D2-13`** | `Render Audio` Two-Layer (`MASTER + 16 RACKS` vs `TRACKS` `FolderTabs`) & `Project` `2`-Column Floating Modals | `D-15`, `D-18`, `INV-D2-02` | `E4` |
| **`WF-D2-14`** | Parameter Modals `1:1` (`AMP ENV`, `LFO`, `SET SCALE` `SHIFT+SCALE`, `BROWSE`, `bpmQuantize`), Owner Bar Fix (`Shell.cpp:275`) & `SHIFT = Fine Tune` | `D-12`, `D-13`, `D-17`, `INV-D2-09` | `E2`, `E4` |
| **`WF-D2-15`** | `UID-913` Live Performance Passthrough & Automatic `KnobStrip` Collapse + `STEP n` P-Lock Override | `D-02`, `D-13`, `INV-D2-02`, `INV-D2-09` | `E2` |
| **`WF-D2-16`** | `UTILITY` `2`-Panes Modal — Plug-and-Play `AUDIO` (`4` Controls), `DEVELOPER MODE: OFF → ON` & Full-Screen `touchCalibration` | `D-16`, `INV-D2-12` | `E1`, `E4` |
| **`WF-D2-17`** | `5` Unused / Legacy Screens (`trackSetting` `SHIFT+UTILITY`, `sceneManager`, `track.fx1/2`, `mixer.busFx`) — Lazy `0%` CPU / `0` RAM | `D-08`, `D-17`, `INV-D2-08` | `E2`, `E4` |
| **`WF-D2-18`** | Pioneer Industrial Rigid Grammar (`D-18`), `Light` Removal & Zero-Alloc `ThemeStyle` Across `54/54` Screens (`800×480` / `armel`) | `D-18`, `D-19`, `INV-D2-13..16` | `E2`, `E5` |

---

## 2. Detailed Wire-to-Glass E2E Workflows (`WF-D2-01` .. `WF-D2-18`)

### `WF-D2-01`: Compact Chrome (`208 lpx`), Unified `ContextBar` & Auto-Collapse `KnobStrip`
- **Preconditions:** `SP16:LIVE` booted on `home` (`SceneView`), `2` active FX devices project-wide, transport running at `128.0 BPM`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User observes `ContextBar` (`[PROJECT] [128.0 BPM] [001:1:01]` | `[MIXER] [BUSES (2)] <reserved XY FX> [SONG] [UTILITY]`), taps `[BPM]` (opens `bpmQuantize`), closes it, taps the empty reserved `[XY FX]` region, then taps `[UTILITY]`.
  2. **Surface/Shell:** `Shell` lays out `StatusRow` (`0..32`), `ContextBar` (`32..112`), `Body` (`112..672`), `KnobStrip` (`672..768`) with `layout::onGrid` exact multiples of `4 lpx`. Tapping `[BPM]` pushes `bpmQuantize` modal; tapping the reserved `[XY FX]` region hits zero active widgets (no-op); tapping `[UTILITY]` opens parameterless `2`-Panes modal causing `Shell::resolveStrip()` to collapse `KnobStrip` to `0 lpx` (`contentH = 624 lpx`).
  3. **Bridge/Wire:** Zero spurious `EngineBridge` commands emitted when tapping reserved `[XY FX]` or collapsing `KnobStrip`. `ContextBar` reads active device count `(2)` directly from `DeviceMatrixView` / `EffectsPart` without RT lock contention.
  4. **Engine/Model/HW:** Audio playback runs continuously at `0 XRUNs` (`APP_RT_CHECKS`: `0` heap allocs).
  5. **Vidrio/LEDs:** `StatusRow` renders at `32 lpx`, `ContextBar` at `80 lpx` with zero `QUANTIZE`, `SCOPE`, or `SCN·PAT` pills; `[BUSES (2)]` displays exact active count; `KnobStrip` transitions cleanly between `96 lpx` and `0 lpx`.
- **Happy Path:** Chrome footprint is strictly `208 lpx` (`+48 lpx` body gain), expanding to `+144 lpx` (`624 lpx` body) on parameterless modals; every `ContextBar` button navigates cleanly to its exact destination.
- **Bad Paths:**
  - *Tap Reserved `[XY FX]` Slot Repeatedly:* `20` rapid taps on the reserved slot produce `0` navigation changes, `0` toasts, `0` crashes, and `0` `EngineBridge` events (`ADR-011` Zero-Ghost).
  - *Device Count Boundary (`0` and `174` Devices):* `[BUSES (0)]` and `[BUSES (174)]` render cleanly inside slot width without text clipping or overflow past `4 lpx` bounds.
  - *Breadcrumb Truncation on Deep Sub-Pages:* Deep paths (`HOME › UTILITY › MIDI › CHANNEL MAPPING (MIDI IN)`) ellipsis-truncate cleanly within `StatusRow` (`32 lpx`, `breadcrumbMaxW`) without overlapping `DSP` / `MUTE` badges.

---

### `WF-D2-02`: `SceneView` Dual `4×4` Asymmetric (`RACKS 44% | TRACKS 56%`), Fade-Out Focus & `SHIFT` Edit Overlay
- **Preconditions:** `R01`, `R03`, `R05` populated and playing concurrently; `SceneView` (`home`) open in Global (`focusedScene < 0`, focus = `RACKS`).
- **Wire-to-Glass Trace:**
  1. **Gesto:** User turns `Selector` to highlight `R03`, presses `SelectorPush` (focus switches to `TRACKS` of `R03`), taps `RACKS (3 ACTIVE)` header to return focus to `RACKS`, then holds `SHIFT` and taps `COPY` on `R03`.
  2. **Surface/Shell:** While `focusedScene < 0`, `Selector` moves only `focusedRack` (`0..15`); `SelectorPush` sets `focusedScene = 2` (`R03`). Holding `SHIFT` activates the transient `SHIFT` edit overlay (`COPY / PASTE / DUP / DEL / UNDO / REDO`) without altering the `44% | 56%` matrix geometry.
  3. **Bridge/Wire:** Zero audio commands during `Selector` browse; `COPY` triggers `SceneOps` clipboard capture via command queue; `UiFeed` streams `rackPeak[16][2]` and `trackPeak[16][2]`.
  4. **Engine/Model/HW:** All `3` active Racks stay phase-locked with `0 XRUNs`; `InputRouter.cpp:240-315` keeps hardware pad rules intact (holding a pad alone never triggers invented Rack actions).
  5. **Vidrio/LEDs:** Left `4×4 RACKS` (`~44%`) shows clean header `RACKS (3 ACTIVE)` — **zero blue `PAD FOCUS` bar and zero `"HOLD PAD"` text**. When focus = `RACKS`, `RACKS` has `100%` opacity + `2 lpx` rigid accent border while `TRACKS` fades to `~35%` (`theme::faded()`); when focus = `TRACKS`, `TRACKS` holds `100%` + `2 lpx` accent border while `RACKS` fades softly to `~60%` preserving live Rack VUs.
- **Happy Path:** Performers see unambiguous pad focus via fade-out + rigid `2 lpx` frame, read live VUs on both matrices, and invoke `COPY/PASTE/DUP/DEL/UNDO/REDO` cleanly via `SHIFT`.
- **Bad Paths:**
  - *Hold Pad Alone in `SceneView` (`InputRouter.cpp:240-315`):* Holding `Pad 4` for `1.5 s` does NOT falsely enter Rack edit mode or open a Rack menu; behaves deterministically per `InputRouter` without phantom UI hints.
  - *`0` Active Racks Header:* When all Racks are muted/empty, header displays `RACKS (0 ACTIVE)` with zero negative counts or malformed strings.
  - *Release `SHIFT` Mid-Gesture:* Releasing `SHIFT` before tapping an edit button dismisses the `SHIFT` overlay immediately with `0` partial mutations.

---

### `WF-D2-03`: `Mixer` `FolderTabs` (`[RACKS | TRACKS]`), Actions, Direct-Over-VU Drag (`16` Channels), Frame-Only Selection & `Peak dB`
- **Preconditions:** `R01..R04` playing through active Track and Rack DSP; user navigates to `mixer` via `[MIXER]` in `ContextBar` or physical `HOME`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User drags vertically directly over the stereo VU bars of `R03` (`y_start → y_end`), taps `[TRACKS]` `FolderTab` to inspect `R03`'s `16` tracks, drags directly over `T02`'s VU meter, then presses physical `MUTE + Pad 2` and taps `[FX MODE]`.
  2. **Surface/Shell:** `MixerBody` switches `FolderTabs` between `RACKS` and `TRACKS` with zero `Left Rail` and zero `32` touch `MUTE`/`SOLO` buttons. TouchDown inside channel `k` selects `k` (frame-only `2 lpx` accent border) and captures vertical drag over VU (`markerOver = true`), mapping `y` linearly/tapered to `[0..127]`.
  3. **Bridge/Wire:** Drag deltas push SPSC volume commands (`rack.volume` / `track.volume`); `EngineFeeds::poll()` reads `MeterSnapshot::rackPeak[16][2]`, `rackPeakHold[16]`, `trackPeak[16][2]`, and `trackPeakHold[16]`.
  4. **Engine/Model/HW:** `Mixer` applies clickless SoA 4-lane `GainRamp`; physical `MUTE + Pad 2` updates `TrackSlot::mute` atomically.
  5. **Vidrio/LEDs:** Active `FolderTab` merges seamlessly with the fader deck (`0` bottom divider beneath active tab); `[FX MODE] [AFS] [BUS FX]` sit rigid on the right; selected strip keeps identical neutral interior fill as peers with only its `2 lpx` accent outline; horizontal fader cap rides directly over stereo VU bars; numeric `Peak dB` updates cleanly; passive micro-badge `M` illuminates on `T02`.
- **Happy Path:** Smooth, click-free direct-over-VU vertical fader riding across all `16` Racks and `16` Tracks with `+92 lpx` fader throw, frame-only selection, and crisp numeric `Peak dB`.
- **Bad Paths:**
  - *Drag Beyond Top/Bottom Strip Bounds:* Dragging finger from `y = 650` up into `ContextBar` (`y = 40`) clamps channel volume strictly to `[0, 127]` without triggering `ContextBar` buttons until `TouchUp`.
  - *Silent / Muted Channel `Peak dB` Floor:* Silent channel displays `-INF` (or `--.-`) and keeps `dirty()` false when idle (`C0 <= 5.0%`), never displaying `-nan`, `inf`, or `-999 dB`.
  - *Tap Passive `M`/`S` Micro-Badge:* Tapping the passive `M`/`S` badge does not toggle mute unexpectedly (mute/solo remains owned by physical `MUTE + Pad` so fader drags never cause accidental mutes).

---

### `WF-D2-04`: `Mixer` Widened Bus Return Faders (`SND A` / `SND B` / `MST`, `48 lpx`) & Legacy `mixer.afs`
- **Preconditions:** `mixer` open with audio routed to `Send A` (Reverb), `Send B` (Delay), and `Master`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User drags vertically directly over the `SND A` stereo VU column (`48 lpx` wide), then `SND B` (`48 lpx`), then `MST` (`48 lpx`); taps `[BUS FX]` to jump to `device.matrix` (`GLOBAL BUSES`), returns, and taps `[AFS]`.
  2. **Surface/Shell:** Each of the `3` widened bus strips (`48 lpx` each, flush footer labels `SND A`, `SND B`, `MST`, zero FX shortcut chips) captures direct-over-VU drag (`markerOver = true`) identically to channels `1..16`. `mixer.afs` remains uninstantiated (`0` Bytes RAM) until explicitly requested via legacy diagnostic route.
  3. **Bridge/Wire:** SPSC commands update `ProjectSettings::sendAReturn`, `sendBReturn`, and `masterVolume` (`[0..127]`); `UiFeed` delivers stereo return and master peak + peak-hold dB.
  4. **Engine/Model/HW:** Clickless `GainRamp` adjusts Send A/B return and Master bus levels; hardware `AK4458` MAIN outputs (`TDM slots 12/14`) respond smoothly.
  5. **Vidrio/LEDs:** Horizontal fader cap moves smoothly over each `48 lpx` bus VU meter; `Peak dB` shows `warn`/`meter-high` (`> -1 dBFS`) on peaks; bus footers render pure square labels flush with channel footers `1..16`.
- **Happy Path:** Performers ride `SND A`, `SND B`, and `MST` directly on their widened VU columns without side rails or accidental FX popup taps on the footer.
- **Bad Paths:**
  - *Tapping Pure Bus Footer Labels (`SND A` / `SND B` / `MST`):* Selects/focuses the bus strip cleanly without opening an unrequested FX screen (no hidden FX shortcut buttons in footers).
  - *Closed `mixer.afs` Idle Cost:* While `mixer.afs` is never opened during a session, its body allocation count is `0` Bytes and CPU usage is `0%`.
  - *Master Overdrive Clip Clamping:* Dragging `MST` to `127` with hot multi-rack sum illuminates `meter-high` clip indicator cleanly while keeping fader cap clamped inside strip top bound.

---

### `WF-D2-05`: `BUSES` (`device.matrix`) — `TRACKS` Touch Scroll & `RACKS 1-16` (`16×4` Zero-Scroll Matrix)
- **Preconditions:** Project with FX populated on `R01..R16` and `T01..T16` of `R04`; user taps `[BUSES (N)]` in `ContextBar`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** On Tab 1 `[TRACKS]`, user touch-drags vertically through rows `T01..T16`, turns `Selector` to jump to `T12`, presses hardware `Pad 16` to jump directly to `T16`, then taps `FolderTab` `[RACKS 1-16]`.
  2. **Surface/Shell:** `DeviceMatrixScreen` renders `4` `FolderTabs` (`[TRACKS | RACKS 1-16 | GLOBAL BUSES | OUTPUTS]`) with **zero `T1-8`/`T9-16` bank buttons** and **zero dev/debug subtitle strings**. `TRACKS` tab updates `scrollY` cleanly with vertical `Scrollbar` and syncs focus on `Selector` / `Pad 1..16`. Switching to `[RACKS 1-16]` renders all `16 × 4 = 64` Rack FX slots in a single zero-scroll view.
  3. **Bridge/Wire:** Reads immutable `DeviceMatrixView` snapshot (`0` RT allocs); tapping a populated slot issues navigation to `device.fx` targeted to `(scope, rack, track, slot)` via `EffectsPart::useDeviceTarget()`.
  4. **Engine/Model/HW:** Audio threads remain 100% undisturbed during scroll and tab switching.
  5. **Vidrio/LEDs:** Breadcrumb reads `HOME › BUSES › TRACKS` then `HOME › BUSES › RACKS 1-16`; zero forbidden strings (`"TOUCH SCROLL..."`, `"16 RACKS × 4..."`); `FolderTabs` active tab merges seamlessly into matrix frame.
- **Happy Path:** Instant overview and touch navigation of all `256` track slots (via focused Rack) and all `64` Rack FX slots with zero pagination clutter and zero dev subtitles.
- **Bad Paths:**
  - *Overscroll Beyond Row 1 or Row 16:* Flinging touch scroll past `T01` or `T16` clamps `scrollY` strictly to `[0, maxScrollY]` without rubber-band clipping into `FolderTabs` or `KnobStrip`.
  - *Empty Track / Empty Rack Slots:* Unpopulated slots display crisp rigid `+` empty targets (`surface-2` + `1 lpx` border) with zero null-pointer dereferences or truncated `"NONE"` garbage.
  - *Tap vs Vertical Scroll Drag Threshold:* Vertical drag `>= 12 lpx` in `TRACKS` scrolls the list without falsely opening `fx.select` on `TouchUp`.

---

### `WF-D2-06`: `BUSES` (`device.matrix`) — `GLOBAL BUSES` (`Send A/B`, `Master`, `Prophet-6 AFS`) & `fx.select` Round-Trip
- **Preconditions:** `device.matrix` open; `Prophet-6 AFS` currently owned by `R02`; `Send A` slot `2` empty.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User taps `FolderTab` `[GLOBAL BUSES]`, inspects `Send A (4)`, `Send B (4)`, `Master (6)`, and the `Prophet-6 Analog Filter (AFS)` card; taps empty `Send A` slot `2` → `fx.select` opens → selects `MultiDelay` → returns to `device.matrix`. Next, taps an empty slot on `TRACKS` (scrolled to `T11`), opens `fx.select`, and cancels (`BACK`).
  2. **Surface/Shell:** Tapping any empty slot calls `EffectsPart::useDeviceTarget(scope, rack, track, slot)` and pushes `fx.select` popup while remembering `(activeTab, scrollY)`. Confirming `MultiDelay` emits `device.matrix.addFx` and pops `fx.select` straight back to `device.matrix` on `[GLOBAL BUSES]`. Cancelling restores `[TRACKS]` at exact `scrollY` (`T11` visible).
  3. **Bridge/Wire:** SPSC command allocates FX slot from `DevicePool` (pre-allocated, `0` RT heap allocs); `DeviceMatrixView` updates active device count `N → N+1` in `ContextBar`.
  4. **Engine/Model/HW:** `MultiDelay` activates on `Send A` slot `2` clicklessly (`0 XRUNs`); `Prophet-6 AFS` card accurately reflects exclusive owner (`R02`, `INV-MR-05`, `GPIO5_IO05 = 0`).
  5. **Vidrio/LEDs:** `Send A` slot `2` displays `MultiDelay` with active LED bar; `ContextBar` updates `[BUSES (N+1)]`; `GLOBAL BUSES` live meters show active Send A/B/Master levels.
- **Happy Path:** Seamless 2-tap FX insertion across Track/Rack/Send A/Send B/Master with exact target binding and lossless return to active tab and scroll offset.
- **Bad Paths:**
  - *`64`-Chain Track FX `DevicePool` Full (`INV-MR-12`):* Attempting to insert a Track FX when all `64` active Track FX chains are occupied displays non-blocking toast (`FX Pool Full (64/64)`) and returns cleanly to `device.matrix` without corrupting audio or slots.
  - *`DspBudgetGovernor` `>= 85%` Overload:* Adding a heavy FX (`MultiReverb` / `2×` OS) at `>= 85%` CPU rejects gracefully with warning toast (`DSP Budget Limit`) while keeping existing slots intact.
  - *`Prophet-6 AFS` Contention (`INV-MR-05`):* Attempting to assign `AFS` to `Master` while `R02` owns it prompts deterministic `Busy` modal (`In Use by R02 — [Cancel] / [Move Here]`); `[Move Here]` executes clickless `256`-sample fade-out handoff.

---

### `WF-D2-07`: `BUSES` (`device.matrix`) — `OUTPUTS` (`O1` 1-Tap Patchbay Matrix) & Zero Dev Subtitles
- **Preconditions:** `device.matrix` open; audio playing on `R01..R04`; `T03` is a `THRU` track.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User taps 4th `FolderTab` `[OUTPUTS]`, toggles `LAYER` (`RACKS` ↔ `TRACKS`), taps cell `(R02, 3-4)` to route Rack `R02` to `OUT 3-4`, taps `HP CUE` on `R04`, and checks `THRU BYP` on `T03`.
  2. **Surface/Shell:** Renders `O1` Patchbay Matrix inside `BUSES` with rigid sub-bar (`ASSIGN MODE`, `HP CUE`, `LAYER`) and `16`-row × `[MST] [3-4] [5-6] [7-8] [M3..M8]` grid + `THRU BYP` indicator. Zero dev/debug subtitles (`"1-TAP PATCHBAY MATRIX"` absent).
  3. **Bridge/Wire:** 1-tap cell emits SPSC `outAssign` command (`rack.outAssign` / `track.outAssign`); `HP CUE` toggles headphone PFL bus.
  4. **Engine/Model/HW:** `CodecGroup` routes `R02` stereo pair cleanly from `TDM slots 12/14` (`MAIN`) to `TDM slots 8/10` (`OUT 3-4`) with clickless ramp; `HP CUE` feeds `hw:ak4452audio,0` (`-6.02 dB` headphone law) with zero bleed into `MAIN`.
  5. **Vidrio/LEDs:** Breadcrumb displays `HOME › BUSES › OUTPUTS`; cell `(R02, 3-4)` illuminates with rigid `2 lpx` accent state; `T03` displays `THRU BYP` indicator clearly.
- **Happy Path:** 1-tap studio output routing across all stereo (`MST`, `3-4`, `5-6`, `7-8`) and mono (`M3..M8`) hardware outputs directly inside `BUSES`.
- **Bad Paths:**
  - *Re-Tapping Already Active Output Cell:* Idempotent no-op (`0` audio glitch, `0` duplicate SPSC spam).
  - *Legacy `mixer.output` Direct Navigation:* Entering `mixer.output` via direct Mixer route or snapshot harness still works cleanly with identical `O1` visual grammar.

---

### `WF-D2-08`: `DeviceView` (`device.fx`) — Zero Redundant Circular Knobs, Expanded Visuals & `FolderTabs`
- **Preconditions:** Track `R04·T01` has `StudioEq` in slot `0` and `StudioComp` in slot `1`; user taps slot `0` from `TrackMenu` or `BUSES`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User inspects `StudioEq`, turns physical `Knob 1..6` to sculpt frequency/gain/Q, taps `FolderTab` `[RCK]` then `[MST]`, and taps `+ ADD` / `<` / `>` chain reorder buttons.
  2. **Surface/Shell:** `DeviceView` renders `[TRK | RCK | SND A | SND B | MST]` as container `FolderTabs` (`D-18`), `0` circular digital knobs above `KnobStrip`, and expands `deviceVisualZone` to **`296–320 lpx`**. `ContextBar` displays `R04·P01` inside `TrackContext`.
  3. **Bridge/Wire:** `Knob 1..6` push SPSC parameter edits directly to active FX slot; `UiFeed` streams `32`-bin FFT and GR telemetry.
  4. **Engine/Model/HW:** `StudioEq` updates biquad coefficients smoothly (`0` zipper noise, `0` RT allocs); chain reorder executes clickless swap.
  5. **Vidrio/LEDs:** `296–320 lpx` visual canvas draws high-contrast EQ curve + `32`-bin FFT spectrum cleanly above the `96 lpx` `KnobStrip` with zero circular knob clutter.
- **Happy Path:** Almost `2×` larger DSP visual feedback (`152 → 296–320 lpx`) with clean `FolderTabs` scope switching and `1:1` physical knob control.
- **Bad Paths:**
  - *Empty Chain Scope (`[SND B]` with `0` FX):* Displays clean empty-chain prompt with rigid `+ ADD` action inside the expanded visual box and unbound/idle `KnobStrip` columns without crashing.
  - *Missing CLAP Plugin Slot (`INV-MR-14`):* Displays bypassed placeholder card with saved plugin ID and rigid `DEL` / `REPLACE` option without crashing `DeviceView`.

---

### `WF-D2-09`: `TrackMenu` Calm Signal-Flow (`Sample`/`MIDI`/`Thru`/`AS-1`/`Plugin`), `16`-LED Footer & Rename `8` Quick-Chips
- **Preconditions:** Project has `T01` (`Sample`), `T02` (`MIDI`), `T03` (`Thru`), `T04` (`TORAIZ AS-1`), and `T05` (`Plugin` CLAP).
- **Wire-to-Glass Trace:**
  1. **Gesto:** User enters `track.menu` on `T01` (`Sample`), taps the vector pencil rename icon in Band 1 → Rename `Dialog` opens → taps quick-chip `KICK` → confirms; taps `PLAYBACK` card (verifies signal-flow entry), returns, taps the `SEQUENCE · P01` `16`-LED footer block (opens `track.sequence`), returns, toggles `● REC` and taps `[EDIT ›]` in the `MOTION` footer block (opens `track.motion`); switches across `T02..T05` to verify all `5` track types.
  2. **Surface/Shell:** Band 1 (`~60 lpx`) renders `[01] Name` + pencil icon + `R04·P01` + `MUTE: SOUND/STEPS` + clean source actions (no `MOTION REC` in Band 1). Band 2 (`~320 lpx`) adapts cleanly to each track type (`SAMPLE`: `PLAYBACK + AMP ENV + LFO → DEVICE CHAIN 2×3`; `MIDI`/`AS-1`: wide `MIDI NOTE + CC1 + CC2 + LFO`; `THRU`: `THRU SOURCE → DEVICE CHAIN 2×3`; `PLUGIN`: `PLUGIN INSTRUMENT + AMP ENV + LFO → DEVICE CHAIN 2×3`). Band 3 (`~96 lpx`) shows `16` square step LEDs (`4+4+4+4`) + passive `BAR 1/4` (left) and compact `MOTION` (`● REC`, `N PARAMS`, `[EDIT ›]`) (right). Rename `Dialog` injects quick-chip text (`KICK`, `SNARE`, `HAT`, `BASS`, `LEAD`, `PAD`, `VOX`, `FX`) into text field in 1 tap.
  3. **Bridge/Wire:** Rename commits `track.name` via model command; `● REC` toggles `motion.rec` atomically; `UiFeed` drives live playhead LED in the `16`-step strip.
  4. **Engine/Model/HW:** Zero audio dropouts while renaming or switching track types/views.
  5. **Vidrio/LEDs:** Calm, legible Pioneer Signal-Flow diagram with zero duplicated histograms/motion curves; `16`-LED strip shows active steps and `lockedTint` for p-locks at `60 FPS`.
- **Happy Path:** All `5` track types render zero dead space, calm signal flow, 1-tap rename via `8` quick-chips, and instant jump to `Sequence` / `Motion` / `DeviceView`.
- **Bad Paths:**
  - *Rename Length Overflow / Empty String:* Tapping multiple quick-chips or typing beyond `kMaxNameLen` clamps safely to max length; confirming empty/whitespace-only name rejects or preserves previous valid name without corrupting `.sixteen` JSON.
  - *`BYPASS` Mode Active on `TrackMenu`:* Rigid dashed `warn` outline highlights bypassed modules without distorting `4 lpx` Signal-Flow arrow alignment.

---

### `WF-D2-10`: `Playback` (`track.playback`) Restored Stock Edit Bar, `Left Rail 160`, `ZoomGauge` & `OverviewStrip 44`
- **Preconditions:** `T01` (`Sample`) loaded with a `4`-second stereo WAV; `track.playback` open.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User turns `Selector` (zooms H around active cursor), holds `SHIFT + Selector` (zooms V), taps `OverviewStrip` (`44 lpx`) to reposition viewport, drags `S` and `E` flags, taps `[TRIM]`, `[NORM]`, `[FADE IN]`, `[FADE OUT]`, and `[REV]` in the restored top stock edit bar, then taps `SET SLICE` and `SET SCALE` on `Left Rail 160`.
  2. **Surface/Shell:** `PlaybackBody` uses `Left Rail 160 lpx` (`+32 lpx` width), top `40 lpx` rigid edit bar (`[TRIM | NORM | FADE IN | FADE OUT | REV]`), main `WaveformEditor`, right `44 lpx` `ZoomGauge`, and bottom `44 lpx` `OverviewStrip`, all `onGrid` (`4 lpx`).
  3. **Bridge/Wire:** Top bar buttons dispatch `sample.trim`, `sample.normalize`, `sample.fadeIn`, `sample.fadeOut`, `sample.reverse` to offline non-RT sample worker; flag drags emit `playback.start` / `playback.loopStart` / `playback.length` SPSC updates.
  4. **Engine/Model/HW:** Offline buffer edit swaps sample view atomically (`RetireQueue`, `0` RT heap allocs); `SamplePool` updates LRU undo buffer (`64 MB` budget).
  5. **Vidrio/LEDs:** `ZoomGauge` reflects live H/V zoom ratio; `OverviewStrip` (`44 lpx`) updates waveform overview and viewport window cleanly; held `STEP n` overlays `mod` ghost flags for p-locked `S`/`L`/`E`.
- **Happy Path:** Full Pioneer stock sample-editing power restored with wider `Left Rail 160` canvas and crisp `ZoomGauge` + `OverviewStrip 44`.
- **Bad Paths:**
  - *Empty Track (`frames == 0`):* All `5` edit buttons (`TRIM`, `NORM`, `FADE IN`, `FADE OUT`, `REV`) render disabled and ignore taps (`0` crashes, `0` division-by-zero in waveform projection).
  - *`TRIM` with `START >= END` or `1`-Frame Selection:* Clamped safely (`end = max(start + 1, end)`) with non-blocking rejection if selection is degenerate.
  - *Long Streaming Stem (`Role::Stream`):* Destructive in-RAM edit buttons gracefully notify user if sample is stream-only rather than allocating unbounded RAM.

---

### `WF-D2-11`: `Sequence` & `Motion` — Physical `Bar1..4` Contextual Focus, Zero Touch `BAR1..4` & `SEQUENCE FOLLOW`
- **Preconditions:** `T01` has a `4`-bar (`64`-step) pattern playing continuously; `Utility → Playback → SEQUENCE FOLLOW` is at factory default **`OFF`**.
- **Wire-to-Glass Trace:**
  1. **Gesto:** On `track.sequence`, user verifies zero touch `BAR1..4` buttons and passive `BAR 1/4` readout; presses physical `Bar3` (`hal::Control::Bar3`) while playhead is in Bar 1; edits `STEP 5` and holds `STEP 5` + turns `Knob 1` (p-lock); navigates to `track.motion` and presses physical `Bar2`, draws an automation lane, then opens `Utility → Playback` and toggles `SEQUENCE FOLLOW: ON`.
  2. **Surface/Shell:** Physical `Bar1..Bar4` route contextually across `Sequence`, `Motion`, `TrackMenu`, and `SceneView`, calling `selectBar(1..4)`. With `SEQUENCE FOLLOW == OFF`, displayed bar stays locked on `BAR 3/4` even as transport wraps `Bar 1 → 2 → 3 → 4 → 1`. With `SEQUENCE FOLLOW == ON`, displayed bar tracks active playhead bar automatically. `track.sequence` renders `1` compact bottom tool row (`FULL / HALF / PARAM · CLEAR · QUANTIZE`); `track.motion` renders compact `40 lpx` top toolbar.
  3. **Bridge/Wire:** Step edits and p-locks commit via SPSC; `SEQUENCE FOLLOW` persists in Global Platform Config (`configDir/`).
  4. **Engine/Model/HW:** Hardware `Bar1..Bar4` LEDs reflect viewed bar; `STEP 1..16` LEDs mirror active bar triggers and `lockedTint` p-locks (`subucom_spi0.1` clamped `0..74`).
  5. **Vidrio/LEDs:** Zero touch `BAR1..4` clutter; `BAR 3/4` passive indicator updates cleanly; `KnobStrip` displays `STEP 5` in owner bar during p-lock hold.
- **Happy Path:** Physical `Bar1..4` provide zero-drift editing across `Sequence`, `Motion`, `TrackMenu`, and `SceneView`, and `SEQUENCE FOLLOW` (`OFF` default) prevents jarring mid-edit page flips.
- **Bad Paths:**
  - *Press `Bar3` or `Bar4` on a `2`-Bar (`32`-Step) Pattern:* Clamps safely to `[1, 2]` (no out-of-bounds step index `>= 32`, no blank crash page).
  - *Manual `Bar` Press While `SEQUENCE FOLLOW == ON`:* Jumps immediately to requested bar and resumes following at the next bar boundary without fighting user input mid-bar.

---

### `WF-D2-12`: `MIDI Note`, `CC1`/`CC2` Floating Modals (`1:1`), `Plugin` (`HDSLAVE`) & `Sampling` (`Left Rail 160`)
- **Preconditions:** `T02` (`MIDI`), `T05` (`Plugin` CLAP), and `T01` (`Sample`).
- **Wire-to-Glass Trace:**
  1. **Gesto:** On `T02`, user opens `track.note` (Full Screen), then taps `CC 1` and `CC 2` (open as Floating Modals with `KnobStrip 1:1`), turns `Knob 1..6` + `SHIFT` Fine Tune. On `T05`, opens `track.plugin` (Full Screen `HDSLAVE`). On `T01`, opens `sampling.edit` and `sampling.live` (`Left Rail 160`).
  2. **Surface/Shell:** `track.note`, `track.plugin`, `sampling.edit`, `sampling.live` render Full Screen (`Rail 160` on sampling screens); `track.cc1` and `track.cc2` render as centered rigid Floating Modals binding `KnobStrip 1:1` with owner bar `MIDI CC1` / `MIDI CC2`.
  3. **Bridge/Wire:** CC changes send real-time MIDI CC messages out DIN/USB (`INV-MS-BL` `fstat` guards `/dev/din_midi` `155:0` distinct from `/dev/backlight` `156:0`); `track.plugin` communicates via `HDSLAVE` parameter model; sampling records into bounded `SamplePool` (`<= 512 MB`).
  4. **Engine/Model/HW:** External MIDI/CLAP/Line-In audio operates at `0 XRUNs` with `FPSCR = 0x63000010` (`FZ | DN`).
  5. **Vidrio/LEDs:** `sampling.edit` / `sampling.live` gain `+32 lpx` waveform width (`Rail 160`) + compact `OverviewStrip 44`; `CC1`/`CC2` modals float crisply over dimmed `TrackMenu`.
- **Happy Path:** Consistent Full-Screen vs Modal separation with `1:1` hardware control across MIDI, CLAP, and Sampling workflows.
- **Bad Paths:**
  - *`sampling.edit` Unsaved Recording Discard:* Navigating `BACK` with unsaved audio triggers `sampling.discard` confirmation popup cleanly; cancelling preserves recording in RAM.
  - *Quarantined / Missing CLAP on `track.plugin`:* Displays safe diagnostic state without `dlopen()` crash (`INV-MR-14`).

---

### `WF-D2-13`: `Render Audio` Two-Layer (`MASTER + 16 RACKS` vs `TRACKS`) & `Project` `2`-Column Floating Modals
- **Preconditions:** Active `.sixteen` project with `4` populated Racks playing live.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User taps `[PROJECT]` in `ContextBar` → `project` opens as `2`-column Floating Modal (`SAVE / SAVE AS / SAVE TO USB / RENDER AUDIO` | `OPEN / NEW / PACKAGE / IMPORT/EXPORT / DELETE`) with `KnobStrip` collapsed → taps `RENDER AUDIO` → `project.renderAudio` opens Full Screen → selects `MASTER MIX` + `R01`, `R03`, `R05` on `FolderTab` `[RACKS]`, inspects `FolderTab` `[TRACKS]` (`TRACKS OF R04`), sets bounce options via `KnobStrip`, and starts bounce.
  2. **Surface/Shell:** `project`, `project.open`, `project.delete`, `project.importScene` render as Floating Modals with `KnobStrip` collapsed (`0 lpx`) and `UID-913` passthrough active. `project.renderAudio` renders Full Screen with `FolderTabs` `[RACKS | TRACKS]` (`D-18`) and restores `96 lpx` `KnobStrip`.
  3. **Bridge/Wire:** Bounce request validates free disk space (`>= 256 MB` eMMC guard, `H-9`) and launches non-RT offline render worker (`AtomicWriter` `Mode::Fat`), pushing progress updates to `Progress` popup.
  4. **Engine/Model/HW:** Offline Two-Layer renderer exports stereo `MASTER` + selected Rack or Track stems cleanly to WAV.
  5. **Vidrio/LEDs:** `FolderTabs` clearly separate `MASTER + 16 RACKS (4×4)` from `16 TRACKS OF Rxx`; progress modal displays exact stem progress without freezing UI.
- **Happy Path:** Fast 2-column touch project management over live set and clean Two-Layer stem rendering (`MASTER + 16 RACKS` or `TRACKS`).
- **Bad Paths:**
  - *Start Render with `0` Stems and `MASTER MIX` Unchecked:* Start action disabled or blocked with non-blocking toast (`Select Master or >= 1 Stem`) — zero empty job launch.
  - *Low Disk Space (`< 256 MB` eMMC) or Read-Only USB (`EROFS`, `H-9`):* Rejects cleanly before opening `.tmp`, displaying toast while keeping live audio and existing files 100% intact.

---

### `WF-D2-14`: Parameter Modals `1:1` (`AMP ENV`, `LFO`, `SET SCALE`, `BROWSE`, `bpmQuantize`), Owner Bar Fix (`Shell.cpp:275`) & `SHIFT = Fine Tune`
- **Preconditions:** User on `track.menu` or `track.playback`; `KnobStrip` currently bound to underlying screen.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User opens `AMP ENV` modal (`track.ampEnvelope`), turns `Knob 1` (`ATTACK`) normally then holds `SHIFT + Knob 1` (Fine Tune), closes it; opens `LFO` (`track.lfo`); presses `SHIFT + SCALE` (opens `SET SCALE` modal); opens `BROWSE` (`1104×540` modal); taps `[BPM]` in `ContextBar` (opens `bpmQuantize` modal, adjusts `QUANTIZE` row).
  2. **Surface/Shell:** `Shell::resolveStrip()` (fixed at `src/gui/core/Shell.cpp:275`) binds `Knob 1..6` `1:1` to the active modal's columns AND sets `tab_` (`20 lpx` owner bar) to the **Modal's exact title** (`AMP ENVELOPE`, `LFO`, `SET SCALE`, `BROWSE`, `BPM / QUANTIZE`) instead of clearing it (`{}`). Holding `SHIFT` engages `ColumnSpec::fineStep` precision on modal encoders. Closing the modal restores `boundSource_` and owner bar to the underlying screen atomically.
  3. **Bridge/Wire:** Modal encoder turns emit exact parameter SPSC commands with coarse vs fine step scaling.
  4. **Engine/Model/HW:** Audio engine reflects envelope/LFO/scale/BPM/quantize adjustments in real time with `0` clicks and `0` RT heap allocs.
  5. **Vidrio/LEDs:** Every modal floats centered with rigid `0–2 lpx` corners and `2 lpx` outline over dimmed live screen; `20 lpx` owner bar clearly reads the modal title; `bpmQuantize` displays `QUANTIZE` prominently with clean `4 lpx` bottom hint padding.
- **Happy Path:** Zero confusion about what physical knobs control when a modal is open (`1:1` + owner bar title + `SHIFT` Fine Tune), and clean restoration on close.
- **Bad Paths:**
  - *Nested Modal/Popup Stack (`BROWSE` → `browse.filterType` → Close):* Closing nested popup restores `BROWSE`'s `1:1` `KnobStrip` bindings and owner title (`BROWSE`), NOT the root screen prematurely.
  - *Press `SHIFT + SCALE` on a `THRU` Track:* Handled gracefully (no-op or info toast; does not open an invalid scale modal for a non-pitched Thru track).

---

### `WF-D2-15`: `UID-913` Live Performance Passthrough & Automatic `KnobStrip` Collapse + `STEP n` P-Lock Override
- **Preconditions:** Project playing on `home` (`SceneView`); `KnobStrip` visible (`96 lpx`).
- **Wire-to-Glass Trace:**
  1. **Gesto:** User taps `[UTILITY]` (or `[PROJECT]`) → parameterless modal opens and `KnobStrip` collapses to `0 lpx` → while modal remains open, user plays `Pad 1..4` live, presses `MUTE + Pad 2`, and presses & holds `STEP 5`.
  2. **Surface/Shell:** Because `utility` / `project` declare zero strip bindings, `Shell` collapses `KnobStrip` (`stripH = 0 lpx`, `body = 624 lpx`) and enables `UID-913` passthrough so live performance pads/mute/transport pass directly to `InputRouter` / `Performer`. The instant `STEP 5` is held (`effectiveStepHeldMask() != 0`), `Shell` overrides collapse and restores `KnobStrip` (`96 lpx`) with owner bar **`STEP 5`**; releasing `STEP 5` re-collapses `KnobStrip` cleanly to `0 lpx`.
  3. **Bridge/Wire:** Live pad triggers and mute commands enter `EngineBridge` SPSC normally while modal stays open.
  4. **Engine/Model/HW:** Drums/synths trigger sample-accurately (`0` dropped triggers, `0 XRUNs`) while navigating `Utility` or saving a project.
  5. **Vidrio/LEDs:** Modal gains `+96 lpx` vertical breathing room while collapsed; `STEP 5` hold cleanly reveals the `96 lpx` p-lock strip without visual tearing or overlapping modal controls.
- **Happy Path:** Performers never lose live pad/transport/p-lock control when opening `UTILITY` or `PROJECT` mid-show, while enjoying `+144 lpx` total vertical space.
- **Bad Paths:**
  - *Hold Multiple `STEP` Keys Simultaneously (`STEP 1 + STEP 5 + STEP 9`):* `KnobStrip` stays expanded (`96 lpx`, multi-step owner label) until **all** `STEP` keys are released (`effectiveStepHeldMask() == 0`), then re-collapses cleanly.
  - *Press `BACK` While Holding `STEP 5` Inside Modal:* Closes modal cleanly and keeps `KnobStrip` valid for the underlying screen (`0` dangling pointers to destroyed modal `PopupWidget`).

---

### `WF-D2-16`: `UTILITY` `2`-Panes Modal — Plug-and-Play `AUDIO`, `DEVELOPER MODE: OFF → ON` & Full-Screen `touchCalibration`
- **Preconditions:** Fresh boot with factory defaults (`DEVELOPER MODE == OFF`, `SEQUENCE FOLLOW == OFF`).
- **Wire-to-Glass Trace:**
  1. **Gesto:** User taps `[UTILITY]` → `2`-Panes modal opens (`Left Category Rail` | `Right Settings Pane`) → taps `AUDIO` (verifies strictly `4` hardware settings) → taps `DISPLAY` (verifies zero `Light` theme toggle; adjusts brightness step) → taps `SYSTEM` → flips `DEVELOPER MODE` from `OFF` to `ON` → returns to `AUDIO` and `SYSTEM` (verifies `AUDIO DEVICE`, `OUTPUT CHANNEL MAP`, `KEYBOARD MAP`, `PARITY MODE` now appear) → taps `DISPLAY → TOUCH PANEL CALIBRATION`.
  2. **Surface/Shell:** `SettingsList` filters rows dynamically based on `developerMode` (`false` by default). Selecting `utility.touchCalibration` exits the `2`-Panes modal wrapper and enters **Full Screen** unobstructed (`D-12`, `D-16`).
  3. **Bridge/Wire:** Brightness step updates `/dev/backlight` (`156:0`, `ioctl 0x40047000`, `fstat`-verified distinct from `/dev/din_midi` `155:0`, steps `{0x13, 0x2c, 0x5b, 0x9e, 0xf8}`, never touching `/sys/class/backlight/backlight*` per `INV-MS-BL`). `DEVELOPER MODE` persists in Global Platform Config (`configDir/`).
  4. **Engine/Model/HW:** Toggling `DEVELOPER MODE` incurs `0` audio dropouts; `utility.touchCalibration` validates affine matrix (`|det| >= 1e-6`, `ERR-01`) before saving `TouchCalibrationFile`.
  5. **Vidrio/LEDs:** Plug-and-Play `AUDIO` shows strictly `AUDIO INTERFACE`, `BUFFER SIZE`, `ANALOG LIMITER`, `STRETCH ENGINE`; `touchCalibration` draws full-screen corner crosshairs without modal chrome blocking edges.
- **Happy Path:** Clean Plug-and-Play hardware UX by default, instant unlock of desktop/dev tools via `DEVELOPER MODE: ON`, and safe full-screen resistive calibration.
- **Bad Paths:**
  - *Collinear / Degenerate Touch Calibration Taps (`|det| < 1e-6`):* Rejects calibration with retry prompt and preserves previous valid `TouchCalibrationFile` (never bricks touch input).
  - *Flip `DEVELOPER MODE` Back to `OFF` While Viewing Gated Sub-Page:* Navigates safely back to parent category (`utility.system` / `utility.audio`) without leaving an orphaned screen.
  - *Buffer Size Out-of-Range Value:* Clamps strictly to hardware-safe `[32..2048]` (`128×3` default, `DSI-DEADLOCK` / `RED-09` safe).

---

### `WF-D2-17`: `5` Unused / Legacy Screens — Lazy `0%` CPU / `0` RAM & Visual/Snapshot Inheritance
- **Preconditions:** Fresh app startup; none of `trackSetting`, `sceneManager`, `track.fx1`, `track.fx2`, or `mixer.busFx` have been entered.
- **Wire-to-Glass Trace:**
  1. **Gesto:** Automated audit measures heap/CPU at idle; user then presses `SHIFT + UTILITY` (enters `trackSetting`), presses `BACK` (exits `trackSetting`); snapshot harness enters `sceneManager` (tabs `PATTERN`, `SEQ.`, `TRACK`), `track.fx1`, `track.fx2`, and `mixer.busFx`, then exits each.
  2. **Surface/Shell:** `Shell` keeps body pointers for all `5` legacy screens `nullptr` until `Shell::enterScreen()` instantiates the requested body lazily on demand, and destroys/releases it on exit.
  3. **Bridge/Wire:** Zero `EngineFeeds` polling or `dirty()` evaluations executed for closed legacy screens.
  4. **Engine/Model/HW:** `0%` CPU and `0` Bytes body RAM overhead while closed (`INV-D2-08`); `SHIFT + UTILITY` chord remains 100% functional.
  5. **Vidrio/LEDs:** When entered, all `5` screens inherit the compacted `208 lpx` chrome (`D-01`), `TORAIZ PRO STUDIO` dark palette (`D-19`), and rigid `0–2 lpx` corners (`D-18`) without breaking `tests/snapshot/v1/*`.
- **Happy Path:** Zero runtime tax for unused legacy screens while preserving `SHIFT + UTILITY` and full backward/snapshot compatibility.
- **Bad Paths:**
  - *Rapid Enter/Exit Thrashing (`50×` `SHIFT + UTILITY` → `BACK`):* Zero memory leaks (`ASan`/`LSan` clean) and zero dangling strip/focus references in `Shell`.

---

### `WF-D2-18`: Pioneer Industrial Rigid Grammar (`D-18`), `Light` Removal & Zero-Alloc `ThemeStyle` Across `54/54` Screens (`800×480` / `armel`)
- **Preconditions:** Full `PR-D2` build compiled on WSL2 (`wsl-headless`, `wsl-linux-release`, `wsl-unit-armel`).
- **Wire-to-Glass Trace:**
  1. **Gesto:** Automated capture (`sp16live-media-capture` with dynamic `catalog` + `sp16live-ui-sheet` + `build-ui-audit-sheets.py --catalog`) iterates through all **`54/54` registered screens**, **`45/45` `PopupSpec` popups**, **`24/24` FX `EffectPanel` visuals**, runtime modals/toasts/`PresetBrowser`, and icon/glyph atlases at native `800×480 px` (`1280×768 lpx`), verifying draw lists, theme tokens, memory allocations, VBO ring usage, and `armel` symbol table.
  2. **Surface/Shell:** Every widget reads `ctx.palette` (`TORAIZ PRO STUDIO` dark) and `ctx.style` (`ThemeStyle`: `radius 0–2 lpx`, outlines `1.5–2 lpx`, `FolderTabs` metrics) by `const` reference; zero `light` palette tokens exist in `tokens.json` or `Theme.h`.
  3. **Bridge/Wire:** Zero heap allocations inside frame `build()`/`draw()` (`APP_RT_CHECKS`) and zero mocks/stub data (`craftsman_scan_mocks`).
  4. **Engine/Model/HW:** `Vivante GC2000` VBO ring remains `<= 768 KiB`; Core 0 CPU remains `<= 25% @ 60 FPS` (`<= 5.0%` `S0` idle); `toolchain/check-glibc.sh` confirms `<= GLIBC_2.13` on `armel softfp`; `sp16_safety_preflight` reports `0` `BLOCK` findings (`H-05`, `ERR-11`, `ERR-12`, `INV-MS-BL`, `INV-MS-WDG`, `CDC-SPI-32`, `RED-09`, `INV-FW-03`).
  5. **Vidrio/LEDs:** All `54/54` PNG captures (`missing_screens: []`, `missing_popups: []`, `missing_effects: []`, `12` contact sheets) exhibit cohesive Pioneer Industrial Rigid geometry (`0–2 lpx` corners, crisp `2 lpx` outlines, seamless `FolderTabs`, zero dev subtitles, zero `"HOLD PAD"` / blue `PAD FOCUS` bar).
- **Happy Path:** `100%` of `54` screens, `45` popups, and `24` FX visuals certified visually, functionally, and ABI-wise on `800×480` / `armel <= GLIBC_2.13` with future custom `.json` theme extensibility intact.
- **Bad Paths:**
  - *Legacy Config File Containing Removed `theme = "light"` Key:* Config loader ignores/coerces obsolete `"light"` value safely to default `TORAIZ PRO STUDIO` (Dark) without crash, error loop, or white-screen glitch.
  - *Missing / Corrupt Future Custom Theme File:* Falls back deterministically to compiled-in `TORAIZ PRO STUDIO` `Palette` + `ThemeStyle` (`0` undefined colors, `0` contrast collapse).
