# Live Sixteen (`livesp16`) `v0.0.1`

A free, open-source sampler, sequencer, and groovebox OS for the Pioneer DJ TORAIZ SP-16. Maintained as a downstream
fork of [`freesp16/freesp16`](https://github.com/freesp16/freesp16) (pure C++20, zero JUCE), it boots from a standard
FAT32 USB stick without modifying or replacing the instrument's internal firmware, and also runs natively on the Linux
desktop.

![The home screen](.github/screenshot.png)

[![Version](https://img.shields.io/badge/version-v0.0.1-blue)](#)
[![License](https://img.shields.io/badge/license-AGPL--3.0--only-green)](LICENSE)
[![Repository](https://img.shields.io/badge/GitHub-labestiaroot%2Flivesp16-black)](https://github.com/labestiaroot/livesp16)
[![Upstream](https://img.shields.io/badge/upstream-freesp16%20v2-grey)](https://github.com/freesp16/freesp16)

## Highlights

- **16 Tracks & Instruments:** Sample, Thru (live audio input routed through track effects), MIDI, TORAIZ AS-1, and
  CLAP `PLUGIN` tracks following the [sp16plugins](https://github.com/hdslave/sp16plugins) **SPEC 0.2** standard
  ([docs/sp16plugins-compliance.md](docs/sp16plugins-compliance.md)). Run CLAP effect plug-ins in `FX1`, `FX2`, `SEND`,
  and `MASTER` slots alongside built-in effects, and share `Plugins/` and `Presets/` (`Presets/Plugins/` and
  `Presets/FX/`) across every compatible app on your USB stick—complete with factory FX presets, bundled plug-in
  presets, and `INIT` / `SAVE PRESET` undo support.
- **Pro Sampler & Audio Editor:**
  - **Retro Capture:** Grab audio you just played or auditioned after you hear it, without hitting record first.
  - **Synced Overdub & Multi-Layer Undo:** Layer takes in time with the transport, backed by 8-layer undo and
    Multi-Take history.
  - **Smart Sample Prep & Slicing:** Auto-Trim, Auto-Normalize, Zero-Crossing snap, native `.flac` sample loading, and
    transient **Auto-Slice**.
  - **Offline WAV Editor:** Trim, Normalize, Fade In/Out, and Reverse audio directly on the instrument.
- **Performance & Hardware Feel:**
  - **Ultra-Low-Latency Audio & Streaming:** Tuned `64×3` (~`4.35 ms` round-trip) low-latency hardware audio profile,
    plus hybrid disk streaming so long samples and stems play smoothly without filling RAM.
  - **Touch Strip `SCRATCH / SCRUB`:** Expressive real-time scratching and scrubbing alongside Pitch Bend, Repeat, and
    custom ribbon modes.
  - **Expressive Pads & Step Sequencer:** Per-pad calibration saved across boots, polyphonic pad pressure (aftertouch),
    multi-step parameter-lock editing across all 16 steps, retriggers, micro-offsets, swing (`0–75%`), 16 scenes of 16
    patterns, pattern chains, and a full Arranger.
  - **Prophet-6 Analog Filter Loop & Output Limiter:** Calibrated analog filter send/return loop with phase-accurate
    routing and smooth cutoff response, plus a toggleable hardware output limiter.
  - **Silent-Tail CPU Saving & Hardware Protection:** Idle effect slots, unused mixer paths, and filter stages
    automatically sleep when silent to keep CPU cool, with a selectable status-row meter (**`OFF / DSP / CPU / BOTH`**),
    a confirmation modal before entering `USB MASS STORAGE MODE`, and passive thermal / USB-A overcurrent alerts.
- **Stock SP-16 Interop & Multi-Bus Stems:**
  - Full round-trip import and export of official SP-16 projects (`.prj` including arranger sections, slice grids,
    touch strip mappings, and MIDI scale settings), `.tpkg` packages, and `.scn` scenes, backed by crash-safe atomic
    saves on FAT32 USB sticks.
  - Render individual stereo stems (`MASTER`, `OUT 3-4`, `OUT 5-6`, `OUT 7-8`) directly in `RENDER AUDIO`.

## How it runs on the instrument: the boot menu

`livesp16` does not replace the instrument's software. It is started by the
**[boot menu](https://github.com/freesp16/bootmenu)**, a separate community project: an `autoexec.bin` that the
instrument runs from a USB stick when the stick is plugged in. The boot menu shows the apps it finds on the stick and
the official software, and starts the one you choose.

```
USB stick (FAT32)
├── autoexec.bin       the boot menu 1.3.0+ (from github.com/freesp16/bootmenu)
├── livesp16           this app: the hardware build for the SP-16
├── livesp16-data/     created for the app: its projects, samples and settings (in livesp16-data/livesp16/)
├── Plugins/           CLAP plug-ins (.clap, sp16plugins SPEC 0.2), shared across apps on the stick
├── Presets/           shared user presets (Presets/Plugins/ and Presets/FX/)
├── livesp16.conf      optional settings
├── livesp16.ini       optional: how the menu lists and starts it
└── bootmenu.log       written by the boot menu
```

How the two fit together (see the boot menu's
[docs/apps.md](https://github.com/freesp16/bootmenu/blob/main/docs/apps.md)):

- The boot menu lists every compatible executable in the stick's root or in `apps/`, by its content, not its name. The
  id is the file name without `.bin`, `.elf`, `.app` or `.enc`: `livesp16` for the release file. A copy renamed
  `livesp16-dev` is its own app, with its own `livesp16-dev-data/` and `livesp16-dev.conf`, so two builds can share a
  stick.
- `livesp16` embeds its name (`Live Sixteen`), version, and 128 × 128 icon directly in the binary (generated by
  `tools/gen/gen_app_info.py` from `resources/icons/app-icon.png`), so the menu displays them before launching it.
- When you start it, the menu exits and `livesp16` takes over the screen, front panel, and audio while running from RAM.
  Its data folder is mapped to `<id>-data/<id>/` on the USB stick, so nothing is written to the instrument's internal
  memory. Key/value lines in `<id>.conf` on the stick reach the app as `<ID>_<KEY>` environment variables (for example
  `LIVESP16_AUDIO_PERIOD` for `audio_period=` in `livesp16.conf`), and command-line flags (`args=` in `livesp16.ini`)
  override them.
- The menu also runs on the DJS-1000. `livesp16` is built for the SP-16 only: if started on another unit, it exits
  safely before touching the hardware and returns to the boot menu.
- To return to the boot menu without shutting down, open `UTILITY > SYSTEM > EXIT TO BOOTMENU` or hold
  **`SHIFT + USB STOP`** for **`1.5 s`**. The menu remembers the last app and starts it automatically after a short
  countdown next time.
- The menu can also launch an encrypted copy (`livesp16.enc`, created with the menu's `tools/encrypt-app.py`),
  decrypting it into RAM and listing it as **ENCRYPTED**.

`livesp16` also reads projects and samples created with the stock SP-16 software, both on internal storage and inside a
`PIONEER DJ SAMPLER` folder on any USB stick.

## Install on the instrument

1. Format a USB stick as **FAT32**.
2. Download `autoexec.bin` from the [boot menu's latest release](https://github.com/freesp16/bootmenu/releases/latest)
   and `livesp16` from [this project's latest release](https://github.com/labestiaroot/livesp16/releases/latest) (or
   build it from source: `deliverables/unit-armel/livesp16`).
3. Copy both files to the **root** of the stick. Keep the name `autoexec.bin` exactly; `livesp16` may be renamed (the
   name, without `.bin`, `.elf`, `.app` or `.enc`, defines its data folder and settings file).
4. Switch the instrument on without the stick and wait for the home screen of the stock software.
5. Plug the stick in. The boot menu appears after a few seconds: turn **SELECT** to choose **Live Sixteen**, and push it
   to start.

To switch the instrument off, press the **POWER** button on the back, just like on the stock software (`AUTO STANDBY`
uses the same safe flow). `livesp16` saves your project state, unsaved changes, and preferences, verifies every write,
mutes the outputs, cleanly drains the audio engine, restores the display, and exits cleanly so **`bootmenu 1.3.0+`**
can safely unmount the FAT32 stick before cutting power. If a write fails, the screen explains why and keeps the unit
powered on so you can resolve it and press **POWER** again. With an older boot menu, **POWER** prompts `"Update Boot
menu to enable safe power-off"` and leaves the unit on. Next time you power on, your project reopens right where you
left off—including unsaved edits (they remain marked unsaved until you press **SAVE**).

To update `livesp16`, copy a new `livesp16` binary over the old one; your `livesp16-data/` folder stays intact. To
switch back to the stock software, choose it from the boot menu, or unplug the stick and power-cycle the instrument. See
[docs/USB-INSTALL-GUIDE.md](docs/USB-INSTALL-GUIDE.md) for detailed USB setup tips.

## Run on the Linux desktop

The same app runs natively on Linux x86-64 in an 800 × 480 window, with ALSA audio (PipeWire and PulseAudio work
through `default`), the computer keyboard laid out like the panel, and the mouse acting as the touch screen.

## Build

Requirements: CMake 3.25 or newer, Ninja, Python 3, a C++20 compiler, and Docker for the hardware build. For the
desktop build on Debian / Ubuntu: `libasound2-dev libx11-dev libxext-dev libxi-dev libegl-dev libgles-dev` (Wayland:
also `libwayland-dev libxkbcommon-dev wayland-protocols`).

```bash
git clone https://github.com/labestiaroot/livesp16.git
cd livesp16
cmake --preset linux-gcc && cmake --build --preset linux-gcc -j8 && ctest --preset linux-gcc -j8
deliverables/linux-gcc/livesp16                             # the desktop app
scripts/unit-build.sh                                       # the hardware build -> deliverables/unit-armel/livesp16
scripts/smoke-boot.sh build/linux-gcc/src/app/livesp16 --display=none   # boots, plays a test tone into a WAV file
```

Every build copies its programs (the app and `sixteen-dump`) to `deliverables/<build>/` (`deliverables/linux-gcc`,
`deliverables/unit-armel`, …); Release builds copy them stripped, while `build/<build>/` keeps the originals with
debug info.

The hardware build runs inside a Docker cross-compilation toolchain (`toolchain/Dockerfile`: GCC 13, Debian wheezy armel
sysroot) and verifies compatibility with the instrument's runtime libraries. CI (`.github/workflows/ci.yml`) runs the
layer and lint checks (`tools/lint/`), the desktop, headless, SDK, and `unit-armel` cross-builds, and the boot smoke
check, and publishes automated `nightly` pre-releases from `main`. For official releases and one-command USB/SSH
deployment, see [docs/RELEASE-AND-DEPLOY.md](docs/RELEASE-AND-DEPLOY.md).

### Test the hardware build in the emulator

Build the unit binary with `scripts/unit-build.sh`, then run the SP-16 smoke test from a Bash shell with Docker
available. Pass a checkout of the [DJS-1000 emulator](https://github.com/commit-collective/djs1000-emulator).

```bash
scripts/emu-smoke.sh ../djs1000-emulator
```

The test boots the ARM app directly under QEMU with the emulator's SP-16 hardware shim. It needs no stock firmware or
boot menu. It exercises panel input, audio, and standby, and saves the app log and screen capture in
`build/emu-smoke/`. Rebuild an older toolchain image to pick up Xvfb. For the DJS-1000, set `EMU_UNIT=djs1000` and use
a build with DJS-1000 support. For the separate USB boot and pad audio check, run
`python3 scripts/usb-smoke.py --help`.

### Desktop settings

Settings are `key=value` lines in `~/.config/livesp16/livesp16.conf`, environment variables with the `LIVESP16_`
prefix (for example `LIVESP16_WINDOW_SCALE=1.6`), or `--key=value` on the command line (`livesp16 --help` lists them
all):

| Setting | Values |
|---|---|
| `display` | `x11`, `wayland` (the default when `WAYLAND_DISPLAY` is set), `none` |
| `window_scale` | `1` (800 × 480) or `1.6` (1280 × 768); by default the largest that fits the screen |
| `render` | `soft` (default) or `gles2` (OpenGL ES 2 through EGL) |
| `audio_device` | a device id from `--list_audio`, `jack`, or `file:<path.wav>` to record the output in real time |
| `screenshot` | write the last frame (PPM) when the app quits |

On the desktop, **Ctrl + mouse wheel** plays the touch strip (releasing Ctrl lifts the finger), **F11** is the strip's
MODE and **F12** its HOLD.

## Source layout

| Folder | What's in it |
|---|---|
| `src/base` | threads, real-time helpers, OS wrappers, logging |
| `src/model`, `src/params`, `src/edit` | data model, parameter catalogue, commands and undo |
| `src/presets` | unified preset browser and file store for CLAP plug-in and built-in FX presets |
| `src/dsp`, `src/fx`, `src/engine` | DSP kernels, built-in effects, analog filter stage, and real-time audio engine |
| `src/midi`, `src/sync`, `src/audio` | MIDI ports, PRO DJ LINK sync, and USB audio interfaces |
| `src/domain`, `src/services` | sample library, projects, stock `.prj`/`.tpkg`/`.scn` import/export, crash-safe saves, audio rendering |
| `src/surface`, `src/gui` | panel controls, screens, popups, widgets, status meters, and GLES2 / software renderers |
| `src/plugin` | CLAP plug-in host (`sp16plugins` SPEC 0.2) |
| `src/hal`, `src/platform` | hardware interfaces and implementations: `imx6` (SP-16), `linux` (desktop), `headless` |
| `src/app` | application entry point and composition root |
| `tests/` | unit, snapshot, golden audio, and benchmark tests |
| `sdk/sp16-clap` | CLAP plug-in SDK (MIT) |
| `toolchain/`, `cmake/`, `scripts/`, `tools/`, `packaging/` | cross-build toolchain, packaging, and checks |

`src/` is the include root (`19` layered modules). Modules register themselves, so new screens, effects, and controllers
do not require editing shared files; `tools/lint/check-deps.py`, `tools/lint/lint-specifics.py`, and
`tools/lint/rt-lint.py` enforce module dependency rules, platform hygiene, and real-time audio-thread constraints.

Developers looking for deeper internals can consult [docs/atlas/INDEX.md](docs/atlas/INDEX.md) for the full
architecture reference, [docs/HARDWARE-INVARIANTS.md](docs/HARDWARE-INVARIANTS.md) for SP-16 hardware notes, and
[docs/sp16plugins-compliance.md](docs/sp16plugins-compliance.md) for the CLAP `sp16plugins` SPEC 0.2 conformance matrix.

## Contributing

Bug reports, ideas and pull requests are welcome: see [CONTRIBUTING.md](CONTRIBUTING.md) or open an
[issue](https://github.com/labestiaroot/livesp16/issues).

## License

`livesp16` (downstream fork of `freesp16 v2`) is dual-licensed: AGPL-3.0-only ([LICENSE](LICENSE)), free of charge,
or a paid commercial licence ([LICENSING.md](LICENSING.md)) for products that cannot follow the AGPL. Making and selling
music with it needs no commercial licence. The plug-in SDK (`sdk/sp16-clap`) is MIT. Fonts and other components are
listed with their licences in [THIRD_PARTY.md](THIRD_PARTY.md).

This is an independent community project. It is not affiliated with or endorsed by Pioneer DJ or AlphaTheta.
TORAIZ and SP-16 are their trademarks, used here only to say which hardware this runs on. No firmware, firmware data
or factory content is included, and nothing is written to the instrument's firmware.
