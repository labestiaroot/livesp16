---
id: livesp16-atlas-01-dag-runtime
title: "SP16:LIVE Atlas 01 — 19-Module Dependency DAG, Real-Time Threading & Lock-Free Runtime"
version: "1.0.0"
parent: "./INDEX.md"
status: active
date: "2026-12-25"
clean_room_policy: "INV-FW-03"
---

# 01 — Module Dependency DAG & Real-Time Runtime

> **Parent Atlas:** [`INDEX.md`](./INDEX.md) · **Machine Index:** [`livesp16-atlas-index.json`](./livesp16-atlas-index.json) · **Next:** [`02-audio-dsp-and-plugins.md`](./02-audio-dsp-and-plugins.md)

---

## 1. Nineteen-Module Dependency DAG ([`tools/lint/check-deps.py`](../../tools/lint/check-deps.py))

`src/` enforces a strict **19-module Directed Acyclic Graph (DAG)** (plus the `src/viewmodel/` pure projection layer) checked on every `#include "..."` by [`tools/lint/check-deps.py`](../../tools/lint/check-deps.py) (adding `src/presets/` for unified CLAP/FX preset persistence alongside the `18` baseline modules), paired with [`tools/lint/lint-specifics.py`](../../tools/lint/lint-specifics.py) (blocking OS headers/macros outside `base/os/<os>/` and `platform/<target>/`, raw `16`/`6` counts outside `base/Limits.h` and `hal/Controls.h`, and bit-packed scopes).

```mermaid
flowchart TB
    APP["app\nComposition Root: Bootstrap · Loop · Hosts · Views"]
    GUI["gui\n46 Active Screens (53 Records / 45 IDs + utility) · 66 Popups (42 AST) · Shell · GlesRenderer / SoftRasterizer"]
    SURF["surface\nInputRouter · PadModes · StepKeys · LampRules"]
    DOM["domain\nPerformer · EngineSync · PadTriggers · Recorder · FxPresets · PowerPolicy"]
    PLAT["platform/*\nimx6 · linux · headless · shared · shared/linux"]
    SRV["services\nBundle (.sixteen) · AtomicWriter (FAT/EROFS) · Sp16Import/Export · Decoder"]
    PLUG["plugin\nCLAP Host (sp16plugins SPEC 0.2) · InstanceProcess · PluginTracks · Scanner"]
    PRES["presets\nPresetFiles (Presets/Plugins & Presets/FX)"]
    AUDIO["audio\nDeviceManager · RoutingMatrix · SecondaryBridge · MasterRateConverter"]
    MIDI["midi\nPortManager · Merge · Writer · DinBudget"]
    SYNC["sync\nProDjLinkListener · ProDjLinkFollower"]
    EDIT["edit\nCommandBus · UndoStack · ChangeSet"]
    ENG["engine (RT)\nEngine · Mixer · AnalogFilterSlot · Sequencer · LiveSampler · ForkJoin"]
    FX["fx (RT)\nFxSlotBank · 24 Built-in Effects + Plugin FX · EffectRegistry"]
    DSP["dsp (RT)\nSampleBuffer · Asrc · Filters · Stretchers · Kernels"]
    PARAMS["params\ncatalogue.def (112 params)"]
    MODEL["model\nProject · Scene · Pattern · Track · fields.def"]
    HAL["hal\nAudio · Display · Gles2 · Input · Midi · System"]
    BASE["base + base/os\nRT Queues · ThreadMap · OS Boundary · FPSCR.FZ|DN"]

    APP --> GUI
    APP --> SURF
    APP --> DOM
    APP --> PLAT
    APP --> SRV
    APP --> PLUG
    APP --> PRES
    APP --> AUDIO
    APP --> MIDI
    APP --> SYNC
    APP --> ENG

    GUI --> HAL
    GUI --> PARAMS
    GUI --> BASE

    SURF --> DOM
    SURF --> HAL
    SURF --> BASE

    DOM --> SRV
    DOM --> PLUG
    DOM --> PRES
    DOM --> SYNC
    DOM --> MIDI
    DOM --> AUDIO
    DOM --> EDIT
    DOM --> ENG

    PLAT --> HAL
    PLAT --> BASE

    SRV --> EDIT
    SRV --> PARAMS
    SRV --> MODEL
    SRV --> DSP
    SRV --> HAL

    PLUG --> ENG
    PLUG --> PRES
    AUDIO --> ENG
    AUDIO --> DSP
    MIDI --> ENG
    SYNC --> ENG

    EDIT --> PARAMS
    EDIT --> MODEL
    ENG --> FX
    ENG --> DSP
    ENG --> MODEL
    ENG --> PARAMS
    FX --> DSP
    FX --> PARAMS
    PARAMS --> MODEL

    PRES --> BASE
    DSP --> BASE
    MODEL --> BASE
    HAL --> BASE
```

### Exact Module Inventory, Corpus Baseline & [`check-deps.py`](../../tools/lint/check-deps.py) Allow-List

> **Corpus Baseline Note (`ec6bed2feee5`):** All numeric counts below match `dist/livesp16-atlas/index/livesp16-manifest.json` (`1,139` src files [`528 .cpp` + `611 .h`] + `618` test files = `465,787` LOC, `11,515` functions, `1,902` classes, `15,714` callgraph edges, `0` DAG violations, `0` RT-lint findings). The `19` canonical modules account for `1,130` files while `src/viewmodel/` (activated in `PR-R2` `#136` and `PR-F1` `#145`) holds `9` C++ files (`1,130 + 9 = 1,139`), enforced by `check-deps.py` (`["base", "model", "params", "domain"]`).

| Module | `src/` Files | Indexed LOC | Functions | Classes | Allowed Includes (`check-deps.py` `RULES`) |
| :--- | :---: | :---: | :---: | :---: | :--- |
| **`base/os`** | *(part of `base`)* | — | — | — | `base/os`, `base/Compiler.h`, `base/Result.h` (strict OS boundary inside `base`) |
| **`base`** | `68` | `7,065` | `491` | `73` | `base` only (`rt/` queues, `threads/`, `simd/`, `Limits.h`, `Scope`) |
| **`hal`** | `11` | `1,119` | `68` | `62` | `base` (abstract hardware traits: `Audio.h`, `Board.h`, `Display.h`, `Gles2.h`, `Input.h`, `Midi.h`, `Platform.h`, `System.h`) |
| **`dsp`** | `49` | `8,892` | `541` | `83` | `base` (RT-safe kernels, ASRC, filters, stretchers, `SampleBuffer`) |
| **`presets`** | `2` | `885` | `41` | `5` | `base` (`PresetFiles`: unified `Presets/Plugins` & `Presets/FX` atomic store) |
| **`model`** | `19` | `2,904` | `133` | `96` | `base` (`Project`, `Scene`, `Pattern`, `Track`, `RibbonLaw`, `fields.def`, `Reflect.h`) |
| **`params`** | `7` | `1,242` | `55` | `14` | `base`, `model` (`catalogue.def` — `112` parameters; typed `Ids.h/.cpp` & `Formatters.h`) |
| **`fx`** | `90` | `19,077` | `940` | `125` | `base`, `dsp`, `params` (`EffectBase`, `FxSlotBank` descriptors, `24` built-in FX + `Plugin` FX wrapper) |
| **`engine`** | `171` | `42,961` | `2,300` | `303` | `base`, `dsp`, `fx`, `model`, `params` (hard real-time audio engine) |
| **`edit`** | `11` | `2,030` | `231` | `37` | `base`, `model`, `params` (`CommandBus`, `UndoStack`, `ChangeSet`) |
| **`audio`** | `15` | `2,774` | `142` | `32` | `base`, `hal`, `dsp`, `engine` (`DeviceManager`, `SecondaryBridge`, `MasterRateConverter`) |
| **`midi`** | `10` | `1,566` | `65` | `19` | `base`, `hal`, `engine` (`PortManager`, `Merge`, `Writer`, `DinBudget`) |
| **`sync`** | `4` | `655` | `45` | `8` | `base`, `hal`, `engine` (`ProDjLinkListener`, `ProDjLinkFollower`, `PdjlPackets`) |
| **`plugin`** | `43` | `8,551` | `469` | `56` | `base`, `hal`, `engine`, `presets` (external CLAP host `sp16plugins` SPEC 0.2, `InstanceProcess`, `PluginTracks`, `Scanner`) |
| **`services`** | `69` | `18,686` | `787` | `180` | `base`, `hal`, `model`, `params`, `edit`, `dsp` (`store/`, `interop/sp16/`, `library/`, `analysis/`) |
| **`domain`** | `43` | `10,061` | `628` | `64` | All `L0..L4` modules (`base`, `hal`, `dsp`, `presets`, `model`, `params`, `fx`, `engine`, `edit`, `audio`, `midi`, `sync`, `plugin`, `services`) |
| **`surface`** | `14` | `3,303` | `152` | `28` | `base`, `hal`, `domain` (`InputRouter`, `PadModes`, `StepKeys`, `LampModel`, `LampRules`) |
| **`viewmodel`** | `9` | `566` | `15` | `26` | `base`, `model`, `params`, `domain` (`TransportView`, `UiStateView`, `FeedsView`, `ArrangerView`, `MixerView`, `DeviceMatrixView`, `SceneManagerView`, `XyFxView`) |
| **`gui`** | `268` | `54,064` | `2,425` | `404` | `base`, `viewmodel`, `params`, `hal` (`46` active screens / `53` records, `66` runtime popups / `42` AST, `Shell`, `Navigator`, renderers) |
| **`platform/*`** | `131` | `17,666` | `1,027` | `160` | `platform/shared`: `base`, `hal` (never `platform/shared/linux`); `platform/shared/linux` & `platform/<p>`: `base`, `hal`, `platform/shared` |
| **`app`** | `105` | `23,789` | `960` | `127` | `L0..L4` + `domain`, `surface`, `viewmodel`, `gui`, `platform` (composition root) |

### Real-Time Lint Scope ([`tools/lint/rt-lint.py`](../../tools/lint/rt-lint.py))

`tools/lint/rt-lint.py` audits **`336` real-time files (`75,423` lines)** with **`0` findings** across:

- `src/engine/`, `src/dsp/`, `src/fx/`, `src/base/rt/`, `src/audio/bridge/`
- Audio-thread CLAP files: `src/plugin/clap/InstanceProcess.cpp`, `src/plugin/clap/Events.*`, `src/plugin/adapters/`

Banned in all RT-linted code (unless explicitly annotated `// rt-ok: <reason>` for message-thread setup methods): `new`/`delete`, `malloc`/`calloc`/`realloc`/`free`, `make_unique`/`make_shared`, container growth (`push_back`, `emplace_back`, `resize`, `insert`, `reserve`, `emplace`), `std::string`/`std::wstring`, `std::function`, mutexes/locks/condition variables, `printf`/streams, file I/O, and `throw`.

### OS-Boundary Hardened File Primitives ([`tools/lint/lint-specifics.py`](../../tools/lint/lint-specifics.py))

All direct POSIX system headers (`<fcntl.h>`, `<sys/stat.h>`, `<unistd.h>`) remain confined to `src/base/os/<os>/` and `src/platform/`. Hardened file-I/O primitives are centralized in [`src/base/os/File.h`](../../src/base/os/File.h) / [`src/base/os/linux/File.cpp`](../../src/base/os/linux/File.cpp) and consumed by `plugin::clap::StateFiles`, `plugin::scan::Scanner`, and `services::library::FileOps`:

- `base::os::writeFileAtomicallyExclusive()` — random `.tmp-<pid>-<8hex>` sibling created with `O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC` (`0644`), `EINTR`-safe write + `fsync`, atomic `rename`, and `syncDirectory`.
- `base::os::makePrivateTempDir()` — `mkdtemp` + `chmod(0700)` (`rmdir` cleanup on failure) for isolated probe session directories.
- `base::os::copyFileExclusiveCapped()` — non-followed regular-file read (`O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC` + `fstat64`/`S_ISREG`) capped at `maxBytes` into an exclusive `0600` destination + `fsync`.
- `base::os::copyRegularFileAtomically()` — regular non-symlink source check (`O_NONBLOCK` + `fstat64`/`S_ISREG`), exclusive `0600` random `.tmp-<pid>-<16hex>` sibling, `EINTR`-safe streaming copy + `fsync` + atomic `rename` + `syncDirectory` with optional `CopyStepObserver` (`"write"`, `"fsync"`, `"rename"`, `"fsync-dir"`).

---

## 2. Real-Time Threading, Priorities & i.MX6Q SMP Core Map

Every long-lived thread declares one of the **`18` `base::threads::Role` entries** (`src/base/threads/Role.h:12-39`) and applies scheduling/affinity at entry via `base::threads::spawn()` / `adopt()` (`src/base/threads/Spawn.h`, `ThreadMap.h`). Target defaults come from `base::threads::unitThreadMap()` (`src/base/threads/ThreadMap.cpp:152-175`) and can be tuned via `thread_map` in `livesp16.conf` (`fitToLimit()` preserves relative FIFO rank).

| `Role` Enum | Token | `unitThreadMap()` Policy | i.MX6Q Core(s) | Thread Responsibility |
| :--- | :--- | :--- | :---: | :--- |
| `Role::Watchdog` | `watchdog` | `SCHED_FIFO 90` | `0 \| 2 \| 3` | Userspace liveness/heartbeat monitor (`src/base/threads/Heartbeat.h`; never opens `/dev/watchdog`) |
| `Role::Clock` | `clock` | `SCHED_FIFO 85` | **Core 2** | Deadline-precise DIN/USB MIDI clock sender (`engine::midi_rt::ClockOut`) |
| `Role::Audio` | `audio` | `SCHED_FIFO 80` | **Core 1** | Master audio engine thread (`CodecGroup` Triple-SSI / `AudioCallback`, beside `sdma` IRQ on Core 1; `64`-frame engine block; `runsDsp = true`) |
| `Role::Dsp` | `dsp` | `SCHED_FIFO 79` | **Core 3** | Dual-core `ForkJoin` DSP helper (`EngineHost::startDspHelper` -> `engine::parallel::ForkJoin::workerLoop()`, renders tracks `9..16`; `runsDsp = true`) |
| `Role::MidiIn` | `midi_in` | `SCHED_FIFO 75` | **Core 2** | Raw MIDI input readers (`RawMidi` / `UnitMidi` — parse, timestamp, enqueue to `MidiHub`) |
| `Role::Panel` | `panel` | `SCHED_FIFO 72` | **Core 2** | `/dev/subucom_spi0.1` SPI panel link (`PanelLink` — direct pad triggers into `PadTriggers`, TX lamps) |
| `Role::MidiOut` | `midi_out` | `SCHED_FIFO 70` | **Core 2** | Sample-anchored MIDI output scheduler (`OutScheduler` draining `MidiHub`) |
| `Role::UsbAudio` | `usb_audio` | `SCHED_FIFO 68` | **Core 2** | Secondary USB audio device periods (`AlsaPcmDevice` -> `SecondaryBridge`; `runsDsp = true`) |
| `Role::Strip` | `strip` | `SCHED_FIFO 65` | **Core 2** | `/dev/cdc_spi2.0` capacitive touch strip reader (`CdcStrip`, `AD7147`) |
| `Role::Stream` | `stream` | `SCHED_FIFO 45` | **Core 3** | Streaming sample prefetch thread |
| `Role::Recorder` | `recorder` | `SCHED_FIFO 40` | **Core 3** | Live-sampling disk writer (`WavWriter` / `FileAudioDevice`) |
| `Role::Ui` | `ui` | `SCHED_OTHER nice -2` | **Core 0** | Main message loop (adopted via `base::threads::adopt(map, Role::Ui)` off Core 1), domain, `Navigator`/`Shell`, autosave, `StatusRow` `OFF / DSP / CPU / BOTH` 500 ms telemetry |
| `Role::Render` | `render` | `SCHED_OTHER nice -2` | **Core 0** | GLES2 VBO submit + present / `SoftRasterizer` |
| `Role::Worker` | `worker` | `SCHED_OTHER nice 10` | **Cores 0 \| 2** | Library scan, WAV/AIFF decode (`Decoder`), `.prj`/`.sixteen` store/interop, render-to-disk |
| `Role::DevMgr` | `devmgr` | `SCHED_OTHER nice 0` | **Core 2** | Secondary audio `audio::DeviceManager` hot-plug & watchdog lifecycle |
| `Role::Hotplug` | `hotplug` | `SCHED_OTHER nice 0` | **Core 2** | USB/storage/MIDI `Uevent` hot-plug listener |
| `Role::Pdjl` | `pdjl` | `SCHED_OTHER nice 0` | **Core 2** | Passive `pdjl::ProDjLinkListener` (`UDP 50000-50002`, non-RT) |
| `Role::BeatSync` | `beat_sync` | `SCHED_OTHER nice 0` | **Core 2** | `app::AudioBeatSync` input beat tracker |

### 2.1 Dual-Core `ForkJoin` DSP Worker (`Core 1` + `Core 3`)

- **Lifecycle (`src/app/EngineHost.cpp:59-97`, `src/app/Bootstrap.cpp:295-324, 636-637`):**
  - `Bootstrap.cpp` reads `dsp_threads` (default `"1"` when `base::os::coreCount() >= 2`, `"0"` on 1-core hosts) and spawns `Role::Dsp` (`Core 3`, `SCHED_FIFO 79`) via `EngineHost::startDspHelper(map)` unless `test_tone > 0` or `dsp_threads == "0"`.
  - If `spawn()` or `audio->start()` fails, `stopDspHelper()` safely tears down `ForkJoin` and falls back to single-threaded `TrackSlots` on `Core 1`.
  - **Lock-Free Futex Handoff (`src/engine/parallel/ForkJoin.h/.cpp`, `H-7`):** Partitions tracks `9..16` (`maskB`) to Core 3 while Core 1 renders tracks `1..8` (`maskA`), skipping the fork immediately when `maskB == 0` (`H-7`) and spinning up to `4096` `done_.load(std::memory_order_acquire)` loads before sleeping on `base::os::waitWhileEqual()` (`WaitWord`, zero heap allocations).
  - **Shutdown Order:** `Bootstrap.cpp` resets `audio` first, then calls `engine->stopDspHelper()` before destroying `extAudio`, `plugins`, `gui`, `midi`, and `engine`.

### 2.2 Non-RT Telemetry (`H-6`) & OS/Numeric Hardening (`ERR-12`, `RED-08`)

- **Non-RT `/proc/stat` & `tmpfs` Telemetry (`H-6`, `src/base/os/Cpu.h`, `src/base/os/linux/Cpu.cpp`):** `parseProcStat()`, `computeCoreLoads()`, and `readProcStat()` (`kMaxStatCores = 8`) compute overall and per-core utilization (`C0..C3`) strictly on non-RT threads (`StatusRow` `OFF / DSP / CPU / BOTH` selector and DevConsole `"cpu"`), writing `/tmp/livesp16/telemetry.json` (`1 Hz` in `tmpfs`) off the audio/FAT32 hot path and flushing to the stick only on clean exit.
- **RAM Locking (`ERR-12` Safe):** `Imx6Tuning::apply()` (`src/platform/imx6/system/Imx6Tuning.cpp:81-85`) and `CodecGroup::start()` (`src/platform/imx6/audio/CodecGroup.cpp:246`) call `base::os::lockCurrentMemory()` (`::mlockall(MCL_CURRENT)` / surgical `mlock` excluding `8 MiB` thread stacks; `0` swap on unit), avoiding `MCL_FUTURE` before Vivante `galcore` initialization (`BUG_ON` in `remap_pfn_range()`).
- **IRQ Pinning (`IrqPlan.cpp`):** `Imx6Tuning::apply()` moves `sdma` IRQs to Core 1, `spi_imx`/`ehci`/`UART2` IRQs to Core 2, and leaves Core 3 (`Dsp`) at `0` IRQs.
- **VFPv3 Denormal & NaN Hardening (`RED-08`):** `base::threads::runsDsp(Role)` covers `Role::Audio`, `Role::Dsp`, and `Role::UsbAudio`. Target RT/DSP threads and external CLAP plugin boundaries enforce **`FPSCR.FZ | FPSCR.DN`** (`(1u << 24) | (1u << 25)`, matching stock `0x63000010` and `sp16_fpu_enable_ftz_dn()`).
- **Debug RT Allocator Trap (`APP_RT_CHECKS`):** `src/base/rt/RealtimeContract.h/.cpp` aborts on any heap allocation inside real-time callbacks during debug/sanitizer builds.

### 2.3 `PR-E1B-1` (`ADR-TWL-08`) RT Lock-Free & Blocking CI Gate Hardening

[`ADR-TWL-08`](../00-inception/ADR-TWL-08-rt-lockfree-seqlock-and-blocking-ci-gates.md) (`PR #51` / `PR-E1B-1`, `7bb8858d`) seals P0 real-time, TSan, RelSan, and ELF `--rt-audit` contracts and promotes those checks to blocking CI/release gates without altering `ThreadMap` SMP core partitioning:

- **`dsp::GainLaw` & `Mixer::outputTrimGain` (`src/dsp/GainLaw.h`, `src/engine/mix/Mixer.cpp`):** Replaced function-local `static` lookup tables with `.rodata` `constexpr` `std::bit_cast<float>` tables, eliminating `__cxa_guard_acquire` relocations on RT audio paths.
- **Atomic Seqlock `CaptureRing` (`src/base/rt/CaptureHub.h`):** Stores samples in lock-free `std::atomic<std::uint32_t>[]` via `std::bit_cast`, publishes `head_` with `memory_order_seq_cst`, and validates `read()` via trailing `std::atomic_thread_fence(memory_order_seq_cst)` + `acquire` load.
- **Lock-Free `SourceBank` (`src/engine/sources/SourceBank.h/.cpp`):** Promoted `multiRack_` to `std::atomic<bool>` (`is_always_lock_free`).
- **`PortManager` & Directional SPSC Ownership (`src/midi/PortManager.cpp`, `src/engine/midi_rt/MidiWire.h`, `src/base/rt/SpscQueue.h`):** Added `releaseProducer()`/`releaseConsumer()`, `acquire`/`release` on `MidiHub::outMask_` and `PortManager` `own_`/`unitOut_`, per-thread `startWriter`/`startReader` `base::os::Event` startup gates with rollback before publication in `attach()`, and mask-clear-before-join teardown in `detach()`.
- **Blocking CI/Release Gates (`.github/workflows/ci.yml`, `.github/workflows/release.yml`):** Promoted `rt-audit`, `armel` ELF RT audit, `relsan`, and `tsan` to strictly blocking (`publish-nightly.needs` requires all `8` upstream jobs), and added blocking `--rt-audit` steps to `release.yml` (`build-armel` and `build-linux`).

---

## 3. Lock-Free `EngineBridge`, `InstallKind` & `UiFeed` Protocol

All control, parameter, transport, and object-swap traffic between the message thread and `Role::Audio` passes through `engine::bridge::EngineBridge` (`src/engine/bridge/EngineBridge.h/.cpp`, `EngineMsg.h`).

```mermaid
sequenceDiagram
    participant UI as "Domain / GuiHost / PluginTracks (Message Thread)"
    participant EB as "EngineBridge (SPSC 4096 + RetireQueue 1024)"
    participant RT as "Engine::process (Audio Thread, 64f block)"
    participant EQ as "EventQueue (SPSC 1024) + SeqLock UiFeed"

    UI->>EB: post(EngineMsg) / install(InstallKind, unique_ptr)
    Note over UI,EB: EngineMsg variant <= 32 B, trivially copyable
    RT->>EB: drain(engine) at step 1 (<= kMaxPerBlock = 512)
    RT->>EB: retire old object pointer into RetireQueue
    RT-->>EQ: pushEvent(EngineEvent) + store SeqLock UiFeed
    UI->>EB: collect() -> destroys retired objects >= 2 blocks old
    UI->>EQ: pop(EngineEvent) + load(UiFeed)
```

### Channel Capacities & Message Types (`EngineBridge.h` & `EngineMsg.h`)

| Channel | Direction | Primitive & Capacity | Payload / Contract |
| :--- | :--- | :--- | :--- |
| **`EngineBridge` command queue** | Message -> Audio | `base::rt::SpscQueue<EngineMsg, 4096>` | `std::variant<ParamMsg, LfoDestMsg, TransportCmd, SwitchMsg, FxMsg, ControlMsg, InstallMsg>` (`<= 32 B`, trivially copyable). Applied in post order, `<= 512` per block (`kMaxPerBlock`). |
| **`EngineBridge` live note queue** | Panel/MIDI -> Audio | `base::rt::MpscQueue<notes::LiveNote, 256>` | Multi-producer lock-free pad & MIDI hot triggers (`postNote()`). |
| **`EngineBridge` retire queue** | Audio -> Message | `base::rt::RetireQueue<1024>` | Deferred deletion on message thread via `collect()` (`>= 2` blocks grace after swap). |
| **`Engine::events()`** | Audio -> Message | `base::rt::SpscQueue<EngineEvent, 1024>` | Lossless audio-thread event notifications (`EventQueue`). |
| **`UiFeed`** | Audio -> Message | `base::rt::SeqLock<UiFeed>` | Wait-free audio-thread store of meters (`kMeters = 18`), play positions, `ppq`/`heardPpq`, `bpm`, `scene`/`pattern`, `afsOver`/`afsLatency`/`afsPings`, `fx`, `syncBpm`/`syncLost`. |

### Complete `InstallKind` Registry (`12` Kinds in `EngineMsg.h:145-159`)

1. `Scene` — `scene::SceneImage` (copied into per-scene mirror, then retired)
2. `Pattern` — `seq::PatternData` of `(scene, pattern)`
3. `Motion` — `mod::MotionSet` of `(scene, pattern)`
4. `Sample` — `voice::SampleBuffer` of `(scene, track)` (refcounted adoption)
5. `SliceMap` — `voice::SliceMap` (`model::slice::SliceTable`) of `(scene, track)`
6. `CaptureHub` — `base::capture::CaptureHub` (refcounted capture stream)
7. `Chain` — `seq::ChainPlan`
8. `Arrangement` — `seq::ArrangementPlan`
9. `FxInstance` — `fx::EffectBase` prepared for `(slot, type)` (`EngineBridge::prefetchFx`)
10. `Instrument` — `sources::InstrumentSource` of `(scene, track)` for `PLUGIN` tracks (`PluginTracks`)
11. `Preview` — `voice::SampleBuffer` for `BROWSE` preview voice (`null` = fade out & stop)
12. `FxPlugin` — `fxbank::FxPlugin` of `(scene, index = FX slot)` for CLAP effect slots (`PluginFx`)

---

## 4. `engine::midi_rt::MidiStage` Real-Time MIDI & Sync Stage

Implemented in `src/engine/midi_rt/` (`MidiStage.h/.cpp`, `MidiInApply.cpp`, `MidiOutGen.cpp`, `ClockFollower.h/.cpp`, `ClockOut.h/.cpp`, `InQueue.h/.cpp`, `OutScheduler.h/.cpp`, `TxTrack.h/.cpp`) and invoked at `Engine::processBlock()` steps **3 (`processIn`)**, **4 (`correction`)**, and **8 (`processOut`)**:

- **Step 3 (`processIn`):** Drains `MidiHub`, schedules events at arrival + fixed latency via `InQueue`, dispatches notes `0..15` (any channel -> sample tracks `1..16`), notes `24..72` (mapped channel -> `note - 48`), fixed CCs (`params::forMidiCc`), `CC0 + CC32` remote scene/pattern select (`1 s` wait window), `CC120`/`CC123` All Notes Off, Pitch Bend (`Ribbon`), `0xF8` clock ticks (`ClockFollower`), `0xFA`/`0xFB`/`0xFC` Start/Stop/Continue, and `0xF2` Song Position Pointer.
- **Step 4 (`correction`):** Steers transport tempo and phase onto `ClockFollower` (`DinMidi`/`UsbMidi`), `ProDjLinkListener` (`BeatGrid`), or `AudioBeatSync` (`AudioIn`, `kAudioJump = 1/16` quarter), honoring `ClockLoss` (`KeepTempo` / `Stop`) and persistent `nudgeOffset_`.
- **Step 8 (`processOut`):** Generates `NOTE`/`NOTE2-4` (with `LENGTH` gate and `TxTrack` step locks), `PB`/`AT`/`CC` (`EveryTrigger` or `OnChange`), `BANK MSB/LSB/PROGRAM` (including AS-1 NRPN preamble), hanging-note guard on stop/type/port change, and sample-anchored clock/Start/Stop/SPP (`ClockOut` -> `OutScheduler`).

---

## 5. Persistent Dual-Sink Logging, Crash Reporter & Playback Anomaly Monitoring

### 5.1 Dual-Sink Architecture & Rotation Lifecycle (`src/base/Log.h/.cpp`)

`base::Log` provides an always-on, dual-sink diagnostic logger decoupled from blocking I/O:

- **Primary & Mirror Log Sinks:**
  - **Primary Sink:** Defaults to `<paths.logs>/livesp16.log` (e.g. `livesp16-data/livesp16/logs/livesp16.log` on eMMC or USB stick) when `document != 0`. Controlled via CLI flag `log_file=0|1|<path>`.
  - **USB Mirror Sink:** Automatically mirrors log output to `$BOOTMENU_STICK/livesp16.log` whenever the unit runs under `bootmenu 1.3.0+` (`BOOTMENU_STICK` exported) and `log_mirror != 0` (default `1`).
- **Session & Runtime Rotation:**
  - **Session Rotation:** On startup (`openFile()` / `openMirrorFile()`), any existing non-empty `livesp16.log` is rotated to `livesp16.prev.log`, preserving the prior run's diagnostics across reboot/restart.
  - **Runtime Rotation:** Sinks are capped at `kDefaultMaxFileBytes = 2 MiB` (`2,097,152` bytes). When written bytes exceed `maxBytes`, the current file is flushed, closed, rotated to `.prev.log` (removing stale copies), and re-opened with a `"--- log rotated ---\n"` demarcation banner.
- **Durability & Flush Semantics:**
  - Every log write sets an atomic `dirty_` flag and executes `std::fflush()`.
  - Normal durability is maintained by periodic `syncIfDirty()` called every `2 s` from the UI message loop / watchdog timer (`Bootstrap.cpp`).
  - High-severity durability: on `WARN` and `ERROR` events, `syncLocked()` (`os::syncStdioFile()`) executes an immediate disk flush (`fdatasync()`) with a `250 ms` debounce (`lastWarnErrSyncMs_`) to guarantee critical diagnostics persist to flash without causing I/O stalls during repeated error conditions.
- **Real-Time Logging Pipeline:**
  - RT audio and DSP threads cannot perform blocking I/O or mutex locks. They dispatch via `APP_RTLOG(tag, ...)`, `APP_RTLOG_WARN(tag, ...)`, and `APP_RTLOG_ERROR(tag, ...)`, which push trivially copyable `RtMessage` structs into a lock-free `base::rt::MpscQueue<RtMessage, 256>`.
  - The UI message thread drains this queue via `log.drainRealtime()` on each loop iteration. Any dropped messages due to queue saturation increment atomic `dropped_` (`log.droppedRealtime()`).
- **In-Memory Crash Ring Buffer:**
  - Sits in `Log` as a static ring of `kRingCapacity = 64` entries × `kRingLineBytes = 256` bytes (`ring_[64][256]`), sequenced by atomic `ringSeq_`.
  - `dumpRecentToFd(int fd)`: Pure async-signal-safe routine that dumps the most recent log lines directly to a raw file descriptor via POSIX `::write()`, without memory allocation, string formatting, or locks.

### 5.2 Async-Signal-Safe Crash Reporter (`src/base/os/Signals.h`, `src/base/os/linux/Signals.cpp`)

Fatal hardware faults and aborts are intercepted by an async-signal-safe crash reporter:

```mermaid
flowchart TD
    FAULT["Signal Intercept\nSIGSEGV · SIGBUS · SIGILL · SIGFPE · SIGABRT"] --> ALT["sigaltstack\n32 KiB Static gAltStack"]
    ALT --> DUP["onCrashInfo\nAtomic gCrashing Re-entrancy Guard"]
    DUP --> REP["dispatchReport()"]
    REP --> STDERR["stderr (fd 2)"]
    REP --> PLOG["Primary Log (atomic fd)"]
    REP --> MLOG["Mirror Log (atomic fd)"]
    REP --> PCRASH["Primary Crash File\n<paths.logs>/livesp16-crash.log"]
    REP --> MCRASH["USB Root Mirror Crash File\n$BOOTMENU_STICK/livesp16-crash.log"]
    REP --> REG["Register Dump without backtrace()\nARMv7: pc, lr, sp, fp, cpsr, r0..r3\nx86_64: rip, rsp, rbp"]
    REP --> RING["Log Ring Dump\nbase::Log::dumpRecentToFd() (64x256 B)"]
    REP --> DFL["Restore SIG_DFL & Re-raise\nClean Core / OS Termination"]
```

- **Configuration Contract (`base::os::CrashReporterConfig`):**
  - Declares `stderrFd` (default `2`), `version` string (`APP_VERSION`), `phase` pointer (`&crashContext`), `screen` atomic string pointer (`&activeScreenId`), atomic log FDs (`primaryLogFd`, `mirrorLogFd`), crash file paths (`primaryCrashPath`, `mirrorCrashPath`), and callback `dumpRecent`.
- **Alternate Stack & Signal Registration:**
  - Allocates a static `32 KiB` alternate signal stack (`gAltStack[32768]`) installed via `sigaltstack()`.
  - Registers `onCrashInfo` using `SA_SIGINFO | SA_ONSTACK | SA_RESETHAND` for fatal signals: `SIGSEGV`, `SIGBUS`, `SIGILL`, `SIGFPE`, and `SIGABRT`.
- **Async-Signal Safety & Architecture-Specific Register Dumps:**
  - Avoids `backtrace()` and `dladdr()` (which allocate dynamic memory or grab `ld.so` locks, risking deadlocks inside signal handlers).
  - Inspects `ucontext_t` directly:
    - **ARMv7:** Extracts silicon registers `pc`, `lr`, `sp`, `fp`, `cpsr`, `r0`, `r1`, `r2`, and `r3`.
    - **x86_64:** Extracts `rip`, `rsp`, and `rbp`.
  - Formats numbers, pointers, and timestamps via stack-only decimal/hex integer formatters (`writeHex`, `writeU64Dec`).
- **Phase & Active Screen Tracking:**
  - Global `crashContext` tracks application lifecycle phases (e.g. `"starting"`, `"running"`, `"shutting down"`).
  - Screen tracking uses a double-buffered atomic string (`screenBuf[2][64]`, `activeScreenId`), updated on each screen transition in `Bootstrap.cpp` without dynamic memory allocation.
- **Dedicated Crash Artifacts (`livesp16-crash.log`):**
  - When invoked, opens `primaryCrashPath` and `mirrorCrashPath` with `O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC` (`0644`), emits headers, registers, context, and recent log ring lines, calls `::fsync()`, and closes FDs.
- **Unhandled C++ Terminate Handler (`src/app/Main.cpp`):**
  - Installed via `std::set_terminate()`.
  - Inspects `std::current_exception()` to safely extract `e.what()` for standard exceptions or identifies unknown exception types.
  - Logs `APP_LOG_ERROR("crash", "std::terminate: %s", reason)`, invokes `base::os::writeTerminateReport(reason)` to write termination records to all sinks, flushes logs, and calls `std::abort()`.

### 5.3 Playback Anomaly Monitoring & Real-Time Driver Telemetry (`src/app/Bootstrap.cpp`)

To catch audio glitches before they become audible freezes, `Bootstrap.cpp` runs a non-RT `1 Hz` anomaly watch in the main message loop:

| Metric / Anomaly | Source Detection | Alert Condition | Action / Diagnostic Output |
| :--- | :--- | :--- | :--- |
| **XRUN Bursts** | `audio->xruns()` | Window delta `> 0` | Logs `APP_LOG_WARN("audio", "xrun detected: +%llu in window (total %llu)", delta, total)` with immediate debounced disk flush. |
| **Audio Stream Lost** | `audio->lost()` | `lost == true` | Logs `APP_LOG_ERROR("audio", "audio stream lost; playback stalled")` once on stream drop. |
| **Bridge Sync Drops** | `engine->syncFailed()` | Delta `> 0` | Logs `APP_LOG_WARN("engine", "bridge sync dropped: +%llu messages dropped (total %llu; scene=%d pattern=%d)", ...)` indicating parameter/command buffer saturation. |
| **RT Log Queue Saturation** | `log.droppedRealtime()` | Delta `> 0` | Logs `APP_LOG_WARN("log", "rt log queue overflow: +%llu dropped (total %llu)", ...)` indicating bursts of RT log messages. |
| **ALSA Driver Errors** | `CodecGroup::recoverMain()`, `CodecGroup::run()` | PCM recover/write fail | Dispatches `APP_RTLOG_ERROR("audio", "main PCM recover failed (err=%d)", err)` and `APP_RTLOG_ERROR("audio", "main PCM write failed; audio stream lost")` directly from Core 1 RT audio thread. |

