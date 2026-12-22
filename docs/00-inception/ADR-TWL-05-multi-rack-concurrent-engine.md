---
id: ADR-TWL-05
title: "ADR-TWL-05: SP16:LIVE 0.0.1 Unified 16-Rack Concurrent Engine, 2D Idle-Sleep, Sparse 64-Chain Track FX & 2-Stage Mixer"
type: architecture-decision
status: accepted
date: 2026-12-06
target_profile: livesp16-0.0.1-dev-multirack / imx6q-armel-softfp
tags:
  - adr
  - adr-twl-05
  - multi-rack
  - concurrent-engine
  - global-voice-pool
  - idle-sleep
  - sparse-fx
  - two-stage-mixer
  - forkjoin
  - cbor-migration
---

# ADR-TWL-05: SP16:LIVE 0.0.1 Unified 16-Rack Concurrent Engine, 2D Idle-Sleep, Sparse 64-Chain Track FX & 2-Stage Mixer

> **Decision ID:** `ADR-TWL-05`  
> **Product:** `SP16:LIVE 0.0.1` (`0.0.1-dev`, Two-Layer Multi-Rack OS, `two-layer @ 7d9be148`, `PR #38`)  
> **Draft Revision Note:** `ADR-TWL-05` (and `V4`/`V5` in sibling spec filenames/IDs) are historical **specification draft revisions**, NOT product release numbers.  
> **Status:** `Accepted (Binding — Wave 0 Inception, PR-MR-00 / SP16:LIVE 0.0.1)`  
> **Date:** `2026-12-06`  
> **Author:** `chief-architect` (Tier S)  
> **Supersedes / Evolves:** `ADR-TWL-01` (replaces nested `scenes[16].rackBuses[16]` with Unified 16-Rack Model), `ADR-TWL-02` (adds 64-chain sparse Track FX pool over 256 tracks), `ADR-TWL-03` (expands `GlobalVoicePool(48)`, 2D Idle-Sleep, and 2-Stage Concurrent Mixer across 16 always-running Racks)  
> **Companion UI Contract:** `ADR-TWL-04` (`SceneView`, `MixerScreen v2`, `DeviceView`, `ContextBar`, Core 0 GPU `<= 25% @ 60 FPS`)  
> **Hardware & ABI Gates:** NXP `i.MX6Quad` (`4× Cortex-A9 @ 996 MHz`, `1,016,612 KiB` DDR3, `0` swap), `armel softfp <= GLIBC_2.13` (`e_flags 0x05000002`), `VFPv3 FPSCR.FZ|DN = 0x63000010`, Triple-SSI `128×3` period (`64`-frame engine block @ `44.1 kHz`), `RED-01` (`0.5f` send / `2.1672f` return / `180°` negate / `804`-frame primed crossfade / `DAC7811 [4..3276]`), `ERR-11` (`GPIO5_IO05` pin `133 = 0`), `ERR-12` (`mlockall(MCL_CURRENT)` only), `RED-09` (slave-first teardown), `H-05` (`/dev/gpiodrv` `O_WRONLY | O_CLOEXEC`)  
> **Clean-Room & Secret Hygiene (`INV-FW-03`):** Zero literal `dm-crypt` key filenames/bytes, zero RFC 1918 LAN IPs (`${SP16_IP}`), zero local host paths (`${WORKSPACE_ROOT}`), zero stub/unfinished markers.

---

## 1. Context, Baseline Audit & Architectural Drivers

The Two-Layer Draft 4 (`V4`) baseline (`projects/livesp16-multirack/src/`) implemented the Two-Layer model as `16` mutually isolated `Scene` containers, each embedding `16` nested `RackBus` objects (`16 × 16 = 256` sub-buses), paired with a single-active-scene audio engine (`Engine::activateScene(s)`):

1. **Structural Redundancy (`16 × 16 = 256` Nested Buses):** `model::Scene` (`src/model/Scene.h`) owns `std::array<RackBus, 16> rackBuses` alongside per-scene `sendFx`, `masterFx`, `routing`, `afs`, and `bpm`, while `model::Track` carries `std::int8_t rackBus`. In live performance, users treat each of the `16` Racks as a concurrent stem/kit/instrument group feeding project-global `Send`, `Master`, and `Prophet-6` buses — making `240` of the `256` `RackBus` instances redundant complexity and forcing destructive `activateScene(s)` copies on switch.
2. **Single-Scene Engine Bottleneck (`Engine.cpp`):** `Engine::activateScene(s)` (`src/engine/Engine.cpp:186-219`) swaps `SourceBank::sample_[16]`, `InstrumentSource*[16]`, `FxSlotBank` (`fx_.applyScene`), `Mixer::setScene(s)`, `OutputRouterStage::setScene(s)`, and `NoteRouter::setScene(s)`, preventing independent Racks from running concurrently under a unified transport.
3. **Disconnected `GlobalVoicePool(48)`:** `GlobalVoicePool(48)` (`src/engine/voice/GlobalVoicePool.h`) exists alongside `SourceBank::sample_[16]` (`TrackVoice[16]` + `AmpEnvelopeLanes<16>`), rather than acting as the single unified polyphonic voice + envelope allocator across all `256` `(rack, track)` cells.
4. **1D Idle-Sleep & Buffer Explosion Risks:** Current `Engine::idleBlocks_[16]` and `sleepingTracks_` (`uint16_t`) cover only `16` tracks; naive expansion of `BlockBuffers::track` (`256 × 512 B = 128 KB`), `Mixer::gains_`/`muteGain_`/`sendTap_` (`~448 KB`), and `FxSlotBank` (`256 × 6 = 1,536` slots) would destroy L1/L2 cache locality, exceed `~800 ns` empty-engine fast-idle latency, and stall `Core 1` / `Core 3` on `i.MX6Quad`.
5. **Missing Muted-Rack Zero-Cost Gate & Live Rack Telemetry:** `Sequencer::emit()` triggers muted racks into voices/FX before the mixer discards them, and `UiFeed` lacks `rackPeak[16][2]` and `playingRacksMask`.

`ADR-TWL-05` seals the **`SP16:LIVE 0.0.1` (`0.0.1-dev`, Two-Layer Multi-Rack Concurrent Engine)** architecture resolving all five bottlenecks within the two-plane `1,016,612 KiB` DDR3 (`0` swap) memory budget (**Plane A** engine efficiency: `~30–40 MB` empty base, `< 120–150 MB` RSS on synthetic `S2` light fixture with `0` monotonic growth over `30 min`; **Plane B** operational ceiling: `<= 700–720 MB` RSS with `SamplePool::defaultLimitBytes()` = `512 MB` + `64 MB` LRU + `Role::Stream` and `64–128 MB` `DevicePool` + CLAP) and `0` real-time heap allocations (`tools/lint/rt-lint.py = 0`).

---

## 2. Decision 1 — Unified 16-Rack Model (Eliminating `16×16 = 256` Nested `rackBuses`)

### 2.1 Canonical Project Hierarchy (`Project -> 16 Racks -> 16 Tracks`)

We eliminate `model::Scene::rackBuses[16]` and `model::Track::rackBus` permanently. Each `model::Rack` (`racks[0..15]`, `base::kRacks = 16`) **IS** its own stereo bus containing `16` `Track`s and `16` `Pattern`s:

| Scope Tier | Struct (`src/model/`) | Owned Controls & Resources | Count / Capacity |
| :--- | :--- | :--- | :--- |
| **Layer 0: Project** | `model::Project` / `ProjectSettings` | `globalBpm` (`tempo`), `swing` (`0..75%`), `patternQuantize`, `padQuantize`, `recQuantize`, `patternScope` (`Global \| Rack \| Track`), `Send FX` (`sendChain[4]`), `Master FX` (`masterChain[6]`), `ProjectRouting` (`assignMode`, `headphoneSource`, `fxMode`), single-owner `AfsSettings` (`Master \| Rack r \| Track (r, t)`), `Arrangement`, `RibbonSettings`, `MidiSettings`, `SamplePool` | `1` global project (`4` Send slots, `6` Master slots, `1` AFS) |
| **Layer 1: Rack (`0..15`)** | `model::Rack` | Bus identity & strip: `name`, `colour`, `volume` (`0..127`, unity `100 = 0 dB`), `pan` (`-64..+64`), `mute`, `solo`, `sendA` (`0..127`), `sendB` (`0..127`), `output` (`OutputAssign`), `launchQuantize` (`QuantizeUnit`), `launchMode` (`LaunchMode::Layered \| Exclusive`), `deviceChain[4]` (`base::kRackChainMax`), `rackPattern`, `trackPatterns[16]`, `tracks[16]`, `patterns[16]` | `16` concurrent Racks (`4` Rack FX slots each = `64` slots) |
| **Layer 2: Track (`0..15`)** | `model::Track` | `type` (`Sample \| Thru \| Midi \| As1 \| Plugin`), `triggerMode`, `chokeGroup` (`0..8`, **Rack-scoped**), `volume`, `pan`, `mute`, `solo`, `muteMode` (`Sound \| Steps`), `colour`, `output` (`OutputAssign`), `playback`, `ampEnv`, `seq`, `slices`, `padScale`, `midiScale`, `deviceChain[6]` (`insertFx[2] + extraInsertFx[4]`), `send`, `lfo`, `midi`, `plugin`, `motion` | `256` logical Tracks (`16 × 16`), max `64` active Track FX chains (`384` sparse slots) |

```cpp
// src/model/Enums.h (append-only numeric values)
enum class LaunchMode : std::uint8_t { Layered = 0, Exclusive = 1 };
enum class AfsTargetKind : std::uint8_t { Master = 0, Rack = 1, Track = 2 };
// PatternScope retains tag order: Global = 0, Rack = 1 (formerly Scene), Track = 2
```

### 2.2 Project-Global Resources, Per-Rack Choke Groups & Prophet-6 Exclusivity

1. **Global Tempo & Routing (`ProjectSettings` / `ProjectRouting`):**
   - `globalBpm` (`ProjectSettings::tempo`) governs the single master PPQ transport clock (`TransportStage`). Per-rack BPM fields are deprecated from audio transport scheduling so all `16` concurrent Racks stay phase-locked to one beat grid.
   - `Project::sendChain[4]` (`Send FX`, fed by Track `send.amount` and Rack `sendA`/`sendB`, mapped onto `b.sendBus`) and `Project::masterChain[6]` (`Master FX`) are project-global singletons.
   - `ProjectRouting` (`assignMode` `M+6CH`/`8CH`, `headphoneSource`, `fxMode` `Both`/`Send`/`Master`) lives at Project level, while `Rack::output` and `Track::output` preserve independent direct hardware output assignments (`Out12..Mono8`).
2. **Single-Owner `Prophet-6` Analog Filter (`RED-01` & `ERR-11`):**
   - `Project::settings.afs` stores `enabled`, `targetKind` (`Master`, `Rack`, `Track`), `targetRack` (`0..15`), `targetTrack` (`0..15`), and `routeMode` (`Off`, `Pre`, `Post`, `Master`).
   - Exactly **one** point across the entire project (`Master`, `Rack r`, or `Track (r, t)`) can claim `hw:ak4452audio,1` (`AnalogFilterSlot`). Assigning AFS to a new target atomically detaches the previous owner via `edit::CommandGroup`.
   - Enforces `GPIO5_IO05` (`Pin 133 = 0` via `O_WRONLY | O_CLOEXEC`, `ERR-11`), `sendGain = 0.5f`, `returnGain = 2.1672f`, `180°` return negation, `804`-frame primed crossfade, `DAC7811` `[4..3276]` LUT `0x0085d450` + `50 ms` slew (`RED-01`).
3. **Per-Rack Scoped Choke Groups (`1..8`):**
   - `Track::chokeGroup` (`0 = none`, `1..8`) is strictly scoped to its owning `Rack r` (`groups_[16][8]` in `NoteRouter` and `GlobalVoicePool::chokeGroup(rack, group, frame)`). Triggering Track `(r, t1)` in choke group `g` chokes only tracks `(r, t2)` in the **same Rack `r`** and never cuts voices in concurrent Racks.

### 2.3 Backward-Compatible `.sixteen` CBOR Migration & `.prj` Import/Export

1. **`.sixteen` Bundle Migration (`src/model/fields.def`, `src/services/store/Bundle.cpp`):**
   - Bump `kProjectSchema = 3` and `kSceneSchema = 2`. Existing CBOR tags in `fields.def` are **never reused or renumbered**; new `Rack` bus tags and Project-global `sendChain`/`masterChain`/`routing`/`afs` tags are appended monotonically.
   - **Legacy `.sixteen` (Draft 1 / Draft 4) Open Path (`openBundle()`):**
     - Accepts both `rack-NN.cbor` and legacy `scene-NN.cbor` chunks.
     - For each `r ∈ [0..15]`, collapses legacy `scenes[r].rackBuses[r]` bus fields (`volume`, `pan`, `mute`, `solo`, `sendA`, `sendB`, `output`, `launchQuantize`, `deviceChain[4]`) directly into `racks[r]`. Non-diagonal `scenes[r].rackBuses[k]` (`k != r`) with non-default settings are reported in `DecodeReport::warnings` (never crashing).
     - Legacy `scenes[currentScene]` global resources (`sendFx`/`extraSendFx`, `masterFx`/`extraMasterFx`, `routing`, `afs`) promote to `Project`-level `sendChain`, `masterChain`, `routing`, and `afs` (`targetKind = Master` or `Track(currentScene, sendTrack)`).
     - Legacy multi-scene `.sixteen` projects initialize `racks[0..15].launchMode = LaunchMode::Exclusive` with `racks[currentScene].mute = false` and `racks[r != currentScene].mute = true` so legacy projects play bit-identically on first load while enabling instant toggle to `LaunchMode::Layered`.
2. **Pioneer `.prj` Import & Export (`Importer.cpp` / `Exporter.cpp`):**
   - **Import:** Maps Stock `SceneData[0..15]` into `racks[0..15]` with `launchMode = LaunchMode::Exclusive`, `tracks[t]` routed directly to `racks[r]` (`volume = 100`, `pan = 0`), `racks[currentScene].mute = false`, and `racks[r != currentScene].mute = true`. Stock `SendFx` / `MasterFx` / `RoutingData` / `AfsSettings` from `currentScene` seed Project-global chains (`MigrationReport` logs secondary scene FX overrides if they differ).
   - **Export:** Maps `project.racks[0..15]` back to Stock `SceneData[0..15]` (`tracks[0..15]`, `patterns[0..15]`), duplicating Project-global `sendChain[0]`, `masterChain[0]`, `routing`, and compatible `afs` into each Stock scene, while logging Multi-Rack-only features (`LaunchMode::Layered` concurrency, `Rack::deviceChain`, slots `2..5`, cross-rack AFS) in `MigrationReport`.

---

## 3. Decision 2 — Opción A (*Always-Running* Racks + Rack Mute/Solo + 3-Scope Pattern Launch)

### 3.1 Always-Running Execution & Non-Destructive Focus Switching

- **Elimination of `Engine::activateScene(s)`:** All `16` Racks remain resident and live simultaneously inside the audio engine (`SourceBank`, `GlobalVoicePool(48)`, `NoteRouter`, `Mixer`, `FxSlotBank`, `MidiStage`).
- **`setFocusedRack(int rack)`:** Changing focus from the UI (`SceneView` / `TrackView` / `SCENE` chord) updates `focusedRack_` (`0..15`) solely for live pad targeting (`PadMode::Play/Track/Slice/Scale`), Track-level MIDI Learn/CC focus, and `UiFeed::peak[0..15]` track metering. **Zero** audio interruption, fade-out, or FX reload occurs on any Rack when changing focus.
- **`LaunchMode::Layered` vs `LaunchMode::Exclusive`:**
  - Launching Rack `r` in **`Layered`** mode unmutes/toggles Rack `r` on its `launchQuantize` boundary without altering other Racks' mute states (`playingRacksMask_` supports `1..16` concurrent Racks).
  - Launching Rack `r` in **`Exclusive`** mode atomically sets `mute = false` on Rack `r` and `mute = true` on all other `Exclusive` Racks on the quantized boundary (while leaving any `Layered` Racks untouched unless globally soloed).

### 3.2 Concurrent `Sequencer`, `ScenePatternSwitcher` & Compact `NoteEvent(rack, track)`

1. **Master PPQ Phase-Locked `ScenePatternSwitcher` (`src/engine/seq/ScenePatternSwitcher.h`):**
   - Tracks `std::array<std::array<std::uint8_t, kTracks>, kRacks> activeTrackPattern_` (`256 B`) and `queuedTrackPattern_` (`256 B`), plus `std::uint16_t playingRacksMask_` (`2 B`).
   - `requestForScope(PatternScope scope, int rack, int track, int pattern)`:
     - `PatternScope::Global`: queues `pattern` across all `16 × 16` `(r, t)` cells on the quantized `patternQuantize` boundary.
     - `PatternScope::Rack`: queues `pattern` across all `16` tracks of `Rack r`.
     - `PatternScope::Track`: queues `pattern` for single cell `(r, t)`.
   - `ChainPlayer` and `Arranger` operate over `Rack` + `Pattern` pairs using the switcher's boundary contract (`LaunchMode::Exclusive` or targeted Rack pattern transitions) without violating master PPQ phase.
2. **Concurrent Multi-Rack `Sequencer::collect()` (`src/engine/seq/Sequencer.h`):**
   - Iterates **only** Racks whose bit is set in `emitRacksMask` (non-gated Racks; see Section 5.3) using bit-scan (`std::countr_zero`) over the shared `[p0, p1)` master PPQ interval.
   - For each awake/emitting Rack `r` and track `t` (`0..15`), looks up `pd = installed(r, activeTrackPattern_[r][t])`; if `pd->triggerMask[t] == 0`, skips in `O(1)`. Otherwise resolves `(r, t)` pattern length (`1..64` steps) modulo the master PPQ pass so polyrhythmic pattern lengths across Racks/Tracks remain sample-accurately locked to `[p0, p1)`.
   - Scales `kMaxPendingOffs` from `256` to `1024` (`kRacks * kTracks * 4`, `16 KB`) so simultaneous gated MIDI/CLAP tracks across multiple Racks never force early note-offs.
3. **Zero-Overhead `NoteEvent(rack, track)` Packing (`src/engine/notes/NoteEvent.h`):**
   - `NoteEvent` currently has `11` bytes of `uint8_t`/`int8_t`/`bool` fields before `std::int32_t noteId` (leaving `1` byte of alignment padding at byte offset `11`). Placing `std::uint8_t rack = 0;` right beside `track` keeps **`sizeof(NoteEvent) == 32` bytes (`28` bytes on 32-bit `armel`)** with **zero struct bloat**:
     ```cpp
     struct NoteEvent
     {
         std::uint8_t rack = 0;     // 0..15 (packed into prior 1-byte padding before noteId)
         std::uint8_t track = 0;    // 0..15
         std::uint8_t velocity = 0;
         std::int8_t semitones = 0;
         NoteKind kind = NoteKind::On;
         NoteSource source = NoteSource::Pad;
         std::uint8_t frame = 0;
         bool ducks = false;
         bool gate = false;
         std::uint8_t key = 60;
         std::uint8_t channel = 0, port = 0;
         std::int32_t noteId = kNoNote;
         std::int32_t recordFrames = 0;
         float value = 0.0f;
         const LockSet* locks = nullptr;
     };
     ```
   - `LiveNote` similarly adds `std::int8_t rack = -1;` (`-1 = focusedRack_`, `0..15 = explicit Rack`) inside existing padding before `recordFrames`.

---

## 4. Decision 3 — `GlobalVoicePool(48)`, `NoteRouter` 2D & Multi-Rack Sources

### 4.1 Unified `GlobalVoicePool(48)` with Integrated Per-Voice `AmpEnvelope`

- **Single Sample Voice Engine (`src/engine/voice/GlobalVoicePool.h`):**
  - Removes the redundant 16 `TrackVoice` instances from `SourceBank`. All `Sample` tracks across all `256` `(rack, track)` cells trigger directly into **`GlobalVoicePool(48)`** (`base::kGlobalVoices = 48`).
  - Embeds `mod::AmpEnvelopeLanes<base::kGlobalVoices>` (`48` SoA envelope lanes, already supported by `AmpEnvelopeBank.h`'s `N <= 64` template) directly inside `GlobalVoicePool(48)` so every polyphonic voice carries its own sample-accurate AHR envelope, `noteId`, and `(rack, track)` tag.
  - `VoiceSlotMeta` replaces `scene` with `std::int8_t rack = -1;` (`track`, `chokeGroup`, `noteId`, `triggerSeq`, `peakEnv`, `inReleaseTail`, `occupied`).
  - Per-`(rack, track)` playback/envelope/sample/slice control state (`samples_[16][16]`, `sliceMaps_[16][16]`, `playback_[16][16]`, `playbackLocks_[16][16]`, `envParams_[16][16]`) feeds `GlobalVoicePool::trigger(rack, track, ...)` at note start and updates active slots on live edits.
  - **Deterministic Cross-Rack Voice Stealing Priority (when `activeCount_ >= softVoiceCap_`):**
    1. Any slot in `inReleaseTail` with lowest instantaneous `peakEnv` (tie-break: oldest `triggerSeq`).
    2. Oldest active slot belonging to a gated/muted Rack (if any remain during fade-out).
    3. Oldest active slot matching `(rack, track)` or `(rack, chokeGroup)` (same-Rack choke/polyphony cap).
    4. Oldest active slot across **any Rack** with lowest `peakEnv` (`2 ms` click-free cut fade `TrackVoice::kFadeMs`).
  - `GlobalVoicePool::releaseRack(int rack, int frame)` stops all slots owned by `rack` when a Rack mute settles `Closed`, returning stolen-eligible slots immediately.
  - `StretcherBank`: expands to `kStretchLanes = 24` dynamic lane leases (or `48` bounded by `DspBudgetGovernor` at `80%`, `kMaxPrimesPerBlock = 2` priming grants in deterministic `(rack, track)` order) with `tempo_[16][16]` sample-BPM storage.

### 4.2 `NoteRouter` Multi-Rack (`16 × 16`) & `ThruSource` / `InstrumentSource*` / `MidiStage`

1. **`NoteRouter` (`src/engine/notes/NoteRouter.h`):**
   - Scales `kMaxEvents` from `64` to **`256`** (`8 KB` × 2 arrays = `16 KB`, `kMaxLiveEvents = 48`).
   - Maintains 2D `[kRacks][kTracks]` state: `settings_[16][16]`, `groups_[16][8]` (per-Rack Choke Groups), `latch_[16][16]` (TOGGLE note IDs), `hits_[16][16]`, `duckMask_[16]`, `duckFrame_[16][16]`.
   - Mirrors Mixer audibility masks per Rack: `audible_[16]` (`std::array<std::uint16_t, 16>`), `stepMuted_[16]` (`std::array<std::uint16_t, 16>`), and `audibleRacks_` (`uint16_t`).
   - Live pad hits (`pad >= 0`) route to `focusedRack_`; `Midi` and explicit `LiveNote::rack >= 0` route directly to their `(rack, track)` target.
2. **`ThruSource[16][16]` (`4 KB` Total):**
   - `ThruSource` (`sizeof == 16 B`) expands to `std::array<std::array<ThruSource, kTracks>, kRacks>` (`4,096 B`), allowing multiple Racks to process distinct external/USB `Thru` feeds simultaneously with zero dynamic allocation.
   - `Engine` maintains `thruTracksMask_[16]` (`32 B`) and `thruRacksMask_` (`2 B`) updated on `TrackType` edits so non-`Thru` cells cost `0` cycles in fast-idle and Stage A.
3. **`InstrumentSource*[16][16]` (Concurrent CLAP Instruments):**
   - `Engine::instruments_[16][16]` (`1-2 KB`) already stores one `InstrumentSource*` per `(rack, track)`. In the concurrent engine, `SourceBank` holds `instruments_[16][16]` and `fading_[16][16][2]` concurrently without stopping or fading instruments on focus change!
   - An instrument only renders when its `(rack, track)` is unmuted/awake and `inst->sounding()` or `type == Plugin`, publishing `pluginTracksMask_[16]` / `pluginRacksMask_` for `O(1)` fast-idle detection. Replaced instruments retire off-thread via `EngineBridge` + `RetireQueue` (`kGraceBlocks >= 2`).
4. **`MidiStage` Multi-Rack Dispatch:**
   - `MidiStage::tracks_[16][16]` (`TxTrack`) routes outgoing `NoteEvent(rack, track)` events to physical DIN/USB ports (`MidiOutGen`), skipping gated/muted Racks (`StopSound`) while preserving bank/program coherence. Incoming MIDI notes target `focusedRack_` (or explicit Rack channel mapping when configured).

---

## 5. Decision 4 — Full Audit & Redesign of Idle-Sleep & Optimization Architecture

### 5.1 Forensic Audit of Draft 4 (`V4`) 1D Idle-Sleep (`Engine.h` / `Engine.cpp`)

Auditing `projects/livesp16-multirack/src/engine/Engine.h:378-382` and `Engine.cpp:676-954` exposes **six concrete gaps** that fail under 16 concurrent Racks:

| Audit Gap ID | Current Baseline (`Engine.h` / `Engine.cpp`) | Failure Mode Under 16 Concurrent Racks |
| :--- | :--- | :--- |
| **`IDLE-GAP-01`** | `idleBlocks_[16]` (`Engine.h:378`) and `sleepingTracks_` (`uint16_t`, `:379`) cover only `16` tracks; `activateScene()` (`Engine.cpp:216-217`) resets all sleep counters on focus change. | Cannot isolate sleep state across `256` `(rack, track)` cells; changing Rack focus wipes sleep history and causes false wakeups across the engine. |
| **`IDLE-GAP-02`** | `canFastIdleTracks()` (`Engine.cpp:682-691`) loops linearly `for (t = 0; t < 16; ++t)` inspecting `sources_.type(t)`, `sounding(t)`, `deferred()`, `hooks_.insert[t]`. | Expanding to `256` tracks would execute `256` loop iterations per `1.45 ms` block even when stopped, breaking the `~800 ns` empty-engine fast-idle target and `S0` (`Core 1 <= 1.5%`). |
| **`IDLE-GAP-03`** | `Sequencer::emit()` (`Sequencer.cpp:329-388`) pushes steps unconditionally; `Mixer::stripTrack()` discards muted audio only *after* `NoteRouter`, voices, and FX hooks were considered. | Muted/unsoloed Racks (`LaunchMode::Exclusive` or live-muted stems) would steal `GlobalVoicePool(48)` voices from audible Racks and waste CPU on sample decode, stretch, and FX. |
| **`IDLE-GAP-04`** | `stepTracks()` (`Engine.cpp:760-844`) and `FxSlotBank::claimTailTracks()` (`FxSlotBank.cpp:120-132`) assume `16` contiguous `b.track[16]` buffers and `hooks_.insert[16]`. | Incompatible with `256` tracks, `1 KB` L1 per-worker scratch, and `64` sparse Track FX chains (`fxMap_[16][16]`). |
| **`IDLE-GAP-05`** | `Engine.cpp:853-873` loops `voicePool_.activeScenesMask()` after `processRacks()`, summing non-current scene voices directly onto `b.mainBus`. | Bypasses `Rack FX` (`deviceChain[4]`), `Rack` Volume/Pan/Send, and `Rack` Mute/Solo completely! |
| **`IDLE-GAP-06`** | `Engine.cpp:896-901` immediately forces `sleepingTracks_ |= (1u << t)` when `!rendered`, without checking cross-rack `SidechainGraph` pre-fader key taps or `Rack` mute settlement. | Cross-rack ghost sidechain keys (`PreFader`/`PostInsert`) or settling Rack mutes could be starved prematurely or cause pops. |

### 5.2 Redesigned 2D Idle-Sleep Watcher (`290 B` Hot State)

We replace the 1D arrays in `Engine` with a cache-compact **2D Idle-Sleep Watcher**:

- `std::array<std::array<std::uint8_t, kTracks>, kRacks> idleBlocks_ {};` -> **`256 B`** (`[rack][track]`)
- `std::array<std::uint16_t, kRacks> sleepingTracks_ {};` -> **`32 B`** (bit `t = 1`: track `(r, t)` asleep; `0xFFFFu` = all `16` tracks in Rack `r` asleep)
- `std::uint16_t sleepingRacks_ = 0xFFFFu;` -> **`2 B`** (bit `r = 1`: Rack `r` completely asleep — all `16` tracks asleep, `fx_.rackIdle(r)`, Rack mute/gain ramps settled, no AFS keep-alive)
- **Thresholds (`src/base/Limits.h`):** `kIdleSleepThreshold = 3.16227766e-5f` (`-90.0 dBFS`, `10^(-90/20)`), `kIdleSleepHoldBlocks = 4` (`256` frames = `5.8 ms`).

**Per-Block Lifecycle:**
1. **Wake Triggers (before Stage A):** Bit `(r, t)` clears immediately (`idleBlocks_[r][t] = 0`, `sleepingTracks_[r] &= ~(1u << t)`, `sleepingRacks_ &= ~(1u << r)`) if `(r, t)` has: a `NoteRouter` hit (`routerHitsMask_[r]`), active/deferred voice in `GlobalVoicePool(48)`, non-idle sparse Track FX (`fxMap_[r][t] >= 0 && !fx_.trackChainIdle(fxMap_[r][t])`), active `Thru` input peak `> -90 dBFS`, active `Plugin` (`sounding()` or fading), `AFS` keep-alive, or active `ghostKeyMask_[r]`.
2. **Track Sleep Entry (after Stage A):** Only rendered tracks are evaluated. If `!triggered && fxChainIdle && !afsKeepAlive && !pluginSounding && !thruSounding && trackPeak <= kIdleSleepThreshold`, increment `idleBlocks_[r][t]`; once `>= kIdleSleepHoldBlocks` (`4`), set `sleepingTracks_[r] |= (1u << t)`.
3. **Rack Sleep Entry (after Stage B):** Rack `r` sets `sleepingRacks_ |= (1u << r)` iff `sleepingTracks_[r] == 0xFFFFu` AND `fx_.rackIdle(r)` AND `rackPeak <= kIdleSleepThreshold` for `4` blocks AND `rackMute_[r].settled()` AND `(busyRackRamps_ & (1u << r)) == 0`.

### 5.3 Muted / Unsoloed Rack Zero-Cost Gate (Phase-Locked to Master PPQ Grid)

A Rack `r` enters the **Zero-Cost Gate** (`((emitRacksMask >> r) & 1u) == 0`) iff ALL of the following hold:
1. `((mixer_.audibleRackMask() >> r) & 1u) == 0` (Rack `r` is muted, OR another Rack is soloed while `!r.solo`).
2. `mixer_.rackMuteSettledClosed(r) == true` (the `128`-sample Rack mute fade-out has reached `0.0f` / `MuteRamp::Kind::Closed`).
3. `fx_.rackIdle(r) == true` AND `fx_.rackTracksIdle(r) == true` (no ringing Track/Rack FX tails).
4. `(afs_.keepAliveRacksMask() & (1u << r)) == 0` AND `sidechainGraph_->ghostKeyRacksMask() & (1u << r) == 0`.

**Zero-Cost Guarantee:** While Rack `r` is gated:
- `Sequencer::emit()` **skips Rack `r` completely**: `0` `NoteEvent`s emitted, **`0` voices allocated or stolen from `GlobalVoicePool(48)`**, **`0` sample/disk/RAM decode**, **`0` Track/Rack FX execution**, and **`0` Mixer CPU**.
- **Master PPQ Phase Lock:** `TransportStage` and `ScenePatternSwitcher` continue advancing the global PPQ timeline (`p0..p1`), `activeTrackPattern_[r][t]`, and `LaunchMode` queues independently. Unmuting Rack `r` opens `rackMute_[r]` (`128`-sample fade-in) and immediately resumes pattern triggering **sample-accurately on beat** with zero phase drift.

#### Mandatory Gate Edge-Case Contracts

| Edge Case | Deterministic Behavior & Invariant |
| :--- | :--- |
| **1. `MuteMode::StopSound` vs `MuteMode::StopSteps` (Track-level inside unmuted Rack `r`)** | **`StopSound` (default):** `Mixer` closes the track `MuteRamp` (`128` samples). Once closed and Track FX idle (with no `PreFader`/`PostInsert` sidechain tap), `Sequencer::emit()` skips triggering `Sample`/`Plugin` steps on `(r, t)` (`0` voice steals); existing `StopSound` voices fade out cleanly with the strip ramp and release. **`StopSteps`:** `Mixer` keeps the track strip OPEN (`audible_[r]` bit `t = 1`, `stepMuted_[r]` bit `t = 1`); `Sequencer`/`NoteRouter` suppresses sequencer steps (converting to lock-less `LockOnly`), while ringing tails, long loops, and live pad hits continue sounding until natural `-90 dBFS` sleep. |
| **2. Long Loops / Stems Unmuted Mid-Bar (Silent/Phase-Correct vs Note Retrigger)** | **Default / Zero-Cost Mode:** While a Rack (or `StopSound` track) is settled `Closed`, its active voices are released via `GlobalVoicePool::releaseRack(r)` so muted stems never starve `48`-voice polyphony. On unmute mid-bar, step-sequenced patterns resume on the very next grid hit; a single step-1 stem stays silent until its next step-1 retrigger (avoiding mid-sample glitching or disk seek stalls). **Optional RAM-Resident `PhaseResume` (`playback.loop == true` + `SampleBuffer` RAM-resident + `StretchMode != MasterTempo` + `!governor_.dspHigh()`):** On the `Closed -> Opening` unmute edge, `Sequencer` / `GlobalVoicePool` computes `phaseFrame = ((ppqNow - step1Ppq) * framesPerPpq) % region.loopLength` analytically and starts the voice at `phaseFrame` with a `2 ms` micro-fade-in (zero disk I/O). Under `MasterTempo` or `dspHigh == true`, it deterministically falls back to clean **next-trigger retrigger** (`0` priming spikes). |
| **3. Active FX Tails (`Delay` / `Reverb`) on Muted Rack** | Because `Mixer::stripRack()` places `Rack FX` **before** the Rack `MuteRamp` (`Mixer.cpp:764-775`), muting Rack `r` fades the wet output smoothly over `128` samples (`rackMute_[r]` -> `Closed`). Once `rackMute_[r]` settles `Closed` (and no `PostInsert` sidechain tap subscribes to `Rack r`), `Engine` invokes `fx_.silenceAndClearRack(r)` so silent Reverb/Delay tails behind a closed Rack mute immediately drop to `0%` CPU instead of burning cycles for seconds into a zero-gain fader. Unmuted Racks feeding Project `Send FX` (`Delay`/`Reverb`) keep ringing naturally until `<= -90 dBFS` for `4` blocks. |
| **4. Cross-Rack Sidechain Key Taps (`SidechainGraph`)** | **`PostFader` key targeting a muted Rack/Track:** Because post-fader output of a muted Rack is `0.0f`, `SidechainGraph` resolves the key to `silence_` (`0.0f`) without waking the muted Rack (`0%` CPU). **`PreFader` / `PostInsert` "Ghost Kick" key:** If an audible Track/Rack subscribes to `PreFader` or `PostInsert` on a muted Track/Rack `(r_src, t_src)`, `SidechainGraph` sets `ghostKeyMask_[r_src] |= (1u << t_src)` — keeping **only** that source track awake in Stage A to publish its key tap to `SidechainGraph` while its `MuteRamp` remains `Closed` (`0.0f` audio added to `b.rackBus[r_src]` or `b.mainBus`!). |

### 5.4 `canFastIdleMultiRack()` & `ForkJoin` Greedy LPT Scheduling

```mermaid
flowchart TD
    S["stepTracks() Entry (Core 1)"] --> Q{"canFastIdleMultiRack()?\nsleepingRacks_ == 0xFFFF\nactiveVoices == 0, fx.anyActive == false\nthruRacks == 0, pluginRacks == 0\nrouterEvents == 0, afsKeepAlive == 0"}
    Q -->|"YES (~800 ns, O(1))"| FI["Zero-Cost Fast-Idle:\nrecordSkippedWorker() (Core 3 stays asleep)\nCheck Send/Master FX only"]
    Q -->|"NO"| G["Apply Muted-Rack Zero-Cost Gate\nBuild Active WorkList (rack, track) costs"]
    G --> SA{"Stage A: Active Tracks\n>= 2 items & cost > kForkWakeThreshold?"}
    SA -->|"No"| C1A["Core 1 only -> 1 KB L1 Scratch -> b.rackBus[r]"]
    SA -->|"Yes"| FJA["ForkJoin Greedy LPT (Core 1 + Core 3)\nWhole-Rack partition (or Split-Rack via workerRackBus_[16])"]
    C1A --> SB["Stage B: Mixer::processRacks() via ForkJoin\nRack FX (16x4) -> Rack Strip -> Global Mute/Solo -> Main/Send"]
    FJA -->|"Join + Deterministic Merge"| SB
    SB --> UP["Update 2D Idle-Sleep (idleBlocks_[16][16], sleepingTracks_[16], sleepingRacks_)\nPublish UiFeed::rackPeak[16][2], activeRacksMask, playingRacksMask"]
```

- **`canFastIdleMultiRack()` (`O(1)`, `~800 ns` on empty engine):** Evaluates purely scalar/bitset checks (`sleepingRacks_ == 0xFFFFu`, `!mixerSettling`, `voicePool_.activeCount() == 0`, `!voicePool_.hasDeferredStarts()`, `!ribbon_.scratchActive()`, `router_.blockEvents().empty()`, `keepAlive == 0`, `!fx_.anyActive()`, `thruRacksMask_ == 0` or no active Thru input `> -90 dBFS`, `pluginRacksMask_ == 0`) with **zero `256`-track scans** and **zero `ForkJoin` futex syscalls** (`S0`: `Core 1 <= 1.5%`, `Core 3 <= 0.2%`).
- **Greedy LPT `ForkJoin` Scheduling (`Core 1` `SCHED_FIFO 80` + `Core 3` `SCHED_FIFO 79`):**
  - Stage A builds a compact `WorkItem` list of awake `(rack, track)` indices (typically `1..48` items) with cost weights (`Sample +2`, `MasterTempo +4`, `CLAP Plugin +8`, `ActiveTrackFxUnit +3`, `Thru +1`), sorted descending by cost.
  - **Whole-Rack Affinity First:** When `>= 2` Racks are active, LPT assigns whole Racks to `Core 1` vs `Core 3` so each Rack accumulates directly into `b.rackBus[r]` (`8 KB`) in deterministic `t = 0..15` order with zero contention.
  - **Single-Rack Heavy Split Fallback:** When `1` Rack dominates (`> 75%` load), LPT splits `(r, t)` across `Core 1` (writing `b.rackBus[r]`) and `Core 3` (writing `workerRackBus_[r]`, `8 KB`), merged deterministically by `Core 1` after `ForkJoin::run()` joins (`0.0` ULPs parity with `dsp_threads = 0`).

---

## 6. Decision 5 — 2-Stage Concurrent Mixer & Sparse Track FX (`64` Active Insert Chains)

> **Current-state note (PR #166, Pro Groovebox):** the shipped sizing is `3 Track / 3 Rack / 2 Send A / 2 Send B / 3 Master` = `103` logical / `439` physical slots, `128` pooled 3-unit Track chains, `64` voices (`48` soft cap) and `32` stretch lanes. The `PR #38` record below is retained as history.

### 6.1 Stage A: Per-Track Render, Sparse FX (`fxMap[16][16]`), Strip & Direct Rack Accumulation

1. **Per-Worker `1 KB` L1 Scratch Buffer:** Eliminates `b.track[256]` (`128 KB`). Each worker (`Core 1`, `Core 3`) holds one L1-resident scratch pair: `StereoBlock trackBuf` (`512 B`) + `StereoBlock sendBuf` (`512 B`) = **`1,024 B` (`1 KB`)**, plus `gains[4 * 64]` (`1,024 B`) and `muteGain[64]` (`256 B`).
2. **Sparse Track FX Pool (`64` Active Insert Chains, `174` Logical / `462` Physical `FxProcessor` Slots):**
   - `FxSlotBank` replaces `96` single-scene Track slots with **`64` pooled Track Insert Chains × `6` serial units = `384` Track `FxProcessor` slots** (`0..383`), indexed via **`std::array<std::array<std::int8_t, kTracks>, kRacks> fxMap_`** (`256 B`, `-1 = bypass/no chain`, `0..63 = allocated chain index`), alongside `64` Rack FX slots (`16 × 4`, `384..447`), **`4` Send A (`448..451`) + `4` Send B (`452..455`)** global FX slots, and `6` Master FX slots (`456..461`) = **`462` physical sparse slots** (**`174` logical slots**: `96` Track + `64` Rack + `8` Dual Send A/B + `6` Master; see `base::kTotalFxChainSlots = 174`, `base::kSparseTotalFxChainSlots = 462`).
   - `FxSlotBank::activeSlotsMask_` and `occupiedMask_` expand to `std::array<std::uint64_t, 8>` (`512 >= 462` bits) for `O(active)` bit-scans.
   - All `462` slots run strictly under **`fx::Instances::OnDemand`** via `DevicePool` + `RetireQueue` (`kGraceBlocks >= 2`), holding `0` DSP instances when `Off`. Adding an effect on a track without a chain claims a free index from `uint64_t allocatedChainsMask_` off-thread (`EngineBridge`); removing the last non-`Off` slot returns it once retired. Attempting to allocate a `65th` active Track FX chain is rejected cleanly in `domain/` with an explicit user warning.
3. **2D Track Strips (`params_[16][16]` + `24 KB` Ramps):**
   - `Mixer::params_[16][16]` (`2,048 B`), `locks_[16][16]` (`6,144 B`), and packed `StripRampState` (`4 × GainRamp` + `MuteRamp` = `96 B × 256 = 24,576 B = 24.0 KB`) persist per `(rack, track)` without per-track `1 KB` ramp scratch arrays.
   - Stage A executes for each awake `(r, t)`:
     1. Render source (`GlobalVoicePool::renderTrack(r, t)` + `ThruSource[r][t]` + `InstrumentSource*[r][t]`) into worker's `trackBuf` (`512 B`).
     2. If `fxMap_[r][t] >= 0`, sanitize and execute `fx_.processTrackChain(fxMap_[r][t], trackBuf.l, trackBuf.r)` (plus `AnalogFilterSlot` wrapper if `(r, t)` owns AFS).
     3. Run `StripKernels::strip` using worker L1 scratch `gains` / `muteGain`, accumulating post-fader output directly into `b.rackBus[r]` (`8 KB`, or `workerRackBus_[r]` when split) and send tap into `sendAccum` (`b.sendBus`). If `(r, t)` has `outAssign != OutputAssign::Master` (or fading assignment), accumulate into `OutputRouter`'s `4` pair staging buffers (`2 KB`).
     4. If `r == focusedRack_`, store `StereoMeter` into `meters_.peak[t]` -> published into **`UiFeed::peak[0..15]`**.

### 6.2 Stage B: `Mixer::processRacks()` (`ForkJoin`) & Real Rack Telemetry

1. **`Mixer::processRacks(b, hooks, fj)`:**
   - Operates across active/settling Racks (`workMask = b.activeRacksMask | busyRackRamps_ | unsettledRackMutes_`), parallelized across `Core 1 + Core 3` via `ForkJoin`.
   - For each active Rack `r`:
     1. Run `Rack FX` (`4` serial slots `rackSlot(r, 0..3)` via `fx_.processRackChain(r, blk.l, blk.r)`, wrapped by `AnalogFilterSlot` if `Rack r` owns AFS).
     2. Run Rack strip (`rackParams_[0..15]`, `rackRamps_[0..15]`, `rackMute_[0..15]`) enforcing **real global Rack Mute/Solo (`audibleRacks_`)** across all `16` Racks (eliminating Draft 4's `[scene][rack]` indirection).
     3. Publish `SidechainGraph` Rack taps (`PreFader`, `PostInsert`, `PostFader`).
     4. Accumulate audible Rack output into `b.mainBus` (or `OutputRouter` if `Rack::output != Master`) and `rackSendTap_[r]` into `b.sendBus`.
     5. Record `rackMeters_[r]` (`StereoMeter`) into **`UiFeed::rackPeak[16][2]`** and `rackClip` (`uint16_t`).
2. **Stage C (`Dual Global Send A/B Pre-Master` -> `processMaster` -> `OutputRouterStage` — `PR-MR-05` `7d9be148`):**
   - `Mixer::processSend` runs Project-global **Dual Send A + Send B** (`4` slots each = `8` Send slots, `-90 dBFS` Send B idle-sleep) -> `returnRamp_` -> **Pre-Master return summing** (`return_before_master`, before `Master FX`) -> `meters_[kMeterSend]`.
   - `Mixer::processMaster` sums Dual Send A/B returns + Main + Input monitor + Master fader + Aux (preview/click) -> Project-global `Master FX` (`6` slots) -> Master Limiter + `AnalogFilterSlot` (`Master` owner) -> `meters_[kMeterMaster]`.
3. **Real `UiFeed` Multi-Rack Additions (`Engine.h`):**
   - `float rackPeak[kRacks][2] {};` (`128 B`)
   - `std::uint16_t rackClip = 0;` (`2 B`)
   - `std::uint16_t activeRacksMask = 0;` (`2 B`: Racks producing audio / tails this block)
   - `std::uint16_t playingRacksMask = 0;` (`2 B`: non-muted/audible Racks actively running on the sequencer grid)
   - `std::uint8_t focusedRack = 0;` (`1 B`)

---

## 7. Exact Memory/CPU Budget & 4-PR Implementation Contract (`PR-MR-01`..`PR-MR-04`)

### 7.1 Two-Plane Target Memory & CPU Budget (`i.MX6Quad`, `1,016,612 KiB` DDR3, `0` Swap)

RAM governance on the `1,016,612 KiB` (`~992.8 MiB`) DDR3 / `0` swap target is split into two explicit planes (referencing `SamplePool::defaultLimitBytes()` = `512 MB` in `src/services/library/SamplePool.h` and `<= 720 MB` burn-in ceiling in `docs/HARDWARE-BURNIN-CHECKLIST.md`):

- **Plane A — Engine Efficiency & Synthetic Benchmark `S0`/`S2` (Light Test Fixture):**
  - Base empty runtime: `~30–40 MB`.
  - Synthetic `S2` benchmark fixture (light samples `<= 60 MB`, `16` Racks / `48` voices / `64` FX): **`< 120–150 MB` RSS** (`0` monotonic growth over `30 min`).
  - Purpose: protect Cortex-A9 `32 KB` L1D / `1 MB` L2 cache locality and `186 MB/s` DDR3 `memcpy` throughput on the `1.45 ms` RT block hot-path, and catch memory leaks early.
- **Plane B — Operational Production Ceiling (`<= 700–720 MB` RSS on `1,016,612 KiB` DDR3, `0` swap):**
  - `SamplePool`: **`512 MB`** RAM (`SamplePool::defaultLimitBytes()` on 32-bit SP-16) + **`64 MB`** LRU undo/preview cache + `DiskStreamer` (`Role::Stream`) for long stems.
  - `DevicePool` (Studio DSP incl. `MultiDelay`/`MultiReverb`) + external **CLAP** plugins: **`64–128 MB`** operational budget (keeping per-instance DSP workspaces compact `~1–2 MB` for L2 locality without artificially choking `DevicePool` to `24 MB`).
  - `mlock` (`ERR-12`): surgical `mlockall(MCL_CURRENT)` / `base::os::shouldSurgicalLockMapLine` (`<= 64–128 MB` on code/RT tables, excluding `[heap]` and `galcore`; **NEVER `MCL_FUTURE`**).
  - OS + `galcore` (`16 MiB` `SZ_16M`, VRAM `<= 10.5 MB` / `<= 768 KiB` VBO) + Linux page cache + anti-OOM headroom (`0` swap): **`~250–300 MB`**.

| Component / Subsystem | Structure / Allocation Scope | Exact Footprint (Plane A / Plane B) | RT Allocation Rule |
| :--- | :--- | :--- | :--- |
| **`BlockBuffers` (`b_`)** | `rackBus[16]` (`8 KB`) + `workerRackBus[16]` (`8 KB`) + `main/send/aux/master/workerSend` (`2.5 KB`) + `OutputRouter` pairs (`2 KB`) + masks (`~1 KB`) | **`~21.5 KB`** (`-106.5 KB` vs `track[256]`) | Allocated once in `Engine` ctor |
| **2D Idle-Sleep Watcher** | `idleBlocks_[16][16]` (`256 B`) + `sleepingTracks_[16]` (`32 B`) + `sleepingRacks_` (`2 B`) + Thru/Plugin/Ghost masks (`100 B`) | **`390 B`** (`290 B` core watcher) | Inline members on `Engine` |
| **`Mixer` (`256` Tracks + `16` Racks)** | `params_[16][16]` (`2 KB`) + `ramps_/mute_[16][16]` (`24 KB`) + `locks_/mod_[16][16]` (`13.2 KB`) + `rackParams_/Ramps_/SendTap_[16]` (`9.8 KB`) + per-worker `1 KB` L1 audio + `1.25 KB` ramp scratch (`4.5 KB`) + meters (`3.5 KB`) | **`~57.0 KB`** | `0` RT allocs; L1-hot per worker |
| **`GlobalVoicePool(48)` + Envelopes** | `TrackVoice[48]` (`~154 KB`) + `AmpEnvelopeLanes<48>` (`~6 KB`) + per-`(r, t)` `Playback`/`Locks`/`Env`/`Ptrs` (`~80 KB`) | **`~240.0 KB`** | Pre-allocated in `prepare()` |
| **`StretcherBank` (`24` Pooled Lanes)** | `WSOLA` / `PVOC` lanes + per-lane grain scratch (`24` lanes, `DspBudgetGovernor` soft-capped) | **`~3.0–5.0 MB`** | Built off-thread via `ObjectSwap` |
| **Sparse `FxSlotBank` (`174/462` Slots) & CLAP** | `fxMap_[16][16]` (`256 B`) + `384` Track + `64` Rack + `8` Dual Send A/B + `6` Master `FxProcessor` shells + `activeSlotsMask_[8]` | **`~1.0 MB`** shells; **Plane A:** `~4–28 MB`; **Plane B:** **`64–128 MB`** `DevicePool` + CLAP (`~1–2 MB` per-instance DSP workspaces) | `OnDemand` via `DevicePool` + `RetireQueue` |
| **`SidechainGraph` (83 Buses / 275 Nodes)** | `64` sparse Track tap slots + `16` Rack + `Send A` + `Send B` + `Master` (`83` buses) double-buffered `64`-frame stereo rings | **`~240.0 KB`** | Fixed array, `0` RT allocs |
| **`NoteRouter` + `Sequencer` + `MidiStage`** | `NoteEvent[256] × 2` (`16 KB`), `PendingOff[1024]` (`16 KB`), `TxTrack[16][16]`, `ThruSource[16][16]` (`4 KB`) | **`~95.0 KB`** | Fixed inline members |
| **Host + Model + `PatternData` + UI + Samples** | `livesp16` ELF/libs (`~8 MB`) + `Project`/`PatternData` (`~4 MB`) + `GlesRenderer` (`~4 MB`, `768 KiB` VBO) + `SamplePool` | **Plane A:** `~76 MB` (light fixture `<= 60 MB`); **Plane B:** **`512 MB`** `SamplePool::defaultLimitBytes()` + **`64 MB`** LRU undo/preview + `Role::Stream` stems | Off-thread `Worker` / `Stream` |
| **Total `livesp16` Process RSS Ceiling** | **Full Concurrent Multi-Rack (`16` Racks, `48` Voices, `64` Track FX + Rack/Send/Master FX)** | **Plane A (`S2` light fixture):** `< 120–150 MB` RSS (`~30–40 MB` empty base, `0` growth/`30 min`)<br>**Plane B (Operational Production):** **`<= 700–720 MB` RSS** (`mlock <= 64–128 MB` surgical; `~250–300 MB` OS + `galcore` `SZ_16M` + page cache + anti-OOM headroom) | **`0` RT heap allocations (`rt-lint = 0`)** |

**CPU & Deadline Ceilings (`700,000`-Cycle / `1.45 ms` Block Deadline, `128×3` ALSA Period):**

| Operating Scenario | `Core 1` (`Role::Audio`) | `Core 3` (`Role::Dsp`) | `Core 0` (`Role::Ui` + GPU) | Gate Enforcement |
| :--- | :---: | :---: | :---: | :--- |
| **`S0` Empty / All-Sleep Idle** | **`<= 1.5%`** (`~800 ns` `canFastIdleMultiRack()`) | **`<= 0.2%`** (`0` futex wakes) | `<= 15%` (damage skip) | `sleepingRacks_ == 0xFFFFu`, `skippedWorkers()` increments |
| **`S1` Active Multi-Rack Typical (`4` Racks, `16` Voices, `12` FX)** | `<= 35%` | `<= 35%` | `<= 25% @ 60 FPS` | Whole-Rack `ForkJoin` + Zero-Cost Gate on muted Racks |
| **`S2` Heavy Concurrent Stress (`16` Racks, `48` Voices, `64` FX)** | **`<= 70.0%`** (`490k` cycles) | **`<= 70.0%`** (`490k` cycles) | **`<= 25% @ 60 FPS`** | Greedy LPT `ForkJoin` + `DspBudgetGovernor (80% / 560k cycles)` |

### 7.2 5-PR Implementation Contract (`PR-MR-01` .. `PR-MR-05` — Merged @ `7d9be148`)

Every PR MUST maintain `tools/lint/check-deps.py = 0`, `tools/lint/rt-lint.py = 0`, `tools/lint/lint-specifics.py = 0`, `sp16_safety_preflight = PASS`, and `ATLAS-SYNC`:

| PR ID | Scope & Allowed Modules | Exact File Impact & Key Deliverables |
| :--- | :--- | :--- |
| **`PR-MR-01`** | **Unified 16-Rack Model, Schema & `.prj` Interop** (`base`, `model`, `params`, `edit`, `services`) | `src/base/Limits.h`, `Types.h` (`kRacks = 16`, `kMaxActiveTrackChains = 64`, `RackIndex`); `src/model/Enums.h` (`LaunchMode`, `AfsTargetKind`, `PatternScope::Rack`); `src/model/Track.h`, `Scene.h`, `Project.h`, `fields.def` (eliminate `rackBuses[16]` & `Track::rackBus`, promote Rack bus + project-global Send/Master/Routing/AFS); `src/params/catalogue.def`, `Params.*`; `src/edit/Commands.*`, `src/domain/ModelSlots.h`, `SceneOps.*`; `src/services/store/Bundle.cpp`, `ModelCodec.h` (`kProjectSchema = 3`, `kSceneSchema = 2` CBOR migration); `src/services/interop/sp16/Importer.cpp`, `Exporter.cpp` (`LaunchMode::Exclusive` mapping). |
| **`PR-MR-02`** | **Always-Running Sequencer, 2D `NoteRouter`, `GlobalVoicePool(48)` & Multi-Rack Sources** (`engine/notes`, `engine/seq`, `engine/voice`, `engine/sources`, `engine/mod`, `engine/midi_rt`) | `src/engine/notes/NoteEvent.h` (`uint8_t rack` in padding), `NoteRouter.*` (`2D [16][16]`, `kMaxEvents = 256`, per-Rack `groups_[16][8]`, `audible_[16]`, `stepMuted_[16]`); `src/engine/seq/ScenePatternSwitcher.*`, `Sequencer.*` (concurrent Rack iteration, `kMaxPendingOffs = 1024`, `playingRacksMask_`), `PerfStage.*`, `ChainPlayer.*`, `Arranger.*`; `src/engine/voice/GlobalVoicePool.*` (integrated `AmpEnvelopeLanes<48>`, `releaseRack()`, cross-rack stealing), `stretch/StretcherBank.*`; `src/engine/sources/SourceBank.*`, `SampleInstrument.*`, `ThruSource` `[16][16]`, `InstrumentSource*` `[16][16]`; `src/engine/mod/LfoStage.*`, `ModMatrix.*`, `MotionPlayer.*`, `Ribbon.*`; `src/engine/midi_rt/MidiStage.*`, `MidiInApply.cpp`, `MidiOutGen.cpp`. |
| **`PR-MR-03`** | **2-Stage Mixer, Sparse 64-Chain FX, 2D Idle-Sleep & `ForkJoin`** (`engine/`, `engine/mix`, `engine/fx`, `engine/afs`, `engine/scene`, `engine/bridge`) | `src/engine/BlockBuffers.h`, `Engine.h/.cpp` (`rackBus[16]`, `workerRackBus_[16]`, `2D` Idle-Sleep `idleBlocks_[16][16]`/`sleepingTracks_[16]`/`sleepingRacks_`, `canFastIdleMultiRack()`, Muted-Rack Zero-Cost Gate, remove `activateScene()`, add `setFocusedRack()`, `UiFeed::rackPeak[16][2]`/`playingRacksMask`); `src/engine/fx/FxSlotState.h`, `FxSlotBank.*` (`fxMap_[16][16]`, `64` sparse chains = `458` total slots, `activeSlotsMask_[8]`), `SidechainGraph.*` (sparse `64` track taps + Ghost-Key keep-alive); `src/engine/mix/Mixer.*`, `TrackSlot.*`, `OutputRouterStage.*` (Stage A `1 KB` L1 scratch + `24 KB` ramps; Stage B `processRacks()`); `src/engine/afs/AnalogFilterSlot.*`; `src/engine/scene/SceneImage.*`, `src/engine/bridge/EngineBridge.*`, `EngineMsg.h`, `ParamApply.cpp`. |
| **`PR-MR-04`** | **Domain, Host, UI Telemetry & Target Certification** (`domain`, `app`, `gui`, `surface`) | `src/domain/EngineSync.*`, `Projects.*`, `PadTriggers.*`, `FxEdits.*`, `Performer.*`; `src/app/EngineHost.*`, `Document.*`, `UiSync.*`, `MidiHost.*`, `PluginHost.*`; `src/gui/` (`SceneView`, `MixerScreen v2`, `DeviceView`, `ContextBar`, `StatusRow` binding real `rackPeak[16][2]`, `activeRacksMask`, `playingRacksMask`, `focusedRack`) & `src/surface/` (`LampRules`, `PadModes`, `StepKeys`); full host & `armel softfp <= GLIBC_2.13` hardware bench certification (`S0` `C1 <= 1.5%`, `C3 <= 0.2%`, `~800 ns`; Plane A synthetic `S2` `< 120–150 MB` RSS w/ `0` growth/`30 min`; Plane B operational `<= 700–720 MB` RSS on `1,016,612 KiB` DDR3, `0` RT allocs). |
| **`PR-MR-05`** (`PR #38`, `7d9be148`) | **Hardening Seams, Concurrent CLAP, Dual Send A/B Pre-Master & Forensic QA** | Physical `462`-slot / logical `174`-slot lifecycle (`adoptPhysical`), Dual Global Send A (`160..163`) + Send B (`164..167`) + Master (`168..173`) Pre-Master return summing (`return_before_master`, `-90 dBFS` Send B idle-sleep), concurrent multi-rack CLAP (`700 MiB` `canMountPlugin`, `ScopedDenormalsOff`), `64`-chain cap + `85%/70%` DSP notice, cross-rack `SidechainGraph` (`83` buses / `275` nodes), `<= 1024 B` `StageAScratch`, sequence-tagged `EngineBridge::drain()`, forensic QA (`5/5` mutants killed, `mallinfo2` live PASS, `unit-armel <= GLIBC_2.13`). |

---

## 8. Verification, Hardware Parity & `ATLAS-SYNC` Obligations

1. **Static & SoD Verification Gates (Every PR):**
   - `python projects/livesp16/tools/lint/check-deps.py` exits `0` (strict acyclic module DAG preserved).
   - `python projects/livesp16/tools/lint/rt-lint.py` exits `0` (`0` allocations, locks, or exceptions across `src/engine/`, `src/fx/`, `src/dsp/`).
   - `python projects/livesp16/tools/lint/lint-specifics.py` exits `0` (all dimensions via `base::Limits.h`, NEON restricted to `src/base/simd/`).
   - `sp16_safety_preflight` returns `PASS` across all modified C/C++ translation units (`FPSCR.FZ|DN = 0x63000010`, `ERR-11` pin `133 = 0`, `ERR-12` `MCL_CURRENT` only, `RED-09` slave-first ALSA teardown).
2. **Functional, Chaos & Performance Certification (`tests/` by `qa-test-engineer` under strict SoD):**
   - **CBOR & `.prj` Migration:** Bit-exact `.sixteen` (Draft 1/Draft 4 -> `kProjectSchema = 3`, `kSceneSchema = 2`) collapse (`scenes[r].rackBuses[r] -> racks[r]`), `.prj` import/export with `LaunchMode::Exclusive`, and `AtomicWriter` crash/torn-rename tests.
   - **Concurrent Multi-Rack Parity & Determinism:** `ForkJoin` `dsp_threads = 0` vs `1` bit-exact (`0.0` ULPs), per-Rack Choke Group isolation, `NoteEvent(rack, track)` size assertion, `GlobalVoicePool(48)` cross-rack stealing + `AmpEnvelopeLanes<48>`.
   - **2D Idle-Sleep & Zero-Cost Gate:** Empty engine `canFastIdleMultiRack()` `~800 ns` (`S0` `C1 <= 1.5%`, `C3 <= 0.2%`), muted Rack `0` voice steals / `0` decode / PPQ phase lock across mid-bar unmutes, Ghost Sidechain `PreFader` keep-alive, and two-plane DDR3 ceiling on `armel softfp <= GLIBC_2.13` (Plane A synthetic `S2` `< 120–150 MB` RSS w/ `0` growth/`30 min`; Plane B operational `<= 700–720 MB` RSS with `SamplePool::defaultLimitBytes()` = `512 MB`, `DevicePool` + CLAP `64–128 MB`, and `mlock` `<= 64–128 MB`).
3. **Mandatory `ATLAS-SYNC` Closure Gate:**
   - Every PR closing `PR-MR-01..PR-MR-04` MUST update `projects/livesp16/docs/atlas/` and `dist/livesp16-atlas/index/` (`python3 projects/livesp16/tools/atlas/build-livesp16-corpus.py`), verify `hal-symbols-catalog.json` / `livesp16-atlas-index.json`, and run `npm.cmd test` (`tests/sp16-atlas-mcp.test.js` + `tests/unified-atlas-and-hal.test.js`) to `100%` pass.
   - **ATLAS-SYNC:** Grounded in `sp16-atlas` MCP (`sp16_hardware_query(domain="live_limits")` `memTotalKb: 1016612, swapTotalKb: 0`; `sp16_unified_atlas_query(command="verify", target="all")` `ok=true, errorCount=0`; `livesp16` corpus `FRESH`, `sourceTreeDigestSha256: be94e094310a3e2824b4e0b6d5a0b2316cb84ae12724befcc22a6c76db67b5e6`). Updated only `projects/livesp16/docs/00-inception/` allowlist on branch `docs/ram-budget-and-v001-versioning`.
