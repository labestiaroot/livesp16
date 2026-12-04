# Release & Deployment Guide (`CD`)

`livesp16` ships with automated Continuous Delivery (`.github/workflows/ci.yml` + `.github/workflows/release.yml`) and one-command local deployment scripts (`scripts/deploy-sp16.ps1` and `scripts/deploy-sp16.sh`).

---

## 1. Automated `nightly` Channel (Every Merge to `main`)

Whenever a Pull Request is merged into `main` and all CI gates (`lint`, desktop `build`, `bench`, `sdk`, `armel`) pass:

1. The `publish-nightly` job packages the verified SP-16 `armel` binary (`livesp16`), `livesp16-nightly-armel.tar.gz`, `livesp16-nightly-armel.zip`, `build-info.json`, and `SHA256SUMS`.
2. It updates the rolling **`nightly`** Pre-Release on GitHub Releases automatically.

To test the latest `nightly` build on your SP-16 without touching your stable `livesp16` slot, deploy it as **`livesp16-dev`** (`-AsDev` / `--dev`): `bootmenu` gives `livesp16-dev` its own row and its own `livesp16-dev-data/` directory.

---

## 2. Cutting an Official Versioned Release (`vX.Y.Z`)

`.github/workflows/release.yml` validates version consistency across `CMakeLists.txt` and `CHANGELOG.md`, cross-compiles `unit-armel` + runs `armel-headless` QEMU parity tests, builds the Linux desktop `AppDir` tarball, generates `SHA256SUMS`, and creates the GitHub Release.

### Checklist before releasing
1. Update `project(livesp16 VERSION X.Y.Z ...)` in `CMakeLists.txt`.
2. Move entries in `CHANGELOG.md` from `## [Unreleased]` into `## [X.Y.Z] - YYYY-MM-DD`.
3. Verify locally before pushing:
   ```bash
   python3 tools/release/check-release.py --verify X.Y.Z
   ```
4. Merge those changes into `main`.

### Option A — Trigger via Git Tag (CLI)
```bash
git checkout main && git pull
git tag v0.1.0
git push origin v0.1.0
```

### Option B — Trigger from the GitHub Web UI (No CLI needed)
1. Open the repository on GitHub -> **Actions** -> **release** -> **Run workflow**.
2. Enter `version` (for example `0.1.0` or `0.1.0-rc.1`).
3. Keep `draft` checked (recommended) to review the generated release notes and assets before clicking **Publish release** in the GitHub Releases page.

---

## 3. One-Command Deploy to the SP-16

Both scripts validate that the binary is a 32-bit little-endian ARM ELF (`EM_ARM`) and verify its `SHA256SUMS` hash before touching your USB stick or sending bytes over SSH.

### Windows PowerShell (`scripts/deploy-sp16.ps1`)

**A. Deploy `nightly` to a FAT32 USB stick (safe side-by-side slot `livesp16-dev`, auto-installs `bootmenu` `autoexec.bin` if missing):**
```powershell
.\scripts\deploy-sp16.ps1 -Mode usb -Source nightly -AsDev -WithBootmenu -Eject
```

**B. Deploy an official release to a specific USB drive:**
```powershell
.\scripts\deploy-sp16.ps1 -Mode usb -Source release -Tag v0.1.0 -Drive E: -Eject
```

**C. Deploy directly over Ethernet SSH (`bootmenu` Dropbear dev image, link-local `169.254.16.16`):**
```powershell
.\scripts\deploy-sp16.ps1 -Mode ssh -Source nightly -AsDev
```
*(Override the target IP with `-TargetHost <ip>` or `$env:SP16_IP`, and deploy a local Docker build with `-Source local`.)*

**D. Preview without writing anything (`-DryRun`):**
```powershell
.\scripts\deploy-sp16.ps1 -Mode ssh -Source nightly -AsDev -DryRun
```

### Linux / macOS / WSL (`scripts/deploy-sp16.sh`)

```bash
# USB stick mounted at /mnt/sp16-usb
./scripts/deploy-sp16.sh --mode usb --source nightly --dev --usb-mount /mnt/sp16-usb --with-bootmenu

# Direct Ethernet SSH (`bootmenu ctl update`)
./scripts/deploy-sp16.sh --mode ssh --source nightly --dev

# Local cross-compiled binary
./scripts/deploy-sp16.sh --mode ssh --source local --dev
```

---

## 4. Safety Guarantees
- **Zero-Flash:** Writes only to the FAT32 USB stick (or streams over `bootmenu` `ctl update` to the USB stick via RAM); internal NAND/eMMC is never touched.
- **Atomic Writes:** USB copies write `<slot>.tmp`, verify the written SHA-256 hash on disk, and then replace `<slot>`.
- **Binary-Safe SSH Streaming:** `deploy-sp16.ps1` streams raw bytes directly through `System.Diagnostics.Process` (`StandardInput.BaseStream`), avoiding PowerShell pipeline text-encoding corruption.
