# Live Sixteen (`livesp16`)

An open-source, **100% Standalone** sampler, groovebox, and live performance DAW for the Pioneer DJ TORAIZ SP-16, built as an active fork of [`freesp16/freesp16`](https://github.com/freesp16/freesp16). It boots directly from a USB stick without flashing or modifying the instrument's internal firmware, and also runs natively on the Linux desktop.

![The home screen](docs/screenshot.png)

> **Status:** Fork bootstrapped and synced to `freesp16/freesp16` `main` (`6e3cd3a`). The codebase currently preserves the upstream `freesp16` baseline while hardware probing and firmware atlas verification complete ahead of the LiveSP16 rework.

- **Upstream project:** [freesp16/freesp16](https://github.com/freesp16/freesp16) · **Boot menu:** [freesp16/bootmenu](https://github.com/freesp16/bootmenu) ([fork](https://github.com/labestiaroot/bootmenu))
- **Changelog:** [CHANGELOG.md](CHANGELOG.md) · **Fork docs:** [Fork Strategy](docs/FORK-STRATEGY.md) · [Architecture Vision](docs/ARCHITECTURE-VISION.md) · [Hardware Invariants](docs/HARDWARE-INVARIANTS.md)

## Baseline Capabilities (Inherited from `freesp16`)

- Sixteen tracks: Sample, Thru (the audio input through the track's effects), MIDI, and instrument tracks.
- A step sequencer with parameter locks, retriggers, micro-offsets, swing, and real-time recording.
- 16 scenes of 16 patterns, pattern chains, and an arranger.
- A mixer with sends, separate outputs, headphone cue, and the analog-filter loop.
- Two insert effects per track plus send and master effects (chorus, flanger, phaser, EQ, filter, delay, reverb, lo-fi, compressor, distortion, ducker), an LFO per track, sampling, and time-stretch.
- Opens projects and samples made with the instrument's official software.

## Planned LiveSP16 Rework Vision

Live Sixteen evolves the clean-room `C++20 / JUCE 9` foundation of `freesp16` toward a stage-ready Live Techno Groovebox & DAW:

- **100% Standalone Operation:** Full live performance workflow directly from the instrument's front panel and `800 x 480` touchscreen — zero dependency on external mixer MIDI controllers.
- **7 Track Machines (`#0..#6`):** Including **Track Machine #0 (`Nested Multi-Cell Kit & Drum Rack`)** (`16 Pads x 4 Banks = 64` sub-cells per track with per-cell step lanes, output overrides, shared `32-48` voice pool, and idle-sleep DSP protection).
- **Standalone Performance Suite:** `Split 8+8` polyphonic mode, `Clip Sound Source`, `Mutant FaderMatrix` with `MagneticDragLock`, `Pad VCA / Filter`, `128-Step TR-REC` with `8x Motion Designer`, phase-locked `Scatter`, and 1-tap panic return.
- **Bare-Metal RT & Vivante `-fb` GPU:** Dual-core real-time audio (`Cores 2-3`, Direct Triple-SSI ALSA without ASRC on the analog filter loop), `armel softfp + NEON` (`<= GLIBC_2.13`) dynamic `dlopen()` onto Vivante `-fb` at 60 FPS inside the `SZ_16M` (`16 MiB`) VRAM budget, and stage resilience (`sp16-guardian`, `unshare -m` `/dev` whitelist, `STAGE_LOCK`).

See [docs/ARCHITECTURE-VISION.md](docs/ARCHITECTURE-VISION.md) and [docs/HARDWARE-INVARIANTS.md](docs/HARDWARE-INVARIANTS.md) for the full technical blueprint and bare-metal constraints.

## How It Runs on the Instrument: Zero-Flash USB Boot

`livesp16` never touches the instrument's internal flash. It is launched by the **[boot menu](https://github.com/freesp16/bootmenu)** (`autoexec.bin`) from a FAT32 USB stick:

```text
USB stick (FAT32)
├── autoexec.bin       the boot menu (from freesp16/bootmenu)
├── livesp16           this app: the hardware build (armel softfp, <= glibc 2.13)
├── livesp16-data/     created by the app: projects, samples, and settings
├── livesp16.conf      optional settings (reached as LIVESP16_<KEY> env vars)
└── bootmenu.log       written by the boot menu
```

- The file name on the stick is the app id (`livesp16`), and its name, version, and `128 x 128` icon are embedded in `.note.appinfo` by `tools/gen-app-info.py`.
- `/root/data` is mapped to `livesp16-data/` on the stick; internal NAND remains untouched.
- Pulling the stick or choosing the official software in the boot menu restores the stock unit immediately.

## Build

Requirements: CMake 3.25 or newer, Ninja, Python 3, a C++20 compiler, and Docker (or a native `arm-linux-gnueabi` `glibc 2.13` sysroot toolchain in WSL2/Linux) for the hardware build. Desktop dependencies on Debian / Ubuntu: `libasound2-dev libx11-dev libegl-dev libgles-dev` (and `xvfb` for headless checks).

```bash
git clone https://github.com/labestiaroot/livesp16.git
cd livesp16
git submodule update --init --depth 1                       # JUCE 9.0.6
cmake --preset host-fast && cmake --build --preset host-fast -j8 && ctest --preset host-fast -j8
build/host-fast/bin/livesp16                                # the desktop app
scripts/build-armel.sh                                      # the hardware build -> out/armel/livesp16
scripts/host-smoke.sh                                       # headless end-to-end check (Xvfb, file audio, scripted input)
```

`ci/run-local.sh` runs the same stages as CI: `lint`, `host`, `bench`, `golden`, `armel`, `glibc`, and `package`.

### Desktop Settings

Settings are `key=value` lines in `~/.config/livesp16/livesp16.conf`, or environment variables with the `LIVESP16_` prefix (for example `LIVESP16_SCALE=2`):

| Setting | Values |
| --- | --- |
| `render` | `soft` (default on desktop), `gl-x11` (OpenGL ES 2 through EGL) |
| `scale` | `1` ... `4` (`1` = `800 x 480`) |
| `audio_device` | an ALSA PCM, or `file:<path.wav>` to record output in real time |
| `input_script` | a file of timed input events (format in `src/io/controllers/ScriptedInput.h`) |
| `screenshot`, `screenshot_frame` | write a PNG of frame N |
| `platform` | `host`: headless, no window, offline audio |

On the desktop, **Ctrl + mouse wheel** plays the touch strip (releasing Ctrl lifts the finger), **F11** is the strip's MODE, and **F12** is HOLD.

## Source Layout

| Folder | What's in it |
| --- | --- |
| `src/core` | Data model, parameters, commands, undo |
| `src/engine` | Real-time audio engine: voices, effects, mixer, sequencer, MIDI |
| `src/services` | Sample library, projects, import / export, rendering |
| `src/io` | Controllers, MIDI devices, scripted input |
| `src/ui` | Screens, widgets, and the UI framework |
| `src/platform` | Machine targets: `imx6` (the instrument), `linux` (desktop), `host` (headless), `common` |
| `src/app` | Composition root |
| `tests/` | Unit, snapshot, golden audio, benchmark, and end-to-end tests |
| `toolchain/`, `cmake/`, `scripts/`, `tools/`, `ci/` | Build, packaging, ABI checks, and CI gates |

`src/` is the include root. `tools/check-deps.py` enforces layer dependencies, `tools/rt-lint.py` enforces real-time audio-thread rules, `tools/check-identity.sh` enforces single-source identity in `cmake/ProjectIdentity.cmake`, and `tools/check-no-firmware.sh` enforces clean-room boundaries.

## Contributing & License

See [CONTRIBUTING.md](CONTRIBUTING.md) and [docs/FORK-STRATEGY.md](docs/FORK-STRATEGY.md). Open issues or pull requests on [labestiaroot/livesp16](https://github.com/labestiaroot/livesp16).

The code of this repository is **GPL-3.0-or-later** ([LICENSE](LICENSE)), built with [JUCE](https://juce.com) (**AGPLv3** / **GPLv3** compatible). Dynamic runtime loading (`dlopen()`) of system Vivante `-fb` libraries on the target unit relies on the **GPLv3 System Library Exception (§1)**; no proprietary `.so` binaries are ever distributed in this repository. Fonts and third-party components are listed in [THIRD_PARTY.md](THIRD_PARTY.md).

This is an independent community project. It is not affiliated with or endorsed by Pioneer DJ or AlphaTheta. TORAIZ and SP-16 are their trademarks, used here only to identify the target hardware. No firmware, keys, disassembly, or factory content is included, and nothing is written to the instrument's internal flash.
