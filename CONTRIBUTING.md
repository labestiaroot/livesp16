# Contributing to Live Sixteen (`livesp16`)

Contributions, bug reports, hardware diagnostics, and pull requests for the Live Sixteen (`livesp16`) rework are welcome at [labestiaroot/livesp16](https://github.com/labestiaroot/livesp16).

## Fork vs. Upstream Guidelines

- **LiveSP16-specific features** (Track Machine #0 Nested Rack, standalone MC-707 live suite, Dual-Core RT & Vivante `-fb` optimizations, stage resilience) belong in [labestiaroot/livesp16](https://github.com/labestiaroot/livesp16).
- **General baseline fixes** applicable to upstream `freesp16` should remain cleanly isolated so they can also be proposed upstream to [freesp16/freesp16](https://github.com/freesp16/freesp16) when appropriate. See [docs/FORK-STRATEGY.md](docs/FORK-STRATEGY.md).

## Pull Request & Code Standards

- **Bugs:** [Open an issue](https://github.com/labestiaroot/livesp16/issues/new/choose) with the `livesp16` version/commit, whether it runs on the instrument or Linux desktop, and reproduction steps. On hardware, attach `bootmenu.log` from the USB stick.
- **Local CI gates:** Every change must pass `ci/run-local.sh lint host`. Changes touching hardware targets, toolchain, or platform drivers must also pass `ci/run-local.sh armel glibc`.
- **Audio thread safety:** New audio-path code must add a benchmark under `tests/bench/` and stay within budget. Zero heap allocations, locks, sleeps, or blocking I/O are allowed on real-time audio threads (`tools/rt-lint.py` enforces this).
- **Module boundaries:** A module may only depend on layers below it (`tools/check-deps.py`). Prefer self-registration patterns for screens, effects, and controllers.
- **Single-source identity:** The project's machine name, display name, and reverse-DNS identifier live solely in `cmake/ProjectIdentity.cmake` (`tools/check-identity.sh`).
- **Clean-room & no firmware:** Never commit firmware images, AES keys, update files (`.UPD`), disk images, proprietary binaries, disassembly, or recordings/assets extracted from official software (`tools/check-no-firmware.sh`). Keep LF (`\n`) line endings on all files.
- **Changelog:** Update the `[Unreleased]` section of [CHANGELOG.md](CHANGELOG.md) for notable changes.
- **Commit messages:** Imperative subject line of at most 72 characters; use the commit body to explain why.

By contributing, you agree that your contribution is licensed under **GPL-3.0-or-later** ([LICENSE](LICENSE)), matching the rest of this repository.
