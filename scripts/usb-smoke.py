#!/usr/bin/env python3
"""Boot SP16:LIVE from an emulated USB stick and check all 16 pads."""

import argparse
import math
import os
from pathlib import Path
import shlex
import socket
import struct
import subprocess
import sys
import tempfile
import time
import wave

RATE = 44100
FREQUENCIES = [300 + 100 * pad for pad in range(16)]


def make_samples(data):
    samples = data / "Samples"
    samples.mkdir(parents=True)
    frame_count = RATE // 5
    for pad, hz in enumerate(FREQUENCIES, 1):
        frames = (int(12000 * math.sin(math.tau * hz * i / RATE)) for i in range(frame_count))
        with wave.open(str(samples / f"pad-{pad}.wav"), "wb") as signal:
            signal.setparams((1, 2, RATE, 0, "NONE", "not compressed"))
            signal.writeframes(struct.pack(f"<{frame_count}h", *frames))


def identify(sound, channel):
    # Find the hit anywhere in the capture, then measure its first 50 ms.
    samples = sound[channel::2]
    onset = next((i for i, sample in enumerate(samples) if abs(sample) > 0.005), len(samples))
    window = samples[onset:onset + RATE // 20]
    if len(window) != RATE // 20:
        raise RuntimeError("No audible sample on MAIN")
    crossings = sum(a <= 0 < b for a, b in zip(window, window[1:], strict=False))
    measured = crossings * 20
    closest = min(FREQUENCIES, key=lambda hz: abs(hz - measured))
    if abs(closest - measured) > 25:
        raise RuntimeError(f"Unexpected tone on MAIN ({measured} Hz)")
    return closest


def check_headphone_level(session, save_wav, out):
    captures = []
    for level in (256, 1023):
        session.send(f"word 0x5c {level}")
        session.pump(0.25)
        main, phones = session.record_both(0.65, lambda: session.pad(0, hold=0.08))
        save_wav(str(out / f"phones-{level}.wav"), phones)
        # Use MAIN as a reference so a gain change on both outputs fails.
        main_peak = max(map(abs, main), default=0.0)
        phones_peak = max(map(abs, phones), default=0.0)
        if main_peak <= 0.005 or phones_peak <= 0.0005:
            raise RuntimeError(f"Missing MAIN or PHONES signal at headphone level {level}")
        captures.append((main_peak, phones_peak))
    (main_low, phones_low), (main_high, phones_high) = captures
    if not 0.9 <= main_high / main_low <= 1.1 or phones_high / phones_low < 4:
        raise RuntimeError("Headphone knob did not change PHONES independently of MAIN")
    print("Headphone knob adjusts PHONES while MAIN stays steady", flush=True)


def command(emu, script):
    code, output = emu.sh(script)
    if code:
        raise RuntimeError(output.strip() or f"Emulator command exited with status {code}")
    return output


def wait_for_project(emu, log, runner_log):
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        contents = command(emu, f"[ ! -f {log} ] || cat {log}")
        if "doc: resumed /root/data/livesp16/Projects/USB smoke.sixteen" in contents:
            return
        runner = command(emu, f"[ ! -f {runner_log} ] || cat {runner_log}")
        if "could not redirect /root/data" in runner:
            raise RuntimeError("Boot menu could not redirect data. Use the emulator's user-namespace backend.")
        if "runner: livesp16 exited" in contents or "runner: livesp16 exited" in runner:
            raise RuntimeError("livesp16 exited before resuming the generated USB project. See the saved logs.")
        time.sleep(0.5)
    raise RuntimeError("Timed out waiting for livesp16 to resume the generated USB project")


def run(args, start, Session, save_wav, data):
    port = 7300 + args.slot
    os.environ.update(DJS_SLOT=str(args.slot), DJS_PORT=str(port))
    emu = start.Emulator(None, port, unit=args.unit)
    emu.manage_bench = False
    q = shlex.quote
    # Reserve a new home. Never replace the contents of an existing slot.
    emu.prelude += "unset DJS_USB\n"
    if emu.starting():
        raise RuntimeError(f"Slot {args.slot} already has a running session")
    try:
        connection = socket.create_connection(("127.0.0.1", port), timeout=0.25)
    except OSError:
        pass
    else:
        connection.close()
        raise RuntimeError(f"Port {port} is already in use")
    home = command(emu, 'mkdir -p "$(dirname "$DJS_HOME")" && mkdir "$DJS_HOME" && printf "%s" "$DJS_HOME"')
    stick = q(home + "/usb")
    log = q(home + "/usb/bootmenu.log")
    runner_log = q(home + "/root/tmp/bootmenu/run.log")
    print(f"USB smoke slot {args.slot}: {home}", flush=True)

    command(emu, f"""
set -e
mkdir {stick}
cp {q(str(args.bootmenu))} {stick}/autoexec.bin
cp {q(str(args.binary))} {stick}/livesp16
chmod +x {stick}/livesp16
mkdir {stick}/livesp16-data
cp -R {q(str(data))} {stick}/livesp16-data/livesp16
printf 'default=livesp16\\ntimeout=1\\nssh=0\\n' > {stick}/bootmenu.conf
: > {log}
""")
    started = False
    try:
        emu.start()
        started = True
        wait_for_project(emu, log, runner_log)
        session = Session(port=port)
        try:
            if args.unit == "sp16":
                session.out(0)
            for pad, expected in enumerate(FREQUENCIES):
                sound = session.record(0.65, lambda pad=pad: session.pad(pad, hold=0.08))
                save_wav(str(args.out / f"pad-{pad + 1}.wav"), sound)
                actual = tuple(identify(sound, channel) for channel in range(2))
                if actual != (expected, expected):
                    raise RuntimeError(f"Pad {pad + 1}: expected {expected} Hz on both channels, got {actual}")
                print(f"Pad {pad + 1}: {expected} Hz on MAIN L/R", flush=True)
            if args.unit == "djs1000":
                check_headphone_level(session, save_wav, args.out)
        finally:
            session.close()
    finally:
        try:
            (args.out / "bootmenu.log").write_text(emu.sh(f"cat {log}")[1], encoding="utf-8")
            failed, runner = emu.sh(f"cat {runner_log} 2>/dev/null")
            if not failed:
                (args.out / "runner.log").write_text(runner, encoding="utf-8")
        finally:
            if started:
                emu.stop()


def main():
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=r"""Run in Linux, WSL, or Lima with an existing emulator setup for the selected
instrument. Use the emulator's user-namespace backend with bind mounts for
the boot menu's USB data redirect. The runner uses the launcher and deck
session interfaces from djs1000-emulator v0.5.0.

Example:
  cmake --build build/linux-gcc --target usb-smoke-project
  python3 scripts/usb-smoke.py ../djs1000-emulator /path/to/autoexec.bin \
    build/unit-armel/src/app/livesp16 build/linux-gcc/tools/usb-smoke-project \
    --slot 78 --out build/usb-smoke-78

For --unit djs1000, use a livesp16 build with DJS-1000 support and boot menu
1.3.0 or newer. The test also checks the headphone knob against the PHONES capture.

Use a fresh slot and output directory for each run. The script prepares its
own virtual stick, checks that SP16:LIVE resumes the generated project after boot,
and checks each pad's tone on both MAIN channels. It saves the boot log and
16 WAV files in the output directory and keeps the slot for inspection.""",
    )
    parser.add_argument("emulator", type=Path)
    parser.add_argument("bootmenu", type=Path)
    parser.add_argument("binary", type=Path, help="SP16:LIVE ARM executable")
    parser.add_argument("fixture", type=Path, help="Native usb-smoke-project executable")
    parser.add_argument("--unit", choices=("sp16", "djs1000"), default="sp16")
    parser.add_argument("--slot", type=int, required=True, help="A new emulator slot")
    parser.add_argument("--out", type=Path, required=True, help="A new results directory")
    args = parser.parse_args()
    # Slots 10, 20 and 30 map to the default deck link, audio and Link feed ports.
    if not 0 <= args.slot <= 22000 or args.slot in (10, 20, 30):
        parser.error("choose a slot between 0 and 22000, excluding 10, 20 and 30")
    if not sys.platform.startswith("linux"):
        parser.error("run from Linux or inside the emulator's WSL or Lima backend")
    for name in ("emulator", "bootmenu", "binary", "fixture", "out"):
        setattr(args, name, getattr(args, name).resolve())
    for path in (args.emulator / "start.py", args.bootmenu, args.binary, args.fixture):
        if not path.is_file():
            parser.error(f"missing {path}")

    sys.path[:0] = [str(args.emulator), str(args.emulator / "tools")]
    import start
    from session import Session, save_wav

    try:
        args.out.mkdir(parents=True)
        with tempfile.TemporaryDirectory(prefix="livesp16-usb-") as work:
            data = Path(work) / "data"
            make_samples(data)
            subprocess.run([args.fixture, data], check=True)
            run(args, start, Session, save_wav, data)
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
