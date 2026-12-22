# TORAIZ SP-16 Hardware Invariants (`livesp16`)

> **Version / Architecture:** `livesp16` (`v0.0.1`, `AGPL-3.0-only`, pure C++20, **`0% JUCE`**, `19` `src/` modules + `src/viewmodel/`, selective sync of upstream `v2` `0.2.3 @ 399e516` excluding `ea2a485`, `sp16plugins` SPEC 0.2 CLAP hosting, `Ola 1.5` hardening `H-1..H-10`, `PR-01..PR-09`)  
> **Hardware Target:** Pioneer DJ TORAIZ SP-16 (`NXP i.MX6Quad` `MCIMX6Q5EYM10AD`, `Linux 3.0.101-2790-gc248ed7 #4 SMP PREEMPT`, `VFPv3-D32 + NEON`, `1 GiB DDR3`, `0` swap)  
> **Reconciled Against:** Service Manual **`QRT1001`** (`72` pages), hardware live telemetry (`D1..D8`), `--dsi-probe v2`, and local project docs ([`FORK-STRATEGY.md`](./FORK-STRATEGY.md) · [`sp16plugins-compliance.md`](./sp16plugins-compliance.md) · [`USB-INSTALL-GUIDE.md`](./USB-INSTALL-GUIDE.md) · [`HARDWARE-BURNIN-CHECKLIST.md`](./HARDWARE-BURNIN-CHECKLIST.md) · [`docs/atlas/INDEX.md`](./atlas/INDEX.md))

---

## 1. Binary ABI, `musl` Traps, `FPSCR` & Kernel `3.0.101` Timing

- **Strict `armel softfp` ABI (`<= GLIBC_2.13`):** All system ELF binaries and Vivante `-fb` libraries on the unit (`495/495` in `lib.sfs`) are `armel softfp` (`e_flags = 0x05000002`, dynamic linker `/lib/ld-linux.so.3`). Compiling GPU-linked binaries as `hardfp` breaks `dlopen()` and corrupts `GLfloat` register passing.
- **Compiler Flags:** `arm-linux-gnueabi-g++` with `-std=c++20 -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=softfp -static-libstdc++ -static-libgcc`, verified against `<= GLIBC_2.13` to avoid both the obsolete `GCC 4.6` `libstdc++` on target and `musl` ABI traps.
- **Vivante `-fb` Runtime Dispatch (`Imx6Display` / `EglSurface`):** Never link `-lGAL`, `-lEGL`, or `-lGLESv2` directly and never link `-lX11` / `-x11` variants. Load dynamically via `base::os::DynLib::open()` (`RTLD_NOW | RTLD_GLOBAL`) in strict order `libGAL-fb.so -> libEGL-fb.so -> libGLESv2-fb.so.2.0.0` inside `Imx6Display::createGles2()` and `EglSurface::init()`.
- **Standalone Static Tools & `4` Verified `musl 1.2.5` Traps:** Helper binaries without GPU linkage (e.g., `sp16-megasonda`) must link `-static` with `musl` (modern `glibc -static` aborts with `FATAL: kernel too old` on `3.0.101`). Guard against:
  1. **Stack (`128 KiB` default):** Allocate DMA/TDM buffers on heap/static `.bss` and enforce `pthread_attr_setstacksize >= 512 KiB - 1 MiB` (`SIGSEGV rc=139` otherwise).
  2. **`time64` vs `time32` ALSA `ioctl` structs:** Translate the `6` `timespec`-bearing structs in `sound/asound.h`.
  3. **`sched_setscheduler()` `ENOSYS` (`D6` / `MUSL-TRAP-01`):** `musl` `sched_setscheduler()` returns `-1` (`errno = 38`, `ENOSYS`) on `3.0.101`; invoke `syscall(SYS_sched_setscheduler, ...)` directly.
  4. **WAV `S32_LE` vs Raw `S24_LE` (`D3_AK4452_0_S24LE` Resolved):** `D3` `aplay rc=1` drift is resolved; feeding raw `S24_LE` to `hw:ak4452audio,0` passes `rc=0` across `512..32` periods (prior `rc=1` was solely due to a `32`-bit `WAVE_FORMAT_EXTENSIBLE` `S32_LE` container).
- **Audio Master Clock, No ARM vDSO & Wall Clock:**
  - **`IC3502 CY2302SXI-1`:** Generates `22.5792 MHz -> 45.1584 MHz` (gated by `GPIO7_IO12 CLK_CONT` -> `CLK1_P` pin `D7`; `ssi1/2/3_clk = 22,579,200 Hz`, locked to `44,100 Hz`).
  - **No ARM vDSO on `Linux 3.0.101`:** `clock_gettime()` is always a real kernel syscall (`librt` required on `glibc 2.13`). `CodecGroup::run()` calls `monotonicNs()` twice per ALSA period; avoid per-sub-block instrumentation in hot DSP inner loops.
  - **Untrusted Cold-Boot Wall Clock:** Unit has no RTC battery and cold-boots to year `2016`; `hal::SystemClock::wallTrusted()` requires `wallNs > 1,577,836,800,000,000,000 ns` (`2020-01-01`).
- **VFPv3 Denormal & Default NaN Protection (`FPSCR.FZ | FPSCR.DN` / `RED-08`):** Stock hardware runs with **`FPSCR = 0x63000010`** — setting **both** bit `24` (`FZ` Flush-to-Zero) and bit `25` (`DN` Default NaN) to eliminate `>120`-cycle subnormal kernel traps and NaN payload propagation. Every RT/DSP worker thread (`Spawn.cpp` / `Fpu.cpp`) and external CLAP plugin boundary (`sp16plugins` SPEC 0.2) enforces `FPSCR |= (1u << 24) | (1u << 25)`.
- **CLAP Plugin ELF ABI Gate (`sp16plugins` SPEC 0.2 §1.4):** `Scanner` / `ElfCheck` validates external `.clap` DSOs out-of-process (`Probe` child process with timeout) for `ARM` `armel softfp`, `clap_entry`, `<= GLIBC_2.13`, and runtime exports before `dlopen()` in the host process, storing shared user presets in `<shared>/Presets/Plugins/` alongside `<shared>/Presets/FX/` (`src/presets/PresetFiles`).

---

## 2. Vivante `GC2000` VRAM (`SZ_16M`), `ERR-12` (`MCL_CURRENT`) & Display (`Imx6Display`)

- **Contiguous VRAM Budget (`SZ_16M = 16 MiB`):** Kernel `galcore` (`156 MHz`, IRQs `41/42/43`) reserves `16 MiB` (`~12–13 MiB` usable). `1280 x 768 RGBA8` buffers trigger `GL_OUT_OF_MEMORY`. `GlesRenderer` uses `3` branchless shaders, an IBO, scissor damage tracking, `RGB565` / `GL_ALPHA` textures, and a `3`-slot `GL_STREAM_DRAW` VBO ring (`64 KiB` init, `256 KiB` cap/slot = `<= 768 KiB`, client-array fallback) pre-allocated once at initialization (`<= 9.64 MiB` total, `0` per-frame GPU allocations).
- **`ERR-12` Memory Locking (`mlockall(MCL_CURRENT)` / Surgical `mlock` Only):** Calling `mlockall(MCL_FUTURE)` before Vivante `libEGL-fb.so` / `galcore` initialization pre-faults zero pages into GPU/DMA VMAs prior to `remap_pfn_range()`, causing a **kernel `BUG_ON` and permanent `mmap_sem` D-state deadlock** on `Linux 3.0.101`. Because the unit has `0` swap, use surgical RT buffer `mlock()` (`CodecGroup::start()`) / `mlockall(MCL_CURRENT)` only (`Memory.cpp`). Never combine `MCL_FUTURE` with Vivante `-fb`.
- **`/dev/fb0` Double-Buffer Negotiation & `/dev/fb1` Hardware Overlay:** Live stock `/dev/fb0` (`DISP3 BG`, `800 x 480 RGB565` @ `59.53 Hz`) may report **`var.yres_virtual = 480` (`smem_len = 768,000 B`, single page)** unless `yres_virtual = 960` is negotiated. `Imx6Display` negotiates `yres_virtual = 960` (`800 x 960` double buffer) for zero-copy `FBIOPAN_DISPLAY` page flipping when `var.yres_virtual >= 2 * var.yres && fix.smem_len >= 2 * fix.line_length * var.yres`, and falls back cleanly (`FB_MULTI_BUFFER="1"` / unset) when single-page. The kernel also exposes `/dev/fb1` (`DISP3 FG`), which `Imx6Overlay` configures via `mxcfb` ioctls as a hardware overlay for meters, toasts, and badges (degrading cleanly when absent).
- **Mandatory `FBIOPAN_DISPLAY(0, 0)` Teardown (`RED-02`):** Exiting with `yoffset != 0` leaves `bootmenu` or subsequent apps shifted/black. `~GlesRenderer()` frees GL buffers/textures/program, `~EglSurface()` calls `eglMakeCurrent(..., EGL_NO_CONTEXT)` + `eglTerminate()`, and `Imx6Display::restore()` (invoked by `~Imx6Platform()` and signal handlers) clears `/dev/fb0` (`memset(0)`), sets `xoffset = 0, yoffset = 0` via **`FBIOPAN_DISPLAY`**, and waits for `FBIO_WAITFORVSYNC`.

---

## 3. Triple-SSI ALSA Audio, `MMAP_INTERLEAVED`, `RED-09` & Prophet-6 (`ERR-11`)

- **SMP Core Partitioning (`ThreadMap` + `IrqPlan` + `Imx6Tuning`):**
  - **Core 0:** UI/GLES2 (`Normal`, `nice -2`) + unmatched IRQs (`eth0` IRQ `150`).
  - **Core 1:** `Audio` (`CodecGroup`, `SCHED_FIFO 80`) + `sdma` IRQ (`430.5/s` @ `512x3`, `44,100/period * 5` streams).
  - **Core 2:** `Clock` (`FIFO 85`), `MidiIn` (`75`), `Panel` (`72`), `MidiOut` (`70`), `UsbAudio` (`68`), `Strip` (`65`), `Pdjl` (`ProDjLinkListener`, `SCHED_OTHER`), plus `IRQ 59` (`UART2`), `spi_imx`, `ehci` IRQs and `subucom`/`cdc_spi` `FIFO 98` kthreads.
  - **Core 3:** `ForkJoin` `Dsp` workers (`FIFO 79`, idle-skip when `maskB == 0` per `H-7`), `Stream` (`45`), `Recorder` (`40`), **`0` IRQs**.

| Device | Kernel / `QRT1001` Silicon | Role | Format & Critical Rules |
| :--- | :--- | :--- | :--- |
| `hw:ak4458audio,0` (`SSI1` / `AUD4`) | `IC5400 AK4458VN` (`I2C0 0-0010`) + `RY5400`/`Q5400` (`UNSPECIFIED_IN_QRT1001`)/`D5400` (`UNSPECIFIED_IN_QRT1001`) | Playback-only 8-out DAC | **`16ch TDM256 S16_LE @ 44,100 Hz`** (`BCLK = 11.2896 MHz`); valid audio lives on **even slots only**: `MAIN = 12/14`, `OUT 3-4 = 8/10`, `OUT 5-6 = 4/6`, `OUT 7-8 = 0/2` (`CodecMap` `CODECMAP_NEON`). Heap-allocate `alignas(32)` buffers. |
| `hw:ak4452audio,0` (`SSI2` / `AUD5`) | `IC6600 AK4452AN/VN` (`I2C0 0-0012`) + **`IC5203 AK5386VT`** (`AUD5_RXD`, `+16 dBu`, `33 kOhm`) + `NJM4556AD` | Master clock, `PHONES` & `LINE IN` | **Open first.** Raw **`S24_LE`** (`D3` resolved `rc=0`) with `-6.02 dB` (`0.5f`) headphone scaling (rejects `S32_LE` WAV container). Kernel source `ERR-02` misnames `AK5386VT` as `AK5358`. Decouple `SSI2` clock-master open from `PHONES`/`LINE IN` logical channel selection (`CodecGroup::open()` currently gates `send_`/`return_` on `phones_`/`lineIn_`). |
| `hw:ak4452audio,1` (`SSI3` / `AUD6`) | `IC6000 AK4452VN` (`I2C0 0-0013`) + **`IC6001 AK5386VT`** (`AUD6_RXD`) | Prophet-6 analog filter send/return | Slave (`CBS_CFS`) of `SSI2`. **Never call `snd_pcm_link()` and never split TX/RX across processes** (`imx-ssi.c:384` + `imx-ak4452.c:58-84` deadlock). Single-process `CodecGroup` runs **`ALSA MMAP_INTERLEAVED x5`** (`Direct-DMA` `snd_pcm_mmap_begin`/`commit` with `RW_INTERLEAVED` fallback), `periodFrames` factory default **`128x3`** (`H-2`, hardware-validated **`32..2048`** range including **`64x3`** ~`4.35 ms` RTT ultra-low-latency profile), continuous silent `FilterSend` zero-feed, `snd_pcm_forward()` + `32`-sample de-click fade, and **slave-first teardown (`RED-09`)**: `return_ -> send_ -> lineIn_ -> phones_ -> main_`. |

- **Verified `CodecGroup` ALSA `MMAP_INTERLEAVED` Start & Exit-Safe Wait Rules (`RED-09` / `Direct-DMA`):**
  1. **Explicit `snd_pcm_start()` after MMAP Commit:** Unlike `snd_pcm_writei()`, `snd_pcm_mmap_commit()` does **not** automatically transition a `SND_PCM_STATE_PREPARED` playback stream to `SND_PCM_STATE_RUNNING` (leaving the hardware silent and `avail == 0`). `CodecGroup` must call `ensurePlaybackStarted()` (`if (snd_pcm_state(pcm) == SND_PCM_STATE_PREPARED) snd_pcm_start(pcm)`) after `prefill()`, after `writeMain()` / `writeAux()` MMAP commits (including `snd_pcm_mmap_writei` fallback), and after `-EPIPE` recovery/`snd_pcm_prepare()`.
  2. **Never Block Indefinitely with `snd_pcm_wait(pcm, -1)` on the RT Audio Thread:** When `avail == 0` in `beginMmapChunk()`, a blocking wait with timeout `-1` deadlocks `CodecGroup::stop()` during standby or `EXIT TO BOOTMENU` (`SHIFT + USB STOP`). Always use a bounded wait (`snd_pcm_wait(p.pcm, 50)`, retrying on `-EINTR`), check `quit_` before waiting (`return -ECANCELED`), start `SND_PCM_STATE_PREPARED` streams if needed while waiting, and guard `CodecGroup::run()` when `quit_` is set so teardown finishes deterministically.

- **Prophet-6 Hardware & `ERR-11` (`Imx6AnalogLoop` / `AnalogFilterSlot::ExternalLoop`):**
  - **`ERR-11` (`GPIO5_IO05`, pin `133` `SEL_xDSF/THRU`) — NOT a Runtime THRU Bypass:** `QRT1001` (`DWX3865` `RY6200` + `RY5400` `VSR1008`) and `EP085_Main_R` confirm `pin 133 = 0` is **normal operation** (`AK4458` dry -> `MAIN OUT` and `AK4452,1` Send -> Prophet-6 -> `AK5386VT` Return active), whereas **`pin 133 = 1` engages Factory Audio Test Mode** (routing `AK4458` Master directly through the analog filter). Hold `pin 133 = 0` permanently (`CodecMap::filterSelectLevel() == 0`, `Imx6AnalogLoop::setRouting()`) and toggle filter active/bypass digitally in `AnalogFilterSlot` (`ExternalLoop`, `256`-sample clickless crossfade). `GPIO5_IO06` (`pin 134`, `LMT_xOFF`) enables the `IC5202` hardware limiter (`1 = ON`, knee `> -1 dBFS`).
  - **Unity Calibration, `180°` Polarity & Minimal Indispensable Delay:** `--dsi-probe v2` measured `804` samples roundtrip (`18.231 ms` @ `256x3`), **`36` samples (`0.816 ms`)** net DAC+analog+ADC lag, **`180°` inverted polarity** (`-0.978` correlation), and `-0.697 dB` insertion loss. Calibrate unity gain at **`sendGain = 0.5f`** (`-6.02 dB`) and **`returnGain = 2.1672f`** (`2.0 * 1.0836`, `+6.70 dB` — superseding upstream `399e516`'s uncompensated `2.0f`), negate the return (`-retL`, `-retR`), and use signed correlation (do not mask sign with `std::fabs()` in `ExternalLoop::correlate()`). Keep minimal indispensable delay (`36`-sample net lag) without forced internal Mixer PDC delay rings.
  - **Analog Filter DAC (`/dev/dac_spi4.0`):** `IC6400 TI DAC7811IDGS` (`ECSPI5 CS0`, `SPI_MODE_1`, `<= 1.5 MHz`, `DAC_TIMER_OFF`) accepts 2-byte LE values clamped to **`[4 .. 3276]`** (`43.403 dB` max attenuation @ `440 Hz`). Canonical stock/`sp16-hal`/`livesp16 v0.0.1` control uses exponential LUT **`0x0085d450`** (flat `4` for `i <= 56`) + **`50 ms` IIR anti-click ramp** (`3 ms` tick, `alpha = 0.06f`, threshold `71.0f`) in `CodecMap` / `Imx6AnalogLoop`.

---

## 4. GPIO, Panel SPI, Backlight, MIDI, Network, Bootmenu `1.3.0` & `kexec_ram.ko`

- **`/dev/gpiodrv` Write-Only Shadowing (`H-05`):** Kernel `chardev_read()` calls `gpio_direction_input()`, causing **instant power loss** if output pin `93` (`POWER_OFF`) is read. Always open `/dev/gpiodrv` with `O_WRONLY | O_CLOEXEC`, never call `read()` on `{5, 93, 126, 133, 134}`, and maintain a RAM shadow table (passive inspection only via `/sys/kernel/debug/gpio`). Pin `159` (`GPIO5_IO31 XREADY2`) is owned exclusively by `subucom_spi` and returns `-EFAULT`.
- **Front Panel SPI (`/dev/subucom_spi0.1`) & Strip (`/dev/cdc_spi2.0`):**
  - `PanelLink` exchanges `128 B` frames every `3 ms` (`BPW=32`, `ENDIAN=1`, CRC-16/X-25 `0x8408`, `TX[119]=0xAA`). Clamp RGB LEDs `TX[1..96]` strictly to **`[0..74]`** (`0x4A`) and panel LED brightness `TX[110]` to **`[1..4]`** (`TX[110]` controls panel LEDs, never LCD backlight).
  - Read `POWER/STANDBY` exclusively from **`RX[5] bit 4`** (active-LOW, `>= 50 ms` / `17` frames debounce after idle); `RX[62] bit 0` is `UIHardMuteStatus` echo (`TX[102] & 1`), never Power (`H-02`).
  - **Standby, `Trap C` (`>= 12 ms`), `H-1`/`H-9` FAT32/eMMC & `bootmenu 1.3.0` (`rc = 76`):** Assert `TX[102]=1` (HardMute), slave-first ALSA drain/close (`RED-09`), `FBIOPAN_DISPLAY(0, 0)`, `sync()` + `umount2()` / **`FAT32 remount-ro` (`MS_REMOUNT | MS_RDONLY`)** to prevent `FAT-fs (sda1): fat_free_clusters` `EROFS` corruption (`AtomicWriter` `Mode::Fat` `.tmp -> fsync -> rename -> fsync(dir)` + `B.commit` journal handles `EROFS`/`EIO` gracefully per `H-1`, while internal eMMC `< 256 MB` free space enforces read-only protection per `H-9`). Under **`bootmenu 1.3.0`** (`BOOTMENU_STANDBY_READY`), `StandbyHandoff` verifies every write, writes/fsyncs the receipt file, and exits **`rc = 76`** so `launcher.sh` unmounts the USB stick non-lazily and invokes `bootmenu --standby`. Standalone shutdown asserts `TX[103]=1` + `TX[119]=0xAA` and holds SPI active for **`>= 12 ms`** (`Trap C`, `4 Hz` resend loop) before `WR_TIMER_ST=0` + `close()`.
  - **`/dev/cdc_spi2.0` (`IC7700 AD7147`, `CDC-SPI-32`):** Configure `{BPW=32, RX_BYTES=4, INTERVAL=3 ms}` between `WR_TIMER_STATUS=0` and `1`. **NEVER send `CDC_IOC_WR_RESET` (`0x40017006UL`)** — it triggers a **`2,000 ms` blocking kernel `msleep` stall** in `cdc_spi.c`.
- **Backlight Control & `0x40047000` Disambiguation (`INV-MS-BL` / `ERR-06`):**
  - **Lethal Trap:** Never open or write `/sys/class/backlight/backlight/*` (immediate Kernel `Oops` `do_DataAbort` in `backlight_store_brightness+0x44/0xcc`).
  - **Canonical Interface:** `/dev/backlight` (**`Major 156, Minor 0`**) `ioctl(0x40047000UL, &level)` (`_IOW('p', 0, int)`) with calibrated steps **`{0x13, 0x2c, 0x5b, 0x9e, 0xf8}`** (`IC7101 BD81A04EFV-M` on `PWM2_OUT`), with `/sys/class/backlight/pwm-backlight.1/brightness` (`max_brightness = 248`) permitted only as a guarded fallback on `ENOENT`.
  - **`0x40047000` Disambiguation:** `_IOW('p', 0, int)` (`0x40047000`) is shared numerically between `/dev/backlight` (`156:0`) and `/dev/din_midi` `DIN_MIDI_IOC_WD_SYS_RT_MES` (`155:0`, `_IOW('p', 0, __u32)`); enforce strict device-node / `fstat()` `major:minor` verification (`Imx6Display` vs `UnitMidi`).
- **Resistive Touchscreen (`DSX1128`):** No `/dev/input/ts0` or I2C touch exists (`ERR-01`). `M2 uCOM` samples `DSX1128` (`Q8057/Q8061/Q8062` `UNSPECIFIED_IN_QRT1001`) into `RX[0x2C..0x2F]`. `UnitTouch` (`Imx6Platform.cpp`) persists 6-float affine calibration (`"livesp16-touch-calibration 1"`) in `<config>/touch-calibration` via `TouchCalibrationFile.cpp`, falling back to factory `940/72/87/866` (`720 x 405 +40,+29`, `4`-sample `12 ms` debounce, `jumpMax = 48`).
- **DIN MIDI, USB-B (`USB MASS STORAGE MODE`) & Network (`LAN8720A-CP`, `ERR-05`):**
  - **DIN MIDI (`UART2` `R3/R5`, `IC3203 TLP2368`):** Open `hw:3,0` before `/dev/din_midi` (`-ESRCH` otherwise); never open `/dev/ttymxc1`. `UnitMidi` sends `0xF8..0xFF` via `0x40047000` (and RawMIDI `DinBudget` for `0xF2` SPP). Toggle `/proc/midi_through` only after TX drain.
  - **USB-B (`IC4100 S2R72V27`, `USB MASS STORAGE MODE`):** `UsbGadget` switches `g_midi2.ko` <-> `g_mass_storage2.ko` under explicit guard (`!hostConfigured()` via `/sys/class/udc/*/state != "configured"` and stopped transport; `PowerHost` standby inhibit; abandon wait on abort rather than `SIGKILL`), restoring `g_midi2` cleanly on exit.
  - **Ethernet, Status Telemetry (`OFF / DSP / CPU / BOTH`) & Sync:** `eth0` (`IC2602 LAN8720A-CP`) is `100Base-TX` RMII ONLY (`PHYAD=1`, IPv4-only, `IRQ 150` on `Core 0`). `ProDjLinkListener` runs passive-only on `Core 2` (`SCHED_OTHER`); isolate `bootmenu` `eth0:16` (`169.254.16.16/16`). **Ableton Link (`UDP 20808`) is `future_roadmap` (unimplemented; `MidiHost.h:21`, `SP16_HAL_ERR_UNSUPPORTED`).** Status-row telemetry exposes **`OFF / DSP / CPU / BOTH`** (`StatusRow` / `UTILITY > DISPLAY`) backed by non-RT `/tmp/livesp16/telemetry.json` (`H-6`, flushed off the audio/FAT32 hot path).
- **Zero-Flash, Watchdog (`INV-MS-WDG`), `tmpfs` & Volatile `kexec_ram.ko`:**
  - Never write `/dev/mtd*`, `/dev/ubi*`, `/dev/mmcblk0*`, or `/dev/subucom_spi0.0`; never open `/dev/watchdog` (`CONFIG_WATCHDOG_NOWAYOUT=y`, `60 s`). Enforce `BOOTMENU_UNIT == "sp16"`, protect `BOOTMENU_STICK` in `Imx6Storage::eject()`, and stage runtime binaries/logs in `128 MiB` `tmpfs` (stock `/tmp` is `10 MiB` `rwfs`).
  - **Volatile `kexec_ram.ko` Constraints:** Stock kernel sets `# CONFIG_KEXEC is not set`, `# CONFIG_MODULE_FORCE_LOAD is not set`, `CONFIG_MODVERSIONS=y`, `CONFIG_HOTPLUG_CPU=y`, `CONFIG_CACHE_L2X0=y`. Requires exact vermagic **`3.0.101-2790-gc248ed7 SMP preempt mod_unload modversions ARMv7`**, `BOOTMENU_UNIT=sp16`, `$LOG_RUN` FD redirection to **`/dev/console`**, stopping daemons, `sync` + `remount,ro`, `cpu_down(1..3)`, DMA quiesce, `PL310` `outer_flush_all()`/`outer_disable()`, and 1:1 MMU-off handoff.

---

## 5. Official `QRT1001` PCB Assembly Map (`14` PCBs, `QRT-ERR-10`) & `QRT1002` Deferrals

The canonical `QRT1001` (`pp. 4-10`) assembly names (`DWX3877` does not exist in `QRT1001`) and deferred `QRT1002` parts marked **`UNSPECIFIED_IN_QRT1001`** (`17` discrete semiconductor/passive parts + section `10.35` voltages) are:

| Assembly ID | Official Name (`QRT1001`) | Key Silicon & `UNSPECIFIED_IN_QRT1001` (`QRT1002`-Deferred) Parts |
| :--- | :--- | :--- |
| **`DWX3864`** | **`MAIN ASSY`** | `IC2000 MCIMX6Q5EYM10AD`, `2x K4B4G1646D-BCMA` DDR3, `MX30LF2G18AC-TI` NAND, `THGBMHG6C1LBAWL` eMMC, `IC800 MMPF0100F0AEP` PMIC, `IC3502 CY2302SXI-1`, `IC2602 LAN8720A-CP`, `IC4100 S2R72V27`, `IC3203 TLP2368`; **`UNSPECIFIED_IN_QRT1001`:** `IC3201` |
| **`DWX3865`** | **`IO ASSY`** | `IC5400 AK4458VN`, `IC6600`/`IC6000 AK4452`, `IC5203`/`IC6001 AK5386VT`, `IC6400 DAC7811IDGS`, `RY6200`/`RY5400 VSR1008`; **`UNSPECIFIED_IN_QRT1001`:** `IC5008`, `IC5009`, `IC5012`, `IC5016`, `IC6203`, `IC6402`, `IC6403`, `IC6404`, `Q5400`, `D5400` |
| **`DWX3866`** | **`MVR ASSY`** | `VR6800 DCS1134` Master Volume pot (`AD_MVR`) + `IC6601`/`IC6602 NJM4556AD` (`HP ASSY` section) |
| **`DWX3867`** | **`LCD ASSY`** | `IC7000 BU90R104` LVDS0, `IC7100 R1290K103A` bias, `IC7101 BD81A04EFV-M` backlight, `CWX4352` LCD, `DSX1128` touch, `S9321 DSX1080` encoder; **`UNSPECIFIED_IN_QRT1001`:** `IC6900` |
| **`DWX3868`** | **`USBA ASSY`** | Top-panel USB-A Host receptacle (`JA7600 DKB1118-A`); **`UNSPECIFIED_IN_QRT1001`:** `Q8043` (`IC502 TPS2557DRB` / USB power switch domain) |
| **`DWX3869`** | **`PADB ASSY`** | `M1 uCOM (IC8005)` (`SUB1 Rev.5187`), `M2 uCOM (IC8008)` (`SUB2 Rev.3671`), `IC8006 S-80927CNMC-G8X`, `16` FSR pads; **`UNSPECIFIED_IN_QRT1001`:** `IC8001`, `IC8002`, `Q8057`, `Q8061`, `Q8062` |
| **`DWX3870`..`3872`** | **`SEQ1` / `SEQ2` / `BAR ASSY`** | Step buttons `1..8`, `9..16`, transport (`REC`/`STOP`/`PLAY`), `BAR 1..4` |
| **`DWX3873`** | **`CDC ASSY`** | Capacitive Touch Strip `IC7700 AD7147ACPZ500RL7` (`ECSPI3`); **`UNSPECIFIED_IN_QRT1001`:** `IC7701` |
| **`DWX3874`..`3878`** | **`PARA` / `DSF` / `STBY` / `MODE ASSY`** | `Enc_P1..P6`, Prophet-6 front pots/buttons, `KEY_STBY` + `D9201`, Touch Strip mode buttons (`DWX3877` does not exist) |

---

## 6. `Ola 1.5` Production Hardening Matrix (`H-1` .. `H-10`, `v0.0.1`)

| ID | Hardening Area | Enforced Rule & Target Behavior |
| :--- | :--- | :--- |
| **`H-1`** | FAT32 Atomic Storage & `EROFS` | Use `.tmp -> fsync -> rename -> fsync(dir)` (`AtomicWriter` `Mode::Fat` + `B.commit` journal) and handle `EROFS`/`EIO` without hangs or corruption. |
| **`H-2`** | `imx6` Buffer Default | Factory default `audio.bufferSize` on `imx6` is **`128x3`** (hardware range `[32..2048]`) with live period readout. |
| **`H-3`** | Dev-Mode Precedence | `LIVESP16_DEV_MODE=0` environment variable overrides any stick JSON `devMode` flag in production. |
| **`H-4`** | CI Parity & Optimization Gates | Enforce `-O2/-O3` on `unit-armel` Release (`CMakeLists.txt` `H-4a` + `.github/workflows/ci.yml`), host `ASan/UBSan`, `armel-headless` NEON/`qemu-arm` suite, `<= 10%` benchmark regression gate, and MD5 summary. |
| **`H-5`** | Megasonda `D6` & DDR Bench | Use raw `SYS_sched_setscheduler` under `bootmenu` and `CLOCK_MONOTONIC_RAW` + compiler barriers for DDR bandwidth benchmarks. |
| **`H-6`** | `tmpfs` Telemetry | Write non-RT telemetry to `/tmp/livesp16/telemetry.json` (`1 Hz`, `OFF / DSP / CPU / BOTH` selector), flushing to stick only on clean exit. |
| **`H-7`** | `ForkJoin` Idle-Skip | Skip Core 3 `ForkJoin` wakeups when `maskB == 0` so idle CPU overhead stays minimal. |
| **`H-8`** | Documentation Consolidation | Keep `README.md`, `CHANGELOG.md`, `HARDWARE-INVARIANTS.md`, and `docs/atlas/*` synchronized `1:1` with codebase behavior. |
| **`H-9`** | eMMC `< 256 MB` Guard | Check free space on internal eMMC before offering writes; mount/treat as read-only when `< 256 MB` remains. |
| **`H-10`** | `0% JUCE` Repo Hygiene | Exclude `third_party/JUCE/` in `.gitignore` and keep `src/` `100%` JUCE-free (`19` C++20 modules). |
