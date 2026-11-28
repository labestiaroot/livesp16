#!/bin/sh
# Userspace guardian supervisor (non-RT SCHED_OTHER, zero NAND writes).
# Supervises the DAW process by PID in userspace; never opens hardware watchdog devices.
set -eu

if [ $# -lt 1 ]; then
    echo "usage: sp16-guardian.sh <executable> [args...]" >&2
    exit 2
fi

bin=$1
shift

app_base=$(basename "$bin")
pfx=$(printf '%s' "$app_base" | tr '[:lower:]-' '[:upper:]_')
eval "stage_dir=\${${pfx}_STAGE_DIR:-\${APP_STAGE_DIR:-/tmp/$app_base-run}}"
eval "max_restarts=\${${pfx}_MAX_RESTARTS:-\${APP_MAX_RESTARTS:-5}}"
eval "window_sec=\${${pfx}_RESTART_WINDOW:-\${APP_RESTART_WINDOW:-30}}"
log_file="$stage_dir/guardian.log"
mkdir -p "$stage_dir"

log_msg() {
    ts=$(date '+%Y-%m-%dT%H:%M:%S' 2>/dev/null || echo "0")
    if [ -f "$log_file" ]; then
        size=$(wc -c < "$log_file" 2>/dev/null || echo 0)
        if [ "$size" -gt 65536 ]; then
            : > "$log_file"
        fi
    fi
    printf '[%s] sp16-guardian: %s\n' "$ts" "$1" >> "$log_file"
}

child_pid=""
stopping=0

handle_term() {
    stopping=1
    if [ -n "$child_pid" ] && kill -0 "$child_pid" 2>/dev/null; then
        kill -TERM "$child_pid" 2>/dev/null || true
        wait "$child_pid" 2>/dev/null || true
    fi
    exit 0
}

trap handle_term TERM INT

# Ensure guardian monitor itself stays non-RT at lower scheduling priority.
renice 10 $$ >/dev/null 2>&1 || true

restarts=0
window_start=$(date +%s 2>/dev/null || echo 0)

while :; do
    if [ "$stopping" = "1" ]; then
        exit 0
    fi

    "$bin" "$@" &
    child_pid=$!

    rc=0
    wait "$child_pid" || rc=$?
    child_pid=""

    # Clean exit (0) or hardware standby request (9): exit without respawning.
    if [ "$rc" -eq 0 ] || [ "$rc" -eq 9 ] || [ "$stopping" = "1" ]; then
        log_msg "clean exit rc=$rc"
        exit "$rc"
    fi

    now=$(date +%s 2>/dev/null || echo 0)
    elapsed=$((now - window_start))
    if [ "$elapsed" -ge "$window_sec" ]; then
        window_start=$now
        restarts=0
    fi

    restarts=$((restarts + 1))
    log_msg "unexpected exit rc=$rc (restart $restarts/$max_restarts)"

    if [ "$restarts" -gt "$max_restarts" ]; then
        log_msg "crash loop limit exceeded; aborting respawn"
        exit "$rc"
    fi

    sleep 1
done
