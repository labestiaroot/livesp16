#!/usr/bin/env bash
# Boots the unit build (scripts/unit-build.sh first) for a few seconds under qemu-arm in the toolchain container with the
# djs1000-emulator's hardware shim (SP-16 or DJS-1000 profile) preloaded: the codec PCMs, the panel's SPI link and its deck
# link stand in for the board. It turns an encoder, taps USB STOP, hits pad 4 and touches MIXER on the screen through
# the deck link, slides on the touch strip, then presses POWER; it checks the log: the panel link answers, the
# controls and the strip arrive, the audio loop ran without xruns, POWER saved and handed the standby to the boot menu
# (the receipt in BOOTMENU_STANDBY_READY, exit status 76; app/StandbyHandoff.h) and the app quit cleanly.
# The shim emulates an X display, not the frame buffer: the app draws into an override-redirect window on an Xvfb
# whose screen is saved as build/emu-smoke[-djs1000]/screen.xwd before the quit.
#
#   scripts/emu-smoke.sh <djs1000-emulator checkout> [seconds] [toolchain image]
#   EMU_UNIT=djs1000 selects the DJS-1000 profile and requires a DJS-capable build.
#   EMU_APP_ARGS="--audio_inputs=-1 …" adds arguments to the app's command line.
#   SP16_BUILD_ROOT overrides the build root (defaults to $HOME/builds/livesp16 when running under /mnt/c/).
#
# The emulator checkout is mounted read-only; only its shim/djsdev.c is compiled (against the sysroot's glibc 2.13).
# No firmware is needed. The run log is saved alongside the screenshot.
set -euo pipefail
emu=$(cd "${1:?usage: scripts/emu-smoke.sh <djs1000-emulator checkout> [seconds] [image]}" && pwd)
secs=${2:-20}
image=${3:-sp16-toolchain:v2-gcc13}
root=$(cd "$(dirname "$0")/.." && pwd)
if [ -n "${SP16_BUILD_ROOT:-}" ]; then
  build_root="${SP16_BUILD_ROOT%/}"
  case "$build_root" in
    */livesp16) build_base="$build_root" ;;
    *) build_base="${build_root}/livesp16" ;;
  esac
elif [[ "$root" == /mnt/c/* ]]; then
  build_base="${HOME}/builds/livesp16"
else
  build_base="$root/build"
fi
unit_build="$build_base/unit-armel"
test -x "$unit_build/src/app/livesp16" || { echo "no unit build: run scripts/unit-build.sh first" >&2; exit 1; }
test -f "$emu/shim/djsdev.c" || { echo "no shim/djsdev.c in $emu" >&2; exit 1; }
unit=${EMU_UNIT:-sp16}
case "$unit" in
  sp16) profile=1; usb_stop="tap 5 6"; main_pcm="ak4458audio,0"; out="$build_base/emu-smoke" ;;
  djs1000) profile=0; usb_stop="tap 1 0"; main_pcm="ak4452audio,1"; out="$build_base/emu-smoke-djs1000" ;;
  *) echo "EMU_UNIT must be sp16 or djs1000" >&2; exit 2 ;;
esac
mkdir -p "$out"
docker_args=(
  --rm
  -v "$root":/w:ro
  -v "$emu":/emu:ro
  -v "$out":/out
  -e SECS="$secs"
  -e APP_ARGS="${EMU_APP_ARGS:-}"
  -e HOST_UID="$(id -u)"
  -e HOST_GID="$(id -g)"
  -e UNIT="$unit"
  -e PROFILE="$profile"
  -e USB_STOP="$usb_stop"
)
if [ "$build_base" != "$root/build" ]; then
  docker_args+=(
    -v "$unit_build":/unit-build:ro
    -e UNIT_BIN=/unit-build/src/app/livesp16
  )
fi
docker run "${docker_args[@]}" "$image" bash -ec '
  trap "chown -R \$HOST_UID:\$HOST_GID /out" EXIT
  SYS=/opt/sp16/sysroot; L=$SYS/lib/arm-linux-gnueabi
  arm-linux-gnueabi-gcc -O2 -fPIC -shared -nostdlib -DDJSDEV_SP16="$PROFILE" -mfloat-abi=softfp -marm -o /out/libdjsdev.so \
    /emu/shim/djsdev.c "$L/libdl.so.2" "$L/libc.so.6" "$L/libpthread.so.0"
  mkdir -p /root/data /mnt/emmc /media/usb1 /tmp/bootmenu-power
  command -v Xvfb >/dev/null || { echo "Rebuild the toolchain image with Xvfb for the emulator smoke test" >&2; exit 1; }
  rm -f /out/screen.xwd /out/Xvfb_screen0
  Xvfb :77 -screen 0 800x480x24 -nolisten tcp -fbdir /out >/out/xvfb.log 2>&1 &
  for _ in $(seq 1 50); do [ -e /tmp/.X11-unix/X77 ] && break; sleep 0.1; done
  export DISPLAY=:77
  (
    fd3_open=0
    cleanup_inputs() {
      if [ "$fd3_open" -eq 1 ]; then
        exec 3>&- 3<&- 2>/dev/null || true
      fi
    }
    trap cleanup_inputs EXIT
    # Wait until the app has received a panel frame before turning the selector.
    for _ in $(seq 1 100); do
      if grep -q "/dev/subucom_spi0.1: reply #1" /out/run.log 2>/dev/null; then
        exec 3<>/dev/tcp/127.0.0.1/7310
        fd3_open=1
        break
      fi
      sleep 0.1
    done
    if [ "$fd3_open" -eq 0 ]; then
      echo "emu-smoke: timed out waiting for panel reply #1" >&2
      exit 1
    fi
    cat <&3 >/dev/null & # the link streams the lamps and the sound: a client that does not read is dropped
    reader_pid=$!
    for c in "enc 0 3" "$USB_STOP" "pad 3 900 400" "pad 3 0 0" "touch 1 617 52" "touch 0 617 52" "strip 40" "strip 90" \
      "strip -1"; do printf "%s\n" "$c" >&3; sleep 1; done
    sleep 1; cp /out/Xvfb_screen0 /out/screen.xwd
    printf "tap 5 4\n" >&3 # POWER (byte 5 bit 4, held 150 ms): the app saves, writes the receipt, quits
    kill "$reader_pid" 2>/dev/null || true
    wait "$reader_pid" 2>/dev/null || true
  ) &
  inputs=$!
  cd /tmp
  app_args=()
  if [ -n "${APP_ARGS:-}" ]; then
    read -r -a app_args <<< "$APP_ARGS"
  fi
  app_status=0
  qemu-arm -L "$SYS" -E LD_PRELOAD=/out/libdjsdev.so -E BOOTMENU_UNIT="$UNIT" \
    -E BOOTMENU_STANDBY_READY=/tmp/bootmenu-power/ready \
    "${UNIT_BIN:-/w/build/unit-armel/src/app/livesp16}" --run_seconds="$SECS" --power_key=high --display=x11 \
    --log_level=debug "${app_args[@]}" >/out/run.log 2>&1 || app_status=$?
  if [ "$app_status" -ne 76 ]; then
    kill "$inputs" 2>/dev/null || true
    echo "livesp16 exited with status $app_status (expected 76 for standby)" >&2
    cat /out/run.log >&2
    if [ "$app_status" -ne 0 ]; then exit "$app_status"; fi
    exit 1
  fi
  if ! wait "$inputs"; then
    echo "Smoke input sequence failed" >&2
    cat /out/run.log >&2
    exit 1
  fi
  echo "exit status $app_status" >>/out/run.log
  test -f /tmp/bootmenu-power/ready && echo "the standby receipt exists" >>/out/run.log
  rm -f /out/Xvfb_screen0'
log="$out/run.log"
status=0
check() { if grep -qE "$2" "$log"; then echo "ok    $1"; else echo "FAIL  $1"; status=1; fi; }
check "the panel link answers"          '/dev/subucom_spi0.1: reply #1'
check "a render surface on the X display" 'Imx6Platform|display X11 800x480'
check "the MAIN PCM opens"             "snd_pcm_open\(hw:$main_pcm, playback\) -> null = 0"
check "the PHONES PCM opens"           'snd_pcm_open\(hw:ak4452audio,0, playback\) -> null = 0'
check "an encoder turns"                'input: turn sel 3'
check "USB STOP is pressed"             'input: press usb.stop'
check "pad 4 is hit"                    'input: press pad.4 [0-9]+'
check "pad 4 is released"               'input: release pad.4'
check "the touch strip is touched"      'input: touch strip [0-9]+ \(source 3\)'
check "the touch strip is released"     'input: release strip [0-9]+ \(source 3\)'
check "POWER is pressed"                'POWER key: saving, then standby'
check "the standby is handed over"      'standby: everything written and checked'
check "the receipt is written"          'the standby receipt exists'
check "the audio loop ran, no xruns"    'audio: stopped after [1-9][0-9]* periods, 0 xruns'
check "the app quits for the standby"   'app: quit \(standby\)'
check "exit status 76 for the launcher" '^exit status 76$'
if [ -s "$out/screen.xwd" ]; then echo "ok    the screen was saved ($out/screen.xwd)"; else echo "FAIL  no screen"; status=1; fi
grep '^exit status' "$log" | grep -qv '^exit status 76$' && { echo "FAIL  $(grep '^exit status' "$log")"; status=1; }
exit $status
