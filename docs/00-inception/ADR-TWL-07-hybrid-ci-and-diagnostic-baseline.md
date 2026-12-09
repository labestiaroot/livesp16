---
id: ADR-TWL-07
title: "ADR-TWL-07: SP16:LIVE PR-E1A Hybrid CI/CD Infrastructure, TSan/RelSan Presets, 2-Tier clang-tidy, Native ELF RT Audit & Diagnostic Baseline"
type: architecture-decision
status: accepted
date: 2026-12-09
target_profile: livesp16-twl-e1a / linux-host + imx6q-armel-softfp
tags:
  - adr
  - adr-twl-07
  - pr-e1a
  - hybrid-ci
  - tsan
  - relsan
  - clang-tidy
  - rt-audit
  - slim-lto
  - diagnostic-baseline
---

# ADR-TWL-07: Hybrid CI/CD Infrastructure & Diagnostic Baseline (`PR-E1A`)

> **Decision ID:** `ADR-TWL-07`  
> **Product / Branch:** `SP16:LIVE` (`projects/livesp16/`, `org.livesp16.app`, `AGPL-3.0-only`, Pure C++20, **`0% JUCE`**) · `feat/e1a-hybrid-ci-diagnostic-baseline` (`PR-E1A`)  
> **Status:** `Accepted (Binding — Wave 0 Inception & Spec-First)`  
> **Date:** `2026-12-09`  
> **Author:** `chief-architect` (Tier S)  
> **Companions:** [`PRD-PR-E1A-HYBRID-CI.md`](./PRD-PR-E1A-HYBRID-CI.md) · [`SPEC-TO-TEST-MATRIX-PR-E1A.md`](./SPEC-TO-TEST-MATRIX-PR-E1A.md) · [`ADR-TWL-03`](./ADR-TWL-03-sidechain-dag-and-forkjoin-engine.md) · [`ADR-TWL-05`](./ADR-TWL-05-multi-rack-concurrent-engine.md)  
> **Clean-Room & Safety Policy:** `INV-FW-03` (zero `dm-crypt` key names/bytes, zero RFC 1918 LAN IPs, zero local host absolute paths) · WSL2 ext4 out-of-tree builds (`$env{HOME}/builds/livesp16/*`, `ulimit -c 0`)

---

## 1. Context & Architectural Drivers

Following the Two-Layer Multi-Rack and UI overhaul waves (`ADR-TWL-05`, `ADR-TWL-06`), `SP16:LIVE` currently enforces `7` blocking CI gates in `.github/workflows/ci.yml` (`lint`, `sdk`, `bench`, `build` across `linux-gcc` / `linux-clang` / `headless`, and `armel` cross-build + QEMU NEON parity gating `publish-nightly`) plus Python layer/RT source lints (`tools/lint/check-deps.py`, `tools/lint/lint-specifics.py`, `tools/lint/rt-lint.py`). However, four structural blind spots remain across build, static analysis, binary verification, and workflow reliability:

1. **No ThreadSanitizer or Optimized-Sanitizer Coverage:** Host builds only exercise Debug ASan+UBSan (`linux-gcc`, `headless`) or Debug `APP_RT_CHECKS` (`linux-clang`). Multi-rack concurrency races (`ForkJoin`, `GlobalVoicePool`, `EngineBridge`, SPSC/SeqLock handoffs, MIDI/Sync threads) and `RelWithDebInfo` optimization interactions with ASan/UBSan + `APP_RT_CHECKS` are untested.
2. **Source-Only RT/Layer Lints Without ELF Verification:** `tools/lint/rt-lint.py` and `tools/lint/check-deps.py` inspect C++ source tokens and `#include` edges, but do not inspect compiled ELF objects, Slim-LTO target binaries, static RT library relocations (for `gui::`/X11/Wayland/EGL/GLES or legacy `freesp16`/`deck::` symbol leakage), or C++ AST semantics (`clang-tidy`).
3. **Unbounded CI Workflows & Inline Shell Logic:** Jobs in `.github/workflows/ci.yml` and `.github/workflows/release.yml` lack `timeout-minutes`, risking stalled runner lockups, and `H-4` (`-O2`/`-O3` on `unit-armel`) lives as duplicated inline Python inside workflow YAML rather than a testable repository script.
4. **Risk of Tainted Baseline if Diagnostics & Fixes Mix:** Turning on TSan, `clang-tidy`, ELF `--rt-audit`, and `RelWithDebInfo` RT checks directly as blocking gates alongside `src/**` edits conflates diagnostic tooling bugs with preexisting engine findings.

`ADR-TWL-07` seals a strict **3-PR separation** (`PR-E1A` diagnostic infrastructure with **0 edits to `src/**`** → mandatory pause & categorized triage → `PR-E1B` empirical fixes + gate promotion → `PR-E1C` Audio/DSP hardening strictly preserving `ADR-TWL-03` Core 1 + Core 3 affinity).

---

## 2. Sealed Architectural Decisions (`D1`–`D6`)

### D1 — `APP_TSAN` CMake Contract & Configure-Time Mutual-Exclusion Guards

1. **CMake Option (`CMakeLists.txt`):**
   - Declare `option(APP_TSAN "Build with ThreadSanitizer (host only)" OFF)` immediately alongside `APP_RT_CHECKS` (`CMakeLists.txt:21`) and `APP_SANITIZERS` (`CMakeLists.txt:22`).
2. **Target Instrumentation (`cmake/Flags.cmake` — `app_target_defaults(target)`):**
   - Inside `app_target_defaults(target)` (adjacent to `if(APP_SANITIZERS)` at `cmake/Flags.cmake:45-48`), when `APP_TSAN` is `ON`:
     - Add `-fsanitize=thread -fno-omit-frame-pointer` via `target_compile_options(${target} PRIVATE -fsanitize=thread -fno-omit-frame-pointer)`.
     - Add `-fsanitize=thread` (or `-fsanitize=thread -fno-omit-frame-pointer`) via `target_link_options(${target} PRIVATE -fsanitize=thread)`.
   - `APP_FP_FLAGS` (`-ffp-contract=off -fno-math-errno`), `APP_WARNINGS`, `APP_ARCH_FLAGS`, and `CMAKE_BUILD_TYPE=RelWithDebInfo` (`-O2 -g`) remain intact so TSan executes on optimized code with DWARF stack symbolization.
3. **Mandatory Configure-Time `FATAL_ERROR` Guards (`CMakeLists.txt` / `cmake/Flags.cmake`):**
   - Evaluated right after `include(cmake/Platform.cmake)` (and before any target/subdirectory expansion) so invalid combinations fail immediately at configure time:
     1. **`APP_TSAN=ON` + `APP_SANITIZERS=ON` → `message(FATAL_ERROR ...)`:** TSan (`libtsan`) and ASan/UBSan (`libasan`/`libubsan`) shadow-memory layouts are ABI-incompatible.
     2. **`APP_TSAN=ON` + `APP_RT_CHECKS=ON` → `message(FATAL_ERROR ...)`:** `src/base/rt/RealtimeContract.cpp` overrides global `operator new` / `operator delete` (`#if APP_RT_CHECKS`), conflicting with `libtsan` allocator interceptors and skewing race attribution.
     3. **`APP_TSAN=ON` + `APP_PLATFORM STREQUAL "imx6"` → `message(FATAL_ERROR ...)`:** Target `armel softfp <= GLIBC_2.13` (`toolchain/cross.cmake`) lacks a TSan runtime library and cannot link `-fsanitize=thread`.

---

### D2 — `headless-tsan` & `headless-relsan` Presets (`CMakePresets.json` & `CMakeUserPresets.json`)

1. **Shared CI & Host Presets (`CMakePresets.json`, Schema `version: 6`):**
   - **`headless-tsan`** (`configurePresets`, `buildPresets`, `testPresets` with `output.outputOnFailure: true`):
     - `inherits: "base"` (`Ninja`, `${sourceDir}/build/${presetName}`)
     - `cacheVariables`: `APP_PLATFORM: "headless"`, `CMAKE_BUILD_TYPE: "RelWithDebInfo"`, `APP_TSAN: "ON"`, `APP_SANITIZERS: "OFF"`, `APP_RT_CHECKS: "OFF"`.
   - **`headless-relsan`** (`configurePresets`, `buildPresets`, `testPresets` with `output.outputOnFailure: true`):
     - `inherits: "base"`
     - `cacheVariables`: `APP_PLATFORM: "headless"`, `CMAKE_BUILD_TYPE: "RelWithDebInfo"`, `APP_SANITIZERS: "ON"`, `APP_RT_CHECKS: "ON"`, `APP_TSAN: "OFF"`.
2. **Local WSL2 ext4 Out-of-Tree Presets (`CMakeUserPresets.json`, tracked in repo):**
   - **`wsl-headless-tsan`** (`configurePresets`, `buildPresets`, `testPresets` with `output.outputOnFailure: true`):
     - `inherits: "headless-tsan"`, `binaryDir: "$env{HOME}/builds/livesp16/headless-tsan"`.
   - **`wsl-headless-relsan`** (`configurePresets`, `buildPresets`, `testPresets` with `output.outputOnFailure: true`):
     - `inherits: "headless-relsan"`, `binaryDir: "$env{HOME}/builds/livesp16/headless-relsan"`.
3. **WSL2 Crash-Dump & Zero-Workspace-Build Guard:**
   - All local developer/subagent runs MUST execute inside WSL2 (`Ubuntu-24.04` ext4 volume) using `wsl-*` presets (`$env{HOME}/builds/livesp16/*`) and `ulimit -c 0` before running sanitizer/TSan/QEMU binaries, preventing WSL crash-dump bloat or in-tree `build/` / `deliverables/` artifacts under `${WORKSPACE_ROOT}`.

---

### D3 — Native `scripts/ci-audit.sh` Audit Runner Contract

`scripts/ci-audit.sh` provides a deterministic POSIX/Bash audit CLI runnable identically in WSL2 (`$HOME/builds/livesp16/<preset>`) and GitHub Actions (`build/<preset>`). Exit code is `0` only when all requested checks pass.

| CLI Mode | Arguments | Authoritative Contract & Verification Rules |
| :--- | :--- | :--- |
| **`--lint`** | *(none)* | Executes in sequence: `python3 tools/lint/check-deps.py`, `python3 tools/lint/lint-specifics.py`, `python3 tools/lint/rt-lint.py`, and `python3 tools/release/test_release_tools.py`. Fails immediately (`exit != 0`) on first violation. |
| **`--armel-opt`** | `<build_dir>` | Parses `<build_dir>/compile_commands.json`, filters to `src/` translation units (excluding `third_party/`), and asserts every `src/` TU exists (`count > 0`) and carries `-O2` or `-O3` as its **final** optimization flag (`-O...` regex match). Fails cleanly (`exit != 0`) on `-O0`, `-O1`, `-Os`, missing `-O*`, or missing/empty `src/` entries. Replaces duplicated inline H-4 Python blocks in workflows. |
| **`--rt-audit`** | `<build_dir>` | **Slim-LTO-aware ELF & symbol audit** (selects `arm-linux-gnueabi-{nm,readelf,objdump}` when `<build_dir>` targets `arm`/`imx6` or ELF machine is ARM, otherwise host `nm`/`readelf`/`objdump`): <br>1. **LTO vs Object Mode Detection:** Inspects `<build_dir>/CMakeCache.txt` (`APP_LTO`, `APP_PLATFORM`, `CMAKE_BUILD_TYPE`) and ELF sections (`.gnu.lto_` / IR objects without `.text` relocs). Under Slim-LTO (`unit-armel` `APP_LTO=ON` + `imx6` `Release`), audits the finalized linked binary `<build_dir>/src/app/livesp16` (`nm -C` / `readelf` / `objdump -dC`); in non-LTO builds (`linux-release`, `linux-clang`, `armel-headless`, `headless`), audits individual `.cpp.o` objects AND static archives (`libapp_*.a`). <br>2. **RT Namespace & Hot-Path Audit:** Matches demangled RT symbols in `engine::`, `dsp::`, `fx::` (explicitly covering `fx::DevicePool`, `fx::FxProcessor`, `fx::FxShell`, and `src/fx/effects/*`), and `plugin::` RT audio adapters (`InstanceProcess`, `Events`, `PluginEffect`, `PluginInstrument`), distinguishing RT hot-path entry points (`process*`, `step*`, `render*`, `apply*`, `retire`, `adopt`, `takeReleased`, `activate`, `stop`, `retrigger`, `silenceAndClear`) from documented message-thread setup (`prepare`, `build`, `acquire`, `prewarm`, `collect`, `makeInstance`, constructors/destructors). Reports forbidden heap/lock/exception/stdio/UI references on RT paths. <br>3. **4 Pure DSP Kernel TUs:** Verifies `Filters.cpp.o`, `Oscillator.cpp.o`, `Ramps.cpp.o`, and `stretch/StretchKernels.cpp.o` (`app_dsp`) contain **zero** heap allocation (`operator new`/`delete`, `malloc`/`calloc`/`realloc`/`free`), mutex/condvar, `std::cout`/`printf`/`fopen`, `__cxa_throw`, or UI/OS symbols (verified via `.cpp.o` in non-LTO builds and via `dsp::` demangled disassembly/symbols in `<build_dir>/src/app/livesp16` when Slim-LTO). <br>4. **5 UI-Isolated RT Static Libraries (`app_dsp`, `app_fx`, `app_engine`, `app_midi`, `app_sync`):** Verifies `libapp_dsp.a`, `libapp_fx.a`, `libapp_engine.a`, `libapp_midi.a`, `libapp_sync.a` (and their `*.cpp.o` objects / `livesp16` symbol & `DT_NEEDED` surfaces) carry **ZERO** `gui::` (or `surface::`/`viewmodel::`), X11 (`XOpenDisplay`, `XCreateWindow`, `libX11`, `libXext`, `libXi`), Wayland (`wl_*`, `libwayland`), EGL (`egl*`, `libEGL`), or GLES (`gl*`, `libGLES*`) symbol references/relocations. *(Reconciliation note vs `PRD-PR-E1A-HYBRID-CI.md` §3.3: `src/CMakeLists.txt` defines the 5 UI-isolated RT/I-O modules as `app_dsp`, `app_fx`, `app_engine`, `app_midi`, `app_sync`, whereas `src/plugin/` intentionally includes CLAP screen extension APIs; `ADR-TWL-07` binds `app_dsp`, `app_fx`, `app_engine`, `app_midi`, `app_sync` as the 5 UI-isolated RT libs.)* <br>5. **Zero Legacy Symbol Leakage:** Verifies **ZERO** `freesp16` or `deck::` symbols/strings across the 5 RT libraries, `app_base`/`app_plugin`, and `<build_dir>/src/app/livesp16`. |
| **`--clang-tidy`** | `<build_dir> [--keep-going]` | Reads `<build_dir>/compile_commands.json` filtered exclusively to `livesp16` `src/**` TUs (excluding `third_party/` and `sdk/`). <br>• Default mode: fails on first non-zero `clang-tidy` invocation. <br>• `--keep-going` mode: executes `clang-tidy` across all `src/**` TUs without early abort, prints per-TU and per-tier summary counts, and exits non-zero at completion if `violations > 0` (allowing diagnostic CI to capture the full repository finding inventory in one pass). |
| **`--all`** | `<build_dir>` | Runs `--lint`, `--rt-audit <build_dir>`, `--armel-opt <build_dir>` (when `<build_dir>/CMakeCache.txt` targets `APP_PLATFORM=imx6` + `Release`), and `--clang-tidy <build_dir>` sequentially. |

---

### D4 — Two-Tier `.clang-tidy` Static Hygiene Hierarchy

1. **Tier 1 — Repository Root `.clang-tidy`:**
   - **`WarningsAsErrors: '*'`:** Ensures any enabled diagnostic yields a deterministic non-zero exit code when running without `--keep-going` (while `PR-E1A` diagnostic CI runs with `--keep-going` and `continue-on-error: true` to harvest every finding without blocking).
   - **`HeaderFilterRegex`:** Covers **all `19` `src/` modules** present in `src/CMakeLists.txt` plus reserved `viewmodel`, excluding `third_party/` and `sdk/`:
     `^.*/src/(base|hal|dsp|presets|model|params|fx|engine|midi|sync|plugin|edit|services|audio|domain|surface|viewmodel|gui|platform|app)/.*`
   - **Check Suite:** Curated `bugprone-*`, `performance-*`, `modernize-*`, `readability-*`, and `clang-analyzer-*` checks aligned with ISO C++20 (`CMAKE_CXX_EXTENSIONS OFF`) and `-ffp-contract=off`, excluding style-churn rules that conflict with existing codebase conventions (e.g., `-modernize-use-trailing-return-type`, `-readability-magic-numbers`, `-bugprone-easily-swappable-parameters`).
2. **Tier 2 — Strict Real-Time Subtree `.clang-tidy` (`src/dsp/.clang-tidy`, `src/engine/.clang-tidy`, `src/fx/.clang-tidy`, `src/midi/.clang-tidy`):**
   - Each file specifies `InheritParentConfig: true`.
   - Each appends strict RT numeric & loop checks on top of Tier 1:
     - `bugprone-narrowing-conversions` (catches implicit `double`/`float`/`size_t` truncation in sample counts, filter coefficients, ring indices, and MIDI timestamps).
     - `clang-analyzer-security.FloatLoopCounter` (forbids floating-point loop counters in RT DSP/engine/FX/MIDI loops).

---

### D5 — Diagnostic Baseline CI Mode, Explicit Timeouts & Mandatory Review Pause

1. **Preservation of `7/7` Existing Blocking Gates (`.github/workflows/ci.yml`):**
   - All existing gates remain strictly blocking (`continue-on-error` absent/`false`):
     1. `lint` (`layers and lint`: executes `scripts/ci-audit.sh --lint` covering `check-deps.py`, `lint-specifics.py`, `rt-lint.py`, `test_release_tools.py`)
     2. `sdk` (`CLAP SDK example`: standalone `sdk/sp16-clap` `-Werror` build + `sdk/sp16-clap/check-plugin.sh`)
     3. `bench` (`benchmarks (linux-release, regression gate)`: same-VM 2-pass paired `HEAD` vs `BASE`, fail `>20%` and `>=100 ns`, warn `>10%`)
     4. `build (linux-gcc)` (`APP_SANITIZERS=ON`, `ctest`, `scripts/smoke-boot.sh`)
     5. `build (linux-clang)` (`APP_RT_CHECKS=ON`, `ctest`, `scripts/smoke-boot.sh`)
     6. `build (headless)` (`APP_SANITIZERS=ON`, `ctest`, `scripts/smoke-boot.sh`)
     7. `armel` (`unit-armel` + `scripts/ci-audit.sh --armel-opt build/unit-armel` + `toolchain/check-glibc.sh` + `tools/gen/gen_app_info.py --check` + `scripts/armel-check.sh` QEMU NEON parity)
   - `publish-nightly` keeps `needs: [lint, build, bench, sdk, armel]` verbatim so non-blocking diagnostic jobs never block or corrupt nightly pre-releases.
2. **Mandatory `timeout-minutes` Across `100%` of Jobs (`ci.yml` & `release.yml`):**
   - Every job in `.github/workflows/ci.yml` and `.github/workflows/release.yml` MUST declare an explicit positive integer `timeout-minutes`:
     - `ci.yml`: `lint: 10`, `sdk: 10`, `build: 30`, `bench: 30`, `armel: 45`, `tsan: 35`, `rt-audit: 25`, `clang-tidy: 35`, `relsan: 30`, `publish-nightly: 15`.
     - `release.yml`: `verify: 10`, `build-armel: 45`, `build-linux: 30`, `publish: 15`.
3. **Diagnostic Baseline Jobs & `armel` `--rt-audit` Step (`continue-on-error: true`):**
   - **`tsan`:** Configures/builds `headless-tsan` (`RelWithDebInfo`, `APP_TSAN=ON`), runs `ctest` with `TSAN_OPTIONS="halt_on_error=0:second_deadlock_stack=1"` + `scripts/smoke-boot.sh`, logs to `$GITHUB_STEP_SUMMARY`, and uploads `diag-tsan` artifact (`continue-on-error: true` + `if: always()` on summary/upload).
   - **`rt-audit`:** Configures/builds `linux-release` and `linux-clang`, runs `scripts/ci-audit.sh --rt-audit build/linux-release` and `scripts/ci-audit.sh --rt-audit build/linux-clang`, writes finding counts to `$GITHUB_STEP_SUMMARY`, and uploads `diag-rt-audit` artifact (`continue-on-error: true`).
   - **`clang-tidy`:** Configures `linux-clang` and `headless`, runs `scripts/ci-audit.sh --clang-tidy build/linux-clang --keep-going` and `scripts/ci-audit.sh --clang-tidy build/headless --keep-going`, writes per-tier diagnostic counts to `$GITHUB_STEP_SUMMARY`, and uploads `diag-clang-tidy` artifact (`continue-on-error: true`).
   - **`relsan`:** Configures/builds `headless-relsan` (`RelWithDebInfo`, `APP_SANITIZERS=ON`, `APP_RT_CHECKS=ON`), runs `ctest` + `scripts/smoke-boot.sh`, logs summary to `$GITHUB_STEP_SUMMARY`, and uploads `diag-relsan` artifact (`continue-on-error: true`).
   - **`armel` `--rt-audit` Step:** Inside `armel`, runs `scripts/ci-audit.sh --rt-audit build/unit-armel` and `scripts/ci-audit.sh --rt-audit build/armel-headless` with step-level `continue-on-error: true`, appends summary counts, and uploads `diag-armel-rt-audit` artifact (`if: always()`).
4. **Mandatory Pause & Categorized Triage Gate (`INV-E1A-07`):**
   - After `PR-E1A` GitHub CI finishes with `7/7` blocking gates GREEN and all `diag-*` bundles uploaded, execution halts at a mandatory review pause to triage every empirical finding before `PR-E1B` starts.

```mermaid
flowchart TB
    W0["Wave 0: PRD + ADR-TWL-07 + SPEC-TO-TEST-MATRIX-PR-E1A"] --> W1["Waves 1A-1C: CMake APP_TSAN / Presets / .clang-tidy / ci-audit.sh / Workflows (0 src/** edits)"]
    W1 --> W2["Wave 2: Tooling Unit Tests in tests/unit/tools/"]
    W2 --> W3["WSL2 Local Gate: --lint, wsl-headless-tsan/relsan, --rt-audit linux-release, ctest"]
    W3 --> CI["GitHub Hybrid CI Run"]
    CI -->|"7/7 Blocking Gates != GREEN"| FIX_INFRA["Fix PR-E1A Infra/Workflow Only (0 src/** edits)"]
    CI -->|"7/7 GREEN + diag-* Uploaded"| PAUSE["MANDATORY PAUSE: Triage diag-tsan, diag-rt-audit, diag-clang-tidy, diag-relsan, diag-armel-rt-audit"]
    PAUSE --> E1B["PR-E1B: Remediate Verified Findings & Promote 4 Gates to Blocking + Release Gating"]
    E1B --> E1C["PR-E1C: Audio/DSP Hardening (Core 1 Audio + Core 3 Dsp per ADR-TWL-03, Zero Core 2 ForkJoin)"]
```

---

### D6 — SMP Thread Topology Preserved for `PR-E1C` (`ADR-TWL-03`)

`PR-E1A` performs zero thread-topology edits, and `PR-E1A`/`PR-E1B`/`PR-E1C` explicitly reaffirm **`ADR-TWL-03` §5.1** as implemented in `src/base/threads/ThreadMap.cpp` (`unitThreadMap()`, lines 152–175):

- **Core 0:** `Role::Ui` (`nice -2`), `Role::Render` (`nice -2`), `Role::Worker` (`nice 10`, `c0|c2`), `Role::Watchdog` (`SCHED_FIFO 90`, `c0`).
- **Core 1:** `Role::Audio` (`SCHED_FIFO 80`, `c1`) — `Engine::processBlock()`, `ForkJoin` Partition A, Send/Master chains, and Triple-SSI DMA.
- **Core 2:** **Strictly RT I/O & control** (`Role::Clock` `FIFO 85`, `Role::MidiIn` `FIFO 75`, `Role::Panel` `FIFO 72`, `Role::MidiOut` `FIFO 70`, `Role::UsbAudio` `FIFO 68`, `Role::Strip` `FIFO 65`, `Role::Stream` `FIFO 45`, `Role::Recorder` `FIFO 40`, plus `DevMgr`/`Hotplug`/`Pdjl`/`BeatSync`). **PROHIBITED:** Adding any 2nd `ForkJoin` DSP worker (`Dsp2`) on Core 2 in `PR-E1C`.
- **Core 3:** `Role::Dsp` (`SCHED_FIFO 79`, `c3`) — `ForkJoin::workerLoop()` executing Partition B via `WaitWord` futex wake.

---

## 3. SoD Boundaries, Clean-Room (`INV-FW-03`) & `ATLAS-SYNC` Compliance

1. **Strict `PR-E1A` File Boundary (`INV-E1A-01`):** Zero modifications under `src/**`. Only build scripts (`CMakeLists.txt`, `cmake/Flags.cmake`), presets (`CMakePresets.json`, `CMakeUserPresets.json`), `.clang-tidy` files, `scripts/ci-audit.sh`, `.github/workflows/{ci,release}.yml`, tooling unit tests (`tests/unit/tools/`), and `docs/00-inception/` may change.
2. **Clean-Room Hygiene (`INV-FW-03`):** Zero `dm-crypt` key filenames/bytes, zero private RFC 1918 IPs, and zero local host absolute paths in any committed file.
3. **Hardware Safety Policy:** `sp16_safety_preflight` remains mandatory before any future `PR-E1B`/`PR-E1C` C/C++/POSIX target changes (`H-05`, `ERR-11`, `ERR-12`, `RED-01`, `RED-09`, `FPSCR.FZ|DN`).
4. **`ATLAS-SYNC`:** Grounded against `sp16-atlas` MCP (`livesp16_corpus_query(verify)` `ok=true, errorCount=0, schemaVersion=2.0.0`; `livesp16_atlas_query(summary)` `corpusStatus=FRESH, dagModules=19, sourceFiles=1030, testFiles=387, totalLoc=288960, functionsCount=10270, classesCount=1769, callgraphEdges=13209, dagViolations=0, rtLintFindings=0`; `sourceTreeDigestSha256=425cf07f42529bc52c86500604678e2f70607d6820d253df26decd2496b89012`). Wave 0 writes only `docs/00-inception/` specs with zero edits to `src/**` or `tests/**`.
