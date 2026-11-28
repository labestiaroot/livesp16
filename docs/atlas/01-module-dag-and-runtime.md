---
id: livesp16-atlas-01-dag-runtime
title: "LiveSP16 Atlas 01 — Module Dependency DAG, Real-Time Threading & Lock-Free Runtime"
version: "0.1.0"
parent: "./INDEX.md"
status: active
date: "2026-11-28"
clean_room_policy: "INV-FW-03"
---

# 01 — Module Dependency DAG & Real-Time Runtime

> **Parent Atlas:** [`INDEX.md`](./INDEX.md) · **Machine Index:** [`livesp16-atlas-index.json`](./livesp16-atlas-index.json) · **Next:** [`02-audio-dsp-and-plugins.md`](./02-audio-dsp-and-plugins.md)

---

## 1. Seven-Layer Module Dependency DAG (`tools/check-deps.py`)

`projects/livesp16/src/` is the single include root for a strict **7-layer Directed Acyclic Graph (DAG)** enforced by `tools/check-deps.py` (`4,212` include edges checked, **`0` violations**). No layer outside `platform/` and `app/` may include `platform/**` (except `tests/` for contract fakes).

```mermaid
flowchart TB
    APP["app (Composition Root)\nApp.cpp · Document.cpp · M5Hosts.cpp · PluginAdapter.h · SystemTuning.cpp"]
    UI["ui (Screens, Widgets, Shell, Renderers)\n46 Screens · 14 Popups · GlesRenderer / SoftRasterizer"]
    PLAT["platform (imx6 / linux / host / common)\nAlsaOutput · Imx6Display · PanelLink · AnalogBoard · StripSource"]
    SRV["services (Non-RT Workers & I/O)\nPluginCoordinator · NativeCodec v5 · Sp16Import/Export · SampleLibrary · ProDjLinkService"]
    IO["io (Control Surface & MIDI Routing)\nControlSurface · PadCurve · MidiService · ControllerHub"]
    ENG["engine (REALTIME — 249 files, 45,535 LOC, rt-lint = 0)\nEngine · Mixer · AnalogFilterSlot · NestedRackEngine · Scatter · Looper · Sequencer128 · MidiEngine"]
    CORE["core (Pure C++20, Zero JUCE)\nModel · Params · Commands/Undo · SampleBuffer · PluginNode · SpscQueue · RetireQueue · Realtime"]

    APP --> UI
    APP --> PLAT
    APP --> SRV
    APP --> IO
    APP --> ENG
    APP --> CORE

    UI --> SRV
    UI --> IO
    UI --> ENG
    UI --> CORE

    PLAT --> IO
    PLAT --> ENG
    PLAT --> UI
    PLAT --> CORE

    SRV --> ENG
    SRV --> CORE

    IO --> ENG
    IO --> CORE

    ENG --> CORE
```

### Exact Allowed Include Matrix (`tools/check-deps.py`)

| Layer | Directory | Allowed Internal Targets | Explicit Prohibitions |
| :--- | :--- | :--- | :--- |
| **`core`** | `src/core/` | `core/**` only | **Zero JUCE** (`juce_*` banned); zero generated headers (`ProjectIdentity.h`, `BinaryData.h`, `ThemeTokens.h`). |
| **`engine`** | `src/engine/` | `engine/**`, `core/util/**`, `core/audio/**`, `core/model/enums/**`, `core/model/paths/**`, `core/params/ParamId.h` | **Never** `core/model/Project.h`, `services/`, `io/`, `ui/`, `platform/`, `juce_gui_*`, or generated headers. Compiled with `APP_REALTIME_TU` (`rt-lint.py = 0`). |
| **`services`** | `src/services/` | `services/**`, `core/**`, `engine/EngineApi.h` | Never `ui/`, `platform/`, or internal `engine/` headers. |
| **`io`** | `src/io/` | `io/**`, `core/**`, `engine/EngineApi.h` | Never `juce_gui_*`, `ui/`, or `platform/`. |
| **`ui`** | `src/ui/` | `ui/**`, `services/**`, `core/**`, `io/controllers/**`, `engine/EngineApi.h`, and data-only FX metadata (`EffectDescriptor.h`, `EffectRegistry.h`, `EffectRegistryOrder.h`, `FxSlotState.h`) | Never `platform/**` or internal `engine/` DSP headers. |
| **`platform`** | `src/platform/` | `platform/**`, `io/**`, `core/**`, `engine/EngineApi.h`, `ui/render/{Renderer,RendererEnv,DrawList}.h` | Never `ui/screens/`, `ui/shell/`, or `services/`. |
| **`app`** | `src/app/` | `app/**`, `core/**`, `services/**`, `io/**`, `ui/**`, `platform/Platform.h`, `engine/EngineApi.h` | Must access `platform/` **only** via `platform/Platform.h` and `engine/` **only** via `engine/EngineApi.h`. |

---

## 2. Real-Time Threading, Priorities & i.MX6Q SMP Core Map

All long-lived threads call `core::threads::apply(Role, name)` (`src/core/util/ThreadRole.h`) once at thread entry (allocation-free, best-effort `SCHED_FIFO` or `nice`, pthread name truncated to `<= 15` chars). Platform defaults come from `Imx6Platform::tuning()` (`src/platform/imx6/Imx6Platform.cpp:228-232`) and can be overridden via `thread_map` in `livesp16.conf`.

| Role Enum (`core::threads::Role`) | Map Token | Default Policy & Priority | i.MX6Q Default Core (`Imx6Platform::tuning`) | Thread Responsibility |
| :--- | :--- | :--- | :---: | :--- |
| `Role::Clock` | `clock` | **`SCHED_FIFO 80`** | **Core 2** | Deadline-precise MIDI clock sender (`ClockOut`). |
| `Role::MidiIn` | `midi_in` | **`SCHED_FIFO 75`** | **Core 2** | Raw MIDI input readers (`AlsaRawMidi` — parse, timestamp, enqueue to `MidiHub`). |
| `Role::Panel` | `panel` | **`SCHED_FIFO 72`** | **Core 2** | `/dev/subucom_spi0.1` SPI panel link (`PanelLink` — pad hits push directly to `TriggerSink` `UI-118`, TX lamps at `<= 4 Hz` + on-change). |
| `Role::Audio` | `audio` | **`SCHED_FIFO 70`** | **Core 1** | Dedicated audio engine thread (`AlsaOutput` / `AudioProcessor::process`, beside audio DMA IRQ on Core 1; `64`-frame fixed engine block). |
| `Role::MidiOut` | `midi_out` | **`SCHED_FIFO 65`** | **Core 2** | Sample-anchored MIDI output sender (`MidiSender` draining `MidiHub` out SPSC). |
| `Role::Strip` | `strip` | **`SCHED_FIFO 60`** | **Core 2** | `/dev/cdc_spi2.0` capacitive touch strip reader (`StripSource`, `AD7147`). |
| `Role::Recorder` | `recorder` | **`SCHED_FIFO 40`** | **Core 3** | Streaming disk recorder (`Recorder` / `WavWriter` / `FileAudioDevice` writer). |
| `Role::Ui` | `ui` | **`SCHED_OTHER nice 0`** | **Core 0** | Message/UI thread (`60 FPS` display, command bus, GLES2/Vivante `-fb` & non-RT `ProDjLinkService` on Core 0). |
| `Role::Worker` | `worker` | **`SCHED_OTHER nice 10`** | **Cores 0 + 3** | Sample library scanner/decoder (`dr_flac`/WAV/AIFF), `OfflineEngine` render, edit workers, and `LV2_Worker` off-thread jobs. |

### OS & Numeric Hardening (`src/app/SystemTuning.cpp` & `src/core/util/Realtime.h/.cpp`)

1. **RAM Code Locking (`app::tuning::lockCode()`, `mem_lock=1`):** Walks `/proc/self/maps` and calls `mlock()` on executable and self-binary readable mappings so USB-hosted code never page-faults on the audio thread (`SwapTotal = 0 kB` on target hardware).
2. **CPU Frequency Governor (`setGovernor("performance")`):** Forces `performance` governor across online Cortex-A9 CPUs at startup and restores previous governors on exit.
3. **Kernel RT Throttle (`setRtRuntime("950000")`):** Restores `/proc/sys/kernel/sched_rt_runtime_us` from stock `-1` to `950000` (`5%` guaranteed slice per core for normal threads so a busy RT thread cannot deadlock the UI or OS).
4. **ARMv7 Denormal & NaN Hardening (`RED-08`):** `core::rt::enableFlushToZero()` sets **`FPSCR.FZ` (`1u << 24`) | `FPSCR.DN` (`1u << 25`)** (matching stock `0x63000010`) per thread on `Role::Audio` and `OfflineEngine` workers. Third-party `PluginAudioNode::process()` / `processEffect()` calls are wrapped in **`core::rt::ScopedVfpFtzGuard`** RAII so rogue `.clap`/`.lv2` binaries cannot clear `FZ|DN`.
5. **Debug RT Allocator Trap (`APP_RT_CHECKS`):** `ScopedRealtimeThread` marks the audio callback; global `operator new`/`delete` hooks in `Realtime.cpp` abort immediately on any heap allocation during unit/debug runs (`ScopedAllowAllocation` is the only explicit test escape hatch).

---

## 3. Lock-Free `RealtimeBridge`, `SwapTable` & `ObjectSwap` Protocol

All cross-thread communication between the message/UI/worker threads and the `Role::Audio` thread flows through `engine::bridge::RealtimeBridge` (`src/engine/bridge/RealtimeBridge.h`) and `engine::bridge::SwapTable` (`src/engine/bridge/SwapTable.h`).

```mermaid
sequenceDiagram
    participant UI as "UI / Services (Message Thread)"
    participant RB as "RealtimeBridge (SPSC 4096 + RetireQueue 1024)"
    participant RT as "Engine::process (Audio Thread, 64f block)"
    participant ST as "SwapTable (19 SwapSlot::Kinds)"

    UI->>RB: post(ObjectSwap{slot, ptr}) [validates SwapTable::valid()]
    Note over UI,RB: Returns false -> ownership stays with UI
    RT->>RB: pop(EngineMessage) at block step 1
    RT->>ST: oldPtr = exchange(slot, newPtr)
    RT->>RB: retire(oldPtr, slot.kind, blockIndex)
    RT->>RB: setBlocksRendered(blockIndex)
    RT-->>UI: Publish TripleBuffer (PlayheadFeed, MeterFeed, FxMeterFeed) + SPSC EngineEvent
    UI->>RB: retirePending() -> destroys oldPtr once age >= 2 blocks
```

### Channel Capacities & Message Types (`src/engine/EngineApi.h`)

| Channel | Direction | Primitive & Capacity | Payload / Contract |
| :--- | :--- | :--- | :--- |
| **`RealtimeBridge::queue_`** | UI/Msg -> Audio | `core::SpscQueue<EngineMessage, 4096>` | Trivially copyable `std::variant<ParamChange, TransportCmd, ObjectSwap, TriggerNow>`. |
| **`TriggerQueue`** | Panel/MIDI -> Audio | `core::MpscQueue<TriggerNow, 256>` | Multi-producer lock-free pad & MIDI hot triggers (`track`, `velocity`, `note`, `pad`). |
| **`RealtimeBridge::retire_`** | Audio -> UI/Msg | `core::RetireQueue<1024>` | Deferred destruction on message thread after `>= 2` rendered blocks; `drainAll()` frees all objects on clean stop. |
| **`EngineFeeds`** | Audio -> UI/Msg | Triple Buffers + SPSC `EngineEvent` | `PlayheadFeed` (includes `inputBpm`, `rackActiveVoices`, `rackActiveCellMask`), `MeterFeed` (includes `afsOverLevel` >= `+5.1 dBFS`), `FxMeterFeed`, and lossless `EngineEvent` (`RecordedHit`, `ErasedStep`, `SwitchDone`, `LiveSampleMark`, `Overload`). |

### Complete `SwapSlot::Kind` Registry (`19` Kinds in `EngineApi.h:71-92`)

1. `TrackSample` (16 scenes × 16 tracks)
2. `Preview`
3. `Pattern` (16 scenes × 16 patterns)
4. `SceneConfig`
5. `ProjectConfig`
6. `LiveTake`
7. `SliceMap`
8. `RackCellSample` (**64 cells/scene** in `SwapTable::rackSlots_`)
9. `RackCellConfig` (**64 cells/scene** in `SwapTable::rackSlots_`)
10. `LooperBuffer` (pre-allocated `<= 64 MiB` buffer for `LiveLooperEngine`)
11. `TrackPlugin` (`core::audio::PluginAudioNode` ref-counted swap)
12. `InsertPlugin1` (track FX slot 1 plugin)
13. `InsertPlugin2` (track FX slot 2 plugin)
14. `BusPlugin` (Send / Master bus plugin, index `0..1`, `kPluginFxSlots = 34`)
15. `MidiFxPlugin1` (per-track MIDI FX slot 0)
16. `MidiFxPlugin2` (per-track MIDI FX slot 1)
17. `MidiFxPlugin3` (per-track MIDI FX slot 2)
18. `SidechainRoute` (**64 slots/scene** in `SwapTable::rackSlots_` covering tracks `0..15` + FX slots `16..49`)
19. `TrackSwapBatch` (atomic multi-swap + `ParamChange`/`ObjectSwap` edits with guaranteed rollback destruction if uninstalled)

---

## 4. `MidiEngine` O(popcount) Bitmask Hot-Path (`src/engine/midi/MidiEngine.h/.cpp`)

`engine::midi::MidiEngine` runs directly inside `Engine::process()` (block steps 2 & 7) with a strict budget of `<= 3k` cycles typical (`<= 8k` worst case, `bench_midi`). To avoid scanning all 16 tracks per incoming MIDI byte, `MidiEngine` maintains six 16-bit track masks updated incrementally on parameter/mode changes and iterated via C++20 `std::countr_zero(m)` + Kernighan bit-clearing (`m &= m - 1`):

| Bitmask Member | Width | Maintained Invariant | Hot-Path Usage |
| :--- | :---: | :--- | :--- |
| **`rxChannelMask_[16]`** | `16 × uint16_t` | Bit `t` set iff track `t` receives on MIDI channel `ch` (`1..16`). | Instant O(popcount) dispatch for Note On (`24..72`), CC (`CcMap`), and Pitch Bend (`RibbonEngine::onPitchBend`). |
| **`heldMask_`** | `uint16_t` | Bit `t` set iff track `t` currently holds a live MIDI note (`heldNote_[t]`). | Fast Note Off release, `CC 123` All Notes Off, and track swap (`moveHeldTracks()`). |
| **`noteAudioMask_`** | `uint16_t` | Tracks accepting audio-triggering MIDI notes (`Sample`/`Plugin`/`NestedRack`). | Masked with `rxChannelMask_[ch]` on Note On (`MID-020..022`) to skip non-note tracks in 1 instruction. |
| **`ccAudioMask_`** | `uint16_t` | Tracks accepting fixed `CcMap` modulation (`Sample`/`Thru`). | Masked with `rxChannelMask_[ch]` on CC (`MID-030/031/035`). |
| **`pluginMask_`** | `uint16_t` | Tracks currently in `TrackMode::Plugin` / `InProcessSynth`. | Routes polyphonic Note Off and preserved `semitones` directly to `PluginAudioNode` without single-note truncation. |
| **`midiMask_`** | `uint16_t` | Active outgoing MIDI / AS-1 tracks in the current scene. | Detects tracks leaving MIDI mode via `midiMask_ & ~newMask` to trigger the hanging-note guard (`MID-047`). |
