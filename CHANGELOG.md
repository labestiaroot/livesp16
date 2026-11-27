# Changelog

All notable changes to Live Sixteen (`livesp16`) are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added
- Bootstrapped the `livesp16` (`Live Sixteen`, `org.livesp16.app`) fork identity in `cmake/ProjectIdentity.cmake`.
- Added fork governance, architecture vision, and bare-metal hardware invariant documentation:
  - `docs/FORK-STRATEGY.md`
  - `docs/ARCHITECTURE-VISION.md`
  - `docs/HARDWARE-INVARIANTS.md`
- Added `CHANGELOG.md` and GitHub templates under `.github/ISSUE_TEMPLATE/` and `.github/PULL_REQUEST_TEMPLATE.md`.

### Changed
- Synced `main` cleanly (`fast-forward`) with `freesp16/freesp16` `main` at commit `6e3cd3a`:
  - `d803509` — Restore track swaps and the TRACKS home shortcut.
  - `06fd784` — Cut looping samples on Stop and silence playback on a second Stop.
  - `64cd562` — Merge PR #30 (`fix/transport-stop-voices-main`).
  - `6e3cd3a` — Merge PR #26 (`fix/track-setting-navigation`).
- Updated `README.md` and `CONTRIBUTING.md` for `labestiaroot/livesp16` and the upcoming LiveSP16 rework.
- Extended `tools/check-identity.sh` exclusion list to allow human-facing fork documentation (`CHANGELOG.md`, `docs/`, `.github/ISSUE_TEMPLATE/`, `.github/PULL_REQUEST_TEMPLATE.md`) to reference the project identity while keeping all source, build, CI, and test files strictly governed by `cmake/ProjectIdentity.cmake`.
- Reconciled `docs/HARDWARE-INVARIANTS.md` against the `QRT1001` Service Manual (`72` pages, exact `14` PCB assembly names `DWX3864..DWX3878`), **Megasonda `v4.0.0`** (`D1..D8`), **`--dsi-probe v2`**, and the clean-room `RED-01..08` stock `v1.60` gap matrix ([`sp16-atlas`](https://github.com/labestiaroot/sp16-atlas)):
  - Documented `IC5203`/`IC6001 AK5386VT` (correcting kernel `AK5358` errata), `IC3502 CY2302SXI-1` (`22.5792 MHz`), `IC2602 LAN8720A-CP` (`100Base-TX` RMII), dual relays `RY6200`+`RY5400`, `imx-ssi.c:384` deadlock prevention, `musl` 4 ABI traps, and `Linux 3.0.101` lack of ARM vDSO for `clock_gettime()`.
  - Logged inherited `P0`/`P1` hardware gaps to resolve in `livesp16`:
    - `RED-01`: Prophet-6 `180°` inverted polarity (`-0.978` corr), `36`-sample (`0.816 ms`) net analog/codec lag + Mixer parallel delay compensation, and `50 ms` IIR anti-click ramp / LUT `0x0085d450` on `DAC7811`.
    - `RED-02`: `gl-fb` RAII teardown (`~GlesRenderer()`, `eglTerminate()`, `memset(0)` on `/dev/fb0`, `FBIOPAN_DISPLAY(0, 0)`, `FBIO_WAITFORVSYNC`) and `SIGTERM`/`SIGINT` handlers.
    - `RED-03`: Opening `hw:ak4452audio,0` `SND_PCM_STREAM_CAPTURE` (`IC5203 AK5386VT` `S24_LE`, no `snd_pcm_link`) for `LINE IN`, `Thru`, `SamplingStage`, and `AUDIO INPUT BPM`.
    - `RED-07`: `/dev/backlight` `ioctl 0x40047000` (`{0x13, 0x2c, 0x5b, 0x9e, 0xf8}`) + `LCD BRIGHTNESS` in `UTILITY` while banning `/sys/class/backlight/*` (`Oops` guard).
    - `RED-08`: Enabling `FPSCR.DN` (bit `25` alongside `FZ` bit `24`, matching stock `0x63000010`) and decimating `LoadMeter` `clock_gettime` syscalls (`~1,378/s`) on `3.0.101`.
    - Legacy/hardware feature gaps tracked from upstream `freesp16`: `LAN8720A-CP` `eth0` / `AutoIP` / Pro DJ Link (`UDP 50000-50002`), `USB STOP` (`RX[5] bit 6`), `/root/data/*touchcalibration` persistence & UI, `libFLAC` read-only import, and disabling `EngineOptions::testTone` / `GainTest` in Release.

## [0.1.0] - 2026-11-24

### Added
- Initial upstream fork baseline from [`freesp16/freesp16`](https://github.com/freesp16/freesp16) release `v0.1.0` (`27142da`).
