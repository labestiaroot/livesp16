#!/usr/bin/env python3
"""Synthesise the SP16:LIVE demo sample kit (techno) into 16-bit mono 44.1 kHz WAV files.

Every sound is generated here from sines, noise, FM, Karplus-Strong and simple filters: no third-party, factory or
recorded material is used, so the kit can ship with the documentation media under the repository's licence.

    python3 tools/demo/synth-samples.py <output folder>

The output is deterministic (seeded noise), standard library only.
"""

import math
import random
import struct
import sys
import wave
from pathlib import Path

RATE = 44100
TEMPO = 128.0
TWO_PI = 2.0 * math.pi


def seconds(n):
    return int(n * RATE)


class Noise:
    """Deterministic white noise in [-1, 1]."""

    def __init__(self, seed):
        self.rng = random.Random(seed)

    def __call__(self):
        return self.rng.uniform(-1.0, 1.0)


class Svf:
    """Chamberlin state-variable filter (low / band / high outputs)."""

    def __init__(self):
        self.low = 0.0
        self.band = 0.0

    def run(self, x, cutoff, q):
        f = 2.0 * math.sin(math.pi * min(cutoff, RATE * 0.16) / RATE)
        damp = 1.0 / max(q, 0.5)
        self.low += f * self.band
        high = x - self.low - damp * self.band
        self.band += f * high
        return self.low, self.band, high


class OnePole:
    def __init__(self):
        self.y = 0.0

    def low(self, x, cutoff):
        a = math.exp(-TWO_PI * cutoff / RATE)
        self.y = (1.0 - a) * x + a * self.y
        return self.y


def env_exp(t, decay):
    if decay <= 0:
        raise ValueError(f"decay must be > 0, got {decay}")
    return math.exp(-t / decay)


def normalise(buf, peak_db=-1.0):
    peak = max((abs(v) for v in buf), default=0.0)
    if peak <= 0.0:
        return buf
    gain = 10.0 ** (peak_db / 20.0) / peak
    return [v * gain for v in buf]


def fade_out(buf, ms=4.0):
    n = min(len(buf), int(RATE * ms / 1000.0))
    for i in range(n):
        buf[len(buf) - 1 - i] *= i / n
    return buf


def write_wav(path, buf):
    buf = fade_out(normalise(buf))
    frames = bytearray()
    for v in buf:
        frames += struct.pack("<h", int(max(-1.0, min(1.0, v)) * 32767.0))
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(bytes(frames))


# ---- drums -----------------------------------------------------------------------------------------------------------

def kick(length=0.48, start_hz=160.0, end_hz=44.0, drive=1.6, seed=1):
    noise = Noise(seed)
    out, phase = [], 0.0
    for i in range(seconds(length)):
        t = i / RATE
        freq = end_hz + (start_hz - end_hz) * math.exp(-t / 0.035)
        phase += TWO_PI * freq / RATE
        body = math.sin(phase) * env_exp(t, 0.16)
        click = noise() * env_exp(t, 0.0018) * 0.5
        out.append(math.tanh(drive * (body + click)))
    return out


def kick_rumble(seed=2):
    base = kick(length=0.9, start_hz=120.0, end_hz=40.0, drive=3.0, seed=seed)
    lp, noise = OnePole(), Noise(seed + 10)
    out, tail = [], 0.0
    for i, v in enumerate(base):
        t = i / RATE
        tail = 0.9994 * tail + 0.02 * noise() * env_exp(t, 0.25)
        out.append(lp.low(v * 0.6 + tail * 4.0, 180.0))
    return out


def sub_thump():
    return [math.sin(TWO_PI * 52.0 * i / RATE) * env_exp(i / RATE, 0.09) for i in range(seconds(0.3))]


def clap(seed=3):
    noise, svf = Noise(seed), Svf()
    out = []
    for i in range(seconds(0.42)):
        t = i / RATE
        bursts = sum(env_exp(t - d, 0.006) for d in (0.0, 0.011, 0.022) if t >= d)
        amp = bursts + 0.8 * env_exp(max(0.0, t - 0.022), 0.11) * (t >= 0.022)
        _, band, _ = svf.run(noise(), 1250.0, 1.6)
        out.append(band * amp)
    return out


def metallic(length, decay, seed, cutoff=7000.0):
    """Six inharmonic square partials (the classic hi-hat recipe) plus noise, high-passed."""
    noise, svf = Noise(seed), Svf()
    partials = [205.3, 304.4, 369.6, 522.7, 540.0, 800.0]
    out, phases = [], [0.0] * len(partials)
    for i in range(seconds(length)):
        t = i / RATE
        s = 0.0
        for k, f in enumerate(partials):
            phases[k] = (phases[k] + f * 1.7 / RATE) % 1.0
            s += 1.0 if phases[k] < 0.5 else -1.0
        s = s / len(partials) * 0.6 + noise() * 0.4
        _, _, high = svf.run(s, cutoff, 0.9)
        out.append(high * env_exp(t, decay))
    return out


def rim(seed=4):
    noise = Noise(seed)
    out = []
    for i in range(seconds(0.07)):
        t = i / RATE
        tone = math.sin(TWO_PI * 1720.0 * t) * 0.6 + math.sin(TWO_PI * 830.0 * t) * 0.4
        out.append((tone + noise() * 0.3) * env_exp(t, 0.012))
    return out


def shaker(seed=5):
    noise, svf = Noise(seed), Svf()
    out = []
    for i in range(seconds(0.14)):
        t = i / RATE
        attack = min(1.0, t / 0.02)
        _, band, _ = svf.run(noise(), 6200.0, 2.0)
        out.append(band * attack * env_exp(t, 0.035))
    return out


def tom():
    out, phase = [], 0.0
    for i in range(seconds(0.4)):
        t = i / RATE
        freq = 82.0 + 60.0 * math.exp(-t / 0.05)
        phase += TWO_PI * freq / RATE
        out.append(math.sin(phase) * env_exp(t, 0.13))
    return out


def snare(seed=6):
    noise, svf = Noise(seed), Svf()
    out = []
    for i in range(seconds(0.3)):
        t = i / RATE
        body = math.sin(TWO_PI * 185.0 * t) * env_exp(t, 0.05)
        _, _, high = svf.run(noise(), 2400.0, 0.8)
        out.append(body * 0.7 + high * env_exp(t, 0.08))
    return out


# ---- bass and synths -------------------------------------------------------------------------------------------------

def saw(phase):
    return 2.0 * (phase % 1.0) - 1.0


def bass_sub():
    out = []
    for i in range(seconds(0.42)):
        t = i / RATE
        s = math.sin(TWO_PI * 55.0 * t) + 0.3 * math.sin(TWO_PI * 110.0 * t)
        out.append(math.tanh(1.4 * s) * min(1.0, t / 0.004) * env_exp(t, 0.18))
    return out


def bass_rumble():
    svf, out, phase = Svf(), [], 0.0
    for i in range(seconds(0.32)):
        t = i / RATE
        phase += 41.2 / RATE
        low, _, _ = svf.run(saw(phase) + saw(phase * 1.007), 260.0 + 900.0 * env_exp(t, 0.04), 1.2)
        out.append(math.tanh(2.0 * low) * env_exp(t, 0.14))
    return out


def acid(note_hz=110.0, accent=1.0, length=0.26):
    """A 303-style line note: saw through a resonant low-pass whose cutoff falls with the envelope."""
    svf, out, phase = Svf(), [], 0.0
    for i in range(seconds(length)):
        t = i / RATE
        phase += note_hz / RATE
        cutoff = 300.0 + 2600.0 * accent * env_exp(t, 0.07)
        low, _, _ = svf.run(saw(phase), cutoff, 7.0)
        out.append(math.tanh(1.8 * low) * env_exp(t, 0.2))
    return out


def fm_stab():
    out = []
    notes = [220.0, 261.63, 329.63]  # A minor
    for i in range(seconds(0.6)):
        t = i / RATE
        index = 3.0 * env_exp(t, 0.08)
        s = sum(math.sin(TWO_PI * f * t + index * math.sin(TWO_PI * f * 2.0 * t)) for f in notes) / len(notes)
        out.append(s * env_exp(t, 0.16))
    return out


def pluck(freq=220.0, seed=7):
    noise = Noise(seed)
    period = int(RATE / freq)
    line = [noise() for _ in range(period)]
    out = []
    for i in range(seconds(0.7)):
        k = i % period
        v = line[k]
        line[k] = 0.996 * 0.5 * (line[k] + line[(k + 1) % period])
        out.append(v)
    return out


def pad(seed=8):
    svf, out = Svf(), []
    voices = [(110.0, 0.0), (110.0 * 1.006, 0.3), (130.81, 0.6), (164.81, 0.15), (196.0 * 0.997, 0.45)]
    phases = [p for _, p in voices]
    length = 4.0
    for i in range(seconds(length)):
        t = i / RATE
        s = 0.0
        for k, (f, _) in enumerate(voices):
            phases[k] += f / RATE
            s += saw(phases[k])
        cutoff = 700.0 + 500.0 * math.sin(TWO_PI * 0.25 * t)
        low, _, _ = svf.run(s / len(voices), cutoff, 1.4)
        amp = min(1.0, t / 1.2) * min(1.0, (length - t) / 1.0)
        out.append(low * amp)
    return out


def atmos(seed=9):
    noise, svf, out = Noise(seed), Svf(), []
    length = 4.0
    for i in range(seconds(length)):
        t = i / RATE
        cutoff = 900.0 + 700.0 * math.sin(TWO_PI * 0.18 * t)
        _, band, _ = svf.run(noise(), cutoff, 6.0)
        amp = min(1.0, t / 0.8) * min(1.0, (length - t) / 1.2)
        out.append(band * amp)
    return out


def vox_chop():
    """A synthetic "ah": a pulse train at 180 Hz through three formant band-passes."""
    formants = [(800.0, 8.0, 1.0), (1150.0, 9.0, 0.6), (2900.0, 12.0, 0.25)]
    filters = [Svf() for _ in formants]
    out, phase = [], 0.0
    for i in range(seconds(0.45)):
        t = i / RATE
        vibrato = 1.0 + 0.01 * math.sin(TWO_PI * 5.5 * t)
        phase += 180.0 * vibrato / RATE
        pulse = 1.0 if (phase % 1.0) < 0.08 else 0.0
        s = 0.0
        for flt, (f, q, g) in zip(filters, formants, strict=True):
            _, band, _ = flt.run(pulse, f, q)
            s += band * g
        amp = min(1.0, t / 0.02) * env_exp(max(0.0, t - 0.25), 0.06)
        out.append(s * amp)
    return out


def riser(seed=10):
    noise, svf, out = Noise(seed), Svf(), []
    length = 2.0
    for i in range(seconds(length)):
        t = i / RATE
        _, band, _ = svf.run(noise(), 300.0 + 6000.0 * (t / length) ** 2, 4.0)
        out.append(band * (t / length) ** 1.5)
    return out


def impact(seed=11):
    noise, lp, out, phase = Noise(seed), OnePole(), [], 0.0
    for i in range(seconds(1.6)):
        t = i / RATE
        phase += TWO_PI * (38.0 + 80.0 * math.exp(-t / 0.08)) / RATE
        boom = math.sin(phase) * env_exp(t, 0.5)
        crash = lp.low(noise(), 3000.0) * env_exp(t, 0.35)
        out.append(math.tanh(1.5 * boom + crash))
    return out


def break_loop():
    """One bar at 128 BPM built from the kit above: a sliceable drum loop with clear transients."""
    step = int(RATE * 60.0 / TEMPO / 4.0)
    out = [0.0] * (step * 16)
    hits = {
        "kick": (kick(), [0, 6, 8, 11]),
        "snare": (snare(), [4, 12]),
        "hat": (metallic(0.07, 0.02, 21), [2, 3, 7, 10, 14, 15]),
        "open": (metallic(0.3, 0.08, 22), [9]),
        "rim": (rim(23), [13]),
    }
    gains = {"kick": 0.9, "snare": 0.7, "hat": 0.35, "open": 0.3, "rim": 0.4}
    for name, (sound, steps) in hits.items():
        for s in steps:
            at = s * step
            for i, v in enumerate(sound):
                if at + i < len(out):
                    out[at + i] += v * gains[name]
    return [math.tanh(1.2 * v) for v in out]


SOUNDS = {
    "kick-main": lambda: kick(),
    "kick-rumble": kick_rumble,
    "sub-thump": sub_thump,
    "clap-wide": clap,
    "hat-closed": lambda: metallic(0.06, 0.016, 12),
    "hat-open": lambda: metallic(0.38, 0.11, 13),
    "ride-bell": lambda: metallic(0.9, 0.3, 14, cutoff=5200.0),
    "rim-click": rim,
    "shaker-16th": shaker,
    "tom-low": tom,
    "bass-sub": bass_sub,
    "bass-rumble": bass_rumble,
    "acid-a1": lambda: acid(110.0, 1.0),
    "acid-c2": lambda: acid(130.81, 0.6),
    "acid-e2": lambda: acid(164.81, 0.8),
    "stab-fm-minor": fm_stab,
    "pluck-ks": pluck,
    "pad-warm": pad,
    "atmos-air": atmos,
    "vox-ah": vox_chop,
    "fx-riser": riser,
    "fx-impact": impact,
    "break-128": break_loop,
}


def main():
    if len(sys.argv) != 2:
        sys.stderr.write("usage: synth-samples.py <output folder>\n")
        return 2
    folder = Path(sys.argv[1])
    folder.mkdir(parents=True, exist_ok=True)
    for name, make in SOUNDS.items():
        write_wav(folder / f"{name}.wav", make())
    print(f"synth-samples: {len(SOUNDS)} WAV files in {folder.name}/")
    return 0


if __name__ == "__main__":
    sys.exit(main())
