# TORAIZ SP-16 Hardware Invariants (`livesp16`)

This reference summarizes the verified bare-metal constraints of the Pioneer DJ TORAIZ SP-16 (`NXP i.MX6Quad` `MCIMX6Q5EYM10AD`, `Linux 3.0.101`, `VFPv3-D32 + NEON`, `1 GiB DDR3`), reconciled against the **Official Service Manual `QRT1001` (`72` pages)**, **Megasonda `v4.0.0`** (`D1..D8`), **`--dsi-probe v2`**, and the `RED-01..08` clean-room gap analysis against stock `v1.60` documented in [`sp16-atlas`](https://github.com/labestiaroot/sp16-atlas) (see also [docs/ARCHITECTURE-VISION.md](ARCHITECTURE-VISION.md)).

---

## 1. Binary ABI, `musl` Traps & Kernel `3.0.101` Clock Notes

- **Strict `armel softfp` ABI (`<= GLIBC_2.13`):** All system ELF binaries and Vivante `-fb` libraries on the unit (`495/495` in `lib.sfs`) are `armel softfp` (`e_flags = 0x05000002`, dynamic linker `/lib/ld-linux.so.3`). Compiling GPU-linked binaries as `hardfp` breaks dynamic loading and corrupts `GLfloat` register passing.
- **Compiler Flags:** `arm-linux-gnueabi-g++` with `-std=c++20 -march=armv7-a -mtune=cortex-a9 -mfpu=neon -mfloat-abi=softfp -static-libstdc++ -static-libgcc`, verified by `toolchain/check-glibc.sh` (`<= GLIBC_2.13`) to avoid both the obsolete `GCC 4.6` `libstdc++` on target and `musl` ABI traps.
- **Vivante `-fb` Runtime Dispatch:** Never link `-lGAL`, `-lEGL`, or `-lGLESv2` directly at link time and never link `-lX11` / `-x11` variants. Load dynamically via `dlopen(..., RTLD_NOW | RTLD_GLOBAL)` in order `libGAL-fb.so -> libEGL-fb.so -> libGLESv2-fb.so` (`tools/gen-gl-dispatch.py`).
- **Standalone Static Tools & `musl` ABI Traps:** Non-GPU helper binaries (such as `sp16-guardian` or `sp16-megasonda`) must be statically linked with `musl` (not modern `glibc -static`, which triggers `FATAL: kernel too old` on Linux `3.0.101`). Any `musl` binary targeting `Linux 3.0.101` must guard against **4 verified `musl` traps**:
  1. `128 KiB` default `pthread` stack (`SIGSEGV rc=139` on TDM buffers — allocate DMA/PCM buffers in heap/`.bss` and set `pthread_attr_setstacksize >= 512 KiB - 1 MiB`).
  2. `time64` vs `time32` ALSA `ioctl` structs (`timespec` layout mismatch without a `time32` shim).
  3. `sched_setscheduler()` returning `ENOSYS` in `musl` (use direct `syscall(SYS_sched_setscheduler, ...)` if needed).
  4. `WAVE_FORMAT_EXTENSIBLE` WAV parsing quirks in `aplay` on stock target (`D3_AK4452_0_S24LE` drift).
- **Audio Master Clock & `clock_gettime()` No-vDSO Overhead (`Linux 3.0.101`):**
  - Master audio clock is driven by **`IC3502 CY2302SXI-1`** (`22.5792 MHz -> 45.1584 MHz`, gated by `GPIO7_IO12 CLK_CONT`, feeding `CLK1_P` pin `D7`; `ssi1/2/3_clk = 22,579,200 Hz`, locked to `44,100 Hz`).
  - **No ARM vDSO on `Linux 3.0.101`** (added in Linux `4.1`): calling `clock_gettime(CLOCK_MONOTONIC_RAW)` at start and end of every `64`-frame DSP block (`LoadMeter.cpp`) executes `~1,378 syscalls/s` on `core 1`. Decimate profiling in device Release builds.

---

## 2. Vivante `GC2000` VRAM Budget (`SZ_16M = 16 MiB`) & Teardown (`RED-02`)

- The vendor kernel restricts `galcore` contiguous DMA VRAM to **`16 MiB` (`SZ_16M`)** (`156 MHz`, IRQs `41/42/43`; `~12-13 MiB` usable).
- Allocating `1280 x 768 RGBA8` double buffers exhausts VRAM (`GL_OUT_OF_MEMORY`).
- **Mandatory Layout:** Use `800 x 480 RGB565` swapchain on `/dev/fb0` (`DISP3 BG`, `FB_MULTI_BUFFER=2` with `FBIO_WAITFORVSYNC` + `FBIOPAN_DISPLAY`) and `RGB565` / `GL_ALPHA` textures pre-allocated once in `GlDisplay::init()` / `GlesRenderer` (`<= 9.64 MiB`, `0` per-frame GPU allocations). Note that kernel also exposes `/dev/fb1` (`DISP3 FG`, `240 x 320`), unused by stock runtime and `freesp16`.
- **Mandatory `FBIOPAN_DISPLAY(0, 0)` Teardown (`RED-02` / `ADR-017`):** Exiting after an odd page flip leaves `yoffset = 480`, rendering `bootmenu`, `Xfbdev :0`, or `EP085_Main_R` black/shifted. Implement RAII teardown (`~GlesRenderer()` + `SIGTERM`/`SIGINT` handlers): `eglMakeCurrent(EGL_NO_CONTEXT)` -> `eglTerminate()`, `memset(0)` on `/dev/fb0`, **`FBIOPAN_DISPLAY(0, 0)`**, and `FBIO_WAITFORVSYNC`.
- **JUCE Bare-Metal Rules (`src/platform/imx6/`):** Never call `Component::addToDesktop()`, `LookAndFeel::setDefaultLookAndFeel()`, OS popup menus/alerts, or global `setContinuousRepainting(true)`.

---

## 3. Triple-SSI ALSA Audio, `AK5386VT`, `imx-ssi.c:384` & Prophet-6 (`RED-01`, `RED-03`, `RED-08`)

| Device | Kernel / `QRT1001` Silicon | Role | Format & Critical Rules |
| :--- | :--- | :--- | :--- |
| `hw:ak4458audio,0` (`SSI1` / `AUD4`) | `IC5400 AK4458VN` (`I2C0 0-0010`) + `RY5400`/`Q5400`/`D5400` | Playback-only 8-out DAC | **`16ch TDM256 S16_LE @ 44,100 Hz`** (`BCLK = 11.2896 MHz`); valid audio lives on **even slots only**: `MAIN = 12/14`, `OUT 3-4 = 8/10`, `OUT 5-6 = 4/6`, `OUT 7-8 = 0/2`. Heap-allocate TDM buffers (`alignas(32)`), never on stack. |
| `hw:ak4452audio,0` (`SSI2` / `AUD5`) | `IC6600 AK4452AN/VN` (`I2C0 0-0012`) + **`IC5203 AK5386VT`** (`AUD5_RXD`, `+16 dBu`, `33 kOhm`) + `NJM4556AD` | Master clock, `PHONES` & `LINE IN` | **Open first.** `S24_LE` with mandatory `-6.02 dB` (`0.5f`) headphone scaling (rejects `S32_LE`). **`RED-03`:** `freesp16` fails to open `pcmC1D0c` capture (`IC5203 AK5386VT`); `livesp16` must open `SND_PCM_STREAM_CAPTURE` (`S24_LE`) in the same `AlsaOutput` process to enable `Thru`, `SamplingStage`, and `Audio Input BPM`. *(Kernel source errata `ERR-02` misnames `AK5386VT` as `AK5358`.)* |
| `hw:ak4452audio,1` (`SSI3` / `AUD6`) | `IC6000 AK4452VN` (`I2C0 0-0013`) + **`IC6001 AK5386VT`** (`AUD6_RXD`) | Prophet-6 analog filter send/return | Slave (`CBS_CFS`) of `SSI2`. **Never use `snd_pcm_link()` and never split TX/RX across separate processes** — triggers kernel clock/trigger deadlock at **`imx-ssi.c:384`** (`imx-ssi.c:371-392` + `imx-ak4452.c:58-84`). Open playback+capture in a single process with `O_NONBLOCK`; recover drift/XRUN via `snd_pcm_forward()` + short crossfade (`~2 ms`) without interrupting main PA output. |

- **Prophet-6 Physical Characterization (`--dsi-probe v2` & `RED-01`):**
  - **Dual Relay Switching (`RY6200` + `RY5400` `VSR1008`):** `GPIO5_IO05` (pin `133`, `SEL_xDSF/THRU`) switches both `RY6200` (filter input: Master tap `IC5403` vs Send DAC `IC6000`) and `RY5400` (Master output: dry `IC5404` vs filter return; `0 = FILTER`, `1 = THRU`, `-61.605 dB` isolation). `GPIO5_IO06` (pin `134`, `LMT_xOFF`) enables the hardware limiter (`1 = ON`).
  - **Mandatory `180°` Polarity Inversion & `36`-Sample (`0.816 ms`) Lag:** `--dsi-probe v2` measured `804` samples roundtrip (`18.231 ms`), **`36` samples (`0.816 ms`)** net DAC+analog+ADC latency, and **`180°` inverted polarity** (`-0.978` correlation). `AnalogFilterSlot` must negate the return (`-retL_`, `-retR_`) on `imx6` (do not mask sign with `std::fabs()` in `ExternalProcessor::correlate`) and apply parallel delay compensation (`1` period + `64` + `36` samples) in `Mixer` for `TrackPreFx`/`TrackPostFx` routes.
  - **Analog Filter DAC (`/dev/dac_spi4.0`):** `IC6400 TI DAC7811IDGS` (`ECSPI5 CS0`, `1.5 MHz`) receives 2-byte little-endian values clamped strictly to **`[4 .. 3276]`** (`43.403 dB` max attenuation @ `440 Hz`). Stock `EP085` uses exponential LUT **`0x0085d450`** + **`50 ms` IIR anti-click ramp** (`3 ms` tick, `alpha = 0.06f`, threshold `71.0f`) rather than unsmoothed cubic steps.
- **VFPv3 Denormal & Default NaN Protection (`FPSCR.DN` / `RED-08`):** Stock hardware operates with **`FPSCR = 0x63000010`** — both **bit `24` (`FZ` Flush-to-Zero)** and **bit `25` (`DN` Default NaN)**. `Realtime.cpp` currently sets only `FZ`; wrap audio callbacks and DSP blocks with `FPSCR |= (1u << 24) | (1u << 25)` to prevent `>120`-cycle kernel traps on subnormals and NaN propagation in IIR/FDN filters.

---

## 4. GPIO, Front Panel SPI, Power, Backlight & Ethernet (`RED-07`)

- **`/dev/gpiodrv` Write-Only Shadowing (`H-05`):** Kernel `chardev_read()` forces `gpio_direction_input()`, which causes **instant power loss** if output pin `93` (`POWER_OFF`) is read, or codec reset on pin `126`.
  - Always open `/dev/gpiodrv` by path with `O_WRONLY | O_CLOEXEC`.
  - Never call `read()` on output pins `{5, 93, 126, 133, 134}`; maintain a RAM shadow table instead.
- **Front Panel SPI (`/dev/subucom_spi0.1` via `M2 uCOM IC8008` `ECSPI1 CS1`):** Fixed `128 B` frames every `3 ms`, CRC-16/X-25 (`0x8408`), `TX[119] = 0xAA`. Clamp RGB LED values strictly to **`[0 .. 74]`** and panel brightness `TX[110]` to **`[1 .. 4]`**.
- **Power Button & Clean Shutdown:** Read power state exclusively from **`RX[5] bit 4`** (active-LOW, `>= 50 ms` debounce). On shutdown: assert `TX[102] = 1` (hard mute), reset display `yoffset = 0`, `sync()` / unmount stick data, send `TX[103] = 1` + `TX[119] = 0xAA`, wait **`>= 8 ms`** (`10 ms` in production) for SPI flush, then set `WR_TIMER_ST = 0` before `close()`.
- **Backlight Oops Guard (`RED-07` / `ERR-06` / `INV-MS-BL`):** Never open or write `/sys/class/backlight/backlight/brightness` (triggers a fatal Kernel `Oops` `do_DataAbort` in `backlight_store_brightness+0x44/0xcc`). Use **`/dev/backlight` `ioctl(0x40047000)`** with calibrated levels `{0x13, 0x2c, 0x5b, 0x9e, 0xf8}` (`IC7101 BD81A04EFV-M` on `pwm-backlight.1`, `PWM2_OUT`) for LCD brightness and `TX[110]` for panel LEDs.
- **Resistive 4-Wire Touchscreen (`DSX1128`, No `evdev`):** There is no `/dev/input/ts0`. Resistive 4-wire `DSX1128` (`Q8057`/`Q8061`/`Q8062` on `DWX3869`) is sampled by `M2 uCOM (IC8008)` and arrives over `ECSPI1 CS1` (`/dev/subucom_spi0.1`) in `RX[0x2C..0x2F]`. Stock calibration (`940/72/87/866`, `720 x 405 +40,+29`, `4`-sample `12 ms` debounce) is persisted in `/root/data/*touchcalibration`.
- **Fast Ethernet PHY (`IC2602 LAN8720A-CP`, `ERR-05`):** `eth0` (`FEC0`, `IRQ 150`) uses an SMSC/Microchip **`LAN8720A-CP` `100Base-TX` RMII** PHY (`PHYAD=1`, `GPIO2_IO13 ENET_ETHER_INT`, `GPIO2_IO14 ENET_xRST`) — **not Gigabit**. Pro DJ Link uses IPv4 `AutoIP` (`169.254.x.x`) + UDP `50000-50002` in a non-RT thread.
- **Zero-Flash & Watchdog (`INV-MS-WDG`):** Never touch `/dev/mtd*`, `/dev/ubi*`, `/dev/mmcblk0*`, or `/dev/subucom_spi0.0`. Never open `/dev/watchdog` (`CONFIG_WATCHDOG_NOWAYOUT=y`).

---

## 5. Official `QRT1001` PCB Assembly Map (`14` PCBs `DWX3864..DWX3878`, `QRT-ERR-10`)

Earlier hardware overlays contained shifted board names for `DWX3866..DWX3878` (`QRT-ERR-10`). The canonical `QRT1001` (`pp. 4-10`) assembly names are:

| Assembly ID | Official Name (`QRT1001`) | Functional Domain |
| :--- | :--- | :--- |
| **`DWX3864`** | **`MAIN ASSY`** | `IC2000 MCIMX6Q5EYM10AD`, `2x K4B4G1646D-BCMA` DDR3, `MX30LF2G18AC-TI` NAND, `THGBMHG6C1LBAWL` eMMC, `IC800 MMPF0100F0AEP` PMIC, `IC3502 CY2302SXI-1`, `IC2602 LAN8720A-CP`, `IC4100 S2R72V27` USB-B, `IC3203 TLP2368` DIN MIDI (`UART2` `R3/R5`) |
| **`DWX3865`** | **`IO ASSY`** | `IC5400 AK4458VN`, `IC6600`/`IC6000 AK4452`, `IC5203`/`IC6001 AK5386VT`, `IC6400 DAC7811IDGS`, `RY6200`/`RY5400 VSR1008` relays, Prophet-6 filter, rear 1/4-in jacks |
| **`DWX3866`** | **`MVR ASSY`** | Master Output Volume rotary potentiometer (`VR6800 DCS1134`) + `AD_MVR` sense |
| **`DWX3867`** | **`LCD ASSY`** | `IC7000 BU90R104` LVDS, `IC7100 R1290K103A` LCD bias, `IC7101 BD81A04EFV-M` backlight, `CWX4352` TFT-LCD, `DSX1128` 4-wire touch, `S9321 DSX1080` rotary selector |
| **`DWX3868`** | **`USBA ASSY`** | Top-panel USB-A Host receptacle (`JA7600 DKB1118-A`) |
| **`DWX3869`** | **`PADB ASSY`** | `M1 uCOM (IC8005)` (`SUB1 Rev.5187`), `M2 uCOM (IC8008)` (`SUB2 Rev.3671`), 16 FSR pads, `DSX1128` touch shunt transistors (`Q8057`/`Q8061`/`Q8062`) |
| **`DWX3870`** | **`SEQ1 ASSY`** | Left step-sequencer & performance sub-board (`STEP 1..8`, `TRACK`, `MUTE`, `SLICE`, `SCALE`) |
| **`DWX3871`** | **`SEQ2 ASSY`** | Right step-sequencer & transport sub-board (`STEP 9..16`, `SHIFT`, `REC`, `STOP`, `PLAY`, `SCENE`, `PATTERN`) |
| **`DWX3872`** | **`BAR ASSY`** | 4-step Bar Selector / Bar Location buttons and LEDs |
| **`DWX3873`** | **`CDC ASSY`** | Capacitive Touch Strip board hosting `IC7700 AD7147ACPZ500RL7` (`ECSPI3`) |
| **`DWX3874`** | **`PARA ASSY`** | 6-encoder parameter strip (`Enc_P1..P6`) & transport/bar LEDs |
| **`DWX3875`** | **`DSF ASSY`** | Dave Smith Analog Filter front-panel controls (`DRIVE`, `LOW PASS CUTOFF`, `RESONANCE`, `HIGH PASS CUTOFF`, `OVER`, `ACTIVE`) |
| **`DWX3876`** | **`STBY ASSY`** | `USB STOP / WAKE UP` switch (`KEY_STBY`) and `D9201` status/fault LED |
| **`DWX3878`** | **`MODE ASSY`** | Touch Strip mode-select LED/button board (`PITCH`, `REPEAT`, `USER1`, `USER2`, `HOLD`) *(Note: `DWX3877` does not exist in `QRT1001`)* |
