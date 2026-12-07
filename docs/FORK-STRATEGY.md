# Fork Strategy & Upstream Sync Governance (`livesp16`)

`livesp16` (**Live Sixteen**) is an active downstream fork of [`freesp16/freesp16`](https://github.com/freesp16/freesp16), hosted at [`labestiaroot/livesp16`](https://github.com/labestiaroot/livesp16).

Since **v2 (`0.2.0`)**, `livesp16` is based on the clean **0% JUCE** `freesp16 v2` architecture (`upstream/main` @ `af37701`, C++20 + CMake/Ninja + modular `src/` layers + direct ALSA/EGL/GLES2/Wayland/X11/CLAP backends).

## 1. Remote Topology & Safety Guardrails

| Remote | URL | Purpose | Push Policy |
| --- | --- | --- | --- |
| `origin` | `https://github.com/labestiaroot/livesp16.git` | Primary fork development (`main` and `v2/**` branches) | Allowed |
| `upstream` | `https://github.com/freesp16/freesp16.git` | Read-only reference to upstream `freesp16/freesp16` | **DISABLED** (`pushurl = DISABLED`) |

Keeping `upstream` push disabled prevents accidental pushes to the upstream community repository.

## 2. Legacy `v1` Archive (`archive/v1-juce`)

The prior JUCE-based `v1` baseline is preserved permanently at:

- Branch: `archive/v1-juce`
- Annotated tag: `v1-legacy-8a437bf` (commit `8a437bf`)

This archive is retained as a read-only reference for future plugin/Zynthian porting and historical comparison, while all active SP-16 firmware development targets the `0%` JUCE `v2` architecture.

## 3. Upstream Sync Cadence

- Before starting a rework milestone or pulling upstream bugfixes:
  1. `git fetch upstream --tags`
  2. Integrate `upstream/main` cleanly onto a dedicated integration branch (e.g., `v2/**`) and verify `tools/lint/` (`check-deps.py`, `lint-specifics.py`, `rt-lint.py`) plus `cmake --preset headless` / `linux-gcc` / `linux-clang` tests and `scripts/smoke-boot.sh`.
- Keep `livesp16` modifications modular across `src/{base,hal,dsp,fx,model,params,edit,engine,audio,midi,sync,plugin,services,domain,surface,viewmodel,gui,platform,app}` so upstream merges stay low-conflict and pass `tools/lint/check-deps.py`.

## 4. Identity & Line-Ending Parity

- **Identity:** `CMakeLists.txt` (`project(livesp16 VERSION 0.2.0 ...)`), `src/app/CMakeLists.txt` (target `livesp16`, ELF `.note.appinfo` `"Live Sixteen"` / `org.livesp16.app`), `LIVESP16_` environment prefix, `livesp16.conf`, `livesp16-data/`, and `packaging/linux/livesp16.desktop`.
- **LF line endings:** Repository git config enforces `core.autocrlf = false` so shell scripts (`scripts/*.sh`, `toolchain/*.sh`, `packaging/linux/*.sh`) execute identically on Linux CI, WSL2, and target toolchains.

## 5. Licensing & Clean-Room Compliance (`AGPL-3.0-only` + `LICENSING.md`)

- **License:** `livesp16` v2 aligns with upstream's dual-licensing model: **AGPL-3.0-only** ([LICENSE](../LICENSE)) or commercial licence ([LICENSING.md](../LICENSING.md)), with the plug-in SDK (`sdk/sp16-clap`) under **MIT** and permissive third-party dependencies documented in [THIRD_PARTY.md](../THIRD_PARTY.md).
- **Vivante `-fb` & System Libraries:** GPU rendering resolves EGL/GLES2 dynamically at runtime via `dlopen()` (`platform/shared/linux/display/EglSurface`). Proprietary `.so` binaries must **never** be committed to Git or bundled into release archives.
- **Strict Clean-Room Rule (`INV-FW-03`):** Never commit vendor firmware, `.UPD` packages, cryptographic keys, RFC 1918 LAN IPs, host paths, proprietary assets, or decompiled code.

## 6. Dual-Track Branching (`two-layer` = SP16:LIVE vs `main` = Classic Base) & Bidirectional HAL Sync

`livesp16` maintains two parallel release tracks under **Option A**:

| Track | Branch | Purpose | Nightly Channel | USB Slot (`bootmenu`) |
| --- | --- | --- | --- | --- |
| **SP16:LIVE** *(Featured)* | `two-layer` | 16×16 concurrent multi-rack live performance OS (`Rack` stereo buses, `DeviceChain`, Studio DSP, `GlobalVoicePool`, 3-scope patterns) | `nightly-twl` | `livesp16-twl` / `livesp16-twl-dev` (`livesp16-twl-data/`) |
| **Classic Base** | `main` | Conservative classic 16-track SP-16 workflow modernized & hardware burn-in baseline | `nightly` | `livesp16` / `livesp16-dev` (`livesp16-data/`) |

### Bidirectional HAL & Optimization Rules
1. **Never cross-merge** `main` and `two-layer` directly (so SP16:LIVE model/engine/UI refactors never leak into Classic Base `main`, and Classic Base state never overwrites `two-layer`).
2. **Isolate hardware/HAL/OS/GPU/toolchain commits:** Fixes or optimizations touching `src/base/os/**`, `src/platform/imx6/**`, `src/gui/render/GlesRenderer.cpp`, `src/services/store/AtomicWriter.*`, `toolchain/**`, or `cmake/**` must land in dedicated atomic commits/PRs (`fix(imx6):`, `perf(imx6):`, `hal:`, `hw:`) separate from feature commits.
3. **Propagate via `git cherry-pick -x`:** Tag PRs targeting `main` with `sync:twl` (or PRs targeting `two-layer` with `sync:base`) so [`.github/workflows/sync-cherry-pick.yml`](../.github/workflows/sync-cherry-pick.yml) automatically opens a clean `cherry-pick -x` mirror PR on the sibling track.
4. **Parallel local checkouts via `git worktree`:** Keep `projects/livesp16/` on `two-layer` / `feat/twl-*` and `projects/livesp16-base/` on `main` so both tracks can be built, tested, and synced concurrently without branch-switch collisions.
5. **Long-term convergence:** Shared SP-16 hardware primitives converge toward `projects/sp16-hal/` (and portable upstream fixes toward `freesp16/deck`) so hardware fixes are authored once.
