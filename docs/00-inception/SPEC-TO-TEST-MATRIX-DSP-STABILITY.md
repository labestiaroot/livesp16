# SPEC-TO-TEST-MATRIX: DSP Lifecycle, Domain Silence SSOT, Pre-Listening Isolation & Hybrid XY FX

- **Companion ADR:** [ADR-DSP-LIFECYCLE.md](./ADR-DSP-LIFECYCLE.md)
- **Date:** 2026-12-14
- **Baseline:** `two-layer@d7f85090` (PR-P0 `#72`)
- **Author:** Chief Architect (`chief-architect`, Tier S)
- **Enforcement Rule:** Zero source-string / static regex tests in C++ (no `code.includes(...)`); 100% compiled-symbol behavioral assertions under `APP_RT_CHECKS=ON`, `base::rt::ScopedRealtimeThread`, zero `rt-lint.py` findings, and `100%` L4 logic-mutant kill score in out-of-tree WSL2 sandboxes (`ulimit -c 0`).

---

## 1. PR Delivery Slices & Global Acceptance Gates

| PR | Scope Summary | Mandatory Pre-Merge Gates |
| :--- | :--- | :--- |
| **PR-1** | 5-State DSP Lifecycle debug asserts + Silence SSOT (`kIdleSleepThreshold` `-90 dBFS`, `kPhonesSleepThreshold` `-120 dBFS`, `dsp::isSilentBelow`) + `nullptr` wire (`OutputRouterStage` <-> `CodecGroup`) + branchless denormals & ARMv7 `FPSCR`/x86 `MXCSR` asserts + `FxProcessor.cpp:386-404` peak-scan blind spot | Targeted `ctest` (`[dsp]`, `[mixer]`, `[fx]`, `[imx6]`, `[p0]`), `tests/golden/fx_shell` pass, `rt-lint.py = 0`, `wsl-unit-armel` + `check-glibc.sh` |
| **PR-2** | CLAP-safe sleep-clear guard (`clearNow()` iff `hasInstance && !isCLAP`, else `clearOnNextActivation()`) + atomic sleep-edge coherence (zero meters, `nullptr` sidechain taps, `afs_.beginBlock()` ordering, `canFastIdleMultiRack`, ramp settling) | All PR-1 gates + `[clap]`, `[plugin]`, `[sidechain]`, `[afs]`, multi-rack idle convergence tests |
| **PR-3** | `BlockBuffers::phonesAux` isolation + 4-source Aux arbitration (`Cue`, `phonesAux`, `aux`, `InputMonitor`) + S24 `trim_` path + `PreviewVoice` rapid-fade pool/asserts + `HeadphoneRouter` (`quirk_ = false`, `-120 dBFS` sleep) + `DiskStreamer` `O_NOATIME`/`EPERM` tests | All PR-1/2 gates + `[preview]`, `[headphone]`, `[router]`, `[os]`, `[library]` |
| **PR-4** | DriftOS `Mixer::Hooks::xyFx` port + `AFS` `804`-frame click-free ordering + Hybrid On-Demand (`0 B` stateless vs `~705 KB` `OnDemand`/`RetireQueue` history ring paused on `SLEEPING`) + `DspBudgetGovernor` shared accounting | Full suite green (`wsl-headless`), `tests/golden/fx_shell` pass, `rt-lint.py = 0`, `ATLAS-SYNC` complete, L4 sandbox mutation 100% kill |

---

## 2. 1:1 Spec-to-Test Traceability Matrix (`INV-DSP-01` .. `INV-DSP-24`)

### 2.1 PR-1 — Lifecycle State Machine, Silence SSOT, `nullptr` Wire & FPU/Peak Blind Spot

| ID | Invariant Summary (from `ADR-DSP-LIFECYCLE.md`) | Target Test File(s) (`tests/`) | Executable Assertion Criteria (Compiled Symbols) |
| :--- | :--- | :--- | :--- |
| **`INV-DSP-01`** | 5-state machine (`OFF`, `SLEEPING`, `ACTIVE`, `DRAINING`, `MUTED_BYPASSED`) executes `DRAINING -> SLEEPING` side effects once on single edge; `SLEEPING -> DRAINING` prohibited (`assert`). | `tests/unit/engine/test_p0_dsp_idle_sleep.cpp`<br>`tests/unit/engine/test_fx_bank.cpp` | Drive active signal -> `4` silent blocks -> verify `dspLifecycleState` sequence `Active -> Draining x3 -> Sleeping`; observe sleep-edge hook counter increments `== 1` across `100` continued silent blocks; verify `0` transition violations. |
| **`INV-DSP-02`** | Single SSOT constants (`kIdleSleepThreshold = 3.16227766e-5f`, `kPhonesSleepThreshold = 1e-6f`) + NaN-safe vectorized `dsp::isSilentBelow` / `isBlockSilentBelow` / `isPairSilentBelow`. | `tests/unit/dsp/test_block_ops.cpp` | Test exact boundary samples at `-90.001 dBFS` (`true`), `-89.999 dBFS` (`false`), `-120.001 dBFS` (`true` for Phones), `-119.999 dBFS` (`false` for Phones), `nullptr` (`true`), `+Inf`, `-Inf`, `qNaN` at lane `0`, lane `37`, and `std::max(0.0f, NaN)` regression (`false`, NEVER silent!). |
| **`INV-DSP-03`** | Eliminate scalar `!= 0.0f` loops in `OutputRouterStage` & `CodecGroup`; emit `nullptr` when `< domainThresh` and ramps settled; preserve `writeMain` 1-recovery anti-spin bound. | `tests/unit/engine/test_output_router.cpp`<br>`tests/unit/platform_imx6/test_codecgroup_bug1.cpp`<br>`tests/unit/platform_imx6/test_codec_silence_contract.cpp` `[NEW]` | Feed `-95 dBFS` signal on `Out12..Out78` through `OutputRouterStage` with idle ramps -> assert `b.port[ch] == nullptr`; test `CodecGroup` wrapper/pack contract skips pack and produces bit-exact zero TDM/`S24` words when `nullptr` or `< domainThresh`, and `writeMain` recovery bound `== 1`. |
| **`INV-DSP-04`** | Domain differentiation: `-105 dBFS` (`5.623e-6f`) sleeps `S16_LE` Main (`AK4458`) while keeping `S24_LE` Phones (`AK4452`) awake; `-125 dBFS` (`5.623e-7f`) sleeps Phones. | `tests/unit/engine/test_output_router.cpp`<br>`tests/unit/platform_imx6/test_codec_silence_contract.cpp` `[NEW]` | Synthesize `-105 dBFS` sine onto both Main (`Out12`) and `Phones`: after `4` blocks assert `b.port[0] == nullptr`, `b.port[1] == nullptr`, while `b.phones.l != nullptr` preserving non-zero `packS24` payload; drop to `-125 dBFS` -> after `4` blocks assert `b.phones.l == nullptr`. |
| **`INV-DSP-05`** | Branchless denormal (`< 1e-30f`) & non-finite flush to `+0.0f`; `FPSCR.FZ\|DN` (`0x03000000u`) / `MXCSR` asserted on audio thread & `ForkJoin` workers. | `tests/unit/engine/test_mix_kernels.cpp`<br>`tests/unit/dsp/test_block_ops.cpp`<br>`tests/unit/base_os/test_os.cpp` | Inject `1e-38f`, `-1e-42f`, `qNaN`, `Inf` into `StripKernels::sanitizeVec`/`sanitizeAndMeter` -> assert bit-exact `+0.0f` output (`memcmp == 0`); start `Engine` / `ForkJoin` thread -> verify `base::os::isFlushToZeroEnabled()` true on main audio thread and worker callback without aborting `APP_RT_CHECKS`. |
| **`INV-DSP-06`** | `SLEEPING -> ACTIVE` zero-latency wake in the exact same 64-frame block. | `tests/unit/engine/test_p0_dsp_idle_sleep.cpp` | Put track, rack FX (`GainTest`/`MultiModeFilter`), Send A/B, and Master to sleep (`10` silent blocks), inject single impulse at sample `0` (and sample `63`) of block `11` -> assert non-zero processed sample at exact frame `0` (or `63`) on that same block (`0` dropped blocks). |
| **`INV-DSP-07`** | `FxProcessor.cpp:386-404` peak-scan blind spot & `NaN` fix: unconditional `dsp::vec::peakAbs` L/R scan whenever `tailSleeping_` regardless of `metered`/`canMonitorTail`. | `tests/unit/fx/test_effect_contract.cpp`<br>`tests/unit/engine/test_p0_dsp_idle_sleep.cpp` | Configure un-metered `FxProcessor` slot where `!canMonitorTail(ctx)` (`triggerMask != 0` or bypass boundary) while `tailSleeping_ == true`, inject signal or `qNaN` in `R` channel -> assert slot immediately leaves `tailSleeping_` and processes block (`0` missed transitions). |
| **`INV-DSP-08`** | Mute/bypass ramp settlement before clearing FX/rack state behind mute (`kill_.state() == Closed`, `unsettledMutes_ == 0`). | `tests/unit/engine/test_p0_dsp_idle_sleep.cpp`<br>`tests/unit/engine/test_mixer_racks.cpp` | Mute an active rack/FX carrying non-zero signal; step `1` block mid-ramp -> verify state has NOT hard-zeroed (`mutedClearedRacks_` clear after ramp completes), verify smooth exponential/linear crossfade down without step glitch (`maxAdjacentDelta < 0.05f`), then verify cleared state after settle. |

### 2.2 PR-2 — CLAP-Safe Clear-on-Sleep & Atomic Sleep-Edge Coherence

| ID | Invariant Summary (from `ADR-DSP-LIFECYCLE.md`) | Target Test File(s) (`tests/`) | Executable Assertion Criteria (Compiled Symbols) |
| :--- | :--- | :--- | :--- |
| **`INV-DSP-09`** | All 24 built-in effects clear via `clearNow()` on `DRAINING -> SLEEPING` & behind mute with `0` RT heap allocs (`ScopedRealtimeThread`) and bit-exact fresh state. | `tests/unit/fx/test_effect_contract.cpp`<br>`tests/unit/engine/test_p0_dsp_idle_sleep.cpp` | Loop over `EffectRegistry::builtin()` inside `ScopedRealtimeThread` (`APP_RT_CHECKS=ON`): run impulse -> drain to `tailSleeping_` -> wake with silence + impulse -> verify zero allocs and post-wake response equals freshly prepared instance (`maxDiff <= 1e-6f`). |
| **`INV-DSP-10`** | CLAP `PluginEffect` (`isPluginEffect`) MUST defer sleep/mute clear via `clearOnNextActivation()` and NEVER invoke synchronous `clearNow()` on sleep edge. | `tests/unit/engine/test_fx_plugin_slots.cpp`<br>`tests/unit/plugin/test_clap_lifecycle.cpp`<br>`tests/unit/plugin/test_plugin_effect.cpp` | Spy `HostedEffect` / mock CLAP adapter recording `clearNow` vs activation-reset counts + `ScopedRealtimeThread`: sleep and mute/unmute a `Plugin` slot -> assert `clearNow` count stays `0` on sleep edge and deferred clean reset runs only upon reactivation. |
| **`INV-DSP-11`** | Atomic sleep-edge meter zeroing across Track, Rack, Send A, Send B, and Master (`storeMeter(..., {})`). | `tests/unit/engine/test_mixer.cpp`<br>`tests/unit/engine/test_p0_dsp_idle_sleep.cpp` | Drive `-20 dBFS` signal into Track, Send A, Send B, and Master -> verify non-zero meters -> drop input below `-90 dBFS` through holdout -> on exact sleep transition block assert `peakL == 0.0f && peakR == 0.0f` on every Track, Rack, Send A, Send B, and Master meter (no `-89.9 dBFS` hang). |
| **`INV-DSP-12`** | Atomic sidechain & routing tap `nullptr` publishing (`PreFader`, `PostInsert`, `PostFader`) when source sleeps or is mute-cleared. | `tests/unit/engine/test_sidechain_graph.cpp`<br>`tests/unit/engine/test_mixer.cpp` | Inspect published `SidechainGraph` tap pointers for sleeping Track, Rack, Send A/B, and Master -> verify all `PreFader`, `PostInsert`, `PostFader` pointers equal `nullptr`; wake source -> verify valid non-null buffers on same block; mute/sleep -> `nullptr`. |
| **`INV-DSP-13`** | `afs_.beginBlock()` precedes `afs_.keepAliveRacksMask()`, `ghostRacks` clears on sleep, `canFastIdleMultiRack` uses `!fx_.anyAwake()`, and bus ramps converge to `idle()`. | `tests/unit/engine/test_analog_filter.cpp`<br>`tests/unit/engine/test_p0_dsp_idle_sleep.cpp`<br>`tests/unit/engine/test_mixer.cpp` | Engage `AFS` then disengage across `CrossfadeOut`: assert `keepAliveRacksMask()` clears on exact `Idle` block with `0` 1-block lag; load non-none built-in FX on all `4` racks, let them sleep -> assert `canFastIdleMultiRack() == true`; trigger `masterRamp_`/`returnRamp_` change during silence -> assert ramps converge to `idle()` cleanly then enter `SLEEPING`. |

### 2.3 PR-3 — Isolated Pre-Listening (`phonesAux`), Aux Arbitration & Hardening

| ID | Invariant Summary (from `ADR-DSP-LIFECYCLE.md`) | Target Test File(s) (`tests/`) | Executable Assertion Criteria (Compiled Symbols) |
| :--- | :--- | :--- | :--- |
| **`INV-DSP-14`** | `previewPhonesOnly_ && outputs_.hasPhones()` routes `PreviewVoice` solely to `b.phonesAux`; `b.master`, `b.auxActive`, `AFS`, `Racks`, and `resampleTap` stay untouched. | `tests/unit/engine/test_preview_path.cpp` | Trigger full-scale `-6 dBFS` `PreviewVoice` sample with `previewPhonesOnly_ = true`: verify `b.phonesAuxActive == true` & non-zero `b.phones` output, while `b.master` RMS `== 0.0f`, `b.auxActive == false`, Master FX remains `SLEEPING`, `Out12..Out78 == nullptr`, and Sampler resample tap reads `0.0f`. |
| **`INV-DSP-15`** | 4-source Aux arbitration (`Cue` + `phonesAux` + `aux` Metronome + `InputMonitor`) + S24 `trim_`/`muteAll` downstream of `HeadphoneRouter`. | `tests/unit/engine/test_headphone_router.cpp`<br>`tests/unit/engine/test_output_router.cpp` | Feed distinct-frequency orthogonal tones on `Cue` (both `Cue::Master` and `Cue::Out34`), `phonesAux`, `aux` (Metronome), and `input`: verify via DFT/correlation that `phonesAux` retains exact `gain * level * trim` under `Cue::Master` AND `Cue::Out34`, while `aux`/`input` are gated `0` on `Cue::Master` (`0` double-sum) and present on `Cue::Out34`; verify S24 `trim_` / `muteAll` attenuate `phonesAux`. |
| **`INV-DSP-16`** | `PreviewVoice` rapid-switch fade preservation (`kMaxFadingHeads = 4`), `kBlockFrames <= 64` static assert, and SPSC audio-thread `install()` assert. | `tests/unit/engine/test_preview_path.cpp`<br>`tests/unit/services/test_library_preview.cpp` | Trigger `3` consecutive `install()` calls separated by `1` block (`~1.45 ms < 2 ms` fade): assert outgoing voice energy decays monotonically without step discontinuity (`maxSampleJump < threshold` vs old truncating baseline); compile-check `kBlockFrames <= 64` and `ScopedRealtimeThread` SPSC dispatch parity. |
| **`INV-DSP-17`** | `HeadphoneRouter` `quirk_ = false` locked (`F209` `stuck()` unreachable); `SelectorFade` `128+128` remains click-free across rapid cue toggles. | `tests/unit/engine/test_headphone_router.cpp` | Perform `20` rapid back-to-back cue changes mid-fade across `Cue::Master <-> Out34 <-> Out56 <-> Mono1`: assert `router.stuck() == false` unconditionally and continuous non-zero signal transmission with bounded step delta (`no permanent silence wedge`). |
| **`INV-DSP-18`** | `HeadphoneRouter` `S24_LE` `-120 dBFS` idle-sleep & 0-sample wake. | `tests/unit/engine/test_headphone_router.cpp`<br>`tests/unit/engine/test_output_router.cpp` | Hold summed cue+aux+input+`phonesAux` below `-120 dBFS` (`< 1e-6f`) with idle ramps for `4` blocks -> verify sleep state (`b.phones == {nullptr, nullptr}`); hold `-105 dBFS` signal -> verify stays awake; inject impulse in `phonesAux` from sleep -> assert `0`-sample wake output in same block. |
| **`INV-DSP-19`** | `DiskStreamer` FAT32 `O_NOATIME -> EPERM` fallback preserves open integrity without masking real I/O errors or blocking RT thread. | `tests/unit/base_os/test_os.cpp`<br>`tests/unit/services/test_library_fileops.cpp` | Inject/simulate `EPERM` on `O_NOATIME` open flag (mock/preload syscall hook or non-owned temp file / kernel test in Linux) verifying automatic retry without `O_NOATIME` succeeds, while `ENOENT`/`EIO` fail cleanly and stream state machine never blocks RT `ScopedRealtimeThread`. |
| **`INV-DSP-20`** | Backward compatibility when `!previewPhonesOnly_ \|\| !outputs_.hasPhones()` (preview sums to `b.aux` / Master as before). | `tests/unit/engine/test_preview_path.cpp` | Set `previewPhonesOnly_ = false` (and separately `outputs_.hasPhones() = false`): assert `PreviewVoice` renders to `b.aux`, sets `b.auxActive = true`, reaches `b.master`, and triggers `resampleTap` as legacy contract. |

### 2.4 PR-4 — DriftOS `XyFx` (`Mixer::Hooks::xyFx`), `AFS` Ordering & Hybrid On-Demand Budget

| ID | Invariant Summary (from `ADR-DSP-LIFECYCLE.md`) | Target Test File(s) (`tests/`) | Executable Assertion Criteria (Compiled Symbols) |
| :--- | :--- | :--- | :--- |
| **`INV-DSP-21`** | `Mixer::Hooks::xyFx` runs pre-`masterRamp_` and upstream of `afs_.processMaster(b)` (or per-pair in `OutputRouter` pre-Headphone); zero `AFS` `804`-frame click. | `tests/unit/engine/test_xy_fx.cpp` `[NEW]`<br>`tests/unit/engine/test_analog_filter.cpp` | Engage `AFS` (`804`-frame prime -> `Active`), toggle `XyFx` on/off with continuous sine: assert `AFS` phase offset stays invariant (`36`-sample net alignment), peak adjacent derivative stays bounded (`no click transient`), and pulling `masterRamp_` to `0.0f` cleanly silences `XyFx` wet output. |
| **`INV-DSP-22`** | Stateless XY FX (`GATE`, `NOISE SWEEP`, `FILTER`, `ECHO-OUT`, etc.) allocate `0 B` history ring and perform `0` ring writes per block (`0` background `memcpy`). | `tests/unit/engine/test_xy_fx.cpp` `[NEW]`<br>`tests/unit/engine/test_fx_memory.cpp` | Select `None`, `GATE`, `NOISE SWEEP`, `FILTER`, `ECHO-OUT` in sequence while running `ScopedRealtimeThread`: verify `xyFx.historyRingBytes() == 0`, `xyFx.historyWritesTotal() == 0`, and zero RT allocations/deallocations (`APP_RT_CHECKS=ON`). |
| **`INV-DSP-23`** | History XY FX (`LOOPER`, `BEAT REPEAT`, `TAPE STOP`, `SPIRAL`) allocate `44100 * 2 * 4B * 2ch = 705,600 B` (`~705 KB`) off-RT via `OnDemand`, free via `RetireQueue`, and pause recording on `SLEEPING`. | `tests/unit/engine/test_xy_fx.cpp` `[NEW]`<br>`tests/unit/engine/test_fx_instances.cpp` | Arm `LOOPER`/`SPIRAL` off-RT -> verify `historyRingBytes() == 705600` at `44.1 kHz`; swap on RT with `ScopedRealtimeThread` active (`0` RT allocs); drop Master below `-90 dBFS` into `SLEEPING` -> verify `historyWritesTotal()` freezes (`delta == 0` over 100 silent blocks); deselect back to `FILTER` -> pump `RetireQueue` (`>= 2` blocks) and assert off-RT reclaim brings `historyRingBytes() == 0`. |
| **`INV-DSP-24`** | `DspBudgetGovernor` shared CPU cycle + `OnDemand` byte-budget accounting (`FxSlotBank` + `XyFx`). | `tests/unit/engine/test_dsp_budget_governor.cpp`<br>`tests/unit/engine/test_xy_fx.cpp` `[NEW]` | Verify `XyFx` cycles contribute to `observeCycles()` pushing governor across `0.80` / `0.70 x 16` bounds; verify shared `OnDemand` memory counter reflects `FxSlotBank OnDemand + XyFx (~705 KB)` within pool cap and surfaces accurately in `UiFeed`. |

---

## 3. Golden Impact Analysis (`tests/golden/fx_shell`)

`tests/golden/fx_shell` (`cases.json`) validates single-instance `FxShell` behavior against reference fixtures across active processing and parameter transitions. Under `PR-1`..`PR-4`:
- **Preserved Parity:** `clearNow()` on built-in FX (`PR-2`) executes identically to the existing `FxShell::clearNow()` protocol (`setOption(kClearState, 1); sendState(); effect_->reset(); hpf_.zero(); updateMix();`) ONLY after `tailHoldoutBlocks()` silent holdout blocks (`DRAINING -> SLEEPING`), so active golden trajectories (`fx_shell`) MUST match `100%` bit-exact / tolerance parity.
- **Peak-Scan Fix Verification (`PR-1`):** Run the full `tests/golden/fx_shell` target after PR-1 (`FxProcessor.cpp:386-404`) and PR-2 (`isCLAP` guard) to verify zero golden regressions. Any new sleep-holdout regression case for `FxProcessor` lives in `tests/unit/fx/test_effect_contract.cpp` / `tests/unit/engine/test_p0_dsp_idle_sleep.cpp` (preserving `tests/golden/fx_shell` immutable as ground truth).

---

## 4. Logic-100% L4 Mutation Testing Targets (`qa-mutation-auditor`)

All L4 mutation runs execute strictly inside out-of-tree WSL2 sandboxes (`$HOME/builds/sandboxes/livesp16-dsp-l4`, `ulimit -c 0`, zero build artifacts or sandboxes inside `${WORKSPACE_ROOT}`). Target kill score: **100% (`16/16` critical logic mutants killed)**.

| Mutant ID | File & Target Logic | Injected Mutation | Killing Test(s) (`100%` Required) |
| :--- | :--- | :--- | :--- |
| **`M-DSP-01`** | `dsp/Silence` `isSilentBelow` | Remove `std::isfinite(peakAbs) &&` (return `peakAbs < threshold`) | `INV-DSP-02` (`test_block_ops.cpp`: `qNaN` at lane `37`) |
| **`M-DSP-02`** | `FxProcessor.cpp:386-404` | Restore `if (needPeaks)` guard around `peakAbs` when `tailSleeping_` is true | `INV-DSP-07` (`test_p0_dsp_idle_sleep.cpp`: un-metered wake) |
| **`M-DSP-03`** | `FxProcessor` sleep/mute clear | Remove `&& !isPluginEffect(*types_[cur_])` (call `clearNow()` on `Plugin`) | `INV-DSP-10` (`test_fx_plugin_slots.cpp` / `test_clap_lifecycle.cpp`) |
| **`M-DSP-04`** | `OutputRouterStage` port wire | Keep `b.port[2*p] = l;` when silent instead of `nullptr` | `INV-DSP-03` (`test_output_router.cpp`) |
| **`M-DSP-05`** | `OutputRouterStage` / `CodecGroup` | Use `kIdleSleepThreshold` (`-90 dBFS`) on `Phones` `S24_LE` instead of `kPhonesSleepThreshold` (`-120 dBFS`) | `INV-DSP-04`, `INV-DSP-18` (`test_output_router.cpp`, `test_codec_silence_contract.cpp`: `-105 dBFS` signal) |
| **`M-DSP-06`** | `CodecGroup` (`writeMain` / `writeAux`) | Invert `nullptr` fast-path skip or remove `dsp::isPairSilentBelow` `-90 dBFS` gate | `INV-DSP-03`, `INV-DSP-04` (`test_codec_silence_contract.cpp`) |
| **`M-DSP-07`** | `Mixer::processSend` | Publish `PreFader`/`PostInsert` before sleep return (or omit `storeMeter(..., {})`) | `INV-DSP-11`, `INV-DSP-12` (`test_mixer.cpp`, `test_sidechain_graph.cpp`) |
| **`M-DSP-08`** | `Mixer::processMaster` | Skip `storeMeter(meters_, kMeterMaster, {})` on idle/sleep edge | `INV-DSP-11` (`test_mixer.cpp`, `test_p0_dsp_idle_sleep.cpp`) |
| **`M-DSP-09`** | `Engine::stepTracks` | Call `afs_.keepAliveRacksMask()` BEFORE `afs_.beginBlock(b)` | `INV-DSP-13` (`test_analog_filter.cpp`) |
| **`M-DSP-10`** | `Engine::canFastIdleMultiRack` | Use `!fx_.anyActive()` instead of `!fx_.anyAwake()` | `INV-DSP-13` (`test_p0_dsp_idle_sleep.cpp`) |
| **`M-DSP-11`** | `Engine::stepMaster` (`phonesAux`) | Sum `preview_` to `b.aux` even when `previewPhonesOnly_ && outputs_.hasPhones()` | `INV-DSP-14` (`test_preview_path.cpp`: Master RMS check) |
| **`M-DSP-12`** | `HeadphoneRouter::process` | Apply `gate_` to `mon.phonesL/R` when `active_ == Cue::Master` | `INV-DSP-15` (`test_headphone_router.cpp`: DFT correlation on `Cue::Master`) |
| **`M-DSP-13`** | `PreviewVoice::install` | Replace `kMaxFadingHeads` fade pool with immediate `endHead(fading_)` truncation | `INV-DSP-16` (`test_preview_path.cpp`: rapid switch discontinuity check) |
| **`M-DSP-14`** | `HeadphoneRouter` (`quirk_`) | Allow `quirk_ = true` / `stuck() == true` on rapid cue switch | `INV-DSP-17` (`test_headphone_router.cpp`: 20-toggle non-stuck assertion) |
| **`M-DSP-15`** | `XyFx` Master order (`Mixer` vs `AFS`) | Move `hooks_.xyFx` AFTER `afs_.processMaster(b)` (or AFTER `masterRamp_`) | `INV-DSP-21` (`test_xy_fx.cpp`: `masterRamp_ = 0` & AFS click check) |
| **`M-DSP-16`** | `XyFx` Hybrid Ring (`OnDemand`) | Eagerly allocate `historyRing` on `prepare()` or continue writes while `SLEEPING` | `INV-DSP-22`, `INV-DSP-23` (`test_xy_fx.cpp`: `historyRingBytes() == 0` / freeze-on-sleep) |

---

## 5. Mandatory Static, `ATLAS-SYNC`, and WSL2 Verification Commands

Every PR (`PR-1`..`PR-4`) MUST execute out-of-tree in WSL2 (`$HOME/builds/livesp16/<preset>`, `ulimit -c 0`) and pass before closing:

1. **RT Static Audit:** `python3 projects/livesp16/tools/lint/rt-lint.py` (`0` violations).
2. **Host ASan/UBSan + RT Checks Suite:** `ulimit -c 0 && cmake --preset wsl-headless && cmake --build "$HOME/builds/livesp16/wsl-headless" && ctest --test-dir "$HOME/builds/livesp16/wsl-headless" --output-on-failure` (including `APP_RT_CHECKS=ON` and `tests/golden/fx_shell`).
3. **Cross-Compile ARMv7 SoftFP / GLIBC Guard:** `ulimit -c 0 && cmake --preset wsl-unit-armel && cmake --build "$HOME/builds/livesp16/wsl-unit-armel" && projects/livesp16/toolchain/check-glibc.sh "$HOME/builds/livesp16/wsl-unit-armel"` (`<= GLIBC_2.13`, `Tag_ABI_VFP_args` absent).
4. **ATLAS-SYNC Gate:**
   - Update affected Layer 1/2/3 docs & `projects/livesp16/docs/atlas/livesp16-atlas-index.json`.
   - Run `python3 projects/livesp16/tools/atlas/build-livesp16-corpus.py` (when `src/`/`tests/` changed) followed by `--check` (`FRESH`).
   - Run `npm.cmd test` (`tests/sp16-atlas-mcp.test.js` + `tests/unified-atlas-and-hal.test.js`, `100%` pass).
