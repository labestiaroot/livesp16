# Release & Deployment Guide (`CD`)

`livesp16` ships with automated Continuous Delivery (`.github/workflows/ci.yml` + `.github/workflows/release.yml`) and one-command local deployment scripts (`scripts/deploy-sp16.ps1` and `scripts/deploy-sp16.sh`).

---

## 1. Automated `nightly` Channels (`main` = BASE & `two-layer` = Two-Layer)

Whenever a Pull Request is merged into `main` or `two-layer` and all blocking CI gates (`lint`, `clang-compile-gate`, desktop `build`, `bench`, `sdk`, `armel-build`, `armel-qemu`, `tsan`, `clang-tidy`, `relsan-build`, `relsan`, `diff-coverage`, `ci-gate`) pass:

1. The `publish-nightly` job packages the verified SP-16 `armel` binary (`livesp16`), archive tar/zip, `build-info.json` (with `"track": "base" | "twl"`), and `SHA256SUMS`.
2. It updates the corresponding rolling GitHub Pre-Release automatically:
   - **`main` (BASE track):** updates **`nightly`** (`livesp16-nightly-armel.*`). Deploy to **`livesp16`** or **`livesp16-dev`** (`-AsDev` / `--dev`).
   - **`two-layer` (Two-Layer track):** updates **`nightly-twl`** (`livesp16-nightly-twl-armel.*`). Deploy to **`livesp16-twl`** (`-Channel twl` / `--channel twl`) or **`livesp16-twl-dev`** (`-Channel twl -AsDev`).

Because `bootmenu` isolates each slot's persistence folder (`livesp16-data/`, `livesp16-dev-data/`, `livesp16-twl-data/`), both tracks run side-by-side on the same USB stick without overwriting projects or settings.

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
4. Merge those changes into `two-layer` (or `main` for Classic Base).

### Option A — Trigger via Git Tag (CLI)
```bash
git checkout two-layer && git pull
git tag v1.0.0
git push origin v1.0.0
```

### Option B — Trigger from the GitHub Web UI (No CLI needed)
1. Open the repository on GitHub -> **Actions** -> **release** -> **Run workflow**.
2. Enter `version` (for example `1.0.0` or `1.0.0-rc`).
3. Keep `draft` checked (recommended) to review the generated release notes and assets before clicking **Publish release** in the GitHub Releases page.

---

## 3. One-Command Deploy to the SP-16

Both scripts validate that the binary is a 32-bit little-endian ARM ELF (`EM_ARM`) and verify its `SHA256SUMS` hash before touching your USB stick or sending bytes over SSH.

### Windows PowerShell (`scripts/deploy-sp16.ps1`)

**A. Deploy `nightly` (BASE) or `nightly-twl` (Two-Layer) side-by-side to a FAT32 USB stick (auto-installs `bootmenu` `autoexec.bin` if missing):**
```powershell
# BASE track -> livesp16-dev slot
.\scripts\deploy-sp16.ps1 -Mode usb -Source nightly -AsDev -WithBootmenu -Eject

# Two-Layer track -> livesp16-twl slot (side-by-side on the same USB stick)
.\scripts\deploy-sp16.ps1 -Mode usb -Source nightly -Channel twl -WithBootmenu -Eject
```

**B. Deploy an official release to a specific USB drive:**
```powershell
.\scripts\deploy-sp16.ps1 -Mode usb -Source release -Channel twl -Tag v1.0.0 -Drive E: -Eject
```

**C. Deploy directly over Ethernet SSH (`bootmenu` Dropbear dev image, link-local `169.254.16.16`):**
```powershell
.\scripts\deploy-sp16.ps1 -Mode ssh -Source nightly -AsDev
.\scripts\deploy-sp16.ps1 -Mode ssh -Source nightly -Channel twl
```
*(Override the target IP with `-TargetHost <ip>` or `$env:SP16_IP`, and deploy a local Docker build with `-Source local`.)*

**D. Preview without writing anything (`-DryRun`):**
```powershell
.\scripts\deploy-sp16.ps1 -Mode ssh -Source nightly -AsDev -DryRun
```

### Linux / macOS / WSL (`scripts/deploy-sp16.sh`)

```bash
# USB stick mounted at /mnt/sp16-usb (BASE dev + Two-Layer side-by-side)
./scripts/deploy-sp16.sh --mode usb --source nightly --dev --usb-mount /mnt/sp16-usb --with-bootmenu
./scripts/deploy-sp16.sh --mode usb --source nightly --channel twl --usb-mount /mnt/sp16-usb

# Direct Ethernet SSH (`bootmenu ctl update`)
./scripts/deploy-sp16.sh --mode ssh --source nightly --dev
./scripts/deploy-sp16.sh --mode ssh --source nightly --channel twl

# Local cross-compiled binary
./scripts/deploy-sp16.sh --mode ssh --source local --dev
```

---

## 4. Safety Guarantees
- **Zero-Flash:** Writes only to the FAT32 USB stick (or streams over `bootmenu` `ctl update` to the USB stick via RAM); internal NAND/eMMC is never touched.
- **Atomic Writes:** USB copies write `<slot>.tmp`, verify the written SHA-256 hash on disk, and then replace `<slot>`.
- **Binary-Safe SSH Streaming:** `deploy-sp16.ps1` streams raw bytes directly through `System.Diagnostics.Process` (`StandardInput.BaseStream`), avoiding PowerShell pipeline text-encoding corruption.
