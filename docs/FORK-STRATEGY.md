# Fork Strategy & Upstream Sync Governance (`livesp16`)

`livesp16` (**Live Sixteen**) is an active downstream fork of [`freesp16/freesp16`](https://github.com/freesp16/freesp16), hosted at [`labestiaroot/livesp16`](https://github.com/labestiaroot/livesp16).

## 1. Remote Topology & Safety Guardrails

| Remote | URL | Purpose | Push Policy |
| --- | --- | --- | --- |
| `origin` | `https://github.com/labestiaroot/livesp16.git` | Primary fork development (`main` and feature branches) | Allowed |
| `upstream` | `https://github.com/freesp16/freesp16.git` | Read-only reference to upstream `freesp16/freesp16` | **DISABLED** (`pushurl = DISABLED`) |

Keeping `upstream` push disabled prevents accidental pushes to the upstream community repository.

## 2. Upstream Sync Cadence

- Before starting a rework milestone or pulling upstream bugfixes:
  1. `git fetch upstream --tags`
  2. Integrate `upstream/main` cleanly onto a dedicated integration branch (or `main` via fast-forward / clean merge) and verify `ci/run-local.sh lint host`.
  3. Record synced upstream commits under `## [Unreleased]` in [CHANGELOG.md](../CHANGELOG.md).
- Keep `livesp16` modifications modular across `src/{core,engine,services,io,ui,platform,app}` so upstream merges stay low-conflict.

## 3. Single-Source Identity & Line-Ending Parity

- **Identity isolation:** Project naming (`livesp16`, `Live Sixteen`, `org.livesp16.app`, version) is centralized in `cmake/ProjectIdentity.cmake`. Do not hardcode project names in C++, CMake targets, or CI files; `tools/check-identity.sh` enforces this in CI.
- **LF line endings:** Repository git config enforces `core.autocrlf = false` and `core.eol = lf` so shell scripts (`tools/*.sh`, `scripts/*.sh`, `ci/*.sh`, `toolchain/*.sh`) execute identically on Linux CI, WSL2, and macOS.

## 4. Clean-Room & Licensing Compliance (`GPL-3.0` + `GPLv3 §1`)

- **License:** All source code in `livesp16` is licensed under **GPL-3.0-or-later** ([LICENSE](../LICENSE)), compatible with JUCE (`AGPLv3` / `GPLv3`).
- **Vivante `-fb` System Library Exception (`GPLv3 §1`):** GPU acceleration on target hardware resolves `libGAL-fb.so`, `libEGL-fb.so`, and `libGLESv2-fb.so` dynamically at runtime via `dlopen()` (`tools/gen-gl-dispatch.py`) from the instrument's system libraries. Proprietary `.so` binaries must **never** be committed to Git or bundled into release archives.
- **Strict Clean-Room Rule:** Never commit vendor firmware, `.UPD` packages, cryptographic keys, proprietary assets, or decompiled code (`tools/check-no-firmware.sh` fails CI on any violation).
