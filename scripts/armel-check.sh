#!/usr/bin/env bash
# Builds the headless platform for the unit's ABI (ARMv7 armel/softfp NEON, glibc 2.13) in the toolchain container,
# checks that no binary needs a glibc symbol newer than 2.13, and runs every unit test and a 1 s boot under qemu-arm
# with the sysroot's own glibc. The kernel is the host's, so kernel-version specifics (3.0.101) are not covered.
#
#   scripts/armel-check.sh [toolchain image]
#   scripts/armel-check.sh [--build-only|--test-only] [--image <image>] [--shard <k>/<n>]
#   Env: SP16_TOOLCHAIN_IMAGE, SP16_BUILD_ROOT, CCACHE_HOST_DIR, ARMEL_MODE (all|build-only|test-only),
#        ARMEL_SHARD_INDEX (1-based), ARMEL_SHARD_TOTAL
set -euo pipefail

mode="${ARMEL_MODE:-all}"
image="${SP16_TOOLCHAIN_IMAGE:-sp16-toolchain:v2-gcc13}"
shard_index="${ARMEL_SHARD_INDEX:-1}"
shard_total="${ARMEL_SHARD_TOTAL:-1}"
positional_image=""

while [ "$#" -gt 0 ]; do
  case "$1" in
    --build-only)
      mode="build-only"
      shift
      ;;
    --test-only)
      mode="test-only"
      shift
      ;;
    --image)
      image="${2:?missing value for --image}"
      shift 2
      ;;
    --shard)
      shard_spec="${2:?missing value for --shard}"
      shard_index="${shard_spec%%/*}"
      shard_total="${shard_spec##*/}"
      shift 2
      ;;
    -h|--help)
      sed -n '2,9p' "$0"
      exit 0
      ;;
    *)
      if [ -z "$positional_image" ]; then
        positional_image="$1"
        shift
      else
        echo "armel-check: unexpected argument: $1" >&2
        exit 2
      fi
      ;;
  esac
done

if [ -n "$positional_image" ]; then
  image="$positional_image"
fi

if ! [[ "$shard_index" =~ ^[0-9]+$ ]] || ! [[ "$shard_total" =~ ^[0-9]+$ ]] ||
   [ "$shard_total" -lt 1 ] || [ "$shard_index" -lt 1 ] || [ "$shard_index" -gt "$shard_total" ]; then
  echo "armel-check: invalid shard ${shard_index}/${shard_total}" >&2
  exit 2
fi

root=$(cd "$(dirname "$0")/.." && pwd)

host_build_dir=""
if [ -n "${SP16_BUILD_ROOT:-}" ]; then
  build_root="${SP16_BUILD_ROOT%/}"
  case "$build_root" in
    */livesp16) host_build_dir="${build_root}/armel-headless" ;;
    *) host_build_dir="${build_root}/livesp16/armel-headless" ;;
  esac
elif [[ "$root" == /mnt/c/* ]]; then
  host_build_dir="${HOME}/builds/livesp16/armel-headless"
fi

docker_args=(
  --rm
  -v "$root":/w
  -w /w
  -e HOST_UID="$(id -u)"
  -e HOST_GID="$(id -g)"
  -e ARMEL_MODE="$mode"
  -e ARMEL_SHARD_INDEX="$shard_index"
  -e ARMEL_SHARD_TOTAL="$shard_total"
)

if [ -n "$host_build_dir" ]; then
  mkdir -p "$host_build_dir"
  docker_args+=(
    -v "$host_build_dir":/b
    -e ARMEL_BUILD_DIR=/b
  )
fi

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
  build_dir="${ARMEL_BUILD_DIR:-build/armel-headless}"
  cleanup() {
    chown -R "$HOST_UID:$HOST_GID" "$build_dir" ${CCACHE_DIR:+/ccache} 2>/dev/null || true
  }
  trap cleanup EXIT
  ulimit -c 0 # the crash-isolation tests crash a probe on purpose: no qemu core files in the tree

  if [ "$ARMEL_MODE" != "test-only" ]; then
    ccache_cmake_args=()
    if [ -n "${CCACHE_DIR:-}" ]; then
      ccache_cmake_args=(-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
    fi

    if [ "$build_dir" = "build/armel-headless" ]; then
      cmake --preset armel-headless "${ccache_cmake_args[@]}" >/dev/null
      cmake --build --preset armel-headless
    else
      cmake --preset armel-headless -B "$build_dir" -DAPP_DELIVERABLES_DIR="$build_dir/deliverables/armel-headless" "${ccache_cmake_args[@]}" >/dev/null
      cmake --build "$build_dir"
    fi
    if [ -n "${CCACHE_DIR:-}" ]; then
      ccache -s
    fi

    glibc_bins=("$build_dir/src/app/livesp16")
    for t in "$build_dir"/tests/tests_* "$build_dir/tests/golden/tests_golden"; do
      case "$t" in *.cmake) continue ;; esac
      [ -f "$t" ] && [ -x "$t" ] || continue
      glibc_bins+=("$t")
    done
    sh toolchain/check-glibc.sh "${glibc_bins[@]}"
  fi

  if [ "$ARMEL_MODE" = "build-only" ]; then
    exit 0
  fi

  qemu_bin="$(command -v qemu-arm 2>/dev/null || command -v qemu-arm-static 2>/dev/null || true)"
  if [ -z "$qemu_bin" ]; then
    apt-get update >/dev/null && apt-get install -y --no-install-recommends qemu-user >/dev/null # images before v2
    qemu_bin="$(command -v qemu-arm 2>/dev/null || command -v qemu-arm-static 2>/dev/null)"
  fi

  status=0
  # The CLAP scanner tests spawn the probe as a child: under qemu-user it runs through the emulator.
  export LIVESP16_QEMU="$qemu_bin" LIVESP16_QEMU_SYSROOT=/opt/sp16/sysroot

  # tests_golden runs every committed golden case bit-exact (parity) on the NEON build.
  all_tests=()
  for t in "$build_dir"/tests/tests_* "$build_dir/tests/golden/tests_golden"; do
    case "$t" in *.cmake) continue ;; esac
    [ -f "$t" ] && [ -x "$t" ] || continue
    all_tests+=("$t")
  done

  tests=()
  for i in "${!all_tests[@]}"; do
    if [ $(( i % ARMEL_SHARD_TOTAL )) -eq $(( ARMEL_SHARD_INDEX - 1 )) ]; then
      tests+=("${all_tests[$i]}")
    fi
  done

  echo "armel-check: shard ${ARMEL_SHARD_INDEX}/${ARMEL_SHARD_TOTAL} running ${#tests[@]}/${#all_tests[@]} test binaries"

  run_pid=$$
  export ARMEL_RUN_PID="$run_pid"
  export ARMEL_QEMU_BIN="$qemu_bin"
  if [ "${#tests[@]}" -gt 0 ]; then
    printf "%s\0" "${tests[@]}" | xargs -0 -n 1 -P "$(nproc)" bash -c '\''
      set -uo pipefail
      ulimit -c 0
      t="$1"
      name="$(basename "$t")"
      log="/tmp/armel-out.${name}.${ARMEL_RUN_PID}.txt"
      rc_file="/tmp/armel-rc.${name}.${ARMEL_RUN_PID}.txt"
      "$ARMEL_QEMU_BIN" -L /opt/sp16/sysroot "$t" >"$log" 2>&1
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

  if [ "$ARMEL_SHARD_INDEX" -eq 1 ]; then
    mkdir -p /tmp/bench
    "$qemu_bin" -L /opt/sp16/sysroot "$build_dir/src/app/livesp16" --run_seconds=1 --audio_device=null | tail -1
    # Project open/save under emulation (not the A9 timing: the unit measures that, HIL), the round trip on the ABI.
    "$qemu_bin" -L /opt/sp16/sysroot "$build_dir/tests/bench_project" 1 /tmp/bench || status=1
    # The FX and engine benches on the ABI (smoke: timings under qemu are relative only; the unit enforces, HIL).
    for b in bench_fx bench_engine; do
      "$qemu_bin" -L /opt/sp16/sysroot "$build_dir/tests/$b" 0 "/tmp/bench/$b" >"/tmp/$b.txt" 2>&1 || { status=1; cat "/tmp/$b.txt"; }
      printf "%-48s %s lines\n" "$b" "$(grep -c "^BENCH " "/tmp/$b.txt" || true)"
    done
  fi
  exit "$status"
'
