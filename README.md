<div align="center">

<img src="docs/media/banner.png" alt="SP16:LIVE — 16×16 Concurrent Multi-Rack Live Performance OS for Pioneer DJ TORAIZ SP-16" width="100%">

<p>
  <a href="https://github.com/labestiaroot/livesp16/releases/tag/v1.0.0"><img src="https://img.shields.io/badge/version-v1.0.0-blue" alt="Version v1.0.0"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-AGPL--3.0--only-green" alt="License AGPL-3.0-only"></a>
  <a href="https://github.com/labestiaroot/livesp16/actions/workflows/ci.yml?query=branch%3Atwo-layer"><img src="https://github.com/labestiaroot/livesp16/actions/workflows/ci.yml/badge.svg?branch=two-layer" alt="CI"></a>
  <a href="https://github.com/labestiaroot/livesp16/releases/tag/nightly-twl"><img src="https://img.shields.io/badge/nightly-nightly--twl-orange" alt="Nightly SP16:LIVE"></a>
</p>

**Turn your Pioneer DJ TORAIZ SP-16 into a 16×16 concurrent multi-rack live performance OS. Boots from USB, never touches the internal firmware.**

</div>

<p align="center">
  <img src="docs/media/hero.gif" alt="SP16:LIVE UI running a 6-rack techno demo (800×480)" width="800">
</p>

---

## What is SP16:LIVE?

**SP16:LIVE** (`livesp16`, `two-layer` track) reimagines the Pioneer DJ TORAIZ SP-16 for uninterrupted live performance. Instead of switching between 16 mutually exclusive scenes, your project becomes **16 concurrent Racks × 16 Instruments** (256 tracks total), all locked to one master clock and mixed through a two-level console, dedicated Send A/B buses, a Master chain, and the SP-16's onboard Prophet-6-derived analog filter.

Every populated Rack runs continuously in the background when you press **PLAY**, while muted or silent Racks and effect slots automatically drop to zero DSP cost (`-90 dBFS` idle sleep) without losing phase. You can mute, solo, launch quantized patterns across three scopes (**Global**, **Rack**, or **Track**), sculpt chains of studio effects and external **CLAP** plug-ins, sample live with Retro Capture and synced Overdub, and bring Racks in and out without ever stopping the groove.

It runs directly from a standard **FAT32 USB stick** via `bootmenu 1.3.0+` in volatile RAM, leaving your internal Pioneer DJ firmware and eMMC sample drive untouched—and it also compiles natively for Linux x86-64 desktops in an 800 × 480 window.

---

## Showcase

<table>
  <tr>
    <td width="50%" align="center">
      <img src="docs/media/sceneview.png" alt="SceneView Dual 4×4 UI capture (800×480)" width="100%"><br>
      <sub><b>SceneView Dual 4×4 (800×480 UI):</b> 4×4 Racks grid + 4×4 Tracks grid, SHIFT quick-edit overlay, live status badges (PAD/STRIP), and integrated Rack/Track VU meters.</sub>
    </td>
    <td width="50%" align="center">
      <img src="docs/media/deviceview.png" alt="DeviceView UI capture (800×480)" width="100%"><br>
      <sub><b>DeviceView (800×480 UI):</b> Horizontal chain editor across 5 scopes (TRK, RCK, SND A, SND B, MST) with Studio DSP visuals, Sidechain routing, and Prophet-6-derived AFS lock.</sub>
    </td>
  </tr>
  <tr>
    <td width="50%" align="center">
      <img src="docs/media/mixer-racks.png" alt="2-Level Mixer Layer 1 Racks UI capture (800×480)" width="100%"><br>
      <sub><b>2-Level Mixer — Layer 1 Racks (800×480 UI):</b> 16 stereo Rack faders with live VU &amp; gain-reduction meters alongside Send A, Send B, and Master return strips.</sub>
    </td>
    <td width="50%" align="center">
      <img src="docs/media/mixer-tracks.png" alt="2-Level Mixer Layer 2 Tracks UI capture (800×480)" width="100%"><br>
      <sub><b>2-Level Mixer — Layer 2 Tracks (800×480 UI):</b> Press <code>HOME</code> to toggle directly into the focused Rack's 16 instrument strips and Rack bus controls.</sub>
    </td>
  </tr>
  <tr>
    <td colspan="2" align="center">
      <img src="docs/media/sampler-editor.png" alt="Sampler and Waveform Editor UI capture (800×480)" width="80%"><br>
      <sub><b>Pro Sampler &amp; Waveform Editor (800×480 UI):</b> Retro Capture, beat-synced Overdub, 8-layer recording undo, Auto-Trim, Auto-Normalize, Zero-Crossing snap, Auto-Slice, and offline WAV editing.</sub>
    </td>
  </tr>
  <!-- Optional CLAP plug-in view screenshot:
  <tr>
    <td colspan="2" align="center">
      <img src="docs/media/plugin-clap.png" alt="CLAP Plug-in Host" width="80%"><br>
      <sub><b>CLAP Plug-in Hosting:</b> External instruments and effects following the sp16plugins SPEC 0.2 standard with embedded UI and shared USB presets.</sub>
    </td>
  </tr>
  -->
</table>

---

## Why SP16:LIVE?

| Capability | Stock SP-16 `v1.60` | Classic Base (`main`) | SP16:LIVE (`two-layer`) |
| :--- | :--- | :--- | :--- |
| **Project Architecture** | 16 exclusive Scenes × 16 Tracks | 16 exclusive Scenes × 16 Tracks (modernized) | **16 concurrent Racks × 16 Instruments** (256 tracks, always-running) |
| **Scene / Rack Switching** | One scene audible at a time | One scene audible at a time | **All Racks phase-locked on PLAY**; mix live with Rack Mute/Solo &amp; Launch |
| **Mixer Topology** | Single-level 16-track strips | Classic 16-track strips + live meters | **2-Level Mixer (`HOME`)**: 16 Racks + Send A/B + Master ↔ 16 Rack Tracks |
| **Effect Chains (`DeviceChain`)** | Track `FX1`/`FX2` + `SEND` + `MASTER` | Track `FX1`/`FX2` + `SEND` + `MASTER` | **Track (≤3), Rack (≤3), Send A (≤2), Send B (≤2), Master (≤3)**; 128 sparse active Track FX chains (103 logical / 439 sparse FX slots) |
| **Built-in Effects** | Built-in insert/bus FX (`Chorus`, `Flanger`, `2 Band EQ`, `Filter`, `Delay`, `Lo-Fi`, `Distortion`, `Compressor`, `Phaser`, `Ducker`) | **+ `Vintage Pitch` &amp; `Reverb`** | **+ `Utility`, `Studio EQ` (live FFT), `Studio Comp` (external sidechain), `Auto Filter`, `Saturator` (2x), `Multi Delay` (6 algos), `Multi Reverb` (6 algos), `Master Limiter`** |
| **Sidechain &amp; Analog Filter** | Ducker; onboard Prophet-6-derived AFS on Master or 1 Track | Ducker; onboard Prophet-6-derived AFS on Master or 1 Track | **Acyclic Sidechain DAG** across Tracks/Racks/Sends, **Compressor/Ducker external audio sidechain** (Peak/RMS key or rising-edge trigger), + **exclusive Prophet-6-derived AFS owner** across Master, Rack, or Track |
| **Pattern Switching** | Scene-wide pattern change | Scene-wide pattern change | **3-Scope Quantized Launch** (Global, Rack, or Track) + silent `S → T → P` cascade |
| **Sampler &amp; Audio** | Basic recording &amp; slicing | Retro Capture, Overdub, `.flac`, offline WAV editor, `64×3` low-latency, disk streaming | **All Classic Base sampler &amp; streaming features** inside a 16×16 multi-rack engine |
| **CLAP Plug-ins (`SPEC 0.2`)** | None | `PLUGIN` tracks &amp; FX slots | **Concurrent multi-rack `PLUGIN` tracks &amp; FX slots** with out-of-process ABI guard |
| **Stock `.prj` Compatibility** | Native | Full round-trip import/export | **Imports `.prj` with `Exclusive` Rack mode preserved** (switch to concurrent anytime) |
| **Display &amp; Hardware Safety** | Stock Pioneer UI &amp; firmware | 60 fps GLES2 + `/dev/fb1` overlay + atomic FAT32 + `bootmenu` safe power-off | **All Classic Base hardware protections** + `-90 dBFS` idle sleep &amp; DSP budget governor |

---

## The workflow in 60 seconds

Every performance control on **SP16:LIVE** maps to the real physical Pioneer SP-16 panel and touchscreen—no external keyboard shortcuts required.

| Goal | Physical Panel / Touch Action |
| :--- | :--- |
| **Navigate** | Turn **Selector** in Global `SceneView` to move the Rack cursor without cutting audio; push **Selector** or tap a Rack **Pad `1–16`** to focus that Rack; press a Track **Pad `1–16`** inside a focused Rack to open `TrackView`. Tap **SCENE** to toggle Global ↔ Focused; hold **SCENE + Pad `S`** (then **`Pad T`**) to jump silently to any Rack or Track; press **BACK** to step back up. |
| **Perform** | Inside `TrackView`, all **16 pads** stay 100% performance-free (`TRACK`, `SLICE`, `SCALE`, polyphonic aftertouch). Use the **Touch Strip** (`MODE`, `HOLD`, **`SHIFT + MODE`** for `SCRATCH / SCRUB`). Press **PLAY** to launch all unmuted Racks phase-locked; press **STOP** once to fade loops and let tails ring, or twice for hard silence. |
| **Mix** | Press **HOME** to open the **2-Level Mixer** and toggle between **Layer 1 (16 Racks + Send A/B + Master)** and **Layer 2 (16 Tracks of the focused Rack)**. Hold **SCENE + Pad `r`** inside Mixer to switch Layer 2 live to Rack `r`. Use **MUTE + Pad `n`** to mute, or **hold MUTE + Pad `n`** to solo (Racks in Global/Layer 1, Tracks in Focused/Layer 2). |
| **Launch Patterns** | Hold **SCENE + STEP `1–16`** for quantized Rack launch. Hold **PATTERN + STEP `1–16`** for quantized pattern switching in the active **Scope** (`GLB` / `SCN` / `TRK`, toggled in the top ContextBar). Hold **PATTERN + Pad `S → T → P`** for a silent 3-step jump to `(Rack S › Track T › Pattern P)`. **SHIFT + PATTERN** sets Pattern Length; **SHIFT + PATTERN + Pad `M`** clears triggers. |
| **Sculpt Sound** | Tap **DEVICES (N)** in the ContextBar (or any device slot in `SceneView`/`TrackView`) to open **DeviceView** (`TRK`, `RCK`, `SND A`, `SND B`, `MST`), reorder (`<`/`>`), add (`+ FX`), assign **SC** (sidechain), or move the **onboard Prophet-6-derived AFS**. Hold **STEP `1–16`** + turn **Knobs `1–6`** for P-locks (**SHIFT + Knob** for fine adjust). Use the `SceneView` **EDIT** rail (`COPY/PAST/DUP/DEL/UNDO/REDO`), **SHIFT + TRACK** (`LIVE SAMPLING`), **SHIFT + REC** (`UNDO` take), and **SHIFT + STRIP MODE** (`BPM & QUANTIZE`). |
| **Exit / Power Safely** | Press the rear **POWER** button (`bootmenu 1.3.0+` required) to save, verify writes, mute outputs, drain audio, and cut power cleanly. To return to `bootmenu` without powering off, hold **SHIFT + USB STOP** for **`1.5 s`** or select **UTILITY › SYSTEM › EXIT TO BOOTMENU**. |

> Need a reference card next to the hardware? Keep [`docs/WORKFLOW-GUIDE.md`](docs/WORKFLOW-GUIDE.md) open.

---

## Architecture at a Glance

### Audio Signal Flow

```mermaid
flowchart LR
    V["Voices & Producers (Sample / Stream / Thru / CLAP)"] --> TC["Track DeviceChain (up to 3 slots)"]
    TC -->|"Track Pan & Fader"| RB["Rack Stereo Bus R01..R16 (+ up to 3 Rack FX)"]
    TC -->|"Track Send A / B"| SA["Global Send A (up to 2 slots)"]
    TC -->|"Track Send A / B"| SB["Global Send B (up to 2 slots)"]
    RB -->|"Rack Send A / B"| SA
    RB -->|"Rack Send A / B"| SB
    RB -->|"Rack Fader & OutAssign"| MB["Master DeviceChain (up to 3 slots + Master Limiter)"]
    SA --> MB
    SB --> MB
    P6["Onboard Prophet-6-Derived Analog Filter (Single Owner: Track / Rack / Master)"] -.->|"Exclusive Insert"| MB
    MB --> OUT["Outputs (MAIN 1-2, OUT 3-4, 5-6, 7-8, PHONES)"]
```

### Navigation State Machine

```mermaid
flowchart TB
    GLB["Global SceneView (Selector moves Rack cursor; Pads = R01..R16)"] -->|"Pad r or SelectorPush"| RCK["Rack Focused SceneView (Pads = T01..T16; MUTE+Pad = Track Mute/Solo)"]
    RCK -->|"BACK or Clean Tap SCENE"| GLB
    RCK -->|"Pad t"| TRK["TrackView (Rack r > Track t; all 16 Pads performance-free)"]
    TRK -->|"BACK"| RCK
    GLB -->|"HOME"| MIX1["Mixer Layer 1 (16 Racks + Send A/B + Master)"]
    RCK -->|"HOME"| MIX2["Mixer Layer 2 (16 Tracks of Focused Rack; Hold SCENE + Pad r swaps rack)"]
    TRK -->|"HOME"| MIX2
    MIX1 <-->|"HOME (Toggle Layer)"| MIX2
    GLB -->|"Tap DEVICES (N)"| DEV["DeviceView 800x480 (5 Scopes: TRK / RCK / SND A / SND B / MST)"]
    RCK -->|"Tap DEVICES (N)"| DEV
    TRK -->|"Tap DEVICES (N) or Slot"| DEV
```

---

## Install on the Instrument

**Zero-Flash Guarantee:** `livesp16` boots from a **FAT32** USB stick into RAM via `bootmenu` and never writes to the SP-16's internal firmware or eMMC drive.

1. Format a USB stick as **FAT32 (MBR)**.
2. Download `autoexec.bin` from `bootmenu` (`v1.3.0+`) and the **SP16:LIVE** hardware binary from the [`v1.0.0` release](https://github.com/labestiaroot/livesp16/releases/tag/v1.0.0) (or [`nightly-twl`](https://github.com/labestiaroot/livesp16/releases/tag/nightly-twl) for bleeding-edge builds).
3. Copy `autoexec.bin` and the binary (recommended filename **`livesp16-twl`** for SP16:LIVE, or `livesp16` for Classic Base) to the **root** of the USB stick.
4. Power on the SP-16 without the stick and wait for the stock home screen, then plug the stick into the top-panel **USB-A** port.
5. When `bootmenu` appears, turn **Selector** to highlight **SP16:LIVE** (`livesp16-twl`) and push **Selector** to boot.

```text
USB stick (FAT32)
├── autoexec.bin         # bootmenu 1.3.0+ (required for safe POWER standby)
├── livesp16-twl         # SP16:LIVE binary (creates livesp16-twl-data/ automatically)
├── livesp16             # (Optional) Classic Base side-by-side (uses livesp16-data/)
├── Plugins/             # Shared CLAP plug-ins (.clap, sp16plugins SPEC 0.2)
├── Presets/             # Shared presets (Presets/Plugins/ and Presets/FX/)
├── livesp16-twl.conf    # (Optional) key=value settings exported as LIVESP16_*
└── bootmenu.log         # Diagnostic log written by bootmenu
```

- **Safe Power-Off:** Press the rear **POWER** button (`AUTO STANDBY` uses the same flow). `livesp16` saves project state, preferences, and unsaved edits with atomic write verification, mutes outputs, drains ALSA cleanly, restores the display, and exits (`rc=76`) so `bootmenu 1.3.0+` unmounts FAT32 before cutting power.
- **Return to Boot Menu:** Hold **SHIFT + USB STOP** for **`1.5 s`** or open **UTILITY › SYSTEM › EXIT TO BOOTMENU**.
- **Updating:** Replace the binary file (`livesp16-twl`) on the USB root; your `livesp16-twl-data/` projects, samples, and settings stay intact.
- **Stock Coexistence:** Choose **Official SP-16 software** in `bootmenu`, or unplug the stick and power-cycle to return to 100% stock Pioneer DJ software. `livesp16` can also read stock projects and samples from internal storage (read-only) and `PIONEER DJ SAMPLER` folders on USB, and imports `.prj` projects with **`Exclusive`** Rack launch mode preserved. See [`docs/USB-INSTALL-GUIDE.md`](docs/USB-INSTALL-GUIDE.md) for detailed USB setup and troubleshooting.

---

## Choose Your Track

Both tracks share the same hardened SP-16 hardware layer and can live side-by-side on one USB stick with isolated data folders:

| Track | Branch | Nightly Channel | Recommended USB Filename | Data Folder | Best For |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **SP16:LIVE** *(Featured)* | [`two-layer`](https://github.com/labestiaroot/livesp16/tree/two-layer) | [`nightly-twl`](https://github.com/labestiaroot/livesp16/releases/tag/nightly-twl) | `livesp16-twl` *(or `livesp16-twl-dev`)* | `livesp16-twl-data/` | Performers wanting **16×16 concurrent Racks**, 2-level Mixer, DeviceChains, Studio DSP, and 3-scope patterns |
| **Classic Base** | [`main`](https://github.com/labestiaroot/livesp16/tree/main) | [`nightly`](https://github.com/labestiaroot/livesp16/releases/tag/nightly) | `livesp16` *(or `livesp16-dev`)* | `livesp16-data/` | Performers wanting the **conservative classic 16-track SP-16 workflow** modernized with Retro Capture, CLAP, and low-latency stability |

---

## For Developers

<details>
<summary><b>Desktop &amp; Hardware Builds, Emulator Smoke Test, Desktop Settings &amp; Source Layout</b></summary>

### Build (Linux Desktop &amp; SP-16 Hardware)

Requirements: CMake 3.25 or newer, Ninja, Python 3, a C++20 compiler, and Docker for the `armel` hardware cross-build. On Debian / Ubuntu desktop: `libasound2-dev libx11-dev libxext-dev libxi-dev libegl-dev libgles-dev` (Wayland: also `libwayland-dev libxkbcommon-dev wayland-protocols`).

```bash
git clone https://github.com/labestiaroot/livesp16.git
cd livesp16
cmake --preset linux-gcc && cmake --build --preset linux-gcc -j8 && ctest --preset linux-gcc -j8
deliverables/linux-gcc/livesp16                             # the desktop app
scripts/unit-build.sh                                       # hardware build -> deliverables/unit-armel/livesp16
scripts/smoke-boot.sh build/linux-gcc/src/app/livesp16 --display=none   # boots, plays a test tone into a WAV file
```

Every build copies its programs (`livesp16` and `sixteen-dump`) to `deliverables/<build>/`; Release builds strip deliverables while `build/<build>/` keeps debug info. Hardware builds run inside the `toolchain/Dockerfile` container (GCC 13, Debian wheezy `armel` `softfp <= GLIBC_2.13` sysroot). CI (`.github/workflows/ci.yml`) runs layer/lint checks (`tools/lint/`), desktop/headless/SDK/`unit-armel` builds, boot smoke tests, release benchmarks, and publishes `nightly` (`main`) and `nightly-twl` (`two-layer`).

### Test the Hardware Build in the Emulator

```bash
scripts/unit-build.sh
scripts/emu-smoke.sh ../djs1000-emulator
```

Runs the ARM binary directly under QEMU with the [DJS-1000 emulator](https://github.com/commit-collective/djs1000-emulator) SP-16 hardware shim, exercising panel input, audio, and standby (`build/emu-smoke/`). For USB boot and pad audio verification, see `python3 scripts/usb-smoke.py --help`.

### Desktop Settings

Settings are `key=value` lines in `~/.config/livesp16/livesp16.conf`, `LIVESP16_<KEY>` environment variables (for example `LIVESP16_WINDOW_SCALE=1.6`), or `--key=value` CLI flags (`livesp16 --help` lists all options):

| Setting | Values |
| :--- | :--- |
| `display` | `x11`, `wayland` (default when `WAYLAND_DISPLAY` is set), `none` |
| `window_scale` | `1` (800 × 480) or `1.6` (1280 × 768); defaults to largest fit |
| `render` | `soft` (default) or `gles2` (OpenGL ES 2 through EGL) |
| `audio_device` | device id from `--list_audio`, `jack`, or `file:<path.wav>` |
| `audio_period` | frames per period (`256` default on desktop; `128` default on SP-16 hardware; `64`, `128`, `256`, `512` supported) |
| `screenshot` | write the last frame (PPM) when the app quits |

On desktop, **Ctrl + mouse wheel** controls the touch strip, **F11** toggles strip `MODE`, and **F12** toggles `HOLD`.

### Source Layout (`19` Layered Modules)

| Folder | Role |
| :--- | :--- |
| `src/base` | threads, real-time helpers, OS wrappers, logging |
| `src/model`, `src/params`, `src/edit` | 16-rack data model, parameter catalogue, commands and undo |
| `src/presets` | unified preset browser and file store for CLAP plug-in and built-in FX presets |
| `src/dsp`, `src/fx`, `src/engine` | Studio DSP kernels, DevicePool, sidechain DAG, analog filter stage, concurrent RT engine |
| `src/midi`, `src/sync`, `src/audio` | MIDI ports, PRO DJ LINK sync, USB audio interfaces |
| `src/domain`, `src/services` | sample library, `.sixteen` bundles, stock `.prj`/`.tpkg`/`.scn` interop, atomic FAT32 saves, rendering |
| `src/surface`, `src/gui` | panel controls, SceneView Dual 4×4, 2-level Mixer, DeviceView, GLES2 / software renderers |
| `src/plugin` | CLAP plug-in host (`sp16plugins` SPEC 0.2) |
| `src/hal`, `src/platform` | hardware traits and backends: `imx6` (SP-16), `linux` (desktop), `headless` |
| `src/app` | application entry point and composition root |
| `tests/`, `sdk/sp16-clap` | Catch2 unit/snapshot/golden/bench suites and MIT CLAP SDK |
| `toolchain/`, `cmake/`, `scripts/`, `tools/` | cross-build toolchain, presets, deployment scripts, and lint/release checks |

`tools/lint/check-deps.py`, `tools/lint/lint-specifics.py`, and `tools/lint/rt-lint.py` enforce the 19-module DAG, platform hygiene, and zero-allocation RT audio constraints.

### Deeper Documentation

- [Illustrated User Manual (`docs/USER-MANUAL.md`)](docs/USER-MANUAL.md)
- [Architecture Atlas (`docs/atlas/INDEX.md`)](docs/atlas/INDEX.md)
- [Inception PRD &amp; ADRs (`docs/00-inception/PRD-SP16-LIVE-V5-MULTIRACK.md`)](docs/00-inception/PRD-SP16-LIVE-V5-MULTIRACK.md)
- [SP-16 Hardware Invariants (`docs/HARDWARE-INVARIANTS.md`)](docs/HARDWARE-INVARIANTS.md)
- [CLAP `sp16plugins` Compliance (`docs/sp16plugins-compliance.md`)](docs/sp16plugins-compliance.md)
- [Release &amp; USB/SSH Deploy Guide (`docs/RELEASE-AND-DEPLOY.md`)](docs/RELEASE-AND-DEPLOY.md)

</details>

---

## Lineage &amp; Ecosystem

**SP16:LIVE** (`livesp16`) is built atop a clean-room, open-source community ecosystem for Pioneer DJ hardware:

- **Upstream v2 open-source baseline (`0.2.3`)** — Pure C++20 (`0% JUCE`) groovebox architecture from which `livesp16` maintains its hardware-hardened Classic Base (`main`) and Multi-Rack SP16:LIVE (`two-layer`) tracks.
- **`bootmenu` (`v1.3.0+`)** — Community zero-flash USB boot menu (`autoexec.bin`) enabling side-by-side app booting and safe FAT32 standby handoff without modifying internal firmware.
- **[`hdslave/sp16plugins`](https://github.com/hdslave/sp16plugins)** — The **SPEC 0.2** CLAP plug-in ABI and shared USB `Plugins/` / `Presets/` standard followed by `livesp16`.

---

## Contributing &amp; Security

Bug reports, ideas, and pull requests are welcome: read [CONTRIBUTING.md](CONTRIBUTING.md) or open an [issue](https://github.com/labestiaroot/livesp16/issues). For hardware-safety or vulnerability reports, please follow [SECURITY.md](SECURITY.md).

## License

`livesp16` (**SP16:LIVE**) is dual-licensed: **AGPL-3.0-only** ([LICENSE](LICENSE)), free of charge, or a paid commercial licence ([LICENSING.md](LICENSING.md)) for products that cannot follow the AGPL. Making and selling music with it needs no commercial licence. The plug-in SDK (`sdk/sp16-clap`) is **MIT**. Fonts and other components are listed with their licences in [THIRD_PARTY.md](THIRD_PARTY.md).

This is an independent community project. It is not affiliated with or endorsed by Pioneer DJ or AlphaTheta. TORAIZ and SP-16 are their trademarks, used here only to say which hardware this runs on. No firmware, firmware data, or factory content is included, and nothing is written to the instrument's firmware.
