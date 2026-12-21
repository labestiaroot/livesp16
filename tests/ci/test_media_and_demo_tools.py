#!/usr/bin/env python3
"""Executable unit and CLI tests for tools/media/compose-media.py and tools/demo/synth-samples.py."""

from __future__ import annotations

import importlib.util
import inspect
import io
import math
import pathlib
import struct
import subprocess
import sys
import tempfile
import types
import unittest
import wave
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
COMPOSE_MEDIA = REPO_ROOT / "tools" / "media" / "compose-media.py"
SYNTH_SAMPLES = REPO_ROOT / "tools" / "demo" / "synth-samples.py"
FONTS_DIR = REPO_ROOT / "resources" / "fonts"
HAS_PIL = importlib.util.find_spec("PIL") is not None


def _load_module(name: str, path: pathlib.Path, stub_pil: bool = False):
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Could not load spec for {path}")
    module = importlib.util.module_from_spec(spec)
    if stub_pil and not HAS_PIL:
        fake_pil = types.SimpleNamespace(
            Image=types.SimpleNamespace(),
            ImageDraw=types.SimpleNamespace(),
            ImageFilter=types.SimpleNamespace(),
            ImageFont=types.SimpleNamespace(),
        )
        with mock.patch.dict(sys.modules, {"PIL": fake_pil}):
            spec.loader.exec_module(module)
    else:
        spec.loader.exec_module(module)
    return module


def _make_outline_ttf(*, long_loca: bool = False, cmap_fmt: int = 4) -> bytes:
    # Build 3 glyphs: 0 = empty, 1 = simple triangle/curve, 2 = composite referencing glyph 1.
    g0 = b""
    # Simple glyph: 1 contour, 3 points (end=2), 0 instructions.
    # Flags: pt0 on-curve + x-short+pos + y-short+pos (0x37); pt1 off-curve + repeat x-short-neg + y-same (0x08 | 0x02 | 0x20 -> 0x2A, repeat 1 -> pt1 & pt2).
    # Actually keep explicit flags for crystal clarity covering short+, short-, same, i16 delta, repeat.
    pts_flags = bytes([
        0x01 | 0x02 | 0x10 | 0x04 | 0x20,  # on-curve, x=+100, y=+200 (short+)
        0x00 | 0x02 | 0x20,                # off-curve, x=-50 (short-), y=0 (same)
        0x01 | 0x08,                       # on-curve, i16 x=+250, i16 y=-100, repeat=1
        0x01,                              # repeat count=1 -> pt3 has same flags
    ])
    coords = bytes([100, 50]) + struct.pack(">hh", 250, 10) + bytes([200]) + struct.pack(">hh", -100, -50)
    g1 = struct.pack(">hhhhh", 1, 0, 0, 300, 200) + struct.pack(">H", 3) + struct.pack(">H", 0) + pts_flags + coords
    if len(g1) % 2:
        g1 += b"\x00"

    # Composite glyph with two components exercising byte offset + MORE_COMPONENTS + scale flag, then short offset + 2x2 flag.
    comp1 = struct.pack(">HHbbh", 0x0020 | 0x0008, 1, 10, -5, 16384)
    comp2 = struct.pack(">HHhhhhhh", 0x0001 | 0x0080, 1, 20, 30, 16384, 0, 0, 16384)
    g2 = struct.pack(">hhhhh", -1, 0, 0, 300, 200) + comp1 + comp2

    glyphs = [g0, g1, g2]
    glyf = bytearray()
    offsets = [0]
    for g in glyphs:
        glyf.extend(g)
        offsets.append(len(glyf))

    if long_loca:
        loca = b"".join(struct.pack(">I", off) for off in offsets)
    else:
        loca = b"".join(struct.pack(">H", off // 2) for off in offsets)

    head = bytearray(54)
    struct.pack_into(">H", head, 18, 1000)
    struct.pack_into(">h", head, 50, 1 if long_loca else 0)
    hhea = bytearray(36)
    struct.pack_into(">hh", hhea, 4, 800, -200)
    struct.pack_into(">H", hhea, 34, 2)
    hmtx = struct.pack(">HhHh", 500, 0, 600, 0)

    if cmap_fmt == 4:
        # Use direct delta segment for 'A'->1, 'B'->2 cleanly.
        sub = struct.pack(">HHHHHHH", 4, 32, 0, 4, 4, 1, 0)
        sub += struct.pack(">HH", 66, 0xFFFF)
        sub += struct.pack(">H", 0)
        sub += struct.pack(">HH", 65, 0xFFFF)
        sub += struct.pack(">hh", -64, 1)
        sub += struct.pack(">HH", 0, 0)
        cmap = struct.pack(">HH", 0, 1) + struct.pack(">HHI", 3, 1, 12) + sub
    else:
        sub = struct.pack(">HHIII", 12, 0, 28, 0, 1) + struct.pack(">III", 65, 66, 1)
        cmap = struct.pack(">HH", 0, 1) + struct.pack(">HHI", 3, 10, 12) + sub

    tables = [
        ("head", bytes(head)),
        ("hhea", bytes(hhea)),
        ("hmtx", hmtx),
        ("cmap", cmap),
        ("loca", loca),
        ("glyf", bytes(glyf)),
    ]
    offset = 12 + 16 * len(tables)
    header = struct.pack(">IHHHH", 0x00010000, len(tables), 0, 0, 0)
    directory = bytearray()
    payload = bytearray()
    for tag, data in tables:
        directory.extend(struct.pack(">4sIII", tag.encode("ascii"), 0, offset, len(data)))
        payload.extend(data)
        offset += len(data)
    return header + bytes(directory) + bytes(payload)


def _write_ppm(path: pathlib.Path, w: int, h: int, rgb: tuple[int, int, int]) -> None:
    header = f"P6\n{w} {h}\n255\n".encode("ascii")
    path.write_bytes(header + bytes(rgb) * (w * h))


class TestComposeMedia(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module("compose_media_mod", COMPOSE_MEDIA, stub_pil=True)

    def test_signatures_track_order_and_load_theme(self) -> None:
        # Regression for 246adf67: unused theme param removed from write_logo and _compose_brand_icon.
        self.assertEqual(list(inspect.signature(self.mod.write_logo).parameters), ["out"])
        self.assertEqual(list(inspect.signature(self.mod._compose_brand_icon).parameters), [])

        self.assertEqual(self.mod._track_order("1"), 1)
        self.assertEqual(self.mod._track_order("track-16"), 16)
        self.assertEqual(self.mod._track_order("alpha"), 0)

        theme = self.mod.load_theme()
        for key in ("bg", "surface-1", "surface-2", "surface-3", "border", "border-strong", "text-1", "text-2", "text-3", "accent", "play", "rec", "warn", "mod"):
            self.assertEqual(len(theme[key]), 3)
        self.assertEqual(len(theme["tracks"]), 16)

    def test_truetype_contours_composite_and_svg_geometry(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tdir = pathlib.Path(tmp)
            short_ttf = tdir / "short.ttf"
            short_ttf.write_bytes(_make_outline_ttf(long_loca=False, cmap_fmt=4))
            tt = self.mod.TrueType(short_ttf)
            self.assertFalse(tt.long_loca)
            self.assertEqual(tt.cmap[ord("A")], 1)
            self.assertEqual(tt.cmap[ord("B")], 2)
            self.assertEqual(tt.advance(0), 500)
            self.assertEqual(tt.advance(5), 600)
            self.assertEqual(tt.contours(0), [])
            c1 = tt.contours(1)
            self.assertEqual(len(c1), 1)
            c2 = tt.contours(2)
            self.assertEqual(len(c2), 2)

            long_ttf = tdir / "long.ttf"
            long_ttf.write_bytes(_make_outline_ttf(long_loca=True, cmap_fmt=12))
            tt_long = self.mod.TrueType(long_ttf)
            self.assertTrue(tt_long.long_loca)
            self.assertEqual(tt_long.cmap[ord("A")], 1)

        # contour_path & bbox edge cases: empty, on-curve start, off-curve start (with on & off last), consecutive off-curve
        self.assertEqual(self.mod.contour_path([], 0, 0, 1.0), "")
        self.assertIsNone(self.mod._contour_bbox([]))
        c_on = [(0, 0, True), (10, 20, False), (20, 0, True)]
        self.assertTrue(self.mod.contour_path(c_on, 1.0, 2.0, 0.5).startswith("M"))
        bb = self.mod._contour_bbox(c_on)
        self.assertAlmostEqual(bb[3], 10.0)  # quadratic midpoint extrema at t=0.5

        c_off_on = [(5, 10, False), (10, 0, True), (0, 0, True)]
        self.assertIn("Q", self.mod.contour_path(c_off_on, 0, 0, 1.0))
        self.assertIsNotNone(self.mod._contour_bbox(c_off_on))

        c_off_off = [(0, 10, False), (10, 10, False), (10, 0, False), (0, 0, False)]
        self.assertIn("Q", self.mod.contour_path(c_off_off, 0, 0, 1.0))
        self.assertIsNotNone(self.mod._contour_bbox(c_off_off))

        # Exact quadratic extrema helper
        ex = self.mod._exact_quad_extrema((0.0, 0.0), (5.0, 10.0), (10.0, 0.0))
        self.assertEqual(ex, (0.0, 10.0, 0.0, 5.0))

        # Real bundled font bbox + logo.svg generation in tempdir
        real_tt = self.mod.TrueType(FONTS_DIR / "Inter-SemiBold.subset.ttf")
        bbox = self.mod._tt_line_bbox(real_tt, "SP16:", 0.02)
        self.assertGreater(bbox[1], bbox[0])
        self.assertGreater(bbox[3], bbox[2])

        with tempfile.TemporaryDirectory() as tmp:
            out_dir = pathlib.Path(tmp)
            self.mod.write_logo(out_dir)
            svg = (out_dir / "logo.svg").read_text(encoding="utf-8")
            self.assertIn('<svg xmlns="http://www.w3.org/2000/svg"', svg)
            self.assertEqual(svg.count("<path "), 2)
            self.assertNotIn("\r", svg)

    def test_main_cli_errors_and_icon_target_routing(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = pathlib.Path(tmp) / "media_out"
            with (
                mock.patch.object(sys, "argv", ["compose-media.py", "--out", str(out_dir)]),
                redirect_stderr(io.StringIO()),
                self.assertRaises(SystemExit) as ctx,
            ):
                self.mod.main()
            self.assertEqual(ctx.exception.code, 2)

            # Non-default --out routes icon_target to out_dir / "app-icon.png" (246adf67 fix)
            seen_targets: list[pathlib.Path] = []
            with (
                mock.patch.object(self.mod, "icon", side_effect=lambda target, size=512: (seen_targets.append(pathlib.Path(target)), pathlib.Path(target))[1]),
                mock.patch.object(sys, "argv", ["compose-media.py", "--brand-only", "--out", str(out_dir)]),
            ):
                buf = io.StringIO()
                with redirect_stdout(buf):
                    rc = self.mod.main()
            self.assertEqual(rc, 0)
            self.assertEqual(seen_targets, [out_dir / "app-icon.png"])
            self.assertTrue((out_dir / "logo.svg").is_file())
            self.assertIn("brand-only", buf.getvalue())

            # Default docs/media --out routes icon_target to ROOT/resources/icons/app-icon.png (mocked; no disk write!)
            seen_default: list[pathlib.Path] = []
            default_out = self.mod.ROOT / "docs" / "media"
            with (
                mock.patch.object(self.mod, "write_logo"),
                mock.patch.object(self.mod, "icon", side_effect=lambda target, size=512: (seen_default.append(pathlib.Path(target)), pathlib.Path(target))[1]),
                mock.patch.object(pathlib.Path, "mkdir"),
                mock.patch.object(sys, "argv", ["compose-media.py", "--brand-only", "--out", str(default_out)]),
            ):
                buf2 = io.StringIO()
                with redirect_stdout(buf2):
                    rc2 = self.mod.main()
            self.assertEqual(rc2, 0)
            self.assertEqual(seen_default, [self.mod.ROOT / "resources" / "icons" / "app-icon.png"])

    @unittest.skipUnless(HAS_PIL, "Pillow (PIL) is not installed")
    def test_real_pillow_compose_full_and_brand_only(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tdir = pathlib.Path(tmp)
            raw_dir = tdir / "raw"
            out_dir = tdir / "out"
            brand_dir = tdir / "brand"
            raw_dir.mkdir()
            _write_ppm(raw_dir / "sceneview.ppm", 160, 96, (30, 80, 140))
            _write_ppm(raw_dir / "deviceview.ppm", 160, 96, (90, 40, 110))
            _write_ppm(raw_dir / "hero-00.ppm", 80, 48, (20, 20, 20))
            _write_ppm(raw_dir / "hero-01.ppm", 80, 48, (200, 40, 40))
            _write_ppm(raw_dir / "hero-02.ppm", 80, 48, (40, 200, 40))

            res = subprocess.run(
                [sys.executable, str(COMPOSE_MEDIA), "--raw", str(raw_dir), "--out", str(out_dir)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            for fname in ("sceneview.png", "deviceview.png", "hero.gif", "banner.png", "social-preview.png", "logo.svg", "app-icon.png"):
                self.assertTrue((out_dir / fname).is_file(), msg=f"missing {fname}")

            # Verify app-icon.png is 8-bit non-interlaced RGBA (ctype=6)
            icon_bytes = (out_dir / "app-icon.png").read_bytes()
            w, h, depth, ctype, _, _, interlace = struct.unpack_from(">IIBBBBB", icon_bytes, 16)
            self.assertEqual((w, h, depth, ctype, interlace), (512, 512, 8, 6, 0))

            # Brand-only CLI run
            res_b = subprocess.run(
                [sys.executable, str(COMPOSE_MEDIA), "--brand-only", "--out", str(brand_dir)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res_b.returncode, 0, msg=res_b.stderr)
            self.assertTrue((brand_dir / "logo.svg").is_file())
            self.assertTrue((brand_dir / "app-icon.png").is_file())

            # Hero empty dir returns None; forced small max_bytes triggers stride fallback & palette fallback
            empty_raw = tdir / "empty_raw"
            empty_raw.mkdir()
            self.assertIsNone(self.mod.hero(empty_raw, out_dir))
            theme = self.mod.load_theme()
            hero_res = self.mod.hero(raw_dir, out_dir, max_bytes=1)
            self.assertIsNotNone(hero_res)
            self.assertEqual(hero_res[2], 120)  # stride 3 * 40 ms
            self.mod.social(raw_dir, out_dir, theme, max_bytes=1)
            self.assertTrue((out_dir / "social-preview.png").is_file())


class TestSynthSamples(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module("synth_samples_mod", SYNTH_SAMPLES)

    def test_dsp_helpers_and_env_exp_validation(self) -> None:
        self.assertEqual(self.mod.seconds(1.0), self.mod.RATE)
        n1, n2 = self.mod.Noise(42), self.mod.Noise(42)
        seq1 = [n1() for _ in range(10)]
        seq2 = [n2() for _ in range(10)]
        self.assertEqual(seq1, seq2)
        self.assertTrue(all(-1.0 <= x <= 1.0 for x in seq1))

        svf = self.mod.Svf()
        low, band, high = svf.run(1.0, 99999.0, 0.1)
        self.assertTrue(all(math.isfinite(v) for v in (low, band, high)))

        op = self.mod.OnePole()
        val = 0.0
        for _ in range(200):
            val = op.low(1.0, 1000.0)
        self.assertGreater(val, 0.99)

        self.assertAlmostEqual(self.mod.env_exp(0.0, 0.5), 1.0)
        self.assertAlmostEqual(self.mod.env_exp(0.5, 0.5), math.exp(-1.0))
        # Regression for 246adf67: non-positive decay raises ValueError.
        for bad_decay in (0.0, -0.1):
            with self.assertRaises(ValueError):
                self.mod.env_exp(0.1, bad_decay)

        self.assertEqual(self.mod.normalise([]), [])
        self.assertEqual(self.mod.normalise([0.0, 0.0]), [0.0, 0.0])
        norm = self.mod.normalise([0.5, -0.25], peak_db=-1.0)
        self.assertAlmostEqual(max(abs(x) for x in norm), 10.0 ** (-1.0 / 20.0), places=6)

        faded = self.mod.fade_out([1.0] * 10, ms=4.0)
        self.assertEqual(faded[-1], 0.0)

    def test_write_wav_header_amplitude_and_cli_determinism(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tdir = pathlib.Path(tmp)
            # Single-tone check: verifies exact sample count, -1 dBFS target, zero clipping, RIFF/WAVE header.
            tone_path = tdir / "tone.wav"
            tone = [math.sin(2.0 * math.pi * 440.0 * i / self.mod.RATE) * 5.0 for i in range(4410)]
            self.mod.write_wav(tone_path, tone)
            raw = tone_path.read_bytes()
            self.assertEqual(raw[0:4], b"RIFF")
            self.assertEqual(raw[8:12], b"WAVE")
            with wave.open(str(tone_path), "rb") as w:
                self.assertEqual((w.getnchannels(), w.getsampwidth(), w.getframerate(), w.getnframes()), (1, 2, 44100, 4410))
                pcm = struct.unpack(f"<{w.getnframes()}h", w.readframes(w.getnframes()))
            peak = max(abs(x) for x in pcm)
            expected_peak = int(10.0 ** (-1.0 / 20.0) * 32767.0)
            self.assertLessEqual(abs(peak - expected_peak), 2)
            self.assertLess(peak, 32767)
            self.assertEqual(pcm[-1], 0)

            # Wrong argv -> exit 2
            bad_cli = subprocess.run([sys.executable, str(SYNTH_SAMPLES)], capture_output=True, text=True, check=False)
            self.assertEqual(bad_cli.returncode, 2)
            self.assertIn("usage:", bad_cli.stderr)

            # Full kit generation twice into tempdirs -> deterministic bytes + valid WAVs
            out1 = tdir / "kit1"
            out2 = tdir / "kit2"
            r1 = subprocess.run([sys.executable, str(SYNTH_SAMPLES), str(out1)], capture_output=True, text=True, check=False)
            r2 = subprocess.run([sys.executable, str(SYNTH_SAMPLES), str(out2)], capture_output=True, text=True, check=False)
            self.assertEqual(r1.returncode, 0, msg=r1.stderr)
            self.assertEqual(r2.returncode, 0, msg=r2.stderr)
            self.assertIn(f"{len(self.mod.SOUNDS)} WAV files", r1.stdout)

            wavs1 = sorted(p.name for p in out1.glob("*.wav"))
            self.assertEqual(wavs1, sorted(f"{k}.wav" for k in self.mod.SOUNDS))
            for name in wavs1:
                b1 = (out1 / name).read_bytes()
                b2 = (out2 / name).read_bytes()
                self.assertEqual(b1, b2, msg=f"non-deterministic WAV {name}")
                with wave.open(str(out1 / name), "rb") as w:
                    self.assertEqual((w.getnchannels(), w.getsampwidth(), w.getframerate()), (1, 2, 44100))
                    nframes = w.getnframes()
                    self.assertGreater(nframes, 0)
                    pcm = struct.unpack(f"<{nframes}h", w.readframes(nframes))
                self.assertLess(max(abs(s) for s in pcm), 32767)
                self.assertGreater(max(abs(s) for s in pcm), 1000)


if __name__ == "__main__":
    unittest.main()
