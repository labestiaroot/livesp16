#!/bin/sh
# Bare-metal / Zynthian Oram launcher (ADR-024 §5.1).
# Resolves LV2_PATH and <PREFIX>_ZYN_DATA_DIR deterministically without mandatory
# unshare -m (Linux 3.0.101 has no namespaces), performs zero NAND writes, and
# enforces STAGE_LOCK by default.
set -eu

here=$(cd "$(dirname "$0")/.." && pwd)
if command -v python3 >/dev/null 2>&1 && [ -f "$here/tools/identity.py" ]; then
    eval "$(python3 "$here/tools/identity.py" --shell)"
else
    self_base=$(basename "$0")
    PROJECT_NAME=${APP_NAME:-${self_base%-launch.sh}}
    PROJECT_ENV_PREFIX=$(printf '%s' "$PROJECT_NAME" | tr '[:lower:]-' '[:upper:]_')
fi

pfx=$PROJECT_ENV_PREFIX
eval "bin=\${${pfx}_BIN:-\${APP_BIN:-$here/out/armel/$PROJECT_NAME}}"
eval "usb_root=\${${pfx}_USB_ROOT:-\${APP_USB_ROOT:-/media/usb1/sda1}}"
eval "stage_dir=\${${pfx}_STAGE_DIR:-\${APP_STAGE_DIR:-/tmp/$PROJECT_NAME-run}}"
eval "zyn_data=\${${pfx}_ZYN_DATA_DIR:-$usb_root/zynthian-data}"
eval "stage_lock=\${${pfx}_STAGE_LOCK:-1}"
eval "conf_file=\${${pfx}_CONF:-$usb_root/$PROJECT_NAME-data/$PROJECT_NAME/$PROJECT_NAME.conf}"
eval "use_guardian=\${${pfx}_GUARDIAN:-1}"

mkdir -p "$stage_dir"

export LV2_PATH="${LV2_PATH:-$usb_root/plugins/lv2:$usb_root/zynthian-data/presets/lv2}"
export FB_MULTI_BUFFER="${FB_MULTI_BUFFER:-2}"
eval "export ${pfx}_ZYN_DATA_DIR=\$zyn_data"
eval "export ${pfx}_STAGE_LOCK=\$stage_lock"
eval "export ${pfx}_CONF=\$conf_file"
eval "export ${pfx}_STAGE_DIR=\$stage_dir"

if [ "$stage_lock" = "1" ]; then
    eval "export ${pfx}_ADMIN_PORTS=0"
fi

if [ ! -x "$bin" ]; then
    echo "launch: executable not found: $bin" >&2
    exit 1
fi

# Probe mount-namespace support without failing on Linux 3.0.101 (EINVAL/ENOSYS).
use_unshare=0
if command -v unshare >/dev/null 2>&1 && unshare -m true 2>/dev/null; then
    use_unshare=1
fi

guardian="$here/scripts/sp16-guardian.sh"
if [ "$use_guardian" = "1" ] && [ -x "$guardian" ]; then
    runner=$guardian
else
    runner=""
fi

if [ "$use_unshare" = "1" ] && [ -d "$zyn_data" ] && [ -d /zynthian/zynthian-data ]; then
    if [ -n "$runner" ]; then
        exec unshare -m sh -c 'mount --bind "$1" /zynthian/zynthian-data && mount -o remount,ro,bind /zynthian/zynthian-data && shift && exec "$@"' _ "$zyn_data" "$runner" "$bin" "$@"
    fi
    exec unshare -m sh -c 'mount --bind "$1" /zynthian/zynthian-data && mount -o remount,ro,bind /zynthian/zynthian-data && shift && exec "$@"' _ "$zyn_data" "$bin" "$@"
fi

if [ -n "$runner" ]; then
    exec "$runner" "$bin" "$@"
fi

exec "$bin" "$@"
