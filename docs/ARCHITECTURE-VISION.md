# LiveSP16 (`Live Sixteen`) Architecture Vision

> **Current Status:** `PRE-REWORK STANDBY` — This fork is currently synced to `freesp16/freesp16` `main` (`6e3cd3a`) with `livesp16` identity and governance in place. Implementation rework waves have **not** started yet and are awaiting completion of hardware probe diagnostics and Firmware Atlas verification.

## 1. Strategic Direction: Native `C++20 / JUCE 9` Point-of-Convergence

Instead of running multi-process desktop audio stacks (`jackd` + per-plugin processes + Python UI over `Xfbdev`) on a `4x ARM Cortex-A9 @ 1.0 GHz` SoC, **Live Sixteen** builds directly on `freesp16`'s proven clean-room `C++20 / JUCE 9` modular architecture (`src/{core,engine,services,io,ui,platform,app}`):

- **Single native `armel softfp + NEON` executable (`<= GLIBC_2.13`):** Eliminates inter-process context-switch overhead, redundant ASRC resampling, and X11 CPU blitting.
- **Direct Vivante `-fb` GPU acceleration (`60 FPS`):** Uses dynamic `dlopen()` dispatch (`libGAL-fb -> libEGL-fb -> libGLESv2-fb`) over `/dev/fb0` (`800 x 480 RGB565`), keeping total VRAM strictly inside the hardware's `SZ_16M` (`16 MiB`) contiguous limit.
- **Zero-Flash USB deployment:** Boots cleanly from FAT32 USB via `bootmenu` (`autoexec.bin`), leaving internal NAND flash completely untouched.
- **100% Standalone Stage Mandate:** All live performance mixing, track navigation, modulation, and macro workflows operate natively from the SP-16 physical panel and `800 x 480` touchscreen. External mixer MIDI controllers are explicitly out of scope; DIN/USB MIDI is dedicated to clock sync, notes, and sequencing external gear.

## 2. Planned Core Capabilities

### 2.1 Seven Track Machines (`#0..#6`)

| ID | Track Machine | Architectural Scope & Guardrails |
| --- | --- | --- |
| **`#0`** | **Nested Multi-Cell Kit & Drum Rack** | 1 Track holds `16 Pads x 4 Banks (A-D via SHIFT + BAR 1..4) = 64` sub-cells, each with an independent `1..128` step lane and per-cell output routing override (`Rack Sub-Mix`, `MAIN 12/14`, `OUT 3-8`, `Prophet-6 DSF`, `PFL Cue`). |
| **`#1`** | **Sampler** | Multi-point sample playback with per-step parameter locks and modulation. |
| **`#2`** | **Transient Slicer** | Transient slicing mapped across pads. |
| **`#3`** | **Warped Audio Stem** | Real-time time-stretch (`Signalsmith Stretch`). Disallowed inside `#0` sub-cells. |
| **`#4`** | **Live Looper** | Pre-allocated `64 MiB` ring buffer + quantized recording (`QREC`). Disallowed inside `#0` sub-cells. |
| **`#5`** | **In-Process Synths & `softfp` LV2/CLAP** | Native lock-free engines and `armel softfp` plugins running in-process under `FPSCR` FTZ+DN guards. Polyphonic variant disallowed inside `#0` sub-cells. |
| **`#6`** | **External MIDI** | DIN / USB MIDI sequencing for external hardware instruments. |

**Nested Rack DSP Protection:** All sub-cells share a pre-allocated (`mlock`) global dynamic pool of `32-48` voices. Silent cells (`<= -90 dBFS`) drop into **Idle-Sleep (`0%` CPU)**, and attempting to place heavy machines (`#3`, `#4`, `#5-poly`) inside a Rack sub-cell is deterministically rejected (`ERR_CELL_MACHINE_EXCEEDS_DSP_BUDGET`).

### 2.2 Standalone Live Performance Suite

- **Polyphonic `Split 8+8`:** Simultaneous pad split for melodic and rhythmic performance.
- **`Clip Sound Source`:** Background pre-allocation with clean `2-10 ms` crossfades.
- **`Mutant FaderMatrix` + `MagneticDragLock`:** Touch-locked virtual fader lanes with `0.25x` fine-scrub precision.
- **`Pad VCA / Filter`:** Direct pad pressure modulation routed lock-free to engine parameters.
- **`128-Step TR-REC` + `8x Motion Designer`:** 8-page step sequencer with 8 automation lanes and dual-slew analog filter CV smoothing.
- **`Scatter` Performance Engine:** Phase-locked 2-bar stutter/retrigger buffer (`<= 1.75 MiB`).
- **5-Axis L1/L2 Disambiguation & 1-Tap Panic Exit:** Visual header/color hierarchy between Top Tracks (L1) and Nested Rack Cells (L2), with instant 1-tap return (`HOME` / `SCENE` / double-tap `TRACK`) without interrupting audio.

## 3. Target SMP Partitioning & Resource Budgets

```text
Core 0 : PanelHandler (SCHED_FIFO 98, 3 ms SPI) + FilterHandler + GlDisplay (60 FPS Vivante -fb) + NetSyncGuard (IPv4)
Core 1 : AsyncDiskStreamer + NextSetPreloader (Zero-Dropout background I/O) + USB hot-unplug watcher
Core 2 : AudioMasterThread (SCHED_FIFO 88) -> Mixer NEON, Send FX, Direct Triple-SSI ALSA
Core 3 : ParallelDspWorker (SCHED_FIFO 86) <-> atomic lock-free barrier with Core 2 + ScopedVfpFtzGuard
```

| Resource | Hard Target Ceiling | Notes |
| --- | --- | --- |
| **Audio Latency (`44.1 kHz`)** | `5.8 - 8.7 ms` (`p = 128`) | Direct Triple-SSI ALSA; `0` ASRC on Prophet-6 DSF loop with exact phase compensation |
| **System RAM (`DDR3`)** | `<= 720 MiB` active set | Out of `~959 MiB` usable free RAM (no swap); leaves `>= 239 MiB` headroom |
| **GPU VRAM (`galcore`)** | `8.59 - 9.64 MiB` (`<= 16 MiB`) | Fixed boot-time reservation in `GlDisplay::init()`; `0` runtime allocations |
| **Stage Resilience** | `< 10 ms` mute / `< 3 s` recovery | Static `< 500 KiB` `sp16-guardian` supervisor, `unshare -m` `/dev` whitelist, `STAGE_LOCK`, Thermal/DSP Governor |
