# User Workflow Matrix E2E: `SP16:LIVE` v4.4 (`WF-TWL-01` .. `WF-TWL-20`)

> **Document ID:** `USER-WORKFLOW-MATRIX` · **Version:** `4.4.0` · **Wave:** `Wave 0 (Inception & Spec-First — PR-TWL-00 / v4.4 Sync)`
> **Dual-Track Branching:** `main` (`nightly` = classic BASE) · `two-layer` (`nightly-twl` = Two-Layer `PR-TWL-01`, `PR-TWL-02`, `PR-TWL-03`, `PR-TWL-03B`, `PR-TWL-04`+)
> **Parent Specification:** [`PRD-SP16-LIVE-V4.md`](./PRD-SP16-LIVE-V4.md)
> **Architecture:** Wire-to-Glass 5-Phase Trace (**Gesto** → **Estado** → **Wire/Bridge** → **Engine/Model/HW** → **Vidrio/LEDs**) across `800×480` (`1280×768` lpx) `GlesRenderer`/`SoftRasterizer`, `hal::ControlEvent`, `EngineBridge` SPSC/MPSC, and `subucom_spi` LEDs
> **Clean-Room Policy:** `INV-FW-03` (zero dm-crypt key names/bytes, zero RFC 1918 IPs, zero host paths)

---

## 1. Workflow Coverage Index (`WF-TWL-01` .. `WF-TWL-20`)

| ID | Workflow Title | Tied Invariants | Target PR(s) |
| :--- | :--- | :--- | :--- |
| **`WF-TWL-01`** | Boot & Global `SceneView` (`4×4\|4×4` State 0) Multi-Rack Playback | `INV-TWL-01`, `INV-TWL-02`, `INV-TWL-15` | `PR-TWL-02`, `PR-TWL-03` |
| **`WF-TWL-02`** | Sole Entry to `TrackView` (`Pad N → Pad M → TrackView`) & Pad Freedom | `INV-TWL-02`, `INV-TWL-03` | `PR-TWL-03` |
| **`WF-TWL-03`** | `SceneView` `PADMODE MUTE` & `SOLO` on Layer 1 / Layer 2 | `INV-TWL-01`, `INV-TWL-02`, `INV-TWL-09` | `PR-TWL-02`, `PR-TWL-03` |
| **`WF-TWL-04`** | 3-Scope Quantized Pattern Switching (`PATTERN + STEP 1..16`) | `INV-TWL-04` | `PR-TWL-01`, `PR-TWL-02`, `PR-TWL-03` |
| **`WF-TWL-05`** | `ContextBar` Navigation (`PROJECT/↩`, `TEMPO·Q`, `POS`, `DEVICES`, `SONG`, `UTILITY`) | `INV-TWL-06` | `PR-TWL-03` |
| **`WF-TWL-06`** | `HOME` → 2-Level Hierarchical `MixerScreen v2` (`Racks` ↔ `Tracks`) | `INV-TWL-05`, `INV-TWL-01` | `PR-TWL-02`, `PR-TWL-03` |
| **`WF-TWL-07`** | `TrackView` Live Device Chain Preview Strip (Bypass / Reorder / Expand) | `INV-TWL-07`, `INV-TWL-08` | `PR-TWL-03`, `PR-TWL-04` |
| **`WF-TWL-08`** | Ableton-Style `DeviceView` Across 4 Scopes (`6/4/4/6`) & `DspBudgetGovernor` | `INV-TWL-08`, `INV-TWL-12` | `PR-TWL-04`, `PR-TWL-08` |
| **`WF-TWL-09`** | `StudioComp` External Sidechain Routing, Filter, `Listen` & Cycle Rejection | `INV-TWL-10`, `INV-TWL-08` | `PR-TWL-04`, `PR-TWL-05` |
| **`WF-TWL-10`** | `ParametricEQ` (Stereo / M/S + SPSC Live FFT) & `MasterLimiter` (True-Peak / LUFS) | `INV-TWL-08`, `INV-TWL-12`, `INV-TWL-15` | `PR-TWL-05`, `PR-TWL-06` |
| **`WF-TWL-11`** | `MultiDelay` (6 Algos), `MultiReverb` (6 Algos), `AutoFilter`, `Saturator` (`2×`), `Utility` | `INV-TWL-09`, `INV-TWL-12` | `PR-TWL-05`, `PR-TWL-06`, `PR-TWL-07` |
| **`WF-TWL-12`** | External CLAP Plugin Hosting & Missing / Invalid `.clap` Quarantine | `INV-TWL-13`, `INV-TWL-15` | `PR-TWL-04`, `PR-TWL-08` |
| **`WF-TWL-13`** | Exclusive Prophet-6 `AnalogFilter` Device & Busy Contention Handoff | `INV-TWL-11`, `INV-TWL-15` | `PR-TWL-04` |
| **`WF-TWL-14`** | `GlobalVoicePool(48)` Polyphony Stealing, `ForkJoin` Balance & `-90 dBFS` Idle-Sleep | `INV-TWL-01`, `INV-TWL-09`, `INV-TWL-12` | `PR-TWL-02`, `PR-TWL-09` |
| **`WF-TWL-15`** | `.sixteen` / `.prj` Backward-Compatible Import, Corrupt Input & Atomic FAT32 `EROFS` | `INV-TWL-14`, `INV-TWL-15` | `PR-TWL-01`, `PR-TWL-04` |
| **`WF-TWL-16`** | `BROWSE` Tree Memory, `BACK` Up-Folder, Preview & Safe `DELETE` (`EROFS`) | `INV-TWL-14`, `INV-TWL-15` | `PR-TWL-01`, `PR-TWL-03` |
| **`WF-TWL-17`** | Live Sampling, `SLICE` Entry & `REPEAT` Strip (`AD7147`) Inside `TrackView` | `INV-TWL-03`, `INV-TWL-15` | `PR-TWL-03` |
| **`WF-TWL-18`** | Safe Standby (`RX[5] bit 4`), `EXIT TO BOOTMENU` (`rc=76`), USB Mass Storage & Backlight | `INV-TWL-14`, `INV-TWL-15` | `PR-TWL-02`, `PR-TWL-09` |
| **`WF-TWL-19`** | Sealed v4.4 3-Modifier Hardware Matrix (`SCENE` / `PATTERN` / `TRACK` Cascades & Silent Select) | `INV-TWL-02`, `INV-TWL-03`, `INV-TWL-04`, `INV-TWL-15` | `PR-TWL-03` (`PR-TWL-10` Polymetric) |
| **`WF-TWL-20`** | Contextual Deep Copy/Paste/Delete (`SceneOps`, `StateStore` CLAP Snapshots, AFS Sanitizer & `CopyTargetPopup`) | `INV-TWL-01`, `INV-TWL-11`, `INV-TWL-13` | `PR-TWL-03B` (`PR-TWL-04` SC Hook) |

---

## 2. Detailed Wire-to-Glass E2E Workflows (`WF-TWL-01` .. `WF-TWL-20`)

### `WF-TWL-01`: Boot & Global `SceneView` (`4×4|4×4` State 0) Multi-Rack Playback
- **Preconditions:** `SP16:LIVE` boots into `SceneView` (root screen, State 0, no Scene captured); `Play` active across multiple Racks (`R01..R04`).
- **Wire-to-Glass Trace:**
  1. **Gesto:** User presses `play` (`hal::Control::Play`) or taps Rack tiles in left `4×4` matrix.
  2. **Estado:** `Shell` sets root `SceneView` in `State 0 (Global)`; `StatusRow` renders `[GLOBAL › R01..R16]` and `OFF/DSP/CPU/BOTH`.
  3. **Wire/Bridge:** `EditCommand` syncs transport start and Scene playback state into `EngineBridge` SPSC (`4096`-slot ring); `UiFeed` `SeqLock` publishes per-Rack RMS/Peak meters (`16` Racks).
  4. **Engine/Model/HW:** `Engine::processBlock()` executes steps `1..14` across all unmuted Racks concurrently (`Core 1` + `Core 3` `ForkJoin`); `CodecGroup` drives `hw:ak4458audio,0` (`16ch TDM256`, `128×3` `MMAP_INTERLEAVED`).
  5. **Vidrio/LEDs:** `GlesRenderer` draws `4×4` Scene tiles (left) with live mini-VU meters + `4×4` Track preview (right) at `60 FPS` (`Core 0 <= 25%`); `subucom_spi` clamps pad RGB LEDs `TX[1..96]` to `0..74` showing populated/playing Racks.
- **Happy Path:** All active Racks play simultaneously in phase-locked sync with `0` XRUNs; cold-boot untrusted wall clock (`< 2020-01-01`) never corrupts monotonic sequencing (`monotonicNs()`).
- **Bad Paths:**
  - *Empty Rack Focus:* Selecting an empty Scene (`0` loaded samples/events) displays empty Track tiles cleanly and keeps `activeTracksMask[R] == 0` (`S0` idle).
  - *Cold-Boot Clock Drift:* System wall time at `1970` or `2016` does not alter `TransportStage` PPQN or `ProDjLinkListener` `2 s` timeout.

### `WF-TWL-02`: Sole Entry to `TrackView` (`Pad N → Pad M → TrackView`) & Pad Freedom
- **Preconditions:** `SceneView` in State 0 (`PADMODE TRACK` active).
- **Wire-to-Glass Trace:**
  1. **Gesto:** Step 1: Press `Pad 3` (`hal::Control::Pad3`). Step 2: Press `Pad 5` (`hal::Control::Pad5`). Step 3 (inside `TrackView`): Press `Pad 1..16` repeatedly. Step 4: Press `Back` (`hal::Control::Back`).
  2. **Estado:** `SceneView` transitions `State 0 → State 1 (capturedScene = R03)`; `Pad 5` in State 1 pushes `TrackView (R03 › T05)` onto `Navigator` (`kMaxDepth = 8`). Equivalently, `Hold SCENE + PAD 3 → PAD 5` (`setPadsSilent(true)`) jumps straight to `TrackView (R03 › T05)` (see `WF-TWL-19`). Inside `TrackView`, `PadModes` locks pads exclusively to performance (`TRACK`/`SLICE`/`SCALE`/`MUTE`). `BACK` pops to `SceneView` State 1 (`R03` preserved); second `BACK` or `Clean Tap SCENE` resets to State 0.
  3. **Wire/Bridge:** `NoteRouter` routes `Pad 1..16` inside `TrackView` strictly to `Sequencer::onLiveHit()` / `SourceBank` for `(R03, T05)` (or slice/chromatic pitch).
  4. **Engine/Model/HW:** `VoicePool` triggers audio on `(R03, T05)` without interrupting `R01..R16` playback; `0` RT heap allocs.
  5. **Vidrio/LEDs:** State 0 LEDs = Scenes `1..16`; State 1 LEDs = Tracks `1..16` of `R03`; `TrackView` LEDs = Performance pads (`1..16` slices/notes/chokes).
- **Happy Path:** Two physical pad hits (`Pad 3 → Pad 5`) deterministically open `TrackView (R03 › T05)` with `R03 › T05` breadcrumb; subsequent pad hits trigger sounds without ever leaving `TrackView`.
- **Bad Paths:**
  - *Direct Pad Jump Blocked:* Pressing pads on `MixerScreen v2` or `DeviceView` never triggers screen transitions into another Track.
  - *`PADMODE MUTE` Guard:* Pressing `Pad 3` while `PADMODE MUTE` is active in `SceneView` mutes `R03` (State 0) or `T05` (State 1) and MUST NOT transition to `State 1` or `TrackView`.
  - *Invalid Pad/Cell Index:* Scripted input with out-of-range track/scene index (`< 0` or `>= 16`) is clamped/rejected before `Navigator::push()`.

### `WF-TWL-03`: `SceneView` `PADMODE MUTE` & `SOLO` on Layer 1 / Layer 2
- **Preconditions:** `SceneView` active in State 0 (Scenes) or State 1 (Tracks of `R_N`); `Play` running.
- **Wire-to-Glass Trace:**
  1. **Gesto:** Press `padmode.mute` (`hal::Control::PadModeMute`), then press `Pad 2` (or touch `M`/`S` pill on tile).
  2. **Estado:** `UiState` activates `MuteOverlay` without pushing/popping screens; `EditCommand::toggleSceneMute(1)` (State 0) or `toggleTrackMute(R_N, 1)` (State 1) executes.
  3. **Wire/Bridge:** SPSC command updates `RackSlot` or `TrackSlot` mute bitmask atomically at block boundary.
  4. **Engine/Model/HW:** In `MuteMode::Steps`, active sounding tails decay naturally before `-90 dBFS` idle-sleep (`activeTracksMask` clears); in `MuteMode::Sound`, `GainRamp` executes clickless `~5 ms` ramp to silence.
  5. **Vidrio/LEDs:** Tile `M` badge illuminates warn/dim; pad LED dims for muted item and blinks/dims for solo-dimmed peers.
- **Happy Path:** Rack or Track mutes cleanly with `0` clicks and transitions to `0%` DSP once below `-90 dBFS`.
- **Bad Paths:**
  - *Muting Already-Idle Rack:* Muting an idle Rack (`activeTracksMask == 0`) succeeds idempotently without waking `Core 3` `ForkJoin` workers (`H-7`).
  - *Solo Conflict:* Engaging `Solo` on `R03` while `R01` is unmuted attenuates `R01` without altering `R01`'s stored mute state; un-soloing restores `R01` immediately.

### `WF-TWL-04`: 3-Scope Quantized Pattern Switching (`Hold PATTERN + STEP 1..16`, Option A)
- **Preconditions:** `PatternQuantize = Bar` (or `Pattern`), transport running across `R01..R16`. *(Note: `SHIFT + PATTERN + STEP 1..16` was formally rejected so `SHIFT + PATTERN` stays `Pattern Length` `A p.89`.)*
- **Wire-to-Glass Trace:**
  1. **Gesto:** User holds `pattern` (`hal::Control::Pattern`) and presses `step.4` (`hal::Control::Step4`) in: (A) `SceneView` State 0, (B) `SceneView` State 1 (`R03`), or (C) `TrackView (R03 › T05)`. (For the 3-step `PATTERN + PAD S → T → P` cascade, see `WF-TWL-19`.)
  2. **Estado:** `Shell` resolves scope from navigation state: `(A) Global (16×16)`, `(B) Scene (R03, T01..T16)`, `(C) Track (R03, T05)` and dispatches `QueuePatternCommand(scope, R, T, pat=3)`.
  3. **Wire/Bridge:** Engine receives `queuedPattern[r][t] = 3` (`256 B` atomic table) for resolved cells.
  4. **Engine/Model/HW:** `Engine::processBlock()` step 5 monitors bar/pattern boundary; at sample-exact boundary, copies `queuedPattern[r][t] → activePattern[r][t]`, resets step pointer seamlessly, and keeps active sample voices ringing (`INV-TWL-04`).
  5. **Vidrio/LEDs:** While `PATTERN` held, `STEP 1..16` RGB LEDs show `{active, populated, empty, queued blink}`; `StatusRow` updates `PATTERN: P04 (GLOBAL | SCENE R03 | TRACK)`.
- **Happy Path:** Scope `(A)` switches all 256 cells, `(B)` switches only `R03`'s 16 tracks leaving `R01/R02` undisturbed, `(C)` switches only `R03 › T05` leaving `R03 › T01..T04` on their current patterns.
- **Bad Paths:**
  - *Empty Pattern Target:* Switching to an empty pattern `P12` transitions cleanly with `0` audio clicks and allows sounding release tails to finish before `-90 dBFS` idle-sleep.
  - *Rapid Pattern Storm:* Pressing `STEP 2 → STEP 7 → STEP 4` inside a single bar overwrites `queuedPattern` deterministically (last-write-wins before boundary) with `0` SPSC overflow or missed commits.
  - *Cancel Queued Pattern:* Re-selecting the currently active pattern clears `queuedPattern = 0xFF` cleanly.

### `WF-TWL-05`: `ContextBar` Navigation (`PROJECT/↩`, `TEMPO·Q`, `POS`, `DEVICES`, `SONG`, `UTILITY`)
- **Preconditions:** Any root or nested screen on `1280×768` lpx canvas (`800×480` px physical).
- **Wire-to-Glass Trace:**
  1. **Gesto:** User taps `TEMPO · Q` (`120,52,240,72`), `DEVICES (3)` (`536,52,360,72`), `SONG` (`904,52,176,72`), or `UTILITY` (`1088,52,176,72`).
  2. **Estado:** `Shell` opens `bpmQuantize` popup (from `TEMPO · Q`, including `Scene Launch Q`) or pushes `DeviceView` / `SongScreen` / `UtilityHub` via `Navigator`.
  3. **Wire/Bridge:** Tempo/Quantize/LaunchQ edits commit via `EditCommand` to `ProjectSettings` and `EngineBridge`.
  4. **Engine/Model/HW:** `TransportStage` updates BPM/Swing smoothly without dropping Pro DJ Link or MIDI clock lock.
  5. **Vidrio/LEDs:** `ContextBar` renders strictly the 6 canonical slots (`Layout::onGrid()` verified); legacy `SCENE`, `PATTERN`, and `TRACKS` slots do not exist in layout or hit-test regions.
- **Happy Path:** All 6 `ContextBar` targets respond within 1 frame (`<= 16.6 ms` @ `60 FPS`) with accurate scope readout on `DEVICES (N)`.
- **Bad Paths:**
  - *BPM Out-of-Bounds Fuzzing:* Rotary/touch/MIDI attempts to set BPM `< 20.0` or `> 300.0` (or `NaN`/`Inf`) clamp cleanly to `[20.0, 300.0]` and reject `NaN`.
  - *Removed Legacy Regions:* Automated touch hit-test scan across `ContextBar` confirms `SCENE`/`PATTERN`/`TRACKS` buttons are absent and `DEVICES (N)` owns `x = 536..896`.

### `WF-TWL-06`: `HOME` → 2-Level Hierarchical `MixerScreen v2` (`Racks` ↔ `Tracks`)
- **Preconditions:** Active project with audio playing across multiple Racks and `Send A/B`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** Press `home` (`hal::Control::Home`), adjust `Knob 1..6` (fader/pan/send), press `Home` again (or tap Layer toggle pill), tap strip's Device Chain chip `[3]`.
  2. **Estado:** First `HOME` opens `MixerScreen v2` (Layer 1 if from `SceneView` State 0; Layer 2 if from `SceneView` State 1 / `TrackView`); pressing `HOME` inside `MixerScreen v2` toggles **Layer 1 (`16 Racks + Send A/B + Main`) ↔ Layer 2 (`16 Tracks of R_N + Rack N Bus`)**; `Hold SCENE + PAD S` while inside `MixerScreen v2` stays in Mixer and swaps Layer 2 live to Scene `S`.
  3. **Wire/Bridge:** Fader/Pan/Send/OutAssign changes send SPSC updates to `RackBus` / `TrackSlot`; `DeviceChain` chip pushes `DeviceView` bound to that exact strip.
  4. **Engine/Model/HW:** `Mixer` applies SoA 4-lane `GainRamp` smoothly (`0` zipper noise); `OutAssign` routes cleanly to `MAIN` (`slots 12/14`) or `OUT 3-4/5-6/7-8` (`slots 8/10, 4/6, 0/2`).
  5. **Vidrio/LEDs:** Strips display Peak/RMS bars + **mini Gain Reduction (GR) bar** (`/dev/fb1` or GLES2 scissor region) + Device count chip.
- **Happy Path:** Switching Layer 1 ↔ Layer 2 is instantaneous (`0` audio glitch), and tapping any strip's Device chip opens `DeviceView` focused on that Rack/Track/Send/Master chain.
- **Bad Paths:**
  - *PFL / Output Isolation:* Setting `headphoneSource` to Cue/PFL isolates cue monitor to `hw:ak4452audio,0` (`-6.02 dB` headphone law) without leaking into `MAIN` (`ak4458audio,0`).
  - *State Preservation:* Toggling Layer 1 → Layer 2 → Layer 1 preserves bank scroll (`1..8` / `9..16`) and selected strip index.

### `WF-TWL-07`: `TrackView` Live Device Chain Preview Strip (Bypass / Reorder / Expand)
- **Preconditions:** `TrackView (R03 › T05)` active with `DeviceChain` containing `[ParametricEQ, StudioComp, MultiDelay]`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User taps bypass dot on `[StudioComp]` chip in central preview strip (formerly `FX1/FX2/MIXER`), or taps `[MultiDelay]` chip body, or taps `[+ Add]`.
  2. **Estado:** 1-tap on bypass dot toggles `DeviceSlot::bypass` via `EditCommand`; tap on chip body pushes `DeviceView` pre-focused on that slot; tap on `[+ Add]` opens `DevicePicker` popup.
  3. **Wire/Bridge:** Bypass state propagates over SPSC to `DeviceChain` RT slot.
  4. **Engine/Model/HW:** `DeviceChain` executes clickless dry/wet crossfade (`~10 ms`) on bypass toggle; `0` RT heap allocs.
  5. **Vidrio/LEDs:** Preview strip redraws bypassed card dimmed with live flat line, while active cards render live mini-EQ curve, GR bar, and active algorithm badge.
- **Happy Path:** Rapid bypass toggling produces `0` audio clicks/pops and updates both `TrackView` strip and `ContextBar` `DEVICES (N)` badge synchronously.
- **Bad Paths:**
  - *6-Slot Ceiling:* When Track `DeviceChain` holds `6` devices, `[+ Add]` dims/disables and rejects programmatic `AddDeviceCommand` with `"Track chain full (max 6)"`.
  - *Rapid Double-Tap Debounce:* Touch jitter (`< 50 ms` on resistive `DSX1128`) does not double-toggle bypass or push duplicate `DeviceView` screens.

### `WF-TWL-08`: Ableton-Style `DeviceView` Across 4 Scopes (`6/4/4/6`) & `DspBudgetGovernor`
- **Preconditions:** `DeviceView` open on any scope (`Track`, `RackBus`, `SendA/B`, `Master`).
- **Wire-to-Glass Trace:**
  1. **Gesto:** User switches scope tab (`TRACK` → `RACK BUS` → `SEND A` → `MASTER`), adds a Device, reorders slots (`←` / `→`), or saves/loads a preset (`PresetBrowser`).
  2. **Estado:** `DeviceView` binds `KNOB 1..6` to the focused Device's `P1`/`P2` page; `EditCommand` validates chain capacity (`Track <= 6`, `Rack <= 4`, `Send <= 4`, `Master <= 6`) and `DspBudgetGovernor`.
  3. **Wire/Bridge:** Message thread allocates/borrows prepared instance from `DevicePool` (`<= 40 MB`) and swaps pointer via SPSC; old instance returns via lock-free `RetireQueue` (`1024` capacity).
  4. **Engine/Model/HW:** Audio thread activates new slot at block start; `DspBudgetGovernor` continuously tracks rolling block duration vs `2.90 ms` (`128×3`) ceiling.
  5. **Vidrio/LEDs:** Horizontal carousel updates `IN → [Dev...] → OUT` order, preset `*` dirty indicator, and `StatusRow` DSP % indicator (`OFF/DSP/CPU/BOTH`).
- **Happy Path:** Reordering or swapping devices across any of the 4 scopes executes glitch-free with deterministic preset persistence (`Presets/FX/`).
- **Bad Paths:**
  - *Slot Limit Exceeded:* Attempting to add a 5th device to `RackBus` or `Send A/B`, or a 7th to `Track`/`Master`, is rejected deterministically before touching `DevicePool`.
  - *`DspBudgetGovernor >= 80%` Warning & `>= 85%` Cap:* When measured RT DSP load reaches `80%`, `StatusRow` triggers warn badge (`p.warn`) and caution toast; at `>= 85%`, adding heavy DSP devices (`MultiReverb`, `Saturator 2×`, unprofiled CLAP) is blocked with `"DSP budget limit reached"` (`0` XRUNs).
  - *`DevicePool` Exhaustion:* If `DevicePool` (`40 MB`) cannot allocate another heavy instance, message thread rejects cleanly without altering the running audio chain.

### `WF-TWL-09`: `StudioComp` External Sidechain Routing, Filter, `Listen` & Cycle Rejection
- **Preconditions:** `StudioComp` active on `R02 › T01` (or `R02 Bus`); `R01 › T01` (Kick) available as potential SC source.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User turns `KNOB 1` on `P2` (`SC Source`) to select `R01 › T01 (KICK)`, adjusts `SC Filter (HPF/LPF/BP)`, toggles `SC Listen`, and plays both Tracks.
  2. **Estado:** Message-thread **Sidechain DAG Validator** inspects full routing graph (`Tracks + Racks + Sends`) before issuing `SetSidechainSourceCommand`.
  3. **Wire/Bridge:** Validated DAG edge commits atomically; `Engine` schedules `R01 › T01` (or upstream Rack) execution prior to `R02 › T01` (topological order) and supplies pre/post-fader SC buffer.
  4. **Engine/Model/HW:** `StudioComp` applies `HPF/LPF/BP` to SC detector, computes Peak/RMS/Opto log-gain reduction (`<= 0.8%` CPU), and routes filtered SC signal to monitor when `SC Listen` is active.
  5. **Vidrio/LEDs:** `DeviceView` draws live Gain Reduction history + transfer curve; `MixerScreen v2` mini GR bar animates synchronously on `R02 › T01`.
- **Happy Path:** `R01 › T01` keys `StudioComp` on `R02 › T01` with sample-accurate `0`-cycle-lag bus tap and `SC Listen` auditioning.
- **Bad Paths:**
  - *Direct Self-Loop Rejection:* Selecting `R02 › T01` as its own SC source is rejected deterministically (`SidechainCycleError`), leaving previous SC source intact.
  - *Transitive Multi-Bus Cycle Rejection:* If `R01 › T01` already receives SC from `R02 Bus` (or `R02 › T01`), attempting to route `R01` back into `R02` (`A → B → A`) is rejected by topological sort with toast `"Sidechain cycle rejected"`, `0` model mutation, and `0` audio glitch.
  - *Deleted/Muted SC Source:* Muting or clearing `R01 › T01` feeds `0.0f` key signal safely (`0` dangling pointers, `0` NaN).

### `WF-TWL-10`: `ParametricEQ` (Stereo / M/S + SPSC Live FFT) & `MasterLimiter` (True-Peak / LUFS)
- **Preconditions:** `ParametricEQ` (EQ-8) on `Track`/`Rack`, `MasterLimiter` on `Master` `DeviceChain`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User selects Band `1..8`, switches channel mode (`Stereo` / `Mid` / `Side`), sweeps Freq/Gain/Q via `KNOB 1..6`, and opens `MasterLimiter` (`Ceiling = -0.3 dBFS`, `Lookahead = 1.5 ms`).
  2. **Estado:** `DeviceView` updates band parameters and enables SPSC FFT tap subscription only while `ParametricEQ` view is visible.
  3. **Wire/Bridge:** RT thread pushes `64`-frame audio chunks into lock-free SPSC `FftRingTap` (`drop-oldest` non-blocking); UI worker computes windowing/FFT off the audio thread (`Core 0`).
  4. **Engine/Model/HW:** `ParametricEQ` runs TPT/SVF filters (`<= 1.3%` CPU, `0` zipper noise); `MasterLimiter` enforces `-0.3 dBFS` ceiling with `1.5 ms` lookahead and optional `4×` True-Peak detection (`<= 0.9%` CPU).
  5. **Vidrio/LEDs:** `GlesRenderer` plots real-time FFT trace + composite EQ magnitude curve + per-band handles (`60 FPS`), and `MasterLimiter` GR + short-term LUFS meter.
- **Happy Path:** Smooth M/S surgical EQ and transparent peak limiting with `0` audio thread stalls even under heavy UI FFT rendering.
- **Bad Paths:**
  - *SPSC Ring Overflow:* If UI thread slows temporarily, `FftRingTap` drops oldest visual frames silently without ever blocking `Engine::processBlock()`.
  - *Extreme Q / Gain & Denormal Protection:* Rapidly slamming Q to max (`20.0`) and gain (`+24 dB`) on silence cannot generate denormals or NaNs (`FPSCR = 0x63000010` `FZ|DN` active).

### `WF-TWL-11`: `MultiDelay` (6 Algos), `MultiReverb` (6 Algos), `AutoFilter`, `Saturator` (`2×`), `Utility`
- **Preconditions:** `Send A` holds `MultiDelay`; `Send B` holds `MultiReverb`; Track holds `AutoFilter`, `Saturator`, `Utility`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User turns `KNOB 1` (`Algorithm`) on `MultiDelay` (`Digital Clean` → `Tape` → `BBD` → `Ping-Pong` → `Multi-Tap` → `Dub/Pitch`) or `MultiReverb` (`Room` → `Plate` → `Hall` → `Spring` → `Shimmer` → `Dark Warehouse`), or toggles `Saturator` `OS 2×` and `Utility` `Bass Mono`.
  2. **Estado:** `EditCommand` requests algorithm index `1..6` within the existing Device instance (no slot replacement).
  3. **Wire/Bridge:** SPSC message triggers algorithm transition inside the Device's pre-allocated workspace.
  4. **Engine/Model/HW:** `MultiDelay` / `MultiReverb` runs **`~10 ms` (`441`-frame) equal-power crossfade** between old and new delay/FDN states (`0` heap allocs, `0` clicks); once signal drops `< -90 dBFS`, tail enters Idle-Sleep (`0%` CPU).
  5. **Vidrio/LEDs:** Device card updates algorithm badge, active curve (`AutoFilter` ZDF), and `Send A/B` return meters.
- **Happy Path:** Mid-performance switching across all 6 Delay and 6 Reverb algorithms produces seamless crossfades with `0` XRUNs and full stereo/mono compatibility (`Utility Bass Mono`).
- **Bad Paths:**
  - *Click/Transient Guard on Hot-Swap:* Switching from `Dub/Pitch` high feedback (`95%`) to `Digital Clean` mid-note clamps feedback safely and completes crossfade without DC jump (`<= -60 dB` discontinuity).
  - *`2×` Oversampling Under High Load:* Enabling `Saturator 2×` (`1.5%` CPU) when `DspBudgetGovernor >= 85%` is refused or auto-falls back to `1×` with user notice.

### `WF-TWL-12`: External CLAP Plugin Hosting & Missing / Invalid `.clap` Quarantine
- **Preconditions:** User adds a `.clap` effect in `DeviceChain` or loads a project containing a `PluginInstrument` / `PluginFx`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User taps `+ Add Device → PLUGIN`, selects scanned `.clap`, or loads an existing `.sixteen` bundle with saved CLAP state.
  2. **Estado:** `Scanner` / `ElfCheck` / `Probe` (out-of-process child with timeout) verifies `armel softfp`, `<= GLIBC_2.13`, and `clap_entry` before host `dlopen()`.
  3. **Wire/Bridge:** Validated `HostedEffect` / `PluginTrack` loads saved state (`PluginFx::state`) and mounts into `DevicePool` / `EngineBridge`.
  4. **Engine/Model/HW:** `Engine` sets `FPSCR.FZ | FPSCR.DN` (`0x63000010`) on every CLAP `process()` entry; `PluginTracks` honors `2 s` ring-out on mute/stop.
  5. **Vidrio/LEDs:** `DeviceView` renders CLAP parameter pages (`6` knobs/page) and `PresetBrowser` (`Presets/Plugins/`).
- **Happy Path:** Certified `armel softfp` CLAP plugin loads cleanly, recalls state/preset, and processes audio within `DspBudgetGovernor` limits.
- **Bad Paths:**
  - *Missing `.clap` Binary:* Loading a project whose `.clap` file is absent preserves `PluginFx` (`id`, `name`, `state`, `preset`, `mark`), displays a `"MISSING: <name>"` bypassed placeholder card, and saves without erasing user state (`INV-TWL-13`).
  - *ABI-Invalid or Crashing `.clap` (`hardfp`, `> GLIBC_2.13`, segfault in `clap_entry`):* Out-of-process `Probe` catches failure/signal and quarantines the `.clap` without crashing `SP16:LIVE` or corrupting audio.

### `WF-TWL-13`: Exclusive Prophet-6 `AnalogFilter` Device & Busy Contention Handoff
- **Preconditions:** `AnalogFilter` (`src/engine/afs`) hardware on `hw:ak4452audio,1` (`SSI3`), `GPIO5_IO05 (pin 133) = 0` (`ERR-11`).
- **Wire-to-Glass Trace:**
  1. **Gesto:** User adds `AnalogFilter` (`Prophet-6`) to `R01 › T05` `DeviceChain`, sweeps physical `AfsCutoff` / `AfsResonance` / `AfsDrive` / `AfsHpCutoff` pots (`APP_HAL_CONTROLS`) or toggles `AfsActive`.
  2. **Estado:** Singleton `AfsArbitrator` locks hardware ownership to `(R01, T05)`.
  3. **Wire/Bridge:** `ExternalLoop` primes `16` blocks (`1024` frames, `analogLoopLatencyFrames = 804`) and engages `256`-sample clickless crossfade.
  4. **Engine/Model/HW:** `CodecGroup` sends `sendGain = 0.5f` to `ak4452,1` and receives `returnGain = 2.1672f` negated `180°` (`-retL, -retR`, `RED-01`); `/dev/dac_spi4.0` writes `DAC7811 [4..3276]` via LUT `0x0085d450` + `50 ms` IIR slew; `pin 133` stays `0` permanently (`O_WRONLY` shadow).
  5. **Vidrio/LEDs:** `DeviceView` shows `Prophet-6 [ACTIVE @ R01›T05]`, `AfsActive` lamp ON, `AfsOver` LED reactive.
- **Happy Path:** Prophet-6 analog filter inserts seamlessly into `DeviceChain` with unity gain, `0` clicks, and `0` `imx-ssi.c` deadlocks.
- **Bad Paths:**
  - *Exclusive Busy Contention:* Attempting to insert or enable `AnalogFilter` on `R02 › T03` while already owned by `R01 › T05` is blocked deterministically with modal `"Prophet-6 in use by R01 › T05 — [Cancel] / [Move Here]"` (`INV-TWL-11`). Choosing `[Move Here]` executes clickless `256`-sample fade-out on `R01 › T05` before handing ownership to `R02 › T03`.
  - *`GPIO5_IO05` Safety:* `read()` is never called on `/dev/gpiodrv` pins `{5, 93, 126, 133, 134, 159}` (`H-05`).

### `WF-TWL-14`: `GlobalVoicePool(48)` Polyphony Stealing, `ForkJoin` Balance & `-90 dBFS` Idle-Sleep
- **Preconditions:** Project with `16` Racks (`256` Tracks) populated; `Role::Dsp` running on `Core 3` (`FIFO 79`), `Role::Audio` on `Core 1` (`FIFO 80`).
- **Wire-to-Glass Trace:**
  1. **Gesto:** Sequencer + live pads trigger simultaneous polyphonic slices/chords exceeding `48` voices across `R01..R16`.
  2. **Estado:** `Engine` tracks active voice count (`0..48`) and per-Rack DSP load metrics.
  3. **Wire/Bridge:** `ForkJoin` assigns active Racks greedily across `Core 1` and `Core 3` using measured cost weights (`PR-03`).
  4. **Engine/Model/HW:** Voice allocation beyond `48` invokes deterministic stealing: (1) `ChokeGroup` match, (2) oldest voice in release stage, (3) lowest envelope energy in non-focused Rack, (4) oldest non-accented voice — with `16`-sample anti-click fadeout. When all Racks fall below `-90 dBFS`, `activeScenesMask == 0` skips `Core 3` wakeup (`H-7`).
  5. **Vidrio/LEDs:** `StatusRow` reports `S2 Core 1 <= 70%`, `Core 0 <= 25% @ 60 FPS`; when idle (`S0`), `Core 1 <= 2.0%` and `Core 3 <= 0.2%`.
- **Happy Path:** `GlobalVoicePool(48)` sustains dense `16`-Rack playback with `0` XRUNs over 30-minute burn-in and drops cleanly to `S0` idle budgets on Stop.
- **Bad Paths:**
  - *48-Voice Stealing Storm:* Triggering `64` simultaneous long stereo voices across `16` Racks never allocates memory (`0` RT allocs), never crashes (`<= 48` active), and never steals a newly pressed `TrackView` focus transient ahead of decaying background tails.
  - *Idle-Sleep Wakeup Latency:* Triggering a silent Rack wakes its bit in `activeScenesMask` on frame `0` of the block (`0` missed first transients).

### `WF-TWL-15`: `.sixteen` / `.prj` Backward-Compatible Import, Corrupt Input & Atomic FAT32 `EROFS`
- **Preconditions:** USB stick mounted (`/media/...`, FAT32) or internal library; legacy `.prj` / `.sixteen` v1 or v2 bundles present.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User opens `PROJECT → OPEN PROJECT` (or `SAVE` / `SAVE AS` via `SoftwareKeyboard`).
  2. **Estado:** `ProjectService` runs schema detection (`sp16-prj` vs `freesp16-bundle v1` vs `v2`) and validates structure off the RT thread.
  3. **Wire/Bridge:** Validated `Project` swaps atomically into `EngineBridge`; legacy `FX1`/`FX2` populate `DeviceChain` Slots `0`/`1`, `activePattern[N][0..15]` inherits `scenePattern`.
  4. **Engine/Model/HW:** Saves execute `AtomicWriter::write()` (`Mode::Fat`: `.tmp -> fsync -> rename -> fsync(dir)` + `B.commit` journal, `H-1`) and verify free eMMC `>= 256 MB` (`H-9`).
  5. **Vidrio/LEDs:** Progress indicator completes and opens `SceneView` with imported Racks/Chains intact.
- **Happy Path:** Stock `.prj` and `.sixteen` v1 projects import losslessly into Two-Layer `16×16` + `DeviceChain` and survive v2 roundtrip saves cleanly.
- **Bad Paths:**
  - *Corrupt `.sixteen` / `.prj`:* Truncated XML/JSON/CBOR, `NaN`/`Inf` floats, negative lengths, invalid enum IDs, or `../` path traversal in sample refs are rejected by parser validation before swap, showing `"Failed to load project (corrupt file)"` while keeping the previously loaded project 100% playable.
  - *`EROFS` / Read-Only Stick / Hot-Unplug:* Saving onto a write-protected or abruptly pulled FAT32 stick catches `EROFS`/`EIO`, cleans partial `.tmp` if writable, shows non-blocking `"Storage read-only / write failed"` toast, keeps RAM project intact, and produces `0` hangs or `FAT-fs` panics (`H-1`).
  - *Internal eMMC `< 256 MB` (`H-9`):* Attempted write to internal eMMC below threshold is blocked pre-write with read-only warning.

### `WF-TWL-16`: `BROWSE` Tree Memory, `BACK` Up-Folder, Preview & Safe `DELETE` (`EROFS`)
- **Preconditions:** `TrackView (R_N › T_M)` → `BROWSE` (`track.browse`).
- **Wire-to-Glass Trace:**
  1. **Gesto:** User navigates nested folders, previews `.wav`/`.flac`/`.aiff`, presses `BACK` (ascends folder via `LeaveGuard` rather than exiting screen until root), or executes `DELETE` (6-item rail `RailItemState::destructive`).
  2. **Estado:** `BrowseScreen` preserves folder path and scroll focus per Track across visits; `DELETE` scans all `16 × 16 = 256` Track references across the `Project` before prompting confirmation.
  3. **Wire/Bridge:** `Decoder` loads preview chunks on `Role::Worker` into `PreviewVoice` (`<= 48` pool-safe).
  4. **Engine/Model/HW:** `PreviewVoice` plays cleanly on Cue/Track bus and fades on exit; `DELETE` unlinks sample + `.dat` sidecar safely.
  5. **Vidrio/LEDs:** Confirmation dialog displays exact usage count across Racks (`"Used by 3 tracks across 2 racks"`).
- **Happy Path:** `BACK` walks up directory hierarchy cleanly, re-entering `BROWSE` restores previous directory/cursor, and `DELETE` removes unreferenced `.wav`/`.flac` + `.dat`.
- **Bad Paths:**
  - *`DELETE` on `EROFS` Stick:* Unlinking on RO filesystem returns `EROFS` immediately without UI hang, refreshes listing, and alerts user (`H-1`).
  - *Corrupt Audio File Preview:* Truncated/invalid WAV/FLAC header is rejected by `Decoder` on `Role::Worker` with `"Unsupported/corrupt audio"` and `0` audio XRUNs.

### `WF-TWL-17`: Live Sampling, `SLICE` Entry & `REPEAT` Strip (`AD7147`) Inside `TrackView`
- **Preconditions:** Inside `TrackView (R03 › T05)` with `PADMODE SLICE` or `StripMode = Repeat`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User touches `LIVE SAMPLING`, records from `LINE IN` / `Resample`, switches to `SET SLICE` (`slice.colour` `1..16`), enters `PADMODE SLICE` + `STEP 1..16`, or slides `AD7147` Touch Strip (`cdc_spi2.0`) while holding pads.
  2. **Estado:** `PadModes::Slice` tracks `selectedSlice_` / `heldSlicePad_`; `Ribbon` runs `RepeatZones` (`4/6/8`) + `RepeatPriority` (`HeldFirst`/`ModeOnly`).
  3. **Wire/Bridge:** `Performer::toggleSliceStep()` commits `"SLICE STEP"` undo group; `LiveSampler` writes captured frames into `SamplePool` (`<= 150 MB`).
  4. **Engine/Model/HW:** `CdcStrip` reads `/dev/cdc_spi2.0` (`BPW=32, RX_BYTES=4, 3 ms`, **never `CDC_IOC_WR_RESET 0x40017006`**); `Ribbon` quantizes every `REPEAT` hit strictly to the next grid line (`e35252fb` port).
  5. **Vidrio/LEDs:** `StepKeys` illuminate per-slice RGB colors (`BlinkSlow` on match); `SamplingEdit` shows waveform + slice markers.
- **Happy Path:** Sample capture, slice step-sequencing, and quantized touch-strip repeats execute cleanly without leaving `TrackView`.
- **Bad Paths:**
  - *Sample Pool `150 MB` Cap:* Attempting `LIVE SAMPLING` when `SamplePool` approaches `150 MB` halts recording cleanly before hitting `300 MB` RSS / OOM (`0` swap).
  - *Unsaved Recording Exit:* Pressing `BACK` with unsaved capture opens `sampling.discard` confirmation modal.

### `WF-TWL-18`: Safe Standby (`RX[5] bit 4`), `EXIT TO BOOTMENU` (`rc=76`), USB Mass Storage & Backlight
- **Preconditions:** Running on SP-16 under `bootmenu 1.3.0` (`BOOTMENU_STANDBY_READY`) or standalone; `UTILITY` / `POWER` / `SHIFT+USB STOP`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User holds `POWER` (`RX[5] bit 4` active-LOW `>= 50 ms`), or holds `SHIFT + USB STOP` (`1500 ms`), or opens `UTILITY → SYSTEM → USB MASS STORAGE MODE`, or adjusts `UTILITY → DISPLAY → LCD BRIGHTNESS`.
  2. **Estado:** `StandbyHandoff` verifies dirty project/config saves; `UsbGadget` checks `!hostConfigured()` and stopped transport; `Imx6Display` validates backlight node.
  3. **Wire/Bridge:** Transport stops; `TX[102] = 1` (HardMute) asserted on `subucom_spi0.1`; `CodecGroup::stop()` closes streams slave-first (`RED-09`: `return_ -> send_ -> lineIn_ -> phones_ -> main_`).
  4. **Engine/Model/HW:** `Imx6Display::restore()` clears `/dev/fb0`, runs `FBIOPAN_DISPLAY(0, 0)` + `FBIO_WAITFORVSYNC` (`RED-02`); `AtomicWriter` flushes `H-6` `/tmp/livesp16/telemetry.json` and remounts/syncs FAT32 cleanly; backlight uses `/dev/backlight` (`156:0`) `ioctl(0x40047000)` `{0x13, 0x2c, 0x5b, 0x9e, 0xf8}` (`INV-MS-BL`). Under `bootmenu 1.3.0`, writes `BOOTMENU_STANDBY_READY` receipt and exits **`rc = 76`** (standalone holds `TX[103]=1` + `TX[119]=0xAA` `>= 12 ms` `Trap C`).
  5. **Vidrio/LEDs:** LCD clears cleanly with `0` shifted framebuffer artifacts; standby LED transitions smoothly; `0` `/dev/watchdog` opens (`INV-MS-WDG`).
- **Happy Path:** Clean exit to `bootmenu 1.3.0` (`rc = 76`) or standby power-off with `0` `FAT-fs` dirty bits and instant next-boot recovery.
- **Bad Paths:**
  - *`USB MASS STORAGE MODE` While Active:* Blocked deterministically if `/sys/class/udc/*/state == "configured"` conflict or transport is playing; restores `g_midi2` cleanly on exit.
  - *`USB STOP` on `BOOTMENU_STICK`:* `Imx6Storage::eject()` refuses unmounting the active boot stick (`BOOTMENU-EXIT`).
  - *`EROFS` During Standby Save:* Standby aborts dirty auto-save cleanly with error notification without skipping `RED-09` ALSA teardown or `FBIOPAN_DISPLAY(0, 0)`, preventing `FAT-fs` panic or `Trap C` hard-crash.
  - *Unsafe Backlight Path:* `Imx6Display::isUnsafeBacklightPath()` rejects `/sys/class/backlight/backlight*` (`do_DataAbort` Kernel Oops prevention) and verifies `fstat()` `156:0` vs `155:0` (`din_midi`).

### `WF-TWL-19`: Sealed v4.4 3-Modifier Hardware Matrix (`SCENE` / `PATTERN` / `TRACK` Cascades & Silent Select)
- **Preconditions:** Active Two-Layer project from any screen (`SceneView`, `TrackView`, `MixerScreen v2`, `DeviceView`); `SHIFT + PATTERN + STEP 1..16` is **formally rejected** so stock `SHIFT + PATTERN` (`Pattern Length`, `A p.89`) and 2-button `Hold PATTERN + STEP 1..16` ergonomics remain intact.
- **Wire-to-Glass Trace:**
  1. **Gesto:**
     - **`SCENE`:** `Clean Tap SCENE` (`SceneView` toggle State 1 → State 0); `Hold SCENE + PAD S` (1st pad) → release; `Hold SCENE + PAD S → PAD T` (2nd pad); `Hold SCENE + STEP 1..16` (Scene Launch); `SHIFT + SCENE` (`SceneManager`).
     - **`PATTERN`:** `Clean Tap PATTERN` (Contextual Pattern Editor); `Hold PATTERN + STEP 1..16` (Option A 3-scope switch); `Hold PATTERN + PAD S` → release (`SequenceScreen` `SEQ`); `Hold PATTERN + PAD S → PAD T` → release (Track Pattern Editor); `Hold PATTERN + PAD S → PAD T → PAD P` (3D teleport without releasing); `SHIFT + PATTERN` (`Pattern Length` `STEP 1..16` + `BAR 1..4`); `SHIFT + PATTERN + PAD M` (`Clear Triggers`).
     - **`TRACK`:** `Clean Tap TRACK` (`PadMode::Track`); `Hold TRACK + PAD M` (Silent Track Select); `Hold TRACK + STEP 1..16` (+ `BAR 1..4`) (Polymetric Track Length UI chord; engine/model scoped to Phase D `PR-TWL-10` so `PR-TWL-03` touches zero `src/model/` or `src/engine/` files); `SHIFT + TRACK` (`Live Sampling`).
  2. **Estado:** `InputRouter` / `KeyChords` tracks held modifier state (`SCENE`, `PATTERN`, `TRACK`, `SHIFT`) and cascade depth (`0 → S → T → P`); `PadModes` engages `setPadsSilent(true)` whenever `SCENE + PAD`, `PATTERN + PAD`, or `TRACK + PAD` is active. On `Hold SCENE + PAD S` release, `Shell` checks current screen: if `MixerScreen v2`, stays in Mixer and swaps Layer 2 to Scene `S`; otherwise navigates to `SceneView` State 1 (`focusedScene = S`).
  3. **Wire/Bridge:** Zero live note triggers (`NoteRouter` suppressed while `setPadsSilent(true)`); quantized `SCENE + STEP` / `PATTERN + STEP` commands dispatch atomically to `EngineBridge`; `SHIFT + PATTERN + PAD M` clears triggers via `edit::Command`.
  4. **Engine/Model/HW:** Audio continues glitch-free (`0` XRUNs); `PATTERN + PAD S → T → P` updates focused `(Scene S, Track T, Pattern P)` deterministically; `PR-TWL-03` enforces strict zero-edit isolation on `src/model/` and `src/engine/`.
  5. **Vidrio/LEDs:** `subucom_spi0.1` flips pad LEDs dynamically in real time: `Hold SCENE + PAD S` flips `16 Scenes → 16 Tracks of S`; `Hold PATTERN + PAD S` flips `16 Scenes → 16 Tracks of S`, and `→ PAD T` flips `16 Tracks → 16 Patterns of (S, T)` — all clamped `<= 74`.
- **Happy Path:** Every modifier tap, silent hold, 2-step `SCENE` jump, 3-step `PATTERN` 3D teleport (`R_S › T_T › P_P`), `MixerScreen v2` Layer 2 swap, and `SHIFT + PATTERN + PAD M` clear executes deterministically with zero unintended pad audio triggers.
- **Bad Paths:**
  - *Accidental Wipe Prevention:* Pressing bare `PATTERN + PAD M` (without `SHIFT`) NEVER clears triggers — it enters the silent `PATTERN + PAD S` cascade; only `SHIFT + PATTERN + PAD M` executes `Clear Triggers`.
  - *Releasing Modifier Early:* Releasing `SCENE` or `PATTERN` before pressing any pad acts as clean tap (or no-op if cancelled) and immediately restores `setPadsSilent(false)` and normal pad LEDs.
  - *Polymetric Boundary Isolation (`PR-TWL-03`):* Pressing `Hold TRACK + STEP 1..16` during `PR-TWL-03` never mutates unimplemented `src/model/` or `src/engine/` length state until Phase D (`PR-TWL-10`) lands.

### `WF-TWL-20`: Contextual Deep Copy/Paste/Delete (`SceneOps`, `StateStore` CLAP Snapshots, AFS Sanitizer & `CopyTargetPopup`)
- **Preconditions:** `SceneView` or `TrackView` active (`PR-TWL-03B` on `two-layer` / `nightly-twl`); source Scene/Track may contain sample/MIDI/CLAP parameters, `AnalogFilterSlot`, or an active `unsavedTake`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User uses `SceneView` `KnobStrip` (`EDIT` / `SHIFT` contextual `SCENE nn` vs `R_N › T_M`), or taps `COPY TO TRACK` / `COPY TO SCENE` / `DELETE` in `TrackView`, configures `CopyTargetPopup` (`4×4` target matrix, `ALL SCENES`, `INCLUDE SEQ: ON/OFF`), and confirms.
  2. **Estado:** `SceneOps` checks `unsavedTake` guard first; if clean, calls `PluginHost::snapshotTrackStates(s, t)` or `snapshotSceneStates(s)` into content-addressed `StateStore`, runs `AnalogFilterSlot` exclusivity sanitizer on track clones, and invokes `copyTrackTo(p, srcS, srcT, dstS, dstT, withSeq)`, `copyTrackToScenes(p, srcS, srcT, sceneMask16, withSeq)`, or `copySceneTo(p, srcS, dstS)` inside a single atomic `edit::CommandGroup`.
  3. **Wire/Bridge:** Synced `Scene::trackPatterns[t]` and cloned Track/Scene models commit in `1` `UndoStack` entry (`1`-step Undo/Redo) and push updated `SceneImage` across `EngineBridge` SPSC (`0` RT allocs).
  4. **Engine/Model/HW:** Cloned CLAP tracks reference independent content-addressed `StateStore` hashes (subsequent tweaks to source or clone never bleed); cloned `AnalogFilterSlot` is forced disabled/bypassed so `Prophet-6` `maxActive = 1` (`RED-01` / `ERR-11`) holds; in `PR-TWL-04`, `DeviceChain` copy hook also runs sidechain anti-cycle sanitization.
  5. **Vidrio/LEDs:** `CopyTargetPopup` renders strictly on the `4 lpx` grid; AFS bypass or `unsavedTake` guard surfaces a clear explanatory non-blocking toast on `/dev/fb0` (`/dev/fb1`).
- **Happy Path:** Single-track copy, multi-scene `4×4` / `ALL SCENES` broadcast (with `INCLUDE SEQ: ON` or `OFF`), and full scene copy complete atomically with `1`-step Undo/Redo, isolated CLAP states, and `Scene::trackPatterns` synchronized.
- **Bad Paths:**
  - *`unsavedTake` Guard:* Attempting copy/delete with a pending unsaved live-sampling take aborts safely and displays an explicit warning toast (never a silent `false` return).
  - *Prophet-6 `AnalogFilterSlot` Clone Collision:* Copying a track with active `AnalogFilterSlot` succeeds on all other parameters/devices while disabling/bypassing `AnalogFilterSlot` on the clone with an explanatory toast (`INV-TWL-11`).
  - *Future `PR-TWL-04` Sidechain Cycle on Copy:* Copying a Track/Scene carrying `DeviceChain` external sidechain references triggers anti-cycle sanitization before commit so cyclic or dangling SC edges cannot enter `Engine` (`INV-TWL-10`).
