---
id: threat-model-pr-e1a
status: approved
target: livesp16-0.2.0-pr-e1a
version: 0.2.0-dev
date: 2026-12-09
author: security-director (red-team-critic)
tier: Tier S
branch: feat/e1a-hybrid-ci-diagnostic-baseline
linked_prd: projects/livesp16/docs/00-inception/PRD-PR-E1A-HYBRID-CI.md
invariants_enforced:
  - INV-E1A-01
  - INV-E1A-02
  - INV-E1A-03
  - INV-E1A-04
  - INV-E1A-05
  - INV-E1A-06
  - INV-E1A-07
  - INV-FW-03
  - ERR-12
  - ABI-SOFTFP
sanitization_policy: "Strict INV-FW-03 clean-room hygiene: zero dm-crypt key material/filenames, zero RFC 1918 private IPs, zero host absolute paths, zero placeholder tokens"
---

# Threat Model & Security Specification — `SP16:LIVE` `PR-E1A` (Hybrid CI/CD Infrastructure & Diagnostic Baseline)

> **Status:** `SEALED (Wave 0 — Binding Security Specification for PR-E1A)`
> **Product & Scope:** `SP16:LIVE` (`projects/livesp16/`, `org.livesp16.app`, `AGPL-3.0-only`, Pure C++20, `0% JUCE`), branch `feat/e1a-hybrid-ci-diagnostic-baseline`, **strictly `0` edits under `src/**`** (`INV-E1A-01`).
> **Target Hardware:** Pioneer DJ TORAIZ SP-16 (`NXP i.MX6Quad`, `4x Cortex-A9`, `Vivante GC2000` OpenGL ES 2.0 `fbdev`, `1 GiB DDR3`, `armel softfp <= GLIBC_2.13`, universal HAL `projects/sp16-hal/` / `libsp16_hal.a`).
> **Authoritative Inputs:** [`PRD-PR-E1A-HYBRID-CI.md`](./PRD-PR-E1A-HYBRID-CI.md), [`.github/workflows/ci.yml`](../../.github/workflows/ci.yml), [`.github/workflows/release.yml`](../../.github/workflows/release.yml), [`CMakeLists.txt`](../../CMakeLists.txt), [`cmake/Flags.cmake`](../../cmake/Flags.cmake), [`CMakePresets.json`](../../CMakePresets.json), [`toolchain/Dockerfile`](../../toolchain/Dockerfile), [`toolchain/cross.cmake`](../../toolchain/cross.cmake).
> **Clean-Room Policy (`INV-FW-03`):** Zero `dm-crypt` key filenames or key bytes, zero literal RFC 1918 private IPv4 addresses, zero local host user absolute paths (`${WORKSPACE_ROOT}` / `$HOME` / repo-relative paths only), and zero placeholder markers.

---

## 1. Attack Surface & Security Objectives (`PR-E1A`)

`PR-E1A` introduces static, dynamic, ELF/RT-boundary, and thread-safety diagnostics (`APP_TSAN`, `headless-tsan`, `headless-relsan`, 2-tier `.clang-tidy`, `scripts/ci-audit.sh`, `4` diagnostic CI jobs + `armel` `--rt-audit`, and mandatory `timeout-minutes` across `ci.yml`/`release.yml`) **without modifying `src/**`**.

Because `PR-E1A` expands CI automation, compiler/sanitizer build flags, shell/Python ELF inspection scripts, and downloadable diagnostic artifacts (`diag-*`), its primary security risks center on five surfaces:

1. **CI/CD Token Privilege, Triggers & Command Injection (`CWE-78`, `CWE-269`):** Preventing untrusted `workflow_dispatch` inputs, PR contexts, or `${{ ... }}` template interpolations from executing arbitrary commands in `ci.yml` or `release.yml`, while isolating `permissions: contents: write` exclusively to `publish-nightly` and `publish`.
2. **Audit Script Input & Argument Injection (`CWE-78`, `CWE-22`, `CWE-426`):** Ensuring `scripts/ci-audit.sh` safely parses `compile_commands.json` and object/archive lists via parameterized `python3 - ... sys.argv` and null-delimited `find -print0 | xargs -0` without `eval` or unquoted path expansion.
3. **Cross-Build Sanitizer Contamination (`CWE-843`, `CWE-704`):** Guaranteeing `APP_TSAN=ON` (and `APP_SANITIZERS=ON`) can **never** leak `-fsanitize=thread` or `-fsanitize=address,undefined` instrumentation into `APP_PLATFORM=imx6` builds (`libsp16_hal`, `glibc <= 2.13`, `arm-linux-gnueabi` built with `--disable-libsanitizer`), nor collide with `APP_SANITIZERS=ON` or `APP_RT_CHECKS=ON`.
4. **RT Engine Binary & ABI Integrity via `--rt-audit` (`CWE-248`, `CWE-400`, `CWE-662`, `CWE-284`):** Detecting compiler-emitted `std::__throw_*` / exception unwind leaks in `noexcept` RT paths, unintended heap allocator/mutex calls, UI/X11/Wayland/EGL symbol leakage across the `5` UI-isolated RT static libraries (`app_base`, `app_dsp`, `app_fx`, `app_engine`, `app_plugin`), and legacy `freesp16` / `deck::` leakage.
5. **Clean-Room Artifact & Supply-Chain Hygiene (`CWE-200`, `CWE-532`, `CWE-829`, `INV-FW-03`):** Scrubbing/normalizing `diag-*` artifacts and `$GITHUB_STEP_SUMMARY` against host path, RFC 1918 IP, or key-material leaks; isolating `ccache` keys per sanitizer/preset; enforcing `ulimit -c 0`; and preventing `continue-on-error: true` diagnostic jobs from affecting `publish-nightly` or `release.yml`.

---

## 2. Trust Boundaries (`TB-E1A-01` .. `TB-E1A-05`)

```mermaid
flowchart TB
    subgraph TB1["TB-E1A-01: GitHub Events & Inputs vs. Workflow Runners"]
        EV["PR / Push / workflow_dispatch\n(inputs.version, inputs.export_toolchain,\ngithub.event.pull_request.base.sha)"]
        RUN["ci.yml & release.yml Jobs\n(Default: contents: read, pull_request only)"]
    end

    subgraph TB2["TB-E1A-02: Build Metadata vs. scripts/ci-audit.sh"]
        DB["compile_commands.json & Build Tree\n(src/** TUs, *.a, livesp16 ELF)"]
        AUD["scripts/ci-audit.sh\n(--lint, --rt-audit, --clang-tidy, --armel-opt, --all)"]
    end

    subgraph TB3["TB-E1A-03: Host Sanitizer Flags vs. SP-16 imx6 Cross ABI"]
        CFG["CMake Options\n(APP_TSAN, APP_SANITIZERS, APP_RT_CHECKS)"]
        IMX["APP_PLATFORM=imx6 Cross Build\n(armel softfp, glibc <= 2.13, libsp16_hal)"]
    end

    subgraph TB4["TB-E1A-04: UI / OS Layer vs. Real-Time Engine ELFs"]
        UI["gui:: / surface:: / viewmodel::\nX11 / Wayland / EGL / freesp16 / deck::"]
        RT["5 RT Static Libs + 4 DSP TUs + livesp16\n(app_base, app_dsp, app_fx, app_engine, app_plugin)"]
    end

    subgraph TB5["TB-E1A-05: Diagnostic Logs vs. Public Artifacts & Releases"]
        DIAG["diag-* Artifacts & Step Summaries\n(continue-on-error: true, INV-FW-03 clean)"]
        REL["publish-nightly & release.yml publish\n(contents: write, SHA256SUMS)"]
    end

    EV -->|"env: + SemVer regex allowlist\n(never inline ${{ }} in run:)"| RUN
    DB -->|"python3 sys.argv + find -print0 | xargs -0"| AUD
    CFG -->|"3+1 FATAL_ERROR guards\n(zero sanitizer flags in imx6)"| IMX
    UI -.->|"Blocked by --rt-audit\n& check-deps.py"| RT
    RUN -->|"Sanitized text logs only\n(no secrets, no core dumps)"| DIAG
    DIAG -.->|"Isolated: NEVER in publish needs[]"| REL
```

### 2.1 Trust Boundary Inventory

| ID | Trust Boundary | Assets & Flows Crossing Boundary | Threat Assumptions |
| :--- | :--- | :--- | :--- |
| **`TB-E1A-01`** | **GitHub Triggers & `workflow_dispatch` ↔ Runners** | `inputs.version`, `inputs.prerelease`, `inputs.draft`, `inputs.export_toolchain`, `github.event.pull_request.base.sha`, `matrix.preset`, `GITHUB_OUTPUT`. | Command injection (`CWE-78`) via `${{ ... }}` expansion inside `run:`, `$GITHUB_OUTPUT` newline injection, `pull_request_target` secret/token escalation. |
| **`TB-E1A-02`** | **Build Metadata / Paths ↔ `scripts/ci-audit.sh`** | `<build_dir>`, `compile_commands.json`, `.a` archives, ELF binaries, `clang-tidy` file lists. | Word-splitting / argument injection (`CWE-78`) in `xargs` or inline Python string interpolation, path traversal (`CWE-22`) via untrusted `<build_dir>`. |
| **`TB-E1A-03`** | **Host Sanitizers ↔ `imx6` `armel` Target ABI** | `-fsanitize=thread`, `-fsanitize=address,undefined`, `RealtimeContract.cpp` allocator hook, `libsp16_hal`, `glibc <= 2.13`. | Silent injection of `__tsan_*` / `__asan_*` / `__ubsan_*` symbols or incompatible allocator/shadow-memory runtimes into `imx6` (`--disable-libsanitizer`) or mixed-sanitizer host builds. |
| **`TB-E1A-04`** | **Non-RT / UI / Legacy Layers ↔ RT Engine ELFs** | `app_base`, `app_dsp`, `app_fx`, `app_engine`, `app_plugin`, `src/dsp/` pure DSP TUs, `src/app/livesp16` (`Slim-LTO`). | `std::__throw_*` unwinding in `noexcept` paths, unintended `malloc`/`new`/`mutex` emissions, `X11`/`Wayland`/`EGL`/`gui::` leakage, `freesp16`/`deck::` leakage. |
| **`TB-E1A-05`** | **Diagnostic Outputs ↔ `diag-*` Artifacts & Releases** | `diag-tsan`, `diag-rt-audit`, `diag-clang-tidy`, `diag-relsan`, `diag-armel-rt-audit`, `$GITHUB_STEP_SUMMARY`, `ccache`, `publish-nightly`. | Host paths / RFC 1918 IPs / key leaks (`INV-FW-03`), `ccache` ABI pollution across presets, core-dump disk exhaustion, unblocked broken releases. |

---

## 3. Existing Codebase Observations & Gap Audit

Inspection of the current `two-layer` baseline prior to `PR-E1A` reveals four concrete security gaps that `PR-E1A` must remediate or prevent:

1. **Active `CWE-78` / `$GITHUB_OUTPUT` Injection Surface in `release.yml:52-88`:**
   - `release.yml:11-15` accepts a free-form `workflow_dispatch` string input `version`.
   - `release.yml:79-84` writes `echo "version=$version" >> "$GITHUB_OUTPUT"` without validating `INPUT_VERSION` against a strict SemVer regex or rejecting newlines/shell metacharacters.
   - `release.yml:88` executes `python3 tools/release/check-release.py --verify "${{ steps.meta.outputs.version }}"`. Because GitHub Actions performs `${{ ... }}` textual substitution **before** bash parses quotes, any `"` + `$(...)` or `; cmd #` payload in `version` achieves shell command injection (`CWE-78`) during `verify` (even though downstream steps at lines `164, 238, 268-269, 293-294` safely use `env:`).
   - Additionally, `release.yml:271` uses un-delimited `(cd release-assets && LC_ALL=C ls -1 | sort | xargs sha256sum > SHA256SUMS)` instead of null-delimited `find ... -print0 | sort -z | xargs -0`.
2. **Inline `${{ ... }}` Context Expressions in `ci.yml` `run:` Blocks:**
   - `ci.yml:72, 75, 76, 77, 94` interpolate `${{ matrix.preset }}`, `ci.yml:129-130` interpolate `${{ github.event.pull_request.base.sha }}`, and `ci.yml:243` interpolates `${{ github.workspace }}` directly inside `run:` scripts. While `matrix.preset` is currently a fixed literal list (`[linux-gcc, linux-clang, headless]`), `PR-E1A` must follow zero-inline-`${{ }}` discipline across all modified and new jobs by binding expressions via `env:`.
3. **Missing `APP_SANITIZERS=ON` + `APP_PLATFORM=imx6` Configure-Time Guard (`cmake/Flags.cmake:45-48`):**
   - `CMakeLists.txt:21-22` defines `APP_RT_CHECKS` and `APP_SANITIZERS`, and `cmake/Flags.cmake:45-48` applies `-fsanitize=address,undefined` whenever `APP_SANITIZERS` is `ON` — with **no configure-time `FATAL_ERROR` guard** if `APP_PLATFORM=imx6`. Although `toolchain/Dockerfile:48` builds GCC 13 with `--disable-libsanitizer`, relying on a late linker error rather than an immediate configure-time `FATAL_ERROR` creates an unsafe gap if an external or custom toolchain is ever invoked.
4. **Zero `timeout-minutes` Caps in `ci.yml` (`5` Jobs) and `release.yml` (`4` Jobs):**
   - All existing jobs in both workflows currently inherit GitHub's 360-minute default timeout, exposing runner capacity to DoS (`CWE-400`) on deadlocked TSan/ASan/QEMU runs.

---

## 4. STRIDE + CWE Threat Matrix (`TM-E1A-01` .. `TM-E1A-10`)

| ID | STRIDE | CWE | Affected Surface / File | Attack Vector / Failure Mode | Technical & Safety Impact | Severity (CVSS v3.1) | Mandatory Control |
| :--- | :--- | :--- | :--- | :--- | :--- | :---: | :--- |
| **`TM-E1A-01`** | Tampering / EoP | `CWE-78`, `CWE-94` | `.github/workflows/release.yml:11-15, 52-88` | Manual `workflow_dispatch` caller supplies crafted `inputs.version` containing newlines (corrupting `$GITHUB_OUTPUT`) or `" $(cmd) #"` evaluated via `${{ steps.meta.outputs.version }}` inside `run:` at line 88. | Arbitrary shell execution on `ubuntu-24.04` runner (`verify` job), tampering with release metadata outputs passed to `build-armel`, `build-linux`, and `publish`. | **High (7.5)** | `CTRL-E1A-01` |
| **`TM-E1A-02`** | Tampering | `CWE-78`, `CWE-20` | `.github/workflows/ci.yml:72-94, 129-130, 243`, `diag-*` jobs, `release.yml:271` | Future or modified `${{ ... }}` expression inside inline `run:` shell (e.g., branch names, PR titles, preset names, workspace paths) or un-delimited `ls -1 \| xargs` (`release.yml:271`). | Shell command injection (`CWE-78`) or option/argument splitting on filenames containing spaces/quotes. | **High (7.2)** | `CTRL-E1A-01` |
| **`TM-E1A-03`** | Tampering | `CWE-78`, `CWE-22`, `CWE-426` | `scripts/ci-audit.sh` (`--rt-audit`, `--clang-tidy`, `--armel-opt`, `--all`) | Unquoted `$build_dir`, `eval` on `compile_commands.json` `"command"` strings, un-parameterized shell variable injection into `python3 -c` heredocs, or whitespace/newline splitting in `xargs` without `-0`. | Arbitrary command execution from tampered `compile_commands.json` / paths, directory traversal out of build tree (`CWE-22`), or false audit bypass. | **High (7.4)** | `CTRL-E1A-02` |
| **`TM-E1A-04`** | Elevation of Privilege / Repudiation | `CWE-269`, `CWE-250`, `CWE-863` | `.github/workflows/ci.yml:27-28, 320-325`, `diag-*` jobs | Granting `contents: write` at workflow top level, switching `pull_request` to `pull_request_target`, or wiring `diag-tsan` / `diag-rt-audit` / `diag-clang-tidy` / `diag-relsan` into `publish-nightly.needs`. | Untrusted PR code gains write token / secrets access, or non-blocking `continue-on-error: true` diagnostic failures silently corrupt or gate nightly artifacts. | **Critical (8.6)** | `CTRL-E1A-03` |
| **`TM-E1A-05`** | Tampering / Supply Chain | `CWE-829`, `CWE-1357`, `CWE-345` | `ci.yml` (`ccache-action@v1`, `checkout@v5`, `docker/build-push-action@v7`), `diag-*` | Shared `ccache` keys across incompatible sanitizer/platform presets (`headless` vs `headless-tsan` vs `headless-relsan` vs `unit-armel`), or compromised unpinned third-party action tags. | Cache eviction thrashing or object-file ABI contamination between TSan/ASan and Release/armel; upstream action tag hijacking (`CWE-829`). | **Medium (6.4)** | `CTRL-E1A-03` |
| **`TM-E1A-06`** | Integrity / Availability (Hardware/ABI) | `CWE-843`, `CWE-704`, `CWE-682` | `CMakeLists.txt`, `cmake/Flags.cmake`, `CMakePresets.json`, `projects/sp16-hal/` | Enabling `APP_TSAN=ON` (or `APP_SANITIZERS=ON`) alongside `APP_PLATFORM=imx6`, or pairing `APP_TSAN=ON` with `APP_SANITIZERS=ON` or `APP_RT_CHECKS=ON`. | Injects `-fsanitize=thread` / ASan/UBSan shadow-memory runtime or `glibc > 2.13` / `libtsan` dependencies into `armel softfp` (`--disable-libsanitizer`) or `libsp16_hal` consumers; allocator interposition collision with `RealtimeContract.cpp` breaks TSan attribution. | **Critical (8.1)** | `CTRL-E1A-04` |
| **`TM-E1A-07`** | Availability / Crash (DoS) | `CWE-248`, `CWE-703`, `CWE-400` | `src/engine/`, `src/dsp/`, `src/fx/`, `src/app/livesp16` (audited by `--rt-audit`) | Absence of `-fno-exceptions` in `cmake/Flags.cmake` allows standard library templates (`std::span`, `at()`, `std::variant`, `std::function`) to emit `std::__throw_*` / `__cxa_throw` / `_Unwind_Resume` inside `noexcept` RT functions. | `std::terminate()` instant crash during live SP-16 audio performance or heap allocation inside `__cxa_allocate_exception` on `SCHED_FIFO` Core 1 / Core 3 threads (`rt-lint.py` blind spot). | **High (7.6)** | `CTRL-E1A-05` |
| **`TM-E1A-08`** | Availability / Privilege / Isolation | `CWE-400`, `CWE-662`, `CWE-362`, `CWE-284` | `app_base`, `app_dsp`, `app_fx`, `app_engine`, `app_plugin`, `src/dsp/` pure TUs, `src/app/livesp16` | Compiler/linker pulls `operator new`/`malloc`/`free`, `std::mutex`/`pthread_mutex_lock`, `gui::`/`surface::`/`viewmodel::`, `X11`/`Wayland`/`EGL`/`GLES`, or legacy `freesp16`/`deck::` symbols into RT static libs or pure DSP TUs. | Priority inversion / audio XRUNs (`128x3 = 2.90 ms`), `ERR-12` Vivante `galcore` VMA interference, `ABI-SOFTFP` violation, or clean-room `freesp16` symbol leakage (`INV-E1A-04`). | **High (7.8)** | `CTRL-E1A-05` |
| **`TM-E1A-09`** | Denial of Service (Runner / Host Disk) | `CWE-400`, `CWE-835` | `ci.yml`, `release.yml`, `CMakeUserPresets.json` (`wsl-headless-tsan`, `wsl-headless-relsan`) | Jobs lack `timeout-minutes`; `diag-tsan` runs with `TSAN_OPTIONS="halt_on_error=0:second_deadlock_stack=1"` triggering livelocks; ASan/TSan/QEMU crashes write multi-GiB core dumps on WSL2 (`%TEMP%\wsl-crashes\`). | Stalled CI runners burn quota up to 360 min (`AC-E1A-06` violation); host `C:\` disk exhaustion during WSL2 diagnostic runs. | **Medium (6.5)** | `CTRL-E1A-06` |
| **`TM-E1A-10`** | Information Disclosure | `CWE-200`, `CWE-532`, `CWE-312` | `diag-{tsan,rt-audit,clang-tidy,relsan,armel-rt-audit}` artifacts, `$GITHUB_STEP_SUMMARY` | `RelWithDebInfo` DWARF stack traces, `clang-tidy` diagnostics, or `compile_commands.json` dumps expose developer workstation paths, RFC 1918 IPs, or sensitive test-fixture constants in public CI artifacts. | Violation of `INV-FW-03` clean-room hygiene across uploaded `diag-*` bundles and workflow step summaries. | **Medium (6.2)** | `CTRL-E1A-07` |

---

## 5. Mandatory Security Controls (`CTRL-E1A-01` .. `CTRL-E1A-07`)

### `CTRL-E1A-01` — GitHub Actions Expression & `workflow_dispatch` Hardening (`CWE-78`, `AC-E1A-01`, `AC-E1A-05`)
1. **Zero Inline `${{ ... }}` in `run:` Shells:** Every workflow expression (`inputs.*`, `steps.*.outputs.*`, `needs.*.outputs.*`, `matrix.*`, `github.event.*`, `github.workspace`) in modified/added `ci.yml` and `release.yml` steps MUST be bound to explicit `env:` variables and referenced in POSIX/Bash as double-quoted `"$VAR"`.
2. **`release.yml` `workflow_dispatch` SemVer Validation:** In `release.yml:verify` (`Resolve release metadata`), validate `INPUT_VERSION` against `^v?[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?$` (rejecting newlines, spaces, quotes, and command substitutions) **before** appending to `$GITHUB_OUTPUT`, and bind `VERSION: ${{ steps.meta.outputs.version }}` via `env:` on `release.yml:88`.
3. **Null-Delimited Checksum Generation:** Replace `ls -1 | sort | xargs sha256sum` (`release.yml:271`) with `find . -maxdepth 1 -type f ! -name SHA256SUMS -print0 | LC_ALL=C sort -z | xargs -0 sha256sum > SHA256SUMS`.

### `CTRL-E1A-02` — `scripts/ci-audit.sh` Parameterization & Safe Traversal (`CWE-78`, `CWE-22`, `AC-E1A-04`)
1. **Strict Shell Preamble & No `eval`:** Start with `#!/usr/bin/env bash` and `set -euo pipefail`. Never pass JSON `"command"` fields from `compile_commands.json` to `sh -c` or `eval`; parse compiler flags via `shlex.split()` in Python only.
2. **Parameterized Python `sys.argv`:** Pass all shell paths/flags as positional CLI arguments (`python3 - "$COMPILE_DB" "$BUILD_DIR" ... <<'PY'`), reading `sys.argv[1:]` safely without bash variable interpolation inside Python source literals.
3. **Null-Delimited File Enumeration:** Use `find ... -print0 | xargs -0 -r` (or Python `subprocess.run(cmd_list, shell=False)`) whenever invoking `nm`, `readelf`, `objdump`, or `clang-tidy` on discovered files/archives, passing `--` before positional file operands (`nm --defined-only -C -- "$target"`).
4. **Build Directory Canonicalization:** Validate `<build_dir>` exists as a regular directory and resolve its canonical path (`cd "$build_dir" && pwd -P`), ensuring `compile_commands.json` TU filtering restricts audit targets strictly to repository `src/` files (excluding `third_party/` and build-generated paths unless explicitly whitelisted for `src/app/livesp16`).

### `CTRL-E1A-03` — Least-Privilege Workflow Permissions, Isolation & Cache Partitioning (`CWE-269`, `CWE-829`, `AC-E1A-01`, `AC-E1A-05`)
1. **Least-Privilege `permissions:`:** Keep top-level `permissions: contents: read` on both `ci.yml:27-28` and `release.yml:27-28`. Never add `contents: write`, `packages: write`, `security-events: write`, or `pull_request_target` to CI or `diag-*` jobs. Keep `contents: write` confined exclusively to `publish-nightly` (`ci.yml:324-325`) and `publish` (`release.yml:253-254`).
2. **Nightly & Release Isolation:** Keep `publish-nightly.needs` strictly `[lint, build, bench, sdk, armel]` and `release.yml` strictly independent of `diag-*` jobs during `PR-E1A`.
3. **7/7 Blocking Gate Integrity:** Never apply `continue-on-error: true` to `lint`, `sdk`, `bench`, `build`, `armel`, `publish-nightly`, or any job in `release.yml`. Apply `continue-on-error: true` **only** to `diag-tsan`, `diag-rt-audit`, `diag-clang-tidy`, `diag-relsan`, and the `armel` `--rt-audit` step (`AC-E1A-05`), enforced by automated YAML tests (`AC-E1A-08`).
4. **Isolated `ccache` Keys:** Each diagnostic job (`headless-tsan`, `headless-relsan`, `linux-clang`, `linux-release`, `headless`) MUST use a distinct `ccache-action` `key:` so TSan/RelSan/Debug `.o` artifacts never evict or cross-contaminate `linux-release` or `unit-armel`.

### `CTRL-E1A-04` — CMake Sanitizer Mutual-Exclusion & `imx6` Hard Block (`CWE-843`, `INV-E1A-03`, `AC-E1A-02`)
1. **Mandatory `FATAL_ERROR` Matrix (`CMakeLists.txt` / `cmake/Flags.cmake`):**
   - `APP_TSAN=ON` AND `APP_SANITIZERS=ON` -> `message(FATAL_ERROR ...)` (TSan vs ASan/UBSan shadow-memory conflict).
   - `APP_TSAN=ON` AND `APP_RT_CHECKS=ON` -> `message(FATAL_ERROR ...)` (`RealtimeContract.cpp` global `operator new/delete` hook vs `libtsan` allocator interception).
   - `APP_TSAN=ON` AND `APP_PLATFORM STREQUAL "imx6"` -> `message(FATAL_ERROR ...)` (no `libtsan` on `armel softfp`, `glibc <= 2.13`, `--disable-libsanitizer`; protects `livesp16` and `libsp16_hal` `imx6` builds).
   - **Defense-in-Depth Recommendation:** Also enforce `APP_SANITIZERS=ON` AND `APP_PLATFORM STREQUAL "imx6"` -> `message(FATAL_ERROR ...)` so ASan/UBSan can never silently instrument `imx6` target code or `libsp16_hal` even if a non-standard cross-compiler is passed.
2. **Verify Non-Leakage on `armel`:** `scripts/ci-audit.sh --rt-audit` and `toolchain/check-glibc.sh` on `unit-armel` / `armel-headless` verify zero `__tsan_*`, `__asan_*`, or `__ubsan_*` symbols and strict `GLIBC_2.13` compliance.
3. **Preset Isolation:** `headless-tsan` sets `APP_PLATFORM=headless`, `CMAKE_BUILD_TYPE=RelWithDebInfo`, `APP_TSAN=ON`, `APP_SANITIZERS=OFF`, `APP_RT_CHECKS=OFF`. `headless-relsan` sets `APP_PLATFORM=headless`, `CMAKE_BUILD_TYPE=RelWithDebInfo`, `APP_TSAN=OFF`, `APP_SANITIZERS=ON`, `APP_RT_CHECKS=ON`. Local `wsl-headless-tsan` / `wsl-headless-relsan` write strictly under `$env{HOME}/builds/livesp16/...` (never `C:\`).

### `CTRL-E1A-05` — Binary ELF `--rt-audit` Security & Layer Enforcement (`CWE-248`, `CWE-400`, `CWE-284`, `INV-E1A-04`)
`scripts/ci-audit.sh --rt-audit <build_dir>` inspects compiled ELF objects, static archives, and final binary (`nm` / `readelf` / `objdump`, using `arm-linux-gnueabi-*` automatically for `armel` ELFs):
1. **Pure DSP Kernel TUs (`src/dsp/`):** Audits the pure DSP kernel translation units (`Asrc.cpp`, `DelayLine.cpp`, `Filters.cpp`, `Oscillator.cpp`, `Ramps.cpp`, `SampleBuffer.cpp`, `SampleOps.cpp` — specifically the `4` core pure-DSP TUs per `PRD §3.3`) for **zero** unintended heap allocators (`operator new`, `malloc`, `calloc`, `realloc`, `free`), locks (`std::mutex`, `pthread_mutex_lock`), exception throws (`std::__throw_*`, `__cxa_throw`, `__cxa_allocate_exception`, `_Unwind_Resume`), I/O (`printf`, `fprintf`, `fopen`, `std::cout`/`cerr`), or UI/OS symbols.
2. **`5` UI-Isolated RT Static Libraries (`app_base`, `app_dsp`, `app_fx`, `app_engine`, `app_plugin`):**
   - Verifies **zero** symbol/reference leakage to `gui::`, `surface::`, `viewmodel::`, `libX11`/`XOpenDisplay`/`XPutImage`, `libwayland`, `libEGL`/`egl*`, or `libGLESv2`/`gl*`.
   - Verifies **zero** legacy `freesp16` or `deck::` namespace/symbol leakage (`INV-E1A-04`).
   - Audits and reports (classified for `PR-E1B` triage) `std::__throw_*`, `__cxa_throw`, heap allocation, and mutex symbol presence inside `engine::`, `dsp::`, `fx::`, and `plugin::` namespaces.
3. **Final Executable (`src/app/livesp16`):**
   - Verifies `Slim-LTO` / release expectations and confirms `DT_NEEDED` / `.dynsym` integrity (zero unexpected X11/GL `DT_NEEDED` in headless/armel builds, zero `freesp16`/`deck::` leakage, zero sanitizer symbols on `armel`, and `app-info` note compliance alongside `gen_app_info.py --check`).

### `CTRL-E1A-06` — Bounded Execution & Crash-Dump Hygiene (`CWE-400`, `INV-E1A-06`, `AC-E1A-06`)
1. **100% Job `timeout-minutes`:** Every job in `ci.yml` (`lint`, `build`, `bench`, `sdk`, `armel`, `publish-nightly`, `diag-tsan`, `diag-rt-audit`, `diag-clang-tidy`, `diag-relsan`) and `release.yml` (`verify`, `build-armel`, `build-linux`, `publish`) MUST define an explicit positive integer `timeout-minutes` (`10–15` min lightweight jobs, `25–35` min host/diagnostic builds, `40–45` min `armel` cross/QEMU jobs), verified by unit test (`AC-E1A-08`).
2. **Core-Dump Suppression (`ulimit -c 0`):** All WSL2 and CI test invocations for `headless-tsan`, `headless-relsan`, and `armel-headless` run under `ulimit -c 0` to prevent multi-GiB crash dumps from filling `%TEMP%\wsl-crashes\` or runner storage.

### `CTRL-E1A-07` — `INV-FW-03` Artifact Sanitization & Triage Isolation (`CWE-200`, `CWE-532`, `INV-FW-03`)
1. **Log Normalization:** `scripts/ci-audit.sh` strips repository root prefixes before printing diagnostics so logs emit clean repo-relative paths (`src/...`), avoiding host directory exposure.
2. **Short Retention & Text-Only `diag-*` Uploads:** Upload `diag-tsan`, `diag-rt-audit`, `diag-clang-tidy`, `diag-relsan`, and `diag-armel-rt-audit` as bounded-retention plain-text artifacts (`retention-days: 14` or `7`), never raw core dumps or internal firmware blobs.
3. **Pre-Triage Clean-Room Verification:** Before transitioning from `[S2: CI_HYBRID_RUN]` to `[S3: MANDATORY_PAUSE_AND_TRIAGE]`, verify collected `diag-*` logs contain zero literal RFC 1918 IPv4 addresses, zero host user paths, and zero `dm-crypt` key material (`INV-FW-03`).

---

## 6. Hardware Safety & `sp16_safety_preflight` Audit Record

Although `PR-E1A` makes `0` edits to `src/**` and targets host/diagnostic tooling plus non-intrusive `armel` ELF inspection, `sp16_safety_preflight` was executed across all three planned rule surfaces (CMake guards, `scripts/ci-audit.sh` shell audit patterns, and CI workflow hardening rules) plus this specification:

| Checked Surface | `language` | Verdict | Findings | Notes / Recorded Enforcement |
| :--- | :---: | :---: | :---: | :--- |
| Planned CMake `APP_TSAN` / `APP_SANITIZERS` `FATAL_ERROR` guards & flags | `text` | **`PASS`** | `0` | Zero hardware/ABI violations; blocks `imx6` cross-contamination at configure time. |
| Planned `ci.yml` / `release.yml` workflow hardening rules | `text` | **`PASS`** | `0` | Confirms `permissions: contents: read`, `env:` binding, `timeout-minutes`, and `INV-FW-03` scrubbing. |
| Initial `sh` draft containing device-path literal in comment + `open(sys.argv[1]).read()` | `sh` | **`BLOCK` (`H-05`)** | `1` (Critical) | **Preflight Edge-Case Caught:** Naive comment mentioning a protected GPIO char-device path near inline Python `open(...).read()` triggers `H-05` regex matching. |
| Remediated `scripts/ci-audit.sh` shell rules (`pathlib.Path(sys.argv[1]).read_text(...)`, clean comments) | `sh` | **`PASS`** | `0` | Clean `PASS` (`0` findings); Wave 1B implementation MUST keep `ci-audit.sh` free of hardware device literals and pass `sp16_safety_preflight`. |
| `ADR-TWL-03` Core Affinity & Hardware Survival Rules (`H-05`, `ERR-11`, `ERR-12`, `ZERO-FLASH`) | `text` | **`PASS`** | `0` | `PR-E1A` modifies zero runtime threads, preserves Core 1 (`Audio`) + Core 3 (`Dsp`), and runs zero target hardware mutations. |

---

## 7. Wave 0 Gate & Downstream Hand-Off (`PR-E1A` -> `PR-E1B` -> `PR-E1C`)

1. **Strict `PR-E1A` Boundary (`INV-E1A-01`):** No production file under `src/**` may be altered to silence `clang-tidy`, `--rt-audit`, `TSan`, or `RelSan` findings during `PR-E1A`.
2. **Mandatory Categorized Review Gate (`INV-E1A-07`):** Upon `PR-E1A` CI completion (`7/7` blocking gates GREEN + `4` `diag-*` jobs + `armel` `--rt-audit` artifact uploaded), execution pauses at `[S3: MANDATORY_PAUSE_AND_TRIAGE]`. Every empirical finding is triaged by severity/CWE before opening `PR-E1B`.
3. **Gate Promotion Criteria (`PR-E1B`):** Only after all categorized `PR-E1A` findings are remediated in `PR-E1B` may `continue-on-error: true` be removed from `tsan`, `rt-audit`, `clang-tidy`, `relsan`, and `armel` `--rt-audit`, and promoted into `release.yml`.
