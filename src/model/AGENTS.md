# `src/model/` — Persistent Project Model Rules (`livesp16`)

## 1. Purpose & Ownership
`src/model/` defines plain C++20 value structs for the persistent `.sixteen` document tree (`Project`, `Scene`, `RackBus`, `Track`, `Pattern`, `StepCell`, `StepLock`, `EffectSlot`, `DeviceChain`).
- Owned exclusively by the message thread; mutated only via `edit::Command` (`src/edit/`).
- The audio thread (`src/engine/`) NEVER reads `model::Project` directly; it consumes trivially copyable `engine::scene::SceneImage` snapshots.

## 2. Module DAG (`tools/lint/check-deps.py`)
- **Allowed includes:** `base/*` and standard C++20 headers only (`model -> [base]`).
- **Forbidden includes:** `params/`, `edit/`, `dsp/`, `fx/`, `engine/`, `services/`, `domain/`, `surface/`, `gui/`, `hal/`, `platform/*`.
- **Forbidden macros/headers (`tools/lint/lint-specifics.py`):** Zero OS headers, zero OS macros (`__linux__`, `_WIN32`), zero arch macros (`__ARM_NEON`, `__x86_64__`).

## 3. Reflection, Schema & Numeric Invariants
1. **Complete Reflection (`src/model/fields.def`):** Every persisted member of every struct (except `Unknown unknown`) MUST be registered via `APP_MODEL_STRUCT` / `APP_FIELD` with a unique per-struct CBOR tag. `Reflect.h` checks member counts at compile time.
2. **Append-Only Tags & Enums:** NEVER reuse or renumber existing CBOR tags in `fields.def` or enum values in `Enums.h` (`PatternScope`, `EffectType`, `LockSlot`). Append new tags/enumerators only so legacy `.sixteen` bundles decode cleanly (`ADR-TWL-01`).
3. **No Magic Dimension Literals (`lint-specifics.py`):** NEVER write bare `16` or `6` as bounds or array sizes; use `base::Limits.h` (`kScenes`, `kTracks`, `kRackBuses`, `kPatterns`, `kKnobs`, `kTrackChainSlots`, `kRackChainSlots`) and strong types (`base::Scope`, `base::SceneIndex`, `base::TrackIndex`).
4. **Compact POD Footprint:** Preserve `static_assert(sizeof(StepCell) == 4);` and keep `Project` heap-allocated (`newProject()`).

## 4. Separation of Duties (SoD) & Safety Gates
- **SoD (`src/` vs `tests/`):** Production agents editing `src/model/` MUST NOT create or modify files under `tests/`.
- **Preflight & Hygiene (`INV-FW-03`):** Run `sp16_safety_preflight` before authoring target C/C++ code if platform ABI/hardware rules apply. Zero literal `dm-crypt` key filenames, zero RFC 1918 private IPs, zero Windows host paths, zero `TODO`/`FIXME` placeholders, pure LF (`\n`).
- **Verification:** `python projects/livesp16/tools/lint/check-deps.py` (`exit 0`), `python projects/livesp16/tools/lint/lint-specifics.py` (`exit 0`).
