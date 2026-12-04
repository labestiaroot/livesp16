---
id: ADR-TWL-02
title: "ADR-TWL-02: Universal DeviceChain, On-Demand DevicePool with Lock-Free RetireQueue & Studio DSP Suite"
type: architecture-decision
status: accepted
date: 2026-12-04
target_profile: livesp16-twl-v4.2 / imx6q-armel-softfp
tags:
  - adr
  - adr-twl-02
  - device-chain
  - device-pool
  - retire-queue
  - dsp
  - prophet6
  - clap
---

# ADR-TWL-02: Universal DeviceChain, On-Demand DevicePool with Lock-Free RetireQueue & Studio DSP Suite

> **Decision ID:** `ADR-TWL-02`  
> **Status:** `Accepted (Binding — Wave 0 Inception, PR-TWL-00)`  
> **Date:** `2026-12-04`  
> **Author:** `chief-architect` (Tier 1)  
> **Companions:** `ADR-TWL-01` (Model) · `ADR-TWL-03` (Sidechain DAG & ForkJoin) · `ADR-TWL-04` (UI DeviceView)  
> **Hardware Gates:** `RED-01` (Prophet-6 `180°` phase / `0.5f` send / `2.1672f` return / `804`-frame lag) · `ERR-11` (`GPIO5_IO05` pin `133 = 0`) · `FPSCR.FZ|DN`

---

## 1. Context & Architectural Drivers

The baseline `livesp16` FX architecture (`src/fx/FxProcessor.h`, `src/engine/fx/FxSlotBank.h`) models `34` fixed slots (`16 × 2` Track inserts + `1` Send + `1` Master). Expanding to the Two-Layer `16×16` architecture requires multi-device chains across Tracks, Rack Buses, Send, and Master, plus a modern studio DSP suite, while respecting strict embedded constraints:

1. **Memory Ceiling (`1 GiB` DDR3, `0` Swap on `i.MX6Q`):** Pre-allocating `AllTypes` across `170` chain slots (`~20` effects each) would exceed `500 MiB` of delay/reverb buffers.
2. **Real-Time Determinism (`tools/lint/rt-lint.py = 0`):** Audio thread (`src/fx/`, `src/dsp/`, `src/engine/`) MUST NEVER allocate, free, lock, or block.
3. **Module DAG (`tools/lint/check-deps.py`):** `dsp -> [base]`, `fx -> [base, dsp, params]`, `engine -> [base, dsp, fx, model, params]`.
4. **Hardware Uniqueness:** Only ONE physical Dave Smith Prophet-6 analog filter loop (`hw:ak4452audio,1`) exists on the SP-16 hardware.

---

## 2. Decision 1 — Universal `DeviceChain` Topology (`6 / 4 / 4 / 6`)

All four bus tiers share a unified `DeviceChain` abstraction in `model/`, `fx/`, and `engine::fxbank`:

| Bus Tier | Count per Scene | Slots per Chain (`base/Limits.h`) | Total Logical Slots / Scene |
| :--- | :---: | :--- | :---: |
| **Track (`Layer 1`)** | `16` (`kTracks`) | **`6`** (`kTrackChainSlots = 6`) | `96` |
| **RackBus (`Layer 2`)** | `16` (`kRackBuses`) | **`4`** (`kRackChainSlots = 4`) | `64` |
| **Send Bus** | `1` | **`4`** (`kSendChainSlots = 4`) | `4` |
| **Master Bus** | `1` | **`6`** (`kMasterChainSlots = 6`) | `6` |
| **Total** | **`34` Buses** | `4..6` Serial Devices | **`170` Slots (`kMaxChainSlots`)** |

- Every slot in a `DeviceChain` wraps an `EffectSlot` (built-in DSP effect, `EffectType::Plugin` CLAP instance, or exclusive `AnalogFilter` slot) with per-slot `bypass`, `params[kKnobs]`, options, `memory` (FX-007 type recall), and `PresetMark`.
- Because `170 > 64`, `engine::fxbank::FxMeterFeed::runningMask` expands from a single `std::uint64_t` to a fixed trivially copyable multi-word bitset (`std::array<std::uint64_t, 3>`, covering `192 >= 170` bits).

---

## 3. Decision 2 — `DevicePool` On-Demand Preallocation & Lock-Free `RetireQueue` Hot-Swap

To keep memory bounded while delivering click-free, zero-allocation live slot changes:

1. **On-Demand Instance Ownership (`Instances::OnDemand`):**
   - On the target unit (`EngineConfig::fxInstances = fx::Instances::OnDemand`), each `FxProcessor` holds at most `3` live pointers: `current` (sounding/fading), `pending` (queued), and `prefetched` (`keep_`). Empty (`Off`) slots hold `0` DSP instances.
   - `DevicePool` (message/worker thread, `EngineBridge::serviceFx()`) maintains a pre-warmed slab/cache of prepared `EffectBase` instances for low-latency adoption and allocates new instances off-thread when `FxProcessor::missing()` signals a pending type.
2. **Lock-Free Hot-Swap Protocol:**
   - **Message/Worker Thread:** Calls `FxProcessor::makeInstance(type)` -> `EffectBase::prepare(44100.0, 64)` (allocating maximum delay/reverb/FFT buffers once off-thread), then posts `(slot, type, ptr)` via `EngineBridge` SPSC queue (`kMsgCapacity = 4096`).
   - **Audio Thread (`Engine::processBlock` Step 1 & Step 9):**
     - `FxProcessor::adopt(type, ptr)` swaps the pointer atomically into the slot (`O(1)`, `noexcept`, zero allocation).
     - `FxProcessor::swap()` executes the `N_shell` stop-fade (`3` blocks @ `64` frames), calls `reset()` on the incoming instance, and starts its fade-in.
     - Trimmed/replaced instances move to `FxProcessor::out_` (`kOutbox`) -> drained into `base::rt::RetireQueue<kRetireCapacity>` (`kGraceBlocks >= 2` engine blocks).
   - **Message/Worker Thread (`EngineBridge::collect()`):** Destroys/recycles retired instances back to `DevicePool` only after `currentBlock >= retiredAtBlock + 2`.

```mermaid
flowchart LR
    UI["UI / Domain\nSelect / Reorder Device"] -->|"EngineBridge::post()"| SPSC["SPSC Queue (4096)"]
    POOL["DevicePool (Worker/Msg Thread)\nmakeInstance() + prepare(44100, 64)"] -->|"Prepared EffectBase*"| SPSC
    SPSC -->|"Step 1 drain() Audio Thread"| ADOPT["FxProcessor::adopt()\nN_shell Stop Fade -> reset() -> Fade-In"]
    ADOPT -->|"Old EffectBase* (takeReleased)"| RET["RetireQueue (1024)\nGrace >= 2 Blocks"]
    RET -->|"EngineBridge::collect() Worker/Msg"| FREE["Recycle to DevicePool / Free"]
```

---

## 4. Decision 3 — `-90 dBFS` Idle-Sleep Gate

- Every `DeviceChain` slot enforces `FxProcessor::kSilentTailThreshold = 3.1622777e-5f` (`-90 dBFS`, `10^(-90/20)`).
- When a slot receives zero/silent input and its output peak stays `<= -90 dBFS` for `tailHoldoutBlocks()`, the slot sets `tailSleeping_ = true` / `idle() = true` (`<= 25` cycles check per block), skipping DSP kernel execution entirely.
- Any non-silent input block (`peak > -90 dBFS`), trigger event, or parameter edit atomically clears `tailSleeping_` (`wakeTail()`).

---

## 5. Decision 4 — Studio DSP Suite Specifications (`src/dsp/` & `src/fx/`)

All studio devices implement `fx::EffectBase`, execute on `64`-frame planar stereo buffers in place (`noexcept`, `rt-lint = 0`, `FPSCR.FZ|DN` active), and report algorithmic latency honestly via `latencySamples()` without forced global PDC:

1. **`MultiDelay` (6 Algorithms):**
   - Algorithms (`type1` enum `0..5`): `DigitalStereo`, `PingPong`, `TapeWarm`, `BbdAnalog`, `DualTap`, `Diffused`.
   - **Preallocated Workspace:** Allocates maximum stereo delay lines + diffusion allpass buffers + tape saturation/flutter state once in `prepare()`.
   - **~10 ms Crossfade on Algorithm Switch:** Switching `type1` mid-playback crossfades smoothly over **`448` frames (`7` blocks = `10.16 ms` @ `44.1 kHz`, target `~10 ms`)** between the outgoing algorithm's rendered wet signal and the freshly reset incoming algorithm workspace (`noexcept`, zero reallocation).
2. **`MultiReverb` (6 Algorithms):**
   - Algorithms (`type1` enum `0..5`): `Hall`, `Room`, `Plate`, `Chamber`, `Shimmer`, `SpringNonLinear`.
   - **Preallocated Workspace:** Allocates shared FDN matrix lines, input diffusers, damping filters, and pitch-shifter workspace once in `prepare()`.
   - **~10 ms Crossfade on Algorithm Switch:** Same **`~10 ms` (`7` blocks / `448` frames)** click-free crossfade protocol on `type1` change.
3. **`ParametricEQ`:**
   - **Topology:** 4-to-6 band **TPT/SVF** (Topology-Preserving Transform State-Variable Filter) supporting `Bell`, `LowShelf`, `HighShelf`, `HPF` (`12/24 dB`), `LPF` (`12/24 dB`), and `Notch` — unconditionally stable under sample-accurate p-locks and fast LFO sweeps.
   - **SPSC FFT Tap:** Copies `64`-frame post-EQ (or pre/post pair) mono-summed samples into a wait-free `base::rt::SpscQueue` ring drained by `Role::Ui`/`Role::Worker` to render the `60 FPS` spectrum analyzer on `/dev/fb1` (`ADR-TWL-04`). **Zero FFT math runs on the audio thread.**
4. **`StudioComp`:**
   - Feed-forward stereo compressor with RMS/Peak detector, continuous Soft-Knee, optional **`2 ms` Look-Ahead** (`latencySamples() = 88` @ `44.1 kHz`), Sidechain Key input (`ProcessContext` / external bus buffer per `ADR-TWL-03`), Sidechain HPF, and dry/wet mix. Publishes gain reduction (`dB`) via `telemetry(0)` -> `FxMeterFeed`.
5. **`AutoFilter`:**
   - **ZDF (Zero-Delay Feedback) SVF / 4-pole Ladder** (`LP`, `BP`, `HP`, `Notch`, `12/24 dB/oct`) with self-oscillation clamping, internal LFO, envelope follower, and external sidechain trigger/envelope modulation.
6. **`Saturator`:**
   - **2× Oversampled NEON Waveshaper** using `base::simd::F32x4` (no direct `<arm_neon.h>` outside `src/base/simd/` per `lint-specifics.py`), symmetric/asymmetric `tanh`/soft-clip/wavefold curves, polyphase half-band up/down-sampling FIR, drive, tone, and `10 Hz` DC-blocker.
7. **`Utility`:**
   - Zero-latency stereo utility: Gain (`-inf..+36 dB`), Width (`0..200%` M/S), Channel Mode (`Stereo`, `Mono`, `Left`, `Right`, `Swap`), Phase Invert (`L`/`R`), DC Filter (`10 Hz` HPF), and Balance.
8. **`MasterLimiter`:**
   - True-peak / look-ahead brickwall limiter (`2 ms` look-ahead, ceiling `-6.0..-0.1 dBFS`, release `10..500 ms`) for Master `DeviceChain`, publishing `gainReduction` telemetry while preserving `mix::SoftLimiter` (`-3 dBFS` / `-0.3 dBFS`) as fallback/input limiter.

---

## 6. Decision 5 — CLAP Hosting & Prophet-6 Exclusive Slot (`RED-01` / `ERR-11`)

- **External CLAP (`EffectType::Plugin`):** Any `DeviceChain` slot (Track/Rack/Send/Master) may load an external `.clap` effect (`src/plugin/`, `sp16plugins` SPEC 0.2). Lifecycle (scan, `dlopen`, `prepare`) stays off the audio thread; `EngineBridge` swaps `HostedEffect*` into `FxSlotBank::setPlugin()` and retires dropped plugins via `RetireQueue`.
- **Prophet-6 Analog Filter Exclusivity (`AnalogFilterSlot`):**
  - The physical SP-16 hardware has a single `AK4452` Send/Return DSF path (`OutPort::FilterSend` + `kInReturnL/R`).
  - Only **ONE** slot/bus point across the active scene (`Master`, `RackBus[r]`, or `Track[t]`) may claim the Prophet-6 `AnalogFilter` loop at any time. Assigning it to a new target atomically detaches/bypasses the previous owner via `edit::Command`.
  - Hardware invariants enforced unconditionally:
    - **`RED-01`:** `sendGain = 0.5f`, `returnGain = 2.1672f`, `invertAnalogReturn = true` (`180°` phase inversion), `804`-frame primed crossfade, `DAC7811` `[4..3276]` LUT + `50 ms` slew.
    - **`ERR-11`:** `GPIO5_IO05` (`Pin 133`) MUST remain `0` (`SP16_HAL_DSF_FACTORY_TEST` off); Prophet-6 bypass is handled digitally in DSP (`CrossfadeOut` -> `dry`).

---

## 7. Decision 6 — Stock `.prj` `FX1/FX2` Upgrade Mapping

| Stock `.prj` Slot | `livesp16` `DeviceChain` Target | Mapping Rule |
| :--- | :--- | :--- |
| `Track[t].InsertFx0` (`FX1`) | `Track[t].deviceChain[0]` | `1:1` `EffectType`, params, options; slots `2..5 = Off` |
| `Track[t].InsertFx1` (`FX2`) | `Track[t].deviceChain[1]` | `1:1` `EffectType`, params, options |
| `Scene.SendFx` | `Scene.sendChain[0]` | `1:1` mapped; slots `1..3 = Off` |
| `Scene.MasterFx` | `Scene.masterChain[0]` | `1:1` mapped; slots `1..5 = Off` |
| `Scene.AfsSettings` | Exclusive `AnalogFilterSlot` target | Mapped to `Master` or `Track[sendTrack]` Pre/Post |

---

## 8. Verification & Acceptance Criteria (Wave 1+)

- `rt-lint.py` = `0` findings across `src/fx/`, `src/dsp/`, `src/engine/`, `src/plugin/clap/InstanceProcess.cpp`.
- `check-deps.py` = `0` violations (`fx -> [base, dsp, params]`).
- `DevicePool` + `RetireQueue` stress tests verify `0` audio-thread heap allocations (`RealtimeContract`), `~10 ms` click-free `MultiDelay`/`MultiReverb` transitions, `-90 dBFS` idle sleep, and Prophet-6 single-owner enforcement.
