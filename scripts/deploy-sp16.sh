#!/usr/bin/env bash
# One-command deployment of Live Sixteen (livesp16) to a mounted FAT32 USB stick
# or directly over Ethernet SSH via bootmenu `ctl update`.
set -euo pipefail

MODE=""
SOURCE="nightly"
CHANNEL="base"
TAG=""
RUN_ID=""
BRANCH="main"
BRANCH_EXPLICIT=0
REPO="labestiaroot/livesp16"
BOOTMENU_REPO="labestiaroot/bootmenu"
LOCAL_PATH=""
SLOT="livesp16"
SLOT_EXPLICIT=0
AS_DEV=0
USB_MOUNT=""
WITH_BOOTMENU=0
TARGET_HOST="${SP16_IP:-169.254.16.16}"
SSH_USER="root"
SSH_KEY=""
DRY_RUN=0

usage() {
  cat <<'EOF'
Usage: scripts/deploy-sp16.sh --mode <usb|ssh> [options]

Options:
  --mode <usb|ssh>        Required: target FAT32 USB mount or bootmenu SSH (`ctl update`)
  --source <kind>         nightly (default) | release | artifact | local
  --channel <base|twl>    Track channel for nightly/artifact/slot defaults (default: base)
  --tag <vX.Y.Z>          Release tag when --source release (default: latest stable release)
  --run-id <id>           CI run ID when --source artifact (default: latest green ci.yml on --branch)
  --branch <name>         Branch for --source artifact (default: main, or two-layer when --channel twl)
  --repo <owner/name>     GitHub repository (default: labestiaroot/livesp16)
  --local-path <path>     Local binary when --source local (default: deliverables/unit-armel/livesp16)
  --slot <name>           Binary filename on USB / bootmenu ID (default: livesp16, or livesp16-twl for --channel twl)
  --dev                   Shortcut for --slot livesp16-dev (or livesp16-twl-dev for --channel twl)
  --usb-mount <dir>       Mounted FAT32 USB directory (required for --mode usb)
  --with-bootmenu         Install bootmenu autoexec.bin from labestiaroot/bootmenu if missing on USB
  --host <ip>             SP-16 IP for --mode ssh (default: $SP16_IP or 169.254.16.16)
  --user <name>           SSH user (default: root)
  --ssh-key <path>        SSH private key path
  --dry-run               Validate binary/checksums and print planned action without writing/sending
  -h, --help              Show this help
EOF
}

require_opt_val() {
  if [ "$1" -lt 2 ]; then
    echo "Error: $2 requires a value." >&2
    exit 2
  fi
}

while [ $# -gt 0 ]; do
  case "$1" in
    --mode) require_opt_val $# "$1"; MODE="$2"; shift 2 ;;
    --source) require_opt_val $# "$1"; SOURCE="$2"; shift 2 ;;
    --channel) require_opt_val $# "$1"; CHANNEL="$2"; shift 2 ;;
    --tag) require_opt_val $# "$1"; TAG="$2"; shift 2 ;;
    --run-id) require_opt_val $# "$1"; RUN_ID="$2"; shift 2 ;;
    --branch) require_opt_val $# "$1"; BRANCH="$2"; BRANCH_EXPLICIT=1; shift 2 ;;
    --repo) require_opt_val $# "$1"; REPO="$2"; shift 2 ;;
    --bootmenu-repo) require_opt_val $# "$1"; BOOTMENU_REPO="$2"; shift 2 ;;
    --local-path) require_opt_val $# "$1"; LOCAL_PATH="$2"; shift 2 ;;
    --slot) require_opt_val $# "$1"; SLOT="$2"; SLOT_EXPLICIT=1; shift 2 ;;
    --dev) AS_DEV=1; shift ;;
    --usb-mount) require_opt_val $# "$1"; USB_MOUNT="$2"; shift 2 ;;
    --with-bootmenu) WITH_BOOTMENU=1; shift ;;
    --host) require_opt_val $# "$1"; TARGET_HOST="$2"; shift 2 ;;
    --user) require_opt_val $# "$1"; SSH_USER="$2"; shift 2 ;;
    --ssh-key) require_opt_val $# "$1"; SSH_KEY="$2"; shift 2 ;;
    --dry-run) DRY_RUN=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
done

case "$MODE" in
  usb|ssh) ;;
  *) echo "Error: --mode usb|ssh is required." >&2; usage >&2; exit 2 ;;
esac

case "$SOURCE" in
  nightly|release|artifact|local) ;;
  *) echo "Error: invalid --source '$SOURCE'." >&2; exit 2 ;;
esac

case "$CHANNEL" in
  base|twl) ;;
  *) echo "Error: invalid --channel '$CHANNEL' (expected base or twl)." >&2; exit 2 ;;
esac

NIGHTLY_TAG="nightly"
if [ "$CHANNEL" = "twl" ]; then
  NIGHTLY_TAG="nightly-twl"
  if [ "$BRANCH_EXPLICIT" -eq 0 ]; then
    BRANCH="two-layer"
  fi
fi

if [ "$AS_DEV" -eq 1 ]; then
  if [ "$CHANNEL" = "twl" ]; then
    SLOT="livesp16-twl-dev"
  else
    SLOT="livesp16-dev"
  fi
elif [ "$CHANNEL" = "twl" ] && [ "$SLOT_EXPLICIT" -eq 0 ]; then
  SLOT="livesp16-twl"
fi

if [ "$SLOT" = "." ] || [ "$SLOT" = ".." ] || [[ "$SLOT" == *..* ]] || [[ "$SLOT" == -* ]] || ! echo "$SLOT" | grep -Eq '^[A-Za-z0-9._-]+$'; then
  echo "Error: invalid --slot '$SLOT'." >&2
  exit 2
fi

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
STAGE_DIR="$(mktemp -d)"
trap 'rm -rf "$STAGE_DIR"' EXIT

require_cmd() {
  command -v "$1" >/dev/null 2>&1 || { echo "Error: '$1' is required on PATH." >&2; exit 1; }
}

verify_armel_elf() {
  local bin="$1"
  [ -f "$bin" ] || { echo "Error: binary not found: $bin" >&2; exit 1; }
  python3 - "$bin" <<'PY'
import pathlib
import struct
import sys

p = pathlib.Path(sys.argv[1])
data = p.read_bytes()
if len(data) < 65536:
    sys.exit(f"Error: {p} is too small ({len(data)} bytes) to be livesp16.")
if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
    sys.exit(f"Error: {p} is not a 32-bit little-endian ELF.")
e_machine = struct.unpack("<H", data[18:20])[0]
if e_machine != 40:
    sys.exit(f"Error: {p} is not an ARM ELF (e_machine={e_machine}, expected 40).")
PY
}

verify_sha256_manifest() {
  local sums_file="$1"
  local target_name="$2"
  local actual_file="$3"
  python3 - "$sums_file" "$target_name" "$actual_file" <<'PY'
import hashlib
import pathlib
import re
import sys

sums_path = pathlib.Path(sys.argv[1])
target_name = sys.argv[2]
actual_path = pathlib.Path(sys.argv[3])

expected = None
for line in sums_path.read_text(encoding="utf-8").splitlines():
    m = re.match(r"^\s*([0-9a-fA-F]{64})\s+\*?(.+?)\s*$", line)
    if m and pathlib.Path(m.group(2).strip()).name == target_name:
        expected = m.group(1).lower()
        break
if not expected:
    sys.exit(f"Error: '{target_name}' missing from {sums_path}")
actual = hashlib.sha256(actual_path.read_bytes()).hexdigest().lower()
if actual != expected:
    sys.exit(f"Error: SHA-256 mismatch for {target_name}: expected {expected}, got {actual}")
print(actual)
PY
}

BINARY_PATH=""
VERIFIED_SHA=""

case "$SOURCE" in
  local)
    BINARY_PATH="${LOCAL_PATH:-$REPO_ROOT/deliverables/unit-armel/livesp16}"
    echo "[deploy] Using local binary: $BINARY_PATH"
    ;;
  nightly)
    require_cmd gh
    echo "[deploy] Downloading '$NIGHTLY_TAG' pre-release from $REPO ..."
    gh release download "$NIGHTLY_TAG" --repo "$REPO" --pattern "livesp16" --pattern "SHA256SUMS" --dir "$STAGE_DIR" --clobber
    BINARY_PATH="$STAGE_DIR/livesp16"
    VERIFIED_SHA="$(verify_sha256_manifest "$STAGE_DIR/SHA256SUMS" "livesp16" "$BINARY_PATH")"
    ;;
  release)
    require_cmd gh
    resolved_tag="$TAG"
    if [ -z "$resolved_tag" ]; then
      resolved_tag="$(gh release list --repo "$REPO" --limit 20 --json tagName,isPrerelease,isDraft \
        --jq '[.[] | select(.isPrerelease == false and .isDraft == false)][0].tagName // empty')"
      [ -n "$resolved_tag" ] || { echo "Error: no stable release found on $REPO. Use --source nightly or --tag." >&2; exit 1; }
    fi
    echo "[deploy] Downloading release '$resolved_tag' from $REPO ..."
    gh release download "$resolved_tag" --repo "$REPO" --pattern "livesp16" --pattern "SHA256SUMS" --dir "$STAGE_DIR" --clobber
    BINARY_PATH="$STAGE_DIR/livesp16"
    VERIFIED_SHA="$(verify_sha256_manifest "$STAGE_DIR/SHA256SUMS" "livesp16" "$BINARY_PATH")"
    ;;
  artifact)
    require_cmd gh
    resolved_run="$RUN_ID"
    if [ -z "$resolved_run" ]; then
      resolved_run="$(gh run list --repo "$REPO" --workflow ci.yml --branch "$BRANCH" --status success --limit 1 --json databaseId --jq '.[0].databaseId // empty')"
      [ -n "$resolved_run" ] || { echo "Error: no successful ci.yml run found on branch '$BRANCH'." >&2; exit 1; }
    fi
    echo "[deploy] Downloading 'armel-binary' artifact from run $resolved_run ($REPO) ..."
    gh run download "$resolved_run" --repo "$REPO" --name armel-binary --dir "$STAGE_DIR"
    BINARY_PATH="$STAGE_DIR/livesp16"
    ;;
esac

require_cmd python3
verify_armel_elf "$BINARY_PATH"
if [ -n "$VERIFIED_SHA" ]; then
  SOURCE_SHA="$VERIFIED_SHA"
else
  SOURCE_SHA="$(sha256sum "$BINARY_PATH" | awk '{print $1}')"
fi
echo "[preflight] OK: ARM32 LE ELF ($BINARY_PATH), SHA-256: $SOURCE_SHA"

if [ "$MODE" = "usb" ]; then
  [ -n "$USB_MOUNT" ] || { echo "Error: --usb-mount <dir> is required in --mode usb." >&2; exit 2; }
  [ -d "$USB_MOUNT" ] || { echo "Error: USB mount directory not found: $USB_MOUNT" >&2; exit 1; }
  DEST_PATH="$USB_MOUNT/$SLOT"
  TMP_PATH="$USB_MOUNT/$SLOT.tmp"

  if [ "$WITH_BOOTMENU" -eq 1 ] && [ ! -f "$USB_MOUNT/autoexec.bin" ]; then
    if [ "$DRY_RUN" -eq 1 ]; then
      echo "[DRY-RUN] autoexec.bin missing in $USB_MOUNT; would install latest release from $BOOTMENU_REPO"
    else
      require_cmd gh
      mkdir -p "$STAGE_DIR/bootmenu"
      bm_tag="$(gh release view --repo "$BOOTMENU_REPO" --json tagName --jq '.tagName')"
      gh release download "$bm_tag" --repo "$BOOTMENU_REPO" --pattern "autoexec.bin" --pattern "SHA256SUMS" --dir "$STAGE_DIR/bootmenu" --clobber
      bm_sha="$(verify_sha256_manifest "$STAGE_DIR/bootmenu/SHA256SUMS" "autoexec.bin" "$STAGE_DIR/bootmenu/autoexec.bin")"
      cp "$STAGE_DIR/bootmenu/autoexec.bin" "$USB_MOUNT/autoexec.bin.tmp"
      sync
      actual_bm_sha="$(sha256sum "$USB_MOUNT/autoexec.bin.tmp" | awk '{print $1}')"
      [ "$actual_bm_sha" = "$bm_sha" ] || { rm -f "$USB_MOUNT/autoexec.bin.tmp"; echo "Error: autoexec.bin USB write verification failed." >&2; exit 1; }
      mv -f "$USB_MOUNT/autoexec.bin.tmp" "$USB_MOUNT/autoexec.bin"
      sync
      echo "[bootmenu] Installed $USB_MOUNT/autoexec.bin (SHA-256: $bm_sha)"
    fi
  fi

  if [ "$DRY_RUN" -eq 1 ]; then
    echo "[DRY-RUN] Would write '$BINARY_PATH' atomically to '$DEST_PATH' (SHA-256: $SOURCE_SHA)."
    exit 0
  fi

  cp "$BINARY_PATH" "$TMP_PATH"
  sync
  WRITTEN_SHA="$(sha256sum "$TMP_PATH" | awk '{print $1}')"
  if [ "$WRITTEN_SHA" != "$SOURCE_SHA" ]; then
    rm -f "$TMP_PATH"
    echo "Error: USB write verification failed! Expected $SOURCE_SHA, got $WRITTEN_SHA." >&2
    exit 1
  fi
  mv -f "$TMP_PATH" "$DEST_PATH"
  sync
  echo "[usb] Deployed '$DEST_PATH' (verified SHA-256: $WRITTEN_SHA)."
else
  require_cmd ssh
  SSH_ARGS=(-o BatchMode=yes -o ConnectTimeout=5)
  if [ -n "$SSH_KEY" ]; then
    SSH_ARGS+=(-i "$SSH_KEY")
  fi
  REMOTE="$SSH_USER@$TARGET_HOST"

  if [ "$DRY_RUN" -eq 1 ]; then
    echo "[DRY-RUN] Would stream '$BINARY_PATH' (SHA-256: $SOURCE_SHA) via: ssh ${SSH_ARGS[*]} $REMOTE \"ctl update $SLOT\""
    exit 0
  fi

  ssh "${SSH_ARGS[@]}" "$REMOTE" "ctl status"
  ssh "${SSH_ARGS[@]}" "$REMOTE" "ctl update $SLOT" < "$BINARY_PATH"
  ssh "${SSH_ARGS[@]}" "$REMOTE" "ctl status && ctl log 15"
fi
