#!/usr/bin/env bash
# Boots the unit build (scripts/unit-build.sh first) for a few seconds under qemu-arm in the toolchain container with the
# djs1000-emulator's hardware shim (its SP-16 profile) preloaded: the codec PCMs, the panel's SPI link and its deck
# link stand in for the board. It turns an encoder, taps USB STOP, hits pad 4 and touches MIXER on the screen through
# the deck link, slides on the touch strip, then presses POWER; it checks the log: the panel link answers, the
# controls and the strip arrive, the audio loop ran without xruns, POWER saved and answered with the standby flag and
# the app quit cleanly.
# The shim emulates an X display, not the frame buffer: the app draws into an override-redirect window on an Xvfb
# (installed in the container when missing) whose screen is saved as build/emu-smoke/screen.xwd before the quit.
#
#   scripts/emu-smoke.sh <djs1000-emulator checkout> [seconds] [toolchain image]
#   EMU_APP_ARGS="--audio_inputs=-1 …" adds arguments to the app's command line.
#
# The emulator checkout is mounted read-only; only its shim/djsdev.c is compiled (against the sysroot's glibc 2.13).
# No firmware is needed. The log is build/emu-smoke/run.log.
set -euo pipefail
emu=$(cd "${1:?usage: scripts/emu-smoke.sh <djs1000-emulator checkout> [seconds] [image]}" && pwd)
secs=${2:-20}
image=${3:-sp16-toolchain:v2-gcc13}
root=$(cd "$(dirname "$0")/.." && pwd)
test -x "$root/build/unit-armel/src/app/livesp16" || { echo "no unit build: run scripts/unit-build.sh first" >&2; exit 1; }
test -f "$emu/shim/djsdev.c" || { echo "no shim/djsdev.c in $emu" >&2; exit 1; }
out="$root/build/emu-smoke"
mkdir -p "$out"
docker run --rm -v "$root":/w:ro -v "$emu":/emu:ro -v "$out":/out -e SECS="$secs" -e APP_ARGS="${EMU_APP_ARGS:-}" -e HOST_UID="$(id -u)" \
  -e HOST_GID="$(id -g)" "$image" bash -ec '
  trap "chown -R \$HOST_UID:\$HOST_GID /out" EXIT
  SYS=/opt/sp16/sysroot; L=$SYS/lib/arm-linux-gnueabi
  arm-linux-gnueabi-gcc -O2 -fPIC -shared -nostdlib -DDJSDEV_SP16=1 -mfloat-abi=softfp -marm -o /out/libdjsdev.so \
    /emu/shim/djsdev.c "$L/libdl.so.2" "$L/libc.so.6" "$L/libpthread.so.0"
  mkdir -p /root/data /mnt/emmc /media/usb1
  command -v Xvfb >/dev/null || { apt-get update >/dev/null && apt-get install -y --no-install-recommends xvfb >/dev/null; }
  Xvfb :77 -screen 0 800x480x24 -nolisten tcp -fbdir /out >/out/xvfb.log 2>&1 &
  for _ in $(seq 1 50); do [ -e /tmp/.X11-unix/X77 ] && break; sleep 0.1; done
  export DISPLAY=:77
  (
    sleep 4
    exec 3<>/dev/tcp/127.0.0.1/7310
    cat <&3 >/dev/null & # the link streams the lamps and the sound: a client that does not read is dropped
    for c in "enc 0 3" "tap 5 6" "pad 3 900 400" "pad 3 0 0" "touch 1 617 52" "touch 0 617 52" "strip 40" "strip 90" \
      "strip -1"; do printf "%s\n" "$c" >&3; sleep 1; done
    sleep 1; cp /out/Xvfb_screen0 /out/screen.xwd
    printf "tap 5 4\n" >&3; sleep 2 # POWER (byte 5 bit 4, held 150 ms): the app saves, sets the standby flag, quits
  ) &
  cd /tmp
  qemu-arm -L $SYS -E LD_PRELOAD=/out/libdjsdev.so /w/build/unit-armel/src/app/livesp16 --run_seconds="$SECS" \
    --log_level=debug $APP_ARGS >/out/run.log 2>&1 || echo "exit status $?" >>/out/run.log
  rm -f /out/Xvfb_screen0'
log="$out/run.log"
status=0
check() { if grep -qE "$2" "$log"; then echo "ok    $1"; else echo "FAIL  $1"; status=1; fi; }
check "the panel link answers"          '/dev/subucom_spi0.1: reply #1'
check "a render surface on the X display" 'Imx6Platform|display X11 800x480'
check "the codec PCMs open"             'snd_pcm_open\(hw:ak4458audio,0, playback\) -> null = 0'
check "an encoder turns"                'input: turn sel 3'
check "USB STOP is pressed"             'input: press usb.stop'
check "pad 4 is hit"                    'input: press pad.4 [0-9]+'
check "pad 4 is released"               'input: release pad.4'
check "the touch strip is touched"      'input: touch strip [0-9]+ \(source 3\)'
check "the touch strip is released"     'input: release strip [0-9]+ \(source 3\)'
check "POWER is pressed"                'POWER key: saving, then standby'
check "the standby flag is sent"        'power: standby: outputs muted, files synced'
check "the audio loop ran, no xruns"    'audio: stopped after [1-9][0-9]* periods, 0 xruns'
check "the app quits cleanly"           'app: quit \(done\)'
if [ -s "$out/screen.xwd" ]; then echo "ok    the screen was saved ($out/screen.xwd)"; else echo "FAIL  no screen"; status=1; fi
grep -q '^exit status' "$log" && { echo "FAIL  $(grep '^exit status' "$log")"; status=1; }
exit $status
