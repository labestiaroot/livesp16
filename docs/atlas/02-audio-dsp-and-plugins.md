---
id: livesp16-atlas-02-audio-dsp-plugins
title: "LiveSP16 Atlas 02 — Audio Path, DSP Engines & Unified Plugin Hosting"
version: "0.2.0"
parent: "./INDEX.md"
status: active
date: "2026-11-29"
clean_room_policy: "INV-FW-03"
---

# 02 — Audio Path, DSP Engines & Unified Plugin Hosting

> **Parent Atlas:** [`INDEX.md`](./INDEX.md) · **Previous:** [`01-module-dag-and-runtime.md`](./01-module-dag-and-runtime.md) · **Next:** [`03-ui-screens-and-workflows.md`](./03-ui-screens-and-workflows.md)

---

## 1. Triple-SSI Bare-Metal ALSA Audio Path (`AK4458VN` / `AK4452` / `AK5386VT`)

All three SSI interfaces share a single master clock tree (`IC3502 CY2302SXI-1`, `22.5792 MHz` `anaclk_1`), yielding **zero long-term sample clock drift** and zero ASRC resampling across Main, Phones, Line In, and Prophet-6 DSF send/return. Configured in `src/platform/imx6/Imx6Platform.cpp` + `src/platform/imx6/audio/Imx6AudioSystem.cpp` and driven by **`CodecGroup`** (`src/platform/imx6/audio/CodecGroup.h/.cpp`).

| ALSA PCM Device | SSI & Silicon | Direction & Format | Logical Port Mapping (`kCodecMap`) | Mandatory Invariants |
| :--- | :--- | :--- | :--- | :--- |
| **`hw:ak4458audio,0`** | `SSI1` (`IC6600 AK4458VN`) | Playback, `16ch S16_LE` TDM256 (`44.1 kHz`) | Even slots only (`main_gain = 0.5` / `-6 dB`): `MAIN = 12/14`, `OUT 3/4 = 8/10`, `OUT 5/6 = 4/6`, `OUT 7/8 = 0/2` (odd slots = `0`). | Opened first, closed last (`CodecGroup::stop()`); configurable at runtime via `audio_map`. |
| **`hw:ak4452audio,0`** | `SSI2` (`IC5400 AK4452` DAC + `IC5203 AK5386VT` ADC) | Playback (`PHONES`) + Capture (`LINE IN`), `2ch S24_LE` (`phones_gain = 0.5` / `-6 dB`) | `AudioPort::Phones` + `AudioIO::in[0..1]` (`LINE IN` for `Thru`, `SamplingStage`, `AudioInputBpmDetector`). | **Clock master (`CBM_CFM`)** for `SSI3`. **NEVER call `snd_pcm_link()`** (`DSI-DEADLOCK`, `imx-ssi.c:384`). Playback `start_threshold` & `prefill()` use `periods - 1` (`512` frames); capture smooths gaps via `lastCap_[4]`. |
| **`hw:ak4452audio,1`** | `SSI3` (`IC6000 AK4452` DAC + `IC6001 AK5386VT` ADC) | Playback (`FilterSend`) + Capture (`FilterReturn`), `2ch S24_LE` (`CodecOptions`: `sendGain = 0.5f`, `returnGain = 2.1672f`) | `AudioPort::FilterSend` (`packS24()`) + `AudioIO::in[2..3]` (Prophet-6 Dave Smith Analog Filter loop). | **Clock slave (`CBS_CFS`)** of `SSI2`. Unlinked; `filter_send_gain` (`-6.02 dB` headroom for `DRIVE > 0`) & `filter_return_gain` (`+6.70 dB` unity calibration). `CodecGroup::stop()` drops **`return_ -> send_ -> lineIn_ -> phones_ -> main_`** (`RED-09`). |

### 1.1 `CodecOptions` Prophet-6 Calibration, Prefill Cushion, Capture De-Click & UI Affinity

- **Prophet-6 Unity Round-Trip Gain Calibration (`src/platform/imx6/audio/CodecGroup.h:36-48`, `Imx6AudioSystem.cpp:48-52`):**
  - `CodecOptions::sendGain = 0.5f` (`-6.02 dB`): applied when packing `FilterSend` via `io::packS24()` (`CodecGroup.cpp:409`), preserving `6 dB` digital headroom for `DRIVE > 0` before `toS24()` saturation; configurable via `filter_send_gain` (clamped `[0.0, 1.0]`).
  - `CodecOptions::returnGain = 2.1672f` (`2.0 * 1.0836`, `+6.70 dB`): fused directly into `io::unpackS24(bytes, period, gain, l, r)` in `CodecGroup::readCapture()` (`CodecGroup.cpp:343`), undoing both the `-6.02 dB` send scaling (`× 2.0`) and the `-0.697 dB` physical Prophet-6 passband insertion loss measured by `--dsi-probe v2` at `DAC=4` (`× 1.0836`) in a single pass; configurable via `filter_return_gain` (clamped `[0.0, 4.0]`).
- **ARM NEON SIMD `CodecMap` Conversions (`src/platform/imx6/io/CodecMap.h:29-36`, `src/platform/imx6/io/CodecMap.cpp:10-56, 91-174`):**
  - Enabled when `CODECMAP_NEON` (`!defined(APP_SIMD_SCALAR) && (defined(__ARM_NEON) || defined(__ARM_NEON__))`) is active; provides `PackConstants` / `makePackConstants(gain, scale)` and `quantize4(float32x4_t, const PackConstants&)` (vectorized gain multiply, `[-1.0f, 1.0f]` clamp, scale, symmetric half-up rounding via `vbslq_f32(vcgeq_f32(s, c.zero), c.half, c.negHalf)`, and `vcvtq_s32_f32`), with scalar tails (`shared::toS16`, `shared::toS24`, `shared::fromS24`) for non-multiple-of-4 frame counts:
    - `packTdm()` (`CodecMap.cpp:91-126`): 4-frame NEON fast-path (`vqmovn_s32(quantize4(..., 32767.0f))`) + lane stores into `16`-channel interleaved `S16_LE` TDM256 frames.
    - `packS24()` (`CodecMap.cpp:128-148`): 4-frame NEON fast-path (`quantize4(..., 8388607.0f)` + `vst2q_s32`) for `PHONES` and `FILTER SEND`.
    - `unpackS24(..., float gain, ...)` (`CodecMap.h:36`, `CodecMap.cpp:150-174`): 4-frame NEON fast-path (`vld2q_s32`, 24-bit sign extension `vshrq_n_s32(vshlq_n_s32(..., 8), 8)`, `vcvtq_f32_s32`, fused `gain * (1.0f / 8388608.0f)` scale, `vst1q_f32`), eliminating the post-unpack gain loop in `CodecGroup::readCapture()` (`CodecGroup.cpp:343`).
- **ALSA `MMAP_INTERLEAVED` + RW Fallback & `audio.bufferSize` (`src/platform/imx6/audio/CodecGroup.h:47`, `CodecGroup.cpp:40-48, 59-120, 221`, `Imx6AudioSystem.cpp:52`, `Settings.cpp:112`, `Bootstrap.cpp:199-207`):**
  - `CodecOptions::mmap` defaults to `true` (overridden by `audio_mmap=0|1`). `openPcm(..., bool tryMmap)` attempts `SND_PCM_ACCESS_MMAP_INTERLEAVED`; if unsupported, it resets the hardware parameter space via `snd_pcm_hw_params_any(p->pcm, hw)` and falls back cleanly to `SND_PCM_ACCESS_RW_INTERLEAVED` (`p->mmap = false`).
  - `pcmWritei()` / `pcmReadi()` (`CodecGroup.cpp:40-48`) dispatch `snd_pcm_mmap_writei` / `snd_pcm_mmap_readi` vs `snd_pcm_writei` / `snd_pcm_readi`; `CodecGroup::describe()` (`CodecGroup.cpp:221`) appends `" [mmap]"` or `" [rw]"`. All `DSI-DEADLOCK` / `RED-09` invariants remain enforced: **zero `snd_pcm_link()`**, slave-first `SSI3->SSI2->SSI1` `stop()` (`return_ -> send_ -> lineIn_ -> phones_ -> main_`), `prefillPeriods = periods - 1`, and `silence_threshold = 0`, `silence_size = boundary`.
  - When CLI/env `audio_period` is absent, `Bootstrap.cpp:199-207` wires `utility.get("audio.bufferSize", 2.0f)` through `kBufferFrames[] = {64, 128, 256, 512}` (index clamped `[0..3]`, default `2` -> `256` frames).
- **Silent `FILTER SEND` Gate (`src/platform/imx6/audio/CodecGroup.h:89`, `CodecGroup.cpp:50-56, 232, 394-412`):**
  - In `CodecGroup::run()`, `isPairSilent(sendL, sendR, frames)` skips `io::packS24()` when `FILTER SEND` is identically `0.0f` (`std::fill(sendBytes_..., 0)` once on transition via `sendWasSilent_`), while **still executing `writeAux(*send_, sendBytes_.data())`** every period so `SSI3` clocks never stall.
- **Playback Prefill Cushion & Stock Silence Handling (`src/platform/imx6/audio/CodecGroup.cpp:105-116, 264-281`):**
  - `openPcm()` sets `prefillPeriods = std::max(1u, periods - 1u)` (`2` periods = `512` frames = `11.6 ms` at default `periodFrames = 256`, `periods = 3`) for playback `snd_pcm_sw_params_set_start_threshold()` (`period * prefillPeriods`), and `CodecGroup::prefill()` writes `periods - 1` silence periods ahead of the first computed block both at `start()` and after `-EPIPE` recovery.
  - Playback `sw_params` configures `snd_pcm_sw_params_set_silence_threshold(..., 0)` and `snd_pcm_sw_params_set_silence_size(..., boundary)`, matching stock `EP085_Main_R` (`0x0058eea0`) silence handling.
- **Memory Lock & Capture-Gap De-Click (`CodecGroup.h:88`, `CodecGroup.cpp:233, 246, 325-363`):**
  - `CodecGroup::start()` zeroes `lastCap_` and invokes `base::os::lockCurrentMemory()` (`mlockall(MCL_CURRENT)`) immediately before spawning the `Role::Audio` (`SCHED_FIFO 80`, `Core 1`) thread.
  - `CodecGroup::readCapture()` caches each input pair's final sample in `std::array<float, 4> lastCap_` and, whenever `avail < period` or `pcmReadi()` is short (`captureGaps_`), ramps smoothly from `lastCap_` to `0` over `kFade = 32` samples (`~0.73 ms`) rather than hard-zeroing the period boundary.
- **UI & Dual-Core `ForkJoin` Thread Topology (`src/app/Bootstrap.cpp:172-177, 295-303`, `src/base/threads/ThreadMap.cpp:156-160`, `src/app/EngineHost.cpp:59-87`):**
  - `Bootstrap.cpp` adopts `Role::Ui` (`Core 0`, `SCHED_OTHER nice -2`) off `Core 1` (`Role::Audio`, `SCHED_FIFO 80`), and when `dsp_threads != "0"` (default `"1"` on `>= 2` cores) spawns `Role::Dsp` (`Core 3`, `SCHED_FIFO 79`) via `EngineHost::startDspHelper()` so `TrackSlots` renders tracks `9..16` concurrently with `Core 1` (see [`01-module-dag-and-runtime.md` §2.1](./01-module-dag-and-runtime.md#21-dual-core-forkjoin-dsp-worker-core-1--core-3)).

---

## 2. `AnalogFilterSlot` (Prophet-6 `RED-01`, Clickless Crossfade & `PING LOOP`)

Implemented in `src/engine/afs/AnalogFilterSlot.h/.cpp` with topology wiring in `src/engine/Topology.h`, `src/app/EngineHost.cpp`, and `src/engine/Engine.cpp`, plus hardware controls in `src/platform/imx6/panel/AnalogBoard.h/.cpp`:

- **Routing Points & `AFS-006` Fallback Dip:** `Route::Master` (post master fader/limiter -> `MAIN OUT`), `Route::TrackPreFx`, and `Route::TrackPostFx`. Switching route/point (`!w.samePoint(cur_)`), connecting/disconnecting the loop, or running with `loopLatencyFrames_ == 0` (desktop / legacy unit tests) executes the click-free **`256`-sample dip** (`kDipSamples = 128` samples down, `switchPoint()` at zero, `128` samples up, `AFS-006`).
- **Latency-Primed Clickless Crossfade (`AudioTopology::analogLoopLatencyFrames`):**
  - `EngineHost::EngineHost()` (`src/app/EngineHost.cpp:42`) sets `config.topology.analogLoopLatencyFrames = 804` (`18.23 ms` Prophet-6 round-trip lag measured by `--dsi-probe v2`) when `analogLoop == true` (`0` otherwise), forwarded via `Engine::prepare()` (`src/engine/Engine.cpp:74`) to `AnalogFilterSlot::setLoopLatencyFrames()` (`src/engine/afs/AnalogFilterSlot.cpp:233-236`, clamped `[0, 65536]`).
  - When `loopLatencyFrames_ > 0` and both states use the live loop at the same routing point (`AnalogFilterSlot::crossfades()`), toggling `ACTIVE` runs a primed crossfade (`AnalogFilterSlot.cpp:308-382, 514-570`) instead of dipping:
    1. **`Xfade::Prime` (`ACTIVE` ON):** Primes for `primeLeft_ = (loopLatencyFrames_ + kBlockFrames + ExternalLoop::kSendFade + kBlockFrames - 1) / kBlockFrames` = `ceil((804 + 64 + 128) / 64) = 16` blocks (`1,024` frames — covering the `804`-frame physical lag, `64`-frame return input block latency, and `ExternalLoop::kSendFade = 128`-sample send fade-in). Dry audio passes uninterrupted while `FilterSend` ramps up over `128` samples via `ExternalLoop::scaleSend()`.
    2. **`Xfade::In` (`kCrossfadeSamples = 256`):** Once `primeLeft_ == 0 && mix_ == 0`, executes a `256`-sample linear dry↔wet blend (`out = dry * (1 - a) + wet * a`, `wet` inverted when `invertReturn`). On `Route::Master`, `dry` is the driven master; on track points (`TrackPreFx`/`TrackPostFx`), `dry` is the undriven track, `FilterSend` receives the track driven at `driveCur_`, and `driveBlend()` blends the master's drive gain from `DRIVE` to unity by `mixGain_[i]`.
    3. **`Xfade::Out` (`ACTIVE` OFF):** Executes a `256`-sample linear wet→dry crossfade while ramping `FilterSend` smoothly to `0` over `128` samples (avoiding a DC step into the resonant Prophet-6), stopping when `mix_ == 0 && sendLevel_ == 0`.
    4. **Mid-Transition Reversal (`steer()`):** Re-toggling `ACTIVE` mid-transition reverses from the current `mix_` and `sendLevel_` (`ON` during `Out` re-enters `Prime` while remaining wet fades out; `OFF` during `Prime` ramps `FilterSend` down to `0` while output stays dry).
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

### 3.5 `Ribbon` Dual `REPEAT` Mode, `RepeatZones` & `RepeatPriority` (`src/engine/mod/Ribbon.h/.cpp`, `src/model/RibbonLaw.h`)

- **Target Resolution (`Ribbon::repeatTargets()`, `src/engine/mod/Ribbon.h:164`, `src/engine/mod/Ribbon.cpp:275-286`):**
  - **`RepeatPriority::HeldFirst` (`0`, default) vs `RepeatPriority::ModeOnly` (`1`, `src/model/RibbonLaw.h:27-31`):**
    - Under `HeldFirst`, physically held pads (`held_ != 0`, in `PLAY`, `SLICE`, or `SCALE` pad modes) always take priority (`return held_`), preserving pad pressure velocity (`pressure_[ti] >= 0`, clamped `>= 1`), `SCALE` semitones (`semitones_[ti]`), and `SLICE` locks (`sliceMask_`, `sliceLock_[ti]`). When `held_ == 0`, it falls back to `ribbon.applyTo`.
    - Under `ModeOnly`, `repeatTargets()` skips the `held_ != 0` override and always routes directly via `applyTo_` (`ribbon.applyTo`):
      - `ApplyTo::HeldPads` -> `held_`
      - `ApplyTo::SelectedTrack` -> `1u << selected_`
      - `ApplyTo::AllTracks` -> `0xFFFFu` (all `16` tracks)
  - **Unheld Hit Synthesis & Flam Guard (`Ribbon.cpp:359-378`):** Unheld fallback targets skip the half-interval pad-hit flam guard (`! first && isHeld && sincePress_[ti] - kBlockFrames + hitFrame < 0.5 * interval`), emit nominal velocity `100` when the track has never been pressed (`velocity_[ti] > 0 ? velocity_[ti] : 100`), and clear `semitones = 0` and `locks = nullptr`.
- **Configurable `RepeatZones` (`src/model/RibbonLaw.h:20-25, 60-142`):**
  - **`RepeatZones::Four` (`0`, default):** `4` zones (`p / 32`): `1/4` (`1.0`), `1/8` (`0.5`), `1/16` (`0.25`), `1/32` (`0.125`); `ledMask()` illuminates 2 LEDs per zone (`3u << (2 * z)`).
  - **`RepeatZones::Six` (`1`):** `6` zones (`p * 6 / 128`, clamped `0..5`): `1/4` (`1.0`), `1/8` (`0.5`), `1/8T` (`1.0 / 3.0`), `1/16` (`0.25`), `1/16T` (`1.0 / 6.0`), `1/32` (`0.125`); `ledMask()` lights 1 LED on `0, 1, 4, 5` and 2 LEDs on triplet/adjacent zones `2, 3` (`z <= 1 ? (1u << z) : z == 2 ? (3u << 2) : z == 3 ? (3u << 4) : (1u << (z + 2))`).
  - **`RepeatZones::Eight` (`2`):** `8` zones (`p * 8 / 128`, clamped `0..7`): `1/2` (`2.0`), `1/4` (`1.0`), `1/8` (`0.5`), `1/8T` (`1.0 / 3.0`), `1/16` (`0.25`), `1/16T` (`1.0 / 6.0`), `1/32` (`0.125`), `1/64` (`0.0625`); `ledMask()` lights 1 LED per zone (`1u << z`).
- **Control Dispatch & Latch/Clear (`ControlId::RibbonRepeatZones` / `ControlId::RibbonRepeatPriority`):**
  - `UtilitySync::frame()` (`src/app/UtilitySync.cpp:32-33, 65-68`) and `Performer::setStripRepeatZones()` / `setStripRepeatPriority()` (`src/domain/Performer.cpp:105-123`) dispatch `ControlId::RibbonRepeatZones` and `ControlId::RibbonRepeatPriority` (`src/engine/bridge/EngineMsg.h:97-98`) through `EngineBridge::applyControl()` (`src/engine/bridge/EngineBridge.cpp:462-463`) to `Ribbon::setRepeatZones()` / `Ribbon::setRepeatPriority()` (`Ribbon.cpp:216-230`).
  - `Ribbon::stopRepeats()` (`Ribbon.cpp:288-296`) latches `stoppedRepeats_ = repeatTargets()`, clears `repeatActive_ = false` when `mode_ == Mode::Repeat && effectivePosition() >= 0`, and resets `deferred_ = catchUp_ = 0`; a fresh strip touch (`onStrip()` when `! contact_ && contact` at `Ribbon.cpp:149-150`) clears `stoppedRepeats_ = 0`.

### 3.6 Two-Stage Transport `STOP` Wiring (`Engine::stepTransport()` & `TransportStage::stopAction()`)

`Engine::stepTransport()` (`src/engine/Engine.cpp:488-504`) inspects `transport_.stopAction()` (`src/engine/transport/TransportStage.h:88`, backed by `Transport::stopEdge_` in `src/engine/transport/Transport.h:38-43, 90` and `src/engine/transport/Transport.cpp:123-144`) right after `transport_.process(ctx_, b)`:

| Stop Stage | `StopAction` Condition | Invoked Audio-Thread Actions | FX & Preview Tail Behaviour |
| :--- | :--- | :--- | :--- |
| **1st `STOP`** | `StopAction::Loops` (`Transport` was `Playing`/`Paused`/`PreCount`) | `sources_.stopPlayback(false)` (`src/engine/sources/SourceBank.cpp:95-109`: `sample_[i].stopPlayback(false)` -> `TrackVoice::stopPlayback(false)` `src/engine/voice/TrackVoice.cpp:77-83` `2 ms` / `88`-frame `fadeFrames_` fade of active head `main_` + clears `deferred_ = false`, plus `sample_[i].allNotesOff(0)`, `inst->allNotesOff(0)`, and `sink->allNotesOff(0)` across all `16` tracks); `sampling_.live().stopPlayback()` (`LiveState::Looping` -> `LoopPending`, `src/engine/taps/LiveSampler.cpp:149-156`); `ribbon_.stopRepeats()` (`Ribbon.cpp:288-296`). | **Preserves all FX insert/send/master tails** (`fx_.silenceAndClear()` omitted) and keeps `fading_[i]` instrument tails + `preview_` intact. |
| **2nd `STOP` (`FX-036`)** | `StopAction::All` (`TransportCmd::HardStop` or `STOP` while `state_ == State::Stopped`) | `sources_.stopPlayback(true)` (cuts all voices/notes as above and clears `fading_[i].fill(nullptr)`), `sampling_.live().stopPlayback()`, `ribbon_.stopRepeats()`, `fx_.silenceAndClear()` (`src/engine/fx/FxSlotBank.h:68`, `src/engine/fx/FxSlotBank.cpp:299-303`), and `preview_.stop()` (`src/engine/voice/PreviewVoice.h:25`, `2 ms` / `88`-frame fade). | **Hard silence:** immediately cuts every FX insert/send/master delay/reverb tail and stops browser/sample preview. |

### 3.7 Live `SLICE`-Mode Hit Recording (`Sequencer::onLiveHit` -> `EngineEvent::slice` -> `Recorder::onEvent`)

- **Audio-Thread Extraction (`src/engine/seq/Sequencer.h:46-51`, `src/engine/seq/Sequencer.cpp:143, 394-416`, `src/engine/EngineEvent.h:34`):**
  - `Sequencer::onLiveHit(const notes::NoteEvent& e, bool pitched)` accepts `NoteSource::Pad`, `NoteSource::Midi`, and `NoteSource::Repeat` hits. When `e.locks != nullptr`, bit `1u << static_cast<int>(model::LockSlot::Slice)` is set in `e.locks->mask`, and `e.locks->values != nullptr`, it reads `e.locks->values[kSliceSlot]` in `[-0.5f, base::kStepsPerPattern]`, rounds via `std::lround()` into `[0, 63]` (`base::kStepsPerPattern`), and stores it in `RecordPitch::slice`, copied by `Sequencer::push()` into `EngineEvent::slice` (`std::int8_t slice = -1`).
- **UI-Thread Persistence (`src/domain/Recorder.cpp:68-70`):**
  - `Recorder::onEvent()` checks `e.slice >= 0 && e.slice < base::kStepsPerPattern && track.type == model::TrackType::Sample` and executes `edit::SetStepLock(at, model::LockSlot::Slice, edit::SetStepLock::Lock{static_cast<double>(e.slice)})` on the recorded step alongside trig/velocity and optional `LockSlot::Pitch`.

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
