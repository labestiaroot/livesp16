# ADR-DSP-LIFECYCLE: 5-State DSP Lifecycle, Domain-Calibrated Silence SSOT, Isolated Pre-Listening, and Hybrid DriftOS XY FX Port

- **Status:** Accepted (Wave 0 Inception & Spec-First Contract — PR-1 through PR-4)
- **Date:** 2026-12-14
- **Baseline:** `two-layer@d7f85090` (PR-P0 `#72`)
- **Author:** Chief Architect (`chief-architect`, Tier S)
- **Companion Spec:** [SPEC-TO-TEST-MATRIX-DSP-STABILITY.md](./SPEC-TO-TEST-MATRIX-DSP-STABILITY.md)
- **Related ADRs:** [ADR-TWL-05-multi-rack-concurrent-engine.md](./ADR-TWL-05-multi-rack-concurrent-engine.md), [ADR-TWL-08-rt-lockfree-seqlock-and-blocking-ci-gates.md](./ADR-TWL-08-rt-lockfree-seqlock-and-blocking-ci-gates.md)

---

## 1. Context and Architectural Problem

Following `PR-P0 #72` (`d7f85090`), SP16:LIVE stabilized single-edge muted-rack clearing, Send-A/Master idle-sleep gating, and `CodecGroup::writeMain` anti-spin recovery. Audit of the full signal chain across `src/fx/`, `src/engine/`, `src/platform/imx6/audio/`, and the `DriftOS` XY FX / `phonesAux` prototype reveals five remaining systemic hazards that prevent deterministic 4-rack embedded stability and low-CPU idle sleep on the `TORAIZ SP-16` (`i.MX6Q` / `AK4458` / `AK4452`):

1. **Fragmented Sleep Flags & Non-Atomic Sleep Edges:** Idle, sleep, mute, and kill state are scattered across `FxProcessor` (`tailSleeping_`, `idle_`, `bypass_`, `disabled_`, `killPhase_`), `Mixer` (`sendASleeping_`, `sendBSleeping_`, `masterFxSleeping_`, `busyRamps_`, `busySendBRamps_`, `unsettledMutes_`), and `Engine` (`sleepingTracks_`, `sleepingRacks_`, `mutedClearedRacks_`) without a unified single-edge state machine, leaving stale meters, non-null sidechain taps, 1-block-stale `afs_.keepAliveRacksMask()`, and missed `canFastIdleMultiRack` opportunities.
2. **Inconsistent Silence Detection (`== 0.0f` vs `-90 dBFS` vs `S24_LE` `-120 dBFS`):** `OutputRouterStage.cpp:23-31` and `CodecGroup.cpp:125-150` still use scalar `!= 0.0f` loops instead of a single vectorized `dsp::isSilentBelow` helper; `OutputRouterStage.cpp:208-213` writes non-null silent pointers to `b.port`; `FxProcessor.cpp:386-404` contains a peak-scan blind spot when `tailSleeping_` is set with `!needPeaks` and masks `NaN` inside `std::max(0.0f, NaN)`; and `S24_LE` Phones (`AK4452` 1 LSB = `-138.5 dBFS`) lacks `-120 dBFS` headroom protection separate from `S16_LE` Main (`AK4458` 1 LSB = `-90.3 dBFS`).
3. **CLAP Sleep-Clear Hazard:** `FxProcessor::clearBehindMute` (`FxProcessor.cpp:269-286`), `killStep` (`306-323`), and sleep transitions currently invoke `FxShell::clearNow()` unconditionally even on `isPluginEffect` (`CLAP` `Plugin`), violating CLAP lifecycle rules where `clearOnNextActivation()` deferral is mandatory.
4. **Pre-Listening Contamination (`PreviewVoice` -> `b.master`) & Headphone/Disk Hardening:** `Engine::stepMaster()` (`Engine.cpp:1579-1596`) sums browser preview unconditionally into `b.aux`, forcing preview into `b.master`, waking `Mixer::processMaster`, `AFS`, and resampling taps; `PreviewVoice::install()` (`PreviewVoice.cpp:24-68`) truncates active fades on rapid preview changes (`endHead(fading_)`) and omits SPSC/`kBlockFrames <= 64` assertions; and `HeadphoneRouter` retains legacy `F209` `quirk_`/`stuck()` lockout and lacks `-120 dBFS` idle sleep.
5. **XY FX Insertion & Memory Overhead (`~5.2 MB` vs `~705 KB` Hybrid):** Porting `DriftOS` `Mixer::Hooks::xyFx` naively allocates `~5.2 MB` unconditionally (10 s looper ring + 4 s dual delay + reverb workspace) even when unused, and must be ordered strictly relative to `AnalogFilterSlot` (`804`-frame primed crossfade) and tracked inside `DspBudgetGovernor`.

This ADR seals the mandatory contracts across **PR-1**, **PR-2**, **PR-3**, and **PR-4**.

---

## 2. Decision 1 — 5-State DSP Lifecycle Machine

Every DSP processing unit (Track slot, Rack bus, FX slot in `FxProcessor`, Send A/B bus, Master bus, `HeadphoneRouter`, and `XyFx` hook) operates under one logical **5-State DSP Lifecycle Machine**: `OFF`, `SLEEPING`, `ACTIVE`, `DRAINING`, and `MUTED/BYPASSED`.

```mermaid
stateDiagram-v2
    [*] --> OFF
    OFF --> ACTIVE : "Install/enable with input >= thresh or ramp/trigger"
    OFF --> SLEEPING : "Pre-warmed/enabled on silent bus (zeroed, taps=nullptr)"
    ACTIVE --> DRAINING : "Input < domainThresh and no triggers/ramps/keepAlive"
    DRAINING --> ACTIVE : "Input >= domainThresh or trigger/ramp (0-sample wake)"
    DRAINING --> SLEEPING : "Single edge silentBlocks == holdout (clear + zero meters + nullptr taps)"
    SLEEPING --> ACTIVE : "Input >= domainThresh or trigger/ramp/keepAlive (0-sample same block)"
    ACTIVE --> MUTED_BYPASSED : "Mute / Bypass / killPhase=1 engaged (ramp down)"
    DRAINING --> MUTED_BYPASSED : "Mute / Bypass / killPhase=1 engaged"
    SLEEPING --> MUTED_BYPASSED : "Mute / Bypass toggled while sleeping"
    MUTED_BYPASSED --> ACTIVE : "Unmuted/unbypassed with active input or tail (0-sample wake)"
    MUTED_BYPASSED --> SLEEPING : "Ramp settled -> safe clear behind mute (killPhase=2)"
    ACTIVE --> OFF : "Uninstalled / kNone / bus disabled"
    DRAINING --> OFF : "Uninstalled / kNone / bus disabled"
    SLEEPING --> OFF : "Uninstalled / kNone / bus disabled"
    MUTED_BYPASSED --> OFF : "Uninstalled / kNone / bus disabled"
```

### 2.1 Explicit Mapping onto Existing Engine, Mixer, and FX State Flags

The canonical 5 states map deterministically onto live state flags without duplicating ownership:

| Logical State | `FxProcessor` (`src/fx/FxProcessor.h`) | `Mixer` Buses (`src/engine/mix/Mixer.h`) | `Engine` Tracks & Racks (`src/engine/Engine.h`) |
| :--- | :--- | :--- | :--- |
| **`OFF`** | `disabled_ == true \|\| !hasInstance(cur_) \|\| curType == None` | Bus routing unlinked / `Master` output pool absent | Rack inactive (`activeRacksMask` bit `0`) or track unassigned |
| **`MUTED/BYPASSED`** | `bypass_ == true \|\| killPhase_ == 1` (closing to `Closed`) or `killPhase_ == 2` (cleared behind mute while signal present) | `(mute_ & trackBit) != 0` with `unsettledMutes_` settling -> settled | `mutedClearedRacks_` bit `ri` set after mute ramp settled (`Mix::settledMuteMask`) |
| **`ACTIVE`** | `!disabled_ && !bypass_ && killPhase_ == 0 && !tailSleeping_` with `!canMonitorTail(ctx)` or `peak >= thresh` or `!haveSilentTriggers` | `!sendASleeping_` / `!sendBSleeping_` / `!masterFxSleeping_`, or active input, or `!idle()` ramps (`returnRamp_`, `returnBRamp_`, `masterRamp_`, `trimRamp_`, `busyRamps_`, `busySendBRamps_`, `unsettledMutes_`) | Bit set in `emitRacksMask_` or active voices / pending ramps / `afs_.keepAliveRacksMask()` / `ghostRacks`; `!sleepingTracks_[ri]` |
| **`DRAINING`** | `!tailSleeping_` and input `< kIdleSleepThreshold` and `1 <= silentBlocks_ < tailHoldoutBlocks()` (`silentBlocks_ >= 1`) | Bus input silent `< thresh`, ramps idle, waiting `holdBlocks < kIdleSleepHoldBlocks` (`4`) or FX tail holdout before sleep-edge flip | Track `1 <= idleBlocks_[ri][t] < kIdleSleepHoldBlocks` (`4`); `!sleepingTracks_[ri]` bit set |
| **`SLEEPING`** | `tailSleeping_ == true && idle_ == true` (after `silentBlocks_ >= tailHoldoutBlocks()`); `clearNow()` (non-CLAP) or `clearOnNextActivation()` (CLAP) | `sendASleeping_ == true`, `sendBSleeping_ == true`, `masterFxSleeping_ == true`, all associated ramps idle, `storeMeter(0)`, taps `nullptr` | `(sleepingTracks_[ri] & bit) != 0`, `(sleepingRacks_ & rbit) != 0`, `afs_.keepAliveRacksMask()` bit `0`, `ghostRacks` bit `0` |

*Required debug helper (`#if !defined(NDEBUG) || defined(APP_RT_CHECKS)`):* `dspLifecycleState(...)` pure observer returning `enum class DspLifecycleState : std::uint8_t { Off, Sleeping, Active, Draining, MutedBypassed }` for assertions and test verification.

### 2.2 Single-Edge Transition Invariants & Debug Transition Asserts

1. **Single-Edge Sleep Execution:** Every `DRAINING -> SLEEPING` transition fires its side effects **exactly once** on the transition edge (`wasAwake && nowSleeping`). Re-entering `SLEEPING` on a subsequent already-sleeping block is a no-op.
   - *Debug Assert:* Sleep cleanup helpers (`onRackSleep`, `onSendSleep`, `onMasterSleep`, `onFxTailSleep`) MUST assert `assert(wasAwake && "sleep-edge cleanup invoked twice without wake")` under `APP_RT_CHECKS` / debug builds.
2. **Prohibited Direct Edges:**
   - `SLEEPING -> DRAINING` is **forbidden** (`assert` on any transition entering `DRAINING` directly from `SLEEPING`). Every non-silent wake or ramp change enters `ACTIVE` first.
   - `MUTED/BYPASSED` clearing (`clearBehindMute`, `killStep` at `FxProcessor.cpp:269-286, 306-323`, or `mutedClearedRacks_`) MUST NOT execute until its crossfade/mute ramp has settled (`kill_.state() == Closed`, `unsettledMutes_ == 0`). *Debug Assert:* `assert(rampSettled)` before clearing FX/rack state behind mute.
   - `OFF` slots MUST never publish non-zero meters or non-`nullptr` audio/sidechain taps (`assert` in `Engine` / `Mixer` tap publishers).
3. **Ramp-Settling Exclusion Before Sleep:** No Track, Rack, Send A/B, Master, or Output channel may transition to `SLEEPING` while any lane ramp (`busyRamps_`, `busySendBRamps_`, `unsettledMutes_`, `returnRamp_`, `returnBRamp_`, `masterRamp_`, `trimRamp_`, `HeadphoneRouter` ramps) is non-idle. While silent input coincides with active ramps, the node remains `ACTIVE` solely to drive `finishLanes` / ramp convergence to target; on the block all ramps become `idle()`, it transitions deterministically into `DRAINING` / `SLEEPING`.

---

## 3. Decision 2 — Domain-Calibrated Silence SSOT & `nullptr` Channel Contract

### 3.1 Single Source of Truth Constants & Helper (`src/base/Limits.h` + `src/dsp/`)

All silence thresholds are centralized in `src/base/Limits.h` (`FxProcessor.h:67` `kSilentTailThreshold` unified onto `base::kIdleSleepThreshold`):

| Constant (`base::`) | Exact Value | dBFS Equivalent | Hardware / Format Rationale |
| :--- | :--- | :--- | :--- |
| **`kIdleSleepThreshold`** | `3.16227766e-5f` | **`-90.0 dBFS`** (`10^(-90/20)`) | **`S16_LE` Main (`AK4458`)** (`1 LSB = -90.3 dBFS`, 8x TDM256), **Send A/B**, **Master**, **Track/Rack float tails**, `XyFx` tails |
| **`kPhonesSleepThreshold`** | `1.0e-6f` | **`-120.0 dBFS`** (`10^(-120/20)`) | **`S24_LE` Phones / Cue (`AK4452`)** (`1 LSB = -138.5 dBFS`); prevents truncating `-91..-119 dBFS` headphone decay audible on high-sensitivity IEMs |
| **`kDenormalThreshold`** | `1.0e-30f` | `-600 dBFS` | Branchless subnormal + non-finite flush threshold in DSP inner loops |
| **`kIdleSleepHoldBlocks`** | `4` | `~5.8 ms` @ `44.1 kHz` | Mandatory silent holdout blocks (`4 * 64 = 256` frames) before `DRAINING -> SLEEPING` |

### 3.2 Vectorized `dsp::isSilentBelow` Contract

1. **Canonical Scalar Predicate:** `[[nodiscard]] inline bool dsp::isSilentBelow(float peakAbs, float threshold) noexcept`:
   ```cpp
   // NaN / +Inf / -Inf are NEVER silent (fixes std::max(0.0f, NaN) == 0.0f masking).
   return std::isfinite(peakAbs) && peakAbs < threshold;
   ```
2. **Canonical Block / Pair Helpers:** `dsp::isBlockSilentBelow(const float* samples, int n, float threshold)` and `dsp::isPairSilentBelow(const float* l, const float* r, int n, float threshold)`:
   - `nullptr` channel input immediately counts as silent (`return true` for `nullptr` channel without reading memory).
   - Scans non-null channels using vectorized **`dsp::vec::peakAbs(samples, n)`** PLUS finite verification (SIMD bit-reduction or IEEE finite-mask check so a `NaN` anywhere in the 64-frame block can NEVER be dropped by SIMD max horizontal reduction and NEVER passes `isSilentBelow`).
   - Returns `dsp::isSilentBelow(peakAbs, threshold)`.
3. **Elimination of Scalar `== 0.0f` Loops:**
   - Replace `isPairSilent` in `src/engine/mix/OutputRouterStage.cpp:23-31` (`l[i] != 0.0f || r[i] != 0.0f`) with `dsp::isPairSilentBelow` calibrated per output bus (`base::kIdleSleepThreshold` `-90 dBFS` for `Out12..Out78` / `Mono1..8`, `base::kPhonesSleepThreshold` `-120 dBFS` for `Phones`).
   - Replace `isPairSilent` and `isLogicalSilent` in `src/platform/imx6/audio/CodecGroup.cpp:125-150` (`!= 0.0f`) with the unified `nullptr` fast-path + `dsp::isPairSilentBelow` (`base::kIdleSleepThreshold` `-90 dBFS` on `MAIN` `S16_LE` logical channels, `base::kPhonesSleepThreshold` `-120 dBFS` on `PHONES` and `SEND` `S24_LE` pairs).

### 3.3 Unified `nullptr` Channel Semantics (`OutputRouterStage` <-> `CodecGroup`)

```
OutputRouterStage::output()                     CodecGroup::writeMain / writeAux / writeGatedAux
  - Peak scan via dsp::vec::peakAbs               - Fast-path: l == nullptr && r == nullptr -> skip scan,
  - Silent (< domainThresh) && ramps idle:          write zero TDM slots / zero S24 words (0 SIMD reads)
      b.port[ch] = nullptr   (Main/Out3..8)       - Non-null fallback (direct callers / active signal):
      b.phones   = {nullptr, nullptr}               run dsp::isBlockSilentBelow(ptr, n, domainThresh):
  - Never publish pointer to silent zero buffer     * MAIN S16_LE : -90 dBFS (kIdleSleepThreshold)
    when channel is in SLEEPING / silence           * PHONES/SEND S24_LE : -120 dBFS (kPhonesSleepThreshold)
                                                  - Preserve writeMain 1-recovery anti-spin bound
```

- **Prohibition:** `OutputRouterStage.cpp:208-213` currently writes `b.port[2*port] = l` even when silent; under this contract, if channel/pair peak `< domainThresh` and pair ramps are `idle()`, `OutputRouterStage` MUST publish **`nullptr`** to `b.port[2*port]` / `b.port[2*port+1]` and `b.phones.l` / `b.phones.r`.
- **Single Channel Handling:** Independent TDM slot pairing (`Out1-2..Out7-8` / `Mono 1..8`) preserves independent per-channel `nullptr` semantics (`CodecMap::packTdm` already encodes any `nullptr` slot as bit-exact `0` while packing a non-null sibling slot cleanly).

### 3.4 Branchless Denormal Sanitization & Audio-Thread Hardware FPU Assert

1. **Branchless Sanitization (`StripKernels` / `dsp::vec`):** All audio buffer sanitizers (`StripKernels::sanitizeVec`, `StripKernels::sanitizeAndMeter`, `TrackSlot`, `Engine::sanitizedPeak`) operate branchlessly via bitwise mask / SIMD `abs >= kDenormalThreshold && finite` conditional select, flushing subnormals (`|x| < 1e-30f`) and non-finite `NaN`/`Inf` to `+0.0f` with zero per-sample data-dependent branches.
2. **Audio-Thread Entry Hardware Flag Invariant:**
   - `base::os::enableFlushToZero()` (`src/base/os/posix/Fpu.cpp:20-23`, setting ARMv7 `FPSCR.FZ | FPSCR.DN`, bitmask `0x03000000u`, hardware truth `0x63000010`, and x86_64 `MXCSR.FTZ | MXCSR.DAZ`, `0x8040u`) MUST be invoked on both the primary RT audio thread AND all `ForkJoin` audio worker threads (`src/engine/parallel/ForkJoin.cpp`).
   - On audio-thread / `ForkJoin` worker entry in debug / `APP_RT_CHECKS` builds, verify with an explicit non-allocating assertion (`assert((readArmFpscr() & 0x03000000u) == 0x03000000u)` on ARMv7, matching `FPSCR.FZ|DN == 0x63000010` semantics; `MXCSR` `FTZ|DAZ` check on x86_64).

---

## 4. Decision 3 — Zero-Latency Wake & CLAP-Safe Clear-on-Sleep

### 4.1 Zero-Latency Wake (`SLEEPING -> ACTIVE`)

When any node in `SLEEPING` receives:
- an input sample/block whose non-finite-safe peak is `>= domainThresh` (`-90 dBFS` or `-120 dBFS`), OR
- an active note/voice/trigger event (`triggerMask != 0` / rendered voice), OR
- an unsettled ramp (`!idle()`) or `AFS` keep-alive demand,

the node MUST transition `SLEEPING -> ACTIVE` **before executing the audio block** and render its output inside **that exact same 64-frame block** (**0 samples wake latency**; zero faded-in missed transient).

### 4.2 CLAP-Safe Clear-on-Sleep (`clearNow()` vs `clearOnNextActivation()`)

Audit of all 24 built-in effects (`src/fx/effects/*.h/.cpp`: `AutoFilter`, `Chorus`, `Compressor`, `Distortion`, `Ducker`, `Flanger`, `GainTest`, `InsertDelay`, `LoFi`, `MasterLimiter`, `MultiDelay`, `MultiModeFilter`, `MultiReverb`, `None`, `ParametricEq`, `Phaser`, `Reverb`, `Saturator`, `SendDelay`, `StudioComp`, `StudioEq`, `Utility`, `VintagePitch`) confirms every stock effect implements `reset() noexcept` and `setOption(kClearState, 1)` with **zero RT heap allocation, zero locks, and zero blocking I/O**. Conversely, external/CLAP plugin slots (`fx::effects::Plugin` in `src/fx/effects/Plugin.h:19,49`, `isPluginEffect`) wrap asynchronous CLAP instances where synchronous sleep-edge resets on the audio thread risk latency/thread contract violations or stalls.

Therefore, at **every** sleep-clear point (`FxProcessor::process()` `DRAINING -> SLEEPING` at `FxProcessor.cpp:505-511`, `clearBehindMute()` at `269-286`, and `killStep()` at `306-323`):
- **`if (hasInstance(cur_) && !isPluginEffect(*types_[cur_]))`** -> call `s.clearNow()` (zeroes delay rings, IIR taps, and LFO phase immediately in-place on RT thread with 0 allocs).
- **`else` (CLAP `PluginEffect` slot)** -> call **`s.clearOnNextActivation()`** (sets pending deferred clean reset flag; NEVER calls `clearNow()` on the sleep edge). On the next `SLEEPING -> ACTIVE` transition (`wakeTail()`), `FxShell` drains/resets cleanly before processing the waking block.

### 4.3 `FxProcessor.cpp:386-404` Peak-Scan Blind Spot & `NaN` Fix

In `src/fx/FxProcessor.cpp:382-405`, `tailSleeping_` currently guards peak computation behind `if (needPeaks)` (`metered || canMonitorTail(ctx)`), leaving `inPk = 0.0f` when `tailCandidate == false && !metered`, and combines L/R peaks via `std::max(peakAbs(l), peakAbs(r))` which silently discards `NaN` on the second operand.

**Mandatory Contract:**
1. Whenever `tailSleeping_ == true`, **UNCONDITIONALLY** scan both `inPkL` and `inPkR` via finite-safe `dsp::vec::peakAbs(l, base::kBlockFrames)` and `dsp::vec::peakAbs(r, base::kBlockFrames)` (with non-finite sample detection), regardless of `metered` or `canMonitorTail(ctx)`.
2. Preserve `haveInputPeak = true` so downstream metering does not re-scan the same block.
3. Stay in `SLEEPING` ONLY if `canMonitorTail(ctx) && dsp::isSilentBelow(inPkL, base::kIdleSleepThreshold) && dsp::isSilentBelow(inPkR, base::kIdleSleepThreshold)` (which returns `false` on any `NaN`/`Inf`!). Otherwise execute `wakeTail()` immediately (`0`-sample latency) on the current block.

### 4.4 Atomic Sleep-Edge Coherence (`Engine`, `Mixer`, `FxSlotBank`, `AFS`)

Transitioning into `SLEEPING` (or mute-cleared behind settled ramps) MUST atomically establish complete bus coherence across four subsystems:

1. **Meters Zeroed on Edge (`Mixer::processSend`, `Mixer::processMaster`, `TrackSlot`, `Mixer::stripRack`):**
   - `Mixer::processSend` (`Mixer.cpp:1591-1690`) currently publishes `PreFader` and `PostInsert` BEFORE verifying sleep and leaves `storeMeter(meters_, kMeterSend, {})` unzeroed. Under this contract, when Send A (`sendASleeping_`), Send B (`sendBSleeping_`), or Master (`masterFxSleeping_`) enters `SLEEPING` (or returns idle in `Mixer.cpp:1705-1716`), it MUST immediately write zeroed meters (`storeMeter(..., {})`).
2. **Sidechain & Bus Taps Published as `nullptr`:**
   - On `SLEEPING` or mute-cleared state, `TrackSlot`, `Mixer::stripRack`, `Mixer::processSend`, and `Mixer::processMaster` MUST publish `nullptr` (`0` active energy) for all inactive taps (`PreFader`, `PostInsert`, `PostFader`) into `FxSlotBank` / `SidechainGraph` so duckers and sidechain consumers never integrate stale residual buffers.
   - Ordering fix in `Mixer::processSend`: evaluate Send silence/ramp-idle state BEFORE publishing live `PreFader` / `PostInsert` pointers, publishing `nullptr` across all three Send taps on sleep!
3. **`AFS keepAliveRacksMask` / `ghostRacks` Ordering Fix (`Engine.cpp:1147-1185`):**
   - `Engine::stepTracks()` currently reads `afs_.keepAliveRacksMask()` at `:1147` BEFORE calling `afs_.beginBlock(...)` at `:1173`, producing 1-block lag when AFS transitions out of `CrossfadeOut`.
   - Fix order: call `afs_.beginBlock(...)` FIRST, then evaluate `keepRacks = afs_.keepAliveRacksMask()` and `ghostRacks` in the same block! When contributing racks/buses sleep and `AFS` finishes `CrossfadeOut`, clear `keepAliveRacks` and clear `ghostRacks` holds atomically on that sleep edge.
4. **`canFastIdleMultiRack` & Ramp Convergence (`Engine.cpp:1098-1104`, `Mixer.h:403-448`):**
   - Replace `!fx_.anyActive()` in `Engine::canFastIdleMultiRack()` with **`!fx_.anyAwake()`** (returns true when all enabled FX slots are in `SLEEPING` or `MUTED/BYPASSED` behind closed gates, not merely empty `kNone` slots!), AND require `afs_.keepAliveRacksMask() == 0`, `ghostRacks == 0`, and all `Mixer` lane/bus ramps settled (`busyRamps_ == 0`, `busySendBRamps_ == 0`, `unsettledMutes_ == 0`, `returnRamp_.idle()`, `returnBRamp_.idle()`, `masterRamp_.idle()`, `trimRamp_.idle()`).
   - Ensure `Mixer::processSend()` and `Mixer::processMaster()` advance/settle non-idle `returnRamp_`, `returnBRamp_`, `masterRamp_`, and `trimRamp_` to `idle()` cleanly during silent frames instead of looping indefinitely or short-circuiting mid-ramp.

---

## 5. Decision 4 — Isolated Pre-Listening (`BlockBuffers::phonesAux`), Aux Arbitration & Platform Hardening

### 5.1 Dedicated `BlockBuffers::phonesAux` & Zero Master Contamination

- Extend `engine::BlockBuffers` (`src/engine/BlockBuffers.h`) with:
  ```cpp
  StereoBlock phonesAux {};
  bool phonesAuxActive = false;
  ```
- Add `bool previewPhonesOnly_ = false;` to `Engine` (bridged from UI/settings via lock-free command).
- **Routing Rule in `Engine::stepMaster()` (`Engine.cpp:1579-1596`):**
  - If `previewPhonesOnly_ && outputs_.hasPhones()`: render `preview_` (`PreviewVoice`) strictly into **`b.phonesAux`** and set `b.phonesAuxActive = rendered`. Do NOT touch `b.aux` or `b.auxActive` for preview (`b.auxActive` reflects metronome ONLY).
  - If `!previewPhonesOnly_ || !outputs_.hasPhones()`: render `preview_` into `b.aux` (`b.auxActive |= rendered`), preserving legacy Master-bus audition behavior.
- **Strict Isolation Invariants (`previewPhonesOnly_ == true`):**
  1. `b.phonesAux` NEVER sums into `b.master`.
  2. Active `b.phonesAux` NEVER sets `hasPostMasterAudio` inside `Mixer::processMaster()`, NEVER wakes `masterFxSleeping_`, NEVER triggers `AnalogFilterSlot` (`AFS`), NEVER wakes Track/Rack/Send sleep masks, and NEVER leaks into `resampleTap` / Sampler / `Out12..Out78`.

### 5.2 Explicit Aux Arbitration Contract (`Cue + Preview + Metronome + InputMonitor`)

When **(1) Cue** (`MASTER`, `OUT 3-4..7-8`, or `Mono 1..8`), **(2) Preview** (`b.phonesAux`), **(3) Metronome** (`b.aux`), and **(4) Input Monitor** (`monitorL_/R_`) are active simultaneously, `HeadphoneRouter::process()` (`MonitorBuses` extended with `const float* phonesL = nullptr, *phonesR = nullptr`) + `OutputRouterStage::output()` arbitrate linearly in four deterministic stages:

```mermaid
flowchart LR
    CUE["Cue Source (MASTER or OUT3-8/Mono)"] --> SEL["Stage 1: SelectorFade (128+128, quirk_=false LOCKED)"]
    AUX["mon.aux (Metronome / non-phonesOnly Preview)"] --> GATE["Stage 2a: Gate (44 frames: CLOSED on Cue::Master, OPEN otherwise)"]
    INP["mon.in (InputMonitor)"] --> GATE
    PAUX["mon.phones (BlockBuffers::phonesAux, isolated Preview)"] --> SUM["Unity Sum (1.0x, NO gate, ALL Cues incl. Master)"]
    SEL --> SUM
    GATE --> SUM
    SUM --> LVL["Stage 3: HEADPHONES Level Ramp (100 frames, GainLaw * 0.5f)"]
    LVL --> S24["Stage 4: OutputRouterStage S24 Trim (trim_ 1023..0) x muteAll x knob_"]
    S24 --> CHECK{"dsp::isPairSilentBelow(-120 dBFS) and ramps idle?"}
    CHECK -- yes --> NULL["b.phones = {nullptr, nullptr} (SLEEPING)"]
    CHECK -- no --> OUT["b.phones -> CodecGroup writeAux (S24_LE AK4452)"]
```

- **Arbitration Rationale:**
  - `mon.aux` (Metronome) and `mon.in` (InputMonitor) are ALREADY summed into `b.master`; gating them (`gate_ = 0.0f`) when `active_ == Cue::Master` prevents `+6 dB` double summing, while opening `gate_ = 1.0f` on `OUT 3-4..7-8` / `Mono 1..8` keeps Metronome and InputMonitor audible while cueing alternate outputs.
  - `mon.phonesL/R` (`b.phonesAux`) is **never** in `b.master`, so Stage 2b sums it at unity (`1.0f`) unconditionally across **all** cues (including `Cue::Master`), downstream of `SelectorFade` and BEFORE `HEADPHONES` Stage 3 level ramp and BEFORE Stage 4 `OutputRouterStage` S24 trim/mute/knob scaling.
  - **No hard clipping / waveshaping inside `HeadphoneRouter`:** linear summation maintains unity scaling until final `CodecMap::packS24` saturation at `[-1.0, +1.0)`.

### 5.3 `PreviewVoice`, `HeadphoneRouter`, and `DiskStreamer` Hardening

1. **`PreviewVoice` (`src/engine/voice/PreviewVoice.h/.cpp`):**
   - **No rapid-switch fade truncation:** Replace single `VoiceHead fading_` (`endHead(fading_)` hard cut on rapid re-`install`) with a fixed zero-alloc array of fade-out heads (`static constexpr int kMaxFadingHeads = 4; VoiceHead fading_[kMaxFadingHeads];`, linear-summed and retired cleanly as each `2 ms` fade finishes; only steal the quietest/oldest slot if `> 4` switches arrive within a single `2 ms` window).
   - **Compile-time & runtime bounds:** `static_assert(base::kBlockFrames <= 64, ...)` matching fixed scratch sizing plus `assert(n <= base::kBlockFrames)` in `render()`.
   - **SPSC / Audio-Thread Ownership Assert:** `install()` and `clear()` MUST execute exclusively on the audio thread (via SPSC command drain from `EngineBridge`) or pre-start; enforce `assert(base::rt::onAudioThread() || !prepared_)` under `APP_RT_CHECKS`.
2. **`HeadphoneRouter` (`src/engine/mix/HeadphoneRouter.h/.cpp`):**
   - **`quirk_ = false` Locked (`F209` lockout retired):** Disable the legacy `F209` `stuck()` fault-injection lockout (`quirk_` locked to `false`; `stuck()` invariant `false` at all times) so rapid multi-cue switching can never permanently wedge headphones silent; retain click-free `128+128` `SelectorFade` transitions.
   - **S24 `-120 dBFS` Idle-Sleep:** Track quiet holdout across `{cue, gate*(aux+in), phonesAux}` against `base::kPhonesSleepThreshold` (`1e-6f` = `-120 dBFS`) for `kIdleSleepHoldBlocks` (`4`) while `sel_`, `gate_`, and `level_` ramps are `idle()`. Enter `SLEEPING` (publish `{nullptr, nullptr}` from `OutputRouterStage` -> `CodecGroup` skips S24 packing); wake with **0-sample latency** on signal `>= -120 dBFS`, non-null `phonesAux`, cue change, or level change.
3. **`DiskStreamer` FAT32 `O_NOATIME` `EPERM` Fallback (`src/services/library/DiskStreamer.cpp`, `src/base/os/linux/File.cpp:320-330`):**
   - `base::os::openRead` (`File.cpp:320-330`) opens with `O_RDONLY | O_CLOEXEC | O_NOATIME` and retries immediately with `O_RDONLY | O_CLOEXEC` when `errno == EPERM` (mandatory for root-owned/USB `FAT32`/`vfat` media where `O_NOATIME` fails `EPERM`).
   - Contract: `DiskStreamer` MUST exclusively use this `O_NOATIME -> EPERM` fallback path for streaming preview/library opens, must propagate non-`EPERM` errors (`ENOENT`, `EIO`, `ENODEV`) explicitly to close/fail the stream without crashing or blocking the RT audio thread, and must carry dedicated automated test verification (`test_os.cpp` + `test_library_fileops.cpp`).

---

## 6. Decision 5 — DriftOS XY FX Port (`Mixer::Hooks::xyFx`), `AFS` Ordering & Hybrid Ring Contract

### 6.1 Insertion Point & Exact Ordering vs `AFS` (`804`-Frame Primed Crossfade)

Port `fx::BusInsert* xyFx = nullptr;` into `engine::mix::Mixer::Hooks` (`src/engine/mix/Mixer.h`), alongside optional target output routing (`Master`, `Out34`, `Out56`, `Out78`, `Mono`) matching the `DriftOS` `XyFx` architecture:

```
Engine::stepMaster() Execution Order:
  1. afs_.beginBlock(b)                       <-- Fixes 1-block stale keepAliveRacksMask
  2. mixer_.processSend(b, ...)               <-- Send A / Send B (zeroes meters & taps on sleep)
  3. mixer_.processMaster(b, ...):
       a) Main Bus + SendA Return + SendB Return + InputMonitor + hooks_.masterFx
       b) hooks_.xyFx->process(b.master.l, b.master.r, ctx)   <-- XY FX BEFORE masterRamp_ & AFS!
       c) masterRamp_ (Master fader gain)
       d) + b.aux (Metronome; NEVER b.phonesAux!)
       e) Master SoftLimiter + PostFader Tap + Meter
  4. afs_.processMaster(b)                    <-- AFS (804-frame primed crossfade, downstream)
  5. OutputRouter::process(b, ...)            <-- Alternate target (Out34/56/78) before HeadphoneRouter & S24 trim
```

- **Why `hooks_.xyFx` MUST sit upstream of `masterRamp_` and upstream of `afs_.processMaster(b)`:**
  1. **Zero `AFS` Latency/Phase Click:** `AnalogFilterSlot` maintains a `804`-frame latency-matched dry/wet delay line (`512`-frame txRing + `292`-frame hardware delay, `36`-sample residual alignment, `256`-sample `CrossfadeIn`/`CrossfadeOut`, `128`-sample send ramp). Placing `XyFx` (which uses **0-sample** base insertion latency + **`10 ms` `kFadeSeconds`** wet/dry ramp + internal `xy_limiter` at `-0.3 dBFS`) strictly **before** `afs_.processMaster(b)` ensures both sides of the `AFS` `804`-frame crossfade operate on an already phase-continuous signal. Toggling XY touch on or off never introduces step discontinuities across the `AFS` crossfade window and never disturbs Prophet-6 return delay compensation.
  2. **Clean Master Fader Pull-Down:** Applying `XyFx` before `masterRamp_` allows pulling Master down cleanly to `-inf dB` even while `ECHO OUT`, `SPIRAL`, or `LOOPER` tails ring out, and lets `masterRamp_` smoothly fade `XyFx` tails when muted/silenced.
  3. **Alternative Output Targets (`Out34`..`Out78`):** When `XyFx` targets `Out34`, `Out56`, or `Out78` instead of `Master`, `OutputRouter::process()` executes `xyFx` on that stereo pair BEFORE `HeadphoneRouter` (monitoring wet FX in Cue) and BEFORE `OutputRouterStage::output()` trim, completely independent of Master `AFS`.

### 6.2 Hybrid Ring Buffer Contract (`0 B` Stateless vs `~705 KB` On-Demand History)

Unlike the `DriftOS` prototype (which eagerly allocates a 10 s looper ring `3.53 MB` + 4 s dual delay `1.41 MB` + reverb tank `~240 KB` = `~5.2 MB` in `prepare()`), SP16:LIVE enforces a **Hybrid On-Demand Memory & Write Contract**:

1. **Category A — Stateless / Self-Contained XY FX (`0 B` Pre-History Ring / `0` Ring Writes):**
   - Modes: `GATE` (HP/LP/BP/Sync), `NOISE SWEEP`, `SYNTH SWEEP`, `FILTER` (HPF/LPF/BPF/JET/JUGGLE), `DISTORTION`, `CHORUS`, `FLANGER`, `PHASER`, `LO-FI`, `FREQ SHIFTER`, `RESONATOR`, **`ECHO-OUT`** (and `PING-PONG`), etc.
   - **Contract:** **0 bytes** allocated for the stereo lookback history ring and **0 `memcpy`/ring writes per block** while active or idle. Mode-specific delay lines (such as `ECHO-OUT` echo tank) allocate/deallocate off-RT via `OnDemand` + `RetireQueue` ONLY while that specific mode is selected, remaining `0 B` when `None` or another stateless mode is active.
2. **Category B — History XY FX (`~705 KB` On-Demand 1-Bar / `2 s` Ring):**
   - Modes: **`LOOPER`**, **`BEAT REPEAT`**, **`TAPE STOP`**, **`SPIRAL`**.
   - **Buffer Capacity:** `2.0 s` stereo lookback (`44100 * 2 * 4B * 2ch = 705,600 B` ≈ **`689 KiB` / `~705 KB`** at `44.1 kHz`; scaled safely up to `kMaxHistoryFrames` for `48/96 kHz` off-RT).
   - **Off-RT Lifecycle (`OnDemand` + `RetireQueue`):**
     - When `XyFx` is `None` or a Category A stateless mode: **0 bytes allocated**.
     - Selecting or arming a Category B history mode triggers an off-RT background allocation (matching `fx::fxbank::Instances::OnDemand` worker pattern), transfers ownership via SPSC install into the RT audio slot (**0 RT allocations**), and starts recording pre-roll cleanly.
     - Deselecting Category B (switching to `None` or Category A) swaps the pointer out atomically on RT and retires the buffer cleanly through **`base::rt::RetireQueue`** (`>= 2` blocks grace) for off-RT deallocation.
   - **Sleep Integration (`Master` / Target Bus `SLEEPING`):**
     - The instant the target bus (`Master` or assigned `Out` pair) enters `SLEEPING` and `XyFx` is untouched with silent tail (`< kIdleSleepThreshold` for `kIdleSleepHoldBlocks`), `XyFx` enters `SLEEPING` and **pauses history ring writes immediately (`0` memcpy/block)** until `ACTIVE` wake (`0`-sample latency).

### 6.3 Shared Accounting in `DspBudgetGovernor` (`src/engine/DspBudgetGovernor.*`)

1. **RT CPU Load Integration:** `XyFx::process()` CPU cost executes inside the measured audio block fed to `DspBudgetGovernor::observeCycles()` (`80%` engage / `70% x 16` release hysteresis). Under `gov.dspHigh() == true`, non-touched idle pre-roll or optional oversampled FX branches throttle deterministically while never silencing active user XY touches or `phonesAux` auditioning.
2. **Unified `OnDemand` + `XyFx` Memory Budget Accounting:**
   - Extend `DspBudgetGovernor` (and `Engine::UiFeed`) with shared **`OnDemand` byte-budget accounting** tracking `fx::fxbank::Instances::OnDemand` pooled FX bytes + `XyFx` hybrid on-demand buffers (`historyRingBytes + modeTankBytes`) under a single embedded heap cap.
   - Guarantees deterministic memory visibility across Track/Rack FX and Master XY FX, preventing fragmented silent OOM on `i.MX6Q` while bounding idle XY memory to **`0 B`** (stateless/none) or **`~705 KB`** (history armed).

---

## 7. Consequences and Migration Plan (`PR-1` through `PR-4`)

- **PR-1 (`Silence SSOT, nullptr Contract, FPU/Denormals, 5-State Lifecycle & FxProcessor Blind Spot`):** Implement `kPhonesSleepThreshold`, `dsp::isSilentBelow` / `isBlockSilentBelow` / `isPairSilentBelow` (NaN-safe), unify `OutputRouterStage` & `CodecGroup` onto `nullptr` + domain thresholds (`-90 dBFS` / `-120 dBFS`), add ARMv7 `FPSCR` / x86_64 `MXCSR` audio-thread debug assert, fix `FxProcessor.cpp:386-404`, and enforce debug transition asserts.
- **PR-2 (`Atomic Sleep-Edge Coherence & CLAP-Safe Clear-on-Sleep`):** Enforce `hasInstance && !isCLAP` guard in `FxProcessor` (`clearNow()` vs `clearOnNextActivation()`), zero meters + publish `nullptr` taps on `Mixer` Send/Master/Track/Rack sleep edges, reorder `afs_.beginBlock()` ahead of `keepAliveRacksMask()`, fix `canFastIdleMultiRack` (`!fx_.anyAwake()`), and ensure ramp convergence on silent buses.
- **PR-3 (`Isolated Pre-Listening phonesAux, Aux Arbitration & Preview/Headphone/Disk Hardening`):** Add `BlockBuffers::phonesAux` + `Engine::previewPhonesOnly_`, implement 4-stage `HeadphoneRouter` + `OutputRouterStage` arbitration + `-120 dBFS` idle sleep + `quirk_ = false` lock (`F209 stuck()` unreachable), harden `PreviewVoice` rapid fade-out pool & asserts, and certify `DiskStreamer` FAT32 `O_NOATIME -> EPERM` fallback.
- **PR-4 (`DriftOS XY FX Port & Hybrid On-Demand Budget`):** Port `Mixer::Hooks::xyFx` upstream of `masterRamp_` and `afs_.processMaster()`, enforce stateless (`0 B`) vs `~705 KB` `OnDemand`/`RetireQueue` history ring contract paused on `SLEEPING`, and integrate shared `OnDemand` accounting into `DspBudgetGovernor`.
- **Golden & Atlas Impact:** `tests/golden/fx_shell` runs single-slot `FxShell` active cases and must retain 100% golden parity (`PR-1`/`PR-2` only affect post-holdout `tailSleeping_` + `isCLAP` guard); every PR must complete `ATLAS-SYNC` (`build-livesp16-corpus.py`, `livesp16-atlas-index.json`, `npm.cmd test`, and WSL2 out-of-tree `$HOME/builds/livesp16/<preset>` with `ulimit -c 0`).
