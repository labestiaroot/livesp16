# `src/fx/` — Universal DeviceChain, DevicePool & Studio DSP Rules (`livesp16`)

## 1. Purpose & Architecture
`src/fx/` defines the effect contract (`EffectBase`, `EffectDescriptor`, `EffectRegistry`, `FxShell`, `FxProcessor`) and built-in studio DSP processors (`MultiDelay`, `MultiReverb`, `ParametricEQ`, `StudioComp`, `AutoFilter`, `Saturator`, `Utility`, `MasterLimiter`, plus stock-parity effects) powering `DeviceChain` (`Track 6` / `Rack 4` / `Send 4` / `Master 6` per `ADR-TWL-02`).

## 2. Module DAG (`tools/lint/check-deps.py`)
- **Allowed includes:** `base/*`, `dsp/*`, `params/*`.
- **Strictly Forbidden includes:** `model/`, `engine/`, `edit/`, `plugin/`, `services/`, `domain/`, `surface/`, `gui/`, `hal/`, `platform/*`.
- Note: `EffectDescriptor` stays data-only so `gui/` may inspect metadata indirectly via `params`/`viewmodel`; `FxSlotBank` lives in `src/engine/fx/`, NOT `src/fx/`.

## 3. Hard Real-Time Lint (`tools/lint/rt-lint.py = 0`)
- `prepare(sampleRate, maxBlock)` runs ONLY on the message/worker thread (`// rt-ok: prepare on message thread`) and preallocates all maximum delay lines, FDN reverb buffers, filter states, and SPSC tap rings.
- `process(left, right, ctx)`, `reset()`, `setParam()`, `setOption()`, `retrigger()`, `adopt()`, and `takeReleased()` MUST be `noexcept`, allocation-free, lock-free, and process exactly `base::kBlockFrames` (`64`) planar stereo frames in place.
- **On-Demand `DevicePool` (`Instances::OnDemand`):** Never instantiate or destroy `EffectBase` on the audio thread. Hot-swaps enter via `adopt()` (`N_shell` `3`-block stop fade -> `reset()` -> fade-in) and exit via `takeReleased()` into `RetireQueue` (`>= 2` blocks grace).

## 4. Studio DSP & Hardware Safety Invariants (`sp16_safety_preflight`)
1. **Preflight Mandatory:** Run `sp16_safety_preflight` before authoring/modifying C/C++ DSP code.
2. **`FPSCR.FZ | FPSCR.DN` & SIMD (`lint-specifics.py`):** All kernels rely on `FPSCR.FZ | FPSCR.DN` (`0x63000010`) and avoid denormal stalls. NEON vectorization (`Saturator` 2× oversampling) MUST use `base::simd::F32x4` — NEVER include `<arm_neon.h>` or `__ARM_NEON` directly in `src/fx/`.
3. **`-90 dBFS` Idle-Sleep:** Respect `FxProcessor::kSilentTailThreshold = 3.1622777e-5f` (`-90 dBFS`) so idle chains drop to `<= 25` cycles/block and wake cleanly on non-silent signal or trigger.
4. **Click-Free Crossfades & Honest Latency:** `MultiDelay` (6 algos) and `MultiReverb` (6 algos) MUST crossfade `~10 ms` (`~448` frames) across preallocated workspaces on algorithm switch. `StudioComp` and `MasterLimiter` report `2 ms` look-ahead honestly via `latencySamples()` with zero forced PDC.
5. **Lock-Free FFT Tap:** `ParametricEQ` pushes windowed audio samples to a wait-free SPSC ring; NEVER run FFT transforms on the audio thread.
6. **Zero Magic Counts:** Use `base::kKnobs`, `base::kBlockFrames`, and `base::kTracks` (`Base/Limits.h`).

## 5. SoD & Clean-Room Hygiene (`INV-FW-03`)
- **SoD (`src/` vs `tests/`):** Production agents editing `src/fx/` MUST NOT edit `tests/`.
- Zero literal `dm-crypt` key filenames, zero private IPs, zero host paths, zero `TODO`/`FIXME`, pure LF (`\n`).
- **Verification:** `check-deps.py` (`0`), `rt-lint.py` (`0`), `lint-specifics.py` (`0`).
