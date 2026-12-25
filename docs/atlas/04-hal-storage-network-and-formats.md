---
id: livesp16-atlas-04-hal-storage-network-formats
title: "SP16:LIVE Atlas 04 — Hardware HAL Invariants, Storage Formats, Network Sync & Bootmenu Handoff"
version: "1.0.0"
parent: "./INDEX.md"
status: active
date: "2026-12-25"
clean_room_policy: "INV-FW-03"
---

# 04 — Hardware HAL Invariants, File Formats, Network & `bootmenu` Contract

> **Parent Atlas:** [`INDEX.md`](./INDEX.md) · **Previous:** [`03-ui-screens-and-workflows.md`](./03-ui-screens-and-workflows.md) · **Machine Index:** [`livesp16-atlas-index.json`](./livesp16-atlas-index.json)

---

## 1. Bare-Metal Hardware HAL Survival Invariants (`src/platform/imx6/` & `ADR-026`)

Every hardware-facing code path in `src/platform/imx6/`, `src/app/`, and `src/engine/` is reconciled against Layer 1 SSOT ([`HARDWARE-INVARIANTS.md`](../HARDWARE-INVARIANTS.md)), `EP085_Main_R`, `QRT1001`, and Megasonda `v4.0.0`. *(Note: `src/platform/imx6/` currently invokes Linux syscalls directly; migrating those calls onto the universal C11/C++20 `projects/sp16-hal/README.md` library is tracked as an optional follow-up under `docs/00-inception/ADR-026-universal-sp16-hal-architecture.md`.)*

| Invariant ID | Target Device / Bus | Physical Hazard | Enforced Implementation & Reconciled Status |
| :--- | :--- | :--- | :--- |
| **`H-05`** | `/dev/gpiodrv` (pins `{5, 93, 126, 133, 134, 159}`) | `chardev_read()` calls `gpio_direction_input()`; reading pin `93` (`SABRESD_POWER_OFF`) **cuts unit power immediately**. Pin `159` (`GPIO5_IO31 XREADY2`) is owned by `subucom_spi` (`-EFAULT`). | `Imx6AnalogLoop::writeLine()` (`src/platform/imx6/audio/AnalogLoop.cpp:23-40`) opens `/dev/gpiodrv` **`O_WRONLY \| O_CLOEXEC`**, never calls `read()`, seeks to `kSelectLine` (`133`) / `kLimitLine` (`134`), and caches RAM shadows. |
| **`ERR-11`** | `/dev/gpiodrv` `GPIO5_IO05` (`pin 133`, `SEL_xDSF/THRU`) | `pin 133 = 1` engages **Factory Audio Test Mode** (hard-wiring `AK4458 MAIN` directly through the analog filter). | `CodecMap::filterSelectLevel()` returns `0` unconditionally and `Imx6AnalogLoop::setRouting()` locks pin `133 = 0`; active/bypass toggles digitally in `AnalogFilterSlot`. |
| **`ERR-12`** | `mlockall(MCL_FUTURE)` + Vivante `galcore` | Calling `mlockall(MCL_FUTURE)` before `libEGL-fb.so` / `galcore` pre-faults zero pages into GPU DMA VMAs before `remap_pfn_range()`, causing kernel `BUG_ON` and `mmap_sem` `D`-state deadlock on `Linux 3.0.101`. | `Imx6Tuning::apply()` (`src/platform/imx6/system/Imx6Tuning.cpp:81-85`) and `CodecGroup::start()` call `base::os::lockCurrentMemory()` (**`mlockall(MCL_CURRENT)`** / surgical `mlock` excluding `8 MiB` thread stacks; unit has `0` swap). |
| **`INV-MS-BL`** | `/dev/backlight` (`156:0`) vs `/sys/class/backlight/*` | Writing `/sys/class/backlight/backlight*` triggers immediate **Kernel Oops (`do_DataAbort`)**. `0x40047000` (`_IOW('p', 0, int)`) collides with `/dev/din_midi` (`155:0`). | Canonical interface is **`/dev/backlight` (`156:0`) `ioctl(0x40047000)` `{0x13, 0x2c, 0x5b, 0x9e, 0xf8}`** (`fstat()` `major:minor` disambiguated from `/dev/din_midi` `155:0`); `Imx6Display::isUnsafeBacklightPath()` hard-blocks `*/backlight` (`pwm-backlight.1` guarded fallback only on `ENOENT`). |
| **`INV-MS-WDG`** | `/dev/watchdog` | Kernel builds `CONFIG_WATCHDOG_NOWAYOUT=y` (`60 s` irrevocable reset timer). | **Zero** `open()` or `write()` references to `/dev/watchdog` in `src/`. |
| **`RED-01`** | Prophet-6 DSF Loop (`hw:ak4452audio,1` -> `AnalogFilterSlot`) | Hardware return is `180°` phase-inverted (`-0.978`), `-0.697 dB` loss at `DAC=4`, `804`-frame (`18.23 ms`) round-trip lag. | `EngineHost` sets `invertAnalogReturn = true`, `analogLoopLatencyFrames = 804`; `CodecOptions` sets `sendGain = 0.5f`, **`returnGain = 2.1672f`** (superseding upstream `399e516`'s `2.0f`). Minimal-indispensable-delay exposes lag without forcing Mixer PDC rings; `DAC7811` `[4..3276]` uses LUT `0x0085d450` + **`50 ms` IIR slew**. |
| **`RED-02`** | `/dev/fb0` (`800×480 RGB565`) & Vivante `GC2000` | Residual framebuffer offsets break `bootmenu`/stock handoff; `SZ_16M` (`16 MiB`) VRAM overflows on large RGBA allocations. | `Bootstrap.cpp` defaults `imx6` to `RenderBackend::Gles2` (`3`-slot VBO ring `<= 768 KiB` in `GlesRenderer`); Under **`D1.9`**, `Imx6Display::negotiateFbPages()` and `restore()` enforce zero `FBIOPUT_VSCREENINFO` virtual-height resizing, preserving boot-time `Xfbdev :0` DMA `smem_start` for clean `SHIFT+STOP → bootmenu → EP085_Main_R` display handoff (`FB_MULTI_BUFFER="1"` fallback); `Imx6Display::restore()` clears `/dev/fb0`, runs `FBIOPAN_DISPLAY(0, 0)`, and `FBIO_WAITFORVSYNC`. |
| **`RED-08`** | VFPv3-D32 (`FPSCR`) | Subnormal floats stall DSP (`>120` cycles) and propagate NaNs across plugins. | RT/DSP worker threads and CLAP plugin boundaries enforce **`FPSCR.FZ \| FPSCR.DN`** (`(1u << 24) \| (1u << 25)` = `0x63000010`). |
| **`DSI-DEADLOCK` / `RED-09`** | `SSI1` (`hw:ak4458audio,0`), `SSI2` (`hw:ak4452audio,0`), `SSI3` (`hw:ak4452audio,1`) | `snd_pcm_link()` or master-first teardown deadlocks `imx-ssi.c:384`; `S32_LE` WAV container fails `D3` (raw `S24_LE` passes). | `CodecGroup` opens all 5 streams unlinked in one process (`128x3` default `H-2`, `MMAP_INTERLEAVED` + `RW_INTERLEAVED` fallback, `CODECMAP_NEON`, silent `FilterSend` zero-feed, `32`-sample de-click) and stops strictly **`return_ -> send_ -> lineIn_ -> phones_ -> main_`**. |
| **`CDC-SPI-32`** | `/dev/cdc_spi2.0` (`AD7147`) | `CDC_IOC_WR_RESET` (`0x40017006UL`) triggers a **`2,000 ms` blocking kernel `msleep` stall**. | `kStripSteps` (`src/platform/imx6/io/SpiDevice.h:54-55`) sends `{32 bpw, 4 bytes, 3 ms}` without `kReqStripReset`. |
| **`TOUCH-TS0`** | `/dev/subucom_spi0.1` (`M2 uCOM`) | No `/dev/input/ts0` or I2C touch exists (`ERR-01`). | `TouchDecoder` extracts `DSX1128` from `RX[0x2c..0x2f]` (`jumpMax = 48`), reads `/root/data/*touchcalibration` RO, and falls back to `940/72/87/866`. |
| **`POWER-RX5` / `Trap C`** | `/dev/subucom_spi0.1` (`RX[5] bit 4`, `TX[102..103]`) | Power button is `RX[5] bit 4` active-LOW (never `RX[62]` HardMute echo); stopping SPI before `>= 12 ms` loses `TX[103]`; dirty unmount corrupts FAT32 (`H-1`). | `PanelCodec` debounces `RX[5] bit 4`; **`StandbyHandoff`** verifies writes (`H-1` `.tmp -> fsync -> rename -> fsync(dir)`, `EROFS` safe; `H-9` eMMC `< 256 MB` RO guard), writes `BOOTMENU_STANDBY_READY` receipt, mutes (`TX[102]`), drains ALSA/fb0, and exits **`rc = 76`** (`Trap C` `>= 12 ms` flush + `FAT32 remount-ro` standalone). Under **`D1.6`**, if standby save fails (e.g. read-only or corrupted filesystem), `StandbyHandoff` displays a modal dialog offering `[CANCEL]` / `[SWITCH OFF]` allowing the operator to safely abort or proceed with power down. |
| **`USB-MASS-STORAGE`** | `/sys/class/udc/*` (`IC4100 S2R72V27`) | Switching USB-B gadget while host is mounted or transport active risks data loss. | `UsbGadget` switches `g_midi2` <-> `g_mass_storage2` (`USB MASS STORAGE MODE`) only under `!hostConfigured()` and stopped transport (`PowerHost` inhibit), restoring `g_midi2` cleanly. |
| **`SPI-LED-CLAMP`** | `/dev/subucom_spi0.1` (`TX[1..96]`) | Values `> 74` overdrive front-panel LEDs. | `PanelCodec` / `LampSchedule` clamp RGB channels strictly to **`0..74`** (`0x4A`) and brightness `TX[110]` to `1..4`. |
| **`ABI-SOFTFP`** | [`toolchain/cross.cmake`](../../toolchain/cross.cmake), [`check-glibc.sh`](../../toolchain/check-glibc.sh) | Rootfs requires `armel softfp <= GLIBC_2.13` (`/lib/ld-linux.so.3`). | Static `libstdc++`/`libgcc`, `0` X11/GL `DT_NEEDED`, `0` `Tag_ABI_VFP_args`, `0` `GLIBCXX_*` symbols. |

---

## 2. Storage, Project Codecs & Media File Formats (`src/services/`)

| Format / Extension | Subsystem & Source Files | Direction & Schema | Format Contract & Safety Hardening |
| :--- | :--- | :--- | :--- |
| **`.sixteen/`** (Native Bundle) | `services::store` (`src/services/store/{Bundle,ModelCodec,AtomicWriter,Cbor,Autosave,Resume}.h/.cpp`, `src/model/fields.def`) | Read / Write (**`kBundleFormat` CBOR v1 bundle**, `kBundleSchema = 1`, `kProjectSchema = 1`, `kSceneSchema = 1`) | Directory bundle: `manifest.cbor` (with per-chunk `CRC-32C`), `project.cbor`, `scene-01.cbor .. scene-16.cbor`, plus `plugins/`, `samples/`, `source/` carried over untouched. Dirty chunks only are rewritten on autosave (unchanged chunks hard-linked). `ModelCodec` serializes `SliceSettings::colours` (`fields.def` tag `4`). Under **`D1.2`**, `Document::saveInBackground` orchestrates non-blocking background saves off-thread; **`D1.3`** `Autosave::onSaved(since)` preserves EROFS backoff; **`D1.1`** manages bundle `plugins/` companions and session state; **`D1.5`** adds `AtomicWriter::Fault::SyncFail` simulation and `FileOps::copyTo` `syncDirectory` verification; **`D1.6`** leverages `base::os::volumeId` for drive matching, optimizes `base::os::InputFile` with `O_NOATIME`/`POSIX_FADV_DONTNEED`, and hardens `hal::Volume::system` protecting `BOOTMENU_STICK`. `AtomicWriter` (`Mode::Fat`, `.tmp -> fsync -> rename -> fsync(dir)` + `B.commit` journal) handles `EROFS`/`EIO` safely (`H-1`) and preserves torn-rename `B.orphan-<n>` without cluster deletion; internal eMMC `< 256 MB` free space enforces RO (`H-9`). |
| **`p-<name>.preset`** (Unified Presets) | `presets::PresetFiles` (`src/presets/PresetFiles.h/.cpp`, `app/PluginPresets`, `domain/FxPresets`) | Read / Write (**`version: 1`**, `sp16plugins` SPEC 8.3 JSON + CR/LF) | Unified atomic preset store (`FolderLock` + `writeAtomically`) shared under `<shared>/Presets/Plugins/<sha256>/` (`pluginId`) and `<shared>/Presets/FX/<effect>/` (`effect`). Supports raw base64 `clap.state`, `params-v1:` text, factory FX presets, and `INIT`. |
| **`.prj` + `.wav.dat`** (Official SP-16) | `services::interop::sp16` (`Importer.h`, `Exporter.h`, `ValueTreeCodec`, `StockIR`, `StepMatrix`, `StockDisk`, `MigrationReport`) | Read / Write (**`kImporterVersion = 3`**) | 3-pass lossless/audited importer (`vltrgzip` ValueTree -> `StockIR` -> `model::Project` + `MigrationReport`, never clamping or dropping unknown slots silently) and reverse exporter preserving unedited properties/steps from `source/original.prj`. **`#175`**: Backward-compatible CBOR persistence — Pattern tags 6 (`trackLoops`) and 7 (`stepExtras` sparse overrides) + SequencerSettings tags 6/7 (`stepProb`, `stepMute`), keeping `sizeof(model::StepCell) == 4` and `base::kStepsPerPattern == 64`; clean `.prj` stock degradation with non-fatal MigrationReport warnings. **`#178`**: `model::AmpEnvelope` adds decay (`env.decay` `0..127`, CBOR tag `11`) and sustain (`env.sustain` `0..127`, default `127 = 100%`, CBOR tag `12`) with `kParamCount = 197`; `decay == 0` and `sustain == 100%` takes the `100%` bit-exact AHR bypass (all existing CBOR projects and stock `.prj` imports unchanged), while `.prj` export with active ADSR emits a clean non-fatal degradation warning (stock `.prj` cannot store `env.decay` / `env.sustain`). |
| **`.wav` / `.aif` / `.aiff` / `.aifc`** | `services::library` (`AudioFile.h/.cpp`, `Decoder.h/.cpp`, `Resampler.h/.cpp`) | Read-Only (Decode on `Role::Worker`; `WavWriter` for recording/render) | Bounds-checked RIFF WAVE (`U8`, `S8`, `S16`, `S24`, `S32`, `F32`, `F64`, `WAVE_FORMAT_EXTENSIBLE`) and AIFF/AIFC (`NONE`/`twos`/`sowt`/`fl32`/`fl64`/`in24`/`in32`/`raw`) decoder with chunk limits (`kMaxChunks`), `600 s` long-sample warning, `XXH64` content IDs, and fuzz coverage in `tests/unit/services/`. |

### 2.1 Always-On Diagnostic Logging & Crash Artifact Layout

SP16:LIVE provides an always-on, dual-sink diagnostic logging and crash reporting subsystem designed to survive sudden power cuts and hard faults without risking FAT32/EROFS corruption:

| File Path / Artifact | Sink Ownership | Lifecycle & Rotation Policy | Purpose & Diagnostic Content |
| :--- | :--- | :--- | :--- |
| **`<paths.logs>/livesp16.log`** (`livesp16-data/livesp16/logs/livesp16.log`) | Primary Sink (`base::Log::primary_`) | Capped at **`2 MiB`** (`kDefaultMaxFileBytes`). Rotates prior run to `.prev.log` on startup; rotates to `.prev.log` at runtime when full. | Primary operating log: boot banner, hardware detection, thread scheduling roles, audio engine state, CLAP plugin scans, and anomaly alerts. |
| **`<paths.logs>/livesp16.prev.log`** | Primary Sink (prior rotation) | Overwritten atomically on each rotation. | Diagnostics from immediately preceding session or pre-rotation chunk. |
| **`$BOOTMENU_STICK/livesp16.log`** | Mirror Sink (`base::Log::mirror_`) | Mirrored live from primary sink; rotated identically with `2 MiB` cap. | USB stick root mirror for rapid diagnostics retrieval on host PC without mounting internal storage. |
| **`$BOOTMENU_STICK/livesp16.prev.log`** | Mirror Sink (prior rotation) | Overwritten atomically on each rotation. | USB root mirror of prior session log. |
| **`<paths.logs>/livesp16-crash.log`** | Crash Reporter (`Signals.cpp`) | Written on `SIGSEGV`/`SIGBUS`/`SIGILL`/`SIGFPE`/`SIGABRT` or `std::terminate`. | Dedicated crash report: PID, uptime, fault signal/address, ARMv7 silicon registers (`pc`, `lr`, `sp`, `fp`, `cpsr`, `r0..r3`), lifecycle phase, active screen, and last 64 log lines. |
| **`$BOOTMENU_STICK/livesp16-crash.log`** | Crash Reporter (`Signals.cpp`) | Written concurrently to USB root on crash. | Instant crash artifact available immediately upon plugging USB stick into host PC. |

#### CLI & Environment Configuration Flags
- **`log_file=0|1|<path>`**: Controls primary file logging. Defaults to `1` (resolves to `<paths.logs>/livesp16.log` when storage is mounted and `document != 0`). Setting `0` disables file logging (stderr only); passing an explicit path redirects the primary sink.
- **`log_mirror=0|1`**: Controls USB stick root mirroring. Defaults to `1` (active whenever `$BOOTMENU_STICK` environment variable is defined). Setting `0` suppresses mirror file creation.

#### Safe Teardown Before Standby & USB Gadget Modes
- **Clean Standby Closure:** In `Bootstrap.cpp`, all exit paths—including normal exit to `bootmenu` (`rc = 0`), standby power-off (`rc = 76`), and CLI probes—call `log.drainRealtime()`, `log.sync()`, and **`log.closeFiles()`** (`closeSinkLocked` resetting atomic FDs to `-1` after `fsync()`).
- **USB Gadget Mode Guard:** Before `UsbGadget` switches USB-B between `g_midi2` and `g_mass_storage2` (`USB MASS STORAGE MODE`), or before `StandbyHandoff` creates the `BOOTMENU_STANDBY_READY` receipt, all log descriptors on the stick are cleanly closed (`closeMirrorFile()` / `closeFiles()`), preventing dirty buffer loss and FAT32 cluster corruption.

### 2.2 Wave D hardware/storage/telemetry stability (`PR #92`–`#94` + QA, `8/8` L4)

- **Power / ALSA / MIDI (D1/D2 `#92`):** `hal::Power::setAudioDrain` / `enterStandbyStandalone` into `Imx6Power` slave-first ALSA teardown (`RED-09`) and standalone Trap C shutdown in `Bootstrap` (`rc=76` receipt preserved); `PanelLink` `n==0` `EAGAIN` idle separated from torn-frame `shortReads` with `10 ms` backoff; DIN realtime ioctl routed explicitly through `queueDinRealtimeVerified` (`155:0` `fstat` guard vs `156:0` backlight); exact refused IRQ IDs logged in `Imx6Tuning`.
- **RAM / streaming (D3 `#93`, `ERR-12`):** Worker-thread `4 KiB` page pre-touch (`SamplePool::pretouchPages` / `pretouchSampleBuffer`, `StreamRing::pretouch` in `DiskStreamer::openStream`), strictly `MCL_CURRENT`-only with atomic `pretouchedPages` / `pretouchedBytes` telemetry; `SamplePool::makeRoom` and `Decoder::decodedBytes` / `framesWanted` hardened against signed overflow and non-finite rates under `1 GiB` / `0`-swap caps.
- **Persistence / telemetry (D4 `#94`):** Parent dir-sync after `Resume` guard removal; `UnitTouch::setCalibration` unique `.tmp-<pid>-<hexSeq>` with synced replace; `writeTelemetryJson` / `copyTelemetryToStick` hardened with `fdatasync` + `syncDirectory`; `TelemetrySnapshot::periods` plus `prevWindowXruns` seeded at `audio->start` (`periods=<N>` logged in `Bootstrap`).
- **Certification:** `8/8` (`100%`) L4 mutants `M-D-01..08` killed; QEMU ARMv7 / TSan persistence timing-flake stabilized in `test_multirack_persistence.cpp`.

---

### 2.3 Block 1 Hotfix Monitor & SystemMonitor SSOT (`PR #97`–`#98`)

- **Preview/Metronome Monitor (`PR #97`):** Stock SP-16 parity (Master + Headphones vs Headphones) via `transport.metronomeMonitor` (`UtilitySync`) and `browse.previewMonitor` (`Browse`).
- **SystemMonitor (`PR #98`):** Unified `app::SystemMonitor -> SystemSnapshot` consolidating `/proc/stat` CPU, `SysfsSensors` thermal, RSS, `sample_pool_bytes`, and `on_demand_fx_bytes` for `Bootstrap`, `PowerHost`, and `Telemetry`.

## 3. Network Clock Sync (`src/sync/ProDjLink.h/.cpp`)

`pdjl::ProDjLinkListener` runs on a non-RT `SCHED_OTHER` thread (`Role::Pdjl`, **Core 2**) targeting `eth0` (`IC2602 LAN8720A-CP`, **`100Base-TX` RMII only**, `IPv4`-only `AF_INET`):

- **Passive-Only UDP Listener (`ProDjLink.h:11-13`):** Listens on UDP **`50000`** (`kPortAnnounce`), **`50001`** (`kPortBeat`), and **`50002`** (`kPortStatus`); sends zero packets.
- **`ProDjLinkFollower` State Machine:** Bounded peer table (`kMaxDevices = 8`), supports `MasterChoice::Auto` (when all seen players match `defaultCompatible()`) or `Player1..4`, master loss timeout `kLossNs = 2 s` (invalidates grid while preserving engine tempo), device forget timeout `kForgetNs = 10 s`, and `MidiHub::publishGrid()` integration into `MidiStage` step 4.
- **Ableton Link Status:** **Not implemented (`future_roadmap`)** — documented explicitly in [`MidiHost.h:21`](../../src/app/MidiHost.h) (`"LINK SETTING (Ableton Link) does not exist"`) and `projects/sp16-hal/hal-contract.json` (`SP16_HAL_ERR_UNSUPPORTED`).

---

## 4. `bootmenu 1.3.0` Zero-Flash USB Handoff Contract

```mermaid
sequenceDiagram
    participant UDEV as "Stock udev + decrypt_autoexec.sh"
    participant BM as "bootmenu 1.3.0 (RAM /tmp/bootmenu)"
    participant LIVE as "livesp16 (RAM copy, armel softfp)"

    UDEV->>BM: Decrypt autoexec.bin in RAM -> run launcher.sh <USB_STICK>
    BM->>BM: Discover binaries & .note.appinfo ("AINF")
    BM->>BM: Exit menu (release /dev/fb0, /dev/subucom_spi0.1, ALSA)
    BM->>LIVE: Bind /root/data -> <USB>/livesp16-data/ + export BOOTMENU_* & LIVESP16_*
    LIVE->>LIVE: Run standalone (MCL_CURRENT, Vivante -fb, Triple-SSI ALSA)
    Note over LIVE: On EXIT TO BOOTMENU / SHIFT+USB STOP / POWER:
    LIVE->>LIVE: CodecGroup::stop() (RED-09) -> Imx6Display::restore() -> log.closeFiles()
    LIVE-->>BM: Exit 0 (return to menu) or rc=76 + BOOTMENU_STANDBY_READY receipt (bootmenu --standby)
```

- **Eligibility & `.note.appinfo`:** `armel softfp <= GLIBC_2.13` ELF at `<stick>/livesp16` or `<stick>/apps/livesp16/`, carrying embedded ELF note `"APPINFO"` / `"AINF"` generated by `tools/gen/gen_app_info.py` (`--check` verified in CI).
- **Environment Exported by `launcher.sh`:** `BOOTMENU_STICK`, `BOOTMENU_APP_DIR`, `BOOTMENU_APP_ID`, `BOOTMENU_UNIT` (`"sp16"` / `"djs1000"`), `BOOTMENU_STANDBY_READY` (receipt path for `StandbyHandoff` `rc = 76` standby handoff in `bootmenu 1.3.0`), and `<stick>/livesp16.conf` keys as `LIVESP16_<KEY>`. `LIVESP16_DEV_MODE=0` strictly overrides stick JSON `devMode` flags (`H-3`).
- **Return to Menu & `BOOTMENU_STICK` Protection:** `UTILITY > SYSTEM -> "EXIT TO BOOTMENU"` (`SettingsList.cpp`) or `SHIFT + USB STOP` (`1500 ms`, `InputRouter.cpp`) sets `powerOff = false`, executes clean log sink flush/closure via `log.closeFiles()`, and exits cleanly back to `bootmenu`. `Imx6Storage::eject()` (`Imx6Storage.cpp:95-100`) refuses unmounting `BOOTMENU_STICK`.
- **StorageOps/TuningOps seams (`#159`):** `StorageOps` and `TuningOps` seams added for platform-neutral storage/tuning access.
- **StockIR heap allocation (`#160`):** StockIR now uses heap allocation for IR storage.
- **BL-06 afs.sendMode normalization (`#162`):** `afs.sendMode` normalized across storage/export paths.

---

## 5. Build, Lint & Cross-Toolchain Architecture (`H-4` CI Gates)

| Preset / Script | Source | Purpose & Verification Gate |
| :--- | :--- | :--- |
| **`linux-gcc` / `linux-clang` / `headless`** | [`CMakePresets.json`](../../CMakePresets.json), [`.github/workflows/ci.yml`](../../.github/workflows/ci.yml) | Ninja C++20 builds (`APP_SANITIZERS=ON` ASan/UBSan + `APP_RT_CHECKS=ON` on `linux-gcc`/`headless`), `ctest --parallel`, `<= 10%` benchmark regression gate (`linux-release`), and `scripts/smoke-boot.sh`. |
| **`unit-armel` / `armel-headless`** | [`toolchain/cross.cmake`](../../toolchain/cross.cmake), [`scripts/unit-build.sh`](../../scripts/unit-build.sh), [`scripts/armel-check.sh`](../../scripts/armel-check.sh) | Docker/WSL2 `arm-linux-gnueabi-g++` (`GCC 13.3.0` + Debian `wheezy` `armel` `eglibc 2.13` sysroot + `/opt/sp16`), `H-4a` `-O2/-O3` Release flag guard in `CMakeLists.txt` + CI, `toolchain/check-glibc.sh` (`<= GLIBC_2.13`, `0` `Tag_ABI_VFP_args`), `tools/gen/gen_app_info.py --check`, `qemu-arm` NEON parity suite, and `scripts/usb-smoke.py`. |
| **Lint Gates** | [`tools/lint/check-deps.py`](../../tools/lint/check-deps.py), [`tools/lint/rt-lint.py`](../../tools/lint/rt-lint.py), [`tools/lint/lint-specifics.py`](../../tools/lint/lint-specifics.py) | `19`-module DAG (`+ src/presets/`), RT-lint rules across `engine/`, `dsp/`, `fx/`, `base/rt/`, `audio/bridge/`, and `plugin/` RT files, plus OS/arch macro & scope-pack isolation. |
| **Live SSH Deploy** | `bootmenu` SSH runtime | `ssh root@${SP16_IP} "ctl update livesp16" < build/unit-armel/src/app/livesp16` (`INV-FW-03`: parameterize `${SP16_IP}`). |
