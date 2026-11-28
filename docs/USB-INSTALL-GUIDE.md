---
id: livesp16-usb-install-guide
title: "LiveSP16 — End-User FAT32 USB Installation Guide (Zero-Flash via bootmenu)"
version: "0.1.0"
app_id: "org.livesp16.app"
target_hardware: "Pioneer DJ TORAIZ SP-16 (Stock Firmware v1.60, Unmodified NAND)"
status: active
date: "2026-11-28"
clean_room_policy: "INV-FW-03"
---

# LiveSP16 — End-User USB Installation Guide (`bootmenu` Zero-Flash)

> **Zero-Flash Safety Guarantee / Garantía Zero-Flash:** `LiveSP16` runs **100% from a FAT32 USB flash drive and volatile RAM**. It **never** flashes internal NAND, **never** writes to the internal eMMC sample drive (`/mnt/emmc` is mounted read-only), and **never** alters your stock Pioneer DJ firmware. Unplugging the USB stick returns your TORAIZ SP-16 to 100% stock factory state immediately.

---

## Quickstart Summary (English / Español)

### English (5 Steps)
1. Format a USB stick as **FAT32 (MBR)** and place `bootmenu`'s **`autoexec.bin`** at its root.
2. Download the **`armel-binary`** or **`packages`** artifact from GitHub Actions (`ci.yml` -> `armel cross-build` / `packaging`) and verify its SHA-256 checksum.
3. Copy the executable **`livesp16`** (exact filename) to the root of the USB stick next to `autoexec.bin` (or into `apps/livesp16/` if using the optional launcher + guardian scripts).
4. *(Optional)* Copy compatible `armel` LV2 bundles into `<USB>/plugins/lv2/`, Zynthian data into `<USB>/zynthian-data/`, and `armel` `.clap` plugins into `<USB>/livesp16-data/livesp16/Plugins/`.
5. Power on the SP-16, plug the USB stick into the top-panel **`USB-A`** port, and select **`Live Sixteen`** (`LIVE USB`) in `bootmenu`.

### Español (Resumen Rápido en 5 Pasos)
1. Formatea una memoria USB en **FAT32 (MBR)** y copia el archivo **`autoexec.bin`** de `bootmenu` en la raíz.
2. Descarga el artefacto **`armel-binary`** o **`packages`** desde GitHub Actions (`ci.yml` -> `armel cross-build` / `packaging`) y verifica su hash SHA-256.
3. Copia el ejecutable **`livesp16`** (con ese nombre exacto) en la raíz del USB junto a `autoexec.bin` (o dentro de `apps/livesp16/` si usas el lanzador `livesp16-launch.sh` y `sp16-guardian.sh`).
4. *(Opcional)* Copia plugins LV2 `armel` en `<USB>/plugins/lv2/`, datos Zynthian en `<USB>/zynthian-data/` y plugins `.clap` `armel` en `<USB>/livesp16-data/livesp16/Plugins/`.
5. Enciende la SP-16, inserta el USB en el puerto **`USB-A`** superior y elige **`Live Sixteen`** (`LIVE USB`) en `bootmenu`. Para volver al firmware original en cualquier momento, retira el USB o elige **`Official SP-16 software`** en el menú.

---

## 1. Requirements

| Requirement | Specification |
| :--- | :--- |
| **Hardware** | Pioneer DJ TORAIZ SP-16 running stock firmware (tested on **`v1.60`**; unmodified internal NAND) |
| **USB Flash Drive** | Reliable USB 2.0/3.0 stick formatted as **FAT32** with **MBR** partition table (avoid exFAT, NTFS, APFS, or GPT) |
| **Boot Loader** | `bootmenu` (`autoexec.bin`) installed at the root of the USB stick *(separate project; read-only handoff contract)* |
| **Target Binary** | `livesp16` compiled for **`armel softfp <= GLIBC_2.13`** (32-bit little-endian ARM EABI5, `PT_INTERP = /lib/ld-linux.so.3`) |
| **Audio / Network *(Optional)*** | Headphones / monitors (`MAIN OUT 1/2`), `100Base-TX` Ethernet cable for Pro DJ Link (`UDP 50000-50002`) or Ableton Link (`UDP 20808`) |

---

## 2. Obtain & Verify the `armel` Binary (GitHub Actions)

`LiveSP16` CI (`.github/workflows/ci.yml`) automatically cross-compiles the hardware binary inside the `armel` toolchain container, enforces `toolchain/check-glibc.sh` (`<= GLIBC_2.13`, `softfp`, zero X11/GL/dynamic `libstdc++` `DT_NEEDED`), and publishes ready-to-copy artifacts:

1. Open the repository's **Actions** tab (or **Releases** page for tagged `v*` releases) and select the latest green **`ci`** workflow run.
2. Download one of the following artifacts:
   - **`packages`** *(recommended, from the **`packaging`** job)* — contains:
     - `livesp16` — standalone bare-metal binary ready for `bootmenu`.
     - `livesp16-0.1.0-armel.tar.gz` — binary + `LICENSE` + `THIRD_PARTY.md` + `INSTALL.txt`.
     - `livesp16-0.1.0.sha256` — SHA-256 verification manifest.
   - **`armel-binary`** *(from the **`armel cross-build (toolchain container)`** job)* — contains `livesp16` directly.
3. Verify integrity on your computer before copying to USB:
   - **macOS / Linux:**
     ```sh
     shasum -a 256 -c livesp16-0.1.0.sha256
     ```
   - **Windows PowerShell:**
     ```powershell
     Get-FileHash .\livesp16 -Algorithm SHA256
     # Compare against the hash in livesp16-0.1.0.sha256
     ```

---

## 3. USB Stick Layout & `bootmenu` Handoff Contract

`bootmenu` discovers ARM `armel` executables automatically on the FAT32 stick (reading embedded `.note.appinfo` `"AINF"` metadata for display name `"Live Sixteen"`, version, app ID `"org.livesp16.app"`, and `128×128` icon). Choose **Layout A** for the simplest plug-and-play setup, or **Layout B** if you want the full Zynthian/LV2 environment launcher (`livesp16-launch.sh`) and userspace crash supervisor (`sp16-guardian.sh`).

### Layout A — Simple Root Install *(Recommended for Most Users)*

```text
<USB_FAT32_ROOT>/
├── autoexec.bin                     # bootmenu loader (decrypted in RAM by stock udev)
├── bootmenu.conf                    # (Optional) menu timeout/default config
├── livesp16                         # LiveSP16 armel binary (exact filename, no extension)
├── livesp16.conf                    # (Optional) key=value overrides -> exported as LIVESP16_<KEY>
├── livesp16-data/                   # Auto-created; bind-mounted onto /root/data (zero NAND writes)
│   └── livesp16/
│       ├── livesp16.conf            # App-managed settings file (re-read on launch)
│       ├── Projects/                # Native .sixteen (v5) project bundles
│       ├── Samples/                 # User sample library
│       ├── Plugins/                 # (Optional) armel *.clap plugin binaries
│       └── System/                  # Touch calibration, preferences, autosave
├── plugins/                         # (Optional) LV2 plugin bundles (armel softfp <= GLIBC_2.13)
│   └── lv2/
│       └── <bundle>.lv2/
└── zynthian-data/                   # (Optional) Zynthian Oram catalog & presets
    ├── zyn-catalog.json             # Precomputed 42-plugin catalog
    ├── zyn-ui-pages.json            # Precomputed 574 6-encoder pages
    ├── presets/lv2/
    ├── soundfonts/                  # Optional .sf2 / .sfz banks
    └── snapshots/                   # Optional .zss snapshots (read-only import)
```

### Layout B — Folder App with `livesp16-launch.sh` + `sp16-guardian.sh` *(Stage Hardened)*

`bootmenu` supports folder apps under `<USB>/apps/<id>/` with an `app.ini` pointing `exe=` to a POSIX `#!/bin/sh` launcher script (`run_from=stick`):

```text
<USB_FAT32_ROOT>/
├── autoexec.bin
├── apps/
│   └── livesp16/
│       ├── app.ini                  # Folder app descriptor (below)
│       ├── livesp16                 # LiveSP16 armel binary
│       └── scripts/
│           ├── livesp16-launch.sh   # Deterministic LV2/Zynthian + STAGE_LOCK launcher
│           └── sp16-guardian.sh     # Non-RT userspace PID supervisor (no /dev/watchdog)
├── livesp16-data/                   # Bind-mounted onto /root/data
├── plugins/lv2/                     # (Optional) armel LV2 bundles
└── zynthian-data/                   # (Optional) Zynthian catalog, presets & snapshots
```

Example `<USB>/apps/livesp16/app.ini`:

```ini
name=Live Sixteen
description=LiveSP16 Groovebox OS (armel softfp)
exe=scripts/livesp16-launch.sh
data=livesp16-data
conf=livesp16.conf
prefix=LIVESP16_
run_from=stick
env=LIVESP16_BIN=${APP_DIR}/livesp16
env=LIVESP16_USB_ROOT=${STICK}
```

#### What `livesp16-launch.sh` & `sp16-guardian.sh` Enforce Automatically

| Script | Deterministic Behavior on Stock Linux `3.0.101` |
| :--- | :--- |
| **`livesp16-launch.sh`** | - Exports `LV2_PATH="${USB_ROOT}/plugins/lv2:${USB_ROOT}/zynthian-data/presets/lv2"` and `LIVESP16_ZYN_DATA_DIR="${USB_ROOT}/zynthian-data"`.<br>- Sets `FB_MULTI_BUFFER=2` for tear-free `/dev/fb0` Vivante `-fb` double buffering.<br>- Enforces **`LIVESP16_STAGE_LOCK=1`** and **`LIVESP16_ADMIN_PORTS=0`** by default (zero listening TCP admin ports on stage).<br>- Safely probes `unshare -m` without failing on stock Linux `3.0.101` (`# CONFIG_NAMESPACES is not set`); `ZynthianPathResolver` handles `/zynthian/zynthian-data` rewriting purely in userspace under a CWE-22 path jail.<br>- Zero writes to internal NAND; staging directory lives strictly in volatile RAM (`/tmp/livesp16-run`). |
| **`sp16-guardian.sh`** | - Supervises `livesp16` by PID in userspace (`SCHED_OTHER`, `renice 10`) — **never opens `/dev/watchdog`** (`INV-MS-WDG`).<br>- Exits immediately without respawning on clean exit (`rc=0`) or hardware Standby (`rc=9`).<br>- Automatically respawns on unexpected crashes up to **`5` restarts within `30` seconds** (configurable via `LIVESP16_MAX_RESTARTS` / `LIVESP16_RESTART_WINDOW`), then aborts crash loops cleanly back to `bootmenu`.<br>- Logs to `/tmp/livesp16-run/guardian.log` (RAM only, auto-truncated at `64 KiB`). |

### Optional `livesp16.conf` & `bootmenu.conf` Settings

- **`<USB>/livesp16.conf`** *(optional; every `key=value` line is exported by `bootmenu` as `LIVESP16_<KEY>`)*:
  ```ini
  # Renderer order: gl-fb (Vivante HW default), soft (CPU fallback)
  render=gl-fb,soft
  # Keep audio period at 256 frames (raise to 512 only if diagnosing heavy plugin loads)
  audio_period=256
  # Enforce stage lock (1 = default, zero admin TCP ports)
  stage_lock=1
  ```
- **`<USB>/bootmenu.conf`** *(optional; controls `bootmenu` startup)*:
  ```ini
  default=last
  timeout=8
  autostart=0
  http=0
  ```

### Optional Third-Party LV2 & CLAP Plugins

- Every `.so` (inside `<bundle>.lv2/`) or `.clap` binary **must** be compiled for **`armel softfp <= GLIBC_2.13`**, statically link `libstdc++`/`libgcc`, and carry **zero** GUI or audio-server dependencies (`libX11`, `libgtk`, `libQt`, `libjack`, `libasound`).
- Validate plugins on your PC before copying to USB:
  ```sh
  sh projects/livesp16/toolchain/check-glibc.sh --allow-shared-plugin myplugin.so
  ```
- Incompatible plugins are safely skipped or rejected with `ERR_PLUGIN_ABI_INCOMPATIBLE` without crashing `LiveSP16`.

---

## 4. First Boot, Runtime Handoff & Clean Power-Off

1. **Boot Sequence:**
   - Power on the SP-16 normally and wait for the stock OS to finish loading (or leave the USB stick inserted at power-on; `bootmenu` waits up to `90 s` for stock init before taking over cleanly).
   - Insert the FAT32 USB stick into the top-panel **`USB-A`** port (`JA7600`).
   - `bootmenu` appears on the `800×480` touchscreen displaying **`Official SP-16 software`** (`INSTALLED · PERSISTENT`) on row 1 and **`Live Sixteen`** (`LIVE USB`) below it.
2. **Launch `Live Sixteen`:**
   - Rotate the **`Selector`** knob (or tap the row) to highlight **`Live Sixteen`**, then push **`Selector`** or press **`PLAY`**.
   - `bootmenu` exits, releases `/dev/fb0`, `/dev/subucom_spi0.1`, and ALSA, bind-mounts `<USB>/livesp16-data/` onto `/root/data`, exports `BOOTMENU_STICK`, `BOOTMENU_APP_DIR`, `BOOTMENU_APP_ID`, `BOOTMENU_UNIT=sp16`, and `LIVESP16_*`, copies standalone executables to a RAM disk, and starts `livesp16`.
   - Your internal eMMC sample library (`/mnt/emmc`) remains accessible as a **read-only** `$Ext:INTERNAL` source.
3. **First-Time Touch Calibration *(if needed)*:**
   - Press **`UTILITY`** -> **`TOUCH CALIBRATION`** and tap the 4 corner crosshairs. Calibration saves automatically to `<USB>/livesp16-data/` without modifying the unit's internal calibration.
4. **Safe USB Removal & Shutdown:**
   - To safely unmount the USB stick while running, stop any active recording and press the physical **`USB STOP`** button (`PNL-06`).
   - To power down cleanly, press the rear **`POWER`** button (`>= 50 ms`). `LiveSP16` engages HardMute (`TX[0x66]`), stops audio (`SSI3 -> SSI2 -> SSI1`), clears `/dev/fb0` (`yoffset = 0`), flushes saves (`sync()`), sends Standby ACK (`TX[0x67]`), and powers the unit off.
   - Before your first live gig, run the full 30-minute verification in [`HARDWARE-BURNIN-CHECKLIST.md`](./HARDWARE-BURNIN-CHECKLIST.md).

---

## 5. Safe Rollback to Stock SP-16 Firmware (Zero Risk)

Because `LiveSP16` and `bootmenu` never touch internal NAND or `/mnt/emmc`, returning to stock Pioneer DJ firmware takes seconds:

| Method | Procedure | When to Use |
| :--- | :--- | :--- |
| **1. Remove USB Stick** | Power off the SP-16 (or return to `bootmenu` / press `USB STOP`), unplug the USB stick, and power on. | Permanent or instant return to 100% factory boot. |
| **2. Select Stock in `bootmenu`** | Keep the USB stick plugged in and select row 1 (**`Official SP-16 software`**, `INSTALLED · PERSISTENT`) in `bootmenu`. | Switching back and forth between stock OS and `LiveSP16` during the same session. |
| **3. Safe-Mode Bypass File** | Create an empty file named **`SP16_SAFE_MODE`** (or **`bootmenu.disable`**) at `<USB_FAT32_ROOT>/`. | Keeping the same USB stick inserted for stock sample access while completely bypassing `bootmenu`. |

> **Emergency Hot-Pull:** If the USB stick is accidentally pulled while `LiveSP16` or `bootmenu` is running, `bootmenu` stops the USB session and restarts the installed official software automatically. Avoid pulling the stick during an active project save or recording to protect the USB's FAT32 filesystem.

---

## 6. Troubleshooting Common Issues

| Symptom | Likely Cause | Resolution |
| :--- | :--- | :--- |
| **`bootmenu` never appears when inserting the USB stick** | USB formatted as exFAT/NTFS/GPT instead of FAT32/MBR; `autoexec.bin` missing from stick root; `SP16_SAFE_MODE` / `bootmenu.disable` file present; slow USB drive. | Reformat stick as **FAT32 (MBR)**, verify `autoexec.bin` is at `<USB>/autoexec.bin`, delete any `SP16_SAFE_MODE` file, and try a standard USB 2.0 stick. |
| **`Live Sixteen` does not appear in `bootmenu` (or says cannot start)** | Wrong binary architecture (downloaded host x86_64 or `armhf` instead of `armel`), corrupted copy, or `GLIBC > 2.13`. | Check `<USB>/bootmenu.log` on a PC for the exact skip reason. Re-download the **`armel-binary`** / **`packages`** artifact from CI and verify with `shasum -a 256 -c` and `toolchain/check-glibc.sh`. |
| **App exits immediately back to `bootmenu`** | Binary missing execute permission (on Linux/folder-app script), missing `LIVESP16_BIN` path in `app.ini`, or crash loop (`sp16-guardian.sh` hit 5 restarts in 30 s). | Inspect `<USB>/bootmenu.log` and `<USB>/livesp16.log` (or `/tmp/livesp16-run/guardian.log` on SSH dev images). Verify `exe=` path in `app.ini` and test with Layout A (`<USB>/livesp16`) first. |
| **Screen stays black, shifted, or slow** | Vivante `-fb` probe failed or unexpected framebuffer page offset. | Set `render=gl-fb,soft` (or `render=soft` to diagnose) in `<USB>/livesp16.conf`; ensure `FB_MULTI_BUFFER=2` when using `livesp16-launch.sh`. Check `DIAG display` lines in `livesp16.log`. |
| **No sound or `Device or resource busy` in log** | Stock `EP085_Main_R` did not release ALSA or `/dev/subucom_spi0.1` cleanly before handoff. | Power-cycle the unit cleanly and relaunch from `bootmenu`. Confirm `MAIN` volume pot (`VR6800`) and `PHONES` level are turned up, and check `utility.status` Tab 1 (`AUDIO XRUNS`, `DEVICE`). |
| **`USB STOP` refuses to unmount (`ERR_USB_BUSY_RECORDING`)** | Safety guard (`PNL-06`) is preventing FAT32 corruption while recording or resampling is active. | Stop recording (`STOP`), wait for save completion, then press `USB STOP` again. |
| **LV2 or CLAP plugin does not load / shows error toast** | Plugin built for `armhf` or newer `glibc` (`ERR_PLUGIN_ABI_INCOMPATIBLE`), or DSP load exceeds `80%` / `maxActivePlugins = 8` / Tier-C guard (`ERR_DSP_BUDGET_EXCEEDED`), or forbidden machine inside `NestedRack64` (`ERR_CELL_MACHINE_EXCEEDS_DSP_BUDGET`). | Verify every plugin `.so`/`.clap` with `toolchain/check-glibc.sh --allow-shared-plugin`. Remove unused plugin instances to stay below `80%` DSP on `utility.status` Tab 1. |
| **Touchscreen taps are offset** | Resistive `DSX1128` panel needs per-unit calibration. | Run **`UTILITY` -> `TOUCH CALIBRATION`** (`utility.touchCalibration`) and tap all 4 crosshairs accurately. |
| **Pro DJ Link / Ableton Link shows `0 peers`** | Ethernet cable unplugged, Gigabit-only forced switch port (`LAN8720A-CP` is **`100Base-TX` only**), or firewall blocking UDP `50000–50002` / `20808`. | Use a `100Base-TX` auto-negotiating switch/direct link, verify **`ETH UP`** and IPv4 address (`169.254.x.x` or `${SP16_IP}`) on `utility.status` Tab 1, and confirm `STAGE_LOCK` / whitelist settings in `utility.proDjLink`. |
| **Pressing `POWER` returns to `bootmenu` after `20 s` instead of powering off** | `M1 uCOM` did not act on Standby ACK (`TX[0x67]`) within the 20 s timeout. | Sound is already muted and data is synced; save `<USB>/livesp16.log` for bug reporting and power off from stock OS or rear power switch safely once at `bootmenu`. |
