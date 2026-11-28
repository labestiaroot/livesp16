#!/usr/bin/env bash
# Builds the SP-16 application (APP_PLATFORM=imx6, preset unit-armel: armel/softfp NEON, glibc 2.13, Release, no tests)
# in the toolchain container and checks that it needs no glibc symbol newer than 2.13. The binary is
# build/unit-armel/src/app/livesp16 (with debug info); the stripped copy for the stick is
# deliverables/unit-armel/livesp16 (cmake/Deliverables.cmake). Running it needs the unit (or the emulator), not qemu
# alone.
#
#   scripts/unit-build.sh [toolchain image] [-jN]      defaults: sp16-toolchain:v2-gcc13, -j4
set -euo pipefail
image=${1:-sp16-toolchain:v2-gcc13}
jobs=${2:--j4}
root=$(cd "$(dirname "$0")/.." && pwd)
docker run --rm -v "$root":/w -w /w -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" -e JOBS="$jobs" "$image" sh -ec '
  trap "chown -R \$HOST_UID:\$HOST_GID build/unit-armel deliverables 2>/dev/null || true" EXIT
  cmake --preset unit-armel >/dev/null
  cmake --build --preset unit-armel -- $JOBS
  sh toolchain/check-glibc.sh build/unit-armel/src/app/livesp16'
