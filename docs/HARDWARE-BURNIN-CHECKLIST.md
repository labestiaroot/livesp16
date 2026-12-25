---
id: livesp16-hardware-burnin-checklist
title: "SP16:LIVE — 30-Minute Bare-Metal Hardware Burn-In & Pre-Flight Checklist"
version: "1.0.0"
app_id: "org.livesp16.app"
target_hardware: "Pioneer DJ TORAIZ SP-16 (NXP i.MX6Q, Linux 3.0.101, armel softfp <= GLIBC_2.13)"
status: active
date: "2026-12-27"
clean_room_policy: "INV-FW-03"
---

# SP16:LIVE — 30-Minute Hardware Burn-In & Pre-Flight Checklist

> **Target Silicon:** Pioneer DJ TORAIZ SP-16 (`NXP i.MX6Quad` `MCIMX6Q5EYM10AD` 4× Cortex-A9 @ `996 MHz`, `1 GiB` DDR3, `0` swap, `800×480 RGB565` Vivante `GC2000` `-fb` `SZ_16M`, Triple-SSI ALSA `AK4458VN` + `AK4452` + `AK5386VT` + Prophet-6 DSF, `armel softfp <= GLIBC_2.13`).  
> **Prerequisites:** Completed FAT32 USB stick prepared per [`USB-INSTALL-GUIDE.md`](./USB-INSTALL-GUIDE.md). Monitor speakers on `MAIN OUT (1/2)`, headphones on `PHONES`, optional audio source on `LINE IN`, and optional `100Base-TX` Ethernet link for passive Pro DJ Link (`UDP 50000–50002`).  
> **Companion References:** [`docs/HARDWARE-INVARIANTS.md`](./HARDWARE-INVARIANTS.md) · [`docs/atlas/04-hal-storage-network-and-formats.md`](./atlas/04-hal-storage-network-and-formats.md) · [`docs/02-verification/MEGASONDA-V5-MULTIRACK-HIL-RUNBOOK.md`](./02-verification/MEGASONDA-V5-MULTIRACK-HIL-RUNBOOK.md).

---

## Timeline Overview (`30` Minutes Total)

| Phase | Window | Focus | Hard Gate |
| :---: | :---: | :--- | :--- |
| **Phase 0** | `00:00 – 05:00` | Pre-Boot Binary & ABI Verification (Host PC) | `<= GLIBC_2.13`, `softfp`, `0` forbidden `DT_NEEDED`, `.note.appinfo` |
| **Phase 1** | `05:00 – 08:00` | First Boot & Hardware Safety Invariants Audit | `H-05`, `INV-MS-BL`, `INV-MS-WDG`, `DSI-DEADLOCK`, `0` eMMC writes |
| **Phase 2** | `08:00 – 17:00` | Live Status Telemetry, Prophet-6 `PING LOOP` & Surface Controls | `0` XRUNs, `DSP < 80%`, `PING LOOP` `RED-01`, `16` Pads + Strip + Touch |
| **Phase 3** | `17:00 – 28:00` | Stage Stress (`16×16` Racks, `64` Voices, Studio DSP, CLAP, `XyFx`, Sampler) | `0` XRUNs, `85%/75%` Governor, `-90/-120 dBFS` Idle-Sleep, `H-1`/`H-9` FAT32 |
| **Phase 4** | `28:00 – 30:00` | Clean Power-Button Standby (`bootmenu 1.3.0+` `rc=76`) & Resume | Instant HardMute, `RED-09`, `fb0(0,0)`, `log.closeFiles()`, clean resume |

---

## Phase 0 — Pre-Boot Binary & ABI Verification (`00:00 – 05:00`, Host PC)

Run these checks on your build/host workstation **before** inserting the USB stick into the SP-16. Never boot an unverified ARM binary on bare-metal hardware.

- [ ] **0.1 Checksum Integrity:** Verify the downloaded `nightly-twl` / `nightly` / release artifact against `SHA256SUMS`:
  ```sh
  sha256sum -c SHA256SUMS
  ```
- [ ] **0.2 ELF Architecture & Dynamic Interpreter (`file`):** Confirm 32-bit little-endian ARM EABI5 `softfp` using `/lib/ld-linux.so.3` (local cross-build path `deliverables/unit-armel/livesp16`):
  ```sh
  file deliverables/unit-armel/livesp16
  # Expected: ELF 32-bit LSB executable, ARM, EABI5 version 1 (SYSV), dynamically linked,
  #           interpreter /lib/ld-linux.so.3, ...
  ```
- [ ] **0.3 Forbidden `DT_NEEDED` Scan (`readelf -d`):** Verify **zero** direct links to Vivante GL, X11, Wayland, or target `libstdc++`/`libgcc_s` (`Vivante -fb` is loaded via `dlopen` in `libGAL-fb -> libEGL-fb -> libGLESv2-fb` order):
  ```sh
  arm-linux-gnueabi-readelf -d deliverables/unit-armel/livesp16
  # MUST return 0 matches (exit 1 from grep):
  arm-linux-gnueabi-readelf -d deliverables/unit-armel/livesp16 | grep -E 'NEEDED.*(EGL|GLES|GAL|X11|wayland|libstdc\+\+|libgcc_s)'
  ```
- [ ] **0.4 GLIBC `<= 2.13` & `softfp` Gate (`toolchain/check-glibc.sh`):** Must exit **`0`**:
  ```sh
  sh toolchain/check-glibc.sh deliverables/unit-armel/livesp16
  ```
  Confirm all checks pass:
  - `glibc symbol versions: ok (<= 2.13)` (zero `GLIBC_2.14+` symbols).
  - `0` dynamic `GLIBCXX_*` / `CXXABI_*` symbols and `0` `libstdc++.so` / `libgcc_s.so` `DT_NEEDED`.
  - `interpreter: /lib/ld-linux.so.3`.
  - `0` `armhf` flags (`EF_ARM_ABI_FLOAT_HARD 0x400`, `Tag_ABI_VFP_args: VFP registers`).
  - `0` VFPv4 FMA instructions (`vfma`/`vfms`/`vfnma`/`vfnms`, unsupported on Cortex-A9 VFPv3-D32).
- [ ] **0.5 Optional CLAP Shared Plugin Gate:** For every third-party `.clap` binary copied to `<USB>/Plugins/`, verify headless `armel` ABI compliance (zero `libjack`, `libasound`, `libX11`, `libxcb`, `libgtk`, `libQt`, `libtk`):
  ```sh
  sh toolchain/check-glibc.sh --allow-shared-plugin <path/to/plugin.clap>
  ```
- [ ] **0.6 Embedded `bootmenu` ELF Note (`.note.appinfo`):** Confirm `AINF` metadata is present so `bootmenu` renders the app title, version, and `128×128` icon:
  ```sh
  python3 tools/gen/gen_app_info.py --check deliverables/unit-armel/livesp16
  arm-linux-gnueabi-readelf -n deliverables/unit-armel/livesp16 | grep -A 3 'APPINFO'
  # Expected: Owner "APPINFO", Type 0x00000001, reverse-DNS ID "org.livesp16.app"
  ```

---

## Phase 1 — First Boot & Hardware Safety Invariants Audit (`05:00 – 08:00`)

Power on the SP-16 with `MAIN` and `PHONES` levels turned down to ~25%. Insert the prepared FAT32 USB stick into the top-panel `USB-A` port (`JA7600`) and select **`SP16:LIVE`** (`livesp16-twl`) in `bootmenu`.

- [ ] **1.1 Clean Cold Launch & Zero Visual Artifacts:** `HOME` (`SceneView` Dual `4×4`) renders at full `800×480` on `/dev/fb0` (`render=gles2`, `SZ_16M` VRAM `<= 9.64 MiB`, 3-slot VBO ring `<= 768 KiB`) with zero flicker, zero vertical shift, and no tearing.
- [ ] **1.2 `H-05` (`/dev/gpiodrv` Write-Only Shadow Guard):** Unit remains stably powered when toggling Prophet-6 `ACTIVE` (`GPIO133 SEL_xDSF/THRU = 0` permanently per `ERR-11`) and Hardware Limiter (`GPIO134 LMT_xOFF/ON`). Zero kernel `read()` calls occur on protected output pins `{5, 93, 126, 133, 134, 159}` (pin `93` read would immediately cut unit power).
- [ ] **1.3 `INV-MS-BL` (`ERR-06` Backlight Oops Guard):** Navigate to **`UTILITY` -> `DISPLAY` -> `LCD BRIGHTNESS`** and step through levels **`1` to `5`** (hardware table `{0x13, 0x2c, 0x5b, 0x9e, 0xf8}` via `/dev/backlight` `ioctl 0x40047000` on `156:0`, disambiguated from `/dev/din_midi` `155:0` via `fstat()`). Confirm smooth brightness transitions and **zero Kernel Oops** (never touches `/sys/class/backlight/backlight/*`).
- [ ] **1.4 `INV-MS-WDG` (No Hardware Watchdog Open):** Confirm unit runs past 60 s with zero spontaneous watchdog resets (`/dev/watchdog` has `CONFIG_WATCHDOG_NOWAYOUT=y` and is never opened).
- [ ] **1.5 `DSI-DEADLOCK` (`RED-09` Unlinked Triple-SSI Audio):** Verify simultaneous playback on `MAIN OUT` (`SSI1` `hw:ak4458audio,0` `16ch S16_LE TDM256` even slots `12/14`, `128×3` default `H-2`), `PHONES` (`SSI2` `hw:ak4452audio,0` raw `S24_LE -6 dB`), `LINE IN` capture (`IC5203 AK5386VT`), and Prophet-6 DSF send/return (`SSI3` `hw:ak4452audio,1`, `sendGain = 0.5f`, `returnGain = 2.1672f`) with **zero kernel freeze** (`imx-ssi.c:384` avoided by opening `SSI2` master first, `SSI3` unlinked in one process, zero `snd_pcm_link()`).
- [ ] **1.6 `SPI-LED-CLAMP` (`0..74`):** Observe front-panel pad, step, and mode LEDs; verify crisp balanced brightness with zero overdrive or flicker (all RGB channels clamped `0..74` on `/dev/subucom_spi0.1`, panel brightness `TX[110]` in `1..4`).
- [ ] **1.7 Zero-Flash / Internal Storage Protection:** Confirm projects and preferences save strictly to `<USB>/livesp16-twl-data/` (`/root/data` bind mount). On a development SSH image (`ssh root@${SP16_IP}`), optionally confirm `/mnt/emmc` is untouched:
  ```sh
  touch /tmp/burnin_before
  # ... perform project save & SP-16 .prj import from INTERNAL ...
  find /mnt/emmc -newer /tmp/burnin_before   # MUST print nothing
  ```

---

## Phase 2 — Live Telemetry, Prophet-6 `PING LOOP` & Surface Controls (`08:00 – 17:00`)

- [ ] **2.1.1 StatusRow Telemetry & `/tmp/livesp16/telemetry.json` (`H-6`):**
  - Open **`UTILITY` -> `DISPLAY`** (`utility.display`) and cycle `StatusRow` meter mode across **`OFF / DSP / CPU / BOTH`**.
  - Confirm `DSP` load stays **`< 80.0%`** (amber warning badge triggers at `>= 80.0%` or on XRUNs).
  - On SSH dev image, inspect `/tmp/livesp16/telemetry.json` (1 Hz non-RT `SystemMonitor` snapshot): confirm `xruns = 0`, `audio_lost = false`, `bridge_cmd_dropped = 0`, `bridge_install_dropped = 0`, `aux_drops = 0`, `capture_gaps = 0`, SoC thermal `< 75.0 °C`, and stable RSS inside `1 GiB` DDR3 (`512 MiB` `SamplePool` cap).
- [ ] **2.1.2 `UTILITY -> INFO` (`utility.info`):**
  - Confirm build version `1.0.0`, `imx6` hardware target, and storage status (`H-9` eMMC `< 256 MB` read-only guard active when low).
- [ ] **2.1.3 Prophet-6 `ANALOG FILTER` & `PING LOOP` (`mixer.afs`, `RED-01`, `ERR-11`):**
  - Open **`MIXER` -> `ANALOG FILTER`** (`mixer.afs`) and engage `ACTIVE` on `Master`, `Rack`, and `Track` (confirming single-owner move modal `[Cancel] / [Move Here]` and clickless `256`-sample crossfade).
  - Run **`PING LOOP`**: confirm positive correlation (`ExternalLoop` `180°` polarity negation active, `~804`-frame round-trip lag / `~36`-sample net analog+codec lag) and smooth `DAC7811` HPF sweep (`[4..3276]`, `50 ms` IIR slew, zero zipper noise).
- [ ] **2.1.4 Network & Passive Pro DJ Link (`UTILITY -> SYNC`, `utility.sync`, `ERR-05`):**
  - Connect a `100Base-TX` Ethernet cable (`IC2602 LAN8720A-CP`) to a CDJ/DJM Link switch (`UDP 50000–50002`, IPv4-only).
  - Confirm external BPM lock on `Core 2` (`Role::Pdjl`); unplug Ethernet briefly and confirm clock holds internal tempo cleanly after `kLossNs = 2 s` with **zero phase jump** and **zero XRUNs**. *(Note: Ableton Link is `future_roadmap`, not active in `v1.0.0`.)*
- [ ] **2.2.1 16 Pads, Resistive Touch (`RX[0x2C..0x2F]`) & Touch Calibration (`utility.touchCalibration`):**
  - Strike all 16 FSR pads (`P1..P16`) across light, medium, and firm hits in `PLAY` / `SCALE` / `SLICE` modes; verify responsive velocity and clean release with zero ghost hits.
  - Touch all 4 corners and run **`UTILITY` -> `DISPLAY` -> `TOUCH PANEL CALIBRATION`** (`utility.touchCalibration`) if cursor offset exists; verify calibration persists to `<USB>/livesp16-twl-data/` without modifying internal calibration (`fallback 940/72/87/866`).
- [ ] **2.2.2 Capacitive Touch Strip (`/dev/cdc_spi2.0`, `CDC-SPI-32`) & Encoders (`P1..P6`, `SELECTOR`):**
  - Slide finger along Touch Strip in `PITCH` (`±2.0 st` spring-back), `REPEAT` (`4`/`6`/`8` zones), `USER 1/2`, and `SHIFT + MODE` (`SCRATCH / SCRUB`); confirm smooth tracking and zero `2,000 ms` `CDC_IOC_WR_RESET` stalls.
  - Turn `P1..P6` and `SELECTOR` (plus `SHIFT + Knob` fine-tune) across `HOME`, `MIXER`, `DEVICE VIEW`, and `1:1` floating parameter modals (`AMP ENV`, `LFO`, `SET SCALE`, `BROWSE`, `MIDI CC1/2`, `BPM/QUANTIZE`).

---

## Phase 3 — Stage Stress Scenarios (`17:00 – 28:00`)

Monitor **`StatusRow` (`BOTH`)** and `/tmp/livesp16/telemetry.json` between scenarios to confirm **`XRUNs = 0`**, **`DSP < 80%`**, and flat **`RSS`**.

### 3.1 `16×16` Multi-Rack Concurrency + `GlobalVoicePool(48)` + 2D Idle-Sleep (`-90/-120 dBFS`)
- [ ] Populate `4+` concurrent Racks (`R01..R04`) with drums, sliced loops, polyphonic instruments, and `WSOLA` time-stretch (`StretcherBank` 32 lanes).
- [ ] Trigger dense patterns and live pad fills up to `64` voices (`GlobalVoicePool` 4-tier steal + `DspBudgetGovernor` `85%`/`75%` hysteresis dropping `softVoiceCap_` `64 -> 48` under load).
- [ ] Toggle Rack `MUTE` / `SOLO` (`MUTE + Pad` / `Hold MUTE + Pad`) and verify muted Racks drop to zero DSP cost (**`-90 dBFS`** Main / **`-120 dBFS`** Phones idle sleep) and unmute sample-accurately on the beat.
- [ ] Press **`STOP`** once (`StopAction::Loops`: `2 ms` loop fade, tails ring) and twice (`StopAction::All`: clean full silence).

### 3.2 `DeviceChain` (`6/4/4/4/6`), Studio DSP, `SidechainGraph`, `XyFx` & CLAP (`sp16plugins` SPEC 0.2)
- [ ] Open `BUSES` (`device.matrix`) and `DEVICE CHAIN FX` (`device.fx`): insert Studio DSP (`Utility`, `Studio EQ` FFT, `Studio Comp` with external sidechain key, `Auto Filter`, `Saturator` 2×, `Multi Delay` / `Multi Reverb` live algorithm crossfade, `Master Limiter`), reorder (`<`/`>`), and confirm cyclic sidechain routes (`A -> B -> A`) are rejected cleanly.
- [ ] Open **`XY FX`** (`xyfx`) from ContextBar: sweep 2D pad across stateless and stateful (`LOOPER` / `BEAT REPEAT` / `TAPE STOP` / `SPIRAL`, `705,600 B` off-RT supervisor install) effects, testing `HOLD`, `LATCH`, `BYPASS`, and Touch Strip binding (`0` XRUNs).
- [ ] Load an `armel` `.clap` instrument/effect from `<USB>/Plugins/` (`sp16plugins` SPEC 0.2): verify `org.sixteen.screen/1` & `/2`, `6`-encoder `RemoteControls`, `SAVE PRESET` to `<USB>/Presets/Plugins/`, and clean hot-swap / `2 s` tail ring-out.

### 3.3 `LiveSampler` + Retro Capture + Synced Overdub + Auto-Slice + `USB STOP`
- [ ] Open `LIVE SAMPLING` (`sampling.live`): capture a loop with `QREC`, layer synced overdubs, test **8-layer Undo**, **Auto-Slice**, and offline `PLAYBACK` edits (`TRIM` / `NORM` / `FADE IN` / `FADE OUT` / `REV`).
- [ ] Verify **`UNSAVED TAKE`** protection blocks destructive track swaps/deletes/loads until saved or discarded.
- [ ] Verify `Imx6Storage::eject()` refuses unmounting `BOOTMENU_STICK` while allowing safe unmount of secondary USB media when idle (`H-1` `.tmp -> fsync -> rename -> fsync(dir)` atomic `.sixteen` saves).

### 3.x v1.0.0 Stage Feature Burn-In Verification
- [ ] **16 Concurrent Racks + Polymeter `TrackLength` (`SHIFT+PATTERN`):** populate R01..R16, cycle `Off -> Length -> TrackLength -> Off`, single-tap `1..k` sets track loop from step 1, hold step A + press step B sets `[min, max]` window across bars/Racks; verify per-track rates & 38 Cond/Prob badges in `StepGrid`.
- [ ] **Multi-Step P-Lock (`STEPS xN`), Lock End Modes (`STEP/LATCH/RING` tail decay), `RAND SLICES` + movable Slice 1 START:** hold multiple steps, `KnobStrip` shows `STEPS xN`, `ParamSource::setLockMulti` writes all held steps in one atomic `MULTI-STEP LOCK` undo group (incl. `SHIFT + Encoder Push` reset); cycle `STEP -> LATCH -> RING` with 485-frame anti-click glide; `seq.randomizeSlices` deterministic splitmix32 in 1 atomic undo step; `SetSliceScreen` unlocks `grids[0]` on `START` and preserves moved start across `GRID SLICE` / `AUTO SLICE`.
- [ ] **Real `ADSR/AHDSR` Amp Envelope:** verify 4 tactile handles `A/D/S/R` + `HOLD` in `SETTING`, 6-encoder strip (`ATTACK | DECAY | SUSTAIN | RELEASE | VELOCITY | TRIGGER`), 16x16 multi-rack refit (`fitScene_`, `fitTrack_`) + `R%02d T%02d` header badge, 100% bit-exact AHR bypass when decay `== 0` and sustain `== 100%`.
- [ ] **Two-Layer `16x16` Mute Latch + Global Undo/Redo:** `SHIFT+MUTE` toggles arm-mute mode; `SHIFT+MUTE + pad` and MixerScreen `[ARM MUTE]` pill arm Racks/Tracks; `BlinkSlow`/`BlinkFast` LEDs and quantized wrap-boundary commit in `ScenePatternSwitcher` as one atomic `MUTE LATCH` undo group; `SHIFT+BACK` global Undo with toast; `SHIFT+HOME` short-tap `<600 ms` global Redo with toast; hold `SHIFT+HOME >=600 ms` opens `UTILITY`; full 16x16 cross-rack engine resync.
- [ ] **Live Modulation Ticks (60fps on `KnobStrip`, `Mixer` L1/L2, `EffectPanel`), `TWO TONE` waveform + `SCROLL NAMES` marquee (`UTILITY -> DISPLAY`), 16x16 Concurrent Motion Sequences:** confirm `viewmodel::FocusedModSnapshot` drives live `p.mod` ticks; persisted `SettingId::WaveformStyle` (`TWO TONE` peak 45% + real O(1) RMS core 100% default vs `STANDARD`); persisted `SettingId::ScrollNames` (`ON`/`OFF`) with deterministic zero-alloc `gui::marquee` (`800 ms` hold, `32 lpx/s`); 16x16 concurrent background-rack Motion Sequences via `MotionPlayer::processBackgroundRacks`.
- [ ] **Universal Sidechain (`Ducker` across all 5 scopes + muted `BusKind::Rack` `PRE`/`POST-FX` ghost kick + `POST` silence) and Prophet-6 AFS `ERR-11`:** verify Ducker triggers exclusively from external Sidechain audio when connected across Track Insert, Rack Bus, Send A, Send B, Master; muted `BusKind::Rack` buses with active `PreFader`/`PostInsert` ghost subscribers execute Rack FX/XY FX and publish real ghost sidechain taps while `PostFader` silenced (BOMB #1 preserved); Prophet-6 `ACTIVE` `GPIO133 SEL_xDSF/THRU = 0` permanently (`ERR-11`).
- [ ] **Clean Standby (`bootmenu 1.3.0+` `rc=76`):** rear `POWER` hold `>= 50 ms` triggers ordered shutdown, `TX[102]=1` HardMute, slave-first ALSA teardown, display clears to page `0`, log flush/close, `StandbyHandoff` writes `BOOTMENU_STANDBY_READY` and exits `rc=76`; clean resume from `System/autosave/`.

---

## Phase 4 — Clean Power-Button Standby & Recovery (`28:00 – 30:00`, `WF-15`)

Perform this test **last** as it powers down the hardware unit.

- [ ] **4.1 Rear `POWER` Button Press (`RX[5] bit 4`, active-LOW; `RX[62]` ignored):**
  - Tap `POWER` briefly (`< 50 ms`): confirm debounce ignores accidental micro-taps.
  - Press and hold `POWER` for **`>= 50 ms`** (`17` frames).
- [ ] **4.2 Verify Ordered Bare-Metal Shutdown Sequence (`StandbyHandoff`):**
  1. Project, preferences, and resume state save and verify atomically (`H-1` FAT32 safe; read-only error prompts `[CANCEL] / [SWITCH OFF]` per `D1.6`).
  2. Audio outputs mute instantaneously (**`TX[102] = 1`** HardMute — zero speaker pop/thump).
  3. ALSA triple-SSI tears down strictly slave-first (**`return_ -> send_ -> lineIn_ -> phones_ -> main_`**, `RED-09`, zero hang).
  4. Display clears black and resets `/dev/fb0` to page `0` (**`FBIOPAN_DISPLAY(0, 0)` + `FBIO_WAITFORVSYNC`**, zero virtual height resize per `D1.9` / `RED-02`).
  5. Log descriptors flush and close cleanly (`log.closeFiles()` / `log.closeMirrorFile()`).
  6. `StandbyHandoff` writes `BOOTMENU_STANDBY_READY` receipt and exits **`rc = 76`** so `bootmenu 1.3.0+` unmounts the USB stick cleanly before cutting power (or standalone `Trap C` holds `TX[103]=1`/`TX[119]=0xAA` `>= 12 ms` after `MS_REMOUNT | MS_RDONLY`).
- [ ] **4.3 Post-Shutdown Log & Resume Verification:**
  - Power the SP-16 back on and inspect `<USB>/livesp16.log` (USB root mirror) and `<USB>/bootmenu.log`:
    - Confirm clean standby handoff (`rc=76`), zero `CRASH` / `FATAL` entries, and no `livesp16-crash.log` generated.
    - Confirm `bootmenu` launches cleanly with normal screen alignment (`yoffset = 0` preserved) and relaunching `SP16:LIVE` resumes cleanly from `System/autosave/`.

---

## Operator Burn-In Sign-Off Sheet

| Check | Measured Value / Observation | Pass / Fail |
| :--- | :--- | :---: |
| Build Commit / Artifact SHA-256 | `____________________________` | `[ ]` |
| `check-glibc.sh` (`<= 2.13`, `softfp`, `0` forbidden `DT_NEEDED`) | `exit 0 / 0 errors` | `[ ]` |
| `gles2` `800×480` Rendering + LCD Brightness (`1..5`, `0` Oops) | `____________________________` | `[ ]` |
| `StatusRow` (`BOTH`) & `/tmp/livesp16/telemetry.json` `XRUNs` / `DSP %` | `____ XRUNs / ____%` | `[ ]` |
| DDR RSS (`<= 512 MiB` SamplePool) & SoC Thermal (`< 75 °C`) | `____ MB / ____ °C` | `[ ]` |
| `mixer.afs` `PING LOOP` (`RED-01` Latency & `180°` Negate) | `____ smp / OK` | `[ ]` |
| `Pro DJ Link` (`UDP 50000–50002`, IPv4-only) | `____ peers / ____ BPM` | `[ ]` |
| 16 Pads, Touch `RX[0x2C..0x2F]`, Touch Strip (`CDC-SPI-32`), Encoders | `All OK` | `[ ]` |
| Stress: `16×16` Racks, `48` Voices, `-90/-120 dBFS` Idle-Sleep | `0 XRUNs / Sleep OK` | `[ ]` |
| Stress: `DeviceChain` (`6/4/4/4/6`), `XyFx`, CLAP (`SPEC 0.2`) | `0 XRUNs / CLAP OK` | `[ ]` |
| Stress: `LiveSampler` (Retro, Overdub, Auto-Slice) & `H-1`/`H-9` Save | `Atomic save OK` | `[ ]` |
| Shutdown: `POWER` (`RX[5] bit 4`) -> `RED-09` -> `rc=76` Standby | `Clean power-off + resume` | `[ ]` |

> **Go / No-Go Rule:** Any non-zero `AUDIO XRUNS` under nominal load, any `H-05`/`INV-MS-BL`/`INV-MS-WDG`/`DSI-DEADLOCK` anomaly, any `livesp16-crash.log`, or any `check-glibc.sh` failure is an automatic **NO-GO** for live stage deployment. Save `<USB>/livesp16.log` and `<USB>/bootmenu.log` before retrying.
