# livesp16 (Live Sixteen) `v0.0.1`

An open-source sampler and groovebox app for the Pioneer DJ TORAIZ SP-16, maintained as a downstream fork of
[`freesp16/freesp16`](https://github.com/freesp16/freesp16) (**v2 / 0% JUCE** pure C++20 architecture, selectively synced
through `399e516` with `Ola 1.5` hardware hardening `H-1..H-10` and `bootmenu 1.3.0` standby handoff). It runs on the
instrument from a USB stick without flashing or modifying stock firmware, and natively on the Linux desktop.

![The home screen](.github/screenshot.png)

**Version:** `v0.0.1` (`AGPL-3.0-only`, `0% JUCE`) ·
**Repository:** [`labestiaroot/livesp16`](https://github.com/labestiaroot/livesp16) ·
**Upstream (`freesp16 v2`):** [`freesp16/freesp16`](https://github.com/freesp16/freesp16)

- **Sixteen tracks:** Sample, Thru (audio input through track effects), MIDI, TORAIZ AS-1, and **CLAP `PLUGIN`** tracks
  conforming to [sp16plugins](https://github.com/hdslave/sp16plugins) **SPEC 0.2** (`org.sixteen.screen/1` & `/2`), plus
  CLAP effect plug-ins in `FX1`, `FX2`, `SEND`, and `MASTER` slots ([docs/sp16plugins-compliance.md](docs/sp16plugins-compliance.md)).
- **Unified presets (`src/presets/`):** Shared `Presets/Plugins/` and `Presets/FX/` libraries (`p-<name>.preset`) with
  `PresetBrowser`, factory FX presets, bundled CLAP presets, and `INIT` / `SAVE PRESET` undo support.
- **Step sequencer, pads & HMI (`PR-07`):** 16-bit multi-step bitmasks (`StepKeys`, `SequenceScreen`, `Shell` P-lock,
  `PadModes` `SLICE`), per-pad boot calibration (`/root/data/padcalibration`), smart `2f`/`FIXED` peak-hold with 10-bit
  LUT, polyphonic pad pressure / aftertouch (`Kind::Pressure`), anti-spike/deadband `TouchDecoder`, `StripDecoder`
  release debounce, `Selector` acceleration, parameter locks, retriggers, micro-offsets, swing (`0–75%`), 16 scenes
  of 16 patterns, pattern chains, and arranger.
- **Pro Sampler & offline editor (`PR-08`):** `LiveSampler` `RETRO` capture, synchronized `OVERDUB`, lock-free 8-layer
  `UNDO`, Auto-Trim, Auto-Normalize, Zero-Crossing snap, Multi-Take, RFC-9639 `.flac` decoding (`dr_flac`), transient
  `AUTO SLICE`, and an offline WAV Trim / Normalize / Fade / Reverse editor.
- **Touch Strip `SCRATCH / SCRUB` & multi-bus stem export (`PR-09`):** Real-time Touch Strip `SCRATCH / SCRUB` mode on
  `dsp::stretch`, plus per-output stereo taps and `OUT 3-4 / 5-6 / 7-8` multi-bus stem toggles in `RENDER AUDIO`.
- **Mixer & Prophet-6 analog filter loop:** Sends, separate outputs, headphone cue, exposed `IC5202` hardware limiter
  toggle, and hardware-calibrated analog filter loop (`ERR-11` pin `133 = 0`, `RED-01` `sendGain = 0.5f` /
  `returnGain = 2.1672f` / `180°` phase inversion, `DAC7811` `[4..3276]` LUT + `50 ms` slew).
- **Performance & RT architecture (`0% JUCE`, C++20, `PR-01..PR-06`):**
  - Greedy cost-balanced `ForkJoin` DSP worker on `Core 3` (`SCHED_FIFO 79`, idle-skip when `maskB == 0`), On-Demand FX
    (`fx::Instances::OnDemand`) with `-90 dBFS` silent-tail idle-sleep (`L1–L5`) across `FxProcessor`, `Mixer`,
    `AnalogFilterSlot`, `OutputRouterStage`, and `CodecGroup`, plus adaptive UI idle ticks.
  - Triple-SSI ALSA **`MMAP_INTERLEAVED`** (`Direct-DMA` with explicit `snd_pcm_start`, bounded exit-safe `snd_pcm_wait`,
    `RW_INTERLEAVED` fallback, `64×3` ~`4.35 ms` RTT ultra-low-latency profile, `RED-09` slave-first teardown).
  - Planar `int16_t` sample storage + ARM **NEON** `loadS16` / `CodecMap` / `toRgb565` + hybrid pre-roll & `Role::Stream`
    disk streaming (`StreamRing`), `alignas(64)` SCU anti-false-sharing, and Release LTO for `imx6`.
  - Vivante **GC2000** 3 branchless shaders + IBO + scissor damage tracking, zero-copy `FBIOPAN_DISPLAY` flip on
    `800×960` `/dev/fb0` double buffer (`RED-02` `(0, 0)` teardown), and IPUv3 `/dev/fb1` (`DISP3 FG`) hardware overlay
    for meters, toasts, and badges.
  - Surgical RT `mlock` (`ERR-12` `MCL_CURRENT` safe), `TMPFS-QUOTA-TRAP` safe staging, `fstat(155:0)` guard on
    `0x40047000`, `IC5202` limiter, passive `USB-A` overcurrent / `>= 80 °C` thermal caution, `USB MASS STORAGE MODE`
    confirmation modal, and a status-row telemetry selector (**`OFF / DSP / CPU / BOTH`**).
- **Stock interop & safe storage:** Full `.prj` (`OQ-02`) binary round-trip (`ArrangementData.Sections` `999×8B`,
  `SliceData.grids`, `RibbonUser`, `ScaleSettingMidi`), `.tpkg` / `.scn` import/export, and crash-safe atomic `.sixteen`
  CBOR bundles (`AtomicWriter` `Mode::Fat`).

## How it runs on the instrument: the boot menu

`livesp16` does not replace the instrument's software. It is started by the
**[boot menu](https://github.com/freesp16/bootmenu)**, a separate community project: an `autoexec.bin` that the
instrument runs from a USB stick when the stick is plugged in. The boot menu shows the apps it finds on the stick and
the official software, and starts the one you choose.

```
USB stick (FAT32)
├── autoexec.bin       the boot menu 1.3.0+ (from github.com/freesp16/bootmenu)
├── livesp16           this app: the hardware build, a plain armel softfp ELF executable
├── livesp16-data/     created for the app: its projects, samples and settings (in livesp16-data/livesp16/)
├── Plugins/           CLAP plug-ins (.clap, sp16plugins SPEC 0.2), shared across apps on the stick
├── Presets/           shared user presets (Presets/Plugins/ and Presets/FX/)
├── livesp16.conf      optional settings
├── livesp16.ini       optional: how the menu lists and starts it
└── bootmenu.log       written by the boot menu
```

How the two fit together (the menu's side:
[docs/apps.md](https://github.com/freesp16/bootmenu/blob/main/docs/apps.md)):

- The boot menu lists every compatible executable (32-bit ARM, armel, glibc 2.13 or older) in the stick's root or
  in `apps/`, by its content, not its name. The id is the file name without `.bin`, `.elf`, `.app` or `.enc`:
  `livesp16` for the release file. A copy renamed `livesp16-dev` is its own app, with its own `livesp16-dev-data/` and
  `livesp16-dev.conf`, so two builds can share a stick.
- `livesp16` carries its name (`Live Sixteen`), version and 128 × 128 icon in an ELF note (`.note.appinfo`, generated by
  `tools/gen/gen_app_info.py` from `resources/icons/app-icon.png`), so the menu shows them without running the app.
- When you start it, the menu exits and `livesp16` gets the screen, the panel and the audio to itself, running from a
  RAM copy. Its data folder is `/root/data/<id>`, which the menu maps to `<id>-data/<id>/` on the stick, so nothing
  is written to the instrument's internal memory. The `key=value` lines of `<id>.conf` on the stick reach the app as
  `<ID>_<KEY>` environment variables (`LIVESP16_AUDIO_PERIOD` for `audio_period=` in `livesp16.conf`), which it
  reads as its settings; the command line (`args=` in `livesp16.ini`) wins over them.
- The menu also runs on the DJS-1000. `livesp16` is for the SP-16 only: started on another unit (`BOOTMENU_UNIT`), it
  quits before touching the panel and the menu comes back.
- When `livesp16` quits (via `UTILITY > SYSTEM > EXIT TO BOOTMENU` or holding **`SHIFT + USB STOP`** for **`1.5 s`**),
  the boot menu comes back. The menu remembers the last app and starts it on its own after a short countdown next time.
- If SSH is enabled in `bootmenu 1.3.0+` development images, `bootmenu` requires a modern `armel` Dropbear binary
  (`>= 2020.79`) supporting `-D <authorized_keys_dir>` and `ed25519` host keys (legacy stock `Dropbear v0.52` is
  unsupported).
- The menu can also run a copy encrypted with the unit's key (`livesp16.enc`, made with the menu's
  `tools/encrypt-app.py`); it is decrypted into RAM and listed as **ENCRYPTED**.

The app still reads the projects and samples made with the stock software, on the instrument and in a
`PIONEER DJ SAMPLER` folder on any stick.

## Install on the instrument

1. Format a USB stick as **FAT32**.
2. Download `autoexec.bin` from the [boot menu's latest release](https://github.com/freesp16/bootmenu/releases/latest)
   and `livesp16` from [this project's latest release](https://github.com/labestiaroot/livesp16/releases/latest) (or
   build it, see below: `deliverables/unit-armel/livesp16`).
3. Copy both files to the **root** of the stick. Keep the name `autoexec.bin` exactly; `livesp16` may be renamed (the
   name, without `.bin`, `.elf`, `.app` or `.enc`, names its data folder and settings file).
4. Switch the instrument on without the stick and wait for the home screen of the stock software.
5. Plug the stick in. The boot menu appears after a few seconds: turn **SELECT** to choose **Live Sixteen**, push it to start.

To switch the instrument off, press the **POWER** button on the back, as with the stock software: `livesp16` saves its
state, unsaved changes and preferences, verifies each write, mutes outputs (`TX[102]=1`), drains ALSA (`RED-09`),
restores `/dev/fb0` (`RED-02` `FBIOPAN_DISPLAY(0, 0)`), and exits cleanly so **`bootmenu 1.3.0`** unmounts the FAT32
stick and powers the instrument down (`AUTO STANDBY` takes the same path). If a write fails, the instrument stays on
and the screen explains why; press **POWER** again once resolved. Safe power-off requires `bootmenu 1.3.0+` passing
`BOOTMENU_STANDBY_READY` (`livesp16` writes the receipt and exits with **`rc = 76`**); with an older boot menu,
**POWER** shows `"Update Boot menu to enable safe power-off"` and keeps the unit on. At the next start the project
reopens where you left it, unsaved changes included (they stay unsaved until you **SAVE**).

To update `livesp16`, copy a new `livesp16` over the old one; `livesp16-data/` stays. To go back to the stock software,
choose it in the boot menu, or remove the stick and switch the instrument off and on. See
[docs/USB-INSTALL-GUIDE.md](docs/USB-INSTALL-GUIDE.md) and [docs/HARDWARE-INVARIANTS.md](docs/HARDWARE-INVARIANTS.md).

## Run on the Linux desktop

The same app runs natively on Linux x86-64 in an 800 × 480 window, with ALSA audio (PipeWire and PulseAudio work
through `default`), the computer keyboard laid out like the panel and the mouse as the touch screen.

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
`deliverables/unit-armel`, …); Release builds copy them stripped, and `build/<build>/` keeps the originals with their
debug info.

The hardware build runs in a Docker cross toolchain (`toolchain/Dockerfile`: GCC 13, Debian wheezy armel sysroot) and
checks that the binary needs nothing newer than glibc 2.13. CI (`.github/workflows/ci.yml`) runs the layer and lint
checks (`tools/lint/`), the desktop, headless, SDK, and `unit-armel` cross-builds, and the boot smoke check.

### Test the hardware build in the emulator

Build the unit binary with `scripts/unit-build.sh`, then run the SP-16 smoke test from a Bash shell
with Docker available. Pass a checkout of the [DJS-1000 emulator](https://github.com/commit-collective/djs1000-emulator).

```bash
scripts/emu-smoke.sh ../djs1000-emulator
```

The test boots the ARM app directly under QEMU with the emulator's SP-16 hardware shim. It needs no
stock firmware or boot menu. It exercises panel input, audio and standby, and saves the app log and
screen capture in `build/emu-smoke/`. Rebuild an older toolchain image to pick up Xvfb.
For the DJS-1000, set `EMU_UNIT=djs1000` and use a build with DJS-1000 support.
For the separate USB boot and pad audio check, run `python3 scripts/usb-smoke.py --help`.

### Desktop settings

Settings are `key=value` lines in `~/.config/livesp16/livesp16.conf`, environment variables with the `LIVESP16_`
prefix (for example `LIVESP16_WINDOW_SCALE=1.6`) or `--key=value` on the command line (`livesp16 --help` lists them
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
| `src/base` | threads, real-time helpers, OS wrappers, logging (`FPSCR.FZ \| DN`, surgical `mlock`) |
| `src/model`, `src/params`, `src/edit` | the data model, the parameter catalogue, commands and undo |
| `src/presets` | unified file store (`PresetFiles`) for CLAP plug-in and built-in FX presets |
| `src/dsp`, `src/fx`, `src/engine` | DSP kernels, the effects and the real-time audio engine (`ForkJoin` Core 3, `AnalogFilterSlot`, sequencer) |
| `src/midi`, `src/sync`, `src/audio` | MIDI ports, PRO DJ LINK, USB audio interfaces |
| `src/domain`, `src/services` | the instrument's operations; sample library, projects, stock import / export, crash-safe FAT32 `AtomicWriter`, rendering |
| `src/surface`, `src/gui` | the panel's controls; screens, popups, widgets, `StatusRow` (`OFF / DSP / CPU / BOTH`) and GLES2 VBO / software renderers |
| `src/plugin` | the CLAP host (`sp16plugins` SPEC 0.2, `org.sixteen.screen/1` & `/2`) |
| `src/hal`, `src/platform` | the hardware interfaces and their implementations: `imx6` (ALSA MMAP, NEON `CodecMap`, `ERR-11/12`, `RED-01/02/09`), `linux` (desktop), `headless` |
| `src/app` | the composition root |
| `tests/` | unit, snapshot, golden audio and benchmark tests |
| `sdk/sp16-clap` | the plug-in SDK (MIT) |
| `toolchain/`, `cmake/`, `scripts/`, `tools/`, `packaging/` | build, packaging and checks |

`src/` is the include root (`19` DAG modules). Modules register themselves, so new screens, effects and controllers
don't require editing shared files; `tools/lint/check-deps.py`, `tools/lint/lint-specifics.py`, and
`tools/lint/rt-lint.py` enforce module dependency rules, platform hygiene, and real-time audio-thread constraints. See
[docs/atlas/INDEX.md](docs/atlas/INDEX.md) for the full architecture docs and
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
