---
id: livesp16-atlas-04-hal-storage-network-formats
title: "LiveSP16 Atlas 04 — Hardware HAL Invariants, Storage Formats, Network Sync & Bootmenu Handoff"
version: "0.2.0"
parent: "./INDEX.md"
status: active
date: "2026-11-29"
clean_room_policy: "INV-FW-03"
---

# 04 — Hardware HAL Invariants, File Formats, Network & `bootmenu` Contract

> **Parent Atlas:** [`INDEX.md`](./INDEX.md) · **Previous:** [`03-ui-screens-and-workflows.md`](./03-ui-screens-and-workflows.md) · **Machine Index:** [`livesp16-atlas-index.json`](./livesp16-atlas-index.json)

---

## 1. Bare-Metal Hardware HAL Survival Invariants (`src/platform/imx6/`)

Every hardware-facing code path in `src/platform/imx6/`, `src/app/`, and `src/engine/` is audited against `sp16_safety_preflight` (`sp16-atlas` MCP), `EP085_Main_R` stock firmware truth, and QRT1001 / Megasonda `v4.0.0` silicon truth:

| Invariant ID | Target Device / Bus | Physical Hazard | LiveSP16 Enforced Implementation |
| :--- | :--- | :--- | :--- |
| **`H-05`** | `/dev/gpiodrv` (`GPIO` pins `{5, 93, 126, 133, 134}`) | `chardev_read()` calls `gpio_direction_input()`; reading pin `93` (`SABRESD_POWER_OFF`) **immediately cuts unit power**. | `Imx6AnalogLoop::writeLine()` (`src/platform/imx6/audio/AnalogLoop.cpp:23-40`) opens `/dev/gpiodrv` **`O_WRONLY \| O_CLOEXEC`**, never calls `read()` on write-only pins, seeks to `kSelectLine` (`133`) / `kLimitLine` (`134`), and caches `lastRouting_`/`lastLimiter_` in RAM. |
| **`ERR-11`** | `/dev/gpiodrv` `GPIO5_IO05` (pin `133`, `SEL_xDSF/THRU`, `QRT1001 DWX3865 RY5400/RY6200`) | `GPIO5_IO05 = 1` enters **Factory Audio Test Mode** (`EP085_Main_R` `0x0037db48` & `0x005361a4`), hard-wiring `AK4458 MAIN` directly through the analog filter and bypassing normal send/return control. | `CodecMap.h::filterSelectLevel()` (`src/platform/imx6/io/CodecMap.h:43`) returns `0` unconditionally, and `Imx6AnalogLoop::setRouting()` (`src/platform/imx6/audio/AnalogLoop.cpp:42-49`) holds GPIO `133` at `0` permanently (`AK4458 DRY -> MAIN OUT` + `AK4452 Send -> Prophet-6 -> AK5386 Return` active). Bypass/active filter switching runs digitally inside `AnalogFilterSlot`. |
| **`RED-01`** | Prophet-6 DSF Return (`hw:ak4452audio,1` -> `AnalogFilterSlot`) | Hardware analog filter return arrives **`180°` phase-inverted** relative to dry mix with `-0.697 dB` passband insertion loss (`DAC=4`) and `804`-frame (`18.23 ms`) round-trip lag, causing cancellation or `ACTIVE` toggle clicks. | `EngineHost` (`src/app/EngineHost.cpp:40-42`) sets `invertAnalogReturn = analogLoop` and `analogLoopLatencyFrames = 804` (`0` on desktop/tests), forwarded via `Engine.cpp:73-74` to `ExternalLoop::setInvertReturn()` (`AnalogFilterSlot.cpp:95-102`) and `AnalogFilterSlot::setLoopLatencyFrames()` (`Prime` `16` blocks / `1,024` frames + `256`-sample `CrossfadeIn`/`Out`). `CodecOptions` (`CodecGroup.h:44-45`, `Imx6AudioSystem.cpp:48-49`) sets `sendGain = 0.5f` (`-6.02 dB`) and `returnGain = 2.1672f` (`2.0 * 1.0836`, `+6.70 dB`). |
| **`INV-MS-BL`** | `/sys/class/backlight/*` (`IC7101 BD81A04EFV-M` `PWM2_OUT`) | Writing the virtual `/sys/class/backlight/backlight/*` sysfs node causes an immediate **Kernel Oops (`do_DataAbort`)**. | `Imx6Display::isUnsafeBacklightPath()` (`src/platform/imx6/display/Imx6Display.cpp:41-46`, enforced at `:133-139`) refuses `"backlight"` or `"*/backlight"` at runtime, logging `(INV-MS-BL)` and leaving `backlightMax_ = 0`. Normal operation uses `/sys/class/backlight/pwm-backlight.1` (`max_brightness` RO + `brightness` via `io::backlightValue()`). |
| **`RED-02`** | `/dev/fb0` (`800×480 RGB565`) & Vivante `GC2000` (`lib*-fb.so`) | Exiting without resetting `/dev/fb0` leaves residual frames or off-page `yoffset` on handoff to `bootmenu` or stock UI; desktop-style `Soft` default wastes CPU; per-frame client vertex arrays add CPU/driver copy overhead. | `Bootstrap.cpp:329-331` defaults `imx6` (`caps().analogLoop == true`) to `hal::RenderBackend::Gles2` (`Vivante -fb`, `FB_MULTI_BUFFER=2`) with `RenderBackend::Soft` fallback and immediate constructor splash `drawFrame(0)` in `Loop::Loop()`. `GlesRenderer` (`src/gui/render/GlesRenderer.cpp:26-28, 72-145, 204-245`) adds a 3-slot VBO ring (`kVboSlots = 3`, `64 KiB` initial, `256 KiB` cap/slot -> `768 KiB <= 1 MiB` inside `SZ_16M`) with `GL_STREAM_DRAW`, `vbo=3`/`vbo=off` status, `deleteBuffers` cleanup, and dual fallback. `Imx6Display::restore()` (`Imx6Display.cpp:252-275`, called in `Imx6Platform::~Imx6Platform()`) unconditionally `memset(0)`s `/dev/fb0` (`fix.smem_len`), sets `xoffset=0, yoffset=0` via `FBIOPAN_DISPLAY`, and executes `FBIO_WAITFORVSYNC`. |
| **`ERR-12`** | Linux `3.0.101` `mlockall(MCL_FUTURE)` + Vivante `galcore` (`libEGL-fb.so` / `drv_ioctl`) | Calling `mlockall(MCL_CURRENT \| MCL_FUTURE)` before `Loop::Loop()` initializes Vivante `libEGL-fb.so` (`RenderBackend::Gles2`) causes `MCL_FUTURE` to pre-fault zero pages into DMA/GPU mmap VMAs before `remap_pfn_range()`, triggering a kernel `BUG_ON` in `remap_pfn_range()` (`dma_mmap` <- `gckOS_AllocateNonPagedMemory` <- `gckOS_AllocateContiguous` <- `galcore` `drv_ioctl`) and a permanent `mmap_sem` `D`-state deadlock (`exit_mm` -> `sys_futex` -> `get_user_pages_fast` -> `__down_read`). | `Imx6Tuning::apply()` (`src/platform/imx6/system/Imx6Tuning.cpp:81-85`) calls **`base::os::lockCurrentMemory()`** (`src/base/os/Memory.h:11`, `src/base/os/posix/Memory.cpp:21`: **`::mlockall(MCL_CURRENT)` only**; the unit has `0` swap), keeping resident RT/audio pages locked without poisoning subsequent `galcore` DMA `remap_pfn_range()` VMAs. |
| **`INV-MS-WDG`** | `/dev/watchdog` | Kernel enables `CONFIG_WATCHDOG_NOWAYOUT=y`; opening forces hard reboot if not fed. | **Zero** `open()` or `write()` references to `/dev/watchdog` anywhere in `projects/livesp16/src/`. |
| **`DSI-DEADLOCK` / `RED-09`** | `SSI1` (`hw:ak4458audio,0`), `SSI2` (`hw:ak4452audio,0`), `SSI3` (`hw:ak4452audio,1`) | `snd_pcm_link()` between `SSI1` (`main_`) and `SSI2` (`phones_`), master-first teardown, or capture/playback boundary underflows freeze or click (`imx-ssi.c:384`). | `CodecGroup` (`src/platform/imx6/audio/CodecGroup.h/.cpp`) opens `main_`, `phones_`, `lineIn_`, `send_`, `return_` **unlinked** in one process; negotiates `MMAP_INTERLEAVED` (`CodecOptions::mmap = true`, `audio_mmap=0|1`) with `snd_pcm_hw_params_any()` fallback to `RW_INTERLEAVED`, `pcmWritei`/`pcmReadi`, `[mmap]`/`[rw]` in `describe()`, `CODECMAP_NEON` SIMD + silent `FILTER SEND` gate (`isPairSilent`/`sendWasSilent_` keeping `SSI3` clocks running), `prefillPeriods = periods - 1`, `silence_threshold = 0` & `silence_size = boundary`, `lockCurrentMemory()` pre-spawn, `lastCap_[4]` `32`-sample fade, and slave-first `stop()` (`return_ -> send_ -> lineIn_ -> phones_ -> main_`). |
| **`CDC-SPI-32`** | `/dev/cdc_spi2.0` (`AD7147` Touch Strip, `ECSPI3`) | Sending `kReqStripReset` (`CDC_IOC_WR_RESET`, `0x40017006UL`) triggers a blocking **`2000 ms` (`2 s`) kernel `msleep` stall** during strip open. | `kStripSteps` (`src/platform/imx6/io/SpiDevice.h:53-55`, opened in `CdcStrip::start()` `:23`) omits `kReqStripReset` and sends `{kReqSetBits=32, kReqSetBytes=4, kReqSetInterval=3}`, matching stock `EP085_Main_R` `CdcImpl_initSpi @ 0x00384364`. `ribbon.applyTo` defaults to `1` (`SELECTED` track, `SettingsColumns.cpp:230`, `UtilitySync.h:45`). |
| **`TOUCH-TS0`** | `/dev/subucom_spi0.1` (`ECSPI1 CS1`, `M2 uCOM IC8008`) | No I2C touch controller and no `/dev/input/ts0` exist (`ERR-01`). | `PanelCodec` / `TouchDecoder` decode 4-wire resistive `DSX1128` coordinates from `RX[0x2c..0x2f]`, enforce frame stability (`touchJumpMax = 48`), read `/root/data/*touchcalibration` RO with fallback `940/72/87/866`, and persist user calibration atomically (`TouchCalibrationFile.cpp:80-90`). |
| **`POWER-RX5`** | `/dev/subucom_spi0.1` (`RX[5] bit 4`, `TX[102..103]`) | Power button is **`RX[5] bit 4` active-LOW** (NOT `RX[62]` HardMute echo). | `PanelCodec` debounces active-LOW `RX[5] bit 4`; hardware power-off (`powerOff = true`) runs `TX[102]` (`0x66` HardMute) -> `CodecGroup::stop()` -> `Imx6Display::restore()` -> `sync()` -> `TX[103]` (`0x67` Standby ACK) + all lamps dark. |
| **`PNL-06`** | `/dev/subucom_spi0.1` (`RX[5] bit 6`) | Unclean USB stick pull risks FAT32 corruption during active recording or unmounts live `bootmenu` stick. | `InputRouter` routes `USB STOP` (`kSafeEjectHoldMs = 2000.0`) to `Imx6Storage::eject()`, which blocks unmount if recording or if `mountPoint == BOOTMENU_STICK` (`Imx6Storage.cpp:95-100`), flushes `syncAll()`, and executes `umount2()`. |
| **`SPI-LED-CLAMP`** | `/dev/subucom_spi0.1` (`TX[1..96]`) | Driving RGB LED channels `> 74` (e.g. `255`) overdrives front-panel LED bus. | `PanelCodec` / `LampSchedule` clamp every RGB LED channel strictly to **`0..74`**. |
| **`ABI-SOFTFP`** | `toolchain/cross.cmake`, `toolchain/check-glibc.sh` | Stock rootfs requires **`armel softfp <= GLIBC_2.13`** (`PT_INTERP = /lib/ld-linux.so.3`); mixing `armhf` or Vivante `-x11`/`-fb` crashes. | `APP_LINK_X11=OFF` device preset links `0` X11/GL `DT_NEEDED`, static `libstdc++`/`libgcc`, and passes `check-glibc.sh` (`BLD-03`: `0` `GLIBCXX_*`/`CXXABI_*`, `0` `Tag_ABI_VFP_args`). |

### 1.1 PR #2 Hardware Bring-Up Deep-Dive (`ERR-11`, `RED-01`, `RED-09`, `RED-02`, `CdcStrip`, `Gles2`)

```mermaid
flowchart LR
    MAIN["AK4458VN TDM16\nmain_ (SSI1 Master)"] -->|"GPIO5_IO05 = 0\n(SEL_xDSF/THRU, ERR-11)"| DRY["DRY -> MAIN OUT\n(Normal Operation)"]
    SEND["AK4452,1 FilterSend\nsend_ (SSI3 Unlinked)"] -->|"Prophet-6 DSF\nHardware Loop"| RET["AK5386VT FilterReturn\nreturn_ (SSI3 Unlinked)"]
    RET -->|"ExternalLoop::setInvertReturn(true)\n180 deg negate (RED-01)"| AFS["AnalogFilterSlot\nDigital Bypass / Active Blend"]
    MAIN -.->|"GPIO5_IO05 = 1 TRAP\nFactory Audio Test Mode"| TEST["AK4458 Hard-Wired\nThrough Analog Filter"]
```

- **Prophet-6 Relay Truth (`ERR-11` + `RED-01`):**
  - Stock `EP085_Main_R` (`0x0037db48` & `0x005361a4`, matching `QRT1001 DWX3865 RY5400/RY6200`) establishes that `GPIO5_IO05` (pin `133`, `SEL_xDSF/THRU`) is **not** a runtime bypass toggle: `0` keeps `AK4458 DRY -> MAIN OUT` and `AK4452 Send -> Prophet-6 -> AK5386 Return` active, whereas `1` engages Factory Audio Test Mode (hard-wiring `AK4458 MAIN` directly through the analog filter).
  - LiveSP16 enforces `filterSelectLevel() == 0` (`src/platform/imx6/io/CodecMap.h:43`) and `Imx6AnalogLoop::setRouting()` (`src/platform/imx6/audio/AnalogLoop.cpp:42-49`) to lock GPIO `133` at `0` permanently, toggling analog filter active/bypass purely in `AnalogFilterSlot` (`src/engine/afs/AnalogFilterSlot.h/.cpp`) while `AudioTopology::invertAnalogReturn = true` (`src/engine/Topology.h:28`, `src/app/EngineHost.cpp:40`, `src/engine/Engine.cpp:73`) drives `ExternalLoop::setInvertReturn()` (`AnalogFilterSlot.h:75`, `AnalogFilterSlot.cpp:95-102`) to invert the `180°` phase-flipped hardware return.
- **Triple-SSI Unlink, `MMAP_INTERLEAVED` & Teardown (`RED-09`):**
  - `CodecGroup` (`src/platform/imx6/audio/CodecGroup.cpp:59-120, 148-199`) opens `main_` (`hw:ak4458audio,0`, blocking master), `phones_` (`hw:ak4452audio,0` playback, `SND_PCM_NONBLOCK`), `lineIn_` (`hw:ak4452audio,0` capture, `SND_PCM_NONBLOCK`), `send_` (`hw:ak4452audio,1` playback, `SND_PCM_NONBLOCK`), and `return_` (`hw:ak4452audio,1` capture, `SND_PCM_NONBLOCK`) with **zero `snd_pcm_link()` calls** between `SSI1` (`main_`) and `SSI2` (`phones_`) or `SSI3` (`send_`/`return_`). `openPcm(..., bool tryMmap)` tries `SND_PCM_ACCESS_MMAP_INTERLEAVED` (`CodecOptions::mmap = true`, `audio_mmap=0|1` in `Imx6AudioSystem.cpp:52` & `Settings.cpp:112`) and resets `hw_params` via `snd_pcm_hw_params_any()` to fall back cleanly to `SND_PCM_ACCESS_RW_INTERLEAVED` (`pcmWritei`/`pcmReadi`, `[mmap]`/`[rw]` suffix in `CodecGroup::describe()` `:221`).
  - `CodecGroup::stop()` (`src/platform/imx6/audio/CodecGroup.cpp:254-262`) joins the `SCHED_FIFO 80` audio thread and drops streams strictly slave-first: `return_ -> send_ -> lineIn_ -> phones_ -> main_`, preventing `imx-ssi.c:384` kernel deadlock.
- **Display, GPU VBO Ring & `mlockall` Bring-Up (`ERR-12` + `RED-02` + `INV-MS-BL` + `Gles2` Default):**
  - `Imx6Display::isUnsafeBacklightPath()` (`src/platform/imx6/display/Imx6Display.cpp:41-46`, checked `:133-139`) blocks `/sys/class/backlight/backlight` at runtime before any sysfs read/write.
  - `Imx6Display::restore()` (`Imx6Display.cpp:252-275`) unconditionally maps `/dev/fb0`, calls `std::memset(map, 0, fix.smem_len)`, resets `xoffset = 0; yoffset = 0` via `FBIOPAN_DISPLAY`, and issues `FBIO_WAITFORVSYNC`.
  - `Bootstrap.cpp:329-331` defaults `imx6` (`platform.caps().analogLoop == true`) to `hal::RenderBackend::Gles2` (with automatic fallback to `hal::RenderBackend::Soft` in `Loop::Loop()` `src/app/Loop.cpp:14-20`), and `Loop::Loop()` renders frame `0` immediately upon construction (`Loop.cpp:30-31`) so the LCD never sits dark during subsystem initialization. `GlesRenderer` (`src/gui/render/GlesRenderer.cpp:26-28, 72-145, 204-245`) pre-allocates a 3-slot VBO ring (`kVboSlots = 3`, `64 KiB` initial, `256 KiB` cap/slot -> `768 KiB <= 1 MiB` inside Vivante `GC2000` `SZ_16M`) using `glBufferData(..., GL_STREAM_DRAW)` + `glBufferSubData`, reports `" vbo=3"` / `" vbo=off"` in `describe()`, cleans up via `deleteBuffers` in `~GlesRenderer()`, and falls back to client-side vertex arrays when VBO entrypoints are absent or frame vertices exceed `256 KiB`.
  - **`ERR-12` (`MCL_CURRENT`-Only Memory Locking):** On Linux `3.0.101`, calling `::mlockall(MCL_CURRENT | MCL_FUTURE)` inside `Imx6Tuning::apply()` before `Loop::Loop()` initializes Vivante `libEGL-fb.so` (`RenderBackend::Gles2`) causes `MCL_FUTURE` to pre-fault zero pages into DMA/GPU mmap VMAs prior to `remap_pfn_range()`, triggering a kernel `BUG_ON` in `remap_pfn_range()` (`dma_mmap` <- `gckOS_AllocateNonPagedMemory` <- `gckOS_AllocateContiguous` <- `galcore` `drv_ioctl`) and a permanent `mmap_sem` `D`-state process deadlock (`exit_mm` -> `sys_futex` -> `get_user_pages_fast` -> `__down_read`). Because the SP-16 has `0` swap, `Imx6Tuning::apply()` (`src/platform/imx6/system/Imx6Tuning.cpp:81-85`) switches to `base::os::lockCurrentMemory()` (`src/base/os/Memory.h:11`, `src/base/os/posix/Memory.cpp:21`), invoking `::mlockall(MCL_CURRENT)` only.
- **Capacitive Touch Strip SPI & Default Scope (`SpiDevice.h` + `CdcStrip.cpp` + `SettingsColumns.cpp`):**
  - `kStripSteps` (`src/platform/imx6/io/SpiDevice.h:53-55`) configures `{kReqSetBits=32, kReqSetBytes=4, kReqSetInterval=3}` matching `EP085_Main_R CdcImpl_initSpi @ 0x00384364` and eliminates `kReqStripReset` (`0x40017006UL`), avoiding the `2000 ms` kernel `msleep` stall on `/dev/cdc_spi2.0`.
  - `ribbon.applyTo` defaults to `1` (`SELECTED` track) and `ribbon.repeatZones` / `ribbon.repeatPriority` default to `0` (`4 (1/4-1/32)` / `HELD PADS`) in `src/gui/screens/utility/SettingsColumns.cpp:234-236` and `src/app/UtilitySync.h:45`, synced to `engine::mod::Ribbon` via `UtilitySync::frame()`.

### 1.2 Audio Calibration, NEON SIMD, `MMAP`/Buffer Wiring, Silent Send Gate & SMP Affinity

- **Prophet-6 Send/Return Unity Calibration (`CodecOptions` + `Imx6AudioSystem.cpp`):**
  - `CodecOptions::sendGain = 0.5f` (`-6.02 dB`, `src/platform/imx6/audio/CodecGroup.h:44`): scales `FilterSend` before `io::packS24()` (`CodecGroup.cpp:409`) to reserve digital headroom for `DRIVE > 0`; configurable via `filter_send_gain` (`[0.0, 1.0]`, `Imx6AudioSystem.cpp:48`).
  - `CodecOptions::returnGain = 2.1672f` (`2.0 * 1.0836`, `+6.70 dB`, `CodecGroup.h:45`): fused directly into `io::unpackS24(..., gain, ...)` (`CodecGroup.cpp:343`) to undo `-6.02 dB` send scaling plus the `-0.697 dB` physical Prophet-6 passband insertion loss measured by `--dsi-probe v2` at `DAC=4`; configurable via `filter_return_gain` (`[0.0, 4.0]`, `Imx6AudioSystem.cpp:49`).
- **ARM NEON SIMD `CodecMap` (`src/platform/imx6/io/CodecMap.h:29-36`, `CodecMap.cpp:10-56, 91-174`):**
  - Under `CODECMAP_NEON` (`!APP_SIMD_SCALAR && (__ARM_NEON || __ARM_NEON__)`), `makePackConstants` + `quantize4` provide 4-frame NEON fast-paths (with scalar tails) for `packTdm()`, `packS24()`, and fused-gain `unpackS24(..., float gain, ...)`.
- **ALSA `MMAP_INTERLEAVED` Fallback, `audio.bufferSize` & Silent `FILTER SEND` Gate:**
  - `openPcm(..., bool tryMmap)` (`CodecGroup.cpp:59-120`) tries `SND_PCM_ACCESS_MMAP_INTERLEAVED` (`CodecOptions::mmap = true`, `audio_mmap=0|1`) and falls back via `snd_pcm_hw_params_any()` to `RW_INTERLEAVED` (`pcmWritei`/`pcmReadi`, `[mmap]`/`[rw]` in `describe()` `:221`).
  - `isPairSilent` + `sendWasSilent_` (`CodecGroup.h:89`, `CodecGroup.cpp:50-56, 232, 394-412`) skip `packS24()` on silent `FILTER SEND` periods while continuously calling `writeAux(*send_, sendBytes_.data())` so `SSI3` clocks never stop.
  - `Bootstrap.cpp:199-207` maps `utility.get("audio.bufferSize", 2.0f)` to `{64, 128, 256, 512}` frames when CLI/env `audio_period` is absent.
- **`AnalogFilterSlot` Latency-Primed Clickless Crossfade (`Topology.h:31`, `EngineHost.cpp:44`, `Engine.cpp:74`, `AnalogFilterSlot.h/.cpp`):**
  - `EngineHost` populates `AudioTopology::analogLoopLatencyFrames = 804` (`18.23 ms`) when `analogLoop == true` (`0` on desktop/legacy unit tests), forwarded by `Engine::prepare()` to `AnalogFilterSlot::setLoopLatencyFrames()`.
  - Same-point `ACTIVE` toggles with a live loop and `loopLatencyFrames_ > 0` skip the `AFS-006` `128`-sample dip: `ACTIVE` ON enters `Xfade::Prime` for `ceil((lag + 64 + 128) / 64) = 16` blocks (`1,024` frames) keeping dry audio uninterrupted while ramping `FilterSend` up over `kSendFade = 128` samples, then transitions to `Xfade::In` (`kCrossfadeSamples = 256` dry↔wet linear blend); `ACTIVE` OFF enters `Xfade::Out` (`256`-sample wet→dry crossfade while ramping `FilterSend` down to `0` over `128` samples to avoid DC step into the resonant Prophet-6); mid-transition re-toggles reverse smoothly via `steer()`. Route/point changes and `lag == 0` preserve the `AFS-006` `128`-sample dip.
- **ALSA Prefill Cushion, Silence Handling, `lockCurrentMemory()` & Capture-Gap De-Click (`CodecGroup.h/.cpp`):**
  - Playback `openPcm()` (`CodecGroup.cpp:105-116`) configures `prefillPeriods = std::max(1u, periods - 1u)` (`2` periods = `512` frames = `11.6 ms` at `periods == 3`) for `start_threshold` (`period * prefillPeriods`), plus `silence_threshold = 0` and `silence_size = boundary` matching stock `EP085_Main_R` (`0x0058eea0`); `CodecGroup::prefill()` (`:264-281`) writes `periods - 1` silence periods on initial start and after `-EPIPE` recovery.
  - `CodecGroup::start()` (`:233, 246`) resets `lastCap_` and invokes `base::os::lockCurrentMemory()` (`MCL_CURRENT`) right before spawning the `Role::Audio` (`SCHED_FIFO 80`, `Core 1`) thread.
  - `CodecGroup::readCapture()` (`:325-363`) stores the tail sample of each `LINE IN` / `FILTER RETURN` period in `lastCap_[4]` (`CodecGroup.h:88`) and fades linearly to `0` over `kFade = 32` samples on capture gaps (`captureGaps_`).
- **UI & Dual-Core `ForkJoin` Core Pinning (`src/app/Bootstrap.cpp:172-177, 295-303`, `src/base/threads/ThreadMap.cpp:156-160`, `src/app/EngineHost.cpp:59-87`):**
  - `Bootstrap.cpp` calls `base::threads::adopt(map, base::threads::Role::Ui)` pinning the main UI thread (GLES2 VBO rendering, `ui.showCpu` 500 ms telemetry, and FAT32 autosave) to **`Core 0` (`nice -2`)** off `Core 1` (`Role::Audio`, `SCHED_FIFO 80`), and when `dsp_threads != "0"` (default `1` on `>= 2` cores) spawns `Role::Dsp` (`Core 3`, `SCHED_FIFO 79`) for dual-core `ForkJoin` DSP (`stopDspHelper()` joined before `engine_` destruction).

---

## 2. Storage, Project Codecs & Media File Formats (`src/services/`)

| Format / Extension | Subsystem & Source Files | Direction & Limits | Format Contract & Safety Hardening |
| :--- | :--- | :--- | :--- |
| **`.sixteen/`** (Native Bundle) | `NativeCodec` (`src/services/store/NativeCodec.h/.cpp`, `Migrations.h`, `MigrationV2..V5.cpp`, `AtomicWriter.cpp`) | Read / Write (**Schema `v5`**) | Directory bundle: `meta.json` (`format.name = "sixteen-project"`, `version = 5`, `samplePool`), `project.json` (16 scenes × 16 tracks, routing, FX, ribbon, MIDI, arrangement), sparse `patterns/scene-NN.json` (1-based), `samples/` (`Collect & Save`). Atomic staging via `AtomicWriter`; unknown future schema versions open read-only (`PRJ-052`); full `v1 -> v2 -> v3 -> v4 -> v5` migration chain (v5 adds SP-16 22 scales & `C0..B9` MIDI note clamp). |
| **`.prj` + `.wav.dat`** (Official SP-16) | `Sp16Import` (`src/services/interop/sp16/`) & `Sp16Export` (`src/services/interop/sp16export/`) | Read (always) / Write (flag `ext.interop.export`) | Decodes/encodes `"vltrgzip"` + zlib JUCE ValueTree (`ProjectData`) and `StepMatrix` track-major step records (`ParamIndexMap`). Lossless round-trip via `Extras` (`sp16.<Node>.<prop>`). Export enforces `44.1 kHz` WAV `<= 64 s`, builds into `<folder>.partial` and refuses writing directly onto an instrument disk (`isInstrumentDisk()`). |
| **`.zss`** (Zynthian Snapshot) | `ZssImporter` (`src/services/interop/ZssImporter.h/.cpp`) | Read-Only (`<= 4 MiB`, `<= 64` chains) | Maps Zynthian chains & `zs3` processors to `core::model::PluginTrack`, verifies `cpuTier` / `allowInRack64` against `ZynCatalog`, rewrites paths through `ZynthianPathResolver` (CWE-22 jail), and rejects malformed JSON / prototype pollution (`ERR_INVALID_ZSS_SNAPSHOT`). |
| **`.midnam`** (MIDI Name Doc) | `MidnamParser` (`src/services/plugin/MidnamParser.h/.cpp`) | Read-Only (`<= 1 MiB`, depth `<= 64`) | Hardened XML parser labeling `16`-pad drum banks (`SFZ-TR808`, `SFZ-TR909`, `AVL-Drumkits`, `Fabla-Generic`). Zero XXE, zero `<!ENTITY>` / DTD expansion, zero external DTD fetch, strict MIDI note bounds `[0..127]`. |
| **`.flac` / `.wav` / `.aif` / `.aiff` / `.aifc`** | `AudioFile` & `Decoder` (`src/services/library/AudioFile.h/.cpp`, `third_party/dr_libs/dr_flac.h`) | Read-Only (Decode on `Core 1` worker) | Custom bounds-checked RIFF WAVE (`PCM 8/16/24/32`, `F32/F64`, `WAVE_FORMAT_EXTENSIBLE`), AIFF/AIFC, and **`dr_flac` MIT single-header** `16`/`24`-bit FLAC (`DSP-03`, zero `libFLAC`, zero RT allocation). Corrupt/truncated files return `ERR_DECODE_FAILED` with `0` XRUNs. |

### 2.1 CBOR Model Reflection & `SliceSettings::colours` Persistence (`src/model/Track.h`, `src/model/fields.def`, `src/services/store/ModelCodec.h`)

- **`model::SliceSettings` Schema (`src/model/Track.h:53-61`, `src/model/fields.def:47-52`):**
  - Tag `1`: `grids` (`std::vector<std::int64_t>`) — user-moved/added slice frame positions.
  - Tag `2`: `gridCount` (`int`, default `16`) — equal-division slice grid count.
  - Tag `3`: `windowOffset` (`int`, default `0`) — `AREA` bank offset (`16` slices per page).
  - Tag `4`: **`colours`** (`std::vector<std::int64_t> colours {}`) — per-slice palette overrides (`0..15`); negative entries (`< 0`, such as `-1` sparse padding created by `domain::slice::setSliceColour()` in `src/domain/SliceEdits.cpp:304`) or an empty/unpopulated vector resolve to the auto palette `slice & 15` (`domain::slice::sliceColour()`, `src/domain/SliceEdits.cpp:278-283`).
- **CBOR Bundle Encoding (`src/services/store/ModelCodec.h:80-96, 180-212`, `src/services/store/Bundle.cpp:157`, `src/model/Reflect.h`):**
  - `encodeStruct()` / `decodeStruct()` serialize `SliceSettings` inside `scene-NN.cbor` by numeric `fields.def` tag; default-equal fields (`colours.empty()`) are omitted on write, while older bundles without tag `4` decode as `{}` (all auto palette). Round-trip parity with `LockSlot::Slice` is verified in `tests/unit/services/test_model_codec.cpp:170-188`.

---

## 3. Network Clock Sync (`ProDjLinkService`, `src/services/net/ProDjLinkService.h/.cpp`)

`services::net::ProDjLinkService` runs on a non-RT `SCHED_OTHER` thread on **Core 0**, targeting `eth0` (`IC2602 LAN8720A-CP`, **`100Base-TX` RMII only**):

- **IPv4-Only (`AF_INET`):** Stock Linux `3.0.101` compiles `# CONFIG_IPV6 is not set`; supports `AutoIP` (`169.254.0.0/16`) or DHCP with zero IPv6 sockets.
- **UDP Ports:**
  - **`50000`** (`kPortKeepalive`) — Pro DJ Link device keepalive / discovery
  - **`50001`** (`kPortBeat`) — Pro DJ Link beat & phase packets
  - **`50002`** (`kPortStatus`) — Pro DJ Link status / master BPM packets
  - **`20808`** (`kPortAbletonLink`, optional) — IPv4-only Ableton Link bridge (`224.76.78.75:20808`)
- **Stage Security & Anti-Flood Guardrails (`NET-01`):**
  - `O_NONBLOCK` sockets with `SO_RCVBUF = 65536` (`64 KiB`), `kMaxDatagramBytes = 1500`.
  - Anti-flood rate limiter: **`<= 200` packets per `5 ms`** (`kMaxPacketsPer5Ms = 200`); excess datagrams dropped with zero dynamic allocation.
  - Peer table bounded to **`<= 4` peers** (`kMaxPeers = 4`, `5000 ms` timeout) with optional IPv4 whitelist.
  - **`SYNC_GUARD`:** Clamps valid BPM to **`[40.0 .. 220.0]`** and rejects instantaneous BPM jumps **`> ±15%`** (`kSyncGuardRatio = 0.15`).
  - **`STAGE_LOCK`:** Zero listening TCP/admin ports (SSH/Telnet/HTTP) in live stage mode; cable disconnect seamlessly holds internal clock with `0` phase jumps.

---

## 4. `bootmenu` Zero-Flash USB Handoff Contract *(Read-Only Interface)*

> **Boundary Note:** `projects/bootmenu/` is owned independently (Pilar 4). This section documents the read-only runtime contract between `bootmenu` (`autoexec.bin` / `launcher.sh`) and the `livesp16` binary.

```mermaid
sequenceDiagram
    participant UDEV as "Stock SP-16 udev + decrypt_autoexec.sh"
    participant BM as "bootmenu (RAM /tmp/bootmenu)"
    participant LIVE as "livesp16 (RAM disk, armel softfp)"

    UDEV->>BM: Decrypt autoexec.bin in RAM -> run launcher.sh <USB_STICK>
    BM->>BM: Inspect USB apps & .note.appinfo ("AINF")
    BM->>BM: Exit menu (release /dev/fb0, /dev/subucom_spi0.1, ALSA)
    BM->>LIVE: Mount /root/data -> <USB>/livesp16-data/ + export LIVESP16_* & BOOTMENU_*
    LIVE->>LIVE: Run standalone (mlock code, Vivante -fb, Triple-SSI ALSA)
    Note over LIVE: On EXIT TO BOOTMENU / SHIFT+USB STOP / POWER:
    LIVE->>LIVE: CodecGroup::stop() (return->send->lineIn->phones->main) -> Imx6Display::restore() (fb0 memset 0 + FBIOPAN_DISPLAY(0,0) + FBIO_WAITFORVSYNC)
    LIVE-->>BM: Exit process -> bootmenu regains display/panel (or TX[102]/TX[103] Standby ACK cuts power)
```

### USB Stick Layout & Discovery Rules (`projects/bootmenu/docs/apps.md`)

- **Binary Eligibility:** 32-bit little-endian ARM EABI `armel` (`softfp <= GLIBC_2.13`) executable (or static `musl` ARM executable with no `PT_INTERP`). Optional encrypted app binaries use sector-CBC with the unit's `<unit-key-file>` decrypted strictly in volatile RAM by `bootmenu`.
- **Stick Paths:** `<stick>/livesp16`, `<stick>/apps/livesp16`, or folder app `<stick>/apps/livesp16/` (`app.ini` with optional `exe=` binary or POSIX `#!/bin/sh` launcher).
- **Embedded ELF Metadata (`.note.appinfo`, generated by `tools/gen-app-info.py`):** Owner `"APPINFO"`, type `1`, magic `"AINF"`, format `1`, header `128` bytes containing UTF-8 name (`48 B`), version (`24 B`), reverse-DNS ID `"org.livesp16.app"` (`40 B`), and `128×128` straight-alpha `RGBA8` icon pixels.
- **Runtime Environment Exported by `bootmenu`:**
  - `BOOTMENU_STICK`, `BOOTMENU_APP_DIR`, `BOOTMENU_APP_ID`, `BOOTMENU_UNIT` (`"sp16"` or `"djs1000"`).
  - Every `key=value` line in `<stick>/livesp16.conf` exported as `LIVESP16_<KEY>`.
  - `/root/data` bind-mounted to `<stick>/livesp16-data/` (**zero internal NAND writes**); binary copied to and executed from a RAM disk so accidental USB stick removal never crashes running code.
- **Return-to-`bootmenu` Exit Paths & `BOOTMENU_STICK` Guard:**
  - **`UTILITY > SYSTEM` `"EXIT TO BOOTMENU"`:** Declared in `src/gui/screens/utility/SettingsList.cpp:194` (`{kAction, "EXIT TO BOOTMENU", {}, "action:system.exitBootmenu", "needs:bootmenu"}`), visible only when `UtilityView::bootmenu` is true (`:437-438`), routed through `SystemArea.cpp:212-218` (`system.exitBootmenu`) to `AppContext::exitToBootmenu` (`src/app/Bootstrap.cpp:393-399`, armed when `BOOTMENU_STICK` is non-empty; sets `powerOff = false` and calls `loop.quit()`).
  - **`SHIFT + USB STOP` (`1500 ms` Hold Chord):** `InputRouter::kBootmenuExitHoldMs = 1500.0` (`src/surface/InputRouter.h:67`) monitored in `InputRouter::frame()` (`src/surface/InputRouter.cpp:324-329`) invokes `shell_.exitToBootmenu()`, preserving a deterministic hardware escape path even if touch/UI state is unresponsive.
  - **`Imx6Storage::eject()` `BOOTMENU_STICK` Guard:** `src/platform/imx6/system/Imx6Storage.cpp:95-100` compares the target `volume.mountPoint` against `BOOTMENU_STICK`; when matched, it calls `syncAll()` and returns failure `"Boot stick is in use (exit to bootmenu to remove)"` so normal `USB STOP` safe-eject (`2000 ms`) cannot unmount the live `bootmenu` stick.
  - **Clean Teardown (`powerOff = false`):** `CodecGroup::stop()` drops streams slave-first (`return_ -> send_ -> lineIn_ -> phones_ -> main_`), `Imx6Platform::~Imx6Platform()` (`src/platform/imx6/Imx6Platform.cpp:103-111`) stops `CdcStrip` & `PanelLink`, runs `Imx6Display::restore()` (`fb0` black `memset` + `FBIOPAN_DISPLAY(0,0)` + `FBIO_WAITFORVSYNC`), and calls `Imx6Tuning::restore()`, skipping `TX[103]` Standby ACK so `bootmenu` regains display, ALSA, and panel cleanly.

---

## 5. Fast Build Architecture (`ci/fast-builds` — CI & Local WSL2 Cross-Toolchain + SSH Deploy)

```mermaid
flowchart LR
    GH["GitHub Actions ci.yml"] -->|"Stage 3: ccache + zstd\nBuildx scope=toolchain-v2"| IMG["sp16-toolchain:v2-gcc13\n/opt/sp16 armel glibc 2.13"]
    IMG -->|"workflow_dispatch\nexport_toolchain=true"| TAR["Artifact: sp16-toolchain-linux-x86_64\nsp16-toolchain-v2-gcc13.tar.zst"]
    TAR -->|"One-time unpack\n/opt/sp16"| WSL["WSL2 Ubuntu-24.04 x86_64\nNinja + ccache on ext4"]
    WSL -->|"check-glibc.sh + gen_app_info.py --check"| ELF["Verified armel ELF\nGLIBC <= 2.13 + AINF"]
    ELF -->|"ssh root@${SP16_IP}\nctl update livesp16"| UNIT["SP-16 Hardware\nbootmenu HTTP/SSH Runtime"]
```

### 5.1 GitHub Actions CI (`.github/workflows/ci.yml` + `toolchain/Dockerfile` Stage 3)

- **Desktop & Headless Matrix (`jobs.build` on `ubuntu-24.04`):**
  - Matrix presets: `[linux-gcc, linux-clang, headless]` (Ninja generator via [`CMakePresets.json`](../../CMakePresets.json)).
  - Installs `ccache` alongside `ninja-build`, ALSA, X11, and EGL/GLES headers, then restores/saves compiler cache via `hendrikmuhs/ccache-action@v1.2` (`key: ${{ matrix.preset }}`, `max-size: 1G`).
  - Configures with `CCACHE_COMPILERCHECK=content` and `-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache`, prints `ccache -s` after `cmake --build`, runs `ctest --preset ${{ matrix.preset }} --parallel "$(nproc)"`, and executes `scripts/smoke-boot.sh build/${{ matrix.preset }}/src/app/livesp16 --display=none`.
- **Docker Toolchain Image (`toolchain/Dockerfile` Stage 3):**
  - Stage 1 (`sysroot`: Debian `wheezy` `armel` `eglibc 2.13` + multiarch relative symlinks) and Stage 2 (`gcc`: `binutils 2.42` + `gcc 13.3.0` `--with-arch=armv7-a --with-tune=cortex-a9 --with-fpu=neon --with-float=softfp --with-mode=thumb --with-glibc-version=2.13`) remain untouched so the Buildx GHA layer cache (`cache-from`/`cache-to: type=gha,scope=toolchain-v2` for `sp16-toolchain:v2-gcc13`) stays hot.
  - Stage 3 (`FROM debian:bookworm-slim`) adds `ccache` and `zstd` via `apt-get install`, installs [`cross.cmake`](../../toolchain/cross.cmake) to `/opt/sp16/cross.cmake`, and installs [`check-glibc.sh`](../../toolchain/check-glibc.sh) + [`sp16-pkg-config`](../../toolchain/sp16-pkg-config) under `/usr/local/bin/`.
- **Cross-Build Job (`jobs.armel` — `unit-armel`) & On-Demand Toolchain Export:**
  - Restores/saves cache via `hendrikmuhs/ccache-action@v1.2` (`key: unit-armel`, `max-size: 1G`).
  - Runs `docker run --rm` mounting `"${{ github.workspace }}":/w` and `"$CCACHE_HOST_DIR":/ccache` (`CCACHE_HOST_DIR="${CCACHE_DIR:-$HOME/.cache/ccache}"`), setting `CCACHE_DIR=/ccache`, `CCACHE_BASEDIR=/w`, `CCACHE_NOHASHDIR=1`, `CCACHE_COMPILERCHECK=content`, `CCACHE_MAXSIZE=1G`, and running `trap "chown -R \$HOST_UID:\$HOST_GID build/unit-armel deliverables /ccache 2>/dev/null || true" EXIT`.
  - Configures and builds `unit-armel` with `-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache` and `-j"$(nproc)"`, prints `ccache -s`, and runs `sh toolchain/check-glibc.sh build/unit-armel/src/app/livesp16` (`<= GLIBC_2.13`) + `python3 tools/gen/gen_app_info.py --check build/unit-armel/src/app/livesp16` (verifies `.note.appinfo` `"AINF"`).
  - **On-Demand Export (`workflow_dispatch` boolean input `export_toolchain`, default `false`):** When `github.event_name == 'workflow_dispatch' && inputs.export_toolchain == true`, packs `/opt/sp16` inside `sp16-toolchain:v2-gcc13` via `tar -I "zstd -T0 -6" -cf /w/sp16-toolchain-v2-gcc13.tar.zst -C /opt sp16` (with `chown` in `trap EXIT`) and uploads artifact `sp16-toolchain-linux-x86_64` (`retention-days: 7`).

### 5.2 Local WSL2 Cross-Build & Live Ethernet/SSH Iterate Loop

- **One-Time WSL2 Host Setup (`Ubuntu-24.04`, x86_64, `glibc >= 2.39`):**
  - Extract the `sp16-toolchain-linux-x86_64` tarball (`sp16-toolchain-v2-gcc13.tar.zst`) to `/opt/sp16` (providing `arm-linux-gnueabi-gcc` 13.3.0, `binutils` 2.42, `wheezy` `armel` sysroot, and `cross.cmake`).
  - Install `/usr/local/bin/sp16-pkg-config` (wrapping `PKG_CONFIG_SYSROOT_DIR=/opt/sp16/sysroot` and `arm-linux-gnueabi` `PKG_CONFIG_LIBDIR` so [`cross.cmake`](../../toolchain/cross.cmake) isolates target pkg-config queries) plus `ccache`, `zstd`, `ninja-build`, `cmake`, and `python3`.
- **Persistent Linux `ext4` Build Tree:**
  - Keep the Ninja + `ccache` build directory on native WSL2 `ext4` (e.g. `/home/<user>/livesp16-v2-build/unit-armel`) rather than `/mnt/*` 9P mounts, configuring with `unit-armel` (`APP_PLATFORM=imx6`, `CMAKE_BUILD_TYPE=Release`, `APP_BUILD_TESTS=OFF`), `-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache`, and `CCACHE_COMPILERCHECK=content`.
- **Pre-Deploy Verification & Live SSH Streaming Deploy (Zero USB Stick Cycling):**
  1. Verify ABI & ELF metadata before every unit upload:
     ```sh
     sh toolchain/check-glibc.sh /home/<user>/livesp16-v2-build/unit-armel/src/app/livesp16
     python3 tools/gen/gen_app_info.py --check /home/<user>/livesp16-v2-build/unit-armel/src/app/livesp16
     ```
  2. Stream the verified `livesp16` ELF directly over Ethernet/SSH into the running `bootmenu` HTTP/SSH runtime on the unit (`INV-FW-03`: always parameterize `${SP16_IP}`):
     ```sh
     ssh root@${SP16_IP} "ctl update livesp16" < /home/<user>/livesp16-v2-build/unit-armel/src/app/livesp16
     ```
