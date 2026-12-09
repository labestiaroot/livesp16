# Product Requirements Document (PRD): `SP16:LIVE` `PR-E1A` — Hybrid CI/CD Infrastructure & Diagnostic Baseline

> **Document ID:** `PRD-PR-E1A-HYBRID-CI` · **Product:** `SP16:LIVE` (`projects/livesp16/`, App ID `org.livesp16.app`, `AGPL-3.0-only`, Pure C++20, **`0% JUCE`**)  
> **Branch / PR Target:** `feat/e1a-hybrid-ci-diagnostic-baseline` (base `two-layer @ e5b02192`) → **`PR-E1A`** · **Wave:** `Wave 0 (Inception & Spec-First)`  
> **Hardware Target:** Pioneer DJ TORAIZ SP-16 (`NXP i.MX6Quad`, `4× Cortex-A9 @ 996 MHz`, `Vivante GC2000` OpenGL ES 2.0 `fbdev`, `1 GiB DDR3` / `1,016,612 KiB`, `armel softfp <= GLIBC_2.13`)  
> **Architectural Binding:** `ADR-TWL-03` SMP Core Partition (`Core 1 Role::Audio` + `Core 3 Role::Dsp`, **zero** 2nd `ForkJoin` worker on `Core 2`), `ADR-TWL-05` Multi-Rack Concurrent Engine  
> **Clean-Room & Safety Policy:** `INV-FW-03` (zero dm-crypt key names/bytes, zero RFC 1918 LAN IPs, zero absolute host paths — repo-relative or `${WORKSPACE_ROOT}` only) · `sp16_safety_preflight` mandatory for any C/C++/POSIX target code

---

## 1. Executive Summary & 3-PR Phased Strategy

`PR-E1A` (`Hybrid CI/CD Infrastructure & Diagnostic Baseline`) establishes deterministic static, dynamic, ELF/RT-boundary, and thread-safety diagnostic infrastructure across `SP16:LIVE` (`projects/livesp16/`) **without modifying a single line of production C++ source under `src/**`**.

Before applying runtime fixes (`PR-E1B`) or invasive Audio/DSP concurrency optimizations (`PR-E1C`), `PR-E1A` deploys a hybrid CI pipeline that keeps all `7` existing quality gates strictly blocking while executing `4` new diagnostic sweeps (`tsan`, `rt-audit`, `clang-tidy`, `relsan`) plus `armel` `--rt-audit` diagnostics in non-blocking (`continue-on-error: true`) collection mode over the current `two-layer` baseline. Once GitHub CI completes and exports all `diag-*` artifacts, execution enters a **mandatory pause and categorized review gate** before any remediation PR (`PR-E1B`) is opened.

### 1.1 Explicit 3-PR Split & Boundaries

| PR | Title & Scope | `src/**` Mutation Policy | Gate Promotion & Exit Milestone |
| :---: | :--- | :--- | :--- |
| **`PR-E1A`** *(THIS PR)* | **Hybrid CI/CD Infrastructure & Diagnostic Baseline:** CMake `APP_TSAN` + `headless-tsan` / `headless-relsan` / `wsl-*` presets, 2-tier `.clang-tidy`, native `scripts/ci-audit.sh`, `4` diagnostic CI jobs + `armel` `--rt-audit` step (`continue-on-error: true`), `timeout-minutes` on all `ci.yml`/`release.yml` jobs, and tooling unit tests in `tests/`. | **STRICTLY `0` EDITS in `src/**`** (Infrastructure, Presets, Lint/Tidy Config, Workflows, Tooling Tests, and Inception Docs only). | **`7/7` existing CI gates GREEN** + **`4` `diag-*` artifact bundles** collected and triaged in a categorized review artifact before any merge or `PR-E1B`. |
| **`PR-E1B`** *(Next PR)* | **Empirical Finding Remediation & Gate Promotion:** Fix every verified TSan race, ELF `--rt-audit` symbol/UI-leak/PLT/stack finding, `clang-tidy` diagnostic, and `headless-relsan` ASan/UBSan/RT-alloc violation discovered in `PR-E1A` baseline sweeps. | Targeted remediations across `src/**` and `tests/**` traced 1:1 to categorized `PR-E1A` findings. | Promote all `4` diagnostic gates (`tsan`, `rt-audit`, `clang-tidy`, `relsan`) from `continue-on-error: true` to **strictly blocking** in `ci.yml` + release gating in `release.yml`. |
| **`PR-E1C`** *(Follow-up PR)* | **Audio/DSP Hardening, Stress Soak & L4 Mutation Certification:** `vol == 0` culling, flattened `(rack, track)` partitioning strictly across **Core 1 (`Role::Audio`) + Core 3 (`Role::Dsp`)** (**explicitly NO 2nd `ForkJoin` worker on Core 2 per `ADR-TWL-03`**), `1.0x` WSOLA fast-path, lock-free RT Flight-Recorder, Multi-Rack `tests_stress_soak` pyramid, and L4 `100%` mutant kill gate. | Engine/DSP/audio hardening in `src/engine/`, `src/dsp/`, `src/fx/`, `src/audio/` + soak suites in `tests/`. | Paired `bench_*` improvements verified, `tests_stress_soak` GREEN, Core 1/Core 3 `ADR-TWL-03` budgets certified, L4 `100%` killed. |

### 1.2 Measurable Objectives & Baseline SLAs (`PR-E1A`)

| Dimension | Baseline (`two-layer @ e5b02192`) | `PR-E1A` Target | Verification Method |
| :--- | :--- | :--- | :--- |
| **Production Code Isolation (`src/**`)** | Baseline `two-layer` | **`0` bytes / `0` files modified in `src/**`** | `git diff --name-only` (`^src/` empty) |
| **Existing Blocking CI Gates** | `7` effective blocking checks | **`7/7` remain strictly blocking** (`0` relaxed assertions) | GitHub Actions `ci.yml` run |
| **New Diagnostic Coverage** | `0` TSan / ELF RT / `clang-tidy` / `RelWithDebInfo` RT-sanitizer jobs | **`4` diagnostic jobs** (`tsan`, `rt-audit`, `clang-tidy`, `relsan`) + **`armel` `--rt-audit` step** uploading `diag-*` logs | `ci.yml` artifacts + step summaries |
| **CMake Preset & Guard Matrix** | `6` host/cross presets (`CMakePresets.json`) | **`APP_TSAN` option** + `headless-tsan` + `headless-relsan` + `wsl-*` presets + **`3` `FATAL_ERROR` exclusion guards** | CMake configure tests in `tests/` + WSL2 build |
| **Static Analysis (`clang-tidy`)** | None (`0` `.clang-tidy` files) | **2-tier `.clang-tidy`** (`root` `WarningsAsErrors: '*'` + strict RT tier `src/{dsp,engine,fx,midi}/.clang-tidy`) | `scripts/ci-audit.sh --clang-tidy` |
| **Native ELF & RT Audit (`ci-audit.sh`)** | Python lint only (`check-deps`, `lint-specifics`, `rt-lint`) | **Native `scripts/ci-audit.sh`** (`--lint`, `--rt-audit`, `--clang-tidy`, `--armel-opt`, `--all`) | Tooling unit tests + `linux-release` / `armel` |
| **Workflow Hang Protection** | `0` jobs with `timeout-minutes` in `ci.yml` / `release.yml` | **`100%` of jobs** in `ci.yml` and `release.yml` specify explicit `timeout-minutes` | Workflow YAML invariant test in `tests/` |
| **Core Affinity Invariant (`ADR-TWL-03`)** | Core 1 (`Audio`) + Core 3 (`Dsp`); Core 2 (`Clock/Midi/Panel/Stream`) | **Preserved verbatim** — `PR-E1A` introduces `0` thread topology changes; `PR-E1C` explicitly bars any Core 2 `ForkJoin` worker | `PRD` binding + architecture review |

---

## 2. Separation of Duties (SoD), Agnosticism & Hardware Constraints (Rules #7, #13, `INV-FW-03`)

1. **Strict `PR-E1A` SoD Boundary:**
   - `PR-E1A` touches **only** build system (`CMakeLists.txt`, `cmake/`, `CMakePresets.json`, `CMakeUserPresets.json`), static/ELF audit configuration (`.clang-tidy`, `src/{dsp,engine,fx,midi}/.clang-tidy`, `scripts/ci-audit.sh`), CI/CD workflows (`.github/workflows/ci.yml`, `.github/workflows/release.yml`), tooling unit tests (`tests/`), and Wave 0 documentation (`docs/00-inception/`).
   - **PROHIBITED in `PR-E1A`:** Editing any file under `src/**` (no opportunistic bug fixes, warning suppressions, `NOLINT` comments, or DSP edits). Every finding surfaced by `tsan`, `rt-audit`, `clang-tidy`, or `relsan` is recorded as baseline evidence and deferred to `PR-E1B`.
2. **Global Platform Config vs. Partitioned Tenant/Project Data (Rule #7):**
   - Tooling and CI scripts operate exclusively on repository-relative paths and environment-supplied build directories (`$HOME/builds/livesp16/<preset>` in WSL2; `build/<preset>` in ephemeral CI VMs). Zero tenant data, user `.sixteen` bundles, or host-specific config state is read or mutated.
3. **Clean-Room & Secret Hygiene (`INV-FW-03`):**
   - Zero literal `dm-crypt` key filenames or key bytes, zero RFC 1918 LAN IPs, and zero local host absolute paths (`C:\...`, `/home/<user>/...`) may appear in any committed preset, audit script, workflow, test, or specification.
4. **WSL2 / `D:\` Out-of-Tree Build Policy:**
   - Local developer and subagent verification MUST run inside WSL2 using `wsl-*` presets (`$HOME/builds/livesp16/<preset>`) with `ulimit -c 0` — never generating `build/` or `deliverables/` on `C:\`.

---

## 3. Technical Specification (`PR-E1A`)

### 3.1 CMake `APP_TSAN` Option, Presets & Mutual-Exclusion Guards (`AC-E1A-02`)

#### 3.1.1 `APP_TSAN` Option & Compile/Link Flags
- Add `option(APP_TSAN "Build with ThreadSanitizer (host only)" OFF)` in `CMakeLists.txt` (sibling to `APP_SANITIZERS` and `APP_RT_CHECKS`).
- When `APP_TSAN=ON`:
  - `cmake/Flags.cmake` applies `-fsanitize=thread -fno-omit-frame-pointer` (and `-g` via `RelWithDebInfo`) to both `target_compile_options` and `target_link_options` in `app_target_defaults()`, while keeping `APP_FP_FLAGS` (`-ffp-contract=off -fno-math-errno`) intact.
  - Because `APP_PLATFORM` is host (`headless` or `linux`), TSan is restricted strictly to host execution (`x86_64` / native Linux).

#### 3.1.2 Mandatory `FATAL_ERROR` Mutual-Exclusion Guards
At CMake configure time (`CMakeLists.txt` / `cmake/Flags.cmake`), `APP_TSAN=ON` MUST immediately abort with `message(FATAL_ERROR ...)` if any of the following incompatible options are active:
1. **`APP_TSAN=ON` + `APP_SANITIZERS=ON`:** ThreadSanitizer and AddressSanitizer/UBSan shadow-memory layouts are ABI-incompatible in LLVM/GCC runtimes.
2. **`APP_TSAN=ON` + `APP_RT_CHECKS=ON`:** `RealtimeContract` allocation hooks / `malloc` interposition conflict with TSan's custom `libtsan` allocator interceptors and skew race attribution.
3. **`APP_TSAN=ON` + `APP_PLATFORM=imx6`:** Target `armel` (`glibc 2.13`, 32-bit `softfp`) has no TSan runtime and cannot link `-fsanitize=thread`.

#### 3.1.3 Canonical CMake Presets (`CMakePresets.json` & `CMakeUserPresets.json`)
- **`CMakePresets.json` (CI & Shared):**
  - `headless-tsan`: inherits `base`, `APP_PLATFORM=headless`, `CMAKE_BUILD_TYPE=RelWithDebInfo`, `APP_TSAN=ON`, `APP_SANITIZERS=OFF`, `APP_RT_CHECKS=OFF`.
  - `headless-relsan`: inherits `base`, `APP_PLATFORM=headless`, `CMAKE_BUILD_TYPE=RelWithDebInfo`, `APP_SANITIZERS=ON`, `APP_RT_CHECKS=ON`, `APP_TSAN=OFF` (detects release-only optimization interactions with ASan/UBSan + RT allocation checks).
- **`CMakeUserPresets.json` (Local WSL2 Out-of-Tree on `D:\`):**
  - `wsl-headless-tsan`: inherits `headless-tsan`, `binaryDir: "$env{HOME}/builds/livesp16/headless-tsan"` (+ matching `buildPreset` and `testPreset` with `outputOnFailure: true`).
  - `wsl-headless-relsan`: inherits `headless-relsan`, `binaryDir: "$env{HOME}/builds/livesp16/headless-relsan"` (+ matching `buildPreset` and `testPreset`).

### 3.2 Two-Tier `.clang-tidy` Configuration (`AC-E1A-03`)

To establish progressive static hygiene without breaking `PR-E1A` (`continue-on-error: true` diagnostic sweep first, remediation + enforcement in `PR-E1B`), `PR-E1A` defines a **2-tier `.clang-tidy` hierarchy**:

1. **Tier 1 — Repository Root `.clang-tidy`:**
   - Applies to all `livesp16` source modules (`base`, `core`, `dsp`, `fx`, `engine`, `model`, `params`, `edit`, `presets`, `midi`, `sync`, `audio`, `plugin`, `domain`, `services`, `surface`, `viewmodel`, `gui`, `app`) via `HeaderFilterRegex` scoped to `^.*/src/(base|core|dsp|fx|engine|model|params|edit|presets|midi|sync|audio|plugin|domain|services|surface|viewmodel|gui|app)/.*` (excluding `third_party/`).
   - Sets **`WarningsAsErrors: '*'`** so every enabled check produces a deterministic non-zero exit when invoked without `--keep-going`, while diagnostic CI runs use `--keep-going` to harvest the full violation catalog in one pass.
   - Enables foundational correctness, modernization, bugprone, and performance checks (`bugprone-*`, `performance-*`, `modernize-*`, `readability-*` curated to match C++20 ISO rules and `-ffp-contract=off` without noisy stylistic churn).
2. **Tier 2 — Strict Real-Time Subtree `.clang-tidy` (`src/dsp/.clang-tidy`, `src/engine/.clang-tidy`, `src/fx/.clang-tidy`, `src/midi/.clang-tidy`):**
   - Uses `InheritParentConfig: true`.
   - Explicitly appends strict RT numeric/loop safety checks:
     - **`bugprone-narrowing-conversions`** (catches silent `double`/`float`/`size_t` -> `int`/`float` truncation in sample counts, filter coefficients, and MIDI/buffer indices).
     - **`clang-analyzer-security.FloatLoopCounter`** (forbids floating-point loop induction variables in audio/DSP loops).

### 3.3 Native `scripts/ci-audit.sh` Audit Runner (`AC-E1A-04`)

`scripts/ci-audit.sh` provides a single, self-contained POSIX/Bash entry point runnable both locally in WSL2 and inside GitHub Actions:

| Flag / Mode | Required Argument(s) | Authoritative Behavior & Verification Scope |
| :--- | :--- | :--- |
| `--lint` | None | Runs `python3 tools/lint/check-deps.py`, `python3 tools/lint/lint-specifics.py`, `python3 tools/lint/rt-lint.py`, and `python3 tools/release/test_release_tools.py`. Fails immediately (`exit != 0`) on any violation. |
| `--rt-audit` | `<build_dir>` | Inspects ELF symbols/sections (`nm`, `readelf`, `objdump` / `arm-linux-gnueabi-*` cross-tools when armel) across: <br>1. **`src/app/livesp16`** (verifying **`Slim-LTO`** expectations / no forbidden dynamic/RT regressions); <br>2. **`engine::`, `dsp::`, `fx::`, `plugin::`** namespaces/symbols; <br>3. **4 pure DSP TUs** (`src/dsp/`: `Asrc.cpp`, `DelayLine.cpp`, `Filters.cpp`, `Oscillator.cpp`, `Ramps.cpp`, `SampleBuffer.cpp`, `SampleOps.cpp` — specifically auditing the 4 core pure-DSP kernel units without UI/OS symbol contamination); <br>4. **5 UI-isolated RT static libraries** (`app_base`, `app_dsp`, `app_fx`, `app_engine`, `app_plugin` — verifying zero linkage/reference to `gui::`, `surface::`, `viewmodel::`, `EGL`/`GLES`, `X11`, and **zero `freesp16` / `deck::` symbol or namespace leakage**). |
| `--clang-tidy` | `<build_dir> [--keep-going]` | Consumes `<build_dir>/compile_commands.json` filtered to `src/**` TUs (excluding `third_party/`). Without `--keep-going`, fails on the first non-zero `clang-tidy` exit; with `--keep-going`, sweeps all TUs, records per-TU diagnostics and counts, and exits non-zero at end if findings > 0 (allowing CI diagnostic step with `continue-on-error: true` to upload complete logs). |
| `--armel-opt` | `<build_dir>` | Deterministic replacement/wrapper for inline H-4 verification: parses `<build_dir>/compile_commands.json` for `src/` TUs and verifies every entry's final optimization flag is `-O2` or `-O3`, failing cleanly on `-O0`, `-O1`, `-Os`, or missing flags. |
| `--all` | `<build_dir>` | Executes `--lint`, `--rt-audit <build_dir>`, `--armel-opt <build_dir>` (when `compile_commands.json` targets `imx6`/armel Release), and `--clang-tidy <build_dir>` in sequence. |

> **Zero Legacy Symbol Leakage Rule:** `--rt-audit` MUST explicitly verify zero `freesp16` or `deck::` symbol/namespace leakage in `SP16:LIVE` RT libraries and the final `src/app/livesp16` binary, aligning with `livesp16` clean-room decoupling from legacy `freesp16`.

### 3.4 CI & Release Workflow Architecture (`.github/workflows/ci.yml` & `release.yml`) (`AC-E1A-01`, `AC-E1A-05`, `AC-E1A-06`)

#### 3.4.1 Blocking Preservation (`7/7` Existing Gates)
All `7` existing CI gates remain strictly blocking (`continue-on-error` omitted / `false`):
1. `lint` (`layers and lint`: `check-deps.py`, `lint-specifics.py`, `rt-lint.py`, `test_release_tools.py`)
2. `sdk` (`CLAP SDK example`: standalone `sdk/sp16-clap` build `-Werror` + `check-plugin.sh`)
3. `bench` (`benchmarks (linux-release, regression gate)`: same-VM 2-pass paired `HEAD` vs `BASE` regression gate `>20%` & `>=100 ns` fail, `>10%` warn)
4. `build (linux-gcc)` (`APP_SANITIZERS=ON`, unit tests + `smoke-boot.sh`)
5. `build (linux-clang)` (`APP_RT_CHECKS=ON`, unit tests + `smoke-boot.sh`)
6. `build (headless)` (`APP_SANITIZERS=ON`, unit tests + `smoke-boot.sh`)
7. `armel` (`unit-armel` + `H-4` `-O2/-O3` + `check-glibc.sh <= 2.13` + `gen_app_info.py --check` + `armel-headless` QEMU NEON parity via `scripts/armel-check.sh`) — gating `publish-nightly` (`needs: [lint, build, bench, sdk, armel]`).

#### 3.4.2 New Diagnostic Jobs & `armel` Diagnostic Step (`continue-on-error: true`)
`PR-E1A` adds `4` standalone diagnostic jobs in `ci.yml` plus `1` diagnostic step inside `armel`:
1. **`diag-tsan` (`tsan`):** Configures & builds `headless-tsan` (`RelWithDebInfo`, `APP_TSAN=ON`), runs `ctest` (`TSAN_OPTIONS="halt_on_error=0:second_deadlock_stack=1"` for full sweep) + `smoke-boot.sh`, sets `continue-on-error: true`, prints summary to `$GITHUB_STEP_SUMMARY`, and uploads `diag-tsan` text log artifact.
2. **`diag-rt-audit` (`rt-audit`):** Builds `linux-release` and `linux-clang`, runs `scripts/ci-audit.sh --rt-audit build/linux-release` and `scripts/ci-audit.sh --rt-audit build/linux-clang` with `continue-on-error: true`, prints finding counts to `$GITHUB_STEP_SUMMARY`, and uploads `diag-rt-audit` text log artifact.
3. **`diag-clang-tidy` (`clang-tidy`):** Configures `linux-clang` and `headless`, executes `scripts/ci-audit.sh --clang-tidy build/linux-clang --keep-going` and `scripts/ci-audit.sh --clang-tidy build/headless --keep-going` with `continue-on-error: true`, prints per-tier counts to `$GITHUB_STEP_SUMMARY`, and uploads `diag-clang-tidy` text log artifact.
4. **`diag-relsan` (`relsan`):** Configures & builds `headless-relsan` (`RelWithDebInfo`, `APP_SANITIZERS=ON`, `APP_RT_CHECKS=ON`), runs `ctest` + `smoke-boot.sh` with `continue-on-error: true`, prints summary to `$GITHUB_STEP_SUMMARY`, and uploads `diag-relsan` text log artifact.
5. **`armel` `--rt-audit` Diagnostic Step:** Runs `scripts/ci-audit.sh --rt-audit build/unit-armel` and `scripts/ci-audit.sh --rt-audit build/armel-headless` inside `armel` job with `continue-on-error: true`, appending to summary and uploading `diag-armel-rt-audit` text log artifact.

> **Nightly Isolation Rule:** `publish-nightly` continues to depend strictly on `[lint, build, bench, sdk, armel]` so non-blocking `diag-*` jobs never block or corrupt nightly pre-releases during `PR-E1A`.

#### 3.4.3 Mandatory `timeout-minutes` Across `ci.yml` and `release.yml` (`AC-E1A-06`)
Every job in both `.github/workflows/ci.yml` and `.github/workflows/release.yml` MUST declare an explicit `timeout-minutes` cap sized to its workload (e.g., `10–15` min for `lint`/`sdk`/`verify`/`publish*`, `25–35` min for `build`/`bench`/`diag-*`, `40–45` min for `armel`/`build-armel`/`build-linux`) to prevent stalled runner lockups.

### 3.5 Tooling & Workflow Unit Tests (`tests/`) (`AC-E1A-08`)

Automated tests added under `tests/` (integrated into `ctest` / Python tooling test suite) MUST verify:
1. **`scripts/ci-audit.sh --lint`:** Passes cleanly on clean repo state and exits `0`.
2. **`scripts/ci-audit.sh --armel-opt`:** Passes on synthetic/fixture `compile_commands.json` where all `src/` units end in `-O2`/`-O3`, and **fails (`exit != 0`)** when a `src/` unit uses `-O0`, `-O1`, `-Os`, or lacks an optimization flag.
3. **`APP_TSAN` CMake `FATAL_ERROR` Guards:** Invoking `cmake` in an isolated scratch build directory fails at configure time when `APP_TSAN=ON` is combined with: (a) `APP_SANITIZERS=ON`, (b) `APP_RT_CHECKS=ON`, or (c) `APP_PLATFORM=imx6`.
4. **Workflow YAML Invariants (`ci.yml` & `release.yml`):** Parses both YAML files and asserts: (a) every job in `ci.yml` and `release.yml` defines a positive integer `timeout-minutes`; (b) the `7` blocking gates (`lint`, `build`, `bench`, `sdk`, `armel`, `publish-nightly`) do NOT set `continue-on-error: true`; (c) the `4` new diagnostic jobs (`diag-tsan`, `diag-rt-audit`, `diag-clang-tidy`, `diag-relsan`) and `armel` `--rt-audit` step carry `continue-on-error: true` and upload `diag-*` artifacts.

---

## 4. Domain Invariants & Diagnostic Lifecycle FSM

### 4.1 Binding Invariants (`INV-E1A-01` .. `INV-E1A-07`)

| ID | Invariant | Enforcement / Proof |
| :---: | :--- | :--- |
| **`INV-E1A-01`** | **Zero `src/**` Mutation in `PR-E1A`** | `git diff --name-only <base>..HEAD -- src/` MUST return `0` files. |
| **`INV-E1A-02`** | **Zero Regression on `7/7` Existing Blocking Gates** | `lint`, `sdk`, `bench`, `build (linux-gcc, linux-clang, headless)`, `armel`, `publish-nightly` stay strictly blocking. |
| **`INV-E1A-03`** | **`APP_TSAN` Mutual Exclusion** | `APP_TSAN=ON` is compile-time/configure-time incompatible with `APP_SANITIZERS=ON`, `APP_RT_CHECKS=ON`, and `APP_PLATFORM=imx6` (`FATAL_ERROR`). |
| **`INV-E1A-04`** | **No `freesp16` / `deck::` Leakage & RT/UI Isolation** | `--rt-audit` enforces zero UI/EGL/X11 symbols and zero `freesp16`/`deck::` leakage across the `5` UI-isolated RT libs (`app_base`, `app_dsp`, `app_fx`, `app_engine`, `app_plugin`). |
| **`INV-E1A-05`** | **SMP Core Binding Preservation (`ADR-TWL-03`)** | Audio/DSP concurrency remains pinned strictly to **Core 1 (`Role::Audio`) + Core 3 (`Role::Dsp`)**. **NO 2nd `ForkJoin` worker on Core 2** (`Role::Clock`, `Role::MidiIn`, `Role::MidiOut`, `Role::Panel`, `Role::Stream`) in `PR-E1A`, `PR-E1B`, or `PR-E1C`. |
| **`INV-E1A-06`** | **100% Job Timeout Coverage** | Every job in `.github/workflows/ci.yml` and `.github/workflows/release.yml` defines an explicit `timeout-minutes`. |
| **`INV-E1A-07`** | **Mandatory Diagnostic Review Gate Between `PR-E1A` and `PR-E1B`** | No fix PR (`PR-E1B`) may start until GitHub CI completes on `PR-E1A` and all `4+1` `diag-*` artifact logs are triaged into a categorized review artifact. |

### 4.2 Hybrid Diagnostic Lifecycle State Machine (`PR-E1A -> PR-E1B -> PR-E1C`)

```text
[S0: BASELINE_FROZEN (two-layer, 0 src/** edits)]
  │ (PR-E1A: CMake APP_TSAN + Presets + .clang-tidy + ci-audit.sh + ci.yml/release.yml + tooling tests)
  ▼
[S1: LOCAL_WSL2_VERIFIED (AC-E1A-09)]
  │ (--lint PASS, wsl-headless-tsan/relsan configure+build PASS, --rt-audit on linux-release PASS, test_release_tools.py PASS)
  ▼
[S2: CI_HYBRID_RUN (AC-E1A-10)]
  ├── Blocking 7/7 != GREEN ──► [BLOCKED: Fix PR-E1A infra/tooling only; 0 src/** edits]
  └── Blocking 7/7 == GREEN + diag-{tsan,rt-audit,clang-tidy,relsan,armel-rt-audit} uploaded
        │
        ▼
[S3: MANDATORY_PAUSE_AND_TRIAGE]  ◄── HARD STOP BEFORE ANY REMEDIATION
  │ (Categorize every TSan, ELF RT-audit, clang-tidy, and RelSan finding into review artifact)
  ▼
[S4: PR-E1B (Remediation + Promote 4 Gates to Blocking + Release Gating)]
  │ (All 11 gates GREEN blocking)
  ▼
[S5: PR-E1C (DSP Hardening Core 1+3 ADR-TWL-03, WSOLA 1.0x, Flight-Recorder, tests_stress_soak, L4 100%)]
```

---

## 5. Epics & Wave Breakdown (`PR-E1A`)

| Epic | Scope & Deliverables | Target Wave | Primary Verification Gates |
| :---: | :--- | :---: | :--- |
| **`E1`** | **CMake `APP_TSAN`, Guards & Preset Matrix:** Add `APP_TSAN` option + `FATAL_ERROR` guards (`APP_SANITIZERS`, `APP_RT_CHECKS`, `APP_PLATFORM=imx6`) in `CMakeLists.txt`/`cmake/Flags.cmake`; add `headless-tsan` and `headless-relsan` in `CMakePresets.json`; add `wsl-headless-tsan` and `wsl-headless-relsan` in `CMakeUserPresets.json`. | **Wave 1A** | CMake configure matrix + WSL2 `wsl-headless-tsan` / `wsl-headless-relsan` build |
| **`E2`** | **2-Tier `.clang-tidy` & `scripts/ci-audit.sh`:** Author root `.clang-tidy` (`WarningsAsErrors: '*'`, all `livesp16` modules) + strict `src/{dsp,engine,fx,midi}/.clang-tidy` (`bugprone-narrowing-conversions`, `clang-analyzer-security.FloatLoopCounter`); implement native `scripts/ci-audit.sh` (`--lint`, `--rt-audit`, `--clang-tidy [--keep-going]`, `--armel-opt`, `--all`). | **Wave 1B** | `ci-audit.sh --lint`, `--rt-audit` on `linux-release`, `--clang-tidy --keep-going` |
| **`E3`** | **Workflows (`ci.yml` & `release.yml`):** Add `timeout-minutes` to every job in `ci.yml` & `release.yml`; add `4` diagnostic jobs (`diag-tsan`, `diag-rt-audit`, `diag-clang-tidy`, `diag-relsan`) + `armel` `--rt-audit` step (`continue-on-error: true`, `diag-*` artifacts, summaries) while keeping all `7` existing gates blocking. | **Wave 1C** | Workflow YAML invariant test + GitHub Actions run |
| **`E4`** | **Tooling & Guard Unit Tests (`tests/`):** Add deterministic unit tests for `--lint`, `--armel-opt` pass/fail, `APP_TSAN` CMake `FATAL_ERROR` guards, and `ci.yml`/`release.yml` YAML invariants. | **Wave 2** | `ctest` + `python3 tools/release/test_release_tools.py` |
| **`E5`** | **WSL2 Local Certification, GitHub CI Diagnostic Harvest & Categorized Review Pause:** Certify `AC-E1A-09` in WSL2 (`ulimit -c 0`), verify `7/7` blocking GREEN on GitHub CI (`AC-E1A-10`), collect all `diag-*` artifacts, and publish categorized triage review before any `PR-E1B` work. | **Waves 3–6** | `AC-E1A-01..10` `100%` satisfied + `ATLAS-SYNC FRESH` |

---

## 6. Measurable Acceptance Criteria (`AC-E1A-01` .. `AC-E1A-10`)

| AC ID | Requirement | Quantitative Acceptance Criterion | Linked Epic |
| :---: | :--- | :--- | :---: |
| **`AC-E1A-01`** | **7 Existing CI Gates Strictly Blocking** | `lint` (`layers and lint`), `sdk` (`CLAP SDK example`), `bench` (same-VM paired regression gate), `build (linux-gcc)`, `build (linux-clang)`, `build (headless)`, and `armel` (`unit-armel` + `H-4` + `glibc <= 2.13` + `armel-headless` QEMU + `publish-nightly` trigger) remain `100%` blocking (`continue-on-error` absent/false). | `E3` |
| **`AC-E1A-02`** | **`APP_TSAN`, Presets & `FATAL_ERROR` Guards** | `APP_TSAN` CMake option exists; `headless-tsan` (`RelWithDebInfo`, `-fsanitize=thread`), `headless-relsan` (`RelWithDebInfo`, ASan/UBSan + `APP_RT_CHECKS=ON`), and matching `wsl-*` out-of-tree presets configure and build; CMake aborts with `FATAL_ERROR` when `APP_TSAN=ON` is paired with `APP_SANITIZERS=ON`, `APP_RT_CHECKS=ON`, or `APP_PLATFORM=imx6`. | `E1` |
| **`AC-E1A-03`** | **2-Tier `.clang-tidy`** | Root `.clang-tidy` enforces `WarningsAsErrors: '*'` across `base\|core\|dsp\|fx\|engine\|model\|params\|edit\|presets\|midi\|sync\|audio\|plugin\|domain\|services\|surface\|viewmodel\|gui\|app`; `src/{dsp,engine,fx,midi}/.clang-tidy` inherit root and add `bugprone-narrowing-conversions,clang-analyzer-security.FloatLoopCounter`. | `E2` |
| **`AC-E1A-04`** | **Native `scripts/ci-audit.sh`** | Supports `--lint`, `--rt-audit <build_dir>`, `--clang-tidy <build_dir> [--keep-going]`, `--armel-opt <build_dir>`, and `--all <build_dir>`; `--rt-audit` inspects `src/app/livesp16` (`Slim-LTO`), `engine::`, `dsp::`, `fx::`, `plugin::`, `4` pure DSP TUs, and `5` UI-isolated RT libs with `0` `freesp16`/`deck::` leakage. | `E2` |
| **`AC-E1A-05`** | **4 Diagnostic CI Jobs + `armel` `--rt-audit`** | `ci.yml` adds `tsan`, `rt-audit` (`linux-release` + `linux-clang`), `clang-tidy` (`--keep-going` on `linux-clang` + `headless`), `relsan` (`headless-relsan`), plus `armel` `--rt-audit` step (`unit-armel` & `armel-headless`), all with `continue-on-error: true`, uploading `diag-*` text logs and writing `$GITHUB_STEP_SUMMARY` tables. | `E3` |
| **`AC-E1A-06`** | **Job `timeout-minutes` Coverage** | `100%` of jobs in `.github/workflows/ci.yml` and `.github/workflows/release.yml` declare explicit positive integer `timeout-minutes` (`0` unbounded jobs). | `E3` |
| **`AC-E1A-07`** | **Zero `src/**` Edits (Strict SoD)** | `git diff --name-only <base>..HEAD -- src/` returns `0` changed files throughout `PR-E1A`. | `E1..E5` |
| **`AC-E1A-08`** | **Tooling & Workflow Unit Tests (`tests/`)** | Automated tests in `tests/` verify `--lint` pass, `--armel-opt` pass & fail cases, all `3` `APP_TSAN` CMake `FATAL_ERROR` guards, and `ci.yml`/`release.yml` YAML invariants (`100%` pass). | `E4` |
| **`AC-E1A-09`** | **WSL2 Local Verification** | Inside WSL2 (`ulimit -c 0`, out-of-tree `$HOME/builds/livesp16/`): `scripts/ci-audit.sh --lint` exits `0`; `wsl-headless-tsan` and `wsl-headless-relsan` configure & build; `scripts/ci-audit.sh --rt-audit` executes cleanly on `linux-release`; `python3 tools/release/test_release_tools.py` exits `0`. | `E5` |
| **`AC-E1A-10`** | **GitHub CI Harvest & Mandatory Pause** | GitHub CI completes `7/7` blocking GREEN + `4` `diag-*` artifact logs (plus `armel` `--rt-audit` log) collected into a categorized review artifact before any merge or opening `PR-E1B`. | `E5` |

---

## 7. Explicit Out-of-Scope Ledger (`PR-E1B` & `PR-E1C` Boundary Guard)

To prevent scope creep during `PR-E1A`, the following work is **explicitly excluded from `PR-E1A`** and reserved for downstream PRs:

| Deferred Item | Target PR | Rationale |
| :--- | :---: | :--- |
| Fixing data races, `clang-tidy` warnings, ELF RT leaks, or `RelWithDebInfo` sanitizer crashes | **`PR-E1B`** | `PR-E1A` captures an untainted diagnostic baseline over `two-layer` before any `src/**` fix. |
| Removing `continue-on-error: true` from `tsan`, `rt-audit`, `clang-tidy`, `relsan`, or adding them to `release.yml` | **`PR-E1B`** | Gates can only become blocking after empirical findings from `PR-E1A` are resolved. |
| `vol == 0` culling, flattened `(rack, track)` partitioning across **Core 1 `Audio` + Core 3 `Dsp`** (NO 2nd `ForkJoin` worker on Core 2 per `ADR-TWL-03`) | **`PR-E1C`** | Audio/DSP engine refactor requires clean `PR-E1B` static/TSan/RT baseline first. |
| `1.0x` WSOLA fast-path, lock-free RT Flight-Recorder, Multi-Rack `tests_stress_soak` pyramid, L4 `100%` mutant kill | **`PR-E1C`** | Follow-up performance, telemetry, soak, and mutation certification wave. |
