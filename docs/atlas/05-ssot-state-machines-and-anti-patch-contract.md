---
id: 05-ssot-state-machines-and-anti-patch-contract
title: 'SSOT State Machines, 19-Module Dataflow Graph & Anti-Patch Contract'
version: '0.0.1'
git_commit: 'e3bbd3a9'
parent: "./INDEX.md"
status: active
date: '2026-12-18'
clean_room_policy: 'INV-FW-03'
---

# 05 — SSOT State Machines, 19-Module Dataflow Graph & Anti-Patch Contract

> **Parent Atlas:** [`INDEX.md`](./INDEX.md) · **Previous:** [`04-hal-storage-network-and-formats.md`](./04-hal-storage-network-and-formats.md) · **Machine Index:** [`livesp16-atlas-index.json`](./livesp16-atlas-index.json)

---

## 1. Executive Summary & Hybrid 3x Consensus Audit Methodology

This chapter codifies the **single source of truth (SSOT) state-machine contract** for `SP16:LIVE` (`livesp16` `v0.0.1`, audit commit `e3bbd3a9`). It is the result of a **hybrid 9-scope audit (W1..W9)** that exhaustively traced ownership, read/write edges, and state duplication across all **19/19 `src/` modules** and **1,047 indexed files** (`1,030` src + `388` tests at baseline `7c0cd0b4b368`, expanding to `1,047` files under the audit corpus). The audit was executed under a **multi-pass consensus protocol** to eliminate single-reviewer bias:

| Pass | Scope Coverage | Consensus | Method |
| :--- | :--- | :--- | :--- |
| **Pass A (3x)** | W1 `engine/{Engine,voice,sources,mod,parallel,notes,taps}`, W2 `engine/{mix,fx,afs}`, `fx/`, `dsp/`, W3 `plugin/`, `engine/bridge/`, `audio/` | **3x consensus** (three independent reviewers per scope, unanimous or majority-vote with tie-break) | Full function-by-function callgraph + field-level ownership trace against live code |
| **Pass B (2x)** | W7 `app/` | **2x consensus** (two independent reviewers) | Bootstrap / UiSync / FrameArea / SurfaceHost / SampleHost / GuiHost / UtilitySync / BrowsePart ownership trace |
| **Pass C (1x + tie-break)** | W4, W5, W6, W8, W9 | **1x + direct live-code tie-break** | Single reviewer per scope; every finding re-verified by a second reviewer against the cited `file:line` before classification |
| **Tie-break rule** | All `1/3` findings | **Direct live-code verification** | Reviewer opened the cited source, confirmed the exact line, and either upgraded to `confirmed` or downgraded to `false positive` (see SSOT-04 `swapHeld()` resolution) |

**Aggregate result:** **10 P0 SSOT gaps (SSOT-01..SSOT-10)**, **~14 P1 findings**, and **1 resolved false positive** (EngineBridge `swapHeld()` guard). All findings below cite exact `file:line` locations verified against commit `e3bbd3a9`. No `src/` or `tests/` files were modified by this audit; this chapter is documentation-only.

**Consensus legend used throughout:** `3/3` = unanimous (3 reviewers), `2/3` = majority (2 of 3), `2/2` = both W7 reviewers, `1/3` = single reviewer confirmed by tie-break, `code-confirmed` = verified directly against live source.

---

## 2. Canonical 4-Owner SSOT Architecture

`SP16:LIVE` enforces **four canonical state owners**. Every piece of mutable runtime state has exactly one owner; all other modules are **read-only consumers** or **command issuers** through the owner's published channel. Cross-owner mutation is permitted only through the listed channel and never by direct field write.

```mermaid
flowchart TD
    O1["Owner 1 — model::Project\n(via CommandBus / edit::CommandBus)\nSSOT for project, scene, rack, track, pattern,\nparams, FX chain, ribbon, motion"]
    O2["Owner 2 — Engine RT\n(UiFeed SeqLock + EventQueue)\nSSOT for audio-thread state:\nvoices, mixer, FX slots, sequencer,\ntransport, AFS, XyFx"]
    O3["Owner 3 — SystemMonitor\n(OS/HW + Services)\nSSOT for OS/HW telemetry, sample pool,\nautosave, codec group, panel link,\nstorage, logging"]
    O4["Owner 4 — App/Surface/GUI\nfocusedRack (UI focus)\nSSOT for UI focus, pad modes,\nlamp model, shell navigation,\nscreen state"]

    O1 -->|"EngineSync -> EngineBridge\n(SPSC 4096 / MPSC 256 / RetireQueue 1024)"| O2
    O2 -->|"SeqLock UiFeed + SPSC 1024 EventQueue\n(meters, playPos, bpm, scene/pattern, afs)"| O4
    O3 -->|"SystemSnapshot + StatusRow telemetry\n(1 Hz, non-RT)"| O4
    O4 -->|"CommandBus / UiSync\n(focusedRack, pad mode, screen id)"| O1
    O4 -->|"Engine::setFocusedRack()\n(sources/ribbon/router/fx/slots)"| O2
    O1 -->|"Autosave / AtomicWriter\n(.sixteen bundle)"| O3
    O3 -->|"sample pool bytes, on-demand FX bytes\n(SystemMonitor)"| O2
```

### 2.1 Owner Responsibilities

| Owner | SSOT For | Published Channel | Consumers (read-only) |
| :--- | :--- | :--- | :--- |
| **Owner 1 — `model::Project`** (via `CommandBus` / `edit::CommandBus`) | Project, `Scene` == Rack, `RackBus`, `Track`, `Pattern`, params, FX chain, ribbon, motion, pattern version | `CommandBus` / `edit::ChangeSet` -> `domain::EngineSync` -> `EngineBridge` | Engine (RT), GUI, Surface, Services, Presets |
| **Owner 2 — Engine RT** | Audio-thread state: `GlobalVoicePool` (48), `Mixer`, `FxSlotBank` (174/462), `Sequencer`, `ScenePatternSwitcher`, `Transport`, `AnalogFilterSlot`, `XyFx`, `HeadphoneRouter`, `OutputRouterStage` | `SeqLock<UiFeed>` + `SPSC EventQueue<EngineEvent,1024>` | GUI (meters, playPos, bpm, scene/pattern), Surface (lamp cues), SystemMonitor (on-demand bytes) |
| **Owner 3 — SystemMonitor** (OS/HW + Services) | OS/HW telemetry (`/proc/stat` CPU, thermal, RSS), `SamplePool` bytes, codec group state, panel link, storage, autosave, logging | `SystemSnapshot` + `StatusRow` (1 Hz, non-RT) | Bootstrap, PowerHost, Telemetry, GUI (StatusRow) |
| **Owner 4 — App/Surface/GUI** | UI focus (`focusedRack`), pad modes, lamp model, shell navigation, screen state, mute/solo view | `CommandBus` / `UiSync` / `Engine::setFocusedRack()` | Engine (focus), Surface (lamp), GUI (screens) |

**Invariant:** No module outside an owner may mutate that owner's state by direct field write. All cross-owner traffic must traverse the listed channel. Violations are the subject of Section 4.

---

## 3. 19-Module State Inventory (W1..W9)

Each scope below documents what it **OWNS**, **READS**, **WRITES**, and **NEEDS**. "NEEDS" lists the owner/channel it depends on but does not own.

| Scope | Modules | OWNS | READS | WRITES | NEEDS |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **W1** | `engine/{Engine,voice,sources,mod,parallel,notes,taps}` | `GlobalVoicePool` (48 voices + `AmpEnvelopeLanes<48>`), `SourceBank`, `PreviewVoice`, `ForkJoin`, `StretcherBank` (24 lanes), `NoteRouter`, `SamplingStage`/`LiveSampler`, `Ribbon`, `ModMatrix` | UiFeed inputs, `EngineBridge` commands, `SceneImage` POD | UiFeed (meters/playPos/bpm), `EventQueue`, voices, stretch lanes, note events | Owner 1 (scenes/patterns via bridge), Owner 2 (self), Owner 4 (focusedRack) |
| **W2** | `engine/{mix,fx,afs}`, `fx/`, `dsp/` | `Mixer` (2-stage, 16 RackBus), `FxSlotBank` (174 logical / 462 physical), `DevicePool`, `XyFx`, `AnalogFilterSlot`, `HeadphoneRouter`, `OutputRouterStage`, `Metronome`, `MasterLimiter` (default OFF), `SoftLimiter`, `SidechainGraph` | `Engine` block context, `UiFeed`, voice pool gates | UiFeed (afsOver/afsLatency/xyFx), master bus, phones, outputs, FX active bits | Owner 2 (Engine scheduling), Owner 1 (FX chain via bridge) |
| **W3** | `plugin/`, `engine/bridge/`, `audio/` | CLAP `Instance`/`Host`/`DsoRegistry`, `EngineBridge` (SPSC 4096 / MPSC 256 / RetireQueue 1024), `SecondaryBridge`, `DeviceManager`, `PluginTracks`, `PluginFxSlots` | `EngineBridge` install queue, `InstanceProcess` audio | `EngineBridge` installs, CLAP process calls, retire queue | Owner 1 (plugin state via bundle), Owner 2 (audio thread) |
| **W4** | `engine/{seq,transport,scene,midi_rt}`, `midi/`, `sync/` | `Sequencer`, `ScenePatternSwitcher`, `ChainPlayer`, `Arranger`, `Transport`, `OutScheduler`, `PortManager`, `ProDjLinkListener`, `MidiStage` | Transport playing state, pattern scope, `EngineBridge` | `EventQueue` (slice), MIDI out, transport tempo/phase | Owner 1 (pattern/scene), Owner 2 (Engine step order) |
| **W5** | `domain/`, `model/`, `edit/`, `params/`, `presets/`, `viewmodel/` | `Project`, `Scene`==Rack, `RackBus`, `Track`, `Pattern`, `CommandBus`, `Performer`, `EngineSync`, `FrameOps`, params catalogue (94), presets | `EngineBridge` feedback, `UiFeed` (read-only display) | `CommandBus` commands, `EngineSync` -> bridge, autosave triggers | Owner 2 (audio state via UiFeed), Owner 3 (storage) |
| **W6** | `hal/`, `platform/*`, `base/`, `services/` | `CodecGroup`, `CodecMap`, `Imx6AudioSystem`, `SystemMonitor`, `PanelLink`, `SamplePool`, `PreviewService`, `Autosave`, `AtomicWriter`, `Log` | Hardware registers, `/proc/stat`, storage volumes | Telemetry JSON, log sinks, sample pool bytes, OS tuning | Owner 3 (self), Owner 1 (bundle save) |
| **W7** | `app/` | `Bootstrap`, `UiSync`, `FrameArea`, `SurfaceHost`, `SampleHost`, `GuiHost`, `UtilitySync`, `BrowsePart` | `EngineBridge`, `UiFeed`, `SystemMonitor`, `CommandBus` | Engine install retries, UI sync, bootstrap wiring | Owners 1-4 (composition root) |
| **W8** | `surface/` | `InputRouter`, `PadModes`, `LampModel`, `StepKeys`, `ShellPort`, `EncoderAccel` | `UiFeed` (playStep), `Engine` (via focus), `Performer` | Pad triggers (MPSC 256 live notes), lamp TX, mute/solo commands | Owner 4 (focus), Owner 1 (mute/solo via CommandBus) |
| **W9** | `gui/` | `UiState`, `Shell`, `Navigator`, `HomeScreen`, `MixerScreen`, `BrowseScreen`, `TrackMenuScreen`, `EffectScreens`, `XyFxScreen` | `UiFeed`, `SystemSnapshot`, `CommandBus` results | Screen transitions, param edits, preview commands | Owner 4 (self), Owner 1 (edits) |

---

## 4. Verified SSOT Gap Registry (SSOT-01..SSOT-10 + P1 + Resolved False Positive)

Each entry states **consensus strength**, **cited location**, **observed defect**, and **impact**. Locations are `file:line` verified against commit `e3bbd3a9`.

### SSOT-01 — DevicePool / EngineBridge drops / CLAP Slot-Instance states have zero UiFeed/telemetry exposure
- **Consensus:** `3/3`
- **Locations:** `src/fx/DevicePool.h:71-83` (no telemetry export of `pooledCount`/`pendingCount`/`retireFullCount`/`poolFullDrops` into UiFeed), `src/engine/bridge/EngineBridge.h:108-111` (drop counters not surfaced), `src/plugin/clap/PluginFxSlots.h:133-150` (slot/instance state not exposed)
- **Defect:** `DevicePool` (recycle/retire pressure), `EngineBridge` (queue drop stats), and CLAP slot/instance states are tracked internally but never published to `UiFeed` or `SystemMonitor`. Operators cannot observe pool pressure, bridge saturation, or plugin slot health at runtime.
- **Impact:** Silent resource exhaustion; no diagnostic surface for device-pool recycling or bridge drops.

### SSOT-02 — `Engine.cpp:876` onDemandBytes omits FxSlotBank/DevicePool memory
- **Consensus:** `1/3` confirmed in code
- **Locations:** `src/engine/Engine.cpp:876` (`const std::size_t onDemandBytes = xyFx_.onDemandBytes();`), `src/engine/Engine.h:188` (doc comment claims "shared FxSlotBank OnDemand + XyFx hybrid bytes")
- **Defect:** `Engine::stepTransport`/governor feed computes `onDemandBytes` from `xyFx_` only, despite the `UiFeed::onDemandBytes` contract (Engine.h:188) promising shared FxSlotBank OnDemand + XyFx hybrid bytes. `FxSlotBank` OnDemand device memory is omitted, so `DspBudgetGovernor` under-estimates on-demand FX byte cost.
- **Impact:** Governor budget skew; on-demand device memory invisible to DSP budget and telemetry.

### SSOT-03 — `Instance::refreshParams()` UB: main-thread rebuild vs audio-thread read without quiesce
- **Consensus:** `1/3` confirmed UB
- **Locations:** `src/plugin/clap/Instance.cpp:341-375` (`params_.clear()` / `values_.clear()` / `paramIndex_.clear()` then rebuild), `src/plugin/clap/InstanceProcess.cpp:133,146` (`param(id)` reads on audio thread)
- **Defect:** `refreshParams()` clears and rebuilds `params_`/`values_`/`paramIndex_` on the main thread while the audio thread reads them via `param(id)` in `InstanceProcess::automate`/`modulate` with no quiesce, fence, or version gate. Data race / use-after-free under concurrent refresh.
- **Impact:** UB on CLAP param refresh during playback; potential crash or stale param reads.

### SSOT-04 — `PluginEffect::installInto()` non-atomic bus/busSlot_ + premature busSceneMask_
- **Consensus:** `2/3` confirmed
- **Locations:** `src/plugin/adapters/PluginEffect.cpp:43-78` (`bus_`/`busSlot_` writes, `busSceneMask_.fetch_or`), `src/plugin/adapters/PluginEffect.cpp:121-135` (`drainStripMods` reads `bus_`/`busSlot_`/`busSceneMask_`)
- **Defect:** `installInto()` writes non-atomic `bus_`/`busSlot_` and sets `busSceneMask_` before confirming `EngineBridge::installRaw` acceptance. A failed/queued install leaves a dangling scene mask and inconsistent bus pointer.
- **Impact:** Strip-mod routing corruption on failed CLAP FX installs; stale scene mask.

### SSOT-05 — Preview/envelope lane accounting reads wrong pool (16-lane fallback vs 48-lane real pool)
- **Consensus:** `3/3`
- **Locations:** `src/app/Bootstrap.cpp:L915,L1042` (reads `sources().envelopes().droppedEvents()` — 16-lane fallback), `src/engine/mod/LfoStage.cpp:288-307` (writes both banks), `src/engine/voice/GlobalVoicePool` (steal/fallback/drop counters unexported)
- **Defect:** Bootstrap telemetry reads the `SourceBank` 16-lane envelope fallback counters instead of the real `GlobalVoicePool` 48-lane pool counters; `LfoStage` writes both banks creating split-brain accounting. GlobalVoicePool steal/fallback/drop counters are not exported to telemetry.
- **Impact:** Envelope drop telemetry undercounts by ~3x; misleading DSP budget and voice-pool diagnostics.

### SSOT-06 — Mixer xyFxAwake ignores `XyFx::sleeping()`; setBusSleeping one block late
- **Consensus:** `1/3` confirmed
- **Locations:** `src/engine/mix/Mixer.cpp:1727` (`const bool xyFxAwake = (h.xyFx != nullptr);`), `src/engine/Engine.cpp:1660` (`mixer_.processMaster(b, hooks_);`), `src/engine/Engine.cpp:1662` (`xyFx_.setBusSleeping(...)` called after processMaster)
- **Defect:** `xyFxAwake` considers only whether `h.xyFx != nullptr`, ignoring `XyFx::sleeping()`, so master idle-sleep is blocked permanently while an XY FX object is installed even when it is asleep. Additionally `xyFx_.setBusSleeping()` is invoked one block after `processMaster` at :1660, so the sleep flag lags by one block.
- **Impact:** Master never reaches idle-sleep with XY FX installed; wasted DSP budget and delayed sleep transitions.

### SSOT-07 — Duplicate idle-sleep FSMs + missing Send B meter
- **Consensus:** `3/3`
- **Locations:** `src/engine/mix/HeadphoneRouter.h:98,136` (`idleBlocks_`), `src/engine/mix/OutputRouterStage.h:111` (`phonesIdleBlocks_`), `src/engine/mix/Mixer.cpp` (`send*Sleeping_`/`masterFxSleeping_` vs `FxSlotBank::sendIdle()`/`masterIdle()`), `src/engine/fx/FxSlotBank.cpp:240-260` (`sparseActiveSlotsMask_` ignoring `FxProcessor::tailSleeping_`), `src/engine/BlockBuffers.h` (no Send B meter in `MeterBlock`)
- **Defect:** Idle-sleep is governed by at least four independent FSMs (HeadphoneRouter, OutputRouterStage, Mixer send/master FX, FxSlotBank sparse mask) with no single owner; `sparseActiveSlotsMask_` ignores `FxProcessor::tailSleeping_`. `MeterBlock` has no Send B meter.
- **Impact:** Sleep state divergence between routers/FX; phantom wakeups; missing Send B metering.

### SSOT-08 — Rack-Focus & SOLO split-brain
- **Consensus:** `2/2` (W7 reviewers) + code-confirmed
- **Locations:** `src/surface/LampModel.cpp:181-182` (`lampScene = muteView ? scene : edit` forces playing scene in mute view), `src/surface/PadModes.cpp:286,339` (`toggleMute`/`toggleSolo` on `editScene()`), `src/engine/Engine.cpp:358-367` (`setFocusedRack()` skips `outputs_`/`slots_.setScene()`/`slicePads_`), boot wiring (`focusedRack=0` in Engine vs `UiState=-1`), `src/gui/screens/trackmenu/TrackGrid` (`globalSceneCursor_` + 10 direct `previewRack` writes), global MUTE/SOLO hardcodes scene 0 (`toggleRackSolo(0, pad)`) while `LampModel` reads diagonal `rackBus(s,s)`
- **Defect:** Rack focus is owned by both Engine (`focusedRack_`) and UI (`UiState`/`ShellPort`) with no reconciliation; `setFocusedRack()` does not propagate to `outputs_`/`slots_.setScene()`/`slicePads_`; Engine boots `focusedRack=0` while UiState boots `-1`; MUTE/SOLO global path hardcodes scene 0 while LampModel reads diagonal rack bus; PadModes mutates `editScene()` while LampModel forces `lampScene=playingScene` in mute view.
- **Impact:** Mute/solo lamps and audio disagree; rack focus lost on scene switch; preview rack writes desync.

### SSOT-09 — Browse Preview regression
- **Consensus:** `2/2` + code-confirmed
- **Locations:** `src/engine/voice/PreviewVoice.cpp:58-59` (early-return on `buffer == installed_` even after one-shot ends), `src/gui/screens/browse/BrowseScreen.cpp:254-320,375-386` (never pushes initial `PreviewGain` or `PreviewService.setEnabled()`), `src/engine/mix/HeadphoneRouter.cpp` (sleeps phonesAux after 4 blocks), `src/app/PreviewService` (silently drops on full bridge queue)
- **Defect:** Preview voice early-returns when the new buffer equals the installed pointer, even after the one-shot has finished, so re-triggering the same sample does nothing. Browse screen never pushes initial `PreviewGain` or enables `PreviewService`. HeadphoneRouter sleeps the phonesAux path after 4 idle blocks, cutting preview tails. `PreviewService` silently drops requests on a full bridge queue.
- **Impact:** Browse preview unreliable/stuck; missing gain init; preview tails cut; silent drop on saturation.

### SSOT-10 — Multi-rack gain staging (MasterLimiter OFF + 0 dB summing) & 16-bit TDM packing (CodecMap)
- **Consensus:** `code-confirmed` vs DriftOS & Ember16
- **Locations:** `src/engine/mix/Mixer.h:111` (`MasterLimiter` default off), `src/engine/mix/Mixer.h:463` (`globals_` 0 dB summing), `src/platform/imx6/io/CodecMap.cpp:171-265` (16-bit TDM packing without -sample inversion)
- **Defect:** With `MasterLimiter` OFF by default and 0 dB summing across 16 racks, summed output hard-clips. `CodecMap` packs 16-bit TDM without the -sample inversion and 32-bit hi/lo split + 64-frame PHONES delay used by DriftOS & Ember16, risking DC offset and phones latency mismatch.
- **Impact:** Hard-clip on multi-rack sums; phones latency/DC mismatch vs reference platforms.

### P1 Findings (non-blocking, scheduled)

| ID | Location | Finding |
| :--- | :--- | :--- |
| P1-01 | `src/engine/parallel/ForkJoin`, `src/engine/voice/StretcherBank`, `src/engine/voice/TrackVoice` | `ForkJoin`/`StretcherBank`/`TrackVoice::droppedEvents_` and `Log::level_` are non-atomic races under multi-threaded access |
| P1-02 | `src/audio/bridge/SecondaryBridge.cpp` | `collectRetired()` has zero callers — retired secondary-bridge objects never reclaimed |
| P1-03 | `src/engine/Engine.cpp:1012-1015` | Never calls `Arranger::afterSwitch()` after scene/pattern switch |
| P1-04 | `src/engine/seq/ScenePatternSwitcher` | `setPatternLength`/`setPatternMuteSolo` missing `patternVersion_` bump |
| P1-05 | `src/engine/.../UiFeed` | `UiFeed.bpm` vs `syncBpm` divergence |
| P1-06 | `src/sync/ProDjLink.h` | `beatNs` latency mismatch in ProDjLink follower |
| P1-07 | `src/engine/seq/` | `Pattern.trackMutes` shadow state duplicates mixer mutes |
| P1-08 | `src/engine/.../FrameOps` | `FrameOps::afsOf` ignores scene index |
| P1-09 | `src/platform/imx6/audio/CodecGroup.cpp` | `CodecGroup::stats()` omits `auxDrops_`/`captureGaps_` |
| P1-10 | `src/gui/screens/trackmenu/TrackPanel`, `src/gui/screens/effects/EffectPanel` | Static process-globals in TrackPanel/EffectPanel |
| P1-11 | `src/engine/bridge/EngineBridge.cpp` (drops) | Per-queue drop stats not exported to UiFeed/telemetry |
| P1-12 | `src/domain/...` | Dual writers on `sequenceFollow`/`developerMode`/`dark` and `analogLoop->setLimiter` |
| P1-13 | `src/engine/fx/FxProcessor.cpp` | `FxProcessor::refreshIdle()` ownership vs `FxSlotBank` (partially resolved PR #96) |
| P1-14 | `src/app/UiSync.cpp` | Single `UiSync` 80% badge owner (partially resolved PR #96) |

### Resolved False Positive

- **EngineBridge `swapHeld()`** (`src/engine/bridge/EngineBridge.cpp:586-596`): Initially flagged as unguarded retire. **Resolved:** the function IS guarded by `if (!retired_.canRetire()) return false;` at entry. Classified as false positive; no change required.

---

## 5. Permanent Anti-Patch Engineering Contract

Five enforceable rules. Any PR touching state that crosses an owner boundary must satisfy all five. CI gates (Section 6) enforce them.

1. **Single-Owner Rule (SOR):** Every mutable runtime field has exactly one owner (Section 2). No module may write another owner's field except through the owner's published channel. Direct field writes across owners are forbidden and fail `check-deps.py`/code review.
2. **Channel-Only Cross-Owner Mutation (COCM):** Cross-owner state changes must traverse `CommandBus`, `EngineBridge` (SPSC 4096 / MPSC 256 / RetireQueue 1024), `UiFeed` SeqLock, `EventQueue`, or `SystemSnapshot`. No shared mutable globals, no static process-globals (P1-10), no dual writers (P1-12).
3. **Atomic Publication Rule (APR):** State read on the audio thread (`Instance::params_`, `FxSlotBank` masks, `GlobalVoicePool` counters) must be published via `std::atomic`/SeqLock/version counter with a quiesce or grace period (`>= 2` blocks for retire). No clear/rebuild on main thread without quiesce (SSOT-03).
4. **Telemetry Parity Rule (TPR):** Every owner's internal counters (pool drops, bridge drops, CLAP slot state, on-demand bytes, aux/capture gaps) must be exported to `UiFeed` or `SystemSnapshot` (SSOT-01, SSOT-02, SSOT-05, SSOT-07, P1-09, P1-11). No silent counters.
5. **Idle-Sleep Single FSM (ISS):** Idle-sleep is governed by one consolidated FSM owned by Engine RT (Owner 2), consuming inputs from `HeadphoneRouter`, `OutputRouterStage`, `Mixer`, `FxSlotBank`, `XyFx`, `AnalogFilterSlot`. Duplicate per-subsystem sleep timers are forbidden (SSOT-06, SSOT-07).

### Mandatory Pre-PR SSOT Checklist

Every PR touching state must include this checklist in its description, all boxes checked:

- [ ] Owner identified for every mutated field (Section 2 table)
- [ ] No direct cross-owner field writes; all cross-owner traffic via listed channel
- [ ] Atomic publication verified for any audio-thread-read state (APR)
- [ ] New/changed counters exported to UiFeed or SystemSnapshot (TPR)
- [ ] Idle-sleep changes go through the single Engine RT FSM (ISS)
- [ ] `check-deps.py` = 0, `rt-lint.py` = 0, `lint-specifics.py` = 0
- [ ] `npm test` (`tests/sp16-atlas-mcp.test.js` + `tests/unified-atlas-and-hal.test.js`) = 100% pass
- [ ] ATLAS-SYNC line included in closing report

---

## 6. Sequential SSOT Wiring Roadmap

Six PRs, in order, each closing a cluster of SSOT gaps. Each PR must pass the Pre-PR SSOT Checklist (Section 5) and the ATLAS-SYNC gate (AGENTS.md §5.3).

| PR | Name | Closes | Scope |
| :--- | :--- | :--- | :--- |
| **PR-SSOT-AUDIO** | Audio path SSOT | SSOT-02, SSOT-06, SSOT-07, SSOT-10, P1-08, P1-09 | `Engine.cpp` onDemandBytes, Mixer xyFxAwake + setBusSleeping timing, idle-sleep FSM consolidation, MasterLimiter default policy, CodecMap TDM packing, CodecGroup stats |
| **PR-SSOT-POOLS** | Pool & counter SSOT | SSOT-01, SSOT-03, SSOT-04, SSOT-05, P1-01, P1-02, P1-11 | DevicePool/EngineBridge/CLAP slot telemetry export, Instance refreshParams quiesce, PluginEffect installInto atomicity, GlobalVoicePool counter export (48-lane), SecondaryBridge collectRetired callers, non-atomic races |
| **PR-SSOT-SLEEP-RT** | RT sleep single FSM | SSOT-06, SSOT-07, P1-13, P1-14 | Consolidate idle-sleep into single Engine RT FSM; remove duplicate timers; UiSync badge single owner; FxProcessor refreshIdle ownership |
| **PR-SSOT-PREVIEW** | Preview path SSOT | SSOT-09, P1-05 | PreviewVoice re-trigger fix, BrowseScreen initial PreviewGain/setEnabled, phonesAux sleep hold, PreviewService queue-drop telemetry, UiFeed bpm/syncBpm reconciliation |
| **PR-SSOT-RACK** | Rack focus & SOLO SSOT | SSOT-08, P1-03, P1-04, P1-07, P1-10, P1-12 | Reconcile Engine focusedRack_ vs UiState; setFocusedRack propagation to outputs_/slots_/slicePads_; boot default alignment; MUTE/SOLO scene-0 hardcode removal; Arranger afterSwitch call; patternVersion bump; remove static process-globals and dual writers |
| **PR-UX-MIXER-NAV** | Mixer navigation UX | (UX layer over SSOT-07/SSOT-10) | MixerScreen VU/meter, Send B meter exposure, master limiter toggle UX, idle-sleep status surface |

**Exit criteria for the roadmap:** all SSOT-01..SSOT-10 closed, P1 backlog reduced to <= 3, and `ATLAS-SYNC: PASS` on commit.

---

## ATLAS-SYNC

- Layer 1 (hardware truth): unaffected (this chapter documents software SSOT only).
- Layer 2 (HAL): unaffected.
- Layer 3B (livesp16): docs/atlas/ updated (this file, INDEX.md row, livesp16-atlas-index.json entry + ssot_state_machines object).
- Corpus freshness: unchanged (no src/ or tests/ edits).
- Verification: `npm test` (sp16-atlas-mcp + unified-atlas-and-hal) + JSON validation via `node` parse at closure.