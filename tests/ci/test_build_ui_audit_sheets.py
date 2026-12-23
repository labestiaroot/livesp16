#!/usr/bin/env python3
"""Executable tests for tools/media/build-ui-audit-sheets.py (PR-B2 Pass 2).

Covers the pure-stdlib pipeline (PNG encoder, 5x7 font, nearest-neighbour scaler), the 46-screen /
11-sheet layout and the dynamic --catalog coverage gate. No Pillow is required for any test here.
"""

from __future__ import annotations

import contextlib
import importlib.util
import io
import json
import math
import pathlib
import struct
import sys
import tempfile
import unittest
import zlib
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
SCRIPT_PATH = REPO_ROOT / "tools" / "media" / "build-ui-audit-sheets.py"
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"


def _load_module():
    """Load build-ui-audit-sheets.py as a module (the script guards its PIL import)."""
    spec = importlib.util.spec_from_file_location("build_ui_audit_sheets", SCRIPT_PATH)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Unable to load module spec from {SCRIPT_PATH}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _png_chunks(data: bytes) -> list[tuple[bytes, bytes]]:
    """Parse a PNG into (tag, payload) chunks, validating the signature, lengths and CRCs."""
    if data[:8] != PNG_SIGNATURE:
        raise AssertionError("bad PNG signature")
    pos = 8
    chunks: list[tuple[bytes, bytes]] = []
    while pos < len(data):
        (length,) = struct.unpack(">I", data[pos : pos + 4])
        tag = data[pos + 4 : pos + 8]
        payload = data[pos + 8 : pos + 8 + length]
        (crc,) = struct.unpack(">I", data[pos + 8 + length : pos + 12 + length])
        if zlib.crc32(tag + payload) & 0xFFFFFFFF != crc:
            raise AssertionError(f"bad CRC for chunk {tag!r}")
        chunks.append((tag, payload))
        pos += 12 + length
        if tag == b"IEND":
            break
    if pos != len(data):
        raise AssertionError("trailing bytes after IEND")
    return chunks


def _pixel(canvas, x: int, y: int) -> tuple[int, int, int]:
    off = (y * canvas.width + x) * 3
    return tuple(canvas.buf[off : off + 3])


def _write_ppm(
    path: pathlib.Path, width: int = 800, height: int = 480, rgb: tuple[int, int, int] = (24, 48, 96)
) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    header = f"P6\n{width} {height}\n255\n".encode("ascii")
    row = bytes(rgb) * width
    path.write_bytes(header + row * height)


class _SheetsBase(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def sheet_shot_names(self) -> list[str]:
        """Every non-atlas shot referenced by SHEETS, deduplicated in order."""
        names: list[str] = []
        seen: set[str] = set()
        for _filename, _title, _cols, shot_names in self.mod.SHEETS:
            for name in shot_names:
                if name.startswith(self.mod.ATLAS_PREFIX) or name in seen:
                    continue
                seen.add(name)
                names.append(name)
        return names

    def fake_meta(self, shots: list[str]) -> dict[str, dict[str, object]]:
        return {
            name: {
                "name": name,
                "screen_id": "home",
                "width": 800,
                "height": 480,
                "file": f"screens/{name}.png",
            }
            for name in shots
        }

    def run_main(
        self,
        root: pathlib.Path,
        capture_text: str,
        catalog: object | None = None,
        catalog_name: str = "catalog.json",
    ) -> tuple[int, str, pathlib.Path]:
        cap = root / "script.capture"
        cap.write_text(capture_text, encoding="utf-8")
        out = root / "out"
        argv = ["build-ui-audit-sheets.py", "--raw", str(root / "raw"), "--capture", str(cap), "--out", str(out)]
        if catalog is not None:
            cat = root / catalog_name
            cat.write_text(catalog if isinstance(catalog, str) else json.dumps(catalog), encoding="utf-8")
            argv += ["--catalog", str(cat)]
        parsed_shots = [name for name, _screen in self.mod.parse_capture(cap)]
        stderr = io.StringIO()
        with (
            mock.patch.object(sys, "argv", argv),
            contextlib.redirect_stderr(stderr),
            mock.patch.object(self.mod, "convert_ppms", return_value=self.fake_meta(parsed_shots)),
            mock.patch.object(self.mod, "convert_single_ppm", return_value=(800, 480)),
            mock.patch.object(self.mod, "build_grid_sheet"),
            mock.patch.object(self.mod, "build_bars_atlas_sheet"),
        ):
            rc = self.mod.main()
        return rc, stderr.getvalue(), out

    def full_capture_text(self, skip_screen: str | None = None, drop_shot: str | None = None) -> str:
        lines = ["catalog"]
        for idx, screen_id in enumerate(self.mod.ALL_46_SCREENS):
            if screen_id == skip_screen:
                continue
            lines.append(f"open {screen_id}")
            lines.append(f"shot cov-{idx:02d}")
        lines.append("home")
        for name in self.sheet_shot_names():
            if name == drop_shot:
                continue
            lines.append(f"shot {name}")
        return "\n".join(lines) + "\n"


class TestConstants(_SheetsBase):
    def test_all_46_screens_is_complete_and_unique(self) -> None:
        screens = self.mod.ALL_46_SCREENS
        self.assertEqual(len(screens), 46)
        self.assertEqual(len(set(screens)), 46)
        self.assertEqual(screens[0], "home")
        self.assertIn("xyfx", screens)
        self.assertIn("device.fx", screens)
        self.assertIn("device.matrix", screens)
        self.assertIn("utility.keyboardMap", screens)
        for purged in (
            "track.fx1",
            "track.fx2",
            "mixer.busFx",
            "mixer.output",
            "utility.audioDevice",
            "utility.outputMap",
            "trackSetting",
            "sceneManager",
        ):
            self.assertNotIn(purged, screens)
        for screen_id in screens:
            self.assertIsInstance(screen_id, str)
            self.assertTrue(screen_id)
            self.assertNotIn(" ", screen_id)

    def test_eleven_contact_sheets_are_unique_and_well_formed(self) -> None:
        self.assertEqual(len(self.mod.SHEETS), 11)
        filenames = [entry[0] for entry in self.mod.SHEETS]
        self.assertEqual(len(set(filenames)), 11)
        self.assertEqual(filenames[0], "sheet-01-core-performance.png")
        self.assertEqual(filenames[-1], "sheet-11-icons-glyphs-atlas.png")
        all_names: list[str] = []
        for filename, title, cols, names in self.mod.SHEETS:
            self.assertTrue(filename.endswith(".png"))
            self.assertTrue(title)
            self.assertGreater(cols, 0)
            self.assertGreater(len(names), 0)
            self.assertEqual(len(names), len(set(names)), filename)
            self.assertGreaterEqual(math.ceil(len(names) / cols), 1)
            all_names.extend(names)
        self.assertEqual(len(all_names), len(set(all_names)))
        # Sheet 11 is exactly the two standalone atlas sheets sp16live-ui-sheet renders.
        self.assertEqual(
            self.mod.SHEETS[-1][3],
            ["__atlas__icon-effects-sheet", "__atlas__icon-glyphs-sheet"],
        )
        # Sheet 9 covers all 24 FX visuals.
        fx_names = self.mod.SHEETS[8][3]
        self.assertEqual(len(fx_names), 24)
        self.assertTrue(all(name.startswith("fx-") for name in fx_names))

    def test_palette_is_valid_rgb(self) -> None:
        for color in (
            self.mod.BG,
            self.mod.SURFACE1,
            self.mod.SURFACE2,
            self.mod.BORDER,
            self.mod.TEXT1,
            self.mod.TEXT2,
            self.mod.ACCENT,
        ):
            self.assertEqual(len(color), 3)
            for channel in color:
                self.assertGreaterEqual(channel, 0)
                self.assertLessEqual(channel, 255)

    def test_font_5x7_glyphs_are_well_formed(self) -> None:
        font = self.mod.FONT_5X7
        self.assertEqual(font["A"], (0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11))
        self.assertEqual(font[" "], (0, 0, 0, 0, 0, 0, 0))
        for char, rows in font.items():
            self.assertEqual(len(rows), 7, repr(char))
            for bits in rows:
                self.assertGreaterEqual(bits, 0, repr(char))
                self.assertLessEqual(bits, 0x1F, repr(char))
        # Every printable ASCII character has a glyph.
        self.assertEqual({chr(c) for c in range(32, 127)} - set(font), set())


class TestPngEncoder(_SheetsBase):
    def test_encode_png_has_valid_signature_ihdr_idat_iend(self) -> None:
        rgb = bytes(range(18))  # 3x2
        png = self.mod.encode_png(3, 2, rgb)
        chunks = _png_chunks(png)
        self.assertEqual([tag for tag, _ in chunks], [b"IHDR", b"IDAT", b"IEND"])
        ihdr = chunks[0][1]
        self.assertEqual(len(ihdr), 13)
        width, height, depth, colour, comp, filt, interlace = struct.unpack(">IIBBBBB", ihdr)
        self.assertEqual((width, height), (3, 2))
        self.assertEqual(depth, 8)
        self.assertEqual(colour, 2)  # truecolour RGB
        self.assertEqual((comp, filt, interlace), (0, 0, 0))
        idat = chunks[1][1]
        self.assertTrue(idat)
        self.assertEqual(chunks[2][1], b"")
        raw = zlib.decompress(idat)
        stride = 3 * 3
        self.assertEqual(len(raw), (stride + 1) * 2)
        for y in range(2):
            row = raw[y * (stride + 1) : (y + 1) * (stride + 1)]
            self.assertEqual(row[0], 0)  # filter None
            self.assertEqual(row[1:], rgb[y * stride : (y + 1) * stride])

    def test_encode_png_keeps_exact_geometry(self) -> None:
        for width, height in ((1, 1), (7, 5), (800, 480)):
            chunks = _png_chunks(self.mod.encode_png(width, height, bytes(width * height * 3)))
            self.assertEqual(struct.unpack(">II", chunks[0][1][:8]), (width, height))

    def test_read_png_rgb_round_trips_encoder(self) -> None:
        rgb = bytes((x * 13) & 0xFF for x in range(5 * 4 * 3))
        with tempfile.TemporaryDirectory() as tmpdir:
            path = pathlib.Path(tmpdir) / "round-trip.png"
            path.write_bytes(self.mod.encode_png(5, 4, rgb))
            width, height, decoded = self.mod.read_png_rgb(path)
        self.assertEqual((width, height), (5, 4))
        self.assertEqual(decoded, rgb)

    def test_read_png_rgb_rejects_non_png(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            path = pathlib.Path(tmpdir) / "not.png"
            path.write_bytes(b"P6\n1 1\n255\n\x00\x00\x00")
            with self.assertRaises(ValueError):
                self.mod.read_png_rgb(path)

    def test_parse_ppm_reads_header_and_raster(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            path = pathlib.Path(tmpdir) / "sample.ppm"
            _write_ppm(path, width=3, height=2, rgb=(10, 20, 30))
            width, height, pixels = self.mod.parse_ppm(path)
        self.assertEqual((width, height), (3, 2))
        self.assertEqual(pixels, bytes((10, 20, 30)) * 6)


class TestStdlibCanvas(_SheetsBase):
    def test_fill_rect_clips_to_canvas(self) -> None:
        canvas = self.mod.StdlibCanvas(4, 3, (0, 0, 0))
        canvas.fill_rect(-2, -2, 2, 2, (255, 0, 0))
        self.assertEqual(_pixel(canvas, 0, 0), (255, 0, 0))
        self.assertEqual(_pixel(canvas, 1, 1), (255, 0, 0))
        self.assertEqual(_pixel(canvas, 2, 2), (0, 0, 0))
        canvas.fill_rect(1, 1, 100, 100, (0, 255, 0))
        self.assertEqual(_pixel(canvas, 3, 2), (0, 255, 0))
        self.assertEqual(_pixel(canvas, 0, 2), (0, 0, 0))
        canvas.fill_rect(2, 0, 2, 3, (0, 0, 255))  # empty span is a no-op
        self.assertEqual(_pixel(canvas, 2, 0), (0, 0, 0))

    def test_stroke_rect_draws_border_only(self) -> None:
        canvas = self.mod.StdlibCanvas(6, 6, (0, 0, 0))
        canvas.stroke_rect(0, 0, 6, 6, (255, 255, 255), width=1)
        for x in range(6):
            self.assertEqual(_pixel(canvas, x, 0), (255, 255, 255))
            self.assertEqual(_pixel(canvas, x, 5), (255, 255, 255))
        for y in range(6):
            self.assertEqual(_pixel(canvas, 0, y), (255, 255, 255))
            self.assertEqual(_pixel(canvas, 5, y), (255, 255, 255))
        self.assertEqual(_pixel(canvas, 3, 3), (0, 0, 0))

    def test_hline(self) -> None:
        canvas = self.mod.StdlibCanvas(5, 3, (0, 0, 0))
        canvas.hline(1, 4, 1, (1, 2, 3), width=2)
        self.assertEqual(_pixel(canvas, 1, 1), (1, 2, 3))
        self.assertEqual(_pixel(canvas, 3, 2), (1, 2, 3))
        self.assertEqual(_pixel(canvas, 0, 1), (0, 0, 0))
        self.assertEqual(_pixel(canvas, 4, 1), (0, 0, 0))

    def test_blit_scaled_is_nearest_neighbour(self) -> None:
        src = bytes([255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 0])  # 2x2: R G / B Y
        canvas = self.mod.StdlibCanvas(4, 4, (0, 0, 0))
        canvas.blit_scaled(2, 2, src, 0, 0, 4, 4)
        expected = [
            [(255, 0, 0), (255, 0, 0), (0, 255, 0), (0, 255, 0)],
            [(255, 0, 0), (255, 0, 0), (0, 255, 0), (0, 255, 0)],
            [(0, 0, 255), (0, 0, 255), (255, 255, 0), (255, 255, 0)],
            [(0, 0, 255), (0, 0, 255), (255, 255, 0), (255, 255, 0)],
        ]
        for y, row in enumerate(expected):
            for x, colour in enumerate(row):
                self.assertEqual(_pixel(canvas, x, y), colour, (x, y))

    def test_blit_scaled_honours_crop_and_clips(self) -> None:
        # 4x2 source: each column a distinct colour.
        src = b"".join(bytes((x * 10, 0, 0)) for y in range(2) for x in range(4))
        canvas = self.mod.StdlibCanvas(2, 2, (0, 0, 0))
        canvas.blit_scaled(4, 2, src, 0, 0, 2, 2, crop_box=(1, 0, 3, 2))
        self.assertEqual(_pixel(canvas, 0, 0), (10, 0, 0))
        self.assertEqual(_pixel(canvas, 1, 0), (20, 0, 0))
        clipped = self.mod.StdlibCanvas(2, 2, (0, 0, 0))
        clipped.blit_scaled(2, 2, bytes([9, 9, 9] * 4), 1, 1, 2, 2)
        self.assertEqual(_pixel(clipped, 1, 1), (9, 9, 9))
        self.assertEqual(_pixel(clipped, 0, 0), (0, 0, 0))
        self.assertEqual(_pixel(clipped, 0, 1), (0, 0, 0))

    def test_text_draws_5x7_glyph_at_scale(self) -> None:
        canvas = self.mod.StdlibCanvas(40, 12, (0, 0, 0))
        canvas.text(0, 0, "A", (255, 0, 0), scale=1)
        lit = sum(1 for y in range(12) for x in range(40) if _pixel(canvas, x, y) == (255, 0, 0))
        self.assertEqual(lit, 18)  # popcount of the A glyph rows
        self.assertEqual(_pixel(canvas, 1, 0), (255, 0, 0))
        self.assertEqual(_pixel(canvas, 0, 0), (0, 0, 0))
        scaled = self.mod.StdlibCanvas(40, 30, (0, 0, 0))
        scaled.text(0, 0, "A", (0, 255, 0), scale=2)
        lit2 = sum(1 for y in range(30) for x in range(40) if _pixel(scaled, x, y) == (0, 255, 0))
        self.assertEqual(lit2, 18 * 4)

    def test_text_advances_and_falls_back_to_question_mark(self) -> None:
        one = self.mod.StdlibCanvas(20, 10, (0, 0, 0))
        one.text(0, 0, "?", (1, 2, 3), scale=1)
        two = self.mod.StdlibCanvas(20, 10, (0, 0, 0))
        two.text(0, 0, "\u00e9", (1, 2, 3), scale=1)  # no glyph: upper() absent too -> "?"
        self.assertEqual(one.buf, two.buf)
        pair = self.mod.StdlibCanvas(30, 10, (0, 0, 0))
        pair.text(0, 0, "II", (1, 2, 3), scale=1)
        self.assertEqual(_pixel(pair, 4, 0), (0, 0, 0))  # advance: glyph cell is 6 px wide
        self.assertEqual(_pixel(pair, 8, 1), (1, 2, 3))  # second I's middle bar at x=8

    def test_save_png_writes_a_readable_png(self) -> None:
        canvas = self.mod.StdlibCanvas(6, 3, (7, 8, 9))
        canvas.fill_rect(1, 1, 3, 2, (200, 100, 50))
        with tempfile.TemporaryDirectory() as tmpdir:
            path = pathlib.Path(tmpdir) / "canvas.png"
            canvas.save_png(path)
            self.assertEqual(path.read_bytes()[:8], PNG_SIGNATURE)
            width, height, rgb = self.mod.read_png_rgb(path)
        self.assertEqual((width, height), (6, 3))
        self.assertEqual(rgb[(1 * 6 + 1) * 3 : (1 * 6 + 1) * 3 + 3], bytes((200, 100, 50)))
        self.assertEqual(rgb[0:3], bytes((7, 8, 9)))


class TestStdlibFallbackIntegration(_SheetsBase):
    def test_convert_single_ppm_uses_stdlib_encoder_without_pil(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            ppm = root / "shot.ppm"
            png = root / "shot.png"
            _write_ppm(ppm, width=5, height=4, rgb=(1, 2, 3))
            with mock.patch.object(self.mod, "HAS_PIL", False):
                size = self.mod.convert_single_ppm(ppm, png)
            self.assertEqual(size, (5, 4))
            self.assertEqual(self.mod.read_png_rgb(png), (5, 4, bytes((1, 2, 3)) * 20))

    def test_convert_ppms_builds_meta_without_pil(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            _write_ppm(root / "raw" / "a.ppm", width=3, height=2)
            with mock.patch.object(self.mod, "HAS_PIL", False):
                meta = self.mod.convert_ppms(root / "raw", root / "screens", [("a", "home")])
        self.assertEqual(meta["a"]["width"], 3)
        self.assertEqual(meta["a"]["height"], 2)
        self.assertEqual(meta["a"]["screen_id"], "home")

    def test_grid_sheet_stdlib_fallback_matches_geometry(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            screens = root / "screens"
            screens.mkdir()
            mod = self.mod
            shot = "only-shot"
            width, height = 80, 48
            rgb = bytes((x * 3) & 0xFF for x in range(width * height * 3))
            (screens / f"{shot}.png").write_bytes(mod.encode_png(width, height, rgb))
            meta = {
                shot: {"name": shot, "screen_id": "home", "width": width, "height": height, "file": "screens/x.png"}
            }
            out = root / "sheet.png"
            with mock.patch.object(mod, "HAS_PIL", False):
                mod.build_grid_sheet("fallback", 1, [shot], screens, meta, out)
            out_w, out_h, _ = mod.read_png_rgb(out)
        pad, _gap, header_h, card_w, card_h, label_h = 28, 20, 68, 560, 336, 54
        self.assertEqual(out_w, pad * 2 + card_w)
        self.assertEqual(out_h, header_h + pad + card_h + label_h + pad)


class TestCatalogGate(_SheetsBase):
    def test_load_catalog_defaults_to_all_46_screens(self) -> None:
        screens, popups, effects, used = self.mod._load_catalog(None)
        self.assertEqual(tuple(screens), self.mod.ALL_46_SCREENS)
        self.assertEqual((popups, effects), ([], []))
        self.assertFalse(used)

    def test_load_catalog_reads_and_deduplicates_json(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            path = pathlib.Path(tmpdir) / "catalog.json"
            path.write_text(
                json.dumps(
                    {
                        "screens": ["home", "home", "xyfx"],
                        "popups": ["p", "p"],
                        "effects": [{"id": "chorus"}, "chorus", "delay"],
                    }
                ),
                encoding="utf-8",
            )
            screens, popups, effects, used = self.mod._load_catalog(path)
        self.assertEqual(screens, ["home", "xyfx"])
        self.assertEqual(popups, ["p"])
        self.assertEqual(effects, ["chorus", "delay"])
        self.assertTrue(used)

    def test_catalog_gate_passes_at_100_percent(self) -> None:
        catalog = {
            "screens": list(self.mod.ALL_46_SCREENS),
            "popups": ["alpha.popup", "beta.popup"],
            "effects": [{"id": "chorus"}, "delay"],
        }
        lines = ["catalog"]
        lines += [f"open {s}" for s in self.mod.ALL_46_SCREENS]
        lines += ["popup alpha.popup", "popup beta.popup", "effect 0 chorus", "effect 0 delay"]
        lines += [f"shot {name}" for name in self.sheet_shot_names()]
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            rc, stderr, out = self.run_main(root, "\n".join(lines) + "\n", catalog)
            self.assertEqual((rc, stderr), (0, ""))
            manifest = json.loads((out / "audit-manifest.json").read_text(encoding="utf-8"))
        self.assertTrue(manifest["catalog_used"])
        self.assertEqual(manifest["screens_covered"], 46)
        self.assertEqual(manifest["missing_screens"], [])
        self.assertEqual(manifest["popups_covered"], 2)
        self.assertEqual(manifest["effects_covered"], 2)
        self.assertEqual(len(manifest["sheets"]), 11)

    def test_catalog_gate_fails_when_a_screen_is_missing(self) -> None:
        catalog = {"screens": ["home", "xyfx"], "popups": [], "effects": []}
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            rc, stderr, out = self.run_main(root, "open home\nshot a\n", catalog)
            self.assertFalse(out.exists())
        self.assertEqual(rc, 1)
        self.assertIn("1/2 ScreenSpec IDs missing", stderr)
        self.assertIn("xyfx", stderr)

    def test_catalog_gate_fails_when_a_popup_is_missing(self) -> None:
        catalog = {"screens": ["home"], "popups": ["missing.popup"], "effects": []}
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            rc, stderr, out = self.run_main(root, "open home\nshot a\n", catalog)
            self.assertFalse(out.exists())
        self.assertEqual(rc, 1)
        self.assertIn("1/1 PopupSpec IDs missing", stderr)
        self.assertIn("missing.popup", stderr)

    def test_catalog_gate_fails_when_an_effect_is_missing(self) -> None:
        catalog = {"screens": ["home"], "popups": [], "effects": [{"id": "chorus"}]}
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            rc, stderr, out = self.run_main(root, "open home\nshot a\n", catalog)
            self.assertFalse(out.exists())
        self.assertEqual(rc, 1)
        self.assertIn("1/1 Effect IDs missing", stderr)
        self.assertIn("chorus", stderr)

    def test_catalog_gate_reports_unreadable_catalog(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            cap = root / "script.capture"
            cap.write_text("open home\nshot a\n", encoding="utf-8")
            stderr = io.StringIO()
            argv = [
                "build-ui-audit-sheets.py",
                "--raw",
                str(root / "raw"),
                "--capture",
                str(cap),
                "--catalog",
                str(root / "absent.json"),
                "--out",
                str(root / "out"),
            ]
            with mock.patch.object(sys, "argv", argv), contextlib.redirect_stderr(stderr):
                rc = self.mod.main()
        self.assertEqual(rc, 1)
        self.assertIn("failed to load catalog", stderr.getvalue())


class TestMain(_SheetsBase):
    def test_main_requires_all_cli_arguments(self) -> None:
        stderr = io.StringIO()
        with (
            mock.patch.object(sys, "argv", ["build-ui-audit-sheets.py"]),
            contextlib.redirect_stderr(stderr),
            self.assertRaises(SystemExit) as ctx,
        ):
            self.mod.main()
        self.assertEqual(ctx.exception.code, 2)
        self.assertIn("--raw", stderr.getvalue())

    def test_main_reports_missing_screens_without_touching_raw_dir(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            cap = root / "partial.capture"
            cap.write_text("open home\nshot only-home\n", encoding="utf-8")
            out = root / "out"
            stderr = io.StringIO()
            argv = ["build-ui-audit-sheets.py", "--raw", str(root / "raw"), "--capture", str(cap), "--out", str(out)]
            with mock.patch.object(sys, "argv", argv), contextlib.redirect_stderr(stderr):
                rc = self.mod.main()
            self.assertEqual(rc, 1)
            self.assertIn("45/46 ScreenSpec IDs missing", stderr.getvalue())
            self.assertFalse(out.exists())

    def test_main_missing_screen_in_full_capture_fails_before_conversion(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            rc, stderr, out = self.run_main(root, self.full_capture_text(skip_screen="xyfx"))
            self.assertFalse(out.exists())
        self.assertEqual(rc, 1)
        self.assertIn("1/46 ScreenSpec IDs missing", stderr)
        self.assertIn("xyfx", stderr)

    def test_main_missing_sheet_shot_returns_error(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            rc, stderr, _out = self.run_main(root, self.full_capture_text(drop_shot="core-home-global"))
        self.assertEqual(rc, 1)
        self.assertIn("core-home-global", stderr)

    def test_main_without_catalog_builds_all_eleven_sheets(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            rc, stderr, out = self.run_main(root, self.full_capture_text())
            self.assertEqual((rc, stderr), (0, ""))
            manifest = json.loads((out / "audit-manifest.json").read_text(encoding="utf-8"))
        self.assertFalse(manifest["catalog_used"])
        self.assertEqual(manifest["screens_covered"], 46)
        self.assertEqual(manifest["resolution"], "800x480")
        self.assertEqual(len(manifest["sheets"]), 11)

    def test_main_stdlib_end_to_end_with_one_sheet(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            raw = root / "raw"
            out = root / "out"
            shot = "tiny-shot"
            _write_ppm(raw / f"{shot}.ppm", width=16, height=9)
            cap = root / "tiny.capture"
            cap.write_text(f"open home\nshot {shot}\n", encoding="utf-8")
            catalog = root / "catalog.json"
            catalog.write_text(json.dumps({"screens": ["home"], "popups": [], "effects": []}), encoding="utf-8")
            one_sheet = [("sheet-only.png", "only", 1, [shot])]
            argv = [
                "build-ui-audit-sheets.py",
                "--raw",
                str(raw),
                "--capture",
                str(cap),
                "--catalog",
                str(catalog),
                "--out",
                str(out),
            ]
            with (
                mock.patch.object(sys, "argv", argv),
                mock.patch.object(self.mod, "SHEETS", one_sheet),
                mock.patch.object(self.mod, "HAS_PIL", False),
            ):
                rc = self.mod.main()
            self.assertEqual(rc, 0)
            self.assertTrue((out / "sheet-only.png").is_file())
            self.assertEqual(self.mod.read_png_rgb(out / f"screens/{shot}.png"), (16, 9, bytes((24, 48, 96)) * 144))
            manifest = json.loads((out / "audit-manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(manifest["total_shots"], 1)
        self.assertEqual(manifest["sheets"][0]["file"], "sheet-only.png")


if __name__ == "__main__":
    unittest.main()
