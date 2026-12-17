#!/usr/bin/env bash
# Builds the headless platform for the unit's ABI (ARMv7 armel/softfp NEON, glibc 2.13) in the toolchain container,
# checks that no binary needs a glibc symbol newer than 2.13, and runs every unit test and a 1 s boot under qemu-arm
# with the sysroot's own glibc. The kernel is the host's, so kernel-version specifics (3.0.101) are not covered.
#
#   scripts/armel-check.sh [toolchain image]      default: sp16-toolchain:v2-gcc13
set -euo pipefail
image=${1:-sp16-toolchain:v2-gcc13}
root=$(cd "$(dirname "$0")/.." && pwd)

docker_args=(
  --rm
  -v "$root":/w
  -w /w
  -e HOST_UID="$(id -u)"
  -e HOST_GID="$(id -g)"
)

if [ -n "${CCACHE_HOST_DIR:-}" ]; then
  mkdir -p "$CCACHE_HOST_DIR"
  docker_args+=(
    -v "$CCACHE_HOST_DIR":/ccache
    -e CCACHE_DIR=/ccache
    -e CCACHE_BASEDIR=/w
    -e CCACHE_NOHASHDIR=1
    -e CCACHE_COMPILERCHECK=content
    -e CCACHE_MAXSIZE=1G
  )
fi

docker run "${docker_args[@]}" "$image" bash -euo pipefail -c '
  cleanup() {
    chown -R "$HOST_UID:$HOST_GID" build/armel-headless ${CCACHE_DIR:+/ccache} 2>/dev/null || true
  }
  trap cleanup EXIT
  ulimit -c 0 # the crash-isolation tests crash a probe on purpose: no qemu core files in the tree

  ccache_cmake_args=()
  if [ -n "${CCACHE_DIR:-}" ]; then
    ccache_cmake_args=(-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
  fi

  cmake --preset armel-headless "${ccache_cmake_args[@]}" >/dev/null
  cmake --build --preset armel-headless
  if [ -n "${CCACHE_DIR:-}" ]; then
    ccache -s
  fi

  sh toolchain/check-glibc.sh build/armel-headless/src/app/livesp16 build/armel-headless/tests/tests_*[!.cmake] \
    build/armel-headless/tests/golden/tests_golden
  command -v qemu-arm >/dev/null || { apt-get update >/dev/null && apt-get install -y --no-install-recommends qemu-user >/dev/null; } # images before v2

  status=0
  # The CLAP scanner tests spawn the probe as a child: under qemu-user it runs through the emulator.
  export LIVESP16_QEMU=$(command -v qemu-arm) LIVESP16_QEMU_SYSROOT=/opt/sp16/sysroot

  # tests_golden runs every committed golden case bit-exact (parity) on the NEON build.
  tests=()
  for t in build/armel-headless/tests/tests_* build/armel-headless/tests/golden/tests_golden; do
    case "$t" in *.cmake) continue ;; esac
    [ -x "$t" ] || continue
    tests+=("$t")
  done

  run_pid=$$
  export ARMEL_RUN_PID="$run_pid"
  if [ "${#tests[@]}" -gt 0 ]; then
    printf "%s\0" "${tests[@]}" | xargs -0 -n 1 -P "$(nproc)" bash -c '\''
      set -uo pipefail
      ulimit -c 0
      t="$1"
      name="$(basename "$t")"
      log="/tmp/armel-out.${name}.${ARMEL_RUN_PID}.txt"
      rc_file="/tmp/armel-rc.${name}.${ARMEL_RUN_PID}.txt"
      qemu-arm -L /opt/sp16/sysroot "$t" >"$log" 2>&1
      rc=$?
      echo "$rc" >"$rc_file"
      exit 0
    '\'' _ || status=1

    for t in "${tests[@]}"; do
      name="$(basename "$t")"
      log="/tmp/armel-out.${name}.${run_pid}.txt"
      rc_file="/tmp/armel-rc.${name}.${run_pid}.txt"
      rc=1
      if [ -f "$rc_file" ]; then
        rc="$(cat "$rc_file")"
      fi
      if [ "$rc" -eq 0 ] && summary="$(grep -E "^(All tests passed|test cases:)" "$log" 2>/dev/null)"; then
        printf "%-48s %s\n" "$t" "$(printf "%s\n" "$summary" | head -n 1)"
      else
        status=1
        printf "%-48s FAIL (rc=%s)\n" "$t" "$rc"
        [ -f "$log" ] && cat "$log"
      fi
      rm -f "$log" "$rc_file"
    done
  fi

  qemu-arm -L /opt/sp16/sysroot build/armel-headless/src/app/livesp16 --run_seconds=1 --audio_device=null | tail -1
  # Project open/save under emulation (not the A9 timing: the unit measures that, HIL), the round trip on the ABI.
  qemu-arm -L /opt/sp16/sysroot build/armel-headless/tests/bench_project 1 /tmp/bench || status=1
  # The FX and engine benches on the ABI (smoke: timings under qemu are relative only; the unit enforces, HIL).
  for b in bench_fx bench_engine; do
    qemu-arm -L /opt/sp16/sysroot "build/armel-headless/tests/$b" 0 "/tmp/bench/$b" >"/tmp/$b.txt" 2>&1 || { status=1; cat "/tmp/$b.txt"; }
    printf "%-48s %s lines\n" "$b" "$(grep -c "^BENCH " "/tmp/$b.txt" || true)"
  done
  exit "$status"
'
