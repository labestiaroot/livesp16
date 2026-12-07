# Product Requirements Document (PRD): `SP16:LIVE 0.0.1` (`0.0.1-dev`) — Two-Layer Multi-Rack Concurrent Engine

> **Document ID:** `PRD-SP16-LIVE-V5-MULTIRACK` · **Product Version:** `SP16:LIVE 0.0.1` (`0.0.1-dev`, Two-Layer Multi-Rack OS, `two-layer @ 7d9be148`, `PR #38`) · **Wave:** `Wave 0 (Inception & Spec-First)`
> **Draft Revision Note:** `V4`/`V5` in filenames and Document IDs (`PRD-SP16-LIVE-V5-MULTIRACK`, `ADR-TWL-05`, `PRD-SP16-LIVE-V4`) are historical **specification draft revisions**, NOT product release numbers.
> **Product:** `SP16:LIVE 0.0.1` (`projects/livesp16/`, App ID `org.livesp16.app`, `AGPL-3.0-only`, Pure C++20, **`0% JUCE`**)
> **Hardware Target:** Pioneer DJ TORAIZ SP-16 (`NXP i.MX6Quad` `MCIMX6Q5EYM10AD`, `4× Cortex-A9 @ 996 MHz`, `VFPv3-D32 + NEON`, `1 GiB DDR3` / `1,016,612 KiB`, `0` swap, `Linux 3.0.101-2790-gc248ed7 #4 SMP PREEMPT`, `armel softfp <= GLIBC_2.13`)
> **Atlas Baseline:** `sp16-atlas` Unified Corpus (`58` screens, `42` popups, `92` params, `373` hwXrefs, `19` hardware invariants)
> **Clean-Room & Safety Policy:** `INV-FW-03` (zero dm-crypt key names/bytes, zero RFC 1918 IPs, zero host paths — `${WORKSPACE_ROOT}` only) · `sp16_safety_preflight` mandatory gate

---

## 1. Executive Summary & Multi-Rack Concurrent Vision

`SP16:LIVE 0.0.1` (`0.0.1-dev`) transforms `livesp16` into a deterministic **16 Racks × 16 Instruments Concurrent Live Performance OS** built on **Opción A (`Always-Running + Rack Mute/Solo + Pattern Launch`)**. Instead of switching between mutually exclusive scenes or maintaining 256 redundant nested buses, every populated Rack (`R01..R16`) runs **phase-locked to the master PPQ clock** immediately on `PLAY`, while performers sculpt arrangements live using **Rack Mute/Solo**, quantized **3-scope Pattern Launch**, a **2-level Hierarchical Mixer** with live `rackPeak[16][2]` VU meters, and an Ableton-style `DeviceChain` + Studio DSP engine.

### 1.1 Architectural Paradigm Shift (Two-Layer Draft 4 → Multi-Rack Concurrent Engine for `SP16:LIVE 0.0.1`)

| Dimension | Two-Layer Draft 4 (`V4`) | `SP16:LIVE 0.0.1` (`0.0.1-dev`, Multi-Rack Concurrent) |
| :--- | :--- | :--- |
| **Execution Model** | Hybrid single-scene cursor (`state.scene`) + 256 nested `rackBuses` | **Opción A (`Always-Running`):** Every Rack `R01..R16` with content runs phase-locked on `PLAY`; controlled via **Rack Mute/Solo** & **Pattern Launch** |
| **Rack Bus Topology** | `16` Scenes × `16` `rackBuses` = `256` nested `RackBus` objects (`Scene.h`) | **1:1 Flat Rack Bus (`16` total):** Each Rack `R01..R16` IS its own stereo bus (`volume`, `pan`, `mute`, `solo`, `sendA`, `sendB`, `deviceChain[4]`, `outAssign`) |
| **Project-Global Resources** | Per-scene `sendFx`/`masterFx` + `ProjectSettings` | **Strictly Global:** `BPM`, `Send FX` (`4` slots per Send A/B), `Master FX` (`6` slots), `Prophet-6 AFS` (`RED-01`, single exclusive owner) |
| **Choke Groups** | Track-level within active scene | **Per-Rack Choke Groups (`1..8`):** Strictly isolated inside each Rack `R_r` (no cross-Rack choking) |
| **Arranger / Song Mode** | Single `{scene, pattern}` per row (`Section`) | **Multi-Rack Scene Rows:** `{rackMask (16-bit), patternPerRack[16], repeats, bpm}` (Ableton Session scene-row model) |
| **Global `Selector` (`focusedScene < 0`)** | Emits `scene.selectGlobal` audio/state switch (chasing blue/orange borders) | **UI-Only `focusedRack` Cursor:** Zero audio-thread switches; single cursor border; `SelectorPush` focuses Rack (`focusedScene >= 0`) |
| **Physical Surface & `Ext*` Keys** | Relied on unreachable `ExtCopy`/`ExtTap`/`ExtUndo` (`reference=false`) | **100% Real Panel + Touch Surface:** `SceneView v2` contextual rail (`COPY/PASTE/DUP/DEL/UNDO/REDO`) + real panel combos (`TEMPO·Q` / `SHIFT+STRIP MODE`, `SHIFT+REC`) |
| **`.prj` vs `.sixteen` Mode** | Unconditional Two-Layer coercion | **`.sixteen` Native = `LaunchMode::Concurrent`**; **Pioneer `.prj` Import = `LaunchMode::Exclusive` flag preserved** |
| **Memory & CPU SLAs** | `< 300 MB` RSS, `S0 C1 <= 2.0%` | **2-Plane `1,016,612 KiB` DDR3:** Plane A synthetic `S2` `< 120–150 MB` RSS (`~30–40 MB` empty base); Plane B operational `<= 700–720 MB` RSS (`SamplePool` `512 MB` + `64 MB` LRU + `DevicePool`/CLAP `64–128 MB`), **`S0`: `C1 <= 1.5%`, `C3 <= 0.2%`, `C0 <= 5.0%`**, **`S2`: `>= 4` active Racks + Studio DSP @ `0 XRUNs`** |
| **Voice & FX Pools** | `48` shared voices, `170` static FX slots | **`48` shared voices (`GlobalVoicePool`)**, **`64` active Track FX chains (`DevicePool`)** + Rack/Dual Send A/B Pre-Master/Master chains (**`174` logical / `462` physical slots**, `PR #38`) |

### 1.2 Platform Agnosticism & Tenant/Data Partitioning (Invariant #7)

`SP16:LIVE 0.0.1` (`0.0.1-dev`) enforces strict partitioning between **Global Platform Configuration** and **Partitioned Project Data**:
1. **Global Platform Config (`configDir/`, non-project):** Hardware display brightness steps (`{0x13, 0x2c, 0x5b, 0x9e, 0xf8}`), resistive touch affine calibration (`TouchCalibrationFile`), ALSA period buffer (`128×3` factory default, `[32..2048]`), MIDI port routing (`utility.midiPorts`), external controller profiles, library mount points, and `StatusRow` telemetry mode (`OFF / DSP / CPU / BOTH`).
2. **Partitioned Project Bundle (`projects/{name}.sixteen/`):** All 16 Racks, 256 Tracks, 4096 Pattern grids, motion lanes, `DeviceChain` graphs, preset snapshots, Arranger rows, and bundled sample/CLAP states reside exclusively inside the `.sixteen` bundle. Zero hardcoded brands, user names, client domains, Tax IDs, private network addresses, or local host paths exist in `src/`.

---

## 2. Multi-Rack Domain Model & Compatibility (`SP16:LIVE 0.0.1`)

### 2.1 Canonical Hierarchy (`Project → 16 Racks [Stereo Bus] → 16 Instruments`)

```text
Project (Layer 0 — Global Resources)
 ├── ProjectSettings (masterVolume, headphoneVolume, sendA/B returns, masterTempo BPM, swing 0..75%,
 │                    patternQuantize, padQuantize, recQuantize, launchModeDefault)
 ├── SendBus A DeviceChain (max 4 slots) · SendBus B DeviceChain (max 4 slots)
 ├── MasterBus DeviceChain (max 6 slots)
 ├── AfsOwnership (Prophet-6 singleton: None | Master | Rack(r) | Track(r, t))
 ├── Arrangement (max 999 multi-rack rows: rackMask[16b], patternPerRack[16], repeats, optional bpm)
 ├── SamplePool (content-addressed refs, 512 MB via SamplePool::defaultLimitBytes() + 64 MB LRU undo/preview + Role::Stream for long stems; Plane B <= 700–720 MB RSS)
 └── Racks[16] (Layer 1: R01..R16 — Each Rack IS its own Stereo Bus; zero nested rackBuses[16])
      ├── RackBusState (name, colour 0..15, volume 0..127, pan -64..+64, mute, solo,
      │                 sendA 0..127, sendB 0..127, outAssign, launchMode, launchQuantize)
      ├── Rack DeviceChain (max 4 slots)
      ├── ChokeGroups[1..8] (strictly per-Rack isolation; Rack r Choke k never affects Rack q != r)
      └── Tracks[16] (Layer 2: T01..T16 per Rack — 256 Instruments total)
           ├── TrackIdentity (type: Sample|Thru|Midi|As1|Plugin, name, colour, mute, solo, muteMode,
           │                  chokeGroup 0..8, outAssign, sendA, sendB)
           ├── Producers (Playback, AmpEnv, Lfo, SequencerSettings, SliceSettings, PadScale/MidiScale,
           │              MidiTrack, PluginInstrument)
           ├── Patterns[16] (1..64 steps, P-locks, MotionLanes) + activePattern[16][16], queuedPattern[16][16]
           └── Track DeviceChain (max 6 slots; allocated from 64-chain active Track FX DevicePool)
```

### 2.2 `.sixteen` Native vs Pioneer `.prj` Compatibility

1. **`.sixteen` Native Multi-Rack Schema (`kProjectSchema = 3`, `kSceneSchema = 2`, `LaunchMode::Concurrent`):**
   - Stores flat `Racks[16]` where each Rack owns one stereo `RackBusState` + `DeviceChain[4]` + `Tracks[16]`.
   - Stores `Arrangement::Section` with `rackMask` (`uint16_t`) and `patternPerRack[16]` (`uint8_t[16]`).
   - Legacy `.sixteen` (Draft 1 / Draft 4) bundles upgrade non-destructively: legacy `Scene::rackBuses` collapse onto `R01..R16` unity-or-active bus parameters, `FX1`/`FX2` map to `Track DeviceChain` slots `0`/`1`, `sendFx`/`masterFx` map to Project-Global `Send A`/`Master` slot `0`, and `activePattern[r][0..15]` initializes to `scenePattern`.
2. **Pioneer Stock `.prj` / `.scn` / `.tpkg` Importer (`LaunchMode::Exclusive`):**
   - Imports the 16 stock Scenes into `R01..R16` and **preserves `LaunchMode::Exclusive`** on imported Racks/Project settings.
   - When `LaunchMode::Exclusive` is active on a Rack or imported `.prj`, launching/unmuting Rack `r` via `SCENE + STEP r` or Arranger auto-mutes peer `Exclusive` Racks to preserve 1:1 stock Pioneer performance semantics, while allowing the performer to switch any Rack or Project to `LaunchMode::Concurrent` non-destructively at any time.
3. **Atomic Storage & Fault Guards (`H-1` & `H-9`):**
   - All project writes use `AtomicWriter` (`Mode::Fat`: `.tmp -> fsync -> rename -> fsync(dir)` + `B.commit` journal).
   - Internal eMMC free space `< 256 MB` triggers read-only write protection (`H-9`) prior to opening `.tmp`.

---

## 3. Domain Invariants (`INV-MR-01` .. `INV-MR-16`)

| ID | Invariant Name | Formal Rule & Deterministic Enforcement |
| :--- | :--- | :--- |
| **`INV-MR-01`** | **Always-Running `16×16` Concurrent Engine (`Opción A`)** | Every Rack `R01..R16` with content runs phase-locked to the master PPQ clock on `PLAY`. Focusing, inspecting, or editing any Rack/Track never cuts audio on other active Racks. Performers mix live via **Rack Mute/Solo** and quantized **3-scope Pattern Launch**. |
| **`INV-MR-02`** | **Elimination of `256` Nested `rackBuses`** | Nested `Scene::rackBuses[16]` (`16 × 16 = 256` buses) are permanently removed. Each Rack `R01..R16` IS a single stereo bus (`volume`, `pan`, `mute`, `solo`, `sendA`, `sendB`, `deviceChain[4]`, `outAssign`, `launchMode`, `launchQuantize`), reducing mixer state by 16× and binding Layer 1 1:1 to `R01..R16`. |
| **`INV-MR-03`** | **Muted-Rack Zero-Cost Gate & Phase-Locked Unmute** | When Rack `r` is muted and its post-FX/tail energy decays below **`-90 dBFS`** (`3.16227766e-5f`) for `4` blocks, `activeRacksMask` clears bit `r` so voices, Track FX, and Rack DSP consume **`0%` CPU** (and `Core 3` skips wakeup when `maskB == 0`, `H-7`). Crucially, Rack `r`'s **sequencer PPQ phase remains locked** to the master transport so unmuting enters sample-accurately on the exact musical beat. |
| **`INV-MR-04`** | **Project-Global vs Per-Rack Resource Scope** | `BPM` (master clock), `Send FX` (`4` slots each on Send A / Send B), `Master FX` (`6` slots), and `Prophet-6 AFS` are **Project-Global**. `ChokeGroup (1..8)` is **strictly Per-Rack** (`R_r` choke `k` never cuts `R_q` for `q != r`). |
| **`INV-MR-05`** | **Exclusive `Prophet-6 AFS` Single-Owner Arbitration (`RED-01`, `ERR-11`)** | `AnalogFilter` hardware enforces **`maxActive = 1` project-wide** across three exclusive owner targets: **`Master`**, **`Rack r`**, or **`Track (r, t)`**. Activating a second instance triggers a deterministic `Busy` modal (`In Use by {Owner} — [Cancel] / [Move Here]`) with clickless `256`-sample fade-out handoff. `GPIO5_IO05 (pin 133)` remains `0` permanently; `sendGain = 0.5f`, `returnGain = 2.1672f`, `180°` negate, `DAC7811 [4..3276]` LUT `0x0085d450` + `50 ms` IIR slew. |
| **`INV-MR-06`** | **Arranger / Song Mode Multi-Rack Rows** | Each Arranger row (`Section`) activates a **`rackMask` (`uint16_t`)** + **`patternPerRack[16]`** (`0..15`), plus `repeats` (`1..99`) and optional `bpm` override (Ableton Session scene-row model). Unmasked Racks mute cleanly; masked Racks unmute phase-locked at their assigned `patternPerRack[r]`. |
| **`INV-MR-07`** | **Decoupled `Selector` in Global (`focusedScene < 0`)** | When `focusedScene < 0` (Global `SceneView` State 0), turning `Selector` moves only the UI `focusedRack` cursor (`0..15`) with **zero audio-thread commands** (`scene.selectGlobal` audio switches prohibited), eliminating chasing blue/orange borders. `SelectorPush` focuses `focusedRack` (`focusedScene = r`). |
| **`INV-MR-08`** | **Physical Surface Ownership (`Global` vs `Rack Focused / TrackView`)** | **Global (`focusedScene < 0`):** `MUTE + Pad r` = Rack `r` Mute; `Hold MUTE + Pad r` = Rack `r` Solo; `PATTERN + STEP k` = Global Pattern `k` across all Racks; `Pad r` = Focus Rack `r`. **Rack Focused / `TrackView` (`focusedScene >= 0`):** `MUTE + Pad t` = Track `(focusedRack, t)` Mute; `Hold MUTE + Pad t` = Track `(focusedRack, t)` Solo; `STEP 1..16` edit `(focusedRack, selectedTrack, activePatternFor(focusedRack, selectedTrack))`. Inside `TrackView`, all `16` pads remain 100% performance-free unless `SCENE`, `PATTERN`, or `MUTE` is held. |
| **`INV-MR-09`** | **100% Physical Hardware Reachability (Zero `Ext*` Dependency)** | Every control marked `reference = false` in `src/hal/Controls.h` (`ExtCopy`, `ExtPaste`, `ExtClear`, `ExtUndo`, `ExtRedo`, `ExtTap`, `ExtMixer`, `ExtUtility`, `ExtProject`, etc.) is non-essential. `SceneView v2` provides a contextual touch action rail (`COPY`, `PASTE`, `DUP`, `DEL`, `UNDO`, `REDO`), `ContextBar` provides direct touch targets (`PROJECT/↩`, `TEMPO·Q`, `POS`, `DEVICES`, `SONG`, `UTILITY`), and real panel combos cover hardware shortcuts (`SHIFT + STRIP MODE` → `BPM/QUANTIZE`, `SHIFT + REC` → `UNDO`, `HOME` → `MixerScreen v2`). |
| **`INV-MR-10`** | **`HOME` → 2-Level Hierarchical `MixerScreen v2` & Live `rackPeak[16][2]`** | `EngineFeeds` / `MeterSnapshot` publishes stereo `rackPeak[16][2]` and `rackGrDb[16]` for all 16 Racks concurrently. `HOME` toggles **Layer 1 (`16` Racks + `Send A/B` + `Master`)** ↔ **Layer 2 (`16` Tracks of `focusedRack` + `Rack Bus`)**; `Hold SCENE + Pad r` inside Mixer swaps Layer 2 live to Rack `r`. |
| **`INV-MR-11`** | **3-Scope Quantized Pattern Switching & Option A Cascade** | `activePattern[16][16]` + `queuedPattern[16][16]` (`256 B`) switch sample-accurately in `Engine::processBlock()` step 5 across **Global** (`focusedScene < 0`), **Rack `r`** (`SceneView` State 1), and **Track `(r, t)`** (`TrackView`) via `Hold PATTERN + STEP 1..16`, plus 3-step `Hold PATTERN + PAD S → T → P` 3D teleport. `SHIFT + PATTERN` stays `Pattern Length`; `SHIFT + PATTERN + PAD M` executes `Clear Triggers`. |
| **`INV-MR-12`** | **`48` Shared Voices, `64` Active Track FX Chains & `DspBudgetGovernor`** | `GlobalVoicePool(48)` enforces `48` simultaneous voices across all 16 Racks with 4-tier priority stealing and `16`-sample fadeout. `DevicePool` caps **`64` active Track FX chains** project-wide (**`174` logical / `462` physical slots**: Track `<= 6`, Rack `<= 4`, Dual Global Send A/B Pre-Master `<= 4` each, Master `<= 6`) with `0` RT heap allocs and `RetireQueue(1024)`. `DspBudgetGovernor` warns at **`80%`** and blocks non-critical heavy DSP / `2×` OS at **`85%`** (`0 XRUNs`). |
| **`INV-MR-13`** | **Acyclic Sidechain DAG & Clickless Hot-Swap (`~10 ms`)** | External sidechain routing (`StudioComp`, `AutoFilter`) across Tracks, Racks, Sends, and `LINE IN`/USB is validated by topological sort before commit; direct/transitive cycles are rejected deterministically. DSP algorithm switches (`MultiDelay`, `MultiReverb`, `Saturator`) execute `~10 ms` (`441`-frame) equal-power crossfades on pre-allocated workspaces. |
| **`INV-MR-14`** | **CLAP Out-of-Process ABI Gate & Missing Binary Resilience** | External `.clap` plugins pass out-of-process `Scanner`/`ElfCheck`/`Probe` (`armel softfp <= GLIBC_2.13`) before `dlopen()`. Missing `.clap` files preserve saved `PluginFx` state/IDs as bypassed placeholders; crashing/incompatible `.clap` binaries are quarantined without affecting audio. `FPSCR = 0x63000010` (`FZ \| DN`) enforced on all RT/CLAP entries. |
| **`INV-MR-15`** | **`.prj` `Exclusive` Preservation & Storage Fault Safety (`H-1` / `H-9`)** | Imported Pioneer `.prj` projects preserve `LaunchMode::Exclusive`; native `.sixteen` projects default to `LaunchMode::Concurrent`. Storage errors (`EROFS`, `EIO`, `ENOSPC`, eMMC `< 256 MB`) fail atomically in `AtomicWriter` (`Mode::Fat`) with non-blocking toast, leaving disk, RAM state, and RT audio untouched. |
| **`INV-MR-16`** | **SP-16 Hardware Survival Gate (`sp16_safety_preflight`)** | All Layer 1 invariants (`H-05` never `read()` pins `{5,93,126,133,134,159}`, `ERR-11` pin 133=0, `ERR-12` `MCL_CURRENT` only, `INV-MS-BL` `/dev/backlight` `156:0` `0x40047000` & `fstat` vs `155:0`, `INV-MS-WDG` never open `/dev/watchdog`, `DSI-DEADLOCK` / `RED-09` slave-first ALSA close, `CDC-SPI-32` never `0x40017006`, `POWER-RX5` `RX[5] bit 4` + `Trap C` / `bootmenu rc=76`, `SPI-LED-CLAMP` `TX[1..96] <= 74`, `RED-02` `FBIOPAN_DISPLAY(0,0)`, `INV-FW-03`) are mandatory across all waves. |

---

## 4. State Machines & Physical Surface Truth

### 4.1 Rack Execution & Zero-Cost Gate State Machine (`INV-MR-01`, `INV-MR-03`)

```text
  [Project Load: hasContent == false] ──► Empty (0% DSP, activeRacksMask[r] = 0)
           │ (Content added / imported)
           ▼
  ┌─────────────────────────┐   Unmute / Launch (Quantized)    ┌──────────────────────────┐
  │ Muted-ZeroCost (Gate)   │ ───────────────────────────────► │ Active-Running           │
  │ Audio/FX/Voices = 0%    │                                  │ Voices + RackBus + FX    │
  │ Sequencer PPQ = LOCKED  │ ◄─────────────────────────────── │ activeRacksMask[r] = 1   │
  └─────────────────────────┘   Energy < -90 dBFS (4 blocks)   └──────────────────────────┘
           ▲                                                                │
           │ (All voices/tails decay)                                       │ Mute / Solo-Dim
           └────────────────────── TailDecay (~5 ms ramp / release) ◄───────┘
```

### 4.2 `SceneView` Global ↔ Rack-Focused ↔ `TrackView` Navigation (`INV-MR-07`, `INV-MR-08`)

```text
                      [SCENE] or double [BACK]
   ┌────────────────────────────────────────────────────────────┐
   ▼                                                            │
┌────────────────────────────────────┐  Pad r / SelectorPush   ┌────────────────────────────────────┐
│ Global (focusedScene < 0)          │ ──────────────────────► │ Rack Focused (focusedScene = r)    │
│ Selector: moves focusedRack ONLY   │                         │ Pads 1..16 -> Tracks T01..T16      │
│   (0 audio commands, 1 cursor)     │ ◄────────────────────── │ MUTE+Pad t -> Track Mute/Solo      │
│ MUTE+Pad r -> Rack Mute / Solo     │  [BACK] or [SCENE]      │ STEP 1..16 -> Edit (r, selTrack)   │
│ PATTERN+STEP k -> Global Pattern k │                         │ PATTERN+STEP k -> Rack r Pattern k │
└────────────────────────────────────┘                         └────────────────────────────────────┘
                                                                        │ ▲
                                                          Pad t (Play)  │ │ [BACK]
                                                                        ▼ │
                                                               ┌────────────────────────────────────┐
                                                               │ TrackView (R_r › T_t)              │
                                                               │ Pads 1..16 = 100% Performance Free │
                                                               │ STEP 1..16 -> Edit (r, t, activeP) │
                                                               │ PATTERN+STEP k -> Track (r, t)     │
                                                               └────────────────────────────────────┘
```

### 4.3 `Prophet-6 AFS` Single-Owner Arbitration (`INV-MR-05`)

1. **`Unassigned`:** `AnalogFilterSlot` bypassed digitally; `GPIO5_IO05 (pin 133) = 0`; `FilterSend` feeds silent zeros.
2. **`Owned(Owner)` (`Owner ∈ {Master, Rack(r), Track(r, t)}`):** `AfsArbitrator` locks hardware ownership. `ExternalLoop` primes `16` blocks (`1024` frames, `analogLoopLatencyFrames = 804`) and engages `256`-sample crossfade with `sendGain = 0.5f`, `returnGain = 2.1672f`, `180°` negate, and `DAC7811 [4..3276]` (`50 ms` IIR slew).
3. **`BusyContention`:** Any attempt to insert/enable `AnalogFilter` on a second owner returns `Busy(currentOwner)` and opens the confirmation modal `[Cancel] / [Move Here]`. Choosing `[Move Here]` executes a `256`-sample fade-out on the prior owner, transfers ownership atomically, and fades in on the new owner without ALSA restart or `imx-ssi.c` deadlock.

### 4.4 Real Panel Mapping & Elimination of Unreachable `Ext*` Controls (`INV-MR-09`)

Physical Pioneer SP-16 hardware (`src/hal/Controls.h`, `reference = true`) has **no physical `Ext*` keys**. Every `reference = false` control in `Controls.h` maps deterministically to real panel buttons and/or touch chrome:

| Unreachable `Controls.h` ID | Function | Mandatory Physical Panel Combo | Mandatory Touch Surface Path |
| :--- | :--- | :--- | :--- |
| **`ExtCopy` / `SHIFT+ExtCopy`** | Copy / Duplicate | `SHIFT + SelectorPush` (in `SceneView` rail focus) | `SceneView v2` Contextual Action Rail: **`COPY`** / **`DUP`** (`TrackView`: `COPY TO TRACK/SCENE`) |
| **`ExtPaste` / `SHIFT+ExtPaste`** | Paste / Swap | `SelectorPush` on `PASTE` rail item (`SHIFT` held) | `SceneView v2` Contextual Action Rail: **`PASTE`** (`TrackSetting`: tap-swap) |
| **`ExtClear` / `ExtErase`** | Delete / Clear | `SHIFT + PATTERN + PAD m` (Clear Triggers) | `SceneView v2` Action Rail: **`DEL`** / `TrackView`: **`DELETE`** |
| **`ExtUndo`** | Undo | `SHIFT + REC` (Undo pass) + `Selector` rail | `SceneView v2` Action Rail: **`UNDO`** (persistent in Action Rail) |
| **`ExtRedo`** | Redo | `SHIFT + BAR 4` (Redo last `CommandGroup`) | `SceneView v2` Action Rail: **`REDO`** (persistent in Action Rail) |
| **`ExtTap` / `SHIFT+ExtTap`** | Tap Tempo / `BPM & QUANTIZE` | **`SHIFT + STRIP MODE`** (opens `bpmQuantize` popup) · `SHIFT + Selector` (`0.1 BPM`) | **`ContextBar` `TEMPO · Q`** slot (`120, 52, 240, 72`) |
| **`ExtNudgeDown` / `ExtNudgeUp`** | Tempo Nudge `-` / `+` | `SHIFT + BAR 1` (`-`) / `SHIFT + BAR 2` (`+`) when transport running | `bpmQuantize` popup `−` / `+` nudge buttons |
| **`ExtMixer`** | Open Mixer / Arranger | **`HOME`** (opens `MixerScreen v2` Layer 1/2) | `ContextBar` `SONG` (`904, 52, 176, 72`) for Arranger |
| **`ExtUtility` / `ExtProject`** | Utility / Project / Track Setting | **`SHIFT + HOME`** (`UTILITY`) | `ContextBar` `PROJECT` (`16, 52, 96, 72`) · `UTILITY` (`1088, 52, 176, 72`) |
| **`ExtBrowse` / `ExtCue` / `ExtAccent`** | Browse / Cue / Step Accent | `SHIFT + SelectorPush` in `TrackView` (`BROWSE`), `Mixer` strip `PFL`, `STEP` + `Velocity` | `TrackView` `BROWSE` action · `MixerScreen v2` Cue · `SequenceScreen` `FULL/HALF/PARAM` |

### 4.5 Physical Surface Matrix (`Global` vs `Rack Focused` vs `TrackView` vs `Mixer v2`)

| Physical Control | `SceneView` Global (`focusedScene < 0`) | `SceneView` Focused (`focusedScene = r`) | `TrackView` (`R_r › T_t`) | `MixerScreen v2` (`HOME`) |
| :--- | :--- | :--- | :--- | :--- |
| **`Selector` (Turn)** | Moves `focusedRack` UI cursor (`0` audio switches) | Selects Track `1..16` (`SHIFT`: switches Rack `r`) | Navigates cards/modules | Walks rail → Rack strips (L1) / Track strips (L2) |
| **`SelectorPush`** | Focuses `focusedRack` (`focusedScene = r`) | Opens `TrackView (R_r › T_t)` (`SHIFT`: `BROWSE`) | Opens focused card (`DEVICE`/`PLAYBACK`/etc.) | Activates rail popup or selects Rack/Track |
| **`PAD 1..16` (Normal)** | Focuses Rack `r` (`focusedScene = r`) | Opens `TrackView (R_r › T_t)` | **100% Performance Free** (`TRACK`/`SLICE`/`SCALE`) | Performance on focused Rack/Track |
| **`MUTE` (Mode) + `PAD n`** | Toggles **Rack `n` Mute** (`rack.toggleMute`) | Toggles **Track `(r, n)` Mute** | Toggles **Track `(r, n)` Mute** | Toggles Rack (L1) or Track (L2) Mute |
| **`Hold MUTE + PAD n`** | Toggles **Rack `n` Solo** (`rack.toggleSolo`) | Toggles **Track `(r, n)` Solo** | Toggles **Track `(r, n)` Solo** | Toggles Rack (L1) or Track (L2) Solo |
| **`STEP 1..16`** | Shows global step activity (read-only unless focused) | Edits `(r, selectedTrack, activePattern[r][sel])` | Edits `(r, sel, activePattern[r][sel])` | Strip quick-select `1..16` |
| **`PATTERN + STEP k`** | Quantized **Global Pattern `k`** (all 16 Racks) | Quantized **Rack `r` Pattern `k`** (16 Tracks of `r`) | Quantized **Track `(r, t)` Pattern `k`** | Follows focused Layer scope |
| **`SCENE + STEP r`** | Quantized Rack `r` Mute/Unmute (or Exclusive if `.prj`) | Quantized Rack `r` Launch/Unmute | Quantized Rack `r` Launch/Unmute | Quantized Rack `r` Launch/Unmute |
| **`SCENE + PAD S (→ T)`** | Hold + `S`: silent flip to Tracks; release: Focus `S`; `→ T`: `TrackView (R_S › T_T)` | Same silent chorded jump | Same silent chorded jump | Release after `S` stays in Mixer & loads Rack `S` L2 |
| **`PATTERN + PAD S → T → P`** | Silent 3-step 3D teleport to `(R_S › T_T › P_P)` | Same 3D teleport | Same 3D teleport | Same 3D teleport |
| **`HOME`** | Opens `MixerScreen v2` Layer 1 (`16` Racks) | Opens `MixerScreen v2` Layer 2 (`R_r` Tracks) | Opens `MixerScreen v2` Layer 2 (`R_r` Tracks) | Toggles **Layer 1 (`16` Racks) ↔ Layer 2 (`16` Tracks)** |
| **`BACK`** | No-op (at root) | Returns to Global (`focusedScene = -1`) | Returns to `SceneView` Focused (`R_r`) | Pops back to previous screen |

---

## 5. UI Specifications (`1280×768` lpx / `800×480` px, `4 lpx` Grid)

1. **`ContextBar` (`y = 40..136 lpx`, `ctlH = 72 lpx`):**
   - Strictly 6 canonical slots (`Layout::onGrid()` verified): `PROJECT/↩` (`16,52,96,72`), `TEMPO·Q` (`120,52,240,72`), `POS` (`368,52,160,72`), `DEVICES (N)` (`536,52,360,72`), `SONG` (`904,52,176,72`), `UTILITY` (`1088,52,176,72`).
2. **`SceneView v2` (`4×4 | 4×4` Dual Matrix + Contextual Action Rail):**
   - Left `4×4`: `R01..R16` with Rack Index, Name, Colour bar, `M`/`S` pills, `FX` badge, live **`rackPeak[16][2]`** mini VU meter, and **single unambiguous cursor ring** (`focusedRack` in Global or `focusedScene` when captured — zero chasing dual blue/orange borders).
   - Right `4×4`: `T01..T16` of `focusedRack`/`focusedScene` showing Track index, type badge (`SMPL`/`THRU`/`MIDI`/`AS-1`/`PLGN`), active pattern `P01..P16`, device count, `M`/`S`, and live track mini-meter.
   - Contextual Action Rail (`SHIFT` held or toggleable rail): **`COPY` · `PASTE` · `DUP` · `DEL` · `UNDO` · `REDO`**, aligned to `4 lpx` grid, operating on Rack `r` when `focusedScene < 0` or Track `(r, t)` when `focusedScene >= 0`.
3. **`MixerScreen v2` (`HOME`, 2-Level Hierarchical Mixer):**
   - **Layer 1 (Racks & Project Buses):** `16` Rack strips (`R01..R16`) displaying live **`rackPeak[16][2]`** stereo VU meters, **`rackGrDb[16]`** mini GR bar, logarithmic dB fader, Pan, Mute/Solo, Send A/B dials, Output Assign (`M`, `1-2..7-8`), and Device Chain count chip (`[0..4]`) + fixed right-hand `SEND A`, `SEND B`, and `MASTER` strips.
   - **Layer 2 (Focused Rack Tracks):** `16` Track strips of `focusedRack` (`T01..T16`) + fixed right-hand `RACK R BUS` strip.
4. **`ArrangerScreen v2` (`SONG`):**
   - Multi-rack row table: `NO.`, `POSITION`, `LENGTH`, **`RACKS` (16-bit mini-grid / mask pill e.g. `R01+R03+R07`)**, **`PATTERNS` (`patternPerRack[16]` summary)**, `REPEAT`, `BPM`.
5. **`TrackView` & `DeviceView`:**
   - `TrackView` embeds the Live Device Chain Preview Strip (`IN → [Dev...] → [+Add]`); `DeviceView` provides horizontal chain management across 4 scopes (`Track <= 6`, `Rack <= 4`, `Send A/B <= 4`, `Master <= 6`), live FFT (`ParametricEQ`), GR transfer (`StudioComp`), ZDF filter curve (`AutoFilter`), and `Prophet-6` exclusive owner badge.

---

## 6. Real-Time SLAs, Two-Plane Memory & Hardware Budgets

Anchored against `sp16_hardware_query(live_limits)` (`1,016,612 KiB` DDR3, `0` swap, `128×3` @ `44.1 kHz`, `2.90 ms` period, `64`-frame engine block = `1.45 ms`) and `SamplePool::defaultLimitBytes()` = `512 MB` (`src/services/library/SamplePool.h`) / `<= 720 MB` burn-in ceiling (`docs/HARDWARE-BURNIN-CHECKLIST.md`):

- **Plane A — Engine Efficiency & Synthetic Benchmark `S0`/`S2` (Light Test Fixture):** Base empty runtime `~30–40 MB`; synthetic `S2` fixture (light samples `<= 60 MB`, `16` Racks/`48` voices/`64` FX) **`< 120–150 MB` RSS** with `0` monotonic growth over `30 min`, protecting Cortex-A9 `32 KB` L1D / `1 MB` L2 cache locality and `186 MB/s` DDR3 `memcpy` throughput on the `1.45 ms` hot-path and catching leaks early.
- **Plane B — Operational Production Ceiling (`<= 700–720 MB` RSS on `1,016,612 KiB` DDR3, `0` swap):** `SamplePool` **`512 MB`** RAM (`SamplePool::defaultLimitBytes()` on 32-bit SP-16) + **`64 MB`** LRU undo/preview cache + `DiskStreamer` (`Role::Stream`) for long stems; `DevicePool` (Studio DSP incl. `MultiDelay`/`MultiReverb`) + external **CLAP** **`64–128 MB`** operational budget (compact `~1–2 MB` per-instance DSP workspaces for L2 locality without choking `DevicePool` to `24 MB`); `mlock` surgical `mlockall(MCL_CURRENT)` / `shouldSurgicalLockMapLine` **`<= 64–128 MB`** (`ERR-12`); OS + `galcore` (`16 MiB` `SZ_16M`) + page cache + anti-OOM headroom **`~250–300 MB`**.

| Resource / SLA Metric | `SP16:LIVE 0.0.1` Multi-Rack Target | Deterministic Guard / Enforcement Mechanism |
| :--- | :---: | :--- |
| **Total Process RSS (Plane A / Plane B)** | **Plane A:** `< 120–150 MB` (`S2` light fixture; `~30–40 MB` empty)<br>**Plane B:** **`<= 700–720 MB`** operational ceiling | **Plane A:** `<= 60 MB` fixture samples, `0` monotonic growth/`30 min`. **Plane B:** `SamplePool` `512 MB` (`SamplePool::defaultLimitBytes()`) + `64 MB` LRU + `Role::Stream`; `DevicePool` + CLAP `64–128 MB`; `~250–300 MB` OS + `galcore` (`SZ_16M`) + page cache headroom |
| **Locked Memory (`mlock`)** | **`<= 64–128 MB`** | Surgical `mlockall(MCL_CURRENT)` / `shouldSurgicalLockMapLine` on code/RT tables, excluding `[heap]` & `galcore` (`ERR-12`); **NEVER `MCL_FUTURE`** |
| **VRAM Contiguous (`SZ_16M`)** | **`<= 10.5 MB` (`<= 768 KiB` VBO)** | `RGB565` + `GL_ALPHA` glyphs, `3`-slot VBO ring, `0` per-frame GPU allocs (`RED-02`) |
| **`S0` Idle CPU (`Core 1` Audio, `FIFO 80`)** | **`<= 1.5%`** | `-90 dBFS` Muted-Rack Zero-Cost Gate (`activeRacksMask` / `activeTracksMask[16]`) |
| **`S0` Idle CPU (`Core 3` DSP, `FIFO 79`)** | **`<= 0.2%`** | Absolute `ForkJoin` wake skip when `maskB == 0` (`H-7`) |
| **`S0` Idle CPU (`Core 0` UI / GLES2)** | **`<= 5.0%`** | Dirty-rect/scissor damage tracking, zero idle VBO churn |
| **`S2` Multi-Rack Heavy Load** | **`>= 4` simultaneous active Racks + Studio DSP, `0 XRUNs`** | `Core 1 <= 70%`, `Core 0 <= 25% @ 60 FPS`, greedy `ForkJoin` Rack balance, `FPSCR = 0x63000010` (`FZ\|DN`) |
| **Shared Voice & FX Pool Ceilings** | **`48` shared voices · `64` active Track FX chains** | `GlobalVoicePool(48)` 4-tier priority steal + `16`-sample fade; `DevicePool(64 Track FX chains + Rack/Send/Master, 64–128 MB Plane B)` + `RetireQueue(1024)` |
| **Governor Hysteresis** | **Warn `>= 80%` · Block heavy add `>= 85%`** | `DspBudgetGovernor` (`70%` release hysteresis over `16` blocks) |
| **Burn-In & Filesystem Stability** | **`30 min S2`, `0 XRUNs`, `0 FAT-fs` errors** | Unlinked Triple-SSI (`128×3`), `RED-09` slave-first close, `AtomicWriter` (`H-1`), eMMC `< 256 MB` RO guard (`H-9`) |

---

## 7. Prioritized Epics (`E1` .. `E7`) & Acceptance Criteria

| Epic | Scope & Target PR | Deterministic Exit Acceptance Criteria |
| :--- | :--- | :--- |
| **`E1` — Flat Multi-Rack Model & `.prj` Compatibility** | Remove `Scene::rackBuses[16]` (`256` buses); promote 1:1 `Rack` = Stereo Bus; Arranger `rackMask` + `patternPerRack[16]`; `.prj` `LaunchMode::Exclusive` vs `.sixteen` `Concurrent`; `AtomicWriter` (`H-1`/`H-9`). | `ctest` 100% pass; `ASan/UBSan` clean; Draft 1 / Draft 4 / `.prj` roundtrip lossless; corrupt/traversal fuzzing rejected pre-swap (`0` crashes). |
| **`E2` — Concurrent Always-Running Engine & Zero-Cost Gate** | `Engine::processBlock()` concurrent `16×16` scheduler, Muted-Rack `-90 dBFS` Zero-Cost Gate with locked PPQ phase, `GlobalVoicePool(48)` stealing, Per-Rack Choke Groups, `ForkJoin` `Core 1 + Core 3`. | `APP_RT_CHECKS=ON`; `S0`: `C1 <= 1.5%`, `C3 <= 0.2%`; `S2`: `>= 4` active Racks `0 XRUNs`; `0` RT heap allocations. |
| **`E3` — `DevicePool(64)` & Studio DSP + Sidechain DAG** | `DevicePool` (`64` active Track FX chains + Rack `<= 4` + Send A/B `<= 4` + Master `<= 6`), `Prophet-6 AFS` single-owner (`Master`/`Rack`/`Track`), topological Sidechain DAG, 8 Studio DSP devices + CLAP ABI quarantine. | `65th` Track FX rejected cleanly; `A→B→A` sidechain cycle rejected; AFS contention modal + `256`-sample `[Move Here]`; `FPSCR 0x63000010` verified; `~10 ms` clickless hot-swap. |
| **`E4` — `UiFeed` `rackPeak[16][2]` & `MixerScreen v2`** | Expand `MeterSnapshot` / `UiFeed` with `rackPeak[16][2]` and `rackGrDb[16]`; `HOME` Layer 1 (`16` Racks + Send A/B + Master) ↔ Layer 2 (`16` Tracks + Rack Bus); PFL Cue isolation. | Live VU + GR meters update at `60 FPS` (`C0 <= 25%`); Layer 1 ↔ Layer 2 switch glitch-free; `Hold SCENE + Pad r` swaps Layer 2 live. |
| **`E5` — Physical Surface, Decoupled `Selector` & `SceneView v2`** | Decouple Global `Selector` (`focusedScene < 0`, `0` audio switches, single cursor); `MUTE+Pad` Rack/Track Mute/Solo; `STEP 1..16` edit; 3-scope `PATTERN+STEP`; eliminate `Ext*` via `SceneView v2` Action Rail (`COPY/PASTE/DUP/DEL/UNDO/REDO`) + real panel combos. | `0` audio-thread commands on Global `Selector` turn; `Layout::onGrid()` 100%; `0` unreachable `Ext*` dependencies; `SoftRasterizer` `800×480` snapshots pass. |
| **`E6` — Multi-Rack Arranger (`SONG`) & Hardware Survival** | Multi-rack `ArrangerScreen v2` (`rackMask` + `patternPerRack[16]`), `S0/S2` & two-plane DDR3 budget certification (Plane A `< 120–150 MB` synthetic `S2`, Plane B `<= 700–720 MB` operational), `sp16_safety_preflight = PASS`, Standby (`RX[5] bit 4`, `rc=76`, `RED-09`, `FBIOPAN_DISPLAY(0,0)`). | Multi-rack song transitions phase-accurate; Plane A `S2 < 120–150 MB` (`0` growth/`30 min`), Plane B `<= 700–720 MB` RSS; `sp16_safety_preflight` `0` `BLOCK`/`WARN`. |
| **`E7` — Forensic QA L0–L4 & Burn-In Certification** | `craftsman_scan_mocks` (`0`), `llvm-cov`/`gcov` 1:1 vs `SPEC-TO-TEST-MATRIX`, Boundary Fuzzing, `100% (N/N)` Mutants Killed, Megasonda `30 min S2` (`>= 4` Racks + Studio DSP, `0 XRUNs`), `ATLAS-SYNC`. | `100%` suites green; `N/N` Mutants Killed; `INV-FW-03 = 0`; `ATLAS-SYNC` verified. |

---

> **`ATLAS-SYNC:`** Aligned with `SP16:LIVE 0.0.1` (`two-layer @ 7d9be148`, `PR-MR-05` `PR #38`: Dual Global Send A/B Pre-Master, `174` logical / `462` physical slots, `83` sidechain buses), `sp16-atlas` (`sp16_hardware_query(domain="live_limits")` `memTotalKb: 1016612, swapTotalKb: 0`; `sp16_unified_atlas_query(command="verify", target="all")` `ok=true, errorCount=0`), and `projects/livesp16/` (`src/base/Limits.h`, `src/engine/fx/FxSlotState.h`, `src/services/library/SamplePool.h`, `src/base/os/posix/Memory.cpp`, `docs/HARDWARE-BURNIN-CHECKLIST.md`). `INV-FW-03` clean-room verified (`0` RFC 1918 IPs, `0` dm-crypt keys, `0` host paths, `0` placeholders).
