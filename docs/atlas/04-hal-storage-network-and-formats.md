---
id: livesp16-atlas-04-hal-storage-network-formats
title: "LiveSP16 Atlas 04 — Hardware HAL Invariants, Storage Formats, Network Sync & Bootmenu Handoff"
version: "0.1.0"
parent: "./INDEX.md"
status: active
date: "2026-11-28"
clean_room_policy: "INV-FW-03"
---

# 04 — Hardware HAL Invariants, File Formats, Network & `bootmenu` Contract

> **Parent Atlas:** [`INDEX.md`](./INDEX.md) · **Previous:** [`03-ui-screens-and-workflows.md`](./03-ui-screens-and-workflows.md) · **Machine Index:** [`livesp16-atlas-index.json`](./livesp16-atlas-index.json)

---

## 1. Bare-Metal Hardware HAL Survival Invariants (`src/platform/imx6/`)

Every hardware-facing code path in `src/platform/imx6/` and `src/platform/common/` is audited against `sp16_safety_preflight` (`sp16-atlas` MCP) and QRT1001 / Megasonda `v4.0.0` silicon truth:

| Invariant ID | Target Device / Bus | Physical Hazard | LiveSP16 Enforced Implementation |
| :--- | :--- | :--- | :--- |
| **`H-05`** | `/dev/gpiodrv` (`GPIO` pins `{5, 93, 126, 133, 134}`) | `chardev_read()` calls `gpio_direction_input()`; reading pin `93` (`SABRESD_POWER_OFF`) **immediately cuts unit power**. | `AnalogBoard` (`src/platform/imx6/panel/AnalogBoard.h`) opens `/dev/gpiodrv` **write-only**, never calls `read()` on `kWriteOnlyPins{5, 93, 126, 133, 134}`, and serves diagnostics exclusively from `std::array<std::atomic<int8_t>, 5> shadowPins_` (`RAM SHADOW RO`). |
| **`INV-MS-BL`** | `/dev/backlight` (`ioctl 0x40047000UL`) | Writing `/sys/class/backlight/backlight/*` causes an immediate **Kernel Oops (`do_DataAbort`)**. | `Imx6Display::setBacklight()` (`RED-07`) opens `/dev/backlight` (`O_RDWR \| O_CLOEXEC`) and writes `5`-step table `{0x13, 0x2c, 0x5b, 0x9e, 0xf8}` to `IC7101 BD81A04EFV-M` (`PWM2_OUT`). Zero writes to `/sys/class/backlight/*`. |
| **`INV-MS-WDG`** | `/dev/watchdog` | Kernel enables `CONFIG_WATCHDOG_NOWAYOUT=y`; opening forces hard reboot if not fed. | **Zero** `open()` or `write()` references to `/dev/watchdog` anywhere in `projects/livesp16/src/`. |
| **`DSI-DEADLOCK`** | `SSI1` (`ak4458audio,0`), `SSI2` (`ak4452audio,0`), `SSI3` (`ak4452audio,1`) | `snd_pcm_link()` or out-of-order teardown freezes kernel (`imx-ssi.c:384`). | `AlsaOutput` opens `SSI2` master first, `SSI3` + `LINE IN` **unlinked** in one process, and executes teardown strictly in **`SSI3 -> SSI2 -> SSI1`** order (`RED-03`/`RED-09`). |
| **`TOUCH-TS0`** | `/dev/subucom_spi0.1` (`ECSPI1 CS1`, `M2 uCOM IC8008`) | No I2C touch controller and no `/dev/input/ts0` exist (`ERR-01`). | `PanelCodec` decodes 4-wire resistive `DSX1128` coordinates from `RX[0x2c..0x2f]`, enforces `3`/`4`-frame stability (`touchJumpMax = 48`), reads `/root/data/*touchcalibration` RO with fallback `940/72/87/866`, and persists user calibration to USB (`TCH-03`). |
| **`POWER-RX5`** | `/dev/subucom_spi0.1` (`RX[5] bit 4`, `TX[102..103]`) | Power button is **`RX[5] bit 4` active-LOW** (NOT `RX[62]` HardMute echo). | `PanelDecoder::takePowerPress()` debounces active-LOW `RX[5] bit 4`; shutdown executes `TX[102]` (`0x66` HardMute) -> `AlsaOutput::stop()` -> `/dev/fb0` reset -> `sync()` -> `TX[103]` (`0x67` Standby ACK) + all lamps dark. |
| **`PNL-06`** | `/dev/subucom_spi0.1` (`RX[5] bit 6`) | Unclean USB stick pull risks FAT32 corruption during active recording. | `PanelDecoder::takeUsbStopEdge()` routes `USB STOP` to `Platform::unmountUsb()`, blocking unmount if recording (`ERR_USB_BUSY_RECORDING`), closing library handles, `sync()`, and clean `umount`. |
| **`SPI-LED-CLAMP`** | `/dev/subucom_spi0.1` (`TX[1..96]`) | Driving RGB LED channels `> 74` (e.g. `255`) overdrives front-panel LED bus. | `PanelLamps` and `SystemStatusScreen` LED sweep clamp every RGB channel strictly to **`0..74`**. |
| **`ABI-SOFTFP`** | `toolchain/cross.cmake`, `toolchain/check-glibc.sh` | Stock rootfs requires **`armel softfp <= GLIBC_2.13`** (`PT_INTERP = /lib/ld-linux.so.3`); mixing `armhf` or Vivante `-x11`/`-fb` crashes. | `APP_LINK_X11=OFF` device preset links `0` X11/GL `DT_NEEDED`, static `libstdc++`/`libgcc`, and passes `check-glibc.sh` (`BLD-03`: `0` `GLIBCXX_*`/`CXXABI_*`, `0` `Tag_ABI_VFP_args`). |

---

## 2. Storage, Project Codecs & Media File Formats (`src/services/`)

| Format / Extension | Subsystem & Source Files | Direction & Limits | Format Contract & Safety Hardening |
| :--- | :--- | :--- | :--- |
| **`.sixteen/`** (Native Bundle) | `NativeCodec` (`src/services/store/NativeCodec.h/.cpp`, `Migrations.h`, `MigrationV2..V5.cpp`, `AtomicWriter.cpp`) | Read / Write (**Schema `v5`**) | Directory bundle: `meta.json` (`format.name = "sixteen-project"`, `version = 5`, `samplePool`), `project.json` (16 scenes × 16 tracks, routing, FX, ribbon, MIDI, arrangement), sparse `patterns/scene-NN.json` (1-based), `samples/` (`Collect & Save`). Atomic staging via `AtomicWriter`; unknown future schema versions open read-only (`PRJ-052`); full `v1 -> v2 -> v3 -> v4 -> v5` migration chain (v5 adds SP-16 22 scales & `C0..B9` MIDI note clamp). |
| **`.prj` + `.wav.dat`** (Official SP-16) | `Sp16Import` (`src/services/interop/sp16/`) & `Sp16Export` (`src/services/interop/sp16export/`) | Read (always) / Write (flag `ext.interop.export`) | Decodes/encodes `"vltrgzip"` + zlib JUCE ValueTree (`ProjectData`) and `StepMatrix` track-major step records (`ParamIndexMap`). Lossless round-trip via `Extras` (`sp16.<Node>.<prop>`). Export enforces `44.1 kHz` WAV `<= 64 s`, builds into `<folder>.partial` and refuses writing directly onto an instrument disk (`isInstrumentDisk()`). |
| **`.zss`** (Zynthian Snapshot) | `ZssImporter` (`src/services/interop/ZssImporter.h/.cpp`) | Read-Only (`<= 4 MiB`, `<= 64` chains) | Maps Zynthian chains & `zs3` processors to `core::model::PluginTrack`, verifies `cpuTier` / `allowInRack64` against `ZynCatalog`, rewrites paths through `ZynthianPathResolver` (CWE-22 jail), and rejects malformed JSON / prototype pollution (`ERR_INVALID_ZSS_SNAPSHOT`). |
| **`.midnam`** (MIDI Name Doc) | `MidnamParser` (`src/services/plugin/MidnamParser.h/.cpp`) | Read-Only (`<= 1 MiB`, depth `<= 64`) | Hardened XML parser labeling `16`-pad drum banks (`SFZ-TR808`, `SFZ-TR909`, `AVL-Drumkits`, `Fabla-Generic`). Zero XXE, zero `<!ENTITY>` / DTD expansion, zero external DTD fetch, strict MIDI note bounds `[0..127]`. |
| **`.flac` / `.wav` / `.aif` / `.aiff` / `.aifc`** | `AudioFile` & `Decoder` (`src/services/library/AudioFile.h/.cpp`, `third_party/dr_libs/dr_flac.h`) | Read-Only (Decode on `Core 1` worker) | Custom bounds-checked RIFF WAVE (`PCM 8/16/24/32`, `F32/F64`, `WAVE_FORMAT_EXTENSIBLE`), AIFF/AIFC, and **`dr_flac` MIT single-header** `16`/`24`-bit FLAC (`DSP-03`, zero `libFLAC`, zero RT allocation). Corrupt/truncated files return `ERR_DECODE_FAILED` with `0` XRUNs. |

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
    Note over LIVE: On exit / SIGTERM / POWER:
    LIVE->>LIVE: HardMute TX[102] -> AlsaOutput::stop() -> fb0 memset(0) + FBIOPAN_DISPLAY(0,0)
    LIVE-->>BM: Exit process -> bootmenu regains display/panel (or M1 cuts power on Standby ACK)
```

### USB Stick Layout & Discovery Rules (`projects/bootmenu/docs/apps.md`)

- **Binary Eligibility:** 32-bit little-endian ARM EABI `armel` (`softfp <= GLIBC_2.13`) executable (or static `musl` ARM executable with no `PT_INTERP`). Optional encrypted app binaries use sector-CBC with the unit's `<unit-key-file>` decrypted strictly in volatile RAM by `bootmenu`.
- **Stick Paths:** `<stick>/livesp16`, `<stick>/apps/livesp16`, or folder app `<stick>/apps/livesp16/` (`app.ini` with optional `exe=` binary or POSIX `#!/bin/sh` launcher).
- **Embedded ELF Metadata (`.note.appinfo`, generated by `tools/gen-app-info.py`):** Owner `"APPINFO"`, type `1`, magic `"AINF"`, format `1`, header `128` bytes containing UTF-8 name (`48 B`), version (`24 B`), reverse-DNS ID `"org.livesp16.app"` (`40 B`), and `128×128` straight-alpha `RGBA8` icon pixels.
- **Runtime Environment Exported by `bootmenu`:**
  - `BOOTMENU_STICK`, `BOOTMENU_APP_DIR`, `BOOTMENU_APP_ID`, `BOOTMENU_UNIT` (`"sp16"` or `"djs1000"`).
  - Every `key=value` line in `<stick>/livesp16.conf` exported as `LIVESP16_<KEY>`.
  - `/root/data` bind-mounted to `<stick>/livesp16-data/` (**zero internal NAND writes**); binary copied to and executed from a RAM disk so accidental USB stick removal never crashes running code.
  - On exit (when not entering hardware Standby), `livesp16` resets `/dev/fb0` to page `0` (`yoffset = 0`, black), releases ALSA (`SSI3 -> SSI2 -> SSI1`) and `/dev/subucom_spi0.1`, allowing `bootmenu` to return cleanly to the menu without visual corruption.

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
