---
id: developer-ssot-guide
title: 'SP16:LIVE Developer SSOT Guide — Maintaining the Engine Without Shadow States or Patches'
version: '0.0.1'
git_commit: 'dde77161cf19'
parent: "./atlas/INDEX.md"
status: active
date: '2026-12-22'
wiring_invariants: 'SSOT-W1..SSOT-W3 (D1..D7 multi-model re-audit) — track.exchange retired (PR-H2)'
clean_room_policy: 'INV-FW-03'
---

# SP16:LIVE (`livesp16`) Developer SSOT Guide

> **Parent Atlas:** [`atlas/INDEX.md`](./atlas/INDEX.md) · **Contract Chapter:** [`atlas/05-ssot-state-machines-and-anti-patch-contract.md`](./atlas/05-ssot-state-machines-and-anti-patch-contract.md) · **Machine Index:** [`atlas/livesp16-atlas-index.json`](./atlas/livesp16-atlas-index.json) · **Changelog:** [`../CHANGELOG.md`](../CHANGELOG.md)

This is the **practical, authoritative developer handbook** for maintaining **SP16:LIVE** (repo id `livesp16`, `two-layer` track, `AGPL-3.0-only`, pure C++20, `0% JUCE`) **without introducing shadow states or patches**. The atlas chapter `05` defines the *contract* (owners, gap registry, anti-patch rules, all closed via PR #117–#122 at `ee33cb0a`); this guide defines the *daily practice*: which owner to touch, which channel to use, and how to verify you broke nothing. Since **PR-H2** the contract has **eight** rules — the five ownership rules plus the three **wiring invariants `SSOT-W1..SSOT-W3`** (Section 3), born from the **D1..D7 multi-model re-audit**: one writer, an async-feed dirty gate, and end-to-end reachability certified by a post-merge re-audit.

**Naming & parity references.** The community apps for the TORAIZ SP-16 are **SP16:LIVE** (this project), **DriftOS**, and **Ember16** (`sp16-app`). Cross-platform parity findings (e.g. SSOT-10 codec packing) cite them; never rename the app in docs or code — display name and identifiers are frozen (`livesp16`, `org.livesp16.app`).

**Secret hygiene (`INV-FW-03`).** Zero private RFC 1918 LAN IPs, zero local host absolute paths (use repo-relative paths or `${WORKSPACE_ROOT}`), zero literal key filenames/bytes, pure LF line endings.

---

## 1. The 4 Canonical SSOT Owners

Every piece of mutable runtime state has **exactly one owner**. All other modules are read-only consumers or command issuers through the owner's published channel. Before writing any code, answer: **"who owns this state?"** If the answer is "two modules", stop — you are about to create a P0 gap.

| # | Owner | SSOT For | Published Channel (the ONLY cross-owner path) | Canonical Code Anchors |
| :--- | :--- | :--- | :--- | :--- |
| **1** | **Model / CommandBus** — `model::Project` via `edit::CommandBus` | Project, `Scene` == Rack, `RackBus`, `Track`, `Pattern`, params (`95` catalogue entries), FX chains, ribbon, motion, pattern version, AFS settings store | `CommandBus` / `edit::ChangeSet` → `domain::EngineSync` → `EngineBridge` (SPSC 4096 / MPSC 256 / RetireQueue 1024) | `src/model/`, `src/edit/CommandBus.h` (`generation()` at `:54`), `src/domain/FrameOps.h:17-23` (`afsOf` single-owner AFS contract), `src/params/catalogue.def` |
| **2** | **Engine RT state & sleep FSMs** — audio thread (`Role::Audio` Core 1, `Role::Dsp` Core 3) | Voices (`GlobalVoicePool(64)`, 48 soft cap under real load), `Mixer`, `FxSlotBank` (103 logical / 439 physical, PR #166 `3/3/2/2/3`), `Sequencer`, `ScenePatternSwitcher`, `Transport`, `AnalogFilterSlot`, `XyFx`, **all idle-sleep verdicts (single FSM)** | `SeqLock<UiFeed>` + `SPSC EventQueue<EngineEvent,1024>` (GUI reads); `EngineBridge` (main → RT); retire via `RetireQueue` (grace `>= 2` blocks) | `src/engine/Engine.cpp:1671-1680` (single sleep verdicts), `src/engine/mix/Mixer.cpp:1740`, `src/fx/FxProcessor.cpp:348,457`, `src/engine/voice/GlobalVoicePool.h:126` |
| **3** | **SystemMonitor / OS-HW + Services** | `/proc/stat` CPU, thermal, RSS, `SamplePool` bytes, `DevicePool` bytes, codec stats, autosave, storage, logging (1 Hz, non-RT) | `SystemSnapshot` + `StatusRow` + `Telemetry.h` JSON (`/tmp/livesp16/telemetry.json`) | `src/app/Bootstrap.cpp:913-958` (1 Hz snapshot), `src/app/Telemetry.h:40-41,108-115`, `src/hal/Audio.h:113-114` |
| **4** | **UiState / GuiHost / UiSync** — App/Surface/GUI | UI focus (`previewRack`, `globalSceneCursor_`), pad modes, lamp model, shell navigation, screen state, mute/solo **view**, `mixerLayer`, settings **view** (`sequenceFollow`/`developerMode`/`dark` have ONE writer — `GuiHost::frame()`) | `CommandBus` commands (e.g. `mixer.toggleLayer`, `scene.focus`) / `UiSync` / `Engine::setFocusedRack()`; the hardware surface reads `ShellPort::isGlobalRackView(shell_)` for Global-vs-Focused | `src/gui/core/UiState.h`, `src/gui/screens/home/HomeScreen.cpp`, `src/app/UiSync.cpp`, `src/app/SurfaceHost.cpp:222-224,318`, `src/surface/ShellPort.h:102` |

**Invariant (SOR/COCM, atlas 05 §5):** no module outside an owner may mutate that owner's state by direct field write; every cross-owner change traverses the listed channel. The campaign closures you should imitate are cited per-gap in atlas 05 §4 (SSOT-01..SSOT-10, all `CLOSED` at `ee33cb0a`).

**The one question that prevents every P0 gap:** *before* adding a field, name its single owner and the single channel other threads use to reach it. If you cannot, the design is wrong — not the code.

---

## 2. How-To Recipes (Anti-Patch Patterns)

Six recipes cover the vast majority of day-to-day changes. Each cites the campaign-verified exemplar you should copy.

### Recipe 1 — Adding a New Parameter or UI Setting

**Rule:** exactly **one** owner, mutated through **one** command, mirrored by nobody.

1. **Declare the model field + catalogue entry** (Owner 1): add the field in `src/model/`, register it in `src/params/catalogue.def` (`95` params today — e.g. `project.swing`) and `src/model/fields.def` for CBOR persistence.
2. **Route every mutation through `CommandBus`** (Owner 1): create an `edit::Command` (undoable, revision-bumping). UI code **issues** the command; it never writes the field. `src/edit/Commands.cpp` (`afs.sendMode` clamp) is the exemplar of validation-at-the-command.
3. **One command name, one writer for UI-side state**: register the command in exactly one place. Exemplar: `src/app/views/frame/FrameMixerAndTransport.cpp:71` registers `mixer.toggleLayer` as the single writer of `UiState::mixerLayer`; the surface must **delegate, not duplicate** — `src/app/SurfaceHost.cpp:222-224` issues `shell_.command({"mixer.toggleLayer", next})` and only falls back to a direct write if the command is unknown.
4. **Project the change to consumers** through the owner's channel: `EngineSync` → `EngineBridge` for the engine; `UiSync` for the GUI (keyed by `CommandBus::dirty()`/`generation()` so idle frames skip work).
5. **Never dual-write from `SurfaceHost` + `FrameArea`** (or any two views). SSOT-08/P1-12 existed precisely because `sequenceFollow`/`developerMode`/`dark` had two writers; the fix (`SurfaceHost.cpp:318`) made `GuiHost::frame()` the single settings reader.

**Anti-pattern:** a popup that writes `state().mixerLayer` directly "because it's faster". That is how `matrixRack` shadows happened (removed in PR #122 — `src/app/views/track/EffectsSpectrum.cpp:30-46` now reads `UiState::deviceMatrixRack` directly instead of caching a copy).

### Recipe 2 — Adding a New RT Telemetry Counter

**Rule (TPR):** every internal counter must be exported — `relaxed` atomics on the RT side, 1 Hz snapshot on the app side, JSON key in `Telemetry.h`. **Zero silent drops.**

1. **Store it as a relaxed atomic on the writer thread.** Use `std::atomic<std::uint64_t>` (`memory_order_relaxed` for counting). If the counter lives in a container that gets copied/moved (lane banks), use the move-safe `MovableAtomicU64` — exemplar `src/engine/mod/AmpEnvelopeBank.h:177-188`.
2. **Export an accessor** next to the state it counts (e.g. `GlobalVoicePool.h:126,131` `droppedEvents()` aggregating all 48 lanes).
3. **Snapshot it at 1 Hz in `Bootstrap.cpp`** (Owner 3's `SystemMonitor` pass): exemplars `src/app/Bootstrap.cpp:944-958` (`voicePool().envelopes().droppedEvents()`, `devicePoolRetireFull`, `devicePoolFullDrops`, `devicePoolPooled`, `voiceDroppedEvents`, `stretchLaneFallbacks`) — the *real* 64-lane pool, never a fallback bank (SSOT-05).
4. **Add the JSON key in `Telemetry.h`**: exemplars `src/app/Telemetry.h:108-115` (`device_pool_*`, `bridge_cmd_dropped`, `bridge_install_dropped`, `voice_dropped_events`, `stretch_lane_fallbacks`) and `:40-41` (`auxDrops`/`captureGaps`).
5. **Wire counter creation from the source that owns the defect**: e.g. codec drops are counted where they happen (`src/platform/imx6/audio/CodecGroup.cpp:678,764,831`) and flow out via `hal::AudioStats` (`src/hal/Audio.h:113-114`) into `Bootstrap.cpp:913-938`.
6. **Retired-object counters need a drainer**: if your counter tracks retire pressure, make sure someone calls the reclaim — exemplar `src/audio/DeviceManager.cpp:300-306` (`poll()` drains `SecondaryBridge::collectRetired()`).

**Anti-pattern:** a counter that only a debugger can see. SSOT-01 was exactly this — pools and bridges counting drops internally with zero publication.

### Recipe 3 — Adding a New Stock FX or Pool-Backed DSP Object

**Rule:** memory is governed, so every byte and every sleep/wake edge is declared.

1. **Implement `footprintBytes()`** (`src/fx/EffectBase.h:47` virtual; exemplars `InsertDelay.h:87`, `MultiDelay.h:55`, `MultiReverb.h:69`, `Reverb.h:79`, `SendDelay.h:68`). The `DevicePool` accounts your resident bytes through it (`src/fx/DevicePool.cpp:119,134`).
2. **The pool tracks residency atomically**: `DevicePool::residentBytes()` (`src/fx/DevicePool.h:88,126`) feeds `FxSlotBank::onDemandBytes()` (`src/engine/fx/FxSlotBank.h:151-153` — slot-held footprints counted from offer to retire, `FxSlotBank.cpp:590-699`), which sums with `xyFx_.onDemandBytes()` into `Engine::governorInput` (`src/engine/Engine.cpp:842,887-895`) and `UiFeed::onDemandBytes` (`Engine.h:188`). **Never add a fourth untracked allocation path.**
3. **Implement `reset()` for the `24`-FX zero-alloc reset sweep** and honor the 5-state DSP lifecycle (`OFF`/`SLEEPING`/`ACTIVE`/`DRAINING`/`MUTED-BYPASSED`, `ADR-DSP-LIFECYCLE.md`).
4. **Declare your sleep/wake edges in the single Engine RT FSM** (ISS): your object either **is** the engine-owned verdict (like `XyFx::sleeping()/running()/engaged()` consumed at `Engine.cpp:1673`) or **answers** `pendingWake()` (`src/fx/effects/Plugin.h:34`, `src/plugin/adapters/PluginEffect.cpp:265`) so `FxProcessor` can wake `tailSleeping_` slots (`src/fx/FxProcessor.cpp:457,470-472,595-601`). Do **not** add your own idle-block timer — that is the exact duplicate-FSM defect SSOT-07 closed (the removed `phonesIdleBlocks_`; today `OutputRouterStage` consumes `phones_.sleeping()` at `OutputRouterStage.cpp:211-215,249`).
5. **Retire through `RetireQueue` with `>= 2` blocks grace** — never `delete` an object the audio thread may still be touching (rt-lint enforces the shape; APR is the rule).

**Anti-pattern:** allocating in `prepare()` and never telling the governor. The governor under-estimates, the 1,445,442-cycle budget silently shrinks (SSOT-02's original defect; budget recalibrated by PR #166).

### Recipe 4 — Adding Async UI Operations

**Rule:** stamp `bus.generation()` **before** going async; discard stale completions.

1. **Stamp the generation at dispatch**: `const std::uint64_t loadGen = sh.bus().generation();` — exemplar `src/app/views/track/Browse.cpp:434`.
2. **Compare at completion** inside every continuation: `if (part->sh.bus().generation() != loadGen) return;` — exemplar `Browse.cpp:446`. A project switch bumps the generation, so the stale result can never land in the new project.
3. **Bound your retries** so a saturated queue can't wedge the UI: exemplar `src/services/library/PreviewService.h:35` (`kMaxPublishRetries = 4`) with the hold/retry/reclaim state machine in `PreviewService.cpp:99-131` (a successful publish sets `playing_ = file` **before** `clearPendingPlay()` at `:129-130`, so the hold never survives superseded work).
4. **Prefer commands over direct writes** in the completion (Recipe 1), and let `UiSync`'s `CommandBus::dirty()`-keyed cache do the repaint.

**Anti-pattern:** an async load that writes the freshly-loaded sample into whatever project is open when it finishes. That is a cross-generation shadow write.

### Recipe 5 — Adding Surface Pad / LED Modes

**Rule:** Global vs Focused is decided by **one** predicate — `isGlobalRackView(shell_)` — and it must gate **both** the action and the lamp.

1. **Gate the action in `PadModes`** (and `InputRouter`): all 8 mutation sites call `isGlobalRackView(shell_)` (`src/surface/PadModes.cpp:273,283,290,317,337,355,365,376`; `src/surface/InputRouter.cpp:298-299`). **Never** write `focusedScene() < 0` inline — a bare sign check is how SSOT-08 split-brained pad semantics across non-Global screens (unified in PR #122).
2. **Gate the lamp in `LampModel`** with the **same** predicate: `src/surface/LampModel.cpp:158-176` paints the Global Rack `(pad,pad)` diagonal only in actual Global View, and `:180-183` sets `lampScene = edit` so MUTE/SOLO LEDs answer the exact scene the pads act on while playing `P != F` (the SSOT-08 lamp/audio parity fix).
3. **Route the resulting model changes through Owner 1**: pads issue mute/solo commands via `CommandBus`; they never write `Pattern` or mixer state.
4. **UI-side cursors belong to Owner 4 and stay UI-only**: `previewRack`/`globalSceneCursor_` carry no audio commands — keep the sync points (`HomeScreen.cpp` cursor ↔ `previewRack`; `ShellCore.cpp` fallback clears `previewRack = -1`).

**Anti-pattern:** `toggleRackSolo(0, pad)` hardcoding scene 0 "because Global is scene 0 today". Lamps read the diagonal, audio reads the focused rack — instant split-brain.

### Recipe 6 — RT-Safe Cross-Thread Snapshots

**Rule:** the audio thread reads **immutable published snapshots** under a guard; the main thread never mutates a structure the audio thread is reading.

1. **Build the new table off-thread, publish by atomic pointer, retire the old one after quiesce** — the `ParamSnapshot` exemplar (SSOT-03 closure): `src/plugin/clap/Instance.h:353-372` — `struct ParamSnapshot` with plain-data `Entry`s and a `std::unique_ptr<std::atomic<double>[]> values` mirror; main thread builds at `Instance.cpp:385` (`std::make_unique<ParamSnapshot>`); publication is `std::atomic<const ParamSnapshot*> snapshotPub_` (release); superseded snapshots wait in `retiredSnapshots_` until the audio side is observed out of every read.
2. **Read under the audio-call guard**: `src/plugin/clap/InstanceProcess.cpp:54-63` (`ScopedAudioCall` RAII on `inAudioCall_`) with `snapshotPub_.load(std::memory_order_acquire)` at `:160` — the same guard pattern the CLAP host uses everywhere (`:157,275,285,328`).
3. **Order cross-thread flags acquire/release by role**: writer releases (`PluginEffect.cpp:64-66`), reader acquires (`:120-124,271-275`) — the SSOT-04 fix for `bus_`/`busSlot_`/`busSceneMask_` (`PluginEffect.h:108-109`).
4. **Never mutate a shared vector/list under audio-thread reads.** If you must change a collection the RT side iterates, you swap an immutable whole (`ObjectSwap` with a `generation()` counter, `src/base/rt/ObjectSwap.h:60`) or you copy-on-write into a published snapshot — you do **not** `clear()` + rebuild in place (the original SSOT-03 UB).

**Anti-pattern:** "it's fine, the rebuild only happens on preset load". Preset load happens while the audio thread runs. That exact assumption was a confirmed UB.

---

## 3. The 3 Mandatory Wiring Invariants (SSOT-W1..SSOT-W3)

Born from the **D1..D7 multi-model re-audit** (OpenCode, post-PR-H2). The five ownership rules (atlas 05 §5.1) keep *who owns what* honest; these three keep *wiring* honest — a state can be perfectly owned and still be unreachable, unrefreshed, or double-written. **A wave is not closed until all three hold.** They are cheap: three greps plus one `dirty()` read.

### 3.1 `SSOT-W1` — One-Writer

Every `hal::ControlId::*`, every `SettingsValues` key (e.g. `live.inputLatency` = `domain::system::kLiveInputLatencyKey`, `src/domain/SystemSettings.h:88`) and every `UiRouter::addCommand()` id must have **exactly 1 productive writer** and **0 duplicated `last*` shadow variables**. Prove it with grep **before closing Pase 1**:

| Surface | Probe (must return ONE productive writer) |
| :--- | :--- |
| `hal::ControlId::*` | `rg -n 'ControlId::MasterLimiter' src/` → single publisher in `src/app/views/frame/FrameAfsAndRack.cpp:267-270` (`lastMasterLimiter_` in `FrameAreaInternal.h:66`) |
| `SettingsValues` key | `rg -n 'kLiveInputLatencyKey' src/` → written only by `src/app/views/frame/FrameAfsAndRack.cpp` (`ControlId::SamplingLatency`) |
| `UiRouter::addCommand()` id | `rg -n 'addCommand\("track\.copy"' src/` → single registration `src/app/views/frame/FrameSceneManager.cpp:182` |
| `last*` shadow | `rg -n 'last[A-Z]\w*_' src/` → every hit must live **inside** the one writer that owns the value; a second module caching the same value is a shadow and gets deleted |

A `last*` member is legal only as the **publish-dedup mirror of the single writer** that owns the value (`lastMasterLimiter_`, `lastInputLatency_` in `FrameAreaInternal.h`). Copying that cache into another module is a shadow — the exact defect class of SSOT-08/P1-12 (`src/app/SurfaceHost.cpp:318` made `GuiHost::frame()` the single reader) and of BL-08, closed in PR-BL08 (`#125`) by eliminating the `BrowsePart` split cache for `browse.*` (`src/app/views/track/Browse.cpp`).

### 3.2 `SSOT-W2` — Async-Feed Dirty Gate

Every new field in `UiFeed`/`UiState` consumed by the GUI (e.g. `idleSleep`, `midiInAtMs`, `midiOutAtMs`) must have its **explicit comparison** in `ShellRender.cpp` (`Shell::dirty()`) or `<Screen>::dirty()`. A field written by another owner with no `dirty()` comparison never requests a frame: the value changes, the screen does not. That is a **silent field** and fails review.

| Feed field | Writer (owner) | Dirty gate that must compare it |
| :--- | :--- | :--- |
| `idleSleep` (derived from `UiState` by `idleSleepActive()`, `src/gui/core/ShellInternal.h:34`) | Owner 2 verdict projected to UI | `Shell::dirty()` `src/gui/core/ShellRender.cpp:304` (`idleSleepNow != drawnIdleSleep_`), latch `Shell.h:212` |
| `midiInAtMs` / `midiOutAtMs` (`src/gui/core/UiState.h:126`) | `src/app/SurfaceHost.cpp:360,365` (only writer) | `StatusRow::dirty()` `src/gui/widgets/StatusRow.cpp:172-173` (both folded into the `timing::midiActivityMs` window) → `statusRow_.dirty(nowMs)` at `Shell.cpp:838` |

Add the field, add the comparison, in the **same** PR. The SLP dirty-gate defect fixed in PR-H1 is the cautionary example.

### 3.3 `SSOT-W3` — End-to-End Reachable + Post-Merge Re-Audit

Three obligations, one rule:

1. **Every new UI control has a real backend effect** — control → `UiCommand`/`CommandBus` → `edit::Command` → `EngineSync` → `EngineBridge` → engine state. A control that only repaints a label is not wired.
2. **Every new handler has `>= 1` real production caller** — `UiRouter::addCommand()` id, `UiCommand` id, or FSM hook. Declared-but-uncalled is a P0-class wiring gap, not "future work": `Arranger::afterSwitch()` sat declared at `src/engine/seq/Arranger.h:87` with no call site (BL-01) until `src/engine/Engine.cpp:1042` called it; `track.exchange` was the mirror case — its UI was replaced, zero callers remained, so the command and its gesture were deleted (§3.4).
3. **Every wave is certified by a post-merge multi-model re-audit** (OpenCode, D1..D7 dimensions) before it closes. Pre-merge review alone does not close a wave; the verdict goes in the `ATLAS-SYNC` line.

### 3.4 Closed Decision — `track.exchange` retired (PR-H2)

**Decision: closed, do not reopen.** `track.exchange` was **intentionally disabled** and replaced by the **complete custom edit bar**: the HOME SHIFT overlay **COPY / PASTE / DUP / DEL / UNDO / REDO**, covering **both tracks and racks** (`src/gui/screens/home/HomeScreen.cpp`, `HomeScreenInput.cpp`). Edits flow through the domain commands `track.copy` / `track.copyTo` / `track.copyToScenes` (`src/app/views/frame/FrameSceneManager.cpp:182,189,208`, issued from `HomeScreenInput.cpp:132,147`), undoable as `edit::Exchange` sub-tree swaps (`src/edit/Commands.h`).

The **residual dead gesture was removed in PR-H2 Pase 1** (`3d4a28cb`): `TrackGrid::swapSelection()` no longer arms a two-tap exchange — `sourceTrack_`/`sourceScene_` are inert, the "Tap the destination track" toast and the `host_->command({"track.exchange", ...})` call are gone, and selecting a TRACK SETTING tile only focuses that track for strip editing. `src/gui/core/ScreenHost.h:60` now documents `track.copy` as the `UiCommand` exemplar. Result: **one edit path, one writer set, zero dead gesture** (`SSOT-W1` + `SSOT-W3` satisfied).

---

## 4. Anti-Patch PR Checklist

Include this in every PR description that touches state; all boxes checked before review. (Enforcement lives in atlas 05 §5 — the five ownership rules SOR / COCM / APR / TPR / ISS in §5.1 plus the three wiring rules `SSOT-W1..W3` in §5.2.)

- [ ] **Owner identified** for every mutated field (Section 1 table) — one owner, no exceptions
- [ ] **No direct cross-owner field writes** — all cross-owner traffic via the listed channel (`CommandBus`, `EngineBridge`, `UiFeed` SeqLock, `EventQueue`, `SystemSnapshot`)
- [ ] **No new idle-sleep timers** — sleep/wake edges go through the single Engine RT FSM (ISS); consumers answer `pendingWake()`
- [ ] **Atomic publication verified** for any audio-thread-read state (APR): snapshot + atomic pointer + quiesced retire, acquire/release ordering matched to roles
- [ ] **New/changed counters exported** to `Bootstrap.cpp` 1 Hz snapshot + `Telemetry.h` JSON (TPR) — zero silent counters
- [ ] **Async completions generation-guarded** (`bus.generation()` stamp + discard)
- [ ] **Global-vs-Focused gated on `isGlobalRackView(shell_)`** in BOTH `PadModes`/`InputRouter` and `LampModel` — no bare `focusedScene() < 0`
- [ ] **Pool-backed objects declare `footprintBytes()`** and stay inside `DevicePool`/`FxSlotBank`/governor accounting
- [ ] **`SSOT-W1` One-Writer:** grep proves exactly `1` productive writer per `ControlId::*`, `SettingsValues` key and `UiRouter::addCommand()` id, and `0` duplicated `last*` shadows
- [ ] **`SSOT-W2` Async-Feed Dirty Gate:** every new `UiFeed`/`UiState` field consumed by the GUI has its explicit comparison in `Shell::dirty()` or `<Screen>::dirty()`
- [ ] **`SSOT-W3` End-to-End Reachable:** every new control reaches the backend; every new handler has `>= 1` production caller; the post-merge multi-model re-audit verdict is in the closing `ATLAS-SYNC` line
- [ ] `check-deps.py` = 0, `rt-lint.py` = 0, `lint-specifics.py` = 0
- [ ] `npm test` (`tests/sp16-atlas-mcp.test.js` + `tests/unified-atlas-and-hal.test.js`) = 100% pass; sp16-hal `ctest` when HAL files changed
- [ ] **ATLAS-SYNC line** included in the closing report, with the `SSOT-W3` post-merge re-audit verdict

---

## 5. WSL2 (`D:\`, `ulimit -c 0`) + 16/16 CI Verification Workflow

**No builds on the repo's host drive.** All native compilation, tests, benchmarks, cross-compiles, and mutation sandboxes run **out-of-tree inside WSL2** (Ubuntu-24.04 backed by `D:\WSL`) under `$SP16_BUILD_ROOT` (`$HOME/builds/livesp16/<preset>` or `/mnt/d/sp16-work/`). Use the git-excluded `CMakeUserPresets.json` `wsl-*` presets: `wsl-headless` (ASan/UBSan + `APP_RT_CHECKS=ON`), `wsl-headless-noasan`, `wsl-linux-gcc`, `wsl-linux-clang`, `wsl-linux-release`, `wsl-unit-armel`, `wsl-armel-headless`. **Before any sanitizer/QEMU/mutation run: `ulimit -c 0`** so host crash dumps are never populated.

The full verification loop for a state-touching PR:

1. **Lint suite (host, seconds):** `bash scripts/ci-audit.sh --lint` (`check-deps.py`, `check-include-cycles.py`, `lint-specifics.py`, `rt-lint.py`, `lint-mvvm.py`, `check-docs-sync.py`, `test_release_tools.py`, `shellcheck`) — all `0` findings.
2. **WSL2 headless unit gate:** `cmake --preset wsl-headless && cmake --build --preset wsl-headless && ctest --preset headless` — Catch2 `unit:<module>` suites under ASan/UBSan + `APP_RT_CHECKS=ON` (zero RT heap allocations asserted). Sanitizer/QEMU binaries run with `ulimit -c 0`.
3. **ARMv7 cross parity:** `wsl-unit-armel` / `wsl-armel-headless` under `qemu-arm` + `toolchain/check-glibc.sh` (`armel softfp <= GLIBC_2.13`) — scalar vs NEON parity (`<= 1e-5f`) and `FPSCR.FZ | DN` denormal flushing.
4. **GitHub CI (blocking, all jobs must be green):** the `ci.yml` suite — `lint`, `clang-compile-gate`, `build` (`linux-gcc`, `linux-clang`, `headless`), `bench`, `sdk`, `armel-build`, `armel-qemu` (2 shards), `tsan`, `clang-tidy`, `relsan-build`, `relsan` (2 shards), `diff-coverage`, `ci-gate`, `publish-nightly` — plus `release.yml` gates on merge. Note: `docs/**`-only PRs are `paths-ignore`d and skip the heavy jobs; a PR touching `src/` gets the full suite.
5. **L4 mutation certification for state-machine PRs:** boundary/value killer tests in the WSL2 sandbox (`$HOME/builds/sandboxes/...`, `ulimit -c 0`) with target kill score **`16/16` critical logic mutants** (per `SPEC-TO-TEST-MATRIX-DSP-STABILITY.md`; the SSOT-era waves certified `10/10`–`12/12`+ the standing `16/16` logic-mutant bar). No weakened assertions — a failing test means `src/` gets fixed by its owner, never the test.
6. **Atlas & corpus gate (ATLAS-SYNC):** after any `src/`/`tests/` change, `python3 tools/atlas/build-livesp16-corpus.py --check` must report `FRESH` (rebuild without `--check` when files changed), then run `python3 tools/lint/check-docs-sync.py --require-manifest` and `npm.cmd test` (`tests/sp16-atlas-mcp.test.js` + `tests/unified-atlas-and-hal.test.js`) = 100% pass from the workspace root. Close every PR with an explicit **`ATLAS-SYNC:`** line.

**Docs-only PRs (like this campaign's closure revision):** no corpus rebuild needed (`src/`/`tests/` untouched), CI fast-skips via `paths-ignore`, but the atlas docs + machine index must still be updated and validated (`python3 tools/lint/check-docs-sync.py` + JSON parse).

---

## 6. Quick Reference Card

| I'm adding… | Owner | Channel | Exemplar to copy |
| :--- | :--- | :--- | :--- |
| A parameter / setting | 1 (Model/CommandBus) | `CommandBus` command, one registered writer | `FrameMixerAndTransport.cpp:71` + `SurfaceHost.cpp:222-224` |
| An RT counter | the counting thread (relaxed atomic) → 3 | 1 Hz `Bootstrap.cpp` snapshot → `Telemetry.h` JSON | `AmpEnvelopeBank.h:177-188` → `Bootstrap.cpp` → `Telemetry.h:108-115` |
| A stock FX / pooled DSP object | 2 (Engine RT) | `footprintBytes()` → pool/slot/governor; sleep via single FSM | `EffectBase.h:47` + `FxSlotBank.h:151-153` + `Engine.cpp` |
| An async UI load | 4 (UI) issuing to 1 | `bus.generation()` stamp + discard | `Browse.cpp:434,446` |
| A pad/LED mode | 4 → 1 commands | `isGlobalRackView(shell_)` in PadModes AND LampModel | `PadModes.cpp:273-376` + `LampModel.cpp:158-183` |
| A cross-thread table the audio thread reads | builder thread → RT reader | immutable snapshot + atomic publish + quiesced retire under `ScopedAudioCall` | `Instance.h:353-372` + `InstanceProcess.cpp:54-63,160` |
| A UI control / edit command | 4 → 1 | one `addCommand()` id → `CommandBus` → `EngineSync`/`EngineBridge`; grep proves 1 writer + 1 caller | `track.copy` `FrameSceneManager.cpp:182` → `HomeScreenInput.cpp:132` |
| A GUI-visible feed field | 2/3 → 4 | explicit compare in `ShellRender.cpp` (`Shell::dirty()`) or `<Screen>::dirty()` | `idleSleep` `ShellRender.cpp:304` · `midiIn/OutAtMs` `StatusRow.cpp:172-173` |
| A `last*` publish cache | the one writer that owns the value | never re-cached in a second module (that is a shadow) | `lastMasterLimiter_`/`lastInputLatency_` in `FrameAreaInternal.h` |

**When in doubt:** re-read atlas 05 §4 (the ten closed gaps are the ten ways state goes wrong), then ask the one question: *who owns this state?* Then run the `SSOT-W1..W3` greps and the `dirty()` read in Section 3 — ownership without wiring is still a broken control.
