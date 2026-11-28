---
id: livesp16-atlas-02-audio-dsp-plugins
title: "LiveSP16 Atlas 02 — Audio Path, DSP Engines & Unified Plugin Hosting"
version: "0.1.0"
parent: "./INDEX.md"
status: active
date: "2026-11-28"
clean_room_policy: "INV-FW-03"
---

# 02 — Audio Path, DSP Engines & Unified Plugin Hosting

> **Parent Atlas:** [`INDEX.md`](./INDEX.md) · **Previous:** [`01-module-dag-and-runtime.md`](./01-module-dag-and-runtime.md) · **Next:** [`03-ui-screens-and-workflows.md`](./03-ui-screens-and-workflows.md)

---

## 1. Triple-SSI Bare-Metal ALSA Audio Path (`AK4458VN` / `AK4452` / `AK5386VT`)

All three SSI interfaces share a single master clock tree (`IC3502 CY2302SXI-1`, `22.5792 MHz` `anaclk_1`), yielding **zero long-term sample clock drift** and zero ASRC resampling across Main, Phones, Line In, and Prophet-6 DSF send/return. Configured in `src/platform/imx6/Imx6Platform.cpp` and driven by `src/platform/common/audio/AlsaOutput.cpp`.

| ALSA PCM Device | SSI & Silicon | Direction & Format | Logical Port Mapping (`kCodecMap`) | Mandatory Invariants |
| :--- | :--- | :--- | :--- | :--- |
| **`hw:ak4458audio,0`** | `SSI1` (`IC6600 AK4458VN`) | Playback, `16ch S16_LE` TDM256 (`44.1 kHz`) | Even slots only (`main_gain = 0.5` / `-6 dB`): `MAIN = 12/14`, `OUT 3/4 = 8/10`, `OUT 5/6 = 4/6`, `OUT 7/8 = 0/2` (odd slots = `0`). | Opened & closed last; configurable at runtime via `audio_map`. |
| **`hw:ak4452audio,0`** | `SSI2` (`IC5400 AK4452` DAC + `IC5203 AK5386VT` ADC) | Playback (`PHONES`) + Capture (`LINE IN`), `2ch S24_LE` (`phones_gain = 0.5` / `-6 dB`) | `AudioPort::Phones` + `AudioIO::in[0..1]` (`LINE IN` for `Thru`, `SamplingStage`, `AudioInputBpmDetector`). | **Clock master (`CBM_CFM`)** for `SSI3`. **NEVER call `snd_pcm_link()`** (`DSI-DEADLOCK`, `imx-ssi.c:384`). Pre-fill `1` period on capture before draining (`RED-03`). |
| **`hw:ak4452audio,1`** | `SSI3` (`IC6000 AK4452` DAC + `IC6001 AK5386VT` ADC) | Playback (`FilterSend`) + Capture (`FilterReturn`), `2ch S24_LE` (`filter_send_gain = 0.5`) | `AudioPort::FilterSend` + `AudioIO::in[2..3]` (Prophet-6 Dave Smith Analog Filter loop). | **Clock slave (`CBS_CFS`)** of `SSI2`. Unlinked; `AlsaOutput::stop()` **MUST** execute atomic teardown: **`SSI3 (closeLoop) -> SSI2 (aux) -> SSI1 (pcm)`** (`RED-09`). |

---

## 2. `AnalogFilterSlot` (Prophet-6 `RED-01` & `PING LOOP`)

Implemented in `src/engine/afs/AnalogFilterSlot.h/.cpp` with hardware controls in `src/platform/imx6/panel/AnalogBoard.h/.cpp`:

- **Routing Points:** `Route::Master` (post master fader/limiter -> `MAIN OUT`), `Route::TrackPreFx`, and `Route::TrackPostFx`. Switching route, order, `ACTIVE`, or processor executes a click-free **`256`-sample dip** (`128` samples down, switch at zero, `128` samples up, `AFS-006`).
- **Drive & OVER Lamp:** Gain law `1 + 3*(i/1023)^2` (`0..+12.04 dB`) with `100`-sample linear ramp; `OVER` detector triggers at `>= +5.1 dBFS` (`kAfsOverThreshold = 1.7988709f`, held `500 ms`).
- **Dual Processors:**
  1. **`ModelProcessor`:** 2× oversampled Zero-Delay Feedback (ZDF) 4-pole/2-pole ladder (`afs_ladder.h`) + HPF, AD envelope (`±6` octaves), and Track LFO (`±4` octaves). Used on desktop or when hardware loop is silent/disabled.
  2. **`ExternalProcessor` (`RED-01` Remediated):**
     - **180° Polarity Correction:** Physical Prophet-6 return inverts polarity (`-0.978` raw correlation); `ExternalProcessor::invertReturn = true` on `imx6` negates `-retL_`/`-retR_` so post-correction correlation exceeds `+0.95`.
     - **`PING LOOP` (`afs.ping`):** Flushes `2,176` frames (`kFlushFrames`), emits an `8`-sample `-20 dBFS` Hann click, captures `4,096` frames (`kPingFrames`), and cross-correlates on the audio thread in bounded `512`-lag slices (`~4k` MACs/block), publishing atomic `measuredLatency()` (`36`-sample net analog/codec lag + ALSA loop frames), `measuredPolarity()`, and `measuredCorrelation()`.
     - **Parallel Delay Compensation (`Mixer` PDC):** Pre-allocated stereo delay ring in `Mixer::prepare()` delays dry parallel tracks by `measuredLatency()` during `TrackPreFx`/`TrackPostFx` to prevent comb filtering.
     - **Hardware Board Controls (`AnalogBoard`):** Write-only GPIOs `GPIO5_IO05` (line `133` `SEL_xDSF/THRU`, active-LOW `0 = filter in`, relays `RY6200`/`RY5400`) and `GPIO5_IO06` (line `134` `LMT_xOFF/ON`, `1 = ON`), plus `/dev/dac_spi4.0` 12-bit `DAC7811` HPF CV clamped strictly to **`[4..3276]`** with **`50 ms` IIR slew** (`kSlewTauMs = 50.0f`) and `ExponentialLut` / `Cubic` curve selection (`DSF-03`).

---

## 3. Core Groovebox DSP Engines (`src/engine/`, `rt-lint.py = 0`)

### 3.1 `NestedRackEngine` (`Track Machine #0`) & `VoicePool48`

Located in `src/engine/rack/NestedRackEngine.h/.cpp` and `src/engine/rack/VoicePool48.h/.cpp`:

- **64 Sub-Cells per Rack Track:** `4` Banks (`A..D`, `SHIFT + BAR 1..4`) × `16` Pads = **`64` cells**, each supporting `CellSampler`, `CellDrumSynth` (`Kick808`, `Kick909`, `Snare`, `Clap`, `Hat`, `FmPerc`), or `CellMidiLane`.
- **Independent Polyrhythmic Sequencer:** Every sub-cell owns a `1..128` step lane with per-cell `clockScale` (`0.25..4.0`), `stepVelocity[128]`, and deterministic `xorshift32` `stepProbability[128]`.
- **Per-Cell Output Override (`INV-LTG-05`):** Each cell routes independently to `RackSubMix`, `Main`, `Out34`, `Out56`, `Out78`, `FilterSend`, or isolated **`PflCue`** (strict headphone cue vs PA isolation).
- **`VoicePool48` (Pre-Allocated Global Pool):**
  - `48` fixed voices (`kPoolVoices = 48`, zero RT heap allocation).
  - **Idle-Sleep (`0%` CPU):** Any voice whose envelope and block peak fall `<= -90 dBFS` (`kIdleSleepLinear = 3.16227766e-5f`) transitions immediately to `EnvStage::Idle`.
  - **Priority-Aware Voice Stealing:** `VoicePriority::KickSub (0) > SnareBass (1) > Perc (2) > CymbalTail (3)`. Lowest-priority tails are stolen first; `KickSub` voices are protected against lower-priority steals.
  - **Choke Groups:** `16` choke groups (`1..16`) with click-free `88`-sample (`2 ms`) choke fades.

### 3.2 `ScatterEngine` (`src/engine/scatter/ScatterEngine.h/.cpp`)

- **Memory Ceiling (`INV-LTG-02`):** Pre-allocated 2-bar stereo `float32` ring buffer strictly capped at **`<= 1.75 MiB`** (`kMaxRingBytes = 1,835,008` bytes = `229,376` stereo frames).
- **16 Phase-Locked Patterns:** `Stutter8th`, `Stutter16th`, `Stutter32nd`, `Triplet16`, `Reverse8th`, `Reverse16th`, `ShuffleFwdBack`, `GateChop`, `TapeStop`, `PitchUp`, `PitchDown`, `GranularFreeze`, `RollAccel`, `SwingStutter`, `HalfTime`, `DoubleTime`.
- **Zero-Drift Return:** Background ring continuously tracks absolute bar/beat phase; releasing Scatter executes a `2 ms` (`88`-sample) crossfade back to the live stream.

### 3.3 `LiveLooperEngine` (`Track Machine #4`, `src/engine/looper/LiveLooperEngine.h/.cpp`)

- **Memory Ceiling:** Heap pre-allocated (in `prepare()` or transferred via `SwapSlot::LooperBuffer`) strictly clamped to **`<= 64 MiB`** (`kMaxBufferBytes = 67,108,864` bytes = `8,388,608` stereo frames, ~`3.17` min stereo float32 or layered passes).
- **Capabilities:** Selectable `LooperSource` (`LineIn`, `Track`, `FilterReturn`, `Master`), quantized recording **`QREC`** (`Free`, `Beat`, `Bar`, `Bar2`, `Bar4`, `Bar8`, `Bar16`), overdubbing with **`8`-layer O(1) Undo/Redo**, hard ceiling auto-loop (`limitReached()` prevents OOM), and **1-Touch Auto-Slice** onset export (`exportAutoSlices()`).

### 3.4 `Sequencer128` & `ClipMatrix` (`src/engine/sequencer/Sequencer128.h/.cpp`)

- **128-Step TR-REC:** Per-track length `1..128`, `clockScale` (`0.125..4.0`), playback directions (`Forward`, `Reverse`, `Pendulum`, `Random`), micro-timing (`-23..+23` ticks @ `96 PPQN`), ratchets (`1..16` with `ratchetPitchStep`), **9 Trig Conditions** (`Always`, `Probability`, `CycleAofB`, `Fill`, `NotFill`, `First`, `NotFirst`, `Pre`, `NotPre`), and zero-allocation Bjorklund **Euclidean generator** (`generateEuclidean()`).
- **`8×` Motion Designer:** `8` normalized (`0..1`) parameter automation lanes per track (`StepSnap` or `LinearSlide` interpolation), bounded to `kMaxMotionPerBlock = 64`.
- **`Split 8+8` Polyphonic `ClipMatrix`:** Supports `MatrixMode::Exclusive` and `MatrixMode::Split8x8` (Group A slots `0..7` + Group B slots `8..15`), quantized launch (`Free`, `Step16`, `Beat`, `Bar`, `Bar2`, `Bar4`), legato phase preservation, and 7 Follow Actions (`None`, `Stop`, `PlayAgain`, `Next`, `Previous`, `First`, `Last`).
- **Supporting Performance Modules:** `ClipSoundSource` (`src/engine/sequencer/ClipSoundSource.h`), `PadVcaFilter` (`src/engine/modulation/PadVcaFilter.h`), `ElasticStretch` + `StretcherBank` (`None`, `WSOLA`, `Grain`, `Pvoc` + `StretchGovernor`), and `AudioInputBpmDetector` (`src/engine/transport/AudioInputBpmDetector.h`).

---

## 4. Unified Plugin Host (`CLAP` + `LV2` zero-`lilv` + `Tier-S`)

All three plugin backends implement the single RT-safe interface **`core::audio::PluginAudioNode`** (`src/core/audio/PluginNode.h`) and are orchestrated on the message thread by **`services::plugin::PluginCoordinator`** (`src/services/plugin/PluginCoordinator.h/.cpp`).

```mermaid
flowchart LR
    UI["PluginScreen / PluginSlots\n(6 Encoders + BAR 1..4 Banks)"] --> COORD["PluginCoordinator\n(DspBudgetGovernor Gate + 3 Backends)"]
    COORD --> CLAP["ClapHostService\n(dlopen *.clap + org.sixteen.screen/1)"]
    COORD --> LV2["Lv2HostAdapter\n(0 liblilv, dlopen lv2_descriptor + LV2_Worker Core 1)"]
    COORD --> TIERS["TierSNativeEngines\n(Acid303 · MacroOsc · DrumSynth808909 · AirwindowsCoreFx · SF2/SFZ Hooks)"]
    ZYN["ZynCatalog (42 plugins / 574 pages)\n+ ZynthianPathResolver (CWE-22 Jail, 0 unshare -m)"] --> LV2
    ZYN --> COORD
    CLAP -->|"SwapSlot::TrackPlugin / Insert / Bus / MidiFx"| NODE["core::audio::PluginAudioNode\n(ScopedVfpFtzGuard + 2 ms Micro-Fade)"]
    LV2 -->|"SwapSlot::TrackPlugin / Insert / Bus / MidiFx"| NODE
    TIERS -->|"SwapSlot::TrackPlugin / Insert / Bus"| NODE
    NODE --> ENG["Engine Audio Thread (Cores 1/RT)"]
```

### 4.1 Backend Specifications

| Backend | Source Files | Hosting Strategy & RT Guarantees |
| :--- | :--- | :--- |
| **`CLAP`** | `src/services/plugin/ClapHost.h/.cpp` | Scans `<data>/Plugins/` for `*.clap`, loads via `dlopen` + `clap_entry`, intrusive ref-counted `ClapAudioNode`, supports custom body UI extension **`org.sixteen.screen/1`** (`780×285` ARGB bitmap + touch/selector/6-knob callbacks), bundled/user presets, and Base64 state blobs. |
| **`LV2` (Zero-`lilv`)** | `src/services/plugin/Lv2HostAdapter.h/.cpp` | Eliminates `liblilv`/`libserd`/`libsord`/`libsratom` from runtime. Loads `.so` directly via `dlopen(RTLD_LOCAL | RTLD_NOW)` + `lv2_descriptor(index)`. Provides embedded `urid:map/unmap`, `buf-size:boundedBlockLength` (`64..256`), `state:makePath/mapPath/freePath`, `options:options`, `time:Position` atoms, `jalv -D` default port initialization, **`LV2_Worker_Schedule`** pinned off-thread via lock-free SPSC (`64` slots × `2048 B`), `2 ms` (`88`-sample) preset-swap micro-fade, `MidiFxSlot[0..2]`, and `SidechainRoute` audio routing. |
| **`Tier-S` Native** | `src/services/plugin/TierSNativeEngines.h/.cpp`, `src/engine/synth/*`, `src/engine/fx/airwindows/*` | In-process zero-dependency C++20 engines with lock-free `128`-entry SPSC parameter queues (`TierSParamNodeBase`) and full 6-encoder UI readouts (`turnKnob`/`pushKnob`). Includes configurable headless hooks for `FluidSynthProcessor` and `SfizzProcessor` enforcing `preload_size` `[16..32 KiB]`, `<= 32` voices, and zero `libjack`/`libasound`/`X11`/`Tk`. |

### 4.2 Built-In `Tier-S` Native Catalogue (`services::plugin::TierSEngineId`)

| Engine ID | Class & Location | Type / Voices | `allowInRack64` | Key DSP Highlights |
| :--- | :--- | :--- | :---: | :--- |
| **`Acid303`** | `engine::synth::Acid303Engine` (`src/engine/synth/Acid303Engine.h`) | Mono Acid Synth (`1` voice, `9` params) | No (Mono Track #5) | PolyBLEP saw/square + glide, 4-pole ZDF diode ladder, accent sweep, overdrive, idle-sleep `<= -100 dBFS`. |
| **`MacroOsc`** | `engine::synth::MacroOscEngine` (`src/engine/synth/MacroOscEngine.h`) | Poly Macro Synth (`8` voices, `5` models) | No (`isPolyphonic`) | `VaDetune`, `Fm2Op`, `Waveshaper`, `Chord` (4-voice paraphonic), `GrainNoisePerc`; SVF/LPG filter. |
| **`DrumSynth808909`** | `engine::synth::DrumSynth808909Engine` (`src/engine/synth/DrumSynth808909Engine.h`) | Poly Drum Synth (`16` voices, `7` models) | **Yes** (`<= 12%` A9) | `Kick808909`, `Snare`, `Clap`, `Rim`, `Tom`, `Hat` (6-osc metallic), `PercFm`; GM drum map + choke groups. |
| **`AirwindowsCoreFx`** | `engine::fx::airwindows::AirwindowsCoreFx` (`src/engine/fx/airwindows/AirwindowsCoreFx.h`) | Stereo Mastering/Character FX (`5` modes, `10` params) | FX Slot | `ConsoleTape`, `PressureComp`, `GalacticVerb` (`4×4` Hadamard FDN, `0` alloc), `SoftClipLimiter`, `ChannelStrip`. |
| **`FluidSynth` / `Sfizz`** | `SoundFontProcessorConfig` hooks (`TierSNativeEngines.h`) | SF2/SFZ Streaming (`<= 32` voices) | No | Preload clamped `[16..32 KiB]`, `disableAudioDriver = true`, `disableMidiDriver = true`, `headlessNoGui = true`. |

---

## 5. `ZynCatalog`, `DspBudgetGovernor` & `ZynthianPathResolver`

1. **`ZynCatalog` (`src/services/plugin/ZynCatalog.h/.cpp` + `tools/gen-zyn-pages.py`):**
   - Precomputed offline into `resources/plugins/zyn-catalog.json` (`1.09 MB`) and `resources/plugins/zyn-ui-pages.json` (`961 KB`): **`42` curated Zynthian plugins** organized into **`574` 6-encoder pages** (`<= 8`-char labels, `BAR 1..4` banks).
   - Loads in `< 200 ms` with strict hardened parsing (`<= 8 MiB` cap, `<= 4096` plugins, rejects prototype pollution, `NaN`/`Infinity`, and JSON Type Juggling).
2. **`DspBudgetGovernor` (`src/engine/DspBudgetGovernor.h/.cpp`):**
   - **Pre-Swap Guard (`INV-LTG-09`):** Deterministically rejects Track Machines `#0` (nested recursion), `#3` (`WarpedStem`), `#4` (`LiveLooper`), and polyphonic or Tier B/C `#5` plugins inside a `NestedRack64` sub-cell with `ERR_CELL_MACHINE_EXCEEDS_DSP_BUDGET`.
   - **Plugin Load Gate (`Pitfall #7`):** Enforces `dspCeilingPercent = 80.0%` (`warnPercent = 70.0%`) and `maxActivePlugins = 8`, returning `ERR_DSP_BUDGET_EXCEEDED` before audio XRUNs occur.
   - **RT Per-Block Evaluator:** Allocation-free governor step emitting `overBudget`, `throttleQuality`, `allowNewVoices`, and `recommendedMaxVoices`.
3. **`ZynthianPathResolver` (`src/services/plugin/ZynthianPathResolver.h/.cpp`):**
   - Solves stock kernel `Linux 3.0.101` `# CONFIG_NAMESPACES is not set` (where `unshare -m` fails with `EINVAL`/`ENOSYS`) purely in userspace.
   - Rewrites `/zynthian/zynthian-data/...` and `/zynthian/...` (including `file://` URIs) to `$LIVESP16_ZYN_DATA_DIR/...` and backs `LV2_STATE__mapPath` / `makePath`.
   - Enforces strict **CWE-22 jail validation** (`realpath()` + `lexically_normal()`, rejecting NUL bytes, `..`, path traversal, and outgoing symlinks).
