---
id: ADR-TWL-01
title: "ADR-TWL-01: Two-Layer 16x16 Scene/Rack Model, 3-Scope Pattern Selection, Undoable Commands & Crash-Safe Persistence"
type: architecture-decision
status: accepted
date: 2026-12-04
target_profile: livesp16-twl-v4.2 / sp16-1.60-interop
tags:
  - adr
  - adr-twl-01
  - model
  - two-layer
  - rack-bus
  - pattern-scope
  - cbor
  - atomic-writer
---

# ADR-TWL-01: Two-Layer 16x16 Scene/Rack Model, 3-Scope Pattern Selection, Undoable Commands & Crash-Safe Persistence

> **Decision ID:** `ADR-TWL-01`  
> **Status:** `Accepted (Binding — Wave 0 Inception, PR-TWL-00)`  
> **Date:** `2026-12-04`  
> **Author:** `chief-architect` (Tier 1)  
> **Companions:** `ADR-TWL-02` (DeviceChain & DSP) · `ADR-TWL-03` (Sidechain DAG & ForkJoin) · `ADR-TWL-04` (UI & GPU)  
> **Clean-Room & Secret Hygiene (`INV-FW-03`):** Zero literal `dm-crypt` key filenames, zero RFC 1918 LAN IPs, zero host paths.

---

## 1. Context & Architectural Drivers

The baseline `livesp16` model (`projects/livesp16/src/model/`) mirrors the stock SP-16 structure:

1. **Flat Single-Layer Bus Model:** `model::Scene` (`src/model/Scene.h`) owns `16` `Track` instances (`base::kTracks`), `16` `Pattern` instances (`base::kPatterns`), a single `sendFx` `EffectSlot`, a single `masterFx` `EffectSlot`, `SceneRouting`, and `std::optional<AfsSettings>`. There is no intermediate sub-mix/group bus layer between `Track`s and `Master`.
2. **Global-Only Pattern Cursor:** `model::ProjectSettings` (`src/model/Project.h`) holds a single `int currentPattern = 0`. Switching patterns forces all `16` tracks across the active scene to jump together, preventing independent per-scene or per-track pattern polyrhythms and live remixing.
3. **Strict Module DAG (`tools/lint/check-deps.py`):** `src/model/` may include ONLY `src/base/`. `src/edit/` may include `["base", "model", "params"]`. `src/services/` may include `["base", "hal", "model", "params", "edit", "dsp"]`.
4. **Reflection & Persistence Guarantees (`src/model/fields.def`, `src/services/store/`):** Every persisted struct member (except `Unknown unknown`) MUST be registered in `fields.def` with a unique, non-renumbered CBOR tag, and all saves to USB FAT32 media MUST survive abrupt power loss (`H-1`).

---

## 2. Decision 1 — Two-Layer `16×16` Model (`model::RackBus` inside `model::Scene`)

We extend `model::Scene` from a flat `16`-track container into a deterministic **Two-Layer `16×16` Mixing & Routing Model**:

- **Layer 1 (`16` Tracks):** Existing `std::array<Track, base::kTracks> tracks` (`0..15`), representing Sample, Thru, MIDI, AS-1, or CLAP Instrument tracks.
- **Layer 2 (`16` Rack Buses):** Add `inline constexpr int kRackBuses = 16;` to `src/base/Limits.h` (satisfying `lint-specifics.py` zero-magic-constant rule) and add `std::array<RackBus, base::kRackBuses> rackBuses{};` to `model::Scene`.
- **`model::RackBus` Structure (`src/model/Scene.h` / `Track.h`):**
  - `std::string name{};` and `int colour = -1;` (`-1` = default palette colour).
  - `int volume = 100;` (`0..127`, GainLaw parity with `Track::volume`).
  - `int pan = 0;` (`-64..+64`).
  - `bool mute = false, solo = false;`
  - `OutputAssign output = OutputAssign::Master;` (allowing Rack Buses to feed `Master` or assignable hardware outputs `Out12..Mono8`).
  - `Send send{};` (`0..127` pre-fader send tap to the Send Bus).
  - `DeviceChain deviceChain;` (`4` slots per Rack Bus; see `ADR-TWL-02`).
  - `SidechainSource sidechain{};` (optional sidechain key source for Rack Bus dynamics/filter devices; see `ADR-TWL-03`).
  - `Unknown unknown{};` (forward-compatibility preservation).
- **Track-to-Rack Assignment:** `model::Track` gains `std::int8_t rackBus = -1;` (`-1` = direct to `OutputAssign`, `0..15` = routed into `Scene::rackBuses[rackBus]`) plus optional `SidechainSource sidechain{};`.
- **Real-Time Mirror (`engine::scene::SceneImage`):** `SceneImage` (`src/engine/scene/SceneImage.h`) mirrors `RackBus` strips, routing indices, and device chain states as trivially copyable POD (`static_assert(std::is_trivially_copyable_v<SceneImage>)`), built on worker/message threads and installed atomically via `EngineBridge::install`.

```mermaid
flowchart LR
    subgraph M["Message Thread (model + edit)"]
        CMD["edit::Command\n(SetParam / Exchange / Group)"] -->|"apply / inverse"| PRJ["model::Project\n16 Scenes x (16 Tracks + 16 RackBuses + 16 Patterns)"]
        PRJ -->|"buildSceneImage()"| IMG["engine::scene::SceneImage\n(Trivially Copyable POD)"]
    end
    subgraph R["3-Scope Pattern Resolver"]
        PS["PatternScope::{Global, Scene, Track}"]
        PS -->|"Global"| GP["ProjectSettings::currentPattern"]
        PS -->|"Scene"| SP["Scene::scenePattern"]
        PS -->|"Track"| TP["Scene::trackPatterns[0..15]"]
    end
    PRJ --> PS
    IMG -->|"EngineBridge SPSC + RetireQueue >=2 blocks"| ENG["Audio Thread (Engine)"]
    PRJ -->|"saveBundle() Worker"| AW["AtomicWriter Mode::Fat\n(.sixteen CBOR + B.commit)"]
```

---

## 3. Decision 2 — 3-Scope Pattern Selection (`PatternScope` & `trackPatterns`)

To support classic global pattern switching alongside independent per-scene and per-track pattern performance without breaking stock workflows:

1. **Enumeration (`src/model/Enums.h`, appended at end):**
   ```cpp
   enum class PatternScope : std::uint8_t { Global, Scene, Track };
   ```
2. **Model Fields:**
   - `ProjectSettings`: add `PatternScope patternScope = PatternScope::Global;`.
   - `Scene`: add `std::uint8_t scenePattern = 0;` and `std::array<std::uint8_t, base::kTracks> trackPatterns{};` (each element clamped `0..base::kPatterns - 1`, default `0`).
3. **Deterministic Pattern Resolution Rule:**
   For active scene `s` (`0..15`) and track `t` (`0..15`), the effective pattern index `effectivePattern(s, t)` is resolved strictly as:
   - `PatternScope::Global` -> `project.settings.currentPattern`
   - `PatternScope::Scene` -> `project.scenes[s].scenePattern`
   - `PatternScope::Track` -> `project.scenes[s].trackPatterns[t]`
4. **Scope-Transition & Quantization Semantics:**
   - Switching `PatternScope` does NOT destructively overwrite `trackPatterns` or `scenePattern`; each scope retains its last-selected indices so toggling `Global -> Track -> Global` is lossless.
   - Live pattern switches in `engine::seq::ScenePatternSwitcher` remain quantized by `ProjectSettings::patternQuantize` (`Off`, `Step`, `Beat`, `Bar`, `Pattern`), supporting per-track pass boundaries when `PatternScope::Track` is active.

---

## 4. Decision 3 — Undoable `edit/` Commands & `fields.def` Registration

- **Strict Mutation Boundary:** UI (`gui/`) and domain controllers (`domain/`) NEVER mutate `Project`, `Scene`, `RackBus`, or `trackPatterns` directly. Every edit dispatches an `edit::Command` (`src/edit/Commands.h`):
  - Scalar/enum parameters (`RackBus::volume`, `pan`, `mute`, `solo`, `Track::rackBus`, `ProjectSettings::patternScope`, `Scene::scenePattern`, `Scene::trackPatterns[t]`): mutated via `edit::SetParam` (`params::ParamId`, `base::Scope`, `Coalesce::Yes/No`) with exact raw-value inverses.
  - Structural edits (copy/clear/swap `RackBus`, multi-track pattern switch, `DeviceChain` slot reorder/insert/remove): mutated via `edit::Exchange<T>` or `edit::CommandGroup` so undo/redo is bit-exact and `UndoStack` tracks memory via `DeepSize.h`.
- **Compile-Time Reflection (`src/model/fields.def`):**
  - Every new struct (`RackBus`, `SidechainSource`, `DeviceChain`) and every new member of `Track`, `Scene`, and `ProjectSettings` MUST be declared in `fields.def` with monotonically increasing per-struct CBOR tags (never reusing or shifting existing tags `1..N`).
  - `Reflect.h` static assertions enforce 100% member-to-tag coverage at compile time.

---

## 5. Decision 4 — CBOR `.sixteen` Backward Compatibility & `.prj` Import Mapping

- **Sparse CBOR Encoding (`ModelCodec.h` & `Bundle.h`):**
  - `ModelCodec` omits any field equal to its C++ struct default and decodes missing tags from default-constructed structs.
  - Existing `.sixteen` bundles (`kBundleSchema = 1`, `kProjectSchema = 2`, `kSceneSchema = 1`) created prior to `ADR-TWL-01` decode cleanly with:
    - `patternScope = PatternScope::Global`
    - `scenePattern = project.settings.currentPattern`
    - `trackPatterns = {0}` (resolved to `currentPattern` under `Global` scope)
    - `rackBuses[0..15]` at unity defaults (`volume = 100`, `pan = 0`, `mute = false`, `DeviceChain` all `Off`), `Track::rackBus = -1` (direct output).
  - Unknown tags from future builds round-trip untouched via `Unknown::fields`.
  - Any schema bump (`kSceneSchema`) is gated solely if non-default structural invariants require older readers to open read-only; additive tags remain backward-compatible.
- **Stock `.prj` Import Mapping (`src/services/interop/sp16/Importer.h`):**
  - Stock `.prj` / `data.rsm` containers lack Rack Buses and per-track pattern cursors.
  - `importTree()` / `importPrj()` maps stock tracks `0..15` with `rackBus = -1`, `PatternScope::Global`, `scenePattern = importedCurrentPattern`, and `trackPatterns` seeded to `importedCurrentPattern`.
  - Stock `InsertFx0/1`, `SendFx`, and `MasterFx` map into `DeviceChain` per `ADR-TWL-02`, logging all non-1:1 transformations in `MigrationReport`.

---

## 6. Decision 5 — Crash-Safe Atomic FAT32 Persistence (`H-1`)

All bundle writes (`services::store::saveBundle`) and sidecar writes (`writeFileAtomically`) MUST execute off the audio/UI threads (`Role::Worker`) via `services::store::AtomicWriter` (`src/services/store/AtomicWriter.h`):

1. **FAT32 / exFAT Journaled Protocol (`Mode::Fat` via `detectMode()`):**
   - `0. Staging`: write dirty `.cbor` chunks into `B.tmp-<pid>-<random>/`; hard-link (or copy) clean chunks, `samples/`, `plugins/`, and `source/` via `carryOver()`.
   - `1. Seal`: `fsync()` all staged files and directory, rename staging -> `B.new`, `fsync(<parent>)`.
   - `2. MoveOld`: write & `fsync()` `B.commit` journal (`Step::MoveOld`), rename `B` -> `B.bak`, `fsync(<parent>)`.
   - `3. Install`: write & `fsync()` `B.commit` (`Step::Install`), rename `B.new` -> `B`, `fsync(<parent>)`.
   - `4. Clean`: write & `fsync()` `B.commit` (`Step::Clean`), remove `B.bak` and `B.commit`, `fsync(<parent>)`.
2. **Torn-Rename Recovery (`recover()` / `recoverLeftovers()`):**
   - On FAT32 power loss during rename, both directory entries may share cluster chains. Recovery NEVER deletes a potentially shared directory; it renames the stale entry aside to `B.orphan-<n>`, promotes the newest complete bundle to `B`, and sets `Recovery::needsDiskCheck = true`.

---

## 7. Verification & Acceptance Criteria (Wave 1+)

- `python projects/livesp16/tools/lint/check-deps.py` exits `0` (`model -> [base]`, `edit -> [base, model, params]`).
- `python projects/livesp16/tools/lint/lint-specifics.py` exits `0` (zero hardcoded `16` literals outside `base/Limits.h`).
- `tests/unit/model` & `tests/unit/services` certify CBOR round-trip, legacy `.sixteen` backward-compatibility decode, `.prj` import parity, `edit::UndoStack` bit-exact inverses, and `AtomicWriter::Fault::{Crash, Torn, Fail}` recovery.
