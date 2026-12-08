---
id: livesp16-atlas-02-audio-dsp-plugins
title: "LiveSP16 Atlas 02 — Audio Path, DSP, Built-In FX & External CLAP Plugin Hosting"
version: "0.2.0"
parent: "./INDEX.md"
status: active
date: "2026-12-08"
clean_room_policy: "INV-FW-03"
---

# 02 — Audio Path, DSP, Built-In FX & External CLAP Hosting

> **Parent Atlas:** [`INDEX.md`](./INDEX.md) · **Previous:** [`01-module-dag-and-runtime.md`](./01-module-dag-and-runtime.md) · **Next:** [`03-ui-screens-and-workflows.md`](./03-ui-screens-and-workflows.md)

---

## 1. Triple-SSI Bare-Metal ALSA Audio Path (`CodecGroup`)

All three i.MX6Q SSI buses lock to the shared `IC3502 CY2302SXI-1` master clock (`22.5792 MHz` -> `44,100 Hz`), yielding zero inter-codec sample clock drift across Main, Out 3–8, Phones, Line In, and Prophet-6 DSF send/return. Driven by **`CodecGroup`** (`src/platform/imx6/audio/CodecGroup.h/.cpp`) and configured in `src/platform/imx6/audio/Imx6AudioSystem.cpp` + `src/platform/imx6/boards/Sp16Board.h`:

| ALSA PCM Device | SSI & `QRT1001` Silicon | Direction & Format | Logical Port Mapping (`CodecMap`) | Mandatory Invariants |
| :--- | :--- | :--- | :--- | :--- |
| **`hw:ak4458audio,0`** | `SSI1` / `AUD4` (`IC5400 AK4458VN`, `0-0010`) | Playback, `16ch S16_LE` TDM256 (`44.1 kHz`) | Even slots only (`mainGain = 0.5f` / `-6 dB`): `MAIN = 12/14`, `OUT 3/4 = 8/10`, `OUT 5/6 = 4/6`, `OUT 7/8 = 0/2` (odd slots = `0`). | Opened first (blocking master pacing `Role::Audio`), closed last (`CodecGroup::stop()`, `CodecGroup.cpp:403-411`); remappable via `audio_map`. |
| **`hw:ak4452audio,0`** | `SSI2` / `AUD5` (`IC6600 AK4452` + `IC5203 AK5386VT` ADC) | Playback (`PHONES`) + Capture (`LINE IN`), `2ch S24_LE` (`phonesGain = 0.5f`) | `OutPort::Phones` + `AudioIO::in[0..1]` (`LINE IN` for `Thru`, `SamplingStage`, `AudioBeatSync`). | **Clock master (`CBM_CFM`)** for `SSI3`. **NEVER call `snd_pcm_link()`** (`DSI-DEADLOCK`, `imx-ssi.c:384`). Raw `S24_LE` (rejects `S32_LE` WAV container, `D3` resolved). |
| **`hw:ak4452audio,1`** | `SSI3` / `AUD6` (`IC6000 AK4452` + `IC6001 AK5386VT` ADC) | Playback (`FILTER SEND`) + Capture (`FILTER RETURN`), `2ch S24_LE` | `OutPort::FilterSend` (`sendGain = 0.5f`) + `AudioIO::in[2..3]` (`returnGain = 2.1672f`). | **Clock slave (`CBS_CFS`)** of `SSI2`. Unlinked; `CodecGroup::stop()` (`CodecGroup.cpp:403-411`) drops/closes strictly slave-first (`kSlaveFirstCloseOrder`): **`return_ -> send_ -> lineIn_ -> phones_ -> main_`** (`RED-09`). |

### 1.1 `CodecOptions`, NEON SIMD, `MMAP_INTERLEAVED` & Capture De-Click

- **Prophet-6 Unity Gain Calibration (`CodecGroup.h:44-46`, `Imx6AudioSystem.cpp`):**
  - `CodecOptions::sendGain = 0.5f` (`-6.02 dB`, `filter_send_gain` `[0.0, 1.0]`): reserves `6 dB` digital headroom before `toS24()` for `DRIVE > 0`.
  - `CodecOptions::returnGain = 2.1672f` (`2.0 * 1.0836`, `+6.70 dB`, `filter_return_gain` `[0.0, 4.0]`): fused directly into `io::unpackS24()` to undo both `-6.02 dB` send scaling (`× 2.0`) and the `-0.697 dB` physical Prophet-6 passband insertion loss measured by `--dsi-probe v2` at `DAC=4` (superseding upstream `399e516`'s uncompensated `2.0f`).
- **ARM NEON `CodecMap` (`src/platform/imx6/io/CodecMap.h/.cpp`):** Under `CODECMAP_NEON`, `packTdm()`, `packS24()`, and fused-gain `unpackS24()` process 4 frames per NEON iteration with scalar tails (`shared::toS16`/`toS24`/`fromS24`).
- **ALSA `MMAP_INTERLEAVED` & `audio.bufferSize` (`CodecGroup.cpp:152-216`, `Bootstrap.cpp`, `H-2`):**
  - `openPcm(..., bool tryMmap)` (`CodecGroup.cpp:152-216`) negotiates `SND_PCM_ACCESS_MMAP_INTERLEAVED` (`audio_mmap=1` default) and falls back cleanly via `snd_pcm_hw_params_any()` to `SND_PCM_ACCESS_RW_INTERLEAVED` (`[mmap]` vs `[rw]` in `CodecGroup::describe()`).
  - Without `audio_period` override, `Bootstrap.cpp` maps `audio.bufferSize` across `kBufferFrames[] = {64, 128, 256, 512}`, with `H-2` setting the `imx6` factory default to **`128x3`** (hardware-validated floor in `ADR-026` / [`sp16-hal`](../../../sp16-hal/README.md) extends down to `32` frames).
- **Silent `FILTER SEND` Gate, Prefill & De-Click (`CodecGroup.cpp:452-821`):**
  - Inside `CodecGroup::run()` (`CodecGroup.cpp:750-821`), `isPairSilent` + `sendWasSilent_` skip `packS24()` when `FilterSend` is identically zero while continuing `writeAux()` (`CodecGroup.cpp:582-657`) so `SSI3` clocks never stall; `writeMain()` (`CodecGroup.cpp:476-580`) handles direct-DMA TDM chunks and `-EPIPE` recovery. Aux PCM writes (`CodecGroup::writeAux()`, `:614-674`) handle `-EPIPE` underruns by preparing the device and prefilling `std::max(1, format_.periods - 2)` periods via `prefillStream(p, ...)` to prevent back-to-back aux underflows.
  - Playback `sw_params` (`CodecGroup.cpp:201-212`) configure `prefillPeriods = std::max(1u, periods - 1u)` (`start_threshold`), `silence_threshold = 0`, and `silence_size = boundary` (matching `EP085_Main_R` `0x0058eea0`); `prefill()` (`CodecGroup.cpp:452-474`) primes `periods - 1` silent periods ahead of playback, and `readCapture()` (`CodecGroup.cpp:659-748`) caches `lastCap_[4]` and applies a `32`-sample linear de-click fade on capture gaps (`captureGaps_`).

---

## 2. `AnalogFilterSlot` (Prophet-6 `RED-01`, Clickless Crossfade & Minimal-Delay Design)

Implemented in `src/engine/afs/AnalogFilterSlot.h/.cpp` with topology wiring in `src/engine/Topology.h`, `src/app/EngineHost.cpp` (`EngineHost.cpp:23-86, 114-172`), and `src/engine/Engine.cpp`, plus hardware controls in `src/platform/imx6/audio/AnalogLoop.h/.cpp`:

- **Routing Points & `AFS-006` Fallback Dip:** `Route::Master` (post master fader/limiter -> `MAIN OUT`), `Route::TrackPreFx`, and `Route::TrackPostFx` (plus `AfsTargetKind::Rack` hooks in `Engine::stepTracks()`). Switching routing points or running with `analogLoopLatencyFrames == 0` executes the `256`-sample click-free dip (`kDipSamples = 128` down, switch at zero, `128` up).
- **Latency-Primed Clickless Crossfade (`AudioTopology::analogLoopLatencyFrames = 804`):**
  - `EngineHost::EngineHost()` (`EngineHost.cpp:23-52`) configures `AudioTopology` (`analogLoopLatencyFrames = 804`, `18.23 ms` round-trip lag from `--dsi-probe v2`, and `invertAnalogReturn = true` on `imx6`, `EngineHost.cpp:40-46`), prepares `Engine` + `EngineBridge` + `domain::EngineSync` + `domain::PadTriggers`, and `EngineHost::process()` (`EngineHost.cpp:114-172`) maps device I/O pairs including desktop `sendPair_`/`returnPair_` loops and `SecondaryBridge` periods.
  - Same-point `ACTIVE` toggles execute `Xfade::Prime` (`ceil((804 + 64 + 128) / 64) = 16` blocks / `1,024` frames while `FilterSend` ramps up over `128` samples), then `Xfade::In` (`256`-sample dry↔wet blend, `-retL`/`-retR` inverted), and `Xfade::Out` (`256`-sample wet→dry fade + `128`-sample send ramp-down). Mid-transition toggles reverse smoothly via `steer()`.
- **Drive & `OVER` Lamp:** `driveGain(i) = 1 + 3*(i/1023)^2` (`0..+12.04 dB`, `100`-sample ramp); `OVER` triggers at `kOverThreshold = 1.7988709f` (`>= +5.1 dBFS`, held `0.5 s`).
- **`PING LOOP` (`ExternalLoop`):** Flushes `kFlushFrames = 2,176`, emits an `8`-sample `-20 dBFS` Hann burst (`0.1` peak), captures `4,096` frames, and cross-correlates in `512`-lag slices/block to expose `measuredLatency()` (`36`-sample net analog/codec lag + ALSA loop frames).
- **Minimal Indispensable Delay Policy (`ADR-026` Alignment):** `livesp16 v2` (`Mixer::prepare()`, `src/engine/mix/Mixer.h/.cpp`) **does not force artificial Mixer PDC delay rings** internally; instead `AnalogFilterSlot` exposes measured latency telemetry (`UiFeed::afsLatency`) while keeping the dry audio path at minimal hardware delay.
- **Hardware Controls (`Imx6AnalogLoop`):** Holds `GPIO5_IO05` (`pin 133`, `SEL_xDSF/THRU`) permanently at `0` (`ERR-11`: `1` = Factory Audio Test Mode), controls `GPIO5_IO06` (`pin 134`, `LMT_xOFF`), and drives `/dev/dac_spi4.0` (`DAC7811`, clamped `[4..3276]`) using the stock exponential LUT **`0x0085d450`** + **`50 ms` IIR anti-click slew** (`3 ms` tick, `alpha = 0.06f`, threshold `71.0f`, aligned with `sp16-hal` / `ADR-026`).

---

## 3. Core Two-Layer Multi-Rack Audio Engine, DSP & Sparse FX (`rt-lint.py = 0`)

The `two-layer` engine upgrades the legacy single-scene 34-slot signal flow into a concurrent **16-Rack Multi-Rack architecture** (`16` independent Racks x `16` Tracks, `16` RackBuses, Dual Global Send `A`/`B`, and a `462`-slot physical sparse FX pool), bounded by a deterministic 64-frame real-time budget and zero-allocation audio execution (`rt-lint.py = 0`).

### 3.1 Period Adapter, Thread Topology & 14-Step `Engine::processBlock()`

- **Period Adapter (`Engine::process()`, `src/engine/Engine.cpp:643-714`):** Slices variable ALSA/device periods (`64` / `128` / `256` / `512` frames) into fixed `base::kBlockFrames = 64` blocks (`1.45 ms` @ `44.1 kHz`). When `outPos_ == kBlockFrames`, `inFill_ == 0`, and remaining period frames `(io.frames - done) >= kBlockFrames` (`io.out != nullptr && numOut > 0`), `Engine::process()` activates the **zero-copy `directOut_` fast path** writing step-13 outputs straight into `io.out[c] + done`. Capture inputs (`inCollect_` / `inReady_`) are collected with a deterministic **1-block input delay** (`inFill_` swap at `kBlockFrames`).
- **Thread Topology (`EngineHost.cpp:69-86`, `src/engine/parallel/ForkJoin.h/.cpp`):** The pacing ALSA thread (`CodecGroup`, `Role::Audio`, `SCHED_FIFO` 80 on Core 1) pairs with an optional `ForkJoin` DSP worker (`EngineHost::startDspHelper()`, `Role::Dsp`, `SCHED_FIFO` 79 on Core 3) synchronized via futex `WaitWord` (`kSpinLoads = 4096`) with idle-skip when helper work is zero.
- **14-Step `Engine::processBlock()` (`src/engine/Engine.cpp:796-1398`):**
  1. **`drain` (`stepDrain`):** Invokes `EngineBridge::drain()` (`<= 512` messages/block).
  2. **`inputs` (`stepInputs`):** Latches `inReady_` into `BlockBuffers::inputs`; runs `SamplingStage::input` and `inputTap_` ring updates.
  3. **`MIDI in` (`stepMidiIn`):** `midi_rt::MidiStage::processIn` (notes, CCs, scene/pattern CC0+CC32, clock ticks, SPP).
  4. **`sync` (`stepTransport`):** Transport clock follower / `ProDjLink` / `AudioBeatSync` phase/tempo correction inside `transport_.process()`.
  5. **`transport` (`stepTransport`):** `TransportStage`, `ChainPlayer`, `Arranger`, `ScenePatternSwitcher`, and `GlobalVoicePool::setTempo()`. Computes the concurrent Multi-Rack gate **`emitMask = mixer_.audibleRackMask() & switcher_.playingRacksMask()`** (`Engine.cpp:881-891`), propagating `emitMask` to `sequencer_.setEmitRacksMask()`, `router_.setAudibleRacks()`, `voicePool_.setGatedRacksMask(~emitMask)`, and `midi_.setGatedRacksMask(~emitMask)`, while fading out newly gated edges smoothly via `voicePool_.fadeOutRack()` (`BUG-04a`).
  6. **`producers` (`stepProducers`):** `Ribbon` REPEAT quantization, `SamplingStage::schedule` / `LiveSampler`, `Sequencer::collect`, `PerfStage`, `Ribbon::collect` -> `NoteRouter::process` -> `SourceBank` / `GlobalVoicePool`.
  7. **`modulation` (`stepModulation`):** `LfoStage`, `MotionPlayer`, `Ribbon::publish`, `seq::applyFxLocks`, `ModMatrix::applyBlock`.
  8. **`MIDI out` (`stepMidiOut`):** `midi_rt::MidiStage::processOut` (MIDI/AS-1 tracks, bank/program, `ClockOut`).
  9. **`tracks` (`stepTracks`):** 2D Idle-Sleep check (`canFastIdleMultiRack()`), `FxSlotBank::beginBlock`, `SidechainGraph::beginBlock`, `StretcherBank::beginBlock`, `AnalogFilterSlot::beginBlock`, `GlobalVoicePool::prepareBlock`, Stage A `TrackSlots` (`processSingleRack` or `processMultiRack` under `ForkJoin` + `reapFinished()`), Stage B `Mixer::processRacks()` (Rack FX + Rack strips), and `DspBudgetGovernor::update()`.
  10. **`send` (`stepSend`):** `Mixer::processSend` across Dual Send A & Send B buses (`processSendChain` + return faders).
  11. **`master` (`stepMaster`):** Input monitor + Preview + Click (`aux`) -> `Mixer::processMaster` -> `SoftLimiter` -> `AnalogFilterSlot::processMaster` -> `SidechainGraph::endBlock()`.
  12. **`outputs` (`stepOutputs`):** `OutputRouterStage::process` (`MAIN`, `OUT 3-4/5-6/7-8`, `PHONES`, plus RackBus `OutAssign` routing).
  13. **`taps` (`stepTaps`):** `OutputRouterStage::output` (trim, mute-all), `AnalogFilterSlot::routeOutputs`, direct/buffered output copy, and `SamplingStage::capture` (recording / live-sampling ring).
  14. **`publish` (`publishFeed` + incremental `EventQueue`):** Stages push `EngineEvent`s to `EventQueue` as they occur, and `Engine::process()` accumulates meters (`accumulateFeed()`) and updates `SeqLock<UiFeed>`.
- **`EngineBridge`, `EngineSync` & Sample Streaming (`src/engine/bridge/EngineBridge.h:48-51`, `EngineBridge.cpp:358-412`, `EngineMsg.h:168-195`, `src/domain/EngineSync.cpp`, `src/app/SampleHost.cpp`, `src/services/library/SamplePool.h/.cpp`, `src/services/library/DiskStreamer.h/.cpp`):**
  - Lock-free transport queues: SPSC `msgs_` (`kMsgCapacity = 4096`), MPSC `notes_` (`kNoteCapacity = 256`), `RetireQueue` (`kRetireCapacity = 1024`), and `<= 32`-byte trivially copyable `EngineMsg` variants (`ParamMsg`, `LfoDestMsg`, `TransportCmd`, `SwitchMsg`, `RackMsg`, `FxMsg`, `ControlMsg`, `InstallMsg`).
  - `EngineBridge::drain()` (`EngineBridge.cpp:358-412`) executes `drainReleasedFx()` before and after a chronological **`postSeq_` merge-drain** (`kMaxPerBlock = 512`) between `msgs_` and `notes_`, guaranteeing same-block state edits and pad/MIDI hits preserve exact post ordering. When transport is playing (`e.transport().playing()`), `drain()` throttles structural scene installs (`InstallKind::Scene`) to a maximum of 2 per block (`sceneInstallsApplied >= 2`), deferring subsequent installs to later blocks to avoid RT drain overruns (`BUG-01`).
  - **`12` `InstallKinds` (`EngineMsg.h:168-182`):** `Scene`, `Pattern`, `Motion`, `Sample`, `SliceMap`, `CaptureHub`, `Chain`, `Arrangement`, `FxInstance`, `Instrument`, `Preview`, and `FxPlugin`.
  - **`domain::EngineSync` (`src/domain/EngineSync.cpp`):** Translates model edits (`ParamChange`, `FxMsg`, `RackMsg`, `SwitchMsg`, `InstallMsg`) into `EngineBridge` commands and `SampleHost` sync hooks.
  - **`SampleHost` / `SamplePool` / `DiskStreamer`:** `SamplePool::defaultLimitBytes()` enforces a **512 MiB** RAM resident cap on 32-bit `imx6` hardware (`4 GiB` on 64-bit hosts) with XXH64 content deduplication. Long native-rate 8/16-bit mono/stereo PCM files (`>= kDefaultThresholdFrames` = 60 s @ `44.1 kHz`) stream from disk via `DiskStreamer` (`Role::Stream` on Core 2) into hybrid pre-roll + lock-free SPSC `StreamRing` buffers.

### 3.2 Multi-Rack Sequencing, Voice Pool, Time-Stretch & Governor

- **`ScenePatternSwitcher` (`src/engine/seq/ScenePatternSwitcher.h/.cpp`):** Supports **3-scope quantized pattern switching** (`model::PatternScope`: `Global`, `Scene`, `Track`) across all 16 Racks and maintains `playingRacksMask_` (`0xFFFFu` default) for concurrent Rack playback.
- **`Sequencer::emitConcurrent()` (`src/engine/seq/Sequencer.cpp:491-595`):** Iterates all `kRacks = 16` Racks in a single block pass using per-rack `activeTrackPattern_` and pattern pass boundaries, skipping settled muted/unplayed Racks via the **Muted-Rack Zero-Cost Gate (`rackMutedAndSettled(r)`)** so gated Racks emit 0 `NoteEvent`s and steal 0 voices.
- **`NoteRouter::process()` (`src/engine/notes/NoteRouter.cpp:405-541`):** Sorts up to 256 events across 64 frames via **`O(n + 64)` stable counting sort**, enforces **rack-scoped choke groups** (`groups_[ri]`, preventing cross-choke across Racks), updates per-rack Ducker triggers (`duckMask_[ri]`, `duckFrame_[ri]`), and forwards live pad/MIDI/repeat hits to `Sequencer::onLiveHit()` (`LockSlot::Slice` recording).
- **`GlobalVoicePool` (`src/engine/voice/GlobalVoicePool.h/.cpp`):** Replaces legacy per-track voice ownership with a shared pool of **`48` pre-allocated stereo `TrackVoice` slots** (`base::kGlobalVoices`) paired with integrated **`AmpEnvelopeLanes<48>`** shared across all 16 Racks x 16 Tracks (`main_`/`tail_`/`cut_` heads, `2 ms` cut fades, `ScratchScrubber`). Implements deterministic **4-tier victim stealing** (`selectStealVictim()`: Tier 1 `inReleaseTail`, Tier 2 `isRackGated`, Tier 3 same `chokeGroup`, Tier 4 lowest `peakEnv` / oldest `triggerSeq`) and `ForkJoin`-safe **`deferredReap_` / `reapFinished()`** after worker join.
- **`StretcherBank` (`src/engine/voice/stretch/StretcherBank.h/.cpp`):** Manages **`24` pooled `TimeStretcher` lanes** (`kLanes = 24`) with lock-free `ObjectSwap<Set>` backend switching (`"wsola"` default, `"pvoc"`, `"none"` resample fallback), **`kMaxPrimesPerBlock = 2`** priming cap per 64-frame block, and `StretchGovernor` tier degradation.
- **`DspBudgetGovernor` (`src/engine/DspBudgetGovernor.h/.cpp`):** Monitors rolling per-block DSP load against a **`700,000`-cycle deadline (`1.45 ms` @ `44.1 kHz` Cortex-A9)** using **`80%` (`560,000` cycles) engage / `70%` (`490,000` cycles) release hysteresis** (`releaseHoldBlocks = 16`). When `dspHigh_` engages, it drops `softVoiceCap_` from `48` to **`32` (`base::kSoftVoiceCap`)** and activates `holdNewStretch()` to protect audio continuity.

### 3.3 2D Idle-Sleep, Dual-Mode `TrackSlots`, Two-Stage `Mixer`, Sparse `FxSlotBank (174/462)` & `SidechainGraph (83)`

- **2D Idle-Sleep (`Engine.cpp:951-957, 1058-1346`):** Tracks per-rack `sleepingRacks_` and per-track `sleepingTracks_[16]` (`kIdleSleepHoldBlocks` hysteresis against `kIdleSleepThreshold`). When all 16 racks are asleep and no voice pool, plugin/thru sources, mixer ramps, active FX, AFS keep-alive, block events, or scratch are active, `canFastIdleMultiRack()` skips `TrackSlots` and records a skipped `ForkJoin` worker.
- **Dual-Mode `TrackSlots` (`src/engine/mix/TrackSlot.h/.cpp`):**
  - **`activeRackCount == 1` -> `processSingleRack()` (`TrackSlot.cpp:152-204`):** Dispatches track-level Greedy LPT `ForkJoin` (`computeHelperPartition(trackCosts)`) across Core 1 (`Role::Audio`) and Core 3 (`Role::Dsp`).
  - **`activeRackCount >= 2` -> `processMultiRack()` (`TrackSlot.cpp:403-423`):** Dispatches rack-level Greedy LPT `ForkJoin` (`computeRackHelperPartition(rackCosts)`), executing `renderRackAllTracks()` with stack-local **`StageAScratch`** (`trackBuf`, `sendBuf`, `rackSendAccum`, `rackSendBAccum`, `gains`, `muteGain`) so parallel Rack workers never alias shared track scratch.
- **Two-Stage `Mixer` (`src/engine/mix/Mixer.h/.cpp`, `src/engine/mix/StripKernels.cpp` NEON `F32x4`):**
  - **Stage A (`stripTrackCell` -> `endTracksSingleRack` / `endTracksMultiRack`):** Processes `Source -> Track Insert Chain -> Pan -> Mute Ramp -> Pre-Fader Dual Send A/B Taps -> Fader` via NEON `F32x4` SoA strip kernels (`StripKernels.cpp`), summing into **`16` `RackBus` buffers (`b.rackBus[0..15]`)** plus Dual `Send A` / `Send B` accumulators.
  - **Stage B (`processRacks` / `stripRack` -> `endRacks`):** Runs Rack FX (`16 x 4` units) and RackBus strips -> `mainBus` + Dual `Send A/B` -> `processSend` (Send A + Send B return faders) -> `processMaster` (Master FX chain + Send returns + Input Monitor + Aux Preview/Click + `SoftLimiter` + Output Trim) -> `OutputRouterStage` (`MAIN`, `OUT 3-8`, `PHONES`, `FilterSend`, and `RackBus` `OutAssign` routing). `Mixer::processRacks` employs a `>= 2` active Rack FX unit gate (`waveActiveRackFx >= 2` / `activeRackFx >= 2`) before delegating to `ForkJoin`, bypassing helper thread synchronization overhead when <= 1 Rack FX unit is active (`BUG-05`).
- **Sparse `FxSlotBank` (`src/engine/fx/FxSlotBank.h/.cpp`, `src/engine/fx/FxSlotState.h`, `src/fx/EffectRegistry.cpp`):**
  - **Two-Space Logical / Physical Sparse Layout:** Maps **`174` logical slots** (`0..95`: `16` tracks x `6` inserts; `96..159`: `16` racks x `4` units; `160..163`: `Send A` x `4`; `164..167`: `Send B` x `4`; `168..173`: `Master` x `6`) onto **`462` physical sparse slots** (`0..383`: `64` pooled 6-unit track chains leased via `fxMap_[rack][track]`; `384..447`: `16` Rack buses x `4`; `448..451`: `Send A` x `4`; `452..455`: `Send B` x `4`; `456..461`: `Master` x `6`).
  - Bitset `sparseActiveSlotsMask_[8]` (`512 >= 462` bits) enables `O(active)` scanning via `std::countr_zero`.
  - **`24` Built-In Effects (`EffectRegistry.cpp:12-35`):** `AutoFilter`, `Chorus`, `Compressor`, `Distortion`, `Ducker`, `Flanger`, `GainTest`, `InsertDelay`, `LoFi`, `MasterLimiter`, `MultiDelay`, `MultiModeFilter`, `MultiReverb`, `None`, `ParametricEq`, `Phaser`, `Plugin` (CLAP FX wrapper, latency compensation up to `8,192` frames), `Reverb`, `Saturator`, `SendDelay`, `StudioComp`, `StudioEq`, `Utility`, and `VintagePitch`, supporting `FxInstances::OnDemand` (via `DevicePool` + `EngineBridge::prefetchFx`) or `AllTypes`.
- **`SidechainGraph` (`src/engine/fx/SidechainGraph.h/.cpp`):** Compiles a topological DAG across **`83` keyed bus sources** (`64` Track FX chains `0..63` + `16` Rack buses `64..79` + `Send A` `80` + `Send B` `81` + `Master` `82`) x **`3` taps** (`PostFader`, `PreFader`, `PostInsert`) = **`249` double-buffered stereo taps**. Sorts intra-tier acyclic waves across Tier A (Tracks), Tier B (RackBuses), and Tier C (Send -> Master), deterministically breaks self-edges/upstream/cycle back-edges onto `N-1`, validates routes via non-mutating iterative DFS over all `275` logical endpoints (`kLogicalNodes = 275`), and supports muted/ghost key masking (`setMutedMask`, `ghostKeyRacksMask`).

### 3.4 Live Sampling, `Ribbon` Dual `REPEAT` & Two-Stage `STOP`

- **Live Sampling & `SLICE` Recording (`src/engine/seq/`, `src/engine/taps/`):** `LiveSampler` & `SamplingStage` provide quantized threshold/loop sampling with an `InputStage` soft limiter. `Sequencer::onLiveHit()` extracts `LockSlot::Slice` (`[0, 63]`) into `EngineEvent::slice`, and `domain::Recorder::onEvent()` persists `edit::SetStepLock(at, LockSlot::Slice, ...)` on the recorded step.
- **`Ribbon` Dual `REPEAT` (`src/engine/mod/Ribbon.h/.cpp`):** `RepeatZones` (`Four`: `1/4..1/32`, `Six`: `+ 1/8T, 1/16T`, `Eight`: `1/2..1/64`) and `RepeatPriority` (`HeldFirst` vs `ModeOnly`, targeting `ApplyTo::HeldPads`, `SelectedTrack`, `AllTracks`).
- **Two-Stage `STOP` (`Engine.cpp:859-876`):**
  - **1st `STOP` (`StopAction::Loops`):** `SourceBank::stopPlayback(false)` (`2 ms` / `88`-frame fade), `LiveSampler::stopPlayback()`, `Ribbon::stopRepeats()`, **preserving FX tails and `GlobalVoicePool`**.
  - **2nd `STOP` (`StopAction::All`, `FX-036`):** `SourceBank::stopPlayback(true)`, `GlobalVoicePool::hardStop()`, `LiveSampler::stopPlayback()`, `Ribbon::stopRepeats()`, `FxSlotBank::silenceAndClear()`, `SidechainGraph::clear()`, and `PreviewVoice::stop()`.

---

## 4. External CLAP Plugin Host (`src/plugin/`, `sp16plugins` SPEC 0.2), Presets (`src/presets/`) & Secondary Audio (`src/audio/`)

> **Important `v0.2.0` Architecture Fact:** `livesp16` **`v0.2.0`** hosts **external CLAP plugins** (`third_party/clap`, `0% JUCE`, zero `LV2`/`liblilv`, zero embedded Zynthian catalogs) conforming to **[`sp16plugins` SPEC 0.2](../sp16plugins-compliance.md)** across both `PLUGIN` tracks (`track.plugin`) and FX slots (`fx.pluginSelect`), paired with unified preset storage in `src/presets/`. In `dist/livesp16-atlas/index/livesp16-ui-and-params-map.json`, `zynCatalog` reports `pluginsCount: 0`, `pagesCount: 0`.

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

### 4.2 Secondary Audio Devices & Drift Control (`src/audio/` & `EngineHost.cpp:114-172`)

`audio::DeviceManager` (`src/audio/DeviceManager.h/.cpp`), `RoutingMatrix`, `MasterRateConverter`, and `audio::bridge::SecondaryBridge` (`DriftController` + `MirroredRing` + `BridgeSet`) integrate external USB class-compliant audio interfaces or desktop cards asynchronously with the master `44,100 Hz` engine clock inside `EngineHost::process()` (`EngineHost.cpp:114-172`, via `bridges_` `beginPeriod()`, `collectInputs()`, and `endPeriod()`) using lock-free drift tracking and ASRC (`dsp::Asrc`).

---

## 5. Verified Hardware Defects & Remediation Ledger (`PR-D0` — SHIPPED in PR #47 `641dd2e7`)

Hardware telemetry captured on target `imx6` (`two-layer @ 26051923`) recorded **`88` XRUNs in `128x3`** and **`3` XRUNs in `64x3`**, isolating five verified defects. All five defects plus codec aux underflow hardening were remediated and **SHIPPED in PR #47 (`641dd2e7`)**:

| Defect ID | Verified Source Locations | Root Cause & Hardware Symptom | Remediation & Implementation Details (SHIPPED in PR #47 `641dd2e7`) |
| :--- | :--- | :--- | :--- |
| **`BUG-01`** | `src/edit/Commands.cpp`, `src/domain/SceneOps.cpp`, `src/domain/EngineSync.cpp`, `src/engine/bridge/EngineBridge.cpp` | `SetRackBus` and `SetTrackPattern` emitted `Structure::Scene`, causing `EngineSync` to re-sync **49 messages/tick**; bursts overflowed `EngineBridge::RetireQueue` (`1024`), stalling RT drain and producing Rack volume zipper cracks and XRUNs. | **SHIPPED (`641dd2e7`):**<br>• Added targeted structural change kinds `Structure::RackBus` and `Structure::TrackPattern` in `src/edit/ChangeSet.h`.<br>• `SetRackBus` now emits `Structure::RackBus` and `SetTrackPattern` emits `Structure::TrackPattern`.<br>• `EngineSync::apply` handles `Structure::RackBus` directly via `bridge_.setRackBus()` with zero scene rebuilds.<br>• `EngineBridge::drain()` playing throttle: during active playback (`e.transport().playing()`), `drain()` limits `InstallKind::Scene` applications to `<= 2` per block, deferring further scene installs to avoid RT overruns. |
| **`BUG-02`** | `src/engine/voice/GlobalVoicePool.cpp`, `src/engine/voice/GlobalVoicePool.h` | `GlobalVoicePool::trigger()` lacked per-`(rack, track)` monophonic `PLY-042` fade handoff, and `selectStealVictim()` + render switched `peakEnv` from envelope gain to instantaneous block peak at `activeCount_ >= softVoiceCap_ - 4`, stealing mid-playback quiet valleys and leaking cross-track tails. | **SHIPPED (`641dd2e7`):**<br>• Enhanced `GlobalVoicePool::trigger()` with 7-arg overload supporting `reusedSameTrack` and `crossTrackSteal`.<br>• Same-track slot reuse retains previous envelope gain (`tailGain = slotUsesEnv_[idx] ? envelopes_.currentGain(slot) : 1.0f`).<br>• Cross-track steal explicitly resets voice, stretch lane, and envelope before re-assigning.<br>• Replaced abrupt instantaneous peak switching with smoothed exponential-decay envelope tracking: `heldPeak = std::max(audioPeak, m.peakEnv * 0.992f)` and `m.peakEnv = slotUsesEnv_[idx] ? std::max(heldPeak, envelopes_.currentGain(i) * 0.25f) : heldPeak`. |
| **`BUG-03`** | `src/engine/fx/FxSlotBank.h`, `src/engine/fx/FxSlotBank.cpp`, `src/engine/Engine.cpp` | `updateActiveBitPhysical()`, `projectFocusedActiveMask()`, and `processTrackChain()` performed non-atomic RMW updates on shared `sparseActiveSlotsMask_` / `activeSlotsMask_` and invoked `releaseTrackChain()` inside parallel `ForkJoin` worker threads. | **SHIPPED (`641dd2e7`):**<br>• Introduced `FxSlotBank::setParallelProcessing(bool)` and `commitParallelSlotUpdates()`.<br>• In parallel mode, `processSlotUnit()` records slot touches into `parallelTouched_` and flags `hasParallelUpdates_` without mutating shared bitmasks.<br>• Chain releases during parallel execution are staged in `parallelChainRelease_`.<br>• `Engine::stepTracks()` calls `commitParallelSlotUpdates()` at single-threaded join boundaries immediately after `slots_.processMultiRack()` and `mixer_.processRacks()`. |
| **`BUG-04a`** | `src/engine/voice/GlobalVoicePool.h/.cpp`, `src/engine/Engine.cpp` | `releaseRack()` called `stop()` followed immediately by `freeSlot()`, causing hard audio cuts on pattern/scene switches. | **SHIPPED (`641dd2e7`):**<br>• Added `GlobalVoicePool::fadeOutRack(int rack, int frame)` which applies `voices_[idx].stop(f, TrackVoice::kFadeMs)` + `envelopes_.kill(i, f)` and marks `m.inReleaseTail = true` for natural reaping.<br>• `Engine::stepTransport()` uses `fadeOutRack()` when updating `gatedEdges`. |
| **`BUG-04b`** | `src/engine/voice/GlobalVoicePool.cpp` | `MasterTempo` `Start::Deferred` allowed `AmpEnvelope` to consume block frames before audio started rendering. | **SHIPPED (`641dd2e7`):**<br>• `GlobalVoicePool::renderTrack()` checks `if (slotUsesEnv_[idx] && ! v.deferred()) envelopes_.process(i, ...)` so deferred voices hold envelope progression until start. |
| **`BUG-04c`** | `src/app/SampleHost.h`, `src/app/SampleHost.cpp` | Failed `installSample()` calls on engine queue overflow were dropped without retry, leaving tracks silent until manual reload. | **SHIPPED (`641dd2e7`):**<br>• Added `std::bitset<base::kScenes * base::kTracks> pendingInstall_` in `SampleHost`.<br>• Failed installs set the bit; `SampleHost::frame()` retries pending installations each tick until success. |
| **`BUG-04d`** | `src/engine/notes/NoteRouter.cpp` | `NoteRouter::muted()`, `isStepsMuted`, and `applyLocks()` checked `r == scene_` only, bypassing mixer mute/lock synchronization for background racks 1–15. | **SHIPPED (`641dd2e7`):**<br>• Extended `NoteRouter` with full 16-rack parity: `mixer_->stepsMuted(r, t)`, `mixer_->applyLocks(r, t, e.locks, e.frame)`, and `trackUnmutedByMixer` check across all racks `r`. |
| **`BUG-05`** | `src/engine/mix/Mixer.cpp` | Unconditional `ForkJoin` dispatch in `Mixer::processRacks()` incurred thread synchronization spin overhead even when zero or one Rack FX slot was active. | **SHIPPED (`641dd2e7`):**<br>• Gated `ForkJoin` helper partition on `>= 2` active Rack FX units (`waveActiveRackFx >= 2` / `activeRackFx >= 2`); runs inline on master thread when <= 1 unit is active. |
| **`CODEC-AUX`** | `src/platform/imx6/audio/CodecGroup.cpp` | Aux PCM (`SSI2`/`SSI3`) `-EPIPE` recovery re-prepared without priming buffer periods, leading to consecutive xruns. | **SHIPPED (`641dd2e7`):**<br>• `CodecGroup::writeAux()` prefills `std::max(1, format_.periods - 2)` periods with `prefillStream(p, ...)` upon `-EPIPE` recovery before resuming writes. |
