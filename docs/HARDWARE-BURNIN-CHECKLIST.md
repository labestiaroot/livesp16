---
id: livesp16-hardware-burnin-checklist
title: "LiveSP16 — 30-Minute Bare-Metal Hardware Burn-In & Pre-Flight Checklist"
version: "0.1.0"
app_id: "org.livesp16.app"
target_hardware: "Pioneer DJ TORAIZ SP-16 (NXP i.MX6Q, Linux 3.0.101, armel softfp <= GLIBC_2.13)"
status: active
date: "2026-11-28"
clean_room_policy: "INV-FW-03"
---

# LiveSP16 — 30-Minute Hardware Burn-In & Pre-Flight Checklist

> **Target Silicon:** Pioneer DJ TORAIZ SP-16 (`NXP i.MX6Quad` `MCIMX6Q5EYM10AD` 4× Cortex-A9 @ `996 MHz`, `1 GiB` DDR3, `800×480 RGB565` Vivante `GC2000` `-fb` `SZ_16M`, Triple-SSI ALSA `AK4458VN` + `AK4452` + `AK5386VT` + Prophet-6 DSF, `armel softfp <= GLIBC_2.13`).  
> **Prerequisites:** Completed FAT32 USB stick prepared per [`USB-INSTALL-GUIDE.md`](./USB-INSTALL-GUIDE.md). Monitor speakers on `MAIN OUT (1/2)`, headphones on `PHONES`, optional audio source on `LINE IN`, and optional `100Base-TX` Ethernet link for Pro DJ Link / Ableton Link.  
> **Companion References:** [`docs/HARDWARE-INVARIANTS.md`](./HARDWARE-INVARIANTS.md) · [`docs/atlas/04-hal-storage-network-and-formats.md`](./atlas/04-hal-storage-network-and-formats.md) · [`docs/02-verification/MEGASONDA-V5-MULTIRACK-HIL-RUNBOOK.md`](./02-verification/MEGASONDA-V5-MULTIRACK-HIL-RUNBOOK.md).

---

## Timeline Overview (`30` Minutes Total)

| Phase | Window | Focus | Hard Gate |
| :---: | :---: | :--- | :--- |
| **Phase 0** | `00:00 – 05:00` | Pre-Boot Binary & ABI Verification (Host PC) | `<= GLIBC_2.13`, `softfp`, `0` forbidden `DT_NEEDED` |
| **Phase 1** | `05:00 – 08:00` | First Boot & Hardware Safety Invariants Audit | `H-05`, `INV-MS-BL`, `INV-MS-WDG`, `DSI-DEADLOCK`, `0` eMMC writes |
| **Phase 2** | `08:00 – 17:00` | `utility.status` (`SystemStatusScreen`) 3-Tab Live Validation | `0` XRUNs, `LoadMeter < 80%`, `PING LOOP` `RED-01`, `CRC 0 / DROP 0`, LED `0..74` |
| **Phase 3** | `17:00 – 28:00` | Stage Stress Scenarios (`Rack64`, Plugins, `Scatter`, `LiveLooper`) | `0` XRUNs, `KickSub` guard, Tier-C / `80%` block, `DDR RSS <= 720 MiB` |
| **Phase 4** | `28:00 – 30:00` | Clean Power-Button Shutdown (`TX[0x66/0x67]`) & Resume | Instant HardMute, `fb0(0,0)`, Standby ACK, clean power-off |

---

## Phase 0 — Pre-Boot Binary & ABI Verification (`00:00 – 05:00`, Host PC)

Run these checks on your build/host workstation **before** inserting the USB stick into the SP-16. Never boot an unverified ARM binary on bare-metal hardware.

- [ ] **0.1 Checksum Integrity:** Verify the downloaded `armel-binary` / `packages` artifact against `livesp16-0.1.0.sha256`:
  ```sh
  shasum -a 256 -c livesp16-0.1.0.sha256
  ```
- [ ] **0.2 ELF Architecture & Dynamic Interpreter (`file`):** Confirm 32-bit little-endian ARM EABI5 `softfp` using `/lib/ld-linux.so.3`:
  ```sh
  file out/armel/livesp16
  # Expected: ELF 32-bit LSB executable, ARM, EABI5 version 1 (SYSV), dynamically linked,
  #           interpreter /lib/ld-linux.so.3, ...
  ```
- [ ] **0.3 Forbidden `DT_NEEDED` Scan (`readelf -d`):** Verify **zero** direct links to Vivante GL, X11, or target `libstdc++`/`libgcc_s` (`Vivante -fb` is loaded via `dlopen` in `libGAL-fb -> libEGL-fb -> libGLESv2-fb` order):
  ```sh
  arm-linux-gnueabi-readelf -d out/armel/livesp16
  # MUST return 0 matches (exit 1 from grep):
  arm-linux-gnueabi-readelf -d out/armel/livesp16 | grep -E 'NEEDED.*(EGL|GLES|GAL|X11|libstdc\+\+|libgcc_s)'
  ```
- [ ] **0.4 `BLD-03` GLIBC `<= 2.13` & `softfp` Gate (`toolchain/check-glibc.sh`):** Must exit **`0`**:
  ```sh
  sh projects/livesp16/toolchain/check-glibc.sh out/armel/livesp16
  ```
  Confirm all 5 checks pass:
  - `glibc symbol versions: ok (<= 2.13)` (zero `GLIBC_2.14+` symbols).
  - `0` dynamic `GLIBCXX_*` / `CXXABI_*` symbols and `0` `libstdc++.so` / `libgcc_s.so` `DT_NEEDED`.
  - `interpreter: /lib/ld-linux.so.3`.
  - `0` `armhf` flags (`EF_ARM_ABI_FLOAT_HARD 0x400`, `Tag_ABI_VFP_args: VFP registers`).
  - `0` VFPv4 FMA instructions (`vfma`/`vfms`/`vfnma`/`vfnms`, unsupported on Cortex-A9 VFPv3-D32).
- [ ] **0.5 Optional LV2 / CLAP Shared Plugin Gate:** For every third-party `.so` / `.clap` binary copied to the USB stick, verify headless `armel` ABI compliance (zero `libjack`, `libasound`, `libX11`, `libxcb`, `libgtk`, `libQt`, `libtk`):
  ```sh
  sh projects/livesp16/toolchain/check-glibc.sh --allow-shared-plugin <path/to/plugin.so>
  ```
- [ ] **0.6 Embedded `bootmenu` ELF Note (`.note.appinfo`):** Confirm `AINF` metadata is present so `bootmenu` renders the app title, version, and `128×128` icon:
  ```sh
  arm-linux-gnueabi-readelf -n out/armel/livesp16 | grep -A 3 'APPINFO'
  # Expected: Owner "APPINFO", Type 0x00000001, reverse-DNS ID "org.livesp16.app"
  ```

---

## Phase 1 — First Boot & Hardware Safety Invariants Audit (`05:00 – 08:00`)

Power on the SP-16 with `MAIN` and `PHONES` levels turned down to ~25%. Insert the prepared FAT32 USB stick into the top-panel `USB-A` port (`JA7600`) and select **`Live Sixteen`** (`LIVE USB`) in `bootmenu`.

- [ ] **1.1 Clean Cold Launch & Zero Visual Artifacts:** `HOME` renders at full `800×480` on `/dev/fb0` (`gl-fb`, `SZ_16M` VRAM `<= 9.64 MiB`) with zero flicker, zero vertical shift, and no tearing.
- [ ] **1.2 `H-05` (`/dev/gpiodrv` Write-Only Shadow Guard):** Unit remains stably powered when toggling Prophet-6 `ACTIVE` (`GPIO133 SEL_xDSF/THRU`) and Hardware Limiter (`GPIO134 LMT_xOFF/ON`). Zero kernel `read()` calls occur on protected output pins `{5, 93, 126, 133, 134}` (pin `93` read would immediately cut unit power).
- [ ] **1.3 `INV-MS-BL` (`RED-07` Backlight Oops Guard):** Navigate to **`UTILITY` -> `MACHINE SETTING` -> `LCD BRIGHTNESS`** and step through levels **`1` to `5`** (hardware table `{0x13, 0x2c, 0x5b, 0x9e, 0xf8}` via `/dev/backlight` `ioctl 0x40047000` on `IC7101 BD81A04EFV-M` + panel LED brightness `TX[110]` `1..4`). Confirm smooth brightness transitions and **zero Kernel Oops** (no writes to `/sys/class/backlight/backlight/*`).
- [ ] **1.4 `INV-MS-WDG` (No Hardware Watchdog Open):** Confirm unit runs past 60 s with zero spontaneous watchdog resets (`/dev/watchdog` has `CONFIG_WATCHDOG_NOWAYOUT=y` and is never opened; if launched via `livesp16-launch.sh`, `sp16-guardian.sh` supervises by PID in userspace `SCHED_OTHER` at `renice 10`).
- [ ] **1.5 `DSI-DEADLOCK` (`RED-03` / `RED-09` Unlinked Triple-SSI Audio):** Verify simultaneous playback on `MAIN OUT` (`SSI1` `hw:ak4458audio,0` `16ch S16_LE TDM256` even slots `12/14`), `PHONES` (`SSI2` `hw:ak4452audio,0` `2ch S24_LE -6 dB`), `LINE IN` capture (`IC5203 AK5386VT`), and Prophet-6 DSF send/return (`SSI3` `hw:ak4452audio,1`) with **zero kernel freeze** (`imx-ssi.c:384` avoided by opening `SSI2` master first, `SSI3` unlinked in one process, zero `snd_pcm_link()`).
- [ ] **1.6 `SPI-LED-CLAMP` (`0..74`):** Observe front-panel pad, step, and mode LEDs; verify crisp balanced brightness with zero overdrive or flicker (all RGB channels clamped `0..74` on `/dev/subucom_spi0.1`).
- [ ] **1.7 Zero-Flash / Internal Storage Protection:** Confirm projects and preferences save strictly to `<USB>/livesp16-data/` (`/root/data` bind mount). On a development SSH image (`ssh root@${SP16_IP}`), optionally confirm `/mnt/emmc` is untouched:
  ```sh
  touch /tmp/burnin_before
  # ... perform project save & SP-16 .prj import from INTERNAL ...
  find /mnt/emmc -newer /tmp/burnin_before   # MUST print nothing
  ```

---

## Phase 2 — `utility.status` (`SystemStatusScreen`) 3-Tab Live Validation (`08:00 – 17:00`)

Open **`UTILITY` -> `SYSTEM STATUS`** (`utility.status`). Switch sub-views using hardware **`BAR 1`**, **`BAR 2`**, **`BAR 3`**, tapping the top segmented tabs, or turning the rotary **`Selector`** (use **`SHIFT + Selector`** to leave Tab 3).

### Tab 1 — `1: SYSTEM & AUDIO` (`BAR 1`)

- [ ] **2.1.1 Compute & Memory Card (`COMPUTE & MEMORY`):**
  - Badge reads **`LINUX SYSFS`**.
  - **`OS CPU USAGE`:** Shows live `% @ 996 MHz` (`performance` governor, 4 cores online).
  - **`DSP LOADMETER`:** Must stay **`< 80.0%`** (turns amber warning at `>= 80.0%`); observe `avg / p95 / max` Cortex-A9 cycle figures (1 GHz = 1 ns/cycle; `p95` well below block budget).
  - **`DSP OVERRUNS`:** Must remain **`0`** (green) while `blocks` increments continuously.
  - **`DDR RSS / PEAK`:** Stable and well below the **`720 MB`** ceiling; watch for 60 seconds and confirm `RSS` does **not** climb monotonically.
  - **`THERMAL / RAM`:** SoC `anatoptz` temperature **`< 75.0 °C`** nominal (amber warn `>= 75 °C`, red abort `>= 85 °C`), free DDR3 reported cleanly out of `~993 MB`.
- [ ] **2.1.2 Audio & AFS Loop Card (`AUDIO & AFS LOOP`):**
  - Badge reads **`SCHED_FIFO`** (green).
  - **`DEVICE / SR / PERIOD`:** Displays ALSA direct device at **`44.1 kHz / 256 frm`** (or configured period).
  - **`AUDIO XRUNS`:** Strictly **`0`** (green) while `periods` climbs.
  - **`AFS LOOP`:** Enable Prophet-6 External filter (`mixer.afs` -> `External` + `ACTIVE` on); confirm **`LIVE`** (green) with **`drops 0`** and live **`SEND / RETURN PEAK`** readings in dB.
  - **`PING LOOP` (`RED-01` `180°` External Loopback Check):**
    1. Tap the **`PING LOOP`** button on Tab 1 (or in `mixer.afs`).
    2. Confirm **`POLARITY / LATENCY`** resolves to a positive sample count (e.g. `~36` net analog/codec samples + ALSA loop frames) with **`INV ON`** / **`OK 0`** (confirming `ExternalProcessor::invertReturn = true` negates the raw `-0.978` inverted Prophet-6 hardware return to `> +0.95` positive correlation).
    3. Verify it does **not** report **`FAILED`** or uncorrected **`INV -180`**.
    4. Listen on `MAIN OUT` while toggling `TrackPreFx`/`TrackPostFx` routing: confirm Mixer Parallel Delay Compensation (PDC) eliminates comb filtering and `256`-sample switch dip produces zero clicks.
- [ ] **2.1.3 Plugins & NestedRack64 Card (`PLUGINS & NESTEDRACK64`):**
  - **`UNIFIED CATALOGUE`:** Lists built-in `Tier-S` engines + `42` precomputed `ZynCatalog` entries (plus any installed `.clap` bundles).
  - **`RACK64 VOICES`:** Reads **`0 / 48`** when stopped (Idle-Sleep verified).
- [ ] **2.1.4 Network & Sync Card (`NETWORK & SYNC (LS_L_250_1)`):**
  - Connect a `100Base-TX` Ethernet cable (`IC2602 LAN8720A-CP`) to a CDJ/DJM/Link switch or Ableton Link host.
  - Badge transitions to **`ETH UP`** (green), **`INTERFACE / IP`** displays `eth0` with IPv4 (`169.254.x.x [AutoIP]` or `${SP16_IP}` — IPv4-only, zero IPv6), and **`MAC ADDRESS (RO)`** is populated.
  - **`PRO DJ LINK` (`UDP 50000–50002`):** Detects active peer(s) and master BPM; verify **`SYNC_GUARD`** clamps BPM `[40..220]` and ignores sudden `> ±15%` jumps. Pull Ethernet cable briefly: confirm clock holds internal tempo with **zero phase jump** and **zero XRUNs**.
  - **`ABLETON LINK` (`UDP 20808`):** Enable in `utility.proDjLink` if testing Link; confirm **`ACTIVE (N peer)`** via IPv4 multicast (`224.76.78.75:20808`).
  - **`PLATFORM TARGET`:** Displays **`IMX6 HARDWARE`**.

### Tab 2 — `2: PAD, TOUCH & HAL` (`BAR 2`)

- [ ] **2.2.1 16 Pads Raw ADC (`16 PADS RAW ADC`, `GGF1685 VALID: 48..504`):**
  - Verify all 16 cells (`P13..P16` top row, `P1..P4` bottom row) rest near `0` with no ghost triggers.
  - Strike every pad (`P1` through `P16`) with light, medium, and firm velocity:
    - Light-to-medium presses register green inside the **`48..504`** `GGF1685` calibration window.
    - Firm strikes scale smoothly above `504` toward `1023` with responsive bar fill and drop immediately back to `0` on release.
- [ ] **2.2.2 Resistive Touch (`RX[0x2C..0x2F]`) & Calibration (`utility.touchCalibration`):**
  - Touch all 4 screen corners and center: **`LCD TOUCH RAW`** transitions cleanly between **`DOWN`** and **`UP`** with stable `X` / `Y` integers (4-frame `12 ms` anti-bounce, `M2 uCOM IC8008` over `/dev/subucom_spi0.1`; no `/dev/input/ts0`).
  - If cursor offset is noticeable, open **`UTILITY` -> `TOUCH CALIBRATION`** (`utility.touchCalibration`), complete the 4-corner wizard, verify calibration persists to USB (`TCH-03`), and confirm collapsed/accidental corners are safely rejected (`ERR_INVALID_CALIBRATION`, fallback `940/72/87/866`).
- [ ] **2.2.3 Pots & Capacitive Touch Strip:**
  - Sweep **`MASTER`**, **`AFS DRIVE`**, and **`AFS HPF`** pots end-to-end: confirm smooth `0.00 (0%)` to `1.00 (100%)` readouts (`DAC7811` HPF CV internally clamped `[4..3276]` with `50 ms` IIR slew, zero zipper noise).
  - Slide finger along **`TOUCH STRIP`** (`IC7700 AD7147` over `/dev/cdc_spi2.0`): confirm **`CONTACT`** tracks `0.00..1.00` smoothly and returns to **`IDLE`** on lift.
- [ ] **2.2.4 HAL Shadow (`H-05 RO`) & SPI Bus Health (`HAL SHADOW (H-05 RO) & SPI`):**
  - Badge reads **`SPI RUNNING`** (green).
  - **`GPIO134 (LMT)`** and **`GPIO133 (SEL)`** explicitly display **`[RAM SHADOW RO]`** (`OFF (0)` / `ON (1)` and `FILTER (0)` / `THRU (1)`).
  - **`PANEL RX FRAMES`** increments continuously (~`333` frames/sec at `3 ms` frame period).
  - **`SPI CRC / DROPPED`** reads **`CRC 0  |  DROP 0`** (green).
  - **`SAFETY GUARD`** reads **`H-05 NO GPIO READ()`**.

### Tab 3 — `3: LED & ENCODER` (`BAR 3`)

- [ ] **2.3.1 Encoders (`P1..P6` + `SELECTOR`):**
  - Turn encoders **`P1`**, **`P2`**, **`P3`**, **`P4`**, **`P5`**, **`P6`**, and **`SEL`** slowly clockwise (`+1` per detent) and counter-clockwise (`-1` per detent), then spin rapidly to verify clean accumulation in `TOT`.
  - Verify **`LAST BUTTON / NOTE / CONTROL`** logs control name, event kind/value, and `source = panel` with incrementing `TOTAL`.
  - Tap **`RESET COUNTS`** and confirm all encoder counters and last-input telemetry reset cleanly to `0`.
- [ ] **2.3.2 Safe `LED SWEEP (0..74)`:**
  - Tap **`LED SWEEP (0..74)`** (or push **`Selector`**).
  - Observe all 16 pads and 16 step buttons step sequentially (`80 ms`/step) through **Red -> Green -> Blue -> White**, strictly bounded to **`0..74`** via `LampBus`.
  - Confirm zero dead LEDs, zero stuck channels, and zero colour channel inversions.
  - Tap **`STOP LED SWEEP`** (and also verify that exiting `utility.status` while sweep is active cleanly restores normal lamps via `~SystemStatusView()`).

---

## Phase 3 — Stage Stress Scenarios (`17:00 – 28:00`)

Keep an eye on **`utility.status` Tab 1** between each scenario to verify **`AUDIO XRUNS = 0`**, **`DSP OVERRUNS = 0`**, **`DSP LOADMETER < 80%`**, and flat **`DDR RSS`**.

### 3.1 `NestedRack64` 48-Voice Polyphony + `KickSub` Steal Guard + Idle-Sleep (`WF-11`)

- [ ] Assign Track 1 to Track Machine **`#0` (`NestedRack`)** and open **`L2 RACK`** (`track.nestedRack`).
- [ ] Verify 5-axis L1/L2 disambiguation: switch Banks **`A..D`** via **`SHIFT + BAR 1..4`** (`A=Amber`, `B=Cyan`, `C=Magenta`, `D=Emerald`) and confirm breadcrumb + perimeter frame + pad badge update immediately.
- [ ] Populate Bank A Cell 1 with a `CellDrumSynth` **`Kick808`/`Kick909`** (`VoicePriority::KickSub`) on a 4-on-the-floor pattern, and populate 12+ other cells across Banks `A..D` with long-decay `Hat`/`Snare`/`FmPerc` (`Perc`/`CymbalTail`) polyrhythmic lanes (`clockScale` varied) plus choke groups.
- [ ] Press **`PLAY`** and drive polyphony up to **`48 / 48`** voices (verified on `utility.status` Tab 1 `RACK64 VOICES` + `CELL ACTIVITY (16x4)` strip):
  - **Pass Criteria:**
    - `KickSub` hits remain punchy and **never drop or get stolen** by cymbals/percussion.
    - Choke groups cut tails smoothly (`88`-sample / `2 ms` fade, zero clicks).
    - `AUDIO XRUNS = 0`, `DSP LOADMETER < 80%`.
- [ ] Press **`STOP`**: verify `RACK64 VOICES` decays cleanly to **`0 / 48`** (**Idle-Sleep** activates at `<= -90 dBFS`, dropping DSP load to baseline).
- [ ] Tap the **`>= 44 lpx` 1-Tap Panic Exit** button on `NestedRackScreen`: confirm instant return to `HOME` in `< 1` frame.

### 3.2 Unified Plugin Host (`Tier-S` + `LV2` + `CLAP`) & `DspBudgetGovernor` Tier-C Block (`WF-14`, `INV-LTG-09`)

- [ ] **Tier-S Native Engines:** Load **`Acid303`** on Track 2, **`MacroOsc`** on Track 3, **`DrumSynth808909`** on Track 4, and **`AirwindowsCoreFx`** (`GalacticVerb` / `ConsoleTape`) on `MASTER/SEND FX`. Turn all 6 encoders (`P1..P6`) and switch **`BAR 1..4`** banks; confirm smooth parameter updates, zero zipper noise, and `0` XRUNs.
- [ ] **External `LV2` (Zero-`lilv`) & `CLAP` Bundles (if installed on USB):**
  - Load a curated `armel` `LV2` plugin from `<USB>/plugins/lv2/` (mapped via `ZynCatalog` + `ZynthianPathResolver` without `unshare -m`): verify 6-encoder page labels (`BAR 1..4`) and click-free **`2 ms`** (`88`-sample) preset switching.
  - Load an `armel` `.clap` plugin from `<USB>/livesp16-data/livesp16/Plugins/`: verify audio output and optional `org.sixteen.screen/1` custom body view.
- [ ] **`DspBudgetGovernor` Negative-Guard Verification (`INV-LTG-09`):**
  1. Inside a `NestedRack64` sub-cell, attempt to assign a forbidden machine (`#0` nested recursion, `#3` `WarpedStem`, `#4` `LiveLooper`, or a polyphonic / Tier-B/C plugin): confirm deterministic rejection (**`ERR_CELL_MACHINE_EXCEEDS_DSP_BUDGET`**) with zero audio interruption.
  2. Attempt to load a **Tier-C** plugin or exceed the **`80%` DSP ceiling** / **`maxActivePlugins = 8`** limit: confirm deterministic rejection (**`ERR_DSP_BUDGET_EXCEEDED`**) while active tracks continue playing with **`0` XRUNs**.
- [ ] Verify **`utility.status` Tab 1** `HOSTED INSTANCES` shows exact `CLAP | LV2 | TIER-S` counts and `AUDIO XRUNS = 0`.

### 3.3 `Scatter` 2-Bar Loop (`WF-12`)

- [ ] With a rhythmic pattern playing at `120–135 BPM`, open **`SCATTER`** (`scatter`, pre-allocated `<= 1.75 MiB` 2-bar ring buffer).
- [ ] Trigger and hold multiple patterns across the 16 pads (`Stutter8th`, `Stutter16th`, `Reverse8th`, `TapeStop`, `GranularFreeze`, `RollAccel`, `HalfTime`).
- [ ] Release Scatter on off-beats and bar boundaries:
  - **Pass Criteria:** Click-free **`2 ms`** (`88`-sample) crossfade back to live audio, **zero bar/beat phase drift**, `0` XRUNs, and zero DDR RSS spike.

### 3.4 `LiveLooper` + `QREC` + 8-Layer Undo + Auto-Slice (`WF-13`)

- [ ] Assign a track to Track Machine **`#4` (`LiveLooper`)** and open **`LIVE SAMPLING`** (`sampling.live`).
- [ ] Select source (`Master` or `LineIn`), set **`QREC`** to `Bar2` or `Bar4`, and record a quantized loop.
- [ ] Overdub `3+` additional layers, trigger **Undo** and **Redo** (up to `8`-layer O(1) stack), and verify seamless glitch-free playback.
- [ ] Confirm **`<= 64 MiB`** buffer ceiling holds `DDR RSS` flat (no unbounded growth).
- [ ] Trigger **1-Touch Auto-Slice** and confirm detected transients map cleanly with `0` XRUNs.
- [ ] **Bonus `USB STOP` Safety Check (`WF-05` / `PNL-06`):** Press physical **`USB STOP`** while actively recording — confirm **`ERR_USB_BUSY_RECORDING`** blocks unmount safely without stopping audio. Stop recording, save the project (`.sixteen` v5 atomic write), then verify `USB STOP` cleanly flushes and unmounts only when idle (re-insert only if continuing to Phase 4).

---

## Phase 4 — Clean Power-Button Shutdown & Recovery (`28:00 – 30:00`, `WF-15`)

Perform this test **last** as it powers down the hardware unit.

- [ ] **4.1 Rear `POWER` Button Press (`RX[5] bit 4`, active-LOW):**
  - First tap `POWER` briefly (`< 50 ms`): confirm debounce ignores accidental micro-taps.
  - Press and hold `POWER` for **`>= 50 ms`** (normal press).
- [ ] **4.2 Verify Ordered Bare-Metal Shutdown Sequence:**
  1. Audio outputs mute instantaneously (**`TX[102]` = `0x66` HardMute** — zero speaker pop/thump).
  2. ALSA triple-SSI tears down cleanly in **`SSI3 -> SSI2 -> SSI1`** order (`RED-09`, zero hang).
  3. Display clears black and resets `/dev/fb0` to page `0` (**`FBIOPAN_DISPLAY(0, 0)` + `FBIO_WAITFORVSYNC`**, `RED-02`).
  4. All front-panel lamps go completely dark; dirty prefs and `System/autosave/` flush via `sync()`.
  5. **`TX[103]` = `0x67` Standby ACK** (`+ TX[119] = 0xAA`) flushes over SPI (`>= 10 ms`) and the `M1 uCOM` cuts main power cleanly (`0.5 W` standby).
- [ ] **4.3 Post-Shutdown Log & Resume Verification:**
  - Power the SP-16 back on and inspect `<USB>/livesp16.log` (or `bootmenu.log`):
    - Confirm `DIAG STOP reason=standby`, `STANDBY panel standby flag set (TX 0x67 bit 0, HardMute 0x66)`, and zero `CRASH` / `FATAL` entries.
    - Confirm `bootmenu` launches cleanly with normal screen alignment (`yoffset = 0` preserved) and relaunching `Live Sixteen` resumes cleanly from `System/autosave/`.

---

## Operator Burn-In Sign-Off Sheet

| Check | Measured Value / Observation | Pass / Fail |
| :--- | :--- | :---: |
| Build Commit / Artifact SHA-256 | `____________________________` | `[ ]` |
| `check-glibc.sh` (`<= 2.13`, `softfp`, `0` forbidden `DT_NEEDED`) | `exit 0 / 0 errors` | `[ ]` |
| `gl-fb` `800×480` Rendering + LCD Brightness (`1..5`, `0` Oops) | `____________________________` | `[ ]` |
| Tab 1: `AUDIO XRUNS` / `DSP OVERRUNS` / Peak `DSP LOADMETER %` | `____ / ____ / ____%` | `[ ]` |
| Tab 1: `DDR RSS / Peak` (`<= 720 MB`) & SoC Thermal (`< 75 °C`) | `____ MB / ____ MB / ____ °C` | `[ ]` |
| Tab 1: `AFS LOOP` + `PING LOOP` (`RED-01` Latency & Polarity) | `____ smp / INV ON` | `[ ]` |
| Tab 1: `Pro DJ Link` (`50000-50002`) / `Ableton Link` (`20808`) | `____ peers / ____ BPM` | `[ ]` |
| Tab 2: 16 Pads ADC (`48..504`), Touch `RX[0x2c..0x2f]`, Strip | `16/16 OK / Touch OK` | `[ ]` |
| Tab 2: `GPIO134`/`133` `[RAM SHADOW RO]` & `SPI CRC / DROP` | `CRC ___ / DROP ___` | `[ ]` |
| Tab 3: `P1..P6` + `SEL` Deltas & `LED SWEEP (0..74)` | `All OK / 0..74 clamped` | `[ ]` |
| Stress: `NestedRack64` (`48` voices + `KickSub` + Idle-Sleep) | `0 XRUNs / KickSub OK` | `[ ]` |
| Stress: `Tier-S` / `LV2` / `CLAP` + `DspBudgetGovernor` Block | `Tier-C / 80% blocked OK` | `[ ]` |
| Stress: `Scatter` 2-Bar Loop & `LiveLooper` (`QREC`, Undo) | `0 drift / <= 64 MiB OK` | `[ ]` |
| Shutdown: `POWER` (`RX[5] bit 4`) -> `TX[0x66/0x67]` Standby | `Clean power-off + resume` | `[ ]` |

> **Go / No-Go Rule:** Any non-zero `AUDIO XRUNS` under nominal load, any `SPI CRC/DROP` burst, any `H-05`/`INV-MS-BL`/`DSI-DEADLOCK` anomaly, or any `check-glibc.sh` failure is an automatic **NO-GO** for live stage deployment. Save `<USB>/livesp16.log` and `<USB>/bootmenu.log` before retrying.
