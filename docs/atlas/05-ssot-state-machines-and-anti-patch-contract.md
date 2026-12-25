---
id: 05-ssot-state-machines-and-anti-patch-contract
title: 'SSOT State Machines, 19-Module Dataflow Graph & Anti-Patch Contract'
version: '1.0.0'
git_commit: 'f762710062a3'
parent: "./INDEX.md"
status: active
date: '2026-12-25'
ssot_campaign: 'SSOT-01..SSOT-10 CLOSED — PR #117..#122 (5c6dca44..ee33cb0a)'
wiring_invariants: 'SSOT-W1..SSOT-W3 — D1..D7 multi-model re-audit; track.exchange retired (PR-H2 3d4a28cb/f8eef801)'
clean_room_policy: 'INV-FW-03'
---

# 05 — SSOT State Machines, 19-Module Dataflow Graph & Anti-Patch Contract

> **Parent Atlas:** [`INDEX.md`](./INDEX.md) · **Previous:** [`04-hal-storage-network-and-formats.md`](./04-hal-storage-network-and-formats.md) · **Machine Index:** [`livesp16-atlas-index.json`](./livesp16-atlas-index.json) · **Practical Handbook:** [`../DEVELOPER-SSOT-GUIDE.md`](../DEVELOPER-SSOT-GUIDE.md)

> **CAMPAIGN STATUS (2026-12-18): CLOSED.** All **10 P0 SSOT gaps (`SSOT-01..SSOT-10`)** are remediated by **PR #117–#122** (merge commits `5c6dca44`, `a6e58fbb`, `afca7dd8`, `22fd5fd7`, `3ac61d38`, `ee33cb0a`). The post-campaign **ECO-Go exploratory re-audit (W1..W9, Section 7)** confirms **0 P0 SSOT gaps remaining** across all 9 partitions, with the residual lateral findings recorded as the structured backlog in Section 7.2.

> **POST-CAMPAIGN WIRING WAVE (2026-12-18):** PR #124–#128 merged, followed by **PR-H2** (`fix/pr-h2-wiring-engineevent-arranger-massstorage`, Pase 1 `3d4a28cb` / Pase 2 `f8eef801`). The **D1..D7 multi-model re-audit** that accompanied it produced the three **wiring invariants `SSOT-W1..SSOT-W3`** (§5.2) and closed the `track.exchange` decision (§5.3). Ownership was already sound; what the re-audit found was *unwired* state — hence the second rule set.

---

## 1. Executive Summary & Hybrid 3x Consensus Audit Methodology

This chapter codifies the **single source of truth (SSOT) state-machine contract** for `SP16:LIVE` (`livesp16` `v1.0.0`, originally audited at `e3bbd3a9`, synced to `f762710062a3`). It is the result of a **hybrid 9-scope audit (W1..W9)** that exhaustively traced ownership, read/write edges, and state duplication across all **19/19 `src/` modules** and **1,047 indexed files** (`1,030` src + `388` tests at baseline `7c0cd0b4b368`, expanding to `1,047` files under the audit corpus). The audit was executed under a **multi-pass consensus protocol** to eliminate single-reviewer bias:

| Pass | Scope Coverage | Consensus | Method |
| :--- | :--- | :--- | :--- |
| **Pass A (3x)** | W1 `engine/{Engine,voice,sources,mod,parallel,notes,taps}`, W2 `engine/{mix,fx,afs}`, `fx/`, `dsp/`, W3 `plugin/`, `engine/bridge/`, `audio/` | **3x consensus** (three independent reviewers per scope, unanimous or majority-vote with tie-break) | Full function-by-function callgraph + field-level ownership trace against live code |
| **Pass B (2x)** | W7 `app/` | **2x consensus** (two independent reviewers) | Bootstrap / UiSync / FrameArea / SurfaceHost / SampleHost / GuiHost / UtilitySync / BrowsePart ownership trace |
| **Pass C (1x + tie-break)** | W4, W5, W6, W8, W9 | **1x + direct live-code tie-break** | Single reviewer per scope; every finding re-verified by a second reviewer against the cited `file:line` before classification |
| **Tie-break rule** | All `1/3` findings | **Direct live-code verification** | Reviewer opened the cited source, confirmed the exact line, and either upgraded to `confirmed` or downgraded to `false positive` (see SSOT-04 `swapHeld()` resolution) |

**Aggregate result:** **10 P0 SSOT gaps (SSOT-01..SSOT-10)**, **~14 P1 findings**, and **1 resolved false positive** (EngineBridge `swapHeld()` guard). All findings below cite exact `file:line` locations verified against commit `e3bbd3a9`. No `src/` or `tests/` files were modified by this audit; this chapter is documentation-only.

**Campaign closure result (2026-12-18):** the remediation campaign executed as **PR #117 (`5c6dca44`, `PR-SSOT-AUDIO`)**, **PR #118 (`a6e58fbb`, `PR-SSOT-POOLS`)**, **PR #119 (`afca7dd8`, `PR-SSOT-SLEEP-RT`)**, **PR #120 (`22fd5fd7`, `PR-SSOT-PREVIEW`)**, **PR #121 (`3ac61d38`, `PR-SSOT-RACK`)**, and **PR #122 (`ee33cb0a`, `PR-SSOT-LOOP-1` W1..W9 Convergence)**, closing **all 10 P0 gaps**. Every `Closure` block in Section 4 cites the remediation PR, its merge commit, and post-fix `file:line` evidence verified against campaign HEAD `ee33cb0a`; Section 6.1 records the executed PR map, and Section 7 records the post-campaign W1..W9 ECO-Go re-audit (**0 P0 remaining**) plus the backlog of discovered lateral bugs. Practical day-to-day maintenance guidance now lives in [`../DEVELOPER-SSOT-GUIDE.md`](../DEVELOPER-SSOT-GUIDE.md).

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
| **Owner 2 — Engine RT** | Audio-thread state: `GlobalVoicePool` (64), `Mixer`, `FxSlotBank` (103/439), `Sequencer`, `ScenePatternSwitcher`, `Transport`, `AnalogFilterSlot`, `XyFx`, `HeadphoneRouter`, `OutputRouterStage` | `SeqLock<UiFeed>` + `SPSC EventQueue<EngineEvent,1024>` | GUI (meters, playPos, bpm, scene/pattern), Surface (lamp cues), SystemMonitor (on-demand bytes) |
| **Owner 3 — SystemMonitor** (OS/HW + Services) | OS/HW telemetry (`/proc/stat` CPU, thermal, RSS), `SamplePool` bytes, codec group state, panel link, storage, autosave, logging | `SystemSnapshot` + `StatusRow` (1 Hz, non-RT) | Bootstrap, PowerHost, Telemetry, GUI (StatusRow) |
| **Owner 4 — App/Surface/GUI** | UI focus (`focusedRack`), pad modes, lamp model, shell navigation, screen state, mute/solo view | `CommandBus` / `UiSync` / `Engine::setFocusedRack()` | Engine (focus), Surface (lamp), GUI (screens) |

**Invariant:** No module outside an owner may mutate that owner's state by direct field write. All cross-owner traffic must traverse the listed channel. Violations are the subject of Section 4.

---

## 3. 19-Module State Inventory (W1..W9)

Each scope below documents what it **OWNS**, **READS**, **WRITES**, and **NEEDS**. "NEEDS" lists the owner/channel it depends on but does not own.

| Scope | Modules | OWNS | READS | WRITES | NEEDS |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **W1** | `engine/{Engine,voice,sources,mod,parallel,notes,taps}` | `GlobalVoicePool` (64 voices + `AmpEnvelopeLanes<64>`, 48 soft cap under real load), `SourceBank`, `PreviewVoice`, `ForkJoin`, `StretcherBank` (32 lanes), `NoteRouter`, `SamplingStage`/`LiveSampler`, `Ribbon`, `ModMatrix` | UiFeed inputs, `EngineBridge` commands, `SceneImage` POD | UiFeed (meters/playPos/bpm), `EventQueue`, voices, stretch lanes, note events | Owner 1 (scenes/patterns via bridge), Owner 2 (self), Owner 4 (focusedRack) |
| **W2** | `engine/{mix,fx,afs}`, `fx/`, `dsp/` | `Mixer` (2-stage, 16 RackBus), `FxSlotBank` (103 logical / 439 physical, PR #166 `3/3/2/2/3`), `DevicePool`, `XyFx`, `AnalogFilterSlot`, `HeadphoneRouter`, `OutputRouterStage`, `Metronome`, `MasterLimiter` (default OFF), `SoftLimiter`, `SidechainGraph` | `Engine` block context, `UiFeed`, voice pool gates | UiFeed (afsOver/afsLatency/xyFx), master bus, phones, outputs, FX active bits | Owner 2 (Engine scheduling), Owner 1 (FX chain via bridge) |
- **LFO Auto-Discover 4-Target Modulation:** Up to 4 simultaneous modulation targets per track with independent bipolar depth (-100%..+100%), `SendAmountB` modulation, and 3-slot FX/CLAP parameter modulation via `StripPlugMod` (hiding empty slots, showing real CLAP parameter names). Backward-compatible CBOR migration of legacy destination/depth into target 0. Two-panel `LfoScreen` with draggable bipolar depth bars and `+MAP` Touch-to-Learn. State resides in `ModMatrix` / `LfoStage` under Owner 2, consumed by `Engine::stepModulation`.
- **XY FX Rack Routing:** Target MASTER or RACK 01..16 (`XyFxState::targetRack` tag 19, `XyField::TargetRack`, respecting BOMB #1 muted-rack authority). Interactive `TARGET` pill in `XyFxScreen`. State resides in `XyFx` under Owner 2, with P1 fix removing redundant `Structure::Project` bridge flood in `XyFxCommand`.
- **Touch Strip USER1/USER2 Two-Layer Targets:** TRACK | RACK | SEND layer selectors exposing Rack (`rack.volume/pan/send/sendB/fx1..3`) and Send (`project.send*Volume, sendA/B.fx1..2`) targets in Ribbon, MotionPlayer, TouchStripScreen, and MotionScreen (preserving `sizeof(EngineMsg) <= 32`). State resides in `Ribbon` / `MotionPlayer` under Owner 4 / Owner 2.
| **W3** | `plugin/`, `engine/bridge/`, `audio/` | CLAP `Instance`/`Host`/`DsoRegistry`, `EngineBridge` (SPSC 4096 / MPSC 256 / RetireQueue 1024), `SecondaryBridge`, `DeviceManager`, `PluginTracks`, `PluginFxSlots` | `EngineBridge` install queue, `InstanceProcess` audio | `EngineBridge` installs, CLAP process calls, retire queue | Owner 1 (plugin state via bundle), Owner 2 (audio thread) |
| **W4** | `engine/{seq,transport,scene,midi_rt}`, `midi/`, `sync/` | `Sequencer`, `ScenePatternSwitcher`, `ChainPlayer`, `Arranger`, `Transport`, `OutScheduler`, `PortManager`, `ProDjLinkListener`, `MidiStage` | Transport playing state, pattern scope, `EngineBridge` | `EventQueue` (slice), MIDI out, transport tempo/phase | Owner 1 (pattern/scene), Owner 2 (Engine step order) |
| **W5** | `domain/`, `model/`, `edit/`, `params/`, `presets/`, `viewmodel/` | `Project`, `Scene`==Rack, `RackBus`, `Track`, `Pattern`, `CommandBus`, `Performer`, `EngineSync`, `FrameOps`, params catalogue (112), presets | `EngineBridge` feedback, `UiFeed` (read-only display) | `CommandBus` commands, `EngineSync` -> bridge, autosave triggers | Owner 2 (audio state via UiFeed), Owner 3 (storage) |
| **W6** | `hal/`, `platform/*`, `base/`, `services/` | `CodecGroup`, `CodecMap`, `Imx6AudioSystem`, `SystemMonitor`, `PanelLink`, `SamplePool`, `PreviewService`, `Autosave`, `AtomicWriter`, `Log` | Hardware registers, `/proc/stat`, storage volumes | Telemetry JSON, log sinks, sample pool bytes, OS tuning | Owner 3 (self), Owner 1 (bundle save) |
| **W7** | `app/` | `Bootstrap`, `UiSync`, `FrameAfsAndRack`, `FrameMixerAndTransport`, `FrameSceneManager`, `SurfaceHost`, `SampleHost`, `GuiHost`, `UtilitySync`, `BrowsePart` | `EngineBridge`, `UiFeed`, `SystemMonitor`, `CommandBus` | Engine install retries, UI sync, bootstrap wiring | Owners 1-4 (composition root) |
| **W8** | `surface/` | `InputRouter`, `PadModes`, `LampModel`, `StepKeys`, `ShellPort`, `EncoderAccel` | `UiFeed` (playStep), `Engine` (via focus), `Performer` | Pad triggers (MPSC 256 live notes), lamp TX, mute/solo commands | Owner 4 (focus), Owner 1 (mute/solo via CommandBus) |
| **W9** | `gui/` | `UiState`, `Shell`, `Navigator`, `TouchGesture` (`gui::touch`), `HomeScreen`, `MixerScreen`, `BrowseScreen`, `TrackMenuScreen`, `EffectScreens`, `XyFxScreen` | `UiFeed`, `SystemSnapshot`, `CommandBus` results | Screen transitions, touch overlay/capture, param edits, preview commands | Owner 4 (self), Owner 1 (edits) |

---

## 4. Verified SSOT Gap Registry — ALL 10 P0 Gaps CLOSED (SSOT-01..SSOT-10 + P1 + Resolved False Positive)

Each entry states **consensus strength**, **cited location**, **observed defect**, **impact**, and — new in this closure revision — a **`Status` / `Closure` block**. Audit locations are `file:line` verified against commit `e3bbd3a9`; closure evidence is `file:line` verified against campaign HEAD `ee33cb0a`.

### SSOT-01 — DevicePool / EngineBridge drops / CLAP Slot-Instance states have zero UiFeed/telemetry exposure
- **Consensus:** `3/3`
- **Locations:** `src/fx/DevicePool.h:71-83` (no telemetry export of `pooledCount`/`pendingCount`/`retireFullCount`/`poolFullDrops` into UiFeed), `src/engine/bridge/EngineBridge.h:108-111` (drop counters not surfaced), `src/plugin/host/PluginFxSlots.h` (slot/instance state not exposed)
- **Defect:** `DevicePool` (recycle/retire pressure), `EngineBridge` (queue drop stats), and CLAP slot/instance states are tracked internally but never published to `UiFeed` or `SystemMonitor`. Operators cannot observe pool pressure, bridge saturation, or plugin slot health at runtime.
- **Impact:** Silent resource exhaustion; no diagnostic surface for device-pool recycling or bridge drops.
- **Status: OPEN → CLOSED — PR #118 (`a6e58fbb`, `PR-SSOT-POOLS`)**
- **Closure evidence:** `src/engine/mod/AmpEnvelopeBank.h:177-188` (`MovableAtomicU64` lane counters), `src/engine/voice/GlobalVoicePool.h:126,131` (64-lane pool counter aggregation incl. `droppedEvents()`), `src/fx/DevicePool.h:88,126` (`residentBytes()` + pool-pressure counters), `src/app/Bootstrap.cpp:944-958` (1 Hz snapshot: `devicePoolRetireFull` / `devicePoolFullDrops` / `devicePoolPooled` / `voiceDroppedEvents` / `stretchLaneFallbacks`), `src/app/Telemetry.h:108-115` (`device_pool_*`, `bridge_cmd_dropped`, `bridge_install_dropped`, `voice_dropped_events`, `stretch_lane_fallbacks` JSON keys), `src/audio/DeviceManager.cpp:300-306` (`poll()` drains `SecondaryBridge::collectRetired()` so retired routes never leak). Zero silent counters remain (TPR satisfied).

### SSOT-02 — `Engine.cpp:876` onDemandBytes omits FxSlotBank/DevicePool memory
- **Consensus:** `1/3` confirmed in code
- **Locations:** `src/engine/Engine.cpp:876` (`const std::size_t onDemandBytes = xyFx_.onDemandBytes();`), `src/engine/Engine.h:188` (doc comment claims "shared FxSlotBank OnDemand + XyFx hybrid bytes")
- **Defect:** `Engine::stepTransport`/governor feed computes `onDemandBytes` from `xyFx_` only, despite the `UiFeed::onDemandBytes` contract (Engine.h:188) promising shared FxSlotBank OnDemand + XyFx hybrid bytes. `FxSlotBank` OnDemand device memory is omitted, so `DspBudgetGovernor` under-estimates on-demand FX byte cost.
- **Impact:** Governor budget skew; on-demand device memory invisible to DSP budget and telemetry.
- **Status: OPEN → CLOSED — PR #118 (`a6e58fbb`, `PR-SSOT-POOLS`)**
- **Closure evidence:** `src/engine/Engine.cpp:887-895` (`governorInput` now computes `onDemandBytes = xyFx_.onDemandBytes() + fx_.onDemandBytes()`) and `src/engine/Engine.cpp:842` (`feedAcc_.onDemandBytes` published to UiFeed), `src/engine/fx/FxSlotBank.h:151-153,333` (`onDemandBytes()` includes `devicePool_.residentBytes()`; slot-held footprints counted from offer to retire in `src/engine/fx/FxSlotBank.cpp:590-699`), `src/fx/DevicePool.h:88` + `src/fx/DevicePool.cpp:119,134` (`residentBytes_` maintained via `footprintBytes()`), `src/engine/DspBudgetGovernor.h:36,59-62` (governor consumes the shared hybrid byte figure). The `src/engine/Engine.h:188` "shared FxSlotBank OnDemand + XyFx hybrid bytes" contract is now literal.

### SSOT-03 — `Instance::refreshParams()` UB: main-thread rebuild vs audio-thread read without quiesce
- **Consensus:** `1/3` confirmed UB
- **Locations:** `src/plugin/clap/Instance.cpp:341-375` (`params_.clear()` / `values_.clear()` / `paramIndex_.clear()` then rebuild), `src/plugin/clap/InstanceProcess.cpp:133,146` (`param(id)` reads on audio thread)
- **Defect:** `refreshParams()` clears and rebuilds `params_`/`values_`/`paramIndex_` on the main thread while the audio thread reads them via `param(id)` in `InstanceProcess::automate`/`modulate` with no quiesce, fence, or version gate. Data race / use-after-free under concurrent refresh.
- **Impact:** UB on CLAP param refresh during playback; potential crash or stale param reads.
- **Status: OPEN → CLOSED — PR #119 (`afca7dd8`, `PR-SSOT-SLEEP-RT`)**
- **Closure evidence:** `src/plugin/clap/Instance.h:353-372` (immutable `ParamSnapshot` — `std::vector<Entry> entries` + `std::unique_ptr<std::atomic<double>[]> values` — published via `std::atomic<const ParamSnapshot*> snapshotPub_` and retired into `retiredSnapshots_` until the audio side is observed out of every read), `src/plugin/clap/Instance.cpp:385` (`std::make_unique<ParamSnapshot>` rebuild on the main thread), `src/plugin/clap/InstanceProcess.cpp:54-63,157-176` (audio thread reads the published snapshot under `ScopedAudioCall` with `memory_order_acquire`; binary search over `order` by id). Nothing the audio thread touches is cleared or freed under it (APR satisfied).

### SSOT-04 — `PluginEffect::installInto()` non-atomic bus/busSlot_ + premature busSceneMask_
- **Consensus:** `2/3` confirmed
- **Locations:** `src/plugin/adapters/PluginEffect.cpp:43-78` (`bus_`/`busSlot_` writes, `busSceneMask_.fetch_or`), `src/plugin/adapters/PluginEffect.cpp:121-135` (`drainStripMods` reads `bus_`/`busSlot_`/`busSceneMask_`)
- **Defect:** `installInto()` writes non-atomic `bus_`/`busSlot_` and sets `busSceneMask_` before confirming `EngineBridge::installRaw` acceptance. A failed/queued install leaves a dangling scene mask and inconsistent bus pointer.
- **Impact:** Strip-mod routing corruption on failed CLAP FX installs; stale scene mask.
- **Status: OPEN → CLOSED — PR #119 (`afca7dd8`, `PR-SSOT-SLEEP-RT`)**
- **Closure evidence:** `src/plugin/adapters/PluginEffect.h:108-109` (`std::atomic<int> busSlot_`, `std::atomic<std::uint16_t> busSceneMask_`), `src/plugin/adapters/PluginEffect.cpp:47,64-66` (release-ordered publication after bridge acceptance, with first-install detection), `:120-124,271-275` (acquire-ordered `drainStripMods()` / `pendingWake()` reads). No dangling scene mask or inconsistent bus pointer survives a failed or queued install.

### SSOT-05 — Preview/envelope lane accounting reads wrong pool (16-lane fallback vs 64-lane real pool)
- **Consensus:** `3/3`
- **Locations:** `src/app/Bootstrap.cpp:L915,L1042` (reads `sources().envelopes().droppedEvents()` — 16-lane fallback), `src/engine/mod/LfoStage.cpp:288-307` (writes both banks), `src/engine/voice/GlobalVoicePool` (steal/fallback/drop counters unexported)
- **Defect:** Bootstrap telemetry reads the `SourceBank` 16-lane envelope fallback counters instead of the real `GlobalVoicePool` 64-lane pool counters; `LfoStage` writes both banks creating split-brain accounting. GlobalVoicePool steal/fallback/drop counters are not exported to telemetry.
- **Impact:** Envelope drop telemetry undercounts by ~3x; misleading DSP budget and voice-pool diagnostics.
- **Status: OPEN → CLOSED — PR #118 (`a6e58fbb`, `PR-SSOT-POOLS`)**
- **Closure evidence:** `src/app/Bootstrap.cpp:944` (telemetry now reads the real 64-lane `engine->engine().voicePool().envelopes().droppedEvents()`), `src/app/Bootstrap.cpp:957-958` (`voicePool().droppedVoiceEvents()` / `voicePool().stretchLaneFallbacks()`), `src/engine/voice/GlobalVoicePool.h:126,131` (pool-level export), `src/engine/mod/AmpEnvelopeBank.h:177-188` (move-safe `MovableAtomicU64` lane counters — copy/move-preserving relaxed atomics, no split-brain accounting). The 16-lane `SourceBank` fallback counters remain internal to the fallback bank only.

### SSOT-06 — Mixer xyFxAwake ignores `XyFx::sleeping()`; setBusSleeping one block late
- **Consensus:** `1/3` confirmed
- **Locations:** `src/engine/mix/Mixer.cpp:1727` (`const bool xyFxAwake = (h.xyFx != nullptr);`), `src/engine/Engine.cpp:1660` (`mixer_.processMaster(b, hooks_);`), `src/engine/Engine.cpp:1662` (`xyFx_.setBusSleeping(...)` called after processMaster)
- **Defect:** `xyFxAwake` considers only whether `h.xyFx != nullptr`, ignoring `XyFx::sleeping()`, so master idle-sleep is blocked permanently while an XY FX object is installed even when it is asleep. Additionally `xyFx_.setBusSleeping()` is invoked one block after `processMaster` at :1660, so the sleep flag lags by one block.
- **Impact:** Master never reaches idle-sleep with XY FX installed; wasted DSP budget and delayed sleep transitions.
- **Status: OPEN → CLOSED — PR #119 (`afca7dd8`, `PR-SSOT-SLEEP-RT`)**
- **Closure evidence:** `src/engine/Engine.cpp:1671-1673` (`hooks_.xyFxAwake = !xyFx_.sleeping() || xyFx_.running() || xyFx_.engaged()` — a sleeping, non-running, disengaged XY FX no longer pins the master awake), `src/engine/Engine.cpp:1676-1680` (`xyFx_.setBusSleeping(mixer_.masterIdleForXy() && ...)` — the bus-sleep flag is derived from the master's own idle state in the same block, never from the XY-induced awakeness, so it no longer lags), `src/engine/mix/Mixer.cpp:1740,1748,1808` (single engine-owned awake verdict consumed by `processMaster`), `src/engine/mix/Mixer.h:67-69` (documented default).

### SSOT-07 — Duplicate idle-sleep FSMs + missing Send B meter
- **Consensus:** `3/3`
- **Locations:** `src/engine/mix/HeadphoneRouter.h:98,136` (`idleBlocks_`), `src/engine/mix/OutputRouterStage.h:111` (`phonesIdleBlocks_`), `src/engine/mix/Mixer.cpp` (`send*Sleeping_`/`masterFxSleeping_` vs `FxSlotBank::sendIdle()`/`masterIdle()`), `src/engine/fx/FxSlotBank.cpp:240-260` (`sparseActiveSlotsMask_` ignoring `FxProcessor::tailSleeping_`), `src/engine/BlockBuffers.h` (no Send B meter in `MeterBlock`)
- **Defect:** Idle-sleep is governed by at least four independent FSMs (HeadphoneRouter, OutputRouterStage, Mixer send/master FX, FxSlotBank sparse mask) with no single owner; `sparseActiveSlotsMask_` ignores `FxProcessor::tailSleeping_`. `MeterBlock` has no Send B meter.
- **Impact:** Sleep state divergence between routers/FX; phantom wakeups; missing Send B metering.
- **Status: OPEN → CLOSED — PR #119 (`afca7dd8`, `PR-SSOT-SLEEP-RT`) for the sleep-FSM consolidation + PR #118 (`a6e58fbb`, `PR-SSOT-POOLS`) for the Send B meter**
- **Closure evidence (single sleep FSM):** `src/engine/mix/OutputRouterStage.cpp:211-215,249` (unified onto `phones_.sleeping()` — the duplicate `phonesIdleBlocks_` timer is removed), `src/fx/FxProcessor.cpp:348,457,470-472,595-601` + `src/fx/effects/Plugin.h:34` + `src/plugin/adapters/PluginEffect.cpp:265` (`HostedEffect::pendingWake()` wakes `tailSleeping_` CLAP slots; `FxSlotBank` consumes the single pending-wake verdict instead of re-deriving its own mask), `src/engine/parallel/ForkJoin.h:50-57` and `src/base/Log.h:100` (atomic counters — `forks_`/`sleeps_`/`skipped_`, `level_`).
- **Closure evidence (Send B meter):** `src/engine/mix/Mixer.h:45` (`kMeterSendB`), `src/engine/mix/Mixer.cpp:1657,1701,1723` (`storeMeter(meters_, kMeterSendB, ...)`), `src/app/UiSync.cpp:298` (`sendBPeak` SeqLock publication), `src/gui/core/Feeds.cpp:110-116` + `src/gui/core/Feeds.h:96` (`sendBPeakHoldDb()`), surfaced in `src/gui/screens/effects/DeviceMatrixScreen.cpp:712` and `src/gui/screens/mixer/MixerScreen.cpp:252`.

### SSOT-08 — Rack-Focus & SOLO split-brain
- **Consensus:** `2/2` (W7 reviewers) + code-confirmed
- **Locations:** `src/surface/LampModel.cpp:181-182` (`lampScene = muteView ? scene : edit` forces playing scene in mute view), `src/surface/PadModes.cpp:286,339` (`toggleMute`/`toggleSolo` on `editScene()`), `src/engine/Engine.cpp:358-367` (`setFocusedRack()` skips `outputs_`/`slots_.setScene()`/`slicePads_`), boot wiring (`focusedRack=0` in Engine vs `UiState=-1`), `src/gui/screens/trackmenu/TrackGrid` (`globalSceneCursor_` + 10 direct `previewRack` writes), global MUTE/SOLO hardcodes scene 0 (`toggleRackSolo(0, pad)`) while `LampModel` reads diagonal `rackBus(s,s)`
- **Defect:** Rack focus is owned by both Engine (`focusedRack_`) and UI (`UiState`/`ShellPort`) with no reconciliation; `setFocusedRack()` does not propagate to `outputs_`/`slots_.setScene()`/`slicePads_`; Engine boots `focusedRack=0` while UiState boots `-1`; MUTE/SOLO global path hardcodes scene 0 while LampModel reads diagonal rack bus; PadModes mutates `editScene()` while LampModel forces `lampScene=playingScene` in mute view.
- **Impact:** Mute/solo lamps and audio disagree; rack focus lost on scene switch; preview rack writes desync.
- **Status: OPEN → CLOSED — PR #121 (`3ac61d38`, `PR-SSOT-RACK`)**
- **Closure evidence:** `src/surface/ShellPort.h:102` (`isGlobalRackView(const ShellPort&)` — the one Global-vs-Focused predicate), `src/surface/PadModes.cpp:273,283,290,317,337,355,365,376` (all eight pad-mode mutation sites gated on it; no bare `focusedScene() < 0` remains), `src/surface/LampModel.cpp:158-176` (Global Rack `(pad,pad)` diagonal paints rack/scene pads only in actual Global View) + `:180-183` (`lampScene = edit` — MUTE/SOLO lamps answer the exact scene the pads act on while playing `P != F`), `src/app/SurfaceHost.cpp:318` (`sequenceFollow`/`developerMode`/`dark` have ONE writer — `GuiHost::frame()` reads the settings), `src/gui/screens/home/HomeScreen.cpp:457-474,629-653` (`globalSceneCursor_` synced to `state.previewRack`), `src/gui/core/ShellCore.cpp` (fallback clears `previewRack = -1`), `src/engine/Engine.cpp:358-373` (`setFocusedRack()` propagates parity to `sources_`, `ribbon_`, `router_`, `fx_`, `slots_` and restores `slicePads_` from `sliceMaps_`), `src/engine/seq/ScenePatternSwitcher.cpp:245,256` (`patternVersion_` bumped on pattern length/mask edits), `src/domain/FrameOps.cpp:20` + `src/domain/FrameOps.h:17-23` (`afsOf` reads the project's single-owner AFS store — no second per-scene store).

### SSOT-09 — Browse Preview regression
- **Consensus:** `2/2` + code-confirmed
- **Locations:** `src/engine/voice/PreviewVoice.cpp:58-59` (early-return on `buffer == installed_` even after one-shot ends), `src/gui/screens/browse/BrowseScreen.cpp:254-320,375-386` (never pushes initial `PreviewGain` or `PreviewService.setEnabled()`), `src/engine/mix/HeadphoneRouter.cpp` (sleeps phonesAux after 4 blocks), `src/app/PreviewService` (silently drops on full bridge queue)
- **Defect:** Preview voice early-returns when the new buffer equals the installed pointer, even after the one-shot has finished, so re-triggering the same sample does nothing. Browse screen never pushes initial `PreviewGain` or enables `PreviewService`. HeadphoneRouter sleeps the phonesAux path after 4 idle blocks, cutting preview tails. `PreviewService` silently drops requests on a full bridge queue.
- **Impact:** Browse preview unreliable/stuck; missing gain init; preview tails cut; silent drop on saturation.
- **Status: OPEN → CLOSED — PR #120 (`22fd5fd7`, `PR-SSOT-PREVIEW`)**
- **Closure evidence:** `src/engine/voice/PreviewVoice.cpp:134-135` (`render()` clears `installed_` when the one-shot has ended — re-posting the same buffer restarts from frame 0) + `:59-64` (idempotent-stop / re-trigger contract) + `:27` (`forcedSteals_ = 0` in `prepare()` — the counter measures one engine lifetime), `src/app/views/track/Browse.cpp:265,300` (`syncPreviewState()` in `open()` and `resume()` — the engine and the preview service follow the settings from frame 0; definition at `:361`), `src/services/library/PreviewService.h:35` (`kMaxPublishRetries = 4` bounded retry budget) + `src/services/library/PreviewService.cpp:99-131` (queue-refused publishes are held and retried on `tick()`; `playing_ = file` is set before `clearPendingPlay()` at `:129-130` so a successful publish always supersedes a held retry; exhaustion or a disabled sink reclaims the hold — no silent drops).

### SSOT-10 — Multi-rack gain staging (MasterLimiter OFF + 0 dB summing) & 16-bit TDM packing (CodecMap)
- **Consensus:** `code-confirmed` vs DriftOS & Ember16
- **Locations:** `src/engine/mix/Mixer.h:111` (`MasterLimiter` default off), `src/engine/mix/Mixer.h:463` (`globals_` 0 dB summing), `src/platform/imx6/io/CodecMap.cpp:171-265` (16-bit TDM packing without -sample inversion)
- **Defect:** With `MasterLimiter` OFF by default and 0 dB summing across 16 racks, summed output hard-clips. `CodecMap` packs 16-bit TDM without the -sample inversion and 32-bit hi/lo split + 64-frame PHONES delay used by DriftOS & Ember16, risking DC offset and phones latency mismatch.
- **Impact:** Hard-clip on multi-rack sums; phones latency/DC mismatch vs reference platforms.
- **Status: OPEN → CLOSED — PR #117 (`5c6dca44`, `PR-SSOT-AUDIO`)**
- **Closure evidence (TDM packing & phones parity):** `src/platform/imx6/io/CodecMap.h:75-84` (`packTdm` quantizes each logical channel to one 32-bit signed word — `0x1p31f` scale, round-half-away, clamp, NaN → 0 — stored as hi/lo across two consecutive 16-bit TDM frame slots: high half in `out[slot]`, low half in `out[slot+1]`), `src/platform/imx6/io/CodecMap.cpp:106-124` (NEON/scalar bit-exact `softClip` parity over four lanes), `src/platform/imx6/io/CodecMap.h:94-113` + `src/platform/imx6/io/CodecMap.cpp:400-460` (`PhonesOutput`: fixed 64-frame stereo `S24_LE` delay ring, `kDelayFrames = 64`, period-thread only) + `src/platform/imx6/audio/CodecGroup.h:113` (`phonesOut_` lags MAIN by exactly one period — stock phones latency parity).
- **Closure evidence (gain staging & DAC shaper):** `src/platform/imx6/audio/CodecGroup.h:13-14,50` (`-mainGain`/`-phonesGain`: the AK4458/AK4452 DACs invert phase, so packing applies the negated stock `-6.02 dB` gain while FILTER SEND keeps its positive `sendGain`), `src/platform/imx6/audio/CodecGroup.cpp:549-553,581,615,917-919`, `src/platform/imx6/io/CodecMap.h:57-73` (`softClipDacUnit`: C1-transparent identity — bit-exact — up to the `0.95f` knee (`-0.45 dBFS` DAC = `1.90f` float master), then `0.95f + 0.049f·tanh((|v| − 0.95f)/0.049f)` with asymptote `0.999f` (`-0.01 dBFS`), NaN/±Inf → 0) applied on the DAC domain at `src/platform/imx6/io/CodecMap.cpp:293,326,429,459-460` — the Mixer stays 100% linear while multi-rack sums past `2.0f` float (`0 dBFS` DAC) are shaped instead of raw-clamped (parity verified against DriftOS & Ember16).
- **Closure evidence (codec telemetry):** `src/platform/imx6/audio/CodecGroup.cpp:678,713,729,746,764,831` (`auxDrops_` / `captureGaps_` relaxed-atomic counters) + `:956-957` (`stats()` export), `src/hal/Audio.h:113-114` (`hal::AudioStats`), `src/app/Telemetry.h:40-41,122` (JSON keys), `src/app/Bootstrap.cpp:516-517,913-938,1076` (1 Hz snapshot + shutdown log).

### P1 Findings (non-blocking, scheduled) — Post-Campaign Status

Closure evidence for the P1 rows below is cited inline in the corresponding PR rows of Section 6.1; the remaining non-P0 items are scheduled hygiene — none is a P0 SSOT violation, and the lateral findings discovered by the re-audit live in Section 7.2.

| ID | Location | Finding | Post-Campaign Status |
| :--- | :--- | :--- | :--- |
| P1-01 | `src/engine/parallel/ForkJoin`, `src/engine/voice/StretcherBank`, `src/engine/voice/TrackVoice` | `ForkJoin`/`StretcherBank`/`TrackVoice::droppedEvents_` and `Log::level_` are non-atomic races under multi-threaded access | **CLOSED — PR #118/#119:** `TrackVoice.h:115,149` + `AmpEnvelopeBank.h:177-188` (`MovableAtomicU64`), `StretcherBank.h:117-129`, `ForkJoin.h:50-57`, `Log.h:100` (all atomics) |
| P1-02 | `src/audio/bridge/SecondaryBridge.cpp` | `collectRetired()` has zero callers — retired secondary-bridge objects never reclaimed | **CLOSED — PR #118:** `DeviceManager.cpp:300-306` (`poll()` drains every managed bridge's retire ring) |
| P1-03 | `src/engine/Engine.cpp:1012-1015` | Never calls `Arranger::afterSwitch()` after scene/pattern switch | **CLOSED — PR-B1 (`#126`):** wired at `src/engine/Engine.cpp:1042` (`arranger_.afterSwitch(ctx_, b.timing, transport_, tempoBefore)`, after `ScenePatternSwitcher::process`); probe `tests/unit/domain/test_render.cpp:434` (`SSOT-W3` production-caller rule) |
| P1-04 | `src/engine/seq/ScenePatternSwitcher` | `setPatternLength`/`setPatternMuteSolo` missing `patternVersion_` bump | **CLOSED — PR #121:** `ScenePatternSwitcher.cpp:245,256` |
| P1-05 | `src/engine/.../UiFeed` | `UiFeed.bpm` vs `syncBpm` divergence | **OPEN (non-P0, display-only):** `UiSync.cpp:220-221` prefers `feed->syncBpm` under an active sync badge vs `FrameMixerAndTransport.cpp` mirror |
| P1-06 | `src/sync/ProDjLink.h` | `beatNs` latency mismatch in ProDjLink follower | **OPEN (non-P0)** |
| P1-07 | `src/engine/seq/PatternData.h`, `src/engine/mix/MixerCold.cpp` | `Pattern.trackMutes/trackSolos` vs Mixer strip-mute boundary (two gate levels, not a shadow) | **DOCUMENTED (non-P0) — see P1-07 entry below** |
| P1-08 | `src/engine/.../FrameOps` | `FrameOps::afsOf` ignores scene index | **CLOSED — PR #121:** `FrameOps.cpp:20` + `FrameOps.h:17-23` (project single-owner AFS store contract) |
| P1-09 | `src/platform/imx6/audio/CodecGroup.cpp` | `CodecGroup::stats()` omits `auxDrops_`/`captureGaps_` | **CLOSED — PR #117:** `CodecGroup.cpp:956-957`, `Audio.h:113-114`, `Telemetry.h:40-41,122`, `Bootstrap.cpp:913-938` |
| P1-10 | `src/gui/screens/trackmenu/TrackPanel`, `src/gui/screens/effects/EffectPanel` | Static process-globals in TrackPanel/EffectPanel | **OPEN (non-P0, scheduled hygiene)** |
| P1-11 | `src/engine/bridge/EngineBridge.cpp` (drops) | Per-queue drop stats not exported to UiFeed/telemetry | **CLOSED — PR #118:** `Telemetry.h:111-112` (`bridge_cmd_dropped`/`bridge_install_dropped`) + `Bootstrap.cpp:944-958` |
| P1-12 | `src/domain/...` | Dual writers on `sequenceFollow`/`developerMode`/`dark` and `analogLoop->setLimiter` | **CLOSED — PR #121/#122:** `SurfaceHost.cpp:318` (single writer), `SurfaceHost.cpp:219-223` (`mixer.toggleLayer` command owns `mixerLayer`) |
| P1-13 | `src/fx/FxProcessor.cpp` | `FxProcessor::refreshIdle()` ownership vs `FxSlotBank` (partially resolved PR #96) | **CLOSED — PR #119:** single pending-wake verdict (`FxProcessor.cpp:457`) consumed by `FxSlotBank` |
| P1-14 | `src/app/UiSync.cpp` | Single `UiSync` 80% badge owner (partially resolved PR #96) | **PARTIAL (non-P0):** no P0 impact; tracked with W9 UX follow-up |

#### P1-07 — `Pattern.trackMutes` / `trackSolos` vs Mixer-mute (track strip mute) boundary

**Source of truth (1:1):** `src/engine/seq/PatternData.h:45-51` (comment). Effective-gate implementation: `src/engine/mix/MixerCold.cpp:403-437` (`Mixer::updateGates`).

- **Two distinct gate levels — not a shadow.** `PatternData.trackMutes` / `trackSolos` are per-pattern mute/solo masks (`SCN-011/012`, bit `t` = track `t`). This is one gate level only, **never a shadow of the Mixer's strip mute**. Nothing writes these masks from the mixer side.
- **Flow (pattern → mixer).** `model::Pattern::trackMutes/trackSolos` → `SceneImage` → `ScenePatternSwitcher` → `Mixer::setPatternMuteSoloForRack(rack, mute, solo, frame)` (`Mixer.h:167`, `MixerCold.cpp:483-493`), stored as `patternMute_` / `patternSolo_` (per scene/rack).
- **Precedence / effective gate (Mixer-owned).** The Mixer receives the active pattern's masks and ORs them with the live strip mute/solo in `Mixer::updateGates()` — a track sounds only when it is **muted at neither level** and, if **any solo is set at either level**, it is **soloed at either level** (`MIX-003` / `SCN-012` / `OQ-11`). In code: `mute = patternMute | stripMuteEffective`; `solo = patternSolo | stripSolo`; `soloMask = (solo != 0) ? solo : 0xFFFF`; audible = `(~mute & soloMask & ~stopSteps) | (~lockMute & stopSteps)`. The Mixer owns the resulting effective gate (mute ramp / `audible_`); pattern masks are inputs, not the gate.

### Resolved False Positive

- **EngineBridge `swapHeld()`** (`src/engine/bridge/EngineBridge.cpp:586-596`): Initially flagged as unguarded retire. **Resolved:** the function IS guarded by `if (!retired_.canRetire()) return false;` at entry. Classified as false positive; no change required.

---

## 5. Permanent Anti-Patch Engineering Contract

**Eight enforceable rules** — five **ownership** rules (SOR / COCM / APR / TPR / ISS, §5.1) and three **wiring** rules (`SSOT-W1..SSOT-W3`, §5.2). Any PR touching state that crosses an owner boundary must satisfy all eight. CI gates (Section 6) enforce them.

### 5.1 Ownership Rules (SOR / COCM / APR / TPR / ISS)

1. **Single-Owner Rule (SOR):** Every mutable runtime field has exactly one owner (Section 2). No module may write another owner's field except through the owner's published channel. Direct field writes across owners are forbidden and fail `check-deps.py`/code review.
2. **Channel-Only Cross-Owner Mutation (COCM):** Cross-owner state changes must traverse `CommandBus`, `EngineBridge` (SPSC 4096 / MPSC 256 / RetireQueue 1024), `UiFeed` SeqLock, `EventQueue`, or `SystemSnapshot`. No shared mutable globals, no static process-globals (P1-10), no dual writers (P1-12).
3. **Atomic Publication Rule (APR):** State read on the audio thread (`Instance::params_`, `FxSlotBank` masks, `GlobalVoicePool` counters) must be published via `std::atomic`/SeqLock/version counter with a quiesce or grace period (`>= 2` blocks for retire). No clear/rebuild on main thread without quiesce (SSOT-03).
4. **Telemetry Parity Rule (TPR):** Every owner's internal counters (pool drops, bridge drops, CLAP slot state, on-demand bytes, aux/capture gaps) must be exported to `UiFeed` or `SystemSnapshot` (SSOT-01, SSOT-02, SSOT-05, SSOT-07, P1-09, P1-11). No silent counters.
5. **Idle-Sleep Single FSM (ISS):** Idle-sleep is governed by one consolidated FSM owned by Engine RT (Owner 2), consuming inputs from `HeadphoneRouter`, `OutputRouterStage`, `Mixer`, `FxSlotBank`, `XyFx`, `AnalogFilterSlot`. Duplicate per-subsystem sleep timers are forbidden (SSOT-06, SSOT-07).

### 5.2 Wiring Rules (`SSOT-W1..SSOT-W3`) — D1..D7 Multi-Model Re-Audit

The five ownership rules keep *who owns what* honest. The **D1..D7 multi-model re-audit** (OpenCode, post-PR-H2) showed that state can be perfectly owned and still be **unwired**: a second writer nobody grepped for, a feed field the GUI never compares, or a control/handler that exists in code but has no production path. These three rules close that class and are cheap to verify — three `grep`s plus one `dirty()` read.

6. **One-Writer Rule (`SSOT-W1`):** Every `hal::ControlId::*`, every `SettingsValues` key (e.g. `live.inputLatency` = `domain::system::kLiveInputLatencyKey`, `src/domain/SystemSettings.h:88`) and every `UiRouter::addCommand()` id has **exactly 1 productive writer** and **0 duplicated `last*` shadow variables**, proven with `grep` before Pase 1 closes. A `last*` member is legal only as the publish-dedup mirror **inside** the one writer that owns the value — `lastMasterLimiter_` / `lastInputLatency_` in `src/app/views/frame/FrameAfsAndRack.cpp`; the same value cached in a second module is a shadow and is deleted (SSOT-08/P1-12 precedent `src/app/SurfaceHost.cpp:318`; the `browse.*` split cache was eliminated in PR-BL08 `#125`, `src/app/views/track/Browse.cpp`).
7. **Async-Feed Dirty Gate (`SSOT-W2`):** Every field added to `UiFeed`/`UiState` that the GUI consumes (e.g. `idleSleep`, `midiInAtMs`, `midiOutAtMs`) must have its **explicit comparison** in `Shell::dirty()` or `<Screen>::dirty()`. A field written by another owner with no `dirty()` comparison never requests a frame — it is a **silent field** and fails review. Exemplars: `idleSleep` (derived by `idleSleepActive()` in `src/gui/core/ShellCore.cpp`, compared in `ShellRender.cpp` against the `drawnIdleSleep_` latch in `ShellInternal.h`); `midiInAtMs`/`midiOutAtMs` (`src/gui/core/UiState.h:126`, written only by `src/app/SurfaceHost.cpp:360,365`, both folded into the activity window in `src/gui/widgets/StatusRow.cpp:172-173` so `statusRow_.dirty(nowMs)` in `ShellRender.cpp` is the gate).
8. **End-to-End Reachable + Post-Merge Re-Audit (`SSOT-W3`):** (a) every new UI control must produce a **real backend effect** — control → `UiCommand`/`CommandBus` → `edit::Command` → `EngineSync` → `EngineBridge` → engine state — not just a visual state change; (b) every new handler (`UiRouter::addCommand()` id, `UiCommand` id, FSM hook) must have **`>= 1` real production caller**: `Arranger::afterSwitch()` sat declared at `src/engine/seq/Arranger.h:87` with no call site (BL-01) until `src/engine/Engine.cpp:1042` called it, while `track.exchange` ended with zero callers and was deleted (§5.3); (c) every wave is certified by a **post-merge multi-model re-audit** (OpenCode, D1..D7) whose verdict is written in the `ATLAS-SYNC` line — pre-merge review alone does not close a wave.

### 5.2.1 PR-B4A Touch Gesture & Preference Ownership (`#170`)

The unified `gui::touch` module (`src/gui/core/TouchGesture.h/.cpp`: `TouchPickup1D`, `TouchPickup2D`, `TouchScroll`, `TouchReorder`, `TouchOverlayState`, `buildTouchOverlay`) contains **no mutable global state** and **no `engine/` or `app/` includes** (`0` heap allocations, fixed `char[32]` overlay buffers); it obeys the `src/gui/` module DAG and the zero-per-frame-allocation rule. All transient gesture state is owned by **Owner 4 (App/Surface/GUI)**: `Shell` owns the single `touchOverlay_{}` published through `ScreenHost::setTouchOverlay()` / `clearTouchOverlay()` and drawn once in `ShellRender.cpp`, plus Sticky Pointer Capture (`TouchOwner::Frame/Strip/Body`) until `kUp`. Per-screen `TouchPickup*` / `TouchScroll` members are owned by their screen/widget instance only — no cross-screen gesture shadow state.

The persisted `SettingId::TouchPickupMode` (`touch.pickupMode`, `RELATIVE` default `0` | `CATCH` `1`) is a **machine preference** with a single writer path (`SettingsValues::setTouchPickupMode()` -> `MachinePrefsStore`, resolved by `SettingsValues::getTouchPickupMode()` / `Shell::touchPickupMode()`), satisfying `SSOT-W1`. `StatusRow::hitBreadcrumb()` / `hitDsp()` and `Toast::handle()` / `tick()` remain read-only consumers of `Navigator::path()` and `StatusRowModel` — no second navigation or notification owner is introduced (`SOR` / `COCM` / `SSOT-W3`).

### 5.3 Closed Decision — `track.exchange` retired (PR-H2)

**Decision: closed, do not reopen.** `track.exchange` was **intentionally disabled** and replaced by the **complete custom edit bar**: the HOME SHIFT overlay **COPY / PASTE / DUP / DEL / UNDO / REDO**, covering **both tracks and racks** (`src/gui/screens/home/HomeScreenRender.cpp`, `HomeScreenInput.cpp`). Track edits flow through the domain commands `track.copy` / `track.copyTo` / `track.copyToScenes` (`src/app/views/frame/FrameSceneManager.cpp`, issued from `HomeScreenInput.cpp`), undoable as `edit::Exchange` sub-tree swaps (`src/edit/Commands.h:219,309`).

The **residual dead gesture was removed in PR-H2 Pase 1** (`3d4a28cb`): `TrackGrid::swapSelection()` (`HomeScreen.cpp`) no longer arms a two-tap exchange — `sourceTrack_`/`sourceScene_` are inert, the "Tap the destination track" toast and the `host_->command({"track.exchange", ...})` call are gone, and selecting a TRACK SETTING tile only focuses that track for strip editing. `src/gui/core/ScreenHost.h:60` now documents `track.copy` as the `UiCommand` exemplar. Result: **one edit path, one writer set, zero dead gesture** (`SSOT-W1` + `SSOT-W3` satisfied).

### 5.4 Mandatory Pre-PR SSOT Checklist

Every PR touching state must include this checklist in its description, all boxes checked:

- [ ] Owner identified for every mutated field (Section 2 table)
- [ ] No direct cross-owner field writes; all cross-owner traffic via listed channel
- [ ] Atomic publication verified for any audio-thread-read state (APR)
- [ ] New/changed counters exported to UiFeed or SystemSnapshot (TPR)
- [ ] Idle-sleep changes go through the single Engine RT FSM (ISS)
- [ ] One writer proven for every `ControlId::*` / `SettingsValues` key / `addCommand()` id; zero duplicated `last*` shadows (`SSOT-W1`)
- [ ] Every new `UiFeed`/`UiState` field consumed by the GUI has an explicit comparison in `Shell::dirty()` or `<Screen>::dirty()` (`SSOT-W2`)
- [ ] Every new control reaches the backend and every new handler has `>= 1` production caller; post-merge multi-model re-audit verdict recorded in ATLAS-SYNC (`SSOT-W3`)
- [ ] `check-deps.py` = 0, `rt-lint.py` = 0, `lint-specifics.py` = 0
- [ ] `npm test` (`tests/sp16-atlas-mcp.test.js` + `tests/unified-atlas-and-hal.test.js`) = 100% pass
- [ ] ATLAS-SYNC line included in closing report

> **Practical companion:** step-by-step recipes for satisfying all eight rules (with campaign-verified `file:line` exemplars, plus the `SSOT-W1..W3` probes in §3 of the guide) are codified in [`../DEVELOPER-SSOT-GUIDE.md`](../DEVELOPER-SSOT-GUIDE.md).

---

## 6. SSOT Wiring Roadmap — Planned and Executed

The original roadmap planned six sequential PRs, each closing a cluster of SSOT gaps and passing the Pre-PR SSOT Checklist (Section 5) plus the ATLAS-SYNC gate (AGENTS.md §5.3).

| PR | Name | Closes | Scope |
| :--- | :--- | :--- | :--- |
| **PR-SSOT-AUDIO** | Audio path SSOT | SSOT-02, SSOT-06, SSOT-07, SSOT-10, P1-08, P1-09 | `Engine.cpp` onDemandBytes, Mixer xyFxAwake + setBusSleeping timing, idle-sleep FSM consolidation, MasterLimiter default policy, CodecMap TDM packing, CodecGroup stats |
| **PR-SSOT-POOLS** | Pool & counter SSOT | SSOT-01, SSOT-03, SSOT-04, SSOT-05, P1-01, P1-02, P1-11 | DevicePool/EngineBridge/CLAP slot telemetry export, Instance refreshParams quiesce, PluginEffect installInto atomicity, GlobalVoicePool counter export (64-lane), SecondaryBridge collectRetired callers, non-atomic races |
| **PR-SSOT-SLEEP-RT** | RT sleep single FSM | SSOT-06, SSOT-07, P1-13, P1-14 | Consolidate idle-sleep into single Engine RT FSM; remove duplicate timers; UiSync badge single owner; FxProcessor refreshIdle ownership |
| **PR-SSOT-PREVIEW** | Preview path SSOT | SSOT-09, P1-05 | PreviewVoice re-trigger fix, BrowseScreen initial PreviewGain/setEnabled, phonesAux sleep hold, PreviewService queue-drop telemetry, UiFeed bpm/syncBpm reconciliation |
| **PR-SSOT-RACK** | Rack focus & SOLO SSOT | SSOT-08, P1-03, P1-04, P1-07, P1-10, P1-12 | Reconcile Engine focusedRack_ vs UiState; setFocusedRack propagation to outputs_/slots_/slicePads_; boot default alignment; MUTE/SOLO scene-0 hardcode removal; Arranger afterSwitch call; patternVersion bump; remove static process-globals and dual writers |
| **PR-UX-MIXER-NAV** | Mixer navigation UX | (UX layer over SSOT-07/SSOT-10) | MixerScreen VU/meter, Send B meter exposure, master limiter toggle UX, idle-sleep status surface |

### 6.1 Executed Closure (PR #117–#122, HEAD `ee33cb0a`) — ALL P0 GAPS CLOSED

The executed campaign redistributed the planned clusters across six merged PRs (plus the W1..W9 convergence hardening pass) and closed every P0 gap. Each row's evidence is cited per-entry in Section 4.

| Merged PR | Commit | Name | Closed | Verified Highlights |
| :--- | :--- | :--- | :--- | :--- |
| **PR #117** | `5c6dca44` | `PR-SSOT-AUDIO` | **SSOT-10** (+P1-09) | `CodecMap.cpp` 32-bit hi/lo TDM packing + NEON parity; `PhonesOutput` 64-frame `S24_LE` ring; `softClipDacUnit` C1 transparent DAC shaper (`>0.95f` DAC → `tanh` asymptote `0.999f`, NaN → `0`); `CodecGroup` `-mainGain`/`-phonesGain` + `auxDrops`/`captureGaps` → `Audio.h`/`Telemetry.h`/`Bootstrap.cpp` |
| **PR #118** | `a6e58fbb` | `PR-SSOT-POOLS` | **SSOT-01, SSOT-02, SSOT-05** (+P1-01, P1-02, P1-11; Send B meter half of SSOT-07) | `AmpEnvelopeBank.h` `MovableAtomicU64` + `GlobalVoicePool::envelopes().droppedEvents()`; `Bootstrap.cpp`/`Telemetry.h` `device_pool_*`, `bridge_*_dropped`, `voice_dropped_events`, `stretch_lane_fallbacks`; `DevicePool::residentBytes()` + `FxSlotBank::onDemandBytes()` + `xyFx_.onDemandBytes()` in `Engine::governorInput`; `Mixer.h/cpp` `kMeterSendB` + `UiSync.cpp` `sendBPeak`; `DeviceManager.cpp::poll()` draining `SecondaryBridge::collectRetired()` |
| **PR #119** | `afca7dd8` | `PR-SSOT-SLEEP-RT` | **SSOT-03, SSOT-04, SSOT-06, SSOT-07** (+P1-13) | `Mixer::Hooks::xyFxAwake` from `!xyFx_.sleeping() || xyFx_.running() || xyFx_.engaged()`; `OutputRouterStage` unified onto `HeadphoneRouter::sleeping()` (duplicate `phonesIdleBlocks_` removed); `HostedEffect::pendingWake()` waking `tailSleeping_` CLAP slots in `FxProcessor`; lock-free immutable `ParamSnapshot` (`std::make_unique<std::atomic<double>[]>`) in `clap/Instance`; atomic `bus_`/`busSlot_` & `busSceneMask_` ordering in `PluginEffect`; atomic counters in `ForkJoin` and `Log` |
| **PR #120** | `22fd5fd7` | `PR-SSOT-PREVIEW` | **SSOT-09** | `PreviewVoice` one-shot re-trigger (`installed_ = nullptr` in `render()`) + `forcedSteals_ = 0` in `prepare()`; `Browse.cpp` `syncPreviewState()` in `open()` and `resume()`; `PreviewService` bounded retry (`kMaxPublishRetries = 4`) + `playing_ = file` before `clearPendingPlay()` |
| **PR #121** | `3ac61d38` | `PR-SSOT-RACK` | **SSOT-08** (+P1-04, P1-08, P1-12) | `ShellPort::isGlobalRackView()`; `LampModel`/`PadModes` Global Rack `(pad,pad)` diagonal & focused `lampScene = edit` MUTE/SOLO parity; `SurfaceHost` single-owner `sequenceFollow`/`developerMode`/`dark`; `HomeScreen` `globalSceneCursor_` synced to `previewRack`; `Shell` fallback clearing `previewRack = -1`; `Engine::setFocusedRack()` parity (`outputs_`, `slots_`, `slicePads_`); `ScenePatternSwitcher` `patternVersion_` bump; `FrameOps::afsOf` global-AFS alignment |
| **PR #122** | `ee33cb0a` | `PR-SSOT-LOOP-1` (W1..W9 Convergence) | Convergence hardening (no P0 left to close — locks the invariants) | `PadModes.cpp` all 8 bare `focusedScene() < 0` sites unified onto `isGlobalRackView(shell_)`; `SurfaceHost.cpp` `mixerLayer` delegated to `mixer.toggleLayer`; `EffectsSpectrum.cpp` stale `matrixRack` shadow removed (reads `UiState::deviceMatrixRack` directly); `Browse.cpp` `bus.generation()` guard on async load completions; `Document.cpp` `APP_LOG_WARN` on periodic autosave failure; `Bootstrap.cpp` refuses USB mass storage if `document->save()` fails |

**Exit criteria outcome:** `SSOT-01..SSOT-10` all **CLOSED** at `ee33cb0a` (P0 = 0, confirmed by the Section 7 re-audit); the remaining P1 residuals are non-blocking hygiene (Section 4 table); **`PR-UX-MIXER-NAV` is deferred** as a UX-layer follow-up over the already-closed SSOT-07/SSOT-10 state machines (Section 7.2, W9).

---

## 7. Post-Campaign ECO-Go Exploratory Re-Audit (W1..W9)

### 7.1 Method & Result

After the six campaign PRs merged (HEAD `ee33cb0a`), an **exploratory re-audit** re-walked all **9 audit partitions (W1..W9)** of Section 3 against live code — re-verifying every closure citation in Section 4 and hunting for state-machine regressions or new shadow states introduced by the campaign itself.

**Result: `0` P0 SSOT gaps remaining across all 9 partitions — ECO-Go.** Every `Status: CLOSED` citation in Section 4 was re-confirmed at `ee33cb0a`. The sweep surfaced no new owner violations, no dual writers, and no un-quiesced audio-thread state. The findings it did surface are **lateral bugs** — defects that never cross an owner boundary and therefore were never P0 SSOT gaps — recorded below as the engineering backlog, plus one deliberately deferred UX item.

### 7.2 Backlog of Discovered Lateral Bugs

| ID | Partition | Location(s) | Finding |
| :--- | :--- | :--- | :--- |
| **BL-01** | W4 | `src/engine/seq/Arranger.h:87` · `src/engine/Engine.cpp:1042` · `tests/unit/domain/test_render.cpp:434` | **CLOSED — PR-B1 (`#126`).** `Arranger::afterSwitch()` (pass-start/tempo adoption) is now called from `src/engine/Engine.cpp:1042` — `arranger_.afterSwitch(ctx_, b.timing, transport_, tempoBefore)`, immediately after `ScenePatternSwitcher::process` — so cued-row tempo/pass-start adoption is live; the strict scene-15 onset assertion in `test_render.cpp:434` remains the timing probe. Kept in this table as the canonical `SSOT-W3` production-caller exemplar |
| **BL-02** | W3 | `src/plugin/scan/Scanner.cpp:268` | **CLOSED — PR #127/#128.** Probe log FIFO pruning extended to `.log` artifacts; bounded retention verified. |
| **BL-03** | W3 | `src/plugin/clap/Events.cpp:233-236` | **CLOSED — PR #127/#128.** NoteOff velocity clamped to `1..127` and CLAP dialect scaling normalized. |
| **BL-04** | W3 | `src/audio/DeviceManager.cpp:14,300-306` | **CLOSED — PR #127/#128.** Teardown path drains retired routes with two-period grace. |
| **BL-05** | W5 | `src/model/Project.h:26` · `src/services/store/Bundle.cpp:576-577` · `src/services/interop/sp16/Importer.cpp:918-929` / `Exporter.cpp:697` | **CLOSED — PR #126.** Swing unit semantics reconciled across model/migration/interop. |
| **BL-06** | W5 | `src/services/store/ModelCodec.h:366` (`sanitizeProject`) · `src/edit/Commands.cpp:161` | **CLOSED — PR #162.** `afs.sendMode` normalized against project AFS ownership in `sanitizeProject`. |
| **BL-07** | W6 | `src/engine/transport/Transport.h:83` · `src/engine/midi_rt/MidiStage.cpp:160-163` | **CLOSED — PR #126.** Nudge rate double-count resolved. |
| **BL-08** | W7 | `src/app/views/track/Browse.cpp:361` · `src/gui/popups/TrackScreenPopups.cpp:434` (`browse.setting`) | **CLOSED — PR-BL08 (`#125`).** `browse.*` persistence is unified on `SettingsValues` and the `BrowsePart` split cache is eliminated (`src/app/views/track/Browse.cpp`), so the Browse part and the BrowseScreen popup can no longer desync — the `SSOT-W1` one-writer exemplar for settings keys |
| **BL-09** | W8 | `src/gui/screens/mixer/MixerScreen.cpp:466,500` | **CLOSED — PR #140/#161.** Popup request lambdas no longer capture dangling `[this]`. |
| **BL-10** | W8 | `src/gui/widgets/LfoGraph.cpp:93` | **CLOSED — PR #140/#161.** `LfoGraph` reads transport tempo from UiFeed each frame. |
| **BL-11** | W9 | `src/surface/InputRouter.cpp:396-460` · `src/surface/InputRouter.h:116,120` | **CLOSED — PR #140/#161.** Watchdog added for `sceneHeld_`/`patternHeld_` on lost key-release. |
| *(deferred)* | W9 | — | **`PR-UX-MIXER-NAV` deferred UX** (not a bug): MixerScreen VU/`Send B` exposure, master-limiter toggle, and idle-sleep status surface remain a UX-layer follow-up over the already-closed SSOT-07/SSOT-10 state machines |

None of the backlog items above is a P0 SSOT violation: each stays inside a single owner's boundary or is a robustness/UX defect. They are scheduled engineering work, ordered by partition owner (W3 `plugin`/`audio`, W4 `engine/seq`, W5 `model`/`services`, W6 `engine/{transport,midi_rt}`, W7 `app`/`gui`, W8 `gui`, W9 `surface`).

---

## 8. ADR-TWL-09 Authority Organigram Contract (PR #167, B3B)

This section records the PR-B3B authority/routing contract sealed by [`ADR-TWL-09`](../00-inception/ADR-TWL-09-authority-organigram.md). It is normative for engine, model, UI, and QA.

### 8.1 Canonical Hierarchy

`Master > Global Buses (Send A, Send B, AFS) > Racks (1..16) > Tracks (1..16 per Rack) > Devices (3/3/2/2/3) > Modulators`.

Ownership/routing decisions must follow this hierarchy; UI selectors are projections of model/engine state (no shadow ownership).

### 8.2 BOMB #1 — Rack Mute/Solo Gate

Rack Mute/Solo gates child Track contribution to `rackBus`, Track Send A/B taps, Track Direct Out, and Sidechain PostFader taps. It explicitly preserves **Sidechain PreFader Ghost Key** subscription and the real **Zero-Cost Gate** when settled closed with no ghost key or FX tails.

### 8.3 BOMB #2 — Direct Out Exclusivity & Output Assignment

Track Direct Out (`OUT 3/4`, `5/6`, `7/8`) is strictly exclusive vs parent `rackBus` (no double-output to `MAIN + OUT 3/4`) and operates across all 16 active racks via zero-alloc `BlockBuffers::rackTrack`/`rackStripOut` independent of UI screen focus. Send A/B gain dedicated 8CH analog output assignment via project-scope `project.sendAOutput` / `project.sendBOutput`; USB UAC2 6.12 remains DEV STAGE on Linux 3.0.101.

### 8.4 Sends Pre/Post-Fader

Track (`send.preFader` / `send.preFaderB`) and RackBus (`rack.sendAPreFader` / `rack.sendBPreFader`) select pre-fader (post-FX/pre-fader, still gated by Rack Mute) vs post-fader (default).

### 8.5 Prophet-6 AFS Two-Layer Single Owner

Strict single-owner invariant across `MASTER`, `RACK 01..16`, and `RACK XX -> TRACK 01..16`. `ModelCodec` clamps/deserializes to valid two-layer targets; `AfsProcessorScreen` exposes the direct two-layer selector.

### 8.6 MIDI Channel Map IN/OUT Two-Layer

BY RACK (`16 Racks -> CH 1..16`) and BY TRACK (Rack selector `R01..R16` -> Tracks `1..16`) with backward-compatible `channels[16]` mirror and integrated RESET.

---

## ATLAS-SYNC

- Layer 1 (hardware truth): unaffected (this chapter documents software SSOT only).
- Layer 2 (HAL): unaffected.
- Layer 3B (livesp16): `docs/atlas/` updated — this file (SSOT-01..SSOT-10 closure evidence, executed roadmap §6.1, post-campaign W1..W9 re-audit §7), `INDEX.md` (05 row + `DEVELOPER-SSOT-GUIDE.md` link), `livesp16-atlas-index.json` (docs entry + `ssot_state_machines` closure metadata), `docs/DEVELOPER-SSOT-GUIDE.md` (new), `CHANGELOG.md` (`#117`–`#122` + guide entries).
- Wiring revision (D1..D7): §5.1/§5.2 (`SSOT-W1..W3`), §5.3 (`track.exchange` retired — PR-H2 `3d4a28cb`/`f8eef801`), §5.4 checklist; §4 P1-03 and §7.2 BL-01/BL-08 marked **CLOSED** (PR-B1 `#126` `Engine.cpp:1042`; PR-BL08 `#125`); `docs/DEVELOPER-SSOT-GUIDE.md` §3 mirrors the same three invariants.
- Corpus freshness: unchanged by this revision (docs-only closure; no `src/` or `tests/` edits). The orchestrator's corpus rebuild re-verifies `FRESH` at merge.
- Verification: `npm test` (`tests/sp16-atlas-mcp.test.js` + `tests/unified-atlas-and-hal.test.js`) = 100% pass and `livesp16-atlas-index.json` validated via `node` parse at closure.
- **ATLAS-SYNC: PASS (docs-only closure revision @ `ee33cb0a`; wiring-invariants revision @ `f8eef801`).**