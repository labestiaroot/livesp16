# `tests/` — Forensic QA, Boundary Fuzzing & Parity Rules (`livesp16`)

## 1. Strict Separation of Duties (SoD — Rule #13)
- **QA Isolation (`tests/` vs `src/`):** QA sessions and `qa-*` subagents modifying `tests/` MUST NEVER create, edit, or patch production code under `src/` (nor `docs/` or `knowledge-vault/` outside an explicit Wave 0 spec task).
- **No Weakened Assertions:** If a test fails due to a defect in `src/`, report the exact failing assertion, input vector, and symbol to the Orchestrator so the responsible `dev-*` owner fixes `src/`. Never relax tolerances or delete assertions to force green builds.

## 2. CMake Discovery & Dual-Target Build Gates (`tests/CMakeLists.txt`)
- **Auto-Discovery (`CONFIGURE_DEPENDS`):**
  - `tests/unit/<module>/*.cpp` compiles into `tests_<module>` (Catch2 v3.7.1, CTest label `unit:<module>`).
  - `tests/snapshot/*.cpp` compiles into `tests_snapshot` (label `snapshot`).
  - `tests/unit/<area>/test_*.py` registers as CTest `"<area>: <stem>"` (`SKIP_RETURN_CODE 77`).
  - `tests/golden/*/cases.json` (`tests/golden/CMakeLists.txt`) registers parity, tolerance, and `[fault: <f>]` tests (label `golden`).
  - Native builds use `DISCOVERY_MODE POST_BUILD`; cross builds use `PRE_TEST` (`CMAKE_CROSSCOMPILING`).
- **Mandatory Verification Matrix (`CMakePresets.json`):**
  1. **WSL2 `headless`:** Debug build with `APP_SANITIZERS=ON` (`ASan`/`UBSan`), `APP_RT_CHECKS=ON`, and `-Werror` (`cmake --preset headless && cmake --build --preset headless && ctest --preset headless`).
  2. **ARMv7 Cross-Compile & ABI (`unit-armel` / `armel-headless`):** Verify `unit-armel` (`APP_PLATFORM=imx6`) compiles cleanly and run `scripts/armel-check.sh` (`armel-headless` under `qemu-arm` + `toolchain/check-glibc.sh` ensuring `<= GLIBC_2.13`).

## 3. Forensic QA Laws (`ADR-008`, `ADR-011` & `SPEC-TO-TEST-MATRIX-V4.md`)
1. **Zero Static-String Tests (Banned):** NEVER validate C++, DSP, routing, or UI behavior by reading `src/` files (`std::ifstream`, `fs.readFileSync`, `readText`) and matching substrings (`code.includes(...)`, `string::find(...)`). Every test MUST link against and invoke compiled symbols from `src/`, asserting runtime state, memory/disk effects, numerical parity, or rendered pixels.
2. **Mandatory Double-Impact Assertions:**
   - **State + Undo/Redo:** Verify return status AND bit-exact `Undo` + `Redo` restoration across `model::Project` / `edit::UndoStack` without stack pollution on no-ops.
   - **Disk Immutability (`H-1` / `H-9`):** Capture pre-call directory/bundle state and assert zero mutations and zero orphan `.tmp` files under `EROFS`, `chmod 0555`, `Fault::ReadOnlyFs`, `Fault::NoSpace`, or crash injection.
   - **Adversarial & OOB Fuzzing:** Exercise `NaN`, `+Inf`/`-Inf`, negative counts/indices, out-of-bounds `>= kScenes` / `kTracks` / `kPatterns` / `kMaxChainSlots`, truncated CBOR payloads, and cyclic sidechain graphs (`SidechainGraph` / `Topology` DAG rejection).
3. **DSP & Studio Suite Gates:**
   - **ARM NEON Parity (`qemu-arm`):** Verify scalar vs ARM NEON equivalence (`<= 1e-5f` ULP/epsilon, `-ffp-contract=off` in golden subjects) and `FPSCR.FZ | FPSCR.DN` (`0x63000010`) denormal flushing on `Role::Audio`, `Role::Dsp`, and CLAP entry points.
   - **Idle-Sleep Silence:** Assert `-90 dBFS` tail convergence (`FxProcessor::kSilentTailThreshold`), `activeScenesMask == 0` skip behavior, and click-free wake-up (`<= 64` frames).
   - **Zero RT Allocations:** Run real-time paths under `APP_RT_CHECKS=ON` (`base::rt::RealtimeContract`) asserting `0` heap allocations/frees/locks.
   - **L4 Sandbox Mutation Readiness:** Write strict boundary and value assertions (`<=` vs `<`, sign flips, off-by-one `kPatterns - 1`, bypass guards) capable of killing `100%` (`N/N`) of L4 sandbox mutants.
4. **Snapshot (`SoftRasterizer`) & Fixture Hygiene:**
   - Keep `tests/snapshot/v1/*.dl` and golden fixtures immutable; emit `.ppm`/`.dl` diff artifacts only inside `${APP_ARTIFACT_DIR}`.
   - Restore permissions (`chmod`) and delete all temporary directories/files in teardown (`Catch2` RAII / `SECTION` cleanup) so `git status` stays clean.

## 4. `ATLAS-SYNC` & Repository Hygiene (`INV-FW-03`)
- **Formatting & Secrets:** Enforce pure LF (`\n`) line endings, zero unfinished-work placeholders, and zero `INV-FW-03` violations (no host paths, no RFC 1918 private IPs, no literal `dm-crypt` key filenames or key bytes).
- **Atlas & Linter Sync:** Whenever test files or test counts under `tests/` change, rebuild `dist/livesp16-atlas/index/` via `python3 projects/livesp16/tools/atlas/build-livesp16-corpus.py`, verify `--check` reports `FRESH`, run `npm.cmd test` (`tests/sp16-atlas-mcp.test.js`, `tests/unified-atlas-and-hal.test.js`), and keep `check-deps.py`, `rt-lint.py`, and `lint-specifics.py` at `0` findings.
