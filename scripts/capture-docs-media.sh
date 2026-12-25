#!/usr/bin/env bash
# Regenerates the documentation media (docs/media/) or the full 800x480 UI audit sheets from the running program:
#
#   1. builds the demo generator, capture driver, and (in --audit-sheets mode) UI sheet renderer into $BUILD_DIR;
#   2. synthesises the demo sample kit (tools/demo/synth-samples.py: sines, noise, FM — no third-party audio);
#   3. writes the techno demo project into a fresh data folder (tools/demo/make-demo-project.cpp) as its resume
#      project — the desktop app opens the same folder with `livesp16 --data_dir=<folder>`;
#   4. runs the app's own GUI, engine and document offscreen through the capture scripts (tools/media/*.capture);
#   5. composes docs/media/ (tools/media/compose-media.py) or 12 audit contact sheets (tools/media/build-ui-audit-sheets.py).
#
#   scripts/capture-docs-media.sh [--audit-sheets] [--audit-out <dir>]
#
# Environment: BUILD_DIR (default $SP16_BUILD_ROOT/docs-media, $HOME/builds/livesp16/docs-media on /mnt/c/, or build/docs-media),
# SP16_BUILD_ROOT, JOBS (default 4), SKIP_BUILD=1 (reuse the binaries),
# SKIP_COMPOSE=1 (stop after the raw frames in $BUILD_DIR/raw), PYTHON (default python3),
# AUDIT_SHEETS=1 (same as --audit-sheets), AUDIT_OUT (default $BUILD_DIR/sheets).
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "$root"
if [ -n "${BUILD_DIR:-}" ]; then
    build="$BUILD_DIR"
elif [ -n "${SP16_BUILD_ROOT:-}" ]; then
    build_root="${SP16_BUILD_ROOT%/}"
    case "$build_root" in
        */livesp16) build="${build_root}/docs-media" ;;
        *) build="${build_root}/livesp16/docs-media" ;;
    esac
elif [[ "$root" == /mnt/c/* ]]; then
    build="${HOME}/builds/livesp16/docs-media"
else
    build="build/docs-media"
fi
jobs=${JOBS:-4}
python=${PYTHON:-python3}
audit_sheets=${AUDIT_SHEETS:-0}
audit_out=${AUDIT_OUT:-$build/sheets}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --audit-sheets)
            audit_sheets=1
            shift
            ;;
        --audit-out)
            audit_out="$2"
            shift 2
            ;;
        -h|--help)
            echo "usage: scripts/capture-docs-media.sh [--audit-sheets] [--audit-out <dir>]"
            exit 0
            ;;
        *)
            echo "capture-docs-media: unknown option: $1" >&2
            exit 2
            ;;
    esac
done

data="$build/demo-data"
raw="$build/raw"

if [[ "${SKIP_BUILD:-0}" != 1 ]]; then
    cmake -S . -B "$build" -G Ninja -DAPP_PLATFORM=headless -DCMAKE_BUILD_TYPE=Release -DAPP_BUILD_TESTS=OFF
    if [[ "$audit_sheets" == 1 ]]; then
        cmake --build "$build" -j "$jobs" --target sp16live-demo-project sp16live-media-capture sp16live-ui-sheet
    else
        cmake --build "$build" -j "$jobs" --target sp16live-demo-project sp16live-media-capture
    fi
fi

rm -rf "$data" "$raw"
mkdir -p "$data/Samples/SP16LIVE Demo" "$raw"
"$python" tools/demo/synth-samples.py "$data/Samples/SP16LIVE Demo"
"$build/tools/sp16live-demo-project" "$data"

capture() { # <script> <size>
    "$build/tools/sp16live-media-capture" --data "$data" --resources resources --script "tools/media/$1" \
        --out "$raw" --size "$2"
}

if [[ "$audit_sheets" == 1 ]]; then
    capture all-screens-and-bars.capture 800x480
    "$build/tools/sp16live-ui-sheet" --resources resources --out "$raw" --size 800x480
    if [[ "${SKIP_COMPOSE:-0}" == 1 ]]; then
        echo "capture-docs-media: raw frames in $raw"
        exit 0
    fi
    "$python" tools/media/build-ui-audit-sheets.py \
        --raw "$raw" \
        --capture tools/media/all-screens-and-bars.capture \
        --catalog "$raw/catalog.json" \
        --out "$audit_out"
    exit 0
fi

capture stills.capture 1280x768
# The hero animation at the unit's own 800 x 480 (a fresh copy of the data: the stills run changed the selection).
rm -rf "$data/System/autosave"
"$build/tools/sp16live-demo-project" "$data" > /dev/null
capture hero.capture 800x480

if [[ "${SKIP_COMPOSE:-0}" == 1 ]]; then
    echo "capture-docs-media: raw frames in $raw"
    exit 0
fi
"$python" tools/media/compose-media.py --raw "$raw" --out docs/media
