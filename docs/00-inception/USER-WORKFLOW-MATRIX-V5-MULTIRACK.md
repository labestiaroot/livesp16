# User Workflow Matrix E2E: `SP16:LIVE 0.0.1` (`0.0.1-dev`) Multi-Rack (`WF-MR-01` .. `WF-MR-22`)

> **Document ID:** `USER-WORKFLOW-MATRIX-V5-MULTIRACK` · **Product Version:** `SP16:LIVE 0.0.1` (`0.0.1-dev`, Two-Layer Multi-Rack OS, `two-layer @ 7d9be148`, `PR #38`) · **Wave:** `Wave 0 (Inception & Spec-First)`
> **Draft Revision Note:** `V4`/`V5` in filenames and Document IDs (`USER-WORKFLOW-MATRIX-V5-MULTIRACK`, `PRD-SP16-LIVE-V5-MULTIRACK`) are historical **specification draft revisions**, NOT product release numbers. Consolidated canonical workflow matrix (`WF-TWL-02/05/19/20` merged as `WF-MR-19..22`; historical `USER-WORKFLOW-MATRIX.md` archived).
> **Parent Specification:** [`PRD-SP16-LIVE-V5-MULTIRACK.md`](./PRD-SP16-LIVE-V5-MULTIRACK.md)
> **Architecture:** 1:1 Wire-to-Glass 5-Phase Trace (**Gesto** → **Surface/Shell** → **Bridge/Wire** → **Engine/Model/HW** → **Vidrio/LEDs**) across `800×480` (`1280×768` lpx) `GlesRenderer`/`SoftRasterizer`, `hal::ControlEvent`, `EngineBridge` SPSC/MPSC, `UiFeed` (`rackPeak[16][2]`), and `subucom_spi0.1` LEDs
> **Clean-Room Policy:** `INV-FW-03` (zero dm-crypt key names/bytes, zero RFC 1918 IPs, zero host paths — `${WORKSPACE_ROOT}` only)

---

## 1. Workflow Coverage Index (`WF-MR-01` .. `WF-MR-22`)

| ID | Workflow Title | Tied Invariants | Target Epic(s) |
| :--- | :--- | :--- | :--- |
| **`WF-MR-01`** | Concurrent Rack `M` + Rack `N` Playback (`Opción A: Always-Running`) | `INV-MR-01`, `INV-MR-02`, `INV-MR-16` | `E1`, `E2` |
| **`WF-MR-02`** | Rack Mute/Solo & Muted-Rack Zero-Cost Gate with Phase-Locked Unmute | `INV-MR-01`, `INV-MR-03` | `E2`, `E5` |
| **`WF-MR-03`** | `HOME` → `MixerScreen v2` Layer 1/2 Faders & Live `rackPeak[16][2]` + `rackGrDb[16]` | `INV-MR-02`, `INV-MR-10` | `E4` |
| **`WF-MR-04`** | Decoupled `Selector` in Global (`focusedScene < 0`, Zero Audio Switches) | `INV-MR-07`, `INV-MR-08` | `E5` |
| **`WF-MR-05`** | Track Mute/Solo & Step-Edit (`STEP 1..16`) in Focused Rack While Peers Play | `INV-MR-01`, `INV-MR-08` | `E2`, `E5` |
| **`WF-MR-06`** | 3-Scope Quantized Pattern Switching (`PATTERN + STEP 1..16` & `S → T → P`) | `INV-MR-11` | `E2`, `E5` |
| **`WF-MR-07`** | Physical Replacement of `Ext*` Controls (`SceneView v2` Rail & Real Panel Combos) | `INV-MR-09` | `E5` |
| **`WF-MR-08`** | Multi-Rack Arranger / Song Mode Rows (`rackMask` + `patternPerRack[16]`) | `INV-MR-06`, `INV-MR-15` | `E1`, `E6` |
| **`WF-MR-09`** | `Prophet-6 AFS` Single-Owner Contention Across Racks (`Master` / `Rack` / `Track`) | `INV-MR-05`, `INV-MR-16` | `E3` |
| **`WF-MR-10`** | `48`-Voice Saturation Stealing (`GlobalVoicePool(48)`) Across Concurrent Racks | `INV-MR-12` | `E2` |
| **`WF-MR-11`** | `64`-Slot Track FX Pool Full (`DevicePool`) & `DspBudgetGovernor` (`80%/85%`) | `INV-MR-12` | `E3` |
| **`WF-MR-12`** | Per-Rack Choke Groups & `StudioComp` Sidechain DAG Cycle Rejection | `INV-MR-04`, `INV-MR-13` | `E2`, `E3` |
| **`WF-MR-13`** | Studio DSP Suite (`ParametricEQ` FFT, `MultiDelay`/`MultiReverb` 6 Algos, `Limiter`) | `INV-MR-13`, `INV-MR-16` | `E3` |
| **`WF-MR-14`** | External CLAP Plugin Hosting & Missing / ABI-Invalid `.clap` Quarantine | `INV-MR-14`, `INV-MR-16` | `E3` |
| **`WF-MR-15`** | `.sixteen` vs `.prj` (`LaunchMode::Exclusive`), Corrupt File & USB RO/Full (`H-1`/`H-9`) | `INV-MR-15`, `INV-MR-16` | `E1`, `E6` |
| **`WF-MR-16`** | `ContextBar`, `TrackView` Device Preview Strip & `BROWSE` Safe Delete (`EROFS`) | `INV-MR-09`, `INV-MR-15` | `E5`, `E6` |
| **`WF-MR-17`** | Live Sampling (`SamplePool` `512 MB` / `<= 720 MB` Plane B RSS), `SLICE` & `AD7147` `REPEAT` Strip (`CDC-SPI-32`) | `INV-MR-08`, `INV-MR-16` | `E2`, `E6` |
| **`WF-MR-18`** | Safe Standby (`RX[5] bit 4`), `EXIT TO BOOTMENU` (`rc=76`), USB Mass Storage & Backlight | `INV-MR-15`, `INV-MR-16` | `E6`, `E7` |
| **`WF-MR-19`** | Sole Entry to `TrackView` (`Pad r → Pad t → TrackView`) & Pad Freedom *(merged from `WF-TWL-02`)* | `INV-MR-08` | `E5` |
| **`WF-MR-20`** | `ContextBar` 6-Slot Navigation (`PROJECT/↩`, `TEMPO·Q`, `POS`, `DEVICES`, `SONG`, `UTILITY`) *(merged from `WF-TWL-05`)* | `INV-MR-09` | `E5` |
| **`WF-MR-21`** | Sealed 3-Modifier Hardware Matrix (`SCENE` / `PATTERN` / `TRACK` Cascades & Silent Select) *(merged from `WF-TWL-19`)* | `INV-MR-08`, `INV-MR-11` | `E5` |
| **`WF-MR-22`** | Contextual Deep Copy/Paste/Delete (`SceneOps`, `StateStore` CLAP Snapshots, AFS/SC Sanitizer & `CopyTargetPopup`) *(merged from `WF-TWL-20`)* | `INV-MR-05`, `INV-MR-13`, `INV-MR-14` | `E1`, `E3`, `E5` |

---

## 2. Detailed Wire-to-Glass E2E Workflows (`WF-MR-01` .. `WF-MR-22`)

### `WF-MR-01`: Concurrent Rack `M` + Rack `N` Playback (`Opción A: Always-Running`)
- **Preconditions:** Native `.sixteen` project (`LaunchMode::Concurrent`) with populated patterns on `R01`, `R03`, `R05`, `R08` (`>= 4` active Racks + Studio DSP); `SceneView v2` open in Global (`focusedScene < 0`).
- **Wire-to-Glass Trace:**
  1. **Gesto:** User presses `play` (`hal::Control::Play`).
  2. **Surface/Shell:** `InputRouter` forwards `Play` to `Performer`; `UiState::playing = true` without altering `focusedRack`.
  3. **Bridge/Wire:** `EngineBridge` SPSC (`4096`-slot ring) dispatches `TransportStart`; `UiFeed` `SeqLock` publishes `rackPeak[16][2]` + `rackGrDb[16]` + `ppq`.
  4. **Engine/Model/HW:** `Engine::processBlock()` advances master PPQ across all unmuted populated Racks concurrently; `ForkJoin` distributes Rack workloads greedily across `Core 1` (`SCHED_FIFO 80`) and `Core 3` (`SCHED_FIFO 79`); `CodecGroup` drives `hw:ak4458audio,0` (`16ch TDM256`, `128×3` `MMAP_INTERLEAVED`, `0 XRUNs`).
  5. **Vidrio/LEDs:** `SceneView` renders live `rackPeak[16][2]` mini-VU bars on `R01, R03, R05, R08` at `60 FPS` (`Core 0 <= 25%`); `subucom_spi0.1` clamps pad RGB LEDs `TX[1..96]` to `0..74`.
- **Happy Path:** All unmuted Racks (`M` and `N`, up to `>= 4` simultaneous Racks + Studio DSP) play sample-locked to master PPQ with `0 XRUNs` and two-plane `1,016,612 KiB` DDR3 compliance (**Plane A** synthetic `S2` `< 120–150 MB` RSS w/ `0` monotonic growth/`30 min`; **Plane B** operational `<= 700–720 MB` RSS).
- **Bad Paths:**
  - *Empty Rack Idle Guard:* Unpopulated Racks (`hasContent == false`) remain at `activeRacksMask[r] == 0` (`0%` CPU, `S0 C1 <= 1.5%`, `C3 <= 0.2%`, `C0 <= 5.0%`).
  - *Cold-Boot Wall Clock Drift:* System wall clock before `2020-01-01` never corrupts `monotonicNs()` transport timing.
  - *Imported `.prj` `Exclusive` Flag:* If loaded from stock `.prj` with `LaunchMode::Exclusive`, only the active Rack unmutes while peer Exclusive Racks remain muted until toggled to `Concurrent`.

### `WF-MR-02`: Rack Mute/Solo & Muted-Rack Zero-Cost Gate with Phase-Locked Unmute
- **Preconditions:** `R01`, `R02`, `R03` playing concurrently; `SceneView v2` in Global (`focusedScene < 0`).
- **Wire-to-Glass Trace:**
  1. **Gesto:** User taps `padmode.mute` + presses `Pad 2` (or holds `MUTE` + `Pad 3` for Solo), waits 2 bars while `R01`/`R03` continue playing, then presses `MUTE + Pad 2` again to unmute `R02`.
  2. **Surface/Shell:** `PadModes` resolves Global context (`focusedScene < 0`): `PadMode::Mute` + `Pad 2` emits `rack.toggleMute(1)`; `kHeldMute` + `Pad 3` (`KeyChords.h`) emits `rack.toggleSolo(2)`.
  3. **Bridge/Wire:** SPSC command updates `RackBusState::mute` / `solo` atomically on next `64`-frame block boundary (`0` RT allocs).
  4. **Engine/Model/HW:** On mute, active voices/tails in `R02` decay (`MuteMode::Steps`) or execute clickless `~5 ms` `GainRamp` (`MuteMode::Sound`). Once `R02` energy falls `< -90 dBFS` (`3.16227766e-5f`) for `4` blocks, `activeRacksMask` clears bit `1` (`0%` voice/DSP cost; `Core 3` skips wakeup if `maskB == 0`, `H-7`) **while `R02`'s sequencer step/PPQ phase remains locked to master transport**. On unmute, `activeRacksMask` sets bit `1` on frame `0` at the exact bar/beat offset.
  5. **Vidrio/LEDs:** `R02` tile displays `M` badge and dimmed background (`0.4` opacity); `R02` pad LED dims; on unmute, `rackPeak[1]` resumes immediately.
- **Happy Path:** Muted Rack drops cleanly to `0%` DSP after tail decay and re-enters phase-locked on beat with `0` clicks and `0` phase drift.
- **Bad Paths:**
  - *Muting Already-Idle Rack:* Muting an already-silent Rack succeeds idempotently without waking `Core 3` (`H-7`).
  - *Solo Conflict Preservation:* Engaging Solo on `R03` attenuates `R01` without overwriting `R01`'s stored `mute = false` flag; un-soloing restores `R01` immediately.
  - *Rapid Mute/Unmute Storm:* Toggling Mute `10×` within 1 bar executes `~5 ms` ramps without clicks, dangling voices, or SPSC overflow.

### `WF-MR-03`: `HOME` → `MixerScreen v2` Layer 1/2 Faders & Live `rackPeak[16][2]` + `rackGrDb[16]`
- **Preconditions:** Multiple Racks playing through `Rack DeviceChain` compressors, `Send A/B`, and `Master`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User presses `HOME` (`hal::Control::Home`), drags fader on Rack `R03` strip, adjusts `Knob 1..6`, taps `LAYER` pill (or `HOME` again) to inspect `R03` Tracks, or holds `SCENE + Pad 5` to swap Layer 2 live to `R05`.
  2. **Surface/Shell:** `MixerBody` switches `mixerLayer` (`0 = Layer 1 Racks 1..16 + Send A/B + Master`, `1 = Layer 2 Tracks 1..16 of focusedRack + Rack Bus`).
  3. **Bridge/Wire:** Fader/Pan/Send/OutAssign edits push SPSC commands to flat `RackBus` (`R03`) or `TrackSlot`; `EngineFeeds::poll()` ingests `MeterSnapshot::rackPeak[16][2]` + `rackGrDb[16]`.
  4. **Engine/Model/HW:** `Mixer` applies SoA 4-lane `GainRamp` (`0` zipper noise); `OutAssign` routes `MAIN` (`TDM slots 12/14`) or `OUT 3-4/5-6/7-8` (`slots 8/10, 4/6, 0/2`).
  5. **Vidrio/LEDs:** Layer 1 renders all `16` Rack stereo VU meters (`rackPeak[r][0..1]`), `rackGrDb[r]` mini-GR bar, Device Chain count chip, and fixed `SEND A` / `SEND B` / `MASTER` meters at `60 FPS`.
- **Happy Path:** Smooth Layer 1 ↔ Layer 2 toggling and live stereo VU + GR metering across all 16 Racks with `0` audio glitches.
- **Bad Paths:**
  - *Muted/Silent Rack VU Floor:* Muted Rack reports `rackPeak[r] == 0.0f` (`-120 dBFS`), keeping `MixerBody::dirty()` false when idle (`C0 <= 5.0%`).
  - *PFL Cue Isolation:* Routing a Rack or Track to `Cue/PFL` sends audio strictly to `hw:ak4452audio,0` (`-6.02 dB` headphone law) with zero bleed into `MAIN`.
  - *Out-of-Bounds Fader/Pan Touch:* Touch drag beyond meter bounds clamps `volume` to `[0..127]` and `pan` to `[-64..+64]`.

### `WF-MR-04`: Decoupled `Selector` in Global (`focusedScene < 0`, Zero Audio Switches)
- **Preconditions:** `SceneView v2` in Global (`focusedScene < 0`); `R01` and `R04` actively playing.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User rotates `Selector` (`hal::Control::Selector`) clockwise/counter-clockwise across `R01..R16`, then presses `SelectorPush` (`hal::Control::SelectorPush`) on `R07`.
  2. **Surface/Shell:** While `focusedScene < 0`, `TrackGrid::handle()` updates only `focusedRack` (`globalSceneCursor_` `0..15`, wrap-around) in UI state — emitting **zero** audio-thread `scene.selectGlobal` / `EngineBridge` commands. On `SelectorPush`, `Shell` sets `focusedScene = focusedRack` (`6` = `R07`), transitioning to Rack Focused state.
  3. **Bridge/Wire:** Zero SPSC audio messages sent during `Selector` turns; `Engine` playback remains 100% untouched.
  4. **Engine/Model/HW:** All active Racks continue phase-locked without interruption (`0` XRUNs, `0` voice cuts).
  5. **Vidrio/LEDs:** `SceneView v2` draws a **single unambiguous accent cursor border** around `focusedRack` (eliminating chasing dual blue/orange borders) and previews `R07`'s 16 Tracks in the right `4×4` matrix.
- **Happy Path:** Spinning `Selector` in Global browses all 16 Racks instantaneously on UI with `0` audio commands and a single crisp cursor border; `SelectorPush` locks focus cleanly.
- **Bad Paths:**
  - *Rapid Rotary Spin Storm:* Spinning `Selector` `±50` detents/sec produces `0` `EngineBridge` commands, `0` audio glitches, and wraps cleanly modulo `16` (`R16 → R01`, `R01 → R16`).
  - *Invalid Cursor Index:* Out-of-range cursor values are clamped to `[0, 15]` before array lookup.

### `WF-MR-05`: Track Mute/Solo & Step-Edit (`STEP 1..16`) in Focused Rack While Peers Play
- **Preconditions:** `R01` and `R03` playing concurrently; user focused on `R03` (`focusedScene = 2`) or inside `TrackView (R03 › T05)`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User presses `MUTE + Pad 4` (`R03 › T04` Mute), holds `MUTE + Pad 5` (`R03 › T05` Solo), selects `T05`, and toggles `STEP 1, 5, 9, 13` (plus `Knob 1` P-lock while holding `STEP 5`).
  2. **Surface/Shell:** `PadModes` detects `focusedScene == 2`: `MUTE + Pad t` toggles Track `(2, t)` Mute; `Hold MUTE + Pad t` toggles Track `(2, t)` Solo; `StepKeys` routes `STEP 1..16` strictly to `(R03, selectedTrack, activePattern[2][selTrack])`. Inside `TrackView`, `Pad 1..16` remain 100% performance-free.
  3. **Bridge/Wire:** `EditCommand` commits step triggers / P-locks and Track Mute/Solo via SPSC to `R03` only.
  4. **Engine/Model/HW:** `Engine` updates `(R03, T05)` step grid and Track `(R03, T04)` mute without disturbing `R01` playback or `R03`'s other tracks.
  5. **Vidrio/LEDs:** `STEP 1..16` RGB LEDs reflect `(R03, T05)` triggers + held P-locks; `R01` tile meter keeps pulsing live on left matrix.
- **Happy Path:** Editing steps, P-locks, and Track Mute/Solo inside `R03` proceeds smoothly while `R01` and `R03` play phase-locked.
- **Bad Paths:**
  - *Editing Muted Background Rack:* Editing steps on muted `R04` commits cleanly to `R04`'s pattern without waking `R04` audio or interrupting `R01`.
  - *`PADMODE MUTE` Navigation Guard:* Pressing `Pad 5` while `PADMODE MUTE` is active toggles Track `5` Mute and NEVER pushes `TrackView`.
  - *Out-of-Range Step/Bar Index:* Clamped strictly to `1..64` steps.

### `WF-MR-06`: 3-Scope Quantized Pattern Switching (`PATTERN + STEP 1..16` & `S → T → P`)
- **Preconditions:** `PatternQuantize = Bar`; `R01..R04` playing concurrently.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User holds `PATTERN` and presses `STEP 4` in: (A) Global (`focusedScene < 0`), (B) Rack Focused (`focusedScene = 2`), or (C) `TrackView (R03 › T05)`; or executes `Hold PATTERN + PAD 3 → PAD 5 → PAD 4` 3D teleport.
  2. **Surface/Shell:** `InputRouter` resolves scope from navigation state (`Global` / `Rack r` / `Track (r, t)`); `setPadsSilent(true)` suppresses pad audio during `PATTERN + PAD` cascade.
  3. **Bridge/Wire:** Writes target cells in `queuedPattern[16][16]` (`256 B` atomic table).
  4. **Engine/Model/HW:** `Engine::processBlock()` step 5 atomically commits `queuedPattern[r][t] → activePattern[r][t]` at the exact bar boundary without cutting ringing sample tails (`INV-MR-11`).
  5. **Vidrio/LEDs:** Held `PATTERN` maps `STEP 1..16` RGB LEDs to `{active, populated, empty, queued blink}`; `PAT` badge updates immediately on commit.
- **Happy Path:** `(A)` switches all 256 cells, `(B)` switches only `R03`'s 16 tracks leaving `R01` untouched, `(C)` switches only `(R03, T05)`, and `PATTERN + PAD S → T → P` teleports cleanly.
- **Bad Paths:**
  - *Accidental Wipe Protection:* Bare `PATTERN + PAD m` enters the silent cascade and NEVER clears triggers; only `SHIFT + PATTERN + PAD m` executes `Clear Triggers`.
  - *Rapid Pattern Storm:* Pressing `STEP 2 → STEP 7 → STEP 4` in one bar updates `queuedPattern` deterministically (last-write-wins) with `0` missed commits.
  - *Empty Pattern Target:* Switching to an empty pattern decays existing release tails cleanly into `-90 dBFS` idle-sleep.

### `WF-MR-07`: Physical Replacement of `Ext*` Controls (`SceneView v2` Rail & Real Panel Combos)
- **Preconditions:** Physical SP-16 panel only (zero `Ext*` `reference = false` keys attached); `SceneView v2` or `TrackView` active.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User holds `SHIFT` (or taps Contextual Action Rail) in `SceneView v2` and selects **`COPY`**, **`PASTE`**, **`DUP`**, **`DEL`**, **`UNDO`**, or **`REDO`**; or presses **`SHIFT + STRIP MODE`** / taps **`TEMPO · Q`** in `ContextBar`; or presses **`SHIFT + REC`** for Undo.
  2. **Surface/Shell:** `TrackGrid` / `Shell` executes `scene.copy`, `scene.paste`, `track.copyToTrack`, `confirm.deleteTrack`, `edit.undo`, `edit.redo`, or opens `bpmQuantize` popup using 100% real `reference = true` controls + touch hit rects.
  3. **Bridge/Wire:** Deep copy/paste/delete runs atomically in a single `edit::CommandGroup` (1-step Undo/Redo) after `PluginHost` snapshots CLAP state into `StateStore`.
  4. **Engine/Model/HW:** Updated `SceneImage` swaps across `EngineBridge` SPSC (`0` RT allocs); `AnalogFilterSlot` sanitizer disables AFS on clones (`INV-MR-05`).
  5. **Vidrio/LEDs:** Action Rail renders strictly on `4 lpx` grid; non-blocking toast confirms action (`"Rack copied"`, `"Undone"`, etc.).
- **Happy Path:** Every edit, copy, paste, duplicate, delete, undo, redo, and BPM/Quantize workflow completes on physical SP-16 hardware with zero dependency on `Ext*` keys.
- **Bad Paths:**
  - *`unsavedTake` Guard:* Attempting `COPY`/`PASTE`/`DEL` over a Track with an unsaved live-sampling take aborts safely with toast `"Save the temporary take before..."`.
  - *`SHIFT` Release Mid-Gesture:* Releasing `SHIFT` before tapping a rail action hides the shift bar cleanly without stray triggers.
  - *Empty Undo/Redo Stack:* Pressing `UNDO`/`REDO` at stack boundary is a deterministic no-op (`0` crash).

### `WF-MR-08`: Multi-Rack Arranger / Song Mode Rows (`rackMask` + `patternPerRack[16]`)
- **Preconditions:** `ArrangerScreen v2` opened via `ContextBar` `SONG` (`904, 52, 176, 72`); Project has 4 populated Racks.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User configures Row 1 (`rackMask = R01|R03`, `P01/P02`, `repeats = 4`) and Row 2 (`rackMask = R01|R03|R05`, `P02/P02/P01`, `repeats = 8`, `bpm = 132.0`), enables `ARRANGEMENT`, and presses `Play`.
  2. **Surface/Shell:** `ArrangerScreen` edits `Section::rackMask` + `Section::patternPerRack[16]` via `EditCommand` (`1` Undo step per edit).
  3. **Bridge/Wire:** Arranger timetable pushes to `EngineBridge` SPSC.
  4. **Engine/Model/HW:** `Arranger` in `Engine::processBlock()` step 5 advances rows sample-accurately: Racks in `rackMask` unmute phase-locked with `patternPerRack[r]`; Racks absent from `rackMask` mute cleanly into `-90 dBFS` Zero-Cost Gate (`INV-MR-03`); optional `bpm` updates `TransportStage`.
  5. **Vidrio/LEDs:** `DataTable` highlights active playing row with `▶`, `RACKS` mask pill (`R01+R03`), and `remaining / repeats` counter.
- **Happy Path:** Multi-rack song transitions bring Racks in/out seamlessly on bar boundaries with `0` XRUNs and `0` phase drift.
- **Bad Paths:**
  - *Empty `rackMask == 0` Row:* Plays silent break cleanly (`activeRacksMask == 0`, `Core 3` idle-skip) and advances to Row N+1 after `repeats` bars.
  - *Imported `.prj` `Exclusive` Row:* Sets 1-bit `rackMask` matching stock single-scene arrangement faithfully.
  - *`999`-Row Ceiling:* Attempting to append row `1000` is rejected cleanly (`kArrangerRows = 999`).

### `WF-MR-09`: `Prophet-6 AFS` Single-Owner Contention Across Racks (`Master` / `Rack` / `Track`)
- **Preconditions:** `Prophet-6` `AnalogFilter` active on `Rack R01` (or `R01 › T05`); hardware `GPIO5_IO05 (pin 133) = 0` (`ERR-11`).
- **Wire-to-Glass Trace:**
  1. **Gesto:** User tries to insert/enable `AnalogFilter` on `Master` or `R02 › T03` while `R01` owns it, then taps `[Move Here]`.
  2. **Surface/Shell:** `AfsArbitrator` detects `owner != None && owner != target` and opens modal `"Prophet-6 in use by R01 — [Cancel] / [Move Here]"`.
  3. **Bridge/Wire:** On `[Move Here]`, atomic `MoveAfsCommand` transfers ownership via SPSC.
  4. **Engine/Model/HW:** `ExternalLoop` executes clickless `256`-sample fade-out on `R01`, reassigns tap to `R02 › T03` (with `16`-block prime / `804`-frame alignment, `sendGain = 0.5f`, `returnGain = 2.1672f`, `180°` negate, `DAC7811 [4..3276]`), and fades in `256` samples without closing/reopening `SSI3` (`RED-09`) or calling `read()` on `pin 133` (`H-05`).
  5. **Vidrio/LEDs:** `DeviceView` updates owner badge `[ACTIVE @ R02›T03]`; `AfsOver` LED tracks drive peak.
- **Happy Path:** Single-owner contention resolves deterministically with clickless handoff and `0` `imx-ssi.c` deadlocks.
- **Bad Paths:**
  - *`[Cancel]` Selected:* Leaves `R01` ownership and audio 100% undisturbed.
  - *Clone AFS Sanitizer:* Copying a Track or Rack holding `AnalogFilter` strips/bypasses AFS on the clone with explanatory toast (`INV-MR-05`).
  - *Forbidden GPIO Read Guard:* `Imx6AnalogLoop` opens `/dev/gpiodrv` `O_WRONLY | O_CLOEXEC` and never `read()`s `{5, 93, 126, 133, 134, 159}` (`H-05`).

### `WF-MR-10`: `48`-Voice Saturation Stealing (`GlobalVoicePool(48)`) Across Concurrent Racks
- **Preconditions:** `6` concurrent Racks running polyphonic sample/slice triggers totaling `> 48` simultaneous voices.
- **Wire-to-Glass Trace:**
  1. **Gesto:** Sequencer + live pads in `TrackView (R01 › T02)` trigger dense chords exceeding `48` active voices.
  2. **Surface/Shell:** Live hit routes via `NoteRouter` to `GlobalVoicePool(48)`.
  3. **Bridge/Wire:** `UiFeed` reports voice/CPU pressure to `StatusRow`.
  4. **Engine/Model/HW:** `GlobalVoicePool(48)` invokes 4-tier deterministic stealing: (1) matching Per-Rack `ChokeGroup`, (2) oldest voice in Release stage, (3) lowest envelope energy in non-focused Rack, (4) oldest non-accented voice — executing a `16`-sample anti-click fadeout before reuse (`0` RT allocs).
  5. **Vidrio/LEDs:** `StatusRow` stays `<= 25%` UI CPU; newly triggered `TrackView` focus transient sounds cleanly.
- **Happy Path:** `GlobalVoicePool(48)` never exceeds `48` active voices, never allocates on RT thread, and preserves foreground transients.
- **Bad Paths:**
  - *`64+`-Voice Storm:* Simultaneous 64-voice burst across 8 Racks completes with `0` XRUNs, `0` clicks, and `0` heap allocs.
  - *Focused Transient Protection:* Background Rack release tail is always stolen before a newly triggered focused-Track transient.

### `WF-MR-11`: `64`-Slot Track FX Pool Full (`DevicePool`) & `DspBudgetGovernor` (`80%/85%`)
- **Preconditions:** Project has `64` active Track FX instances allocated across `16` Racks (`DevicePool` Track FX limit = `64`), or `DspBudgetGovernor` at `85%`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User taps `+ Add` in `TrackView` / `DeviceView` to insert a `65th` Track FX device (or a 7th slot on one Track, or a 5th on Rack/Send).
  2. **Surface/Shell:** Message-thread `DeviceChain` validator checks slot limits (`Track <= 6`, `Rack <= 4`, `Send <= 4`, `Master <= 6`), `DevicePool` Track FX count (`< 64`), and `DspBudgetGovernor` load (`< 85%`).
  3. **Bridge/Wire:** Rejected pre-allocation; zero invalid pointers reach SPSC or `DevicePool`.
  4. **Engine/Model/HW:** Running `64` FX chains continue uninterrupted (`0` XRUNs); removing an existing device returns its instance to `RetireQueue(1024)` for message-thread reclamation.
  5. **Vidrio/LEDs:** `[+ Add]` dims/disables or surfaces toast `"Track FX pool full (max 64)"` / `"DSP budget limit reached"`.
- **Happy Path:** Pool and chain ceilings enforce deterministic bounds with instant reclamation on delete.
- **Bad Paths:**
  - *`65th` Track FX Attempt:* Blocked cleanly pre-SPSC with toast; existing `64` chains remain bit-clean.
  - *`80%` Warn / `85%` Cap Hysteresis:* `StatusRow` highlights warn at `80%`, blocks heavy DSP (`MultiReverb`, `Saturator 2×`) at `>= 85%`, and clears only after `16` consecutive blocks `<= 70%`.

### `WF-MR-12`: Per-Rack Choke Groups & `StudioComp` Sidechain DAG Cycle Rejection
- **Preconditions:** `R01 › T01` (Open Hat) and `R01 › T02` (Closed Hat) share `ChokeGroup 1`; `R02 › T01` also uses `ChokeGroup 1`. `StudioComp` active on `R02 › T01` receiving SC from `R01 › T01`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** Both Racks trigger `T01` and `T02`; user attempts to route `R02 Bus` (or `R02 › T01`) back as Sidechain source into `R01 › T01`.
  2. **Surface/Shell:** Message-thread `SidechainGraph` runs topological DFS across all Racks/Tracks/Sends before creating `SetSidechainSourceCommand`.
  3. **Bridge/Wire:** Cycle `R01 › T01 → R02 › T01 → R01 › T01` is rejected pre-SPSC; Per-Rack Choke Group keys include `rackIndex` `(r, chokeGroup)`.
  4. **Engine/Model/HW:** `R01 › T02` chokes `R01 › T01` cleanly without touching `R02 › T01`; `Engine` executes upstream SC producers before downstream consumers in acyclic order.
  5. **Vidrio/LEDs:** Cycle attempt shows toast `"Sidechain cycle rejected"` while preserving prior valid SC routing.
- **Happy Path:** Independent Per-Rack Choke Groups and multi-rack sidechain compression operate with `0`-cycle-lag accuracy.
- **Bad Paths:**
  - *Direct Self-Loop (`A → A`):* Rejected deterministically (`SidechainCycleError`).
  - *Transitive Multi-Rack Loop (`R01 → R02 → R03 → R01`):* Rejected with `0` model mutation and `0` audio glitch.
  - *Muted SC Source:* Muted `R01 › T01` supplies `0.0f` key buffer (`0` NaNs, `0` dangling pointers).

### `WF-MR-13`: Studio DSP Suite (`ParametricEQ` FFT, `MultiDelay`/`MultiReverb` 6 Algos, `Limiter`)
- **Preconditions:** `ParametricEQ` on `R01` Rack Bus, `MultiDelay` (6 algos) on `Send A`, `MultiReverb` (6 algos) on `Send B`, `MasterLimiter` on `Master`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User edits EQ M/S bands, sweeps `MultiDelay` / `MultiReverb` `Algorithm (1..6)`, or toggles `Saturator OS 2×` and `MasterLimiter` (`-0.3 dBFS`).
  2. **Surface/Shell:** `DeviceView` binds `KNOB 1..6` (`P1`/`P2`) and enables non-RT `FftRingTap` subscription while `ParametricEQ` is visible.
  3. **Bridge/Wire:** Algorithm index updates inside pre-allocated Device workspace via SPSC (`0` slot swap).
  4. **Engine/Model/HW:** `MultiDelay`/`MultiReverb` execute `~10 ms` (`441`-frame) equal-power crossfade (`<= -60 dB` discontinuity); `FPSCR = 0x63000010` (`FZ|DN`) eliminates denormals; tail `< -90 dBFS` enters Idle-Sleep (`0%` CPU).
  5. **Vidrio/LEDs:** `GlesRenderer` plots live FFT + EQ curve + GR history at `60 FPS` (`<= 768 KiB` VBO ring in `SZ_16M`).
- **Happy Path:** Clickless algorithm morphs, transparent `-0.3 dBFS` True-Peak limiting, and smooth FFT visualization with `0 XRUNs`.
- **Bad Paths:**
  - *FFT Ring Overflow:* Slow UI frame drops oldest visual FFT frames in `FftRingTap` without blocking `Engine::processBlock()`.
  - *High-Feedback Hot-Swap:* Switching from `Dub/Pitch` (`95%` feedback) to `Digital Clean` clamps feedback safely (`0` runaway oscillation).

### `WF-MR-14`: External CLAP Plugin Hosting & Missing / ABI-Invalid `.clap` Quarantine
- **Preconditions:** Project uses external `.clap` instrument/FX (`sp16plugins` SPEC 0.2).
- **Wire-to-Glass Trace:**
  1. **Gesto:** User adds `.clap` device or loads `.sixteen` bundle referencing external `.clap` IDs.
  2. **Surface/Shell:** Out-of-process `Scanner`/`ElfCheck`/`Probe` verifies `armel softfp <= GLIBC_2.13` and `clap_entry` before host `dlopen()`.
  3. **Bridge/Wire:** Validated plugin mounts via `DevicePool` / `PluginTrack`; `StateStore` recalls content-addressed snapshot.
  4. **Engine/Model/HW:** `Engine` enforces `FPSCR = 0x63000010` across all CLAP `process()` callbacks (`0` denormal stalls).
  5. **Vidrio/LEDs:** `DeviceView` exposes 6-knob pages + `PresetBrowser`.
- **Happy Path:** Certified `armel softfp` CLAP plugin loads and recalls exact state cleanly.
- **Bad Paths:**
  - *Missing `.clap` File:* Project preserves saved `PluginFx` metadata/state/preset and renders `"MISSING: {name}"` bypassed card (`INV-MR-14`).
  - *`hardfp` / `> GLIBC_2.13` / Segfaulting `.clap`:* Out-of-process `Probe` catches fault/mismatch and quarantines binary with toast, leaving host & audio intact.

### `WF-MR-15`: `.sixteen` vs `.prj` (`LaunchMode::Exclusive`), Corrupt File & USB RO/Full (`H-1`/`H-9`)
- **Preconditions:** USB stick (`/media/...`, FAT32) or internal eMMC; `.sixteen` and Pioneer `.prj` bundles present.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User opens `PROJECT → OPEN` (`.sixteen` or `.prj`) or `SAVE` / `SAVE AS`.
  2. **Surface/Shell:** `ProjectService` runs format detection (`sp16-prj` vs `sixteen` Draft 1 / Draft 4 / Multi-Rack `kProjectSchema = 3`) off-RT; checks free eMMC `>= 256 MB` (`H-9`) before write.
  3. **Bridge/Wire:** Validated `Project` swaps atomically (`LaunchMode::Exclusive` preserved for `.prj`, `Concurrent` for `.sixteen`); saves write via `AtomicWriter` (`Mode::Fat`: `.tmp -> fsync -> rename -> fsync(dir)` + `B.commit`, `H-1`).
  4. **Engine/Model/HW:** Active playback transitions cleanly on load; failed writes never corrupt existing on-disk bundle or RAM state.
  5. **Vidrio/LEDs:** Progress dialog closes cleanly or displays non-blocking error toast.
- **Happy Path:** `.sixteen` (`kProjectSchema = 3`, `kSceneSchema = 2`) roundtrips losslessly; `.prj` imports with `LaunchMode::Exclusive` intact; atomic FAT32 save succeeds with `0` `FAT-fs` errors.
- **Bad Paths:**
  - *Corrupt `.sixteen` / `.prj`:* Truncated payload, `NaN`/`Inf`, negative steps, or `../` path traversal is rejected pre-swap (`"Failed to load project (corrupt file)"`), keeping current audio playing.
  - *USB Read-Only / Full (`EROFS` / `ENOSPC` / Hot-Unplug):* Catches `EROFS`/`ENOSPC`/`EIO`, cleans partial `.tmp` if writable, shows `"Storage read-only / full"`, keeps RAM intact (`0` hangs, `0` XRUNs).
  - *Low eMMC (`< 256 MB`, `H-9`):* Blocks internal write pre-open with read-only storage warning.

### `WF-MR-16`: `ContextBar`, `TrackView` Device Preview Strip & `BROWSE` Safe Delete (`EROFS`)
- **Preconditions:** `TrackView (R03 › T05)` with `DeviceChain` `[ParametricEQ, StudioComp, MultiDelay]` or `BROWSE` open.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User taps bypass dot or chip in `TrackView` Device Preview Strip, taps `ContextBar` `DEVICES (N)`, or navigates `BROWSE` (`BACK` ascends folder; `DELETE` checks references).
  2. **Surface/Shell:** `BROWSE DELETE` scans all `16 × 16 = 256` Tracks across all Racks for sample references before confirmation.
  3. **Bridge/Wire:** Bypass toggles crossfade `~10 ms` via SPSC; `Decoder` previews audio on `Role::Worker`.
  4. **Engine/Model/HW:** `0` RT allocs; `DELETE` unlinks sample + `.dat` sidecar safely.
  5. **Vidrio/LEDs:** Confirmation dialog shows exact cross-Rack count (`"Used by 3 tracks across 2 racks"`); `ContextBar` strictly obeys `Layout::onGrid()`.
- **Happy Path:** 1-tap bypass, `BROWSE` folder memory, and cross-Rack reference-safe delete operate cleanly.
- **Bad Paths:**
  - *`DELETE` on `EROFS` USB:* Returns `EROFS` immediately without UI freeze (`H-1`).
  - *Corrupt `.wav`/`.flac` Preview:* Rejected on `Role::Worker` with toast `"Unsupported/corrupt audio"` (`0` XRUNs).

### `WF-MR-17`: Live Sampling (`SamplePool` `512 MB` / `<= 720 MB` Plane B RSS), `SLICE` & `AD7147` `REPEAT` Strip (`CDC-SPI-32`)
- **Preconditions:** `TrackView (R03 › T05)` in `LIVE SAMPLING`, `PADMODE SLICE`, or `StripMode = Repeat`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User records via `LIVE SAMPLING`, slices pads, or slides `AD7147` Touch Strip (`cdc_spi2.0`).
  2. **Surface/Shell:** `Ribbon` quantizes `REPEAT` (`4/6/8` zones) strictly to next grid line; `PadModes::Slice` tracks held slices.
  3. **Bridge/Wire:** `LiveSampler` commits frames to `SamplePool` bounded by **Plane B** operational RAM rules (`SamplePool::defaultLimitBytes()` = `512 MB` on 32-bit SP-16 + `64 MB` LRU undo/preview + `DiskStreamer` `Role::Stream` for long stems, keeping unit RSS `<= 700–720 MB` on `1,016,612 KiB` DDR3, `0` swap — NOT synthetic Plane A `< 120 MB`).
  4. **Engine/Model/HW:** `CdcStrip` configures `/dev/cdc_spi2.0` (`BPW=32, RX_BYTES=4, 3 ms`, **never `CDC_IOC_WR_RESET 0x40017006`**, `CDC-SPI-32`).
  5. **Vidrio/LEDs:** `SamplingEdit` draws waveform + slice markers; `StepKeys` illuminate slice colours.
- **Happy Path:** Quantized live sampling, slice playback, and `AD7147` strip repeats run glitch-free within the `512 MB` `SamplePool` / `<= 700–720 MB` Plane B operational ceiling.
- **Bad Paths:**
  - *`SamplePool` (`512 MB`) / Plane B (`<= 720 MB`) Operational RSS Cap:* Recording halts cleanly before breaching `SamplePool::defaultLimitBytes()` (`512 MB`) or `<= 700–720 MB` operational RSS (`docs/HARDWARE-BURNIN-CHECKLIST.md`) (`0` OOM, `0` swap).
  - *Unsaved Recording `BACK`:* Prompts `sampling.discard` confirmation modal.

### `WF-MR-18`: Safe Standby (`RX[5] bit 4`), `EXIT TO BOOTMENU` (`rc=76`), USB Mass Storage & Backlight
- **Preconditions:** Running on SP-16 under `bootmenu 1.3.0` (`BOOTMENU_STANDBY_READY`) or standalone.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User holds `POWER` (`RX[5] bit 4` active-LOW `>= 50 ms`), or `SHIFT + USB STOP` (`1500 ms`), or `UTILITY → USB MASS STORAGE MODE` / `LCD BRIGHTNESS`.
  2. **Surface/Shell:** `StandbyHandoff` validates saves; `UsbGadget` checks `!hostConfigured()` and stopped transport; `Imx6Display` checks backlight path.
  3. **Bridge/Wire:** Transport stops; `TX[102] = 1` (HardMute); `CodecGroup::stop()` closes ALSA slave-first (`RED-09`: `return_ -> send_ -> lineIn_ -> phones_ -> main_`).
  4. **Engine/Model/HW:** `Imx6Display::restore()` clears `/dev/fb0` + `FBIOPAN_DISPLAY(0, 0)` + `FBIO_WAITFORVSYNC` (`RED-02`); `AtomicWriter` flushes telemetry + FAT32 sync (`H-1`); backlight uses `/dev/backlight` (`156:0`) `ioctl(0x40047000)` `{0x13, 0x2c, 0x5b, 0x9e, 0xf8}` (`INV-MS-BL`, `fstat()` vs `155:0`); exits `rc = 76` for `bootmenu` or holds `TX[103]=1`/`TX[119]=0xAA` `>= 12 ms` (`Trap C`). Never opens `/dev/watchdog` (`INV-MS-WDG`).
  5. **Vidrio/LEDs:** Clean black framebuffer (`0` shifted artifact) and standby LED transition.
- **Happy Path:** Clean standby/bootmenu exit (`rc = 76`) with `0` `FAT-fs` dirty bits and instant next boot.
- **Bad Paths:**
  - *`EROFS` on Standby Save:* Aborts dirty save with toast without skipping `RED-09` ALSA close or `FBIOPAN_DISPLAY(0, 0)`.
  - *`USB STOP` on `BOOTMENU_STICK`:* `Imx6Storage::eject()` refuses unmounting active boot stick (`BOOTMENU-EXIT`).
  - *Unsafe Backlight Path:* `Imx6Display::isUnsafeBacklightPath()` rejects `/sys/class/backlight/backlight*` (`do_DataAbort` prevention).

### `WF-MR-19`: Sole Entry to `TrackView` (`Pad r → Pad t → TrackView`) & Pad Freedom *(from `WF-TWL-02`)*
- **Preconditions:** `SceneView` in Global (`focusedScene < 0`, `PADMODE TRACK` active); `R01..R16` may be playing concurrently.
- **Wire-to-Glass Trace:**
  1. **Gesto:** Step 1: Press `Pad 3` (`hal::Control::Pad3`). Step 2: Press `Pad 5` (`hal::Control::Pad5`). Step 3 (inside `TrackView`): Press `Pad 1..16` repeatedly. Step 4: Press `Back` (`hal::Control::Back`).
  2. **Surface/Shell:** `SceneView` transitions `Global (focusedScene < 0) → Rack Focused (focusedScene = 2, R03)`; `Pad 5` in Rack Focused pushes `TrackView (R03 › T05)` onto `Navigator` (`kMaxDepth = 8`). Equivalently, `Hold SCENE + PAD 3 → PAD 5` (`setPadsSilent(true)`) jumps straight to `TrackView (R03 › T05)` (`WF-MR-21`). Inside `TrackView`, `PadModes` locks pads exclusively to performance (`TRACK`/`SLICE`/`SCALE`/`MUTE`). `BACK` pops to `SceneView` Focused (`R03` preserved); second `BACK` or `Clean Tap SCENE` resets to Global (`focusedScene = -1`).
  3. **Bridge/Wire:** `NoteRouter` routes `Pad 1..16` inside `TrackView` strictly to `Sequencer::onLiveHit()` / `GlobalVoicePool(48)` for `(R03, T05)` (or slice/chromatic pitch).
  4. **Engine/Model/HW:** `GlobalVoicePool(48)` triggers audio on `(R03, T05)` without interrupting `R01..R16` concurrent playback; `0` RT heap allocs.
  5. **Vidrio/LEDs:** Global LEDs = Racks `1..16`; Focused LEDs = Tracks `1..16` of `R03`; `TrackView` LEDs = Performance pads (`1..16` slices/notes/chokes).
- **Happy Path:** Two physical pad hits (`Pad 3 → Pad 5`) deterministically open `TrackView (R03 › T05)` with `R03 › T05` breadcrumb; subsequent pad hits trigger sounds without ever leaving `TrackView`.
- **Bad Paths:**
  - *Direct Pad Jump Blocked:* Pressing pads on `MixerScreen v2` or `DeviceView` never triggers screen transitions into another Track.
  - *`PADMODE MUTE` Guard:* Pressing `Pad 3` while `PADMODE MUTE` is active in `SceneView` mutes `R03` (Global) or `T05` (Focused) and MUST NOT transition to `Rack Focused` or `TrackView`.
  - *Invalid Pad/Cell Index:* Scripted input with out-of-range track/rack index (`< 0` or `>= 16`) is clamped/rejected before `Navigator::push()`.

### `WF-MR-20`: `ContextBar` 6-Slot Navigation (`PROJECT/↩`, `TEMPO·Q`, `POS`, `DEVICES`, `SONG`, `UTILITY`) *(from `WF-TWL-05`)*
- **Preconditions:** Any root or nested screen on `1280×768` lpx canvas (`800×480` px physical).
- **Wire-to-Glass Trace:**
  1. **Gesto:** User taps `TEMPO · Q` (`120,52,240,72`), `DEVICES (N)` (`536,52,360,72`), `SONG` (`904,52,176,72`), or `UTILITY` (`1088,52,176,72`).
  2. **Surface/Shell:** `Shell` opens `bpmQuantize` popup (from `TEMPO · Q`, including `Launch Q`) or pushes `DeviceView` / `ArrangerScreen` / `SettingsHub` via `Navigator`.
  3. **Bridge/Wire:** Tempo/Quantize/LaunchQ edits commit via `EditCommand` to `ProjectSettings` and `EngineBridge`.
  4. **Engine/Model/HW:** `TransportStage` updates BPM/Swing smoothly without dropping Pro DJ Link or MIDI clock lock.
  5. **Vidrio/LEDs:** `ContextBar` renders strictly the 6 canonical slots (`Layout::onGrid()` `4 lpx` verified); legacy `SCENE`, `PATTERN`, and `TRACKS` slots do not exist in layout or hit-test regions.
- **Happy Path:** All 6 `ContextBar` targets respond within 1 frame (`<= 16.6 ms` @ `60 FPS`) with accurate scope readout on `DEVICES (N)`.
- **Bad Paths:**
  - *BPM Out-of-Bounds Fuzzing:* Rotary/touch/MIDI attempts to set BPM `< 20.0` or `> 300.0` (or `NaN`/`Inf`) clamp cleanly to `[20.0, 300.0]` and reject `NaN`.
  - *Removed Legacy Regions:* Automated touch hit-test scan across `ContextBar` confirms `SCENE`/`PATTERN`/`TRACKS` buttons are absent and `DEVICES (N)` owns `x = 536..896`.

### `WF-MR-21`: Sealed 3-Modifier Hardware Matrix (`SCENE` / `PATTERN` / `TRACK` Cascades & Silent Select) *(from `WF-TWL-19`)*
- **Preconditions:** Active Multi-Rack project from any screen (`SceneView`, `TrackView`, `MixerScreen v2`, `DeviceView`); `SHIFT + PATTERN + STEP 1..16` is **formally rejected** so stock `SHIFT + PATTERN` (`Pattern Length`, `A p.89`) and 2-button `Hold PATTERN + STEP 1..16` ergonomics remain intact.
- **Wire-to-Glass Trace:**
  1. **Gesto:**
     - **`SCENE`:** `Clean Tap SCENE` (`SceneView` toggle Focused → Global); `Hold SCENE + PAD S` (1st pad) → release; `Hold SCENE + PAD S → PAD T` (2nd pad); `Hold SCENE + STEP 1..16` (Rack Launch); `SHIFT + SCENE` (`SceneManager`).
     - **`PATTERN`:** `Clean Tap PATTERN` (Contextual Pattern Editor); `Hold PATTERN + STEP 1..16` (Option A 3-scope switch); `Hold PATTERN + PAD S` → release (`SequenceScreen` `SEQ`); `Hold PATTERN + PAD S → PAD T` → release (Track Pattern Editor); `Hold PATTERN + PAD S → PAD T → PAD P` (3D teleport without releasing); `SHIFT + PATTERN` (`Pattern Length` `STEP 1..16` + `BAR 1..4`); `SHIFT + PATTERN + PAD M` (`Clear Triggers`).
     - **`TRACK`:** `Clean Tap TRACK` (`PadMode::Track`); `Hold TRACK + PAD M` (Silent Track Select); `Hold TRACK + STEP 1..16` (+ `BAR 1..4`) (Polymetric Track Length); `SHIFT + TRACK` (`Live Sampling`).
  2. **Surface/Shell:** `InputRouter` / `KeyChords` tracks held modifier state (`SCENE`, `PATTERN`, `TRACK`, `SHIFT`) and cascade depth (`0 → S → T → P`); `PadModes` engages `setPadsSilent(true)` whenever `SCENE + PAD`, `PATTERN + PAD`, or `TRACK + PAD` is active. On `Hold SCENE + PAD S` release, `Shell` checks current screen: if `MixerScreen v2`, stays in Mixer and swaps Layer 2 to Rack `S`; otherwise navigates to `SceneView` Focused (`focusedScene = S`).
  3. **Bridge/Wire:** Zero live note triggers (`NoteRouter` suppressed while `setPadsSilent(true)`); quantized `SCENE + STEP` / `PATTERN + STEP` commands dispatch atomically to `EngineBridge`; `SHIFT + PATTERN + PAD M` clears triggers via `edit::Command`.
  4. **Engine/Model/HW:** Concurrent Rack audio continues glitch-free (`0` XRUNs); `PATTERN + PAD S → T → P` updates focused `(Rack S, Track T, Pattern P)` deterministically.
  5. **Vidrio/LEDs:** `subucom_spi0.1` flips pad LEDs dynamically in real time: `Hold SCENE + PAD S` flips `16 Racks → 16 Tracks of S`; `Hold PATTERN + PAD S` flips `16 Racks → 16 Tracks of S`, and `→ PAD T` flips `16 Tracks → 16 Patterns of (S, T)` — all clamped `<= 74`.
- **Happy Path:** Every modifier tap, silent hold, 2-step `SCENE` jump, 3-step `PATTERN` 3D teleport (`R_S › T_T › P_P`), `MixerScreen v2` Layer 2 swap, and `SHIFT + PATTERN + PAD M` clear executes deterministically with zero unintended pad audio triggers.
- **Bad Paths:**
  - *Accidental Wipe Prevention:* Pressing bare `PATTERN + PAD M` (without `SHIFT`) NEVER clears triggers — it enters the silent `PATTERN + PAD S` cascade; only `SHIFT + PATTERN + PAD M` executes `Clear Triggers`.
  - *Releasing Modifier Early:* Releasing `SCENE` or `PATTERN` before pressing any pad acts as clean tap (or no-op if cancelled) and immediately restores `setPadsSilent(false)` and normal pad LEDs.

### `WF-MR-22`: Contextual Deep Copy/Paste/Delete (`SceneOps`, `StateStore` CLAP Snapshots, AFS/SC Sanitizer & `CopyTargetPopup`) *(from `WF-TWL-20`)*
- **Preconditions:** `SceneView` or `TrackView` active (`SP16:LIVE 0.0.1` Multi-Rack `PR-MR-05` `7d9be148`); source Rack/Track may contain sample/MIDI/CLAP parameters, `AnalogFilterSlot`, cross-rack `SidechainSource`, `fxMap` sparse chain, or an active `unsavedTake`.
- **Wire-to-Glass Trace:**
  1. **Gesto:** User uses `SceneView` Action Rail (`COPY`/`PASTE`/`DUP`/`DEL`) or `KnobStrip` (`EDIT`/`SHIFT` contextual `RACK nn` vs `R_N › T_M`), or taps `COPY TO TRACK` / `COPY TO SCENE` / `DELETE` in `TrackView`, configures `CopyTargetPopup` (`4×4` target matrix, `ALL RACKS/SCENES`, `INCLUDE SEQ: ON/OFF`), and confirms.
  2. **Surface/Shell:** `SceneOps` checks `unsavedTake` guard first; if clean, calls `PluginHost::snapshotTrackStates(r, t)` or `snapshotSceneStates(r)` into content-addressed `StateStore`, enforces the `64`-chain sparse Track FX pool cap (`FxEdits`), runs `AnalogFilterSlot` exclusivity sanitizer and `SidechainGraph` anti-cycle sanitizer on cloned chains, and invokes `copyTrackTo(...)`, `copyTrackToScenes(...)`, or `copySceneTo(...)` inside a single atomic `edit::CommandGroup`.
  3. **Bridge/Wire:** Synced `Rack::trackPatterns[t]` and cloned Track/Rack models commit in `1` `UndoStack` entry (`1`-step Undo/Redo) and push updated `SceneImage` across sequence-tagged `EngineBridge` SPSC (`0` RT allocs).
  4. **Engine/Model/HW:** Cloned CLAP tracks reference independent content-addressed `StateStore` hashes (subsequent tweaks to source or clone never bleed); cloned `AnalogFilterSlot` is forced disabled/bypassed so `Prophet-6` `maxActive = 1` (`RED-01` / `ERR-11`) holds; `SidechainGraph` sanitization clears any cyclic edge before commit.
  5. **Vidrio/LEDs:** `CopyTargetPopup` renders strictly on the `4 lpx` grid; AFS bypass, `64`-chain cap notice, or `unsavedTake` guard surfaces a clear explanatory non-blocking toast on `/dev/fb0` (`/dev/fb1`).
- **Happy Path:** Single-track copy, multi-rack `4×4` / `ALL` broadcast (with `INCLUDE SEQ: ON` or `OFF`), and full rack copy complete atomically with `1`-step Undo/Redo, isolated CLAP states, acyclic sidechains, and `64`-chain sparse pool integrity.
- **Bad Paths:**
  - *`unsavedTake` Guard:* Attempting copy/delete with a pending unsaved live-sampling take aborts safely and displays an explicit warning toast (never a silent `false` return).
  - *Prophet-6 `AnalogFilterSlot` Clone Collision:* Copying a track with active `AnalogFilterSlot` succeeds on all other parameters/devices while disabling/bypassing `AnalogFilterSlot` on the clone with an explanatory toast (`INV-MR-05`).
  - *Sidechain Cycle or `64`-Chain Cap on Copy:* Copying a Track carrying `SidechainSource` or `fxMap` sparse FX triggers anti-cycle sanitization and `64`-chain cap validation before commit (`INV-MR-12`, `INV-MR-13`).

---

> **`ATLAS-SYNC:`** Aligned 1:1 with [`PRD-SP16-LIVE-V5-MULTIRACK.md`](./PRD-SP16-LIVE-V5-MULTIRACK.md), `SP16:LIVE 0.0.1` (`two-layer @ 7d9be148`, `PR-MR-05` `PR #38`: Dual Global Send A/B Pre-Master, `174` logical / `462` physical slots, `83` sidechain buses), and `sp16-atlas` (`sp16_hardware_query(domain="live_limits")` `memTotalKb: 1016612, swapTotalKb: 0`). `WF-TWL-02/05/19/20` merged as `WF-MR-19..22`; historical `USER-WORKFLOW-MATRIX.md` archived in `knowledge-vault/99-archive/`. `INV-FW-03` clean-room verified (`0` RFC 1918 IPs, `0` dm-crypt keys, `0` host paths, `0` placeholders).
