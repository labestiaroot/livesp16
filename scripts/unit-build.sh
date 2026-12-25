#!/usr/bin/env bash
# Builds the SP-16 application (APP_PLATFORM=imx6, preset unit-armel: armel/softfp NEON, glibc 2.13, Release, no tests)
# in the toolchain container and checks that it needs no glibc symbol newer than 2.13. The binary is
# build/unit-armel/src/app/livesp16 (with debug info); the stripped copy for the stick is
# deliverables/unit-armel/livesp16 (cmake/Deliverables.cmake). Running it needs the unit (or the emulator), not qemu
# alone.
#
#   scripts/unit-build.sh [toolchain image] [-jN]      defaults: sp16-toolchain:v2-gcc13, -j4
#   Env: SP16_BUILD_ROOT (out-of-tree build root; defaults to $HOME/builds/livesp16 when running under /mnt/c/)
set -euo pipefail
image=${1:-sp16-toolchain:v2-gcc13}
jobs=${2:--j4}
root=$(cd "$(dirname "$0")/.." && pwd)
host_build_dir=""
if [ -n "${SP16_BUILD_ROOT:-}" ]; then
  build_root="${SP16_BUILD_ROOT%/}"
  case "$build_root" in
    */livesp16) host_build_dir="${build_root}/unit-armel" ;;
    *) host_build_dir="${build_root}/livesp16/unit-armel" ;;
  esac
elif [[ "$root" == /mnt/c/* ]]; then
  host_build_dir="${HOME}/builds/livesp16/unit-armel"
fi
docker_args=(
  --rm
  -v "$root":/w
  -w /w
  -e HOST_UID="$(id -u)"
  -e HOST_GID="$(id -g)"
  -e JOBS="$jobs"
)
if [ -n "$host_build_dir" ]; then
  mkdir -p "$host_build_dir"
  docker_args+=(
    -v "$host_build_dir":/b
    -e UNIT_BUILD_DIR=/b
  )
fi
docker run "${docker_args[@]}" "$image" sh -ec '
  build_dir="${UNIT_BUILD_DIR:-build/unit-armel}"
  if [ "$build_dir" = "build/unit-armel" ]; then
    trap "chown -R \$HOST_UID:\$HOST_GID build/unit-armel deliverables 2>/dev/null || true" EXIT
    cmake --preset unit-armel >/dev/null
    cmake --build --preset unit-armel -- $JOBS
  else
    trap "chown -R \$HOST_UID:\$HOST_GID \"\$build_dir\" 2>/dev/null || true" EXIT
    cmake --preset unit-armel -B "$build_dir" -DAPP_DELIVERABLES_DIR="$build_dir/deliverables/unit-armel" >/dev/null
    cmake --build "$build_dir" -- $JOBS
  fi
  sh toolchain/check-glibc.sh "$build_dir/src/app/livesp16"'
