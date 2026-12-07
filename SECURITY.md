# Security & Hardware-Safety Policy

## Zero-Flash Execution Model

**SP16:LIVE (`livesp16`)** operates under a strict **Zero-Flash** model on the Pioneer DJ TORAIZ SP-16:

- **No Internal Firmware Modification:** `livesp16` boots into volatile RAM from a FAT32 USB stick via `bootmenu` (`autoexec.bin`). It never writes to internal NAND flash (`/dev/mtd*`, `/dev/ubi*`), block devices (`/dev/mmcblk0*`), or the internal eMMC sample drive (`/mnt/emmc`, mounted read-only).
- **Isolated Stick Persistence:** Projects, settings, calibration, and shared CLAP plug-ins/presets live exclusively on the FAT32 USB stick (`livesp16-twl-data/`, `livesp16-data/`, `Plugins/`, `Presets/`) using atomic write-and-verify updates.
- **Stage Lock:** When launched on the instrument, network administration ports are disabled by default.

## Hardware-Safety Issues Count as Security Issues

Because `livesp16` runs directly on embedded Linux hardware (`i.MX6Quad`, `Linux 3.0.101`) with real audio DACs, an analog filter loop, SPI microcontrollers, and a power-control GPIO rail, **any defect that can damage hardware, corrupt user storage, or cause unsafe power/thermal behavior is treated as a security vulnerability**, including:

- Unintended writes to internal flash/eMMC or FAT32 filesystem corruption during standby/unmount
- Sudden power cuts or kernel panics/Oopses (for example unsafe `/dev/gpiodrv` reads, `/dev/watchdog` opens, `mlockall(MCL_FUTURE)` deadlocks, or unsafe `/sys/class/backlight/backlight*` access)
- Audio output hazards (unclamped full-scale spikes, Prophet-6 analog filter routing/gain faults, or missing denormal/NaN guards)
- Malformed project/sample/CLAP `.clap` binary parsing (arbitrary code execution, out-of-bounds memory corruption, or path traversal on untrusted USB media)

## Reporting a Vulnerability Privately

**Please do not report security or hardware-safety vulnerabilities in public GitHub issues or pull requests.**

Report them privately through **[GitHub Private Vulnerability Reporting](https://github.com/labestiaroot/livesp16/security/advisories/new)** on `labestiaroot/livesp16`.

Please include:
1. Affected track (`SP16:LIVE` / `two-layer` or `Classic Base` / `main`), commit/tag/nightly build, and `bootmenu` version
2. Platform (SP-16 hardware vs. Linux desktop)
3. Minimal reproduction steps or proof-of-concept file
4. Relevant `bootmenu.log` and `livesp16.log` excerpts (with any sensitive local details redacted)

We will acknowledge receipt, evaluate hardware/stage impact promptly, and coordinate a fix before public disclosure.
