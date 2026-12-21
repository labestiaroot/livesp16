#!/usr/bin/env bash
# Regenerates the documentation media (docs/media/) from the running program:
#
#   1. builds the demo generator and the capture driver (headless, Release) into $BUILD_DIR;
#   2. synthesises the demo sample kit (tools/demo/synth-samples.py: sines, noise, FM — no third-party audio);
#   3. writes the techno demo project into a fresh data folder (tools/demo/make-demo-project.cpp) as its resume
#      project — the desktop app opens the same folder with `livesp16 --data_dir=<folder>`;
#   4. runs the app's own GUI, engine and document offscreen through the capture scripts (tools/media/*.capture),
#      which press the panel controls and tap the screen as a user does, writing the GUI's frames (PPM);
#   5. composes the PNGs, the hero GIF, the banner, the social preview, the logo and the icon drafts
#      (tools/media/compose-media.py, Python 3 + Pillow).
#
#   scripts/capture-docs-media.sh
#
# Environment: BUILD_DIR (default build/docs-media), JOBS (default 4), SKIP_BUILD=1 (reuse the binaries),
# SKIP_COMPOSE=1 (stop after the raw frames in $BUILD_DIR/raw), PYTHON (default python3; needs Pillow for step 5).
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "$root"
build=${BUILD_DIR:-build/docs-media}
jobs=${JOBS:-4}
python=${PYTHON:-python3}
data="$build/demo-data"
raw="$build/raw"

if [[ "${SKIP_BUILD:-0}" != 1 ]]; then
    cmake -S . -B "$build" -G Ninja -DAPP_PLATFORM=headless -DCMAKE_BUILD_TYPE=Release -DAPP_BUILD_TESTS=OFF
    cmake --build "$build" -j "$jobs" --target sp16live-demo-project sp16live-media-capture
fi

rm -rf "$data" "$raw"
mkdir -p "$data/Samples/SP16LIVE Demo" "$raw"
"$python" tools/demo/synth-samples.py "$data/Samples/SP16LIVE Demo"
"$build/tools/sp16live-demo-project" "$data"

capture() { # <script> <size>
    "$build/tools/sp16live-media-capture" --data "$data" --resources resources --script "tools/media/$1" \
        --out "$raw" --size "$2"
}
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
