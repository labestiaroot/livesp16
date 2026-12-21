#!/usr/bin/env bash
# P1 exit check: the program boots, runs its UI loop and plays the diagnostic tone into a WAV file, which must hold
# 440 Hz at −18 dBFS on both MAIN channels.
#
#   scripts/smoke-boot.sh <path to livesp16> [extra settings…]
set -euo pipefail
exe=${1:?usage: scripts/smoke-boot.sh <livesp16> [settings…]}
shift
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
"$exe" --run_seconds=2 --audio_device="file:$out/boot.wav" --test_tone=440 --realtime=off --dbus_library=off --logind=0 "$@"
python3 -I - "$out/boot.wav" <<'PY'
import math, struct, sys, wave
w = wave.open(sys.argv[1])
ch, rate, n = w.getnchannels(), w.getframerate(), w.getnframes()
data = struct.unpack("<%dh" % (n * ch), w.readframes(n))
left, right = data[0::ch], data[1::ch]
steady = left[rate // 10:]  # after the 20 ms fade-in
if not steady:
    print(f"smoke-boot: steady slice empty (frames={n}, rate={rate})", file=sys.stderr)
    sys.exit(1)
peak = max(abs(x) for x in steady) / 32768
if peak <= 0:
    print("smoke-boot: silent audio (peak == 0)", file=sys.stderr)
    sys.exit(1)
crossings = sum(1 for a, b in zip(steady, steady[1:]) if a < 0 <= b)
freq = crossings * rate / len(steady)
db = 20 * math.log10(peak)
print(f"smoke-boot: {n} frames, {freq:.1f} Hz, {db:.2f} dBFS, L==R {left == right}")
ok = n >= rate * 1.8 and abs(freq - 440) < 2 and abs(db + 18.06) < 0.2 and left == right
sys.exit(0 if ok else 1)
PY
