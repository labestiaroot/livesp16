---
id: livesp16-atlas-02-audio-dsp-plugins
title: "LiveSP16 Atlas 02 — Audio Path, DSP, Built-In FX & External CLAP Plugin Hosting"
version: "0.0.1"
parent: "./INDEX.md"
status: active
date: "2026-12-02"
clean_room_policy: "INV-FW-03"
---

# 02 — Audio Path, DSP, Built-In FX & External CLAP Hosting

> **Parent Atlas:** [`INDEX.md`](./INDEX.md) · **Previous:** [`01-module-dag-and-runtime.md`](./01-module-dag-and-runtime.md) · **Next:** [`03-ui-screens-and-workflows.md`](./03-ui-screens-and-workflows.md)

---

## 1. Triple-SSI Bare-Metal ALSA Audio Path (`CodecGroup`)

All three i.MX6Q SSI buses lock to the shared `IC3502 CY2302SXI-1` master clock (`22.5792 MHz` -> `44,100 Hz`), yielding zero inter-codec sample clock drift across Main, Out 3–8, Phones, Line In, and Prophet-6 DSF send/return. Driven by **`CodecGroup`** (`src/platform/imx6/audio/CodecGroup.h/.cpp`) and configured in `src/platform/imx6/audio/Imx6AudioSystem.cpp` + `src/platform/imx6/boards/Sp16Board.h`:

| ALSA PCM Device | SSI & `QRT1001` Silicon | Direction & Format | Logical Port Mapping (`CodecMap`) | Mandatory Invariants |
| :--- | :--- | :--- | :--- | :--- |
| **`hw:ak4458audio,0`** | `SSI1` / `AUD4` (`IC5400 AK4458VN`, `0-0010`) | Playback, `16ch S16_LE` TDM256 (`44.1 kHz`) | Even slots only (`mainGain = 0.5f` / `-6 dB`): `MAIN = 12/14`, `OUT 3/4 = 8/10`, `OUT 5/6 = 4/6`, `OUT 7/8 = 0/2` (odd slots = `0`). | Opened first (blocking master pacing `Role::Audio`), closed last (`CodecGroup::stop()`); remappable via `audio_map`. |
| **`hw:ak4452audio,0`** | `SSI2` / `AUD5` (`IC6600 AK4452` + `IC5203 AK5386VT` ADC) | Playback (`PHONES`) + Capture (`LINE IN`), `2ch S24_LE` (`phonesGain = 0.5f`) | `OutPort::Phones` + `AudioIO::in[0..1]` (`LINE IN` for `Thru`, `SamplingStage`, `AudioBeatSync`). | **Clock master (`CBM_CFM`)** for `SSI3`. **NEVER call `snd_pcm_link()`** (`DSI-DEADLOCK`, `imx-ssi.c:384`). Raw `S24_LE` (rejects `S32_LE` WAV container, `D3` resolved). |
| **`hw:ak4452audio,1`** | `SSI3` / `AUD6` (`IC6000 AK4452` + `IC6001 AK5386VT` ADC) | Playback (`FILTER SEND`) + Capture (`FILTER RETURN`), `2ch S24_LE` | `OutPort::FilterSend` (`sendGain = 0.5f`) + `AudioIO::in[2..3]` (`returnGain = 2.1672f`). | **Clock slave (`CBS_CFS`)** of `SSI2`. Unlinked; `CodecGroup::stop()` closes strictly slave-first: **`return_ -> send_ -> lineIn_ -> phones_ -> main_`** (`RED-09`). |

### 1.1 `CodecOptions`, NEON SIMD, `MMAP_INTERLEAVED` & Capture De-Click

- **Prophet-6 Unity Gain Calibration (`CodecGroup.h:44-46`, `Imx6AudioSystem.cpp`):**
  - `CodecOptions::sendGain = 0.5f` (`-6.02 dB`, `filter_send_gain` `[0.0, 1.0]`): reserves `6 dB` digital headroom before `toS24()` for `DRIVE > 0`.
  - `CodecOptions::returnGain = 2.1672f` (`2.0 * 1.0836`, `+6.70 dB`, `filter_return_gain` `[0.0, 4.0]`): fused directly into `io::unpackS24()` to undo both `-6.02 dB` send scaling (`× 2.0`) and the `-0.697 dB` physical Prophet-6 passband insertion loss measured by `--dsi-probe v2` at `DAC=4` (superseding upstream `399e516`'s uncompensated `2.0f`).
- **ARM NEON `CodecMap` (`src/platform/imx6/io/CodecMap.h/.cpp`):** Under `CODECMAP_NEON`, `packTdm()`, `packS24()`, and fused-gain `unpackS24()` process 4 frames per NEON iteration with scalar tails (`shared::toS16`/`toS24`/`fromS24`).
- **ALSA `MMAP_INTERLEAVED` & `audio.bufferSize` (`CodecGroup.cpp`, `Bootstrap.cpp`, `H-2`):**
  - `openPcm(..., bool tryMmap)` negotiates `SND_PCM_ACCESS_MMAP_INTERLEAVED` (`audio_mmap=1` default) and falls back cleanly via `snd_pcm_hw_params_any()` to `SND_PCM_ACCESS_RW_INTERLEAVED` (`[mmap]` vs `[rw]` in `CodecGroup::describe()`).
  - Without `audio_period` override, `Bootstrap.cpp` maps `audio.bufferSize` across `kBufferFrames[] = {64, 128, 256, 512}`, with `H-2` setting the `imx6` factory default to **`128x3`** (hardware-validated floor in `ADR-026` / [`sp16-hal`](../../../sp16-hal/README.md) extends down to `32` frames).
- **Silent `FILTER SEND` Gate, Prefill & De-Click:**
  - `isPairSilent` + `sendWasSilent_` skip `packS24()` when `FilterSend` is identically zero while continuing `writeAux()` so `SSI3` clocks never stall.
  - Playback `sw_params` configure `prefillPeriods = std::max(1u, periods - 1u)` (`start_threshold`), `silence_threshold = 0`, and `silence_size = boundary` (matching `EP085_Main_R` `0x0058eea0`); `readCapture()` caches `lastCap_[4]` and applies a `32`-sample linear de-click fade on capture gaps (`captureGaps_`).

---

## 2. `AnalogFilterSlot` (Prophet-6 `RED-01`, Clickless Crossfade & Minimal-Delay Design)

Implemented in `src/engine/afs/AnalogFilterSlot.h/.cpp` with topology wiring in `src/engine/Topology.h`, `src/app/EngineHost.cpp`, and `src/engine/Engine.cpp`, plus hardware controls in `src/platform/imx6/audio/AnalogLoop.h/.cpp`:

- **Routing Points & `AFS-006` Fallback Dip:** `Route::Master` (post master fader/limiter -> `MAIN OUT`), `Route::TrackPreFx`, and `Route::TrackPostFx`. Switching routing points or running with `analogLoopLatencyFrames == 0` executes the `256`-sample click-free dip (`kDipSamples = 128` down, switch at zero, `128` up).
- **Latency-Primed Clickless Crossfade (`AudioTopology::analogLoopLatencyFrames = 804`):**
  - `EngineHost` sets `analogLoopLatencyFrames = 804` (`18.23 ms` round-trip lag from `--dsi-probe v2`) and `invertAnalogReturn = true` on `imx6` (`EngineHost.cpp:40-44`).
  - Same-point `ACTIVE` toggles execute `Xfade::Prime` (`ceil((804 + 64 + 128) / 64) = 16` blocks / `1,024` frames while `FilterSend` ramps up over `128` samples), then `Xfade::In` (`256`-sample dry↔wet blend, `-retL`/`-retR` inverted), and `Xfade::Out` (`256`-sample wet→dry fade + `128`-sample send ramp-down). Mid-transition toggles reverse smoothly via `steer()`.
- **Drive & `OVER` Lamp:** `driveGain(i) = 1 + 3*(i/1023)^2` (`0..+12.04 dB`, `100`-sample ramp); `OVER` triggers at `kOverThreshold = 1.7988709f` (`>= +5.1 dBFS`, held `0.5 s`).
- **`PING LOOP` (`ExternalLoop`):** Flushes `kFlushFrames = 2,176`, emits an `8`-sample `-20 dBFS` Hann burst (`0.1` peak), captures `4,096` frames, and cross-correlates in `512`-lag slices/block to expose `measuredLatency()` (`36`-sample net analog/codec lag + ALSA loop frames).
- **Minimal Indispensable Delay Policy (`ADR-026` Alignment):** `livesp16 v2` (`Mixer::prepare()`, `src/engine/mix/Mixer.h/.cpp`) **does not force artificial Mixer PDC delay rings** internally; instead `AnalogFilterSlot` exposes measured latency telemetry (`UiFeed::afsLatency`) while keeping the dry audio path at minimal hardware delay.
- **Hardware Controls (`Imx6AnalogLoop`):** Holds `GPIO5_IO05` (`pin 133`, `SEL_xDSF/THRU`) permanently at `0` (`ERR-11`: `1` = Factory Audio Test Mode), controls `GPIO5_IO06` (`pin 134`, `LMT_xOFF`), and drives `/dev/dac_spi4.0` (`DAC7811`, clamped `[4..3276]`) using the stock exponential LUT **`0x0085d450`** + **`50 ms` IIR anti-click slew** (`3 ms` tick, `alpha = 0.06f`, threshold `71.0f`, aligned with `sp16-hal` / `ADR-026`).

---

## 3. Core `Engine`, `dsp/` & `fx/` Architecture (`rt-lint.py = 0`)

### 3.1 `Engine::processBlock()` 14-Step Fixed Execution Order (`src/engine/Engine.h:7-25`)

Every device period is sliced into fixed `64`-frame engine blocks (`base::kBlockFrames = 64`), executing deterministically in 14 steps:

1. **`drain`:** Drains `EngineBridge` messages/swaps (`<= 512` per block).
2. **`inputs`:** Latches previous device input block into `BlockBuffers::inputs`; runs `SamplingStage::input` (soft limiter, meters).
3. **`MIDI in`:** `midi_rt::MidiStage::processIn` (notes, CCs, scene/pattern CC0+CC32, clock ticks, SPP).
4. **`sync`:** Transport clock follower / `ProDjLink` / `AudioBeatSync` phase/tempo correction.
5. **`transport`:** `TransportStage`, `ChainPlayer`, `Arranger`, `ScenePatternSwitcher`.
6. **`producers`:** `Ribbon` REPEAT quantization, `LiveSampler`, `Sequencer`, `PerfStage` (ratchets) -> `NoteRouter::process` (choke, mute, scale, transpose -> `SourceBank`).
7. **`modulation`:** `LfoStage`, `MotionPlayer`, `Ribbon`, FX step locks, `ModMatrix::applyBlock`.
8. **`MIDI out`:** `midi_rt::MidiStage::processOut` (MIDI/AS-1 tracks, bank/program, `ClockOut`).
9. **`tracks`:** `FxSlotBank::beginBlock` + `TrackSlots` (`Source -> FX1 -> FX2 -> Mixer strip`, optionally split across Core 1 + Core 3 via `ForkJoin`).
10. **`send`:** `Mixer::processSend` -> Send FX bus.
11. **`master`:** Main bus -> Master FX -> `+ send return` -> `+ input monitor` -> `Mixer::processMaster` -> `SoftLimiter` -> `AnalogFilterSlot` (`Master`).
12. **`outputs`:** `OutputRouterStage::process` (`MAIN`, `OUT 3-4/5-6/7-8`, `PHONES` cue).
13. **`taps`:** `OutputRouterStage::output` (trim, mute-all) + `SamplingStage::capture` (recording / live-sampling ring).
14. **`publish`:** Pushes `EngineEvent` (`EventQueue`) and updates `SeqLock<UiFeed>`.

### 3.2 `dsp/`, `fx/`, `seq/`, `taps/` & `mod/` Subsystems

- **Built-In Effects & FX Plugin Slots (`src/fx/`, `src/engine/fx/FxSlotBank.h/.cpp`):** `34` FX slots (`16` tracks × `{FX1, FX2}` + `Send FX` + `Master FX`), hosting `14` built-in active effects (`Chorus`, `Compressor`, `Distortion`, `Ducker`, `Flanger`, `InsertDelay`, `LoFi`, `MultiModeFilter`, `ParametricEq`, `Phaser`, `Reverb`, `SendDelay`, `VintagePitch`, plus `None`, `GainTest`, `Oscillator` utility processors) and the CLAP `Plugin` effect wrapper (`src/fx/effects/Plugin.h/.cpp`, `InstallKind::FxPlugin`, latency compensation up to `8,192` frames), backed by RT-safe kernels in `src/dsp/kernels/`. Supports `FxInstances::OnDemand` (unit RAM savings via `EngineBridge::prefetchFx`) or `AllTypes`, plus unified user/factory presets (`domain::FxPresets` -> `src/presets/PresetFiles` under `<shared>/Presets/FX/`).
- **Time-Stretch & Voice Engine (`src/dsp/stretch/` & `src/engine/voice/`):** `TrackVoice`, `VoiceHead`, `PreviewVoice`, `SliceMap`, and `StretcherBank` / `StretchGovernor` supporting `None`, `WSOLA`, `Grain`, and `Pvoc` (`StretchFft`, `StretchKernels`).
- **Sequencer, Live Sampling & `SLICE` Recording (`src/engine/seq/`, `src/engine/taps/`):**
  - `Sequencer` (`1..64` steps per pattern), `Retrigger`, `ScenePatternSwitcher`, `ChainPlayer`, `Arranger`.
  - **Live `SLICE` Hit Recording:** `Sequencer::onLiveHit()` extracts `LockSlot::Slice` (`[0, 63]`) into `EngineEvent::slice`, and `domain::Recorder::onEvent()` persists `edit::SetStepLock(at, LockSlot::Slice, ...)` on the recorded step.
  - `LiveSampler` & `SamplingStage`: quantized threshold/loop sampling and `InputStage` limiter.
- **`Ribbon` Dual `REPEAT` Mode & Two-Stage `STOP` (`src/engine/mod/Ribbon.h/.cpp`, `src/engine/Engine.cpp`):**
  - `RepeatZones`: `Four` (`1/4..1/32`), `Six` (`+ 1/8T, 1/16T`), `Eight` (`1/2..1/64`); `RepeatPriority`: `HeldFirst` vs `ModeOnly` (`ApplyTo::HeldPads`, `SelectedTrack`, `AllTracks`).
  - **1st `STOP` (`StopAction::Loops`):** `SourceBank::stopPlayback(false)` (`2 ms` / `88`-frame fade), `LiveSampler::stopPlayback()`, `Ribbon::stopRepeats()`, **preserving FX tails**.
  - **2nd `STOP` (`StopAction::All`, `FX-036`):** `SourceBank::stopPlayback(true)`, `FxSlotBank::silenceAndClear()`, and `PreviewVoice::stop()`.

---

## 4. External CLAP Plugin Host (`src/plugin/`, `sp16plugins` SPEC 0.2), Presets (`src/presets/`) & Secondary Audio (`src/audio/`)

> **Important v0.0.1 Architecture Fact:** `livesp16` **`v0.0.1`** hosts **external CLAP plugins** (`third_party/clap`, `0% JUCE`, zero `LV2`/`liblilv`, zero embedded Zynthian catalogs) conforming to **[`sp16plugins` SPEC 0.2](../sp16plugins-compliance.md)** across both `PLUGIN` tracks (`track.plugin`) and FX slots (`fx.pluginSelect`), paired with unified preset storage in `src/presets/`. In `dist/livesp16-atlas/index/livesp16-ui-and-params-map.json`, `zynCatalog` reports `pluginsCount: 0`, `pagesCount: 0`.

```mermaid
flowchart LR
    HOST["app::PluginHost"] --> SCAN["plugin::scan::Scanner\n(ElfCheck + Probe + ScanTool)"]
    HOST --> REG["plugin::clap::DsoRegistry\n(dlopen *.clap + FPSCR.FZ|DN)"]
    HOST --> TRACKS["plugin::host::PluginTracks & app::PluginFx\n(Current + Queued Scene Window, 2 s Tail Ring-Out)"]
    HOST --> PRES["presets::PresetFiles\n(Presets/Plugins & Presets/FX)"]
    TRACKS --> INST["plugin::clap::Instance\n+ Presets + StateFiles (params-v1:) + RemoteControls"]
    INST --> SCREEN["plugin::clap::PluginScreen\n(org.sixteen.screen/1 & org.sixteen.screen-host/2)"]
    INST --> ADP["plugin::adapters\nPluginInstrument / PluginEffect\n(rt-lint = 0: InstanceProcess.cpp & Events.cpp)"]
    ADP -->|"InstallKind::Instrument / FxPlugin"| ENG["engine::Engine (Audio Thread)"]
```

### 4.1 CLAP Hosting & Unified Preset Components (`src/plugin/` & `src/presets/`)

| Component | Source Files | Responsibility & RT Contract |
| :--- | :--- | :--- |
| **`Scanner` / `ElfCheck` / `Probe`** | `src/plugin/scan/{Scanner,ElfCheck,Probe,ScanTool}.h/.cpp` | Out-of-process plugin discovery (`Main.cpp` probe mode with timeout) under `<shared>/Plugins/` + `$CLAP_PATH` / `~/.clap` / `/usr{,/local}/lib/clap`; verifies ELF ABI (`armel softfp`, `clap_entry`, `<= GLIBC_2.13`) before `dlopen()` inside main process. |
| **`DsoRegistry` & `HostImpl`** | `src/plugin/clap/{DsoRegistry,HostImpl,Instance}.h/.cpp` | Ref-counted `clap_entry.init`, `clap_host` extensions (`clap.log`, `clap.params`, `thread-check`, `state`, `latency`, `tail`, `audio-ports`, `note-ports`, `timer-support`, `preset-load`, `remote-controls`, `org.sixteen.screen-host/2`), `params-v1:` fallback state, and bundled preset discovery. |
| **`PluginScreen` (`screen/1` & `screen-host/2`)** | `src/plugin/clap/{PluginScreen,ScreenExt,RemoteControls}.h/.cpp`, `sdk/sp16-clap/include/sixteen/screen-v1.h` | Supports both `org.sixteen.screen/2` (`32..780 x 32..285`, dirty rects, request-based render) and `org.sixteen.screen/1` (`780x285`, `knobs()`), mapping `6`-encoder `RemoteControls` pages cleanly. |
| **`PluginTracks` & `PluginFx`** | `src/plugin/host/PluginTracks.h/.cpp`, `src/app/views/track/PluginFx.h/.cpp`, `src/app/views/track/PluginPage.cpp` | Keeps current and queued scenes' `PLUGIN` track instances live (`kTailWaitMs = 2000` ring-out) and manages FX slot CLAP plug-ins (`Fx1`/`Fx2`/`Send`/`Master`, latency compensation up to `8192` frames). |
| **Unified `PresetFiles` (`src/presets/`)** | `src/presets/PresetFiles.h/.cpp`, `src/app/{PluginPresets,FxPresetSource}.h/.cpp`, `src/domain/FxPresets.h/.cpp` | Crash-safe atomic `p-<name>.preset` library (`FolderLock` + `writeAtomically`) shared across `<shared>/Presets/Plugins/` (SHA-256 family folders, SPEC 8.3) and `<shared>/Presets/FX/` (plain effect IDs + factory presets + `INIT`). |
| **RT Adapters (`rt-lint = 0`)** | `src/plugin/adapters/{PluginInstrument,PluginEffect}.h/.cpp`, `src/plugin/clap/{InstanceProcess.cpp,Events.cpp}` | Allocation-free `process()` bridge (`1..64` frames, `FPSCR.FZ \| DN`, `BYPASS` crossfade, `NOTE_END` sleep tracking) from `InstrumentSource` / `FxPlugin` into `clap_plugin::process()`. |

### 4.2 Secondary Audio Devices & Drift Control (`src/audio/`)

`audio::DeviceManager` (`src/audio/DeviceManager.h/.cpp`), `RoutingMatrix`, `MasterRateConverter`, and `audio::bridge::SecondaryBridge` (`DriftController` + `MirroredRing` + `BridgeSet`) integrate external USB class-compliant audio interfaces or desktop cards asynchronously with the master `44,100 Hz` engine clock using lock-free drift tracking and ASRC (`dsp::Asrc`).
