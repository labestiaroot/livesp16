# Product Requirements Document (PRD): `SP16:LIVE 0.0.1` (`0.0.1-dev`) — Historical Draft 4 (`V4`) Two-Layer OS, `SceneView` `4×4|4×4`, Sealed 3-Modifier Matrix & Studio `DeviceChain`

> **Document ID:** `PRD-SP16-LIVE-V4` · **Status:** `Historical Draft 4 Spec for SP16:LIVE 0.0.1 (0.0.1-dev) — Superseded for the concurrent engine by` [`ADR-TWL-05`](./ADR-TWL-05-multi-rack-concurrent-engine.md) & [`PRD-SP16-LIVE-V5-MULTIRACK.md`](./PRD-SP16-LIVE-V5-MULTIRACK.md)
> **Draft Revision Note:** `V4`/`V5` in filenames and Document IDs (`PRD-SP16-LIVE-V4`, `PRD-SP16-LIVE-V5-MULTIRACK`, `ADR-TWL-05`) are historical **specification draft revisions**, NOT product release numbers (`SP16:LIVE 0.0.1` / `0.0.1-dev`).
> **Authoritative 2-Plane `1,016,612 KiB` DDR3 RAM Budget:** See [`ADR-TWL-05` §7.1](./ADR-TWL-05-multi-rack-concurrent-engine.md#71-two-plane-target-memory--cpu-budget-imx6quad-1016612-kib-ddr3-0-swap) and [`PRD-SP16-LIVE-V5-MULTIRACK.md` §6](./PRD-SP16-LIVE-V5-MULTIRACK.md#6-real-time-slas-two-plane-memory--hardware-budgets) (Plane A synthetic `S2` `< 120–150 MB` RSS; Plane B operational `<= 700–720 MB` RSS with `SamplePool::defaultLimitBytes()` = `512 MB` + `64 MB` LRU + `DevicePool`/CLAP `64–128 MB`).
> **Product:** `SP16:LIVE 0.0.1` (`projects/livesp16/`, App ID `org.livesp16.app`, `AGPL-3.0-only`, Pure C++20, **`0% JUCE`**)
> **Dual-Track Branching:** `main` (`nightly` = classic BASE) · `two-layer` (`nightly-twl` = Two-Layer `PR-TWL-01`, `PR-TWL-02`, `PR-TWL-03`, `PR-TWL-03B`, `PR-TWL-04`+)
> **Hardware Target:** Pioneer DJ TORAIZ SP-16 (`NXP i.MX6Quad` `MCIMX6Q5EYM10AD`, `4× Cortex-A9 @ 996 MHz`, `VFPv3-D32 + NEON`, `1 GiB DDR3` / `1,016,612 KiB`, `0` swap, `Linux 3.0.101-2790-gc248ed7 #4 SMP PREEMPT`, `armel softfp <= GLIBC_2.13`)
> **Clean-Room & Safety Policy:** `INV-FW-03` (zero dm-crypt key names/bytes, zero RFC 1918 IPs, zero host paths) · `sp16_safety_preflight` mandatory gate

---

## 1. Executive Summary & Product Vision

`SP16:LIVE` v4.4 elevates `livesp16` from a single-active-scene sampler/sequencer into a deterministic **Two-Layer Live Performance OS** paired with an **Ableton-style `DeviceChain` & Studio DSP Engine** running natively on the Pioneer DJ TORAIZ SP-16 hardware (`800×480` RGB565 resistive LCD rendered on a `1280×768` logical pixel canvas, Triple-SSI unlinked ALSA audio, `subucom_spi` panel, and `AD7147` capacitive touch strip).

### 1.1 Architectural Paradigm Shift (`v0.0.1` → `v4.4`)

| Dimension | Legacy (`v0.0.1` / Stock `v1.60`) | `SP16:LIVE` v4.4 (`Two-Layer OS`) |
| :--- | :--- | :--- |
| **Project Hierarchy** | `Project → 16 isolated Scenes (1 active) → 16 Tracks` | **`Project → 16 Concurrent Racks/Scenes (Layer 1) → 16 Tracks each (Layer 2)`** (`256` live cells) |
| **Audio & Voice Engine** | Single-scene `TrackSlot[16]` + fixed `34` `FxSlotBank` slots | **`GlobalVoicePool(48)`** across 16 Racks, **`-90 dBFS` Idle-Sleep**, **ForkJoin** (`Core 1 + Core 3`), **4-Scope `DeviceChain`** |
| **Top Chrome (`ContextBar`)** | `PROJECT` · `BPM/QUANTIZE` · `SCENE/PATTERN` · `POS` · `TRACKS` | **`PROJECT/↩` · `TEMPO · Q` · `POS` · `DEVICES (N)` · `SONG` · `UTILITY`** (`SCENE`/`PATTERN`/`TRACKS` removed) |
| **Scene → Track Entry** | `HOME` tile grid (`16` tracks) + modal `SCENE MANAGER` | **`SceneView` (`SCENE`) Dual `4×4 \| 4×4`** + **3-Modifier Matrix (`SCENE`/`PATTERN`/`TRACK`)** (`Pad S → Pad T → TrackView` + `PATTERN + S → T → P` 3D teleport) |
| **Pattern Switching** | Scene-level only (`ScenePatternSwitcher`) | **3-Scope Quantized Matrix (`activePattern[16][16]` + `queuedPattern[16][16]` = `256 B`)**: `Hold PATTERN + STEP 1..16` (Global / Scene / Track) + 3-step cascade |
| **Mixer Navigation** | `HOME` → `TRACKS` / `MIXER` | **`HOME`** opens 2-level hierarchical **`MixerScreen v2`** (**Layer 1: 16 Racks + Sends A/B + Main** ↔ **Layer 2: 16 Tracks + Rack Bus**; `Hold SCENE + PAD S` swaps Layer 2 live) |
| **Copy / Paste / Delete** | Basic single-track duplicate only | **`PR-TWL-03B` Contextual Deep Copy/Paste/Delete**: atomic `edit::CommandGroup`, `StateStore` CLAP snapshots, AFS sanitizer, `unsavedTake` guard, `CopyTargetPopup` |
| **`TrackView` Effects** | Fixed `FX1` + `FX2` + `MIXER` cards (`EffectType` 14 slots) | **Live Device Chain Preview Strip** + Ableton-style **`DeviceView`** (`Track ≤ 6`, `Rack ≤ 4`, `Send A/B ≤ 4`, `Master ≤ 6`) |
| **Studio DSP Suite** | Basic stock FX (`FX1`/`FX2`/`Send`/`Master`) | **8 Studio DSP Devices** (incl. `StudioComp` w/ external Sidechain, `ParametricEQ` EQ-5/8 + FFT, `MultiDelay` 6 algos, `MultiReverb` 6 algos) + **CLAP** + **Prophet-6** |

### 1.2 Platform Agnosticism & Tenant/Data Partitioning

`SP16:LIVE` enforces strict separation between **Global Platform Configuration** and **Partitioned Project/User Data**:
1. **Global Platform Config (`<config>/`, non-project):** Display brightness (`{0x13, 0x2c, 0x5b, 0x9e, 0xf8}`), touch calibration (`TouchCalibrationFile`), ALSA period buffer (`128×3` default, `[32..2048]`), MIDI port routing (`utility.midiPorts`), controller profiles, library mount locations, and `StatusRow` telemetry selector (`OFF / DSP / CPU / BOTH`).
2. **Partitioned Project Data (`<projects>/<name>.sixteen/`):** All 16 Racks, 256 Tracks, patterns, motion lanes, `DeviceChain` graphs, preset snapshots, and bundled sample/CLAP state live strictly inside the `.sixteen` bundle. Zero hardcoded user names, brands, private network addresses, or host paths may exist in `src/`.

---

## 2. Two-Layer Domain Model & Backward Compatibility

### 2.1 Canonical Hierarchy (`Project → 16 Racks/Scenes → 16 Tracks`)

```text
Project (Layer 0)
 ├── ProjectSettings (tempo, swing 0..75%, patternQuantize, padQuantize, recQuantize, sendA/B returns, masterVol)
 ├── Song / Arrangement (Two-Layer sections, deferred enhancements in PR-TWL-10)
 ├── SamplePool (content-addressed refs, <= 150 MB RAM budget, Role::Stream for long stems)
 ├── SendBus A DeviceChain (max 4 slots) · SendBus B DeviceChain (max 4 slots)
 ├── MasterBus DeviceChain (max 6 slots)
 └── Racks / Scenes[16] (Layer 1: R01..R16)
      ├── RackSettings (name, colour 0..15, volume 0..127, pan -64..+64, mute, solo, sendA, sendB, outAssign, launchMode, launchQuantize, optional bpm)
      ├── Rack DeviceChain (max 4 slots)
      ├── AfsAssignment (Prophet-6 routing metadata; exclusive singleton arbitration)
      └── Tracks[16] (Layer 2: T01..T16 per Rack)
           ├── TrackIdentity (type: Sample|Thru|Midi|As1|Plugin, name, colour, mute, solo, muteMode, chokeGroup 0..8, outAssign, sendA, sendB)
           ├── Producers (Playback, AmpEnv, Lfo, SequencerSettings, SliceSettings, PadScale/MidiScale, MidiTrack, PluginInstrument)
           ├── Patterns[16] (1..64 steps, P-locks, MotionLanes) + activePattern[R][T], queuedPattern[R][T]
           └── Track DeviceChain (max 6 slots; replaces legacy FX1/FX2)
```

### 2.2 Backward Compatibility (`.sixteen` v1 & Stock `.prj`)

`SP16:LIVE` v4.2 preserves 100% non-destructive read/import compatibility with legacy `.sixteen` (schema v1) and stock Pioneer `.prj` / `.scn` / `.tpkg` files:
1. **Track `FX1`/`FX2` Mapping:** Legacy `Track::insertFx[0]` and `Track::insertFx[1]` map deterministically to `Track DeviceChain` Slots `0` and `1` (retaining `EffectType`, `EffectSettings` parameter memory, `PresetMark`, `PluginFx`, and `bypass`).
2. **Legacy Bus Mapping:** `Scene::sendFx` maps to `Send A` `DeviceChain` Slot `0`; `Scene::masterFx` maps to `Master` `DeviceChain` Slot `0`.
3. **Rack Defaults on Legacy Import:** Imported v1 scenes populate `R01..R16` with unity Rack bus settings (`volume = 127`, `pan = 0`, `mute = false`, `solo = false`, `sendA = 0`, `sendB = 0`, `output = Master`, empty `Rack DeviceChain`).
4. **Pattern Matrix Expansion:** Legacy per-scene `currentPattern` initializes `activePattern[N][0..15] = scenePattern` so playback matches v1 output bit-for-bit before the user diverges individual track patterns.
5. **Atomic Serialization (`H-1` & `H-9`):** All saves write via `AtomicWriter` (`Mode::Fat`: `.tmp -> fsync -> rename -> fsync(dir)` + `B.commit` journal). Internal eMMC `< 256 MB` free space switches storage to read-only guard (`H-9`).

---

## 3. Domain Invariants (`INV-TWL-01` .. `INV-TWL-15`)

| ID | Invariant Name | Formal Rule & Deterministic Enforcement |
| :--- | :--- | :--- |
| **`INV-TWL-01`** | **Simultaneous `16×16` Execution** | All `16` Racks and `256` Tracks coexist live in `Engine`. Triggering, selecting, or muting any Rack/Track never cuts audio on other active Racks except via `ChokeGroup`, explicit `MuteMode::Sound`, `GlobalVoicePool(48)` stealing, or `DspBudgetGovernor`. |
| **`INV-TWL-02`** | **Dual `4×4 \| 4×4` `SceneView` & Silent Modifier Chords as Sole Pad Entry to `TrackView`** | `SCENE` toggles `SceneView` (`4×4` Scenes left \| `4×4` Tracks right; State 1 → State 0 Global). In **State 0**, `Pad 1..16` selects Scene `S` → **State 1**; in **State 1**, `Pad 1..16` enters `TrackView (R_S › T_T)`. Silent modifier chords (`setPadsSilent(true)`): `Hold SCENE + PAD S` (on release: stays in `MixerScreen v2` Layer 2 for Scene `S`, or opens `SceneView` State 1 elsewhere) and `Hold SCENE + PAD S → PAD T` (direct jump to `TrackView (R_S › T_T)`), plus `Hold PATTERN + PAD S → PAD T → PAD P` (3D teleport to `(R_S › T_T › P_P)`). When `PADMODE MUTE` is active in `SceneView`, pads toggle Mute on the active matrix without navigating. |
| **`INV-TWL-03`** | **100% Pad Freedom Inside `TrackView`** | Inside `TrackView (R_N › T_M)`, all 16 physical pads (`pad.1..pad.16`) belong exclusively to live performance (`TRACK`, `MUTE`, `SLICE`, `SCALE`) and never trigger screen navigation unless an explicit `SCENE` or `PATTERN` modifier is held. `BACK` exits `TrackView` to `SceneView` **State 1** (preserving `R_N`); a second `BACK` or `Clean Tap SCENE` in State 1 returns to **State 0**. |
| **`INV-TWL-04`** | **3-Scope Quantized Pattern Switching & Option A Cascade** | `activePattern[16][16]` + `queuedPattern[16][16]` (`256 B` total) drive one atomic quantized switcher (`Engine::processBlock()` step 5) across 3 scopes via `Hold PATTERN + STEP 1..16`: **(1) Global** (`SceneView` State 0 → all `256` cells); **(2) Scene** (`SceneView` State 1 → all `16` tracks of `R_N`); **(3) Track** (`TrackView (R_N › T_M)` → single cell `(N, M)`). Holding `PATTERN` maps `STEP 1..16` RGB LEDs to `{active, populated, empty, queued}`. `SHIFT + PATTERN` is preserved as `Pattern Length` (`STEP 1..16` + `BAR 1..4`, `A p.89`), `SHIFT + PATTERN + PAD M` executes `Clear Triggers`, and the alternative `SHIFT + PATTERN + STEP 1..16` suggestion is **formally rejected**. |
| **`INV-TWL-05`** | **`HOME` → 2-Level Hierarchical Mixer** | Physical `HOME` always opens/focuses `MixerScreen v2`, toggling instantaneously between **Layer 1** (`16 Racks + Send A + Send B + Main`) and **Layer 2** (`16 Tracks of focused Rack + Rack Bus`) with live dB faders, Peak/RMS, mini GR bar, Pan, Mute/Solo, Send A/B, `OutAssign`, and Device Chain touch chip. |
| **`INV-TWL-06`** | **`ContextBar` Redesign (`1280×768` lpx)** | Legacy `slotC` (`SCENE`/`PATTERN`, `256 lpx`) and `TRACK`/`TRACKS` buttons are permanently removed from `ContextBar`. `BPM` + `QUANTIZE` merge into **`TEMPO · Q`** (`bpmQuantize` popup + `Scene Launch Q`). **`DEVICES · N`** occupies the freed `~320–360 lpx` central span showing focused scope (`TRACK`/`RACK`/`SEND`/`MASTER`), device count, and GR state. **`SONG`** replaces `ARRANGER`. Canonical slots: `[PROJ/↩] [TEMPO·Q] [POS] [DEVICES (N)] [SONG] [UTILITY]`. |
| **`INV-TWL-07`** | **`TrackView` Live Device Chain Preview Strip** | In `TrackView` (evolved `02_track_menu.png`), the central `FX1 + FX2 + MIXER` block (~50% width) is replaced by a **Live Device Chain Preview Strip** showing live mini-cards (`curve` / `GR` / `algo`), 1-tap bypass toggle, `+ Add`, and direct entry into `DeviceView`. |
| **`INV-TWL-08`** | **4-Scope `DeviceChain` Capacities & RT Allocation Ban** | Hard slot ceilings enforced at model, edit, and engine layers: **Track `<= 6`**, **Rack Bus `<= 4`**, **Send A / Send B `<= 4`**, **Master `<= 6`**. Audio thread performs `0` heap allocations; all instances come from pre-allocated `DevicePool` (`<= 40 MB`) via SPSC command + lock-free `RetireQueue`. |
| **`INV-TWL-09`** | **Clickless Hot-Swap (`~10 ms`) & `-90 dBFS` Idle-Sleep** | Algorithm switches inside `MultiDelay` (6 modes), `MultiReverb` (6 modes), and `Saturator` (6 curves) operate on a pre-allocated per-instance workspace using a **`~10 ms` (`441`-frame) clickless crossfade**. Any Track, Rack, Send, or Device below **`-90 dBFS`** after tail decay enters Idle-Sleep (`0%` DSP cost via `activeScenesMask` / `activeTracksMask[16]`). |
| **`INV-TWL-10`** | **Acyclic Inter-Bus Sidechain DAG** | Real external sidechain sources (`StudioComp`, `AutoFilter`) form a strict **DAG** across Tracks, Rack Buses, and `LINE IN` / USB inputs. Any edit creating a direct or transitive cycle is rejected deterministically before touching model or engine state. |
| **`INV-TWL-11`** | **Exclusive Prophet-6 Hardware Arbitration** | The Prophet-6 Analog Filter (`AnalogFilter` Device, `ERR-11` / `RED-01`) enforces **`maxActive = 1` project-wide**. Attempting to activate a second instance returns a deterministic `Busy` conflict (`In Use by <Scope>`) with optional atomic "Move Here" handoff. `GPIO5_IO05 (pin 133)` remains `0` permanently; `sendGain = 0.5f`, `returnGain = 2.1672f`, `180°` negate, `DAC7811 [4..3276]` LUT `0x0085d450` + `50 ms` IIR slew. |
| **`INV-TWL-12`** | **`GlobalVoicePool(48)` & `DspBudgetGovernor` (`80%`)** | Simultaneous sample voices across all 16 Racks cap at **`48`** with deterministic priority stealing. `DspBudgetGovernor` monitors RT callback cost against the `128×3` (`2.90 ms`) period ceiling, surfacing caution UI at **`>= 75–80%`** and blocking non-critical heavy device additions / `2×` oversampling above **`85%`** to prevent XRUNs. |
| **`INV-TWL-13`** | **CLAP Out-of-Process ABI Gate & Missing Binary Resilience** | External `.clap` plugins (`sp16plugins` SPEC 0.2) must pass out-of-process `Scanner`/`ElfCheck`/`Probe` (`armel softfp <= GLIBC_2.13`) before host `dlopen()`. Missing `.clap` files preserve saved model IDs/state/presets and render bypassed placeholder cards safely. All CLAP calls enforce `FPSCR = 0x63000010` (`FZ \| DN`). |
| **`INV-TWL-14`** | **Storage Fault Safety (`EROFS` / `EIO` / Low eMMC)** | Disk errors (`EROFS`, `EIO`, ENOSPC, or eMMC `< 256 MB` per `H-9`) during `.sixteen` save, `BROWSE DELETE`, or preset export fail atomically with a non-blocking toast, leaving on-disk data, in-RAM project state, and RT audio completely intact (`0` XRUNs, `0` hangs). |
| **`INV-TWL-15`** | **Hardware Survival & `XFADER` / Polymetric Deferral** | All `sp16-atlas` Layer 1 survival invariants (`H-05`, `ERR-11`, `ERR-12`, `INV-MS-BL`, `INV-MS-WDG`, `DSI-DEADLOCK`, `RED-01/02/08/09`, `CDC-SPI-32`, `POWER-RX5`, `Trap C`, `bootmenu 1.3.0 rc=76`) are mandatory across all PRs. **`XFADER` Two-Layer**, **Polymetric Track Length (`Hold TRACK + STEP 1..16` + `BAR 1..4` engine/model `1..64` steps)**, and performance extras (`XY FX`, `MUTE LATCH`, editable Track Names, numeric Peak dB) are scoped to dedicated follow-up Phase D (`PR-TWL-10`) so `PR-TWL-03` remains strictly UI/surface-scoped without touching `src/model/` or `src/engine/`. |

---

## 4. State Machines & Physical Surface Truth

### 4.1 `SceneView` & Pad Ownership State Machine (`INV-TWL-02`, `INV-TWL-03`)

```text
                [SCENE] or double [BACK]
   ┌──────────────────────────────────────────────────┐
   ▼                                                  │
┌───────────────────────────┐   Pad N (normal mode)   ┌───────────────────────────────┐
│ State 0: SceneView Global │ ──────────────────────► │ State 1: SceneView Captured   │
│ Pads 1..16 -> Scenes 1..16│                         │ Focused: R_N (left)           │
│ PATTERN+STEP -> All 16x16 │ ◄────────────────────── │ Pads 1..16 -> Tracks 1..16    │
└───────────────────────────┘   [BACK] or [SCENE]     │ PATTERN+STEP -> Scene R_N     │
   │ ▲                                                └───────────────────────────────┘
   │ │ [PADMODE MUTE]: Pads toggle Scene Mute            │ ▲           │
   │ │ (no screen transition)                            │ │ [BACK]    │ Pad M (normal mode)
   ▼ │                                                   ▼ │           ▼
┌───────────────────────────┐                         ┌───────────────────────────────┐
│ MuteOverlay (Layer 1)     │                         │ TrackView (R_N › T_M)         │
└───────────────────────────┘                         │ Pads 1..16 = 100% Perf Free   │
                                                      │ (TRACK / MUTE / SLICE / SCALE)│
                                                      │ PATTERN+STEP -> Track (N, M)  │
                                                      └───────────────────────────────┘
```

### 4.2 3-Scope Pattern Switching State Machine (`INV-TWL-04`)

1. **`Idle`:** Sequencer reads `activePattern[r][t]` for each cell `(r, t)`.
2. **`PatternArmed` (`PATTERN` held or `PATTERN` screen active):** `STEP 1..16` RGB LEDs reflect the resolved scope:
   - **Global (State 0):** step `p` shows `Active` if all cells match `p`, `Mixed/Populated` if any track has events in `p`, `Empty` otherwise.
   - **Scene (State 1):** step `p` reflects Scene `R_N` tracks `0..15`.
   - **Track (`TrackView`):** step `p` reflects single cell `(R_N, T_M)`.
3. **`PatternQueued`:** Pressing `STEP p` sets `queuedPattern[r][t] = p` for the target scope cells (`256 B` atomic array). If `PatternQuantize == Off` or transport is stopped, transition commits immediately on the next `64`-frame block; otherwise LED `STEP p` pulses until the quantization boundary (`Step` / `Beat` / `Bar` / `Pattern`).
4. **`Commit`:** `Engine::processBlock()` step 5 atomically copies `queuedPattern[r][t] → activePattern[r][t]` and clears `queuedPattern[r][t] = 0xFF` without clicks or sample-voice drops.

### 4.3 Sealed v4.4 3-Modifier Hardware Matrix (`SCENE` / `PATTERN` / `TRACK`)

> **Rejected Alternative (`SHIFT + PATTERN + STEP 1..16`):** The alternative review suggestion to bind `SHIFT + PATTERN + STEP 1..16` to scene/track pattern switching was **formally rejected**. Preserving `SHIFT + PATTERN` = `Pattern Length` (`A p.89`) maintains stock muscle memory while keeping live 3-scope switching on faster 2-button `Hold PATTERN + STEP 1..16` ergonomics.

| Modifier | Gesture / Chord | Exact Hardware, LED & Navigation Behavior |
| :--- | :--- | :--- |
| **`SCENE`** | **`Clean Tap SCENE`** | Opens/toggles `SceneView` (`4×4 \| 4×4`; `State 1 → State 0 Global`). |
| **`SCENE`** | **`Hold SCENE + PAD S`** *(1st pad)* | Calls `setPadsSilent(true)` (zero PA trigger); pad LEDs flip live from 16 Scenes → 16 Tracks of `S`. On release without a 2nd pad: if currently in `MixerScreen v2`, stays in Mixer and loads Scene `S`'s 16 tracks (**Layer 2**); on any other screen, opens `SceneView` **State 1 (`focusedScene = S`)**. |
| **`SCENE`** | **`Hold SCENE + PAD S → PAD T`** *(2nd pad while holding `SCENE`)* | Direct silent jump to `TrackView (R_S › T_T)`. |
| **`SCENE`** | **`Hold SCENE + STEP 1..16`** | Quantized Scene Launch (`1..16`) without leaving current screen. |
| **`SCENE`** | **`SHIFT + SCENE`** | Opens `SceneManager`. |
| **`PATTERN`** | **`Clean Tap PATTERN`** | Toggles Contextual Pattern Editor (`Track Pattern` in `TrackView`; `Sequence` / `Scene Patterns` in `SceneView`). |
| **`PATTERN`** | **`Hold PATTERN + STEP 1..16`** | Instant 3-scope quantized Pattern Switch (`Global` / `Scene N` / `Track M`) — Option A. |
| **`PATTERN`** | **`Hold PATTERN + PAD S`** *(1st pad = Scene `S`)* | Silent pads (`setPadsSilent(true)`), pad LEDs flip live to 16 Tracks of `S`; releasing without a 2nd pad opens stock `SequenceScreen` (`SEQ`) for Scene `S`. |
| **`PATTERN`** | **`Hold PATTERN + PAD S → PAD T`** *(2nd pad = Track `T`)* | Pad LEDs flip live to 16 Patterns of `(S, T)`; releasing without a 3rd pad opens Track Pattern Editor for `(S, T)` with all 16 patterns ready to select & edit. |
| **`PATTERN`** | **`Hold PATTERN + PAD S → PAD T → PAD P`** *(3rd pad = Pattern `P`, without releasing)* | Instant **3D teleport** directly to `(R_S › T_T › P_P)`. |
| **`PATTERN`** | **`SHIFT + PATTERN`** | `Pattern Length` (`STEP 1..16` + `BAR 1..4`, stock `A p.89`). |
| **`PATTERN`** | **`SHIFT + PATTERN + PAD M`** | `Clear Triggers` (moved safely off bare `PATTERN + PAD` to prevent accidental wipes during the 3-step cascade). |
| **`TRACK`** | **`Clean Tap TRACK`** | Returns pads to `PadMode::Track` (Play). |
| **`TRACK`** | **`Hold TRACK + PAD M`** | **Silent Track Select** (`setPadsSilent(true)`, zero PA trigger). |
| **`TRACK`** | **`Hold TRACK + STEP 1..16` (+ `BAR 1..4`)** | **Polymetric Track Length (`1..64` steps independent per track)** *(engine/model support scoped cleanly in dedicated atomic follow-up PR / Phase D `PR-TWL-10` so `PR-TWL-03` stays clean without touching `src/model/` or `src/engine/`)*. |
| **`TRACK`** | **`SHIFT + TRACK`** | `Live Sampling` (`A p.89`). |

### 4.4 Physical Hardware Control Mapping (`src/hal/Controls.h` `APP_HAL_CONTROLS`)

Note: Physical SP-16 hardware has **no dedicated `FX` or `MIXER` hardware buttons**. Every navigation path maps strictly to real `APP_HAL_CONTROLS` events:

| Physical Control | `SceneView` (State 0) | `SceneView` (State 1, `R_N`) | `TrackView` (`R_N › T_M`) | `MixerScreen v2` (`HOME`) | `DeviceView` (`DEVICES`) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **`SCENE`** | Focus `SceneView` (keep State 0) | Return to State 0 (Global) | Return to `SceneView` State 1 (`R_N`) | Switch to `SceneView` (restore State) | Switch to `SceneView` |
| **`HOME`** | Open `MixerScreen v2` (Layer 1) | Open `MixerScreen v2` (Layer 2 `R_N`) | Open `MixerScreen v2` (Layer 2 `R_N`) | Toggle **Layer 1 ↔ Layer 2** | Open `MixerScreen v2` |
| **`BACK`** | No-op (at root) | Return to State 0 | Return to `SceneView` State 1 (`R_N`) | Pop back to previous screen | Pop back (`TrackView` / `Mixer`) |
| **`PAD 1..16`** | Select Scene `N` → State 1 (or Mute Scene if `PADMODE MUTE`) | Enter `TrackView (R_N › T_M)` (or Mute Track if `PADMODE MUTE`) | **100% Performance Free** (`TRACK`/`MUTE`/`SLICE`/`SCALE`) | Performance on focused Rack/Track (or Mute if `PADMODE MUTE`) | Performance on focused Track |
| **`SCENE + PAD S (→ PAD T)`** | Hold + `S`: silent LED flip (`16 Scenes → 16 Tracks`); release = State 1; `→ T` = `TrackView (R_S › T_T)` | Same silent chorded jump (`→ TrackView`) | Same silent chorded jump (`→ TrackView`) | Release after `PAD S` stays in Mixer & loads Scene `S` **Layer 2**; `→ T` = `TrackView` | Same silent chorded jump (`→ TrackView`) |
| **`PATTERN + PAD S (→ T → P)`** | Hold + `S`: `SEQ` (`S`); `→ T`: Track Pattern `(S,T)`; `→ P`: 3D teleport `(R_S›T_T›P_P)` | Same 3-step silent cascade | Same 3-step silent cascade | Same 3-step silent cascade | Same 3-step silent cascade |
| **`TRACK + PAD M`** | Silent Track Select (`setPadsSilent(true)`, zero PA trigger) | Silent Track Select (`setPadsSilent(true)`) | Silent Track Select (`setPadsSilent(true)`) | Silent Track Select (`setPadsSilent(true)`) | Silent Track Select (`setPadsSilent(true)`) |
| **`PATTERN + STEP 1..16`** | Switch/Queue Pattern **Global (`16×16`)** | Switch/Queue Pattern **Scene `R_N`** | Switch/Queue Pattern **Track `(R_N, T_M)`** | Scope follows focused Layer (Rack / Track) | Scope follows focused Chain owner |
| **`STEP 1..16`** | Step status / quick launch | Active pattern step indicator | Step sequencer edit (`Trig` / P-locks) | Mute/Select strip index `1..16` | Device Slot quick focus (`1..6`) |
| **`KNOB 1..6`** | Macro / Scene Vol / Send / Tempo | Rack Vol / Pan / Send A/B / Launch | Bound module / Device preview strip | Strip Bank (`Vol/Pan/SendA/SendB`) | Active Device Page (`P1/P2` 6 params) |
| **`SELECTOR / PUSH`** | Scroll/Confirm Scene `R_N` | Scroll/Confirm Track `T_M` | Focus module / Confirm action | Select strip / Toggle Layer | Select Device / Open `+ Add` / Algo |
| **`STRIP` (`AD7147`)** | `Pitch` / `Repeat` / `User1-2` | `Pitch` / `Repeat` / `User1-2` | `Pitch` / `Repeat` / `User1-2` | `User1-2` macro | Macro-assigned Device parameter |

---

## 5. UI Specifications (`1280×768` lpx / `800×480` px)

### 5.1 `ContextBar` Redesign (`y = 40..136 lpx`, `ctlY = 52`, `ctlH = 72`, `4 lpx` Grid)

All UI rectangles remain integer multiples of `4 lpx` (`gui::layout::onGrid()`, `Layout.h`). Legacy `slotC` (`SCENE`/`PATTERN`) and `TRACKS` are removed:

| Slot | Rect (`x, y, w, h` in lpx) | Label / Readout | Action on Tap |
| :--- | :--- | :--- | :--- |
| **`slotProject`** | `16, 52, 96, 72` | `PROJECT` (at root) / `↩ BACK` (nested) | Opens `project` hub or pops `Navigator` |
| **`slotTempoQ`** | `120, 52, 240, 72` | `TEMPO · Q` (`128.0 · Q 1/16`) | Opens unified `bpmQuantize` popup (BPM + Swing + Pad/Rec/Pattern/Scene Launch Q) |
| **`slotPos`** | `368, 52, 160, 72` | `POS` (`01:02:04` + Sync/Link badge) | Resets/taps beat phase or opens Sync quick view |
| **`slotDevices`** | `536, 52, 360, 72` | `🎛 DEVICES (N)` + Scope (`R03 › T05` / `RACK 03` / `MASTER`) + mini GR | Opens or toggles Ableton-style **`DeviceView`** for current focus |
| **`slotSong`** | `904, 52, 176, 72` | `SONG` | Opens Two-Layer Song / Arranger view (replacing `ARRANGER`) |
| **`slotUtility`** | `1088, 52, 176, 72` | `UTILITY` | Opens `utility` settings hub |

### 5.2 `SceneView` (`SCENE`, Dual `4×4 | 4×4` Matrix)

- **Left Matrix (`x = 16..632`, `4×4` Tiles):** `R01..R16` showing Scene Index + Name, Colour bar, Active Pattern badge (`P01..P16` or `*` mixed), mini stereo VU meter, Mute/Solo pills, and capture outline on selected `R_N`.
- **Right Matrix (`x = 648..1264`, `4×4` Tiles):** `T01..T16` of captured `R_N` showing Track Index + Name, Type badge (`SMPL`/`THRU`/`MIDI`/`AS-1`/`PLGN`), Active Pattern (`P04`), mini activity meter, and Mute/Solo state. Tapping or pressing `Pad M` enters `TrackView (R_N › T_M)`.
- **Contextual `KnobStrip` (`EDIT` / `SHIFT`):** `SceneView` exposes contextual `KnobStrip` actions switching cleanly between `SCENE nn` (Scene-level edit/copy/delete) and `R_N › T_M` (Track-level edit/copy/delete) based on active focus and `EDIT`/`SHIFT` modifier state.

### 5.3 `MixerScreen v2` (`HOME`, 2-Level Hierarchical Mixer)

- **Header Toggle Pill:** Instant `[LAYER 1: RACKS & BUSES]` ↔ `[LAYER 2: RACK N TRACKS]` switch (plus `HOME` key press).
- **Layer 1 View:** `16` Rack strips (`R01..R16`, paged or dual-bank `1..8` / `9..16`) + fixed right-hand **`SEND A`**, **`SEND B`**, and **`MAIN`** bus strips.
- **Layer 2 View:** `16` Track strips of focused Rack `R_N` + fixed right-hand **`RACK N BUS`** strip.
- **Per-Strip Elements:** Logarithmic dB fader, Peak/RMS stereo meter, **mini Gain Reduction (GR) bar** (fed by first compressor/limiter in strip's `DeviceChain`), Pan bar, Mute/Solo buttons, Send A / Send B dials, Output Assign badge (`M`, `1-2`, `3-4`, `5-6`, `7-8`), and **tappable Device Chain summary chip** (`[3]`, opens `DeviceView` directly on that strip).

### 5.4 `TrackView` & Ableton-Style `DeviceView`

1. **`TrackView` (`02_track_menu.png` evolved):** Preserves identity header (`[R03 › T05 | SMPL]`), `MOTION REC` / `LIVE SAMPLING` / `BROWSE` / `SAMPLING/EDIT` actions, contextual **`COPY TO TRACK`** / **`COPY TO SCENE`** / **`DELETE`** actions (`PR-TWL-03B`), `PLAYBACK` + `AMP ENV` + `LFO` cards, and bottom `SEQUENCE 1..16` / `MOTION LANES`. The central `FX1 + FX2 + MIXER` region transforms into the **Live Device Chain Preview Strip**: horizontal mini-cards (`IN → [●EQ8 ~] → [●Comp GR] → [●MultiDly] → [+Add] → 🎛`) with 1-tap bypass and tap-to-open `DeviceView`.
2. **`DeviceView` (Ableton-Style Horizontal Carousel):**
   - Scope breadcrumb tabs (`TRACK` | `RACK BUS` | `SEND A` | `SEND B` | `MASTER`) + `IN` / `OUT` meters.
   - Horizontal chain cards (`<= 6` Track/Master, `<= 4` Rack/Send) with Bypass, Reorder (`←` / `→`), Delete, `+ Add Device`, integrated Algorithm selector (`MultiDelay`/`MultiReverb`/`Saturator`), Preset badge (`*` dirty state), and per-card GR/level bar.
   - Expanded interactive GPU view (`GlesRenderer` VBO ring `<= 768 KiB` in `SZ_16M` + `/dev/fb1` meter overlay): live **FFT spectrum + filter curve** for `ParametricEQ` (non-RT SPSC ring tap), **GR history + transfer curve** for `StudioComp`, **ZDF frequency curve** for `AutoFilter`, and clear `P1`/`P2` pagination across `KNOB 1..6` + Touch Strip macro assignment.

### 5.5 Contextual Deep Copy/Paste/Delete & `CopyTargetPopup` (`PR-TWL-03B`)

- **Atomic Domain Operations (`src/domain/SceneOps.*`):**
  - `copyTrackTo(p, srcS, srcT, dstS, dstT, withSeq)` — deep-copies track settings, `DeviceChain`/FX slots, plugins, and optionally sequence triggers/P-locks (`withSeq`) while synchronizing `Scene::trackPatterns[dstT]` inside a single atomic `edit::CommandGroup` (**1-step Undo/Redo**).
  - `copyTrackToScenes(p, srcS, srcT, sceneMask16, withSeq)` — broadcasts a track across an arbitrary 16-bit scene mask (`ALL SCENES` or `4×4` subset) in one atomic `edit::CommandGroup`.
  - `copySceneTo(p, srcS, dstS)` — deep-copies all 16 tracks, `RackBus` states, `scenePattern`, and `trackPatterns[0..15]` atomically.
- **CLAP Live Parameter Snapshot Isolation:** Prior to copying, `PluginHost::snapshotTrackStates(s, t)` / `snapshotSceneStates(s)` captures live unsaved CLAP parameters into the content-addressed `StateStore` so clones recall exact live state and remain isolated by hash.
- **Safety & UX Guards:**
  - **`AnalogFilterSlot` (`RED-01` / `ERR-11`) Exclusivity Sanitizer:** Cloning a track that owns the Prophet-6 `AnalogFilterSlot` disables/bypasses AFS on the clone with an explanatory toast (`maxActive = 1` project-wide).
  - **`unsavedTake` Guard:** Attempting to copy or delete over a track holding an unsaved live-sampling take triggers an explicit non-blocking toast instead of a silent `false` return.
  - **Future `PR-TWL-04` Hook:** When `DeviceChain` sidechain routing lands in `PR-TWL-04`, copy/paste invokes anti-cycle sanitization to clear or re-validate stale/cyclic `SidechainSource` edges on cloned tracks/scenes.
- **UI Surfaces (`4 lpx` Grid Aligned):**
  - `SceneView` `KnobStrip` (`EDIT` / `SHIFT` contextual `SCENE nn` vs `R_N › T_M`), `TrackView` `COPY TO TRACK` / `COPY TO SCENE` / `DELETE`, and `CopyTargetPopup` (`4×4` multi-select matrix + `ALL SCENES` toggle + `INCLUDE SEQ: ON/OFF` switch).

---

## 6. `DeviceChain` & Studio DSP Catalog (`C++20` + `ARM NEON` + `FPSCR.FZ|DN`)

### 6.1 Universal `DeviceChain` Contract

- **4 Scopes:** `Track` (`<= 6`), `RackBus` (`<= 4`), `SendA`/`SendB` (`<= 4`), `Master` (`<= 6`).
- **Supported Device Classes:** `8` Native Studio DSP Devices (§6.2), External `CLAP` Effects (`sp16plugins` SPEC 0.2), and `AnalogFilter` (Prophet-6 exclusive singleton, `RED-01` / `ERR-11`).
- **Parameter & Modulation Contract:** Every native device exposes `<= 12` parameters organized in `1` or `2` pages of `6` encoders (`base::kKnobs = 6`), full step P-lock support (`LockSlot`), LFO/Motion targetability, and deterministic `PresetFiles` persistence.

### 6.2 Native Studio DSP Device Specifications

| # | Device | DSP Architecture & Algorithms | Encoder Pages (`6` Knobs/Page) | CPU Budget (`128×3`, Cortex-A9) |
| :-: | :--- | :--- | :--- | :---: |
| 1 | **`StudioComp`** | Peak / RMS / Opto detector, log-domain smoothing, **real external Sidechain bus** (any Track, Rack Bus, or `LINE IN`/USB, DAG-validated), SC filter (**HPF / LPF / BP + `Listen`**), Soft/Hard Knee, Auto-Release, Lookahead (`0`/`2 ms`), parallel **Dry/Wet**, live GR + input/SC telemetry. | **P1:** Threshold, Ratio, Attack, Release, Makeup, Dry/Wet<br>**P2:** SC Source, SC Filter Freq/Type, SC Listen, Mode, Knee, Auto-Rel | `<= 0.8%` (idle `0%`) |
| 2 | **`ParametricEQ`** | **EQ-5 / EQ-8** zero-zipper **TPT/SVF** biquad/topology filters, **Stereo** and **Mid/Side** per-band routing, `12`/`24`/`48 dB/oct` Low/High-Cut, Shelves, Bell, Notch + non-RT SPSC ring tap for **live FFT** in `DeviceView`. | Band Selector `1..8`: Enable/Solo, Shape, Channel (`St`/`M`/`S`), Freq, Gain, Q + Global Gain | `<= 0.9%` (`5B`) / `<= 1.3%` (`8B`) |
| 3 | **`AutoFilter`** | **Zero-Delay Feedback (ZDF)** SVF (`12 dB`) + saturated Ladder (`24 dB`) (`LP`, `HP`, `BP`, `Notch`), Drive, Envelope Follower (input or DAG-safe SC bus), BPM-synced LFO. | **P1:** Cutoff, Resonance, Shape, Drive, Env Amt, Dry/Wet<br>**P2:** LFO Rate, LFO Amt, LFO Shape, Env Atk/Rel, SC Source | `<= 0.7%` |
| 4 | **`Saturator`** | 6 shaping curves (**Soft Clip**, **Analog Tape**, **Warm Tube**, **Wavefold**, **Bit/Digital Clip**, **Sine Fold**), Tilt EQ, DC-blocker, **`2×` polyphase NEON Oversampling**, Dry/Wet. | Drive, Curve (`1..6`), Tone/Tilt, Output Comp, OS `1×/2×`, Dry/Wet | `<= 0.6%` (`1×`) / `<= 1.5%` (`2×`) |
| 5 | **`MultiDelay`** | Unified multi-algorithm engine (**6 modes**, `~10 ms` clickless crossfade on preallocated workspace): **`Digital Clean`**, **`Tape / Space Echo`** (multi-head, saturation, wow/flutter), **`BBD Analog`**, **`Ping-Pong`**, **`Multi-Tap Rhythmic`** (`1/4 + 1/8d + 1/16`), **`Dub / Pitch`** (feedback pitch/shimmer shift); feedback **HPF/LPF**, BPM Sync/ms, Ducking, **Freeze**. | **P1:** **Algorithm (`1..6`)**, Time/Div (Sync), Feedback, HPF, LPF, Dry/Wet<br>**P2:** Tap/Ratio/Spread, Drive, Mod/Wow, Ducking, Ping-Pong/Freeze, Output | `<= 0.8%–1.1%` (idle `0%`) |
| 6 | **`MultiReverb`** | Unified multi-algorithm engine (**6 modes**, FDN-8 / Dattorro / NEON allpass networks, `~10 ms` clickless crossfade): **`Room`**, **`Plate (Dattorro)`**, **`Hall (FDN-8)`**, **`Spring`**, **`Shimmer`** (octave feedback pitch-shift), **`Dark Warehouse`**; Pre-Delay, Damping, Mod, Lo/Hi-Cut, Internal Ducking, **Freeze**, `-90 dBFS` idle-sleep. | **P1:** **Algorithm (`1..6`)**, Decay, Pre-Delay, Size/Diffusion, Tone/Damping, Dry/Wet<br>**P2:** Mod Depth/Rate, Low Cut, High Cut, Internal Duck, Freeze, Stereo Width | `<= 1.8%–2.6%` (idle `0%`) |
| 7 | **`Utility`** | Gain (`-inf..+24 dB`), **Stereo Width (`0..200%`)**, **Bass Mono** (`On` + `50..250 Hz` crossover), Phase Invert `L`/`R`, Balance, DC Filter, Mute. | Gain, Width, Bass Mono On/Freq, Balance, Phase L/R, Mute | `<= 0.2%` |
| 8 | **`MasterLimiter`** | Optional pre-**Soft-Clipper** + **`1.5 ms` Lookahead Limiter**, optional True-Peak (`4×` OS) detection, Ceiling (`-0.3 dBFS`), Auto/Manual Release, GR + short-term LUFS meter. | Gain/Push, Ceiling, Release, Clip Amt, Link, Bypass | `<= 0.9%` on Master |

---

## 7. Measured Hardware, Memory & Real-Time Budgets

Anchored against `sp16_hardware_query(live_limits)` and baseline `6488b84e` / `857de9c`:

| Resource / Metric | Measured Baseline (`v0.0.1`) | `SP16:LIVE` v4.2 Target (`128×3` @ `44.1 kHz`) | Guard / Enforcement Mechanism |
| :--- | :---: | :---: | :--- |
| **Total Process RSS** | `93.5 MB` | **`< 300 MB`** | `SamplePool <= 150 MB`, `DevicePool <= 40 MB`, `Role::Stream` streaming (`PR-04`) |
| **Locked Memory (`mlock`)** | `48.9 MB` | **`<= 128 MB`** | Surgical `mlock` / `MCL_CURRENT` only (`ERR-12`); **never `MCL_FUTURE`** |
| **VRAM Contiguous (`SZ_16M`)** | `<= 9.64 MB` (`768 KiB` VBO) | **`<= 10.5 MB`** (`<= 768 KiB` VBO) | `RGB565` + `GL_ALPHA` glyphs, `3`-slot VBO ring, `0` per-frame GPU allocs (`RED-02`) |
| **Core 1 (`audio`, `FIFO 80`) `S0` Idle** | `8.6%` (pre-`PR-03`) | **`<= 2.0%`** | `-90 dBFS` Idle-Sleep bitmasks (`activeScenesMask`, `activeTracksMask[16]`) |
| **Core 3 (`dsp`, `FIFO 79`) `S0` Idle** | `0.8%` | **`<= 0.2%`** | Absolute `ForkJoin` wake skip when `maskB == 0` (`H-7`) |
| **Core 1 (`audio`) `S2` Heavy Load** | — | **`<= 70%`** (`DspBudgetGovernor` warn `80%`) | Greedy ForkJoin rack balance, Shared Sends A/B, NEON inner loops, `FPSCR 0x63000010` |
| **Core 0 (`UI / GLES2`) `S2` @ `60 FPS`** | `6.8%` | **`<= 25%`** | Branchless shaders, scissor damage tracking, `/dev/fb1` meter overlay |
| **ALSA Period & Burn-In Stability** | `128×3` (`H-2`) | **`128×3`, `0` XRUNs over `30 min S2`** | Unlinked Triple-SSI `MMAP_INTERLEAVED`, `RED-09` teardown, `0` `FAT-fs` errors (`H-1`) |

---

## 8. Dual-Track Branching & Prioritized Atomic PR Roadmap (`PR-TWL-00` .. `PR-TWL-10`)

### 8.1 Dual-Track Branching Policy (`main` BASE vs `two-layer` TWL)

| Branch | Nightly Channel | Architecture Track | Scope & Active PR Sequence |
| :--- | :--- | :--- | :--- |
| **`main`** | **`nightly`** | Classic **BASE** (`freesp16 v2` single-active-scene) | Stable baseline releases and classic non-Two-Layer maintenance |
| **`two-layer`** | **`nightly-twl`** | **`SP16:LIVE` Two-Layer (`TWL`)** | `PR-TWL-01` → `PR-TWL-02` → `PR-TWL-03` → `PR-TWL-03B` → `PR-TWL-04` .. `PR-TWL-10` |

### 8.2 Atomic PR Sequence (`PR-TWL-00` .. `PR-TWL-10`)

| PR ID | Priority / Phase | Title & Exact Scope | Dependencies | Exit Certification Gate |
| :--- | :--- | :--- | :---: | :--- |
| **`PR-TWL-00`** | **Wave 0 (Inception)** | **Spec-First Seal:** `PRD-SP16-LIVE-V4.md`, `USER-WORKFLOW-MATRIX.md`, `ADR-TWL-01..04`, `THREAT-MODEL-V4.md`, `SPEC-TO-TEST-MATRIX-V4.md`, path-scoped `AGENTS.md`. | Fase A Draft PR isolated | All Wave 0 specs sealed, 0 placeholders, `INV-FW-03 = 0` |
| **`PR-TWL-01`** | **P0 (Backend Model)** | **Two-Layer Model, Edit Commands & Serialization:** `Project` → `16 Racks` → `16 Tracks`, `activePattern[16][16]` + `queuedPattern[16][16]`, `.sixteen` v2 + `.prj`/v1 upgrader, `H-1` `AtomicWriter` resilience. | `PR-TWL-00` | Host `ctest` 100%, `ASan/UBSan` clean, roundtrip & corrupt-file fuzzing |
| **`PR-TWL-02`** | **P0 (Backend Engine)** | **Two-Layer `16×16` Engine, `GlobalVoicePool(48)` & `ForkJoin`:** Multi-rack audio graph, `activeScenesMask`/`activeTracksMask[16]` `-90 dBFS` idle-sleep, `Core 1 + Core 3` greedy rack scheduling, 3-scope quantized pattern switcher, 2-level Mixer engine buses. | `PR-TWL-01` | `APP_RT_CHECKS=ON`, `S0 C1 <= 2%`, `S0 C3 <= 0.2%`, `S2 C1 <= 70%`, `0` XRUNs |
| **`PR-TWL-03`** | **P1 (UI & Surface — Fase B2)** | **UI Redesign & Sealed v4.4 3-Modifier Matrix:** `ContextBar` (`PROJECT/↩`, `TEMPO·Q`, `POS`, `DEVICES`, `SONG`, `UTILITY`), `SceneView 4×4\|4×4`, `MixerScreen v2` (`HOME`), `TrackView` Chain Preview Strip, and `SCENE`/`PATTERN`/`TRACK` chords (zero `src/model/` or `src/engine/` edits). | `PR-TWL-02` | `Layout::onGrid()` 100%, `SoftRasterizer` `800×480` snapshots, Wire-to-Glass E2E, `Core 0 <= 25%` |
| **`PR-TWL-03B`** | **P1 (Contextual Copy/Delete)** | **Contextual Deep Copy/Paste/Delete (`3f7cc213`):** `SceneOps::copyTrackTo`/`copyTrackToScenes`/`copySceneTo` (`CommandGroup`), `PluginHost` `StateStore` snapshots, `AnalogFilterSlot` exclusivity sanitizer, `unsavedTake` toast guard, `SceneView` `KnobStrip`, `TrackView` copy/delete & `CopyTargetPopup`. | `PR-TWL-03` | 1-step Undo/Redo bit-parity, CLAP hash isolation, AFS sanitizer tests, `Layout::onGrid()` 100% |
| **`PR-TWL-04`** | **P1 (DSP Infra & `DeviceView`)** | **Universal `DeviceChain`, `DevicePool` + `RetireQueue`, `DeviceView`, Prophet-6 & CLAP:** 4-scope chains (`6/4/4/6`), lock-free `DevicePool` (`<= 40 MB`), Ableton-style `DeviceView`, `.prj`/v1 `FX1/FX2` migration, exclusive `AnalogFilterSlot`, CLAP host, and **sidechain anti-cycle sanitization hook on copy/paste**. | `PR-TWL-03B` | `0` RT allocs, Prophet-6 exclusive tests, CLAP isolation, copy/paste SC anti-cycle hook, `sp16_safety_preflight = PASS` |
| **`PR-TWL-05`** | **P1 (Studio DSP Pack 1)** | **Studio DSP Dynamics & Filter Suite:** `StudioComp` (Peak/RMS/Opto + real external SC + topological anti-cycle DAG + HPF/LPF/BP + `Listen` + GR), `ParametricEQ` (EQ-5/8 TPT/SVF + M/S + SPSC FFT tap), `AutoFilter` (ZDF SVF/Ladder + SC). | `PR-TWL-04` | `qemu-arm` NEON bit-parity, `FPSCR.FZ\|DN` traps = 0, DAG cycle rejection tests, CPU budgets met |
| **`PR-TWL-06`** | **P1 (Studio DSP Pack 2)** | **Studio DSP Color & Master Suite:** `Saturator` (curves + `2×` polyphase NEON OS), `Utility` (Width + Bass Mono), `MasterLimiter` (Soft-Clip + `1.5 ms` lookahead + True-Peak + LUFS). | `PR-TWL-04` | `qemu-arm` NEON parity, True-Peak ceiling guard, `APP_RT_CHECKS=ON` |
| **`PR-TWL-07`** | **P1 (Studio DSP Pack 3)** | **Studio DSP Spatial & Time Suite:** `MultiDelay` (**6 algorithms**, `~10 ms` crossfade), `MultiReverb` (**6 algorithms**, `~10 ms` crossfade, `-90 dBFS` idle-sleep). | `PR-TWL-04` | Clickless hot-swap verified (`<= -60 dB` transient delta), idle-sleep `0%`, `0` RT allocs |
| **`PR-TWL-08`** | **P2 (Governor, NEON & HW)** | **`DspBudgetGovernor` (`75%/80%/85%`), `FPSCR.FZ\|DN`, `qemu-arm` NEON Parity & HW Guardrails:** Hysteresis protection, `SZ_16M` VRAM `<= 10.5 MB` (`<= 768 KiB` VBO), `RSS < 300 MB`, `mlock <= 128 MB`, `sp16_safety_preflight = PASS`. | `PR-TWL-05..07` | Hysteresis & `0` XRUN under overload, `FPSCR = 0x63000010` verified, `ERR-12`/`H-05`/`INV-MS-BL` clean |
| **`PR-TWL-09`** | **P3 (Forensic QA)** | **L0–L4 Forensic Certification, Chaos & Red Team:** `craftsman_scan_mocks` (`0`), `llvm-cov`/`gcov` vs `SPEC-TO-TEST-MATRIX-V4.md`, Boundary Fuzzing, `100% (N/N)` Mutants Killed, Megasonda `v5.1` `30 min S2` + Device Chains `0` XRUNs, `ATLAS-SYNC`. | `PR-TWL-01..08` | `100%` tests, `N/N` Mutants Killed, `INV-FW-03 = 0`, `ATLAS-SYNC` complete |
| **`PR-TWL-10`** | **Post-Two-Layer (Fase D)** | **`XFADER` Two-Layer & Performance Extras:** Native Scene A ↔ Scene B / Macro morph `XFADER`, `XY FX` over `DeviceChain`, **Polymetric `TRACK LENGTH` (`1..64` steps independent per track via `Hold TRACK + STEP 1..16` + `BAR 1..4` engine/model support)**, `MUTE LATCH`, editable Rack/Track names, numeric Peak dB readouts in Mixer v2. | `PR-TWL-09` merged to `two-layer` | CI `7/7` green + physical burn-in without RT regression |
