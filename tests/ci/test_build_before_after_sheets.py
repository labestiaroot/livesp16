#!/usr/bin/env python3
"""Executable tests for tools/media/build-before-after-sheets.py."""

from __future__ import annotations

import ast
import hashlib
import importlib.util
import json
import pathlib
import struct
import subprocess
import sys
import tempfile
import tokenize
import unittest
import zlib
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
SCRIPT_PATH = REPO_ROOT / "tools" / "media" / "build-before-after-sheets.py"
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"


def _load_module():
    spec = importlib.util.spec_from_file_location("build_before_after_sheets", SCRIPT_PATH)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Unable to load module spec from {SCRIPT_PATH}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _png_chunks(data: bytes) -> list[tuple[bytes, bytes]]:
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


def _pixel(rgb: bytes, width: int, x: int, y: int) -> tuple[int, int, int]:
    off = (y * width + x) * 3
    return (rgb[off], rgb[off + 1], rgb[off + 2])


def _make_png(
    width: int,
    height: int,
    pixels: bytes,
    color_type: int = 2,
    compresslevel: int = 6,
    text: str | None = None,
) -> bytes:
    bpp = 3 if color_type == 2 else 4
    stride = width * bpp
    raw = bytearray((stride + 1) * height)
    for y in range(height):
        off = y * (stride + 1)
        raw[off] = 0
        raw[off + 1 : off + 1 + stride] = pixels[y * stride : (y + 1) * stride]
    idat = zlib.compress(bytes(raw), level=compresslevel)

    def chunk(tag: bytes, payload: bytes) -> bytes:
        crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", width, height, 8, color_type, 0, 0, 0)
    out = PNG_SIGNATURE + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat)
    if text is not None:
        out += chunk(b"tEXt", text.encode("latin-1") + b"\x00" + b"x")
    out += chunk(b"IEND", b"")
    return out


def _rgba_pixels(rgb: bytes, alpha: int) -> bytes:
    count = len(rgb) // 3
    out = bytearray(count * 4)
    for i in range(count):
        out[i * 4] = rgb[i * 3]
        out[i * 4 + 1] = rgb[i * 3 + 1]
        out[i * 4 + 2] = rgb[i * 3 + 2]
        out[i * 4 + 3] = alpha
    return bytes(out)


class _Base(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()


class TestLayoutConstants(_Base):
    def test_constants(self) -> None:
        mod = self.mod
        self.assertEqual(mod.PANEL_W, 800)
        self.assertEqual(mod.PANEL_H, 480)
        self.assertEqual(mod.PAD, 24)
        self.assertEqual(mod.CARD_PAD, 12)
        self.assertEqual(mod.PANEL_GAP, 24)
        self.assertEqual(mod.ROW_GAP, 24)
        self.assertEqual(mod.HEADER_H, 76)
        self.assertEqual(mod.ROW_HEADER_H, 56)

    def test_stdlib_only_imports(self) -> None:
        source = SCRIPT_PATH.read_text(encoding="utf-8")
        tree = ast.parse(source)
        imported: list[str] = []
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                for alias in node.names:
                    imported.append(alias.name.split(".")[0])
            elif isinstance(node, ast.ImportFrom) and node.module and node.level == 0:
                imported.append(node.module.split(".")[0])
        for name in imported:
            self.assertIn(name, sys.stdlib_module_names, name)

    def test_no_todo_fixme_tbd_in_comments(self) -> None:
        with SCRIPT_PATH.open("r", encoding="utf-8") as handle:
            tokens = tokenize.generate_tokens(handle.readline)
            comments = [tok.string for tok in tokens if tok.type == tokenize.COMMENT]
        for comment in comments:
            upper = comment.upper()
            for needle in ("TODO", "FIXME", "TBD"):
                self.assertNotIn(needle, upper, comment)


class TestResolveAndScan(_Base):
    def test_resolve_png_dir_regular_file_named_screens(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            base = pathlib.Path(tmpdir) / "base"
            base.mkdir()
            (base / "screens").write_text("not a dir", encoding="utf-8")
            resolved = self.mod.resolve_png_dir(base)
            self.assertEqual(resolved, base)

    def test_resolve_png_dir_screens_subdir(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            base = pathlib.Path(tmpdir) / "base"
            base.mkdir()
            screens = base / "screens"
            screens.mkdir()
            self.assertEqual(self.mod.resolve_png_dir(base), screens)

    def test_scan_pngs_sorted_direct_only(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            d = pathlib.Path(tmpdir)
            (d / "b.png").write_bytes(b"x")
            (d / "a.png").write_bytes(b"x")
            (d / "c.png").write_bytes(b"x")
            sub = d / "sub"
            sub.mkdir()
            (sub / "z.png").write_bytes(b"x")
            (d / "note.txt").write_bytes(b"x")
            result = self.mod.scan_pngs(d)
            self.assertEqual(list(result.keys()), ["a", "b", "c"])
            self.assertNotIn("z", result)
            self.assertNotIn("note", result)


class TestCountChangedPixels(_Base):
    def test_identical(self) -> None:
        w, h = 800, 480
        buf = bytes([7, 8, 9]) * (w * h)
        changed, total = self.mod.count_changed_pixels(w, h, buf, w, h, buf)
        self.assertEqual(changed, 0)
        self.assertEqual(total, w * h)

    def test_exact_rectangle(self) -> None:
        w, h = 800, 480
        before = bytearray(w * h * 3)
        after = bytearray(before)
        rx, ry, rw, rh = 100, 50, 200, 100
        for y in range(ry, ry + rh):
            for x in range(rx, rx + rw):
                off = (y * w + x) * 3
                after[off : off + 3] = bytes((255, 0, 0))
        changed, total = self.mod.count_changed_pixels(
            w, h, bytes(before), w, h, bytes(after)
        )
        self.assertEqual(changed, rw * rh)
        self.assertEqual(total, w * h)

    def test_zero_size(self) -> None:
        changed, total = self.mod.count_changed_pixels(0, 0, b"", 0, 0, b"")
        self.assertEqual((changed, total), (0, 0))

    def test_nested_dimension_mismatch(self) -> None:
        before = bytes([0, 0, 0]) * (4 * 4)
        after = bytes([0, 0, 0]) * (2 * 2)
        changed, total = self.mod.count_changed_pixels(4, 4, before, 2, 2, after)
        self.assertEqual(total, 16)
        self.assertEqual(changed, 16 - 4)
        after2 = bytes([255, 255, 255]) * (2 * 2)
        changed2, _ = self.mod.count_changed_pixels(4, 4, before, 2, 2, after2)
        self.assertEqual(changed2, 16)

    def test_cross_aspect_dimension_mismatch(self) -> None:
        before = bytes([0, 0, 0]) * (6 * 4)
        after = bytes([0, 0, 0]) * (3 * 2)
        changed, total = self.mod.count_changed_pixels(6, 4, before, 3, 2, after)
        self.assertEqual(total, 24)
        self.assertEqual(changed, 24 - 6)


class TestBlitAndBadge(_Base):
    def test_blit_rgb_1to1_in_bounds(self) -> None:
        src = bytes([1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12])
        canvas = self.mod.StdlibCanvas(4, 4, (0, 0, 0))
        self.mod.blit_rgb_1to1(canvas, 2, 2, src, 0, 0)
        rgb = bytes(canvas.buf)
        self.assertEqual(_pixel(rgb, 4, 0, 0), (1, 2, 3))
        self.assertEqual(_pixel(rgb, 4, 1, 0), (4, 5, 6))
        self.assertEqual(_pixel(rgb, 4, 0, 1), (7, 8, 9))
        self.assertEqual(_pixel(rgb, 4, 1, 1), (10, 11, 12))

    def test_blit_rgb_1to1_out_of_bounds_fallback(self) -> None:
        src = bytes([1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12])
        canvas = self.mod.StdlibCanvas(4, 4, (0, 0, 0))
        mock_bs = mock.MagicMock()
        canvas.blit_scaled = mock_bs
        self.mod.blit_rgb_1to1(canvas, 2, 2, src, 3, 3)
        mock_bs.assert_called_once_with(2, 2, src, 3, 3, 2, 2)

    def test_badge_spec(self) -> None:
        mod = self.mod
        entry = {"status": "modified", "changed_pct": 1.23456, "changed_pixels": 42}
        label, color = mod._badge_spec(entry)
        self.assertEqual(label, "MODIFIED  1.23% (42 px)")
        self.assertEqual(color, mod.MODIFIED_COLOR)

        label2, color2 = mod._badge_spec({"status": "added"})
        self.assertEqual(label2, "ADDED  (NEW IN BLOQUE 4)")
        self.assertEqual(color2, mod.ADDED_COLOR)

        label3, color3 = mod._badge_spec({"status": "purged"})
        self.assertEqual(label3, "PURGED  (PURGED IN BLOQUE 4)")
        self.assertEqual(color3, mod.PURGED_COLOR)


class TestEndToEndCLI(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def _run(self, before: pathlib.Path, after: pathlib.Path, out: pathlib.Path, extra: list[str] | None = None) -> subprocess.CompletedProcess:
        cmd = [sys.executable, str(SCRIPT_PATH), "--before", str(before), "--after", str(after), "--out", str(out)]
        if extra:
            cmd.extend(extra)
        return subprocess.run(cmd, check=False, capture_output=True, text=True)

    def _make_simple_dirs(self, root: pathlib.Path, before_shots: dict[str, bytes], after_shots: dict[str, bytes], before_screens: bool = False, after_screens: bool = False):
        before_base = root / "before"
        after_base = root / "after"
        before_dir = before_base / "screens" if before_screens else before_base
        after_dir = after_base / "screens" if after_screens else after_base
        before_dir.mkdir(parents=True, exist_ok=True)
        after_dir.mkdir(parents=True, exist_ok=True)
        for name, data in before_shots.items():
            (before_dir / (name + ".png")).write_bytes(data)
        for name, data in after_shots.items():
            (after_dir / (name + ".png")).write_bytes(data)
        return before_base, after_base

    def test_full_end_to_end(self) -> None:
        mod = self.mod
        w, h = 800, 480
        black = bytes([0, 0, 0]) * (w * h)
        after_arr = bytearray(black)
        for i in range(3840):
            after_arr[i * 3 : i * 3 + 3] = bytes([255, 255, 255])
        modified_after = bytes(after_arr)

        same_png = _make_png(w, h, bytes([1, 1, 1]) * (w * h))

        rgb = bytes([10, 20, 30]) * (w * h)
        alpha_before = _make_png(w, h, _rgba_pixels(rgb, 0), 6)
        alpha_after = _make_png(w, h, _rgba_pixels(rgb, 255), 6)

        recomp_before = _make_png(w, h, bytes([5, 6, 7]) * (w * h), 2, compresslevel=1)
        recomp_after = _make_png(w, h, bytes([5, 6, 7]) * (w * h), 2, compresslevel=9, text="x")

        added_png = _make_png(w, h, bytes([7, 8, 9]) * (w * h))
        purged_before = _make_png(w, h, black)

        before_shots = {
            "mod-shot": _make_png(w, h, black),
            "same-shot": same_png,
            "alpha-shot": alpha_before,
            "recomp-shot": recomp_before,
            "purged-shot": purged_before,
        }
        after_shots = {
            "mod-shot": _make_png(w, h, modified_after),
            "same-shot": same_png,
            "alpha-shot": alpha_after,
            "recomp-shot": recomp_after,
            "added-shot": added_png,
        }

        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            before_base, after_base = self._make_simple_dirs(root, before_shots, after_shots)
            out = root / "out"
            proc = self._run(before_base, after_base, out)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertNotIn("Traceback", proc.stderr)

            manifest = json.loads((out / "before-after-manifest.json").read_text(encoding="utf-8"))

            self.assertEqual(set(manifest.keys()), {"before_dir", "after_dir", "before_label", "after_label", "rows_per_sheet", "counts", "sheets", "shots"})
            self.assertIsInstance(manifest["before_dir"], str)
            self.assertIsInstance(manifest["after_dir"], str)
            self.assertEqual(manifest["before_label"], "ANTES (PR #165)")
            self.assertEqual(manifest["after_label"], "DESPUES (Bloque 4)")
            self.assertIsInstance(manifest["rows_per_sheet"], int)
            self.assertIsInstance(manifest["counts"], dict)
            self.assertIsInstance(manifest["sheets"], list)
            self.assertIsInstance(manifest["shots"], list)

            counts = manifest["counts"]
            self.assertEqual(set(counts.keys()), {"total_before", "total_after", "modified", "unchanged", "purged", "added", "rendered_rows", "sheets"})
            for v in counts.values():
                self.assertIsInstance(v, int)
            self.assertEqual(counts["total_before"], 5)
            self.assertEqual(counts["total_after"], 5)
            self.assertEqual(counts["modified"], 1)
            self.assertEqual(counts["unchanged"], 3)
            self.assertEqual(counts["added"], 1)
            self.assertEqual(counts["purged"], 1)
            self.assertEqual(counts["rendered_rows"], 3)
            self.assertEqual(counts["sheets"], 1)

            self.assertEqual(len(manifest["sheets"]), 1)
            sr = manifest["sheets"][0]
            self.assertEqual(set(sr.keys()), {"file", "row_count", "shots"})
            self.assertIsInstance(sr["file"], str)
            self.assertIsInstance(sr["row_count"], int)
            self.assertIsInstance(sr["shots"], list)
            self.assertEqual(sr["row_count"], 3)
            self.assertEqual(sr["shots"], ["mod-shot", "added-shot", "purged-shot"])
            self.assertEqual(sr["file"], "before-after-01.png")

            shot_keys = {"shot", "status", "before_sha256", "after_sha256", "changed_pixels", "changed_pct", "sheet"}
            for s in manifest["shots"]:
                self.assertEqual(set(s.keys()), shot_keys)
                self.assertIsInstance(s["shot"], str)
                self.assertIsInstance(s["status"], str)
                self.assertTrue(s["before_sha256"] is None or isinstance(s["before_sha256"], str))
                self.assertTrue(s["after_sha256"] is None or isinstance(s["after_sha256"], str))
                self.assertIsInstance(s["changed_pixels"], int)
                self.assertIsInstance(s["changed_pct"], (int, float))
                self.assertTrue(s["sheet"] is None or isinstance(s["sheet"], str))

            by_shot = {s["shot"]: s for s in manifest["shots"]}
            ms = by_shot["mod-shot"]
            self.assertEqual(ms["status"], "modified")
            self.assertEqual(ms["changed_pixels"], 3840)
            self.assertEqual(ms["changed_pct"], 1.0)
            self.assertEqual(ms["sheet"], "before-after-01.png")
            self.assertEqual(ms["before_sha256"], hashlib.sha256(before_shots["mod-shot"]).hexdigest())
            self.assertEqual(ms["after_sha256"], hashlib.sha256(after_shots["mod-shot"]).hexdigest())

            for name in ("same-shot", "alpha-shot", "recomp-shot"):
                s = by_shot[name]
                self.assertEqual(s["status"], "unchanged")
                self.assertEqual(s["changed_pixels"], 0)
                self.assertEqual(s["changed_pct"], 0.0)
                self.assertIsNone(s["sheet"])
            self.assertEqual(by_shot["same-shot"]["before_sha256"], by_shot["same-shot"]["after_sha256"])
            self.assertNotEqual(by_shot["alpha-shot"]["before_sha256"], by_shot["alpha-shot"]["after_sha256"])
            self.assertNotEqual(by_shot["recomp-shot"]["before_sha256"], by_shot["recomp-shot"]["after_sha256"])

            ad = by_shot["added-shot"]
            self.assertEqual(ad["status"], "added")
            self.assertIsNone(ad["before_sha256"])
            self.assertEqual(ad["after_sha256"], hashlib.sha256(after_shots["added-shot"]).hexdigest())
            self.assertEqual(ad["changed_pixels"], w * h)
            self.assertEqual(ad["changed_pct"], 100.0)
            self.assertEqual(ad["sheet"], "before-after-01.png")

            pu = by_shot["purged-shot"]
            self.assertEqual(pu["status"], "purged")
            self.assertEqual(pu["before_sha256"], hashlib.sha256(before_shots["purged-shot"]).hexdigest())
            self.assertIsNone(pu["after_sha256"])
            self.assertEqual(pu["changed_pixels"], w * h)
            self.assertEqual(pu["changed_pct"], 100.0)
            self.assertEqual(pu["sheet"], "before-after-01.png")

            self.assertNotIn("same-shot", sr["shots"])
            self.assertNotIn("alpha-shot", sr["shots"])
            self.assertNotIn("recomp-shot", sr["shots"])

            sheet_path = out / "before-after-01.png"
            data = sheet_path.read_bytes()
            self.assertEqual(data[:8], PNG_SIGNATURE)
            chunks = _png_chunks(data)
            self.assertEqual(next(t for t, _ in chunks), b"IHDR")
            self.assertEqual(chunks[-1][0], b"IEND")
            ihdr = chunks[0][1]
            width, height = struct.unpack(">II", ihdr[:8])
            self.assertEqual((width, height), (1696, 1852))

            _w, _h, rgb = mod.read_png_rgb(sheet_path)
            PAD = mod.PAD
            CARD_PAD = mod.CARD_PAD
            PANEL_W = mod.PANEL_W
            PANEL_GAP = mod.PANEL_GAP
            HEADER_H = mod.HEADER_H
            ROW_HEADER_H = mod.ROW_HEADER_H
            ROW_GAP = mod.ROW_GAP
            row_h = CARD_PAD + ROW_HEADER_H + mod.PANEL_H + CARD_PAD
            left_x = PAD + CARD_PAD
            right_x = left_x + PANEL_W + PANEL_GAP

            card_y0 = HEADER_H + PAD
            panel_y0 = card_y0 + CARD_PAD + ROW_HEADER_H
            self.assertEqual(_pixel(rgb, _w, left_x, panel_y0), (0, 0, 0))
            self.assertEqual(_pixel(rgb, _w, right_x, panel_y0), (255, 255, 255))

            card_y1 = HEADER_H + PAD + 1 * (row_h + ROW_GAP)
            panel_y1 = card_y1 + CARD_PAD + ROW_HEADER_H
            self.assertEqual(_pixel(rgb, _w, left_x + 2, panel_y1 + 2), mod.SURFACE2)
            self.assertEqual(_pixel(rgb, _w, right_x, panel_y1), (7, 8, 9))

            card_y2 = HEADER_H + PAD + 2 * (row_h + ROW_GAP)
            panel_y2 = card_y2 + CARD_PAD + ROW_HEADER_H
            self.assertEqual(_pixel(rgb, _w, left_x, panel_y2), (0, 0, 0))
            self.assertEqual(_pixel(rgb, _w, right_x + 2, panel_y2 + 2), mod.SURFACE2)

    def test_multi_sheet_pagination(self) -> None:
        mod = self.mod
        w, h = 800, 480
        before_shots = {}
        after_shots = {}
        for i in range(1, 6):
            name = f"m{i}"
            before_shots[name] = _make_png(w, h, bytes([0, 0, 0]) * (w * h))
            after_shots[name] = _make_png(w, h, bytes([255, 255, 255]) * (w * h))
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            before_base, after_base = self._make_simple_dirs(root, before_shots, after_shots)
            out = root / "out"
            proc = self._run(before_base, after_base, out, ["--rows-per-sheet", "2"])
            self.assertEqual(proc.returncode, 0, proc.stderr)
            manifest = json.loads((out / "before-after-manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["counts"]["sheets"], 3)
            self.assertEqual(manifest["counts"]["rendered_rows"], 5)
            dims = []
            for rec in manifest["sheets"]:
                p = out / rec["file"]
                _w, _h, _ = mod.read_png_rgb(p)
                dims.append((_w, _h))
            self.assertEqual(dims, [(1696, 1268), (1696, 1268), (1696, 684)])
            self.assertEqual([r["row_count"] for r in manifest["sheets"]], [2, 2, 1])

    def test_sheet_dimensions_one_to_four_rows(self) -> None:
        mod = self.mod
        w, h = 800, 480
        expected = {1: (1696, 684), 2: (1696, 1268), 3: (1696, 1852), 4: (1696, 2436)}
        for n in (1, 2, 3, 4):
            with tempfile.TemporaryDirectory() as tmpdir:
                root = pathlib.Path(tmpdir)
                before_shots = {}
                after_shots = {}
                for i in range(n):
                    name = f"r{i}"
                    before_shots[name] = _make_png(w, h, bytes([0, 0, 0]) * (w * h))
                    after_shots[name] = _make_png(w, h, bytes([255, 255, 255]) * (w * h))
                before_base, after_base = self._make_simple_dirs(root, before_shots, after_shots)
                out = root / "out"
                proc = self._run(before_base, after_base, out, ["--rows-per-sheet", str(n)])
                self.assertEqual(proc.returncode, 0, proc.stderr)
                sheet = out / "before-after-01.png"
                _w, _h, _ = mod.read_png_rgb(sheet)
                self.assertEqual((_w, _h), expected[n])

    def test_custom_labels(self) -> None:
        w, h = 800, 480
        before_shots = {"x": _make_png(w, h, bytes([0, 0, 0]) * (w * h))}
        after_shots = {"x": _make_png(w, h, bytes([255, 255, 255]) * (w * h))}
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            before_base, after_base = self._make_simple_dirs(root, before_shots, after_shots)
            out = root / "out"
            proc = self._run(before_base, after_base, out, ["--before-label", "BEFORE X", "--after-label", "AFTER Y"])
            self.assertEqual(proc.returncode, 0, proc.stderr)
            manifest = json.loads((out / "before-after-manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["before_label"], "BEFORE X")
            self.assertEqual(manifest["after_label"], "AFTER Y")

    def test_screens_subdir_resolution_cases(self) -> None:
        w, h = 800, 480
        before_png = _make_png(w, h, bytes([0, 0, 0]) * (w * h))
        after_png = _make_png(w, h, bytes([255, 255, 255]) * (w * h))
        cases = [
            (True, True),
            (True, False),
            (False, True),
            (False, False),
        ]
        for bs, as_ in cases:
            with self.subTest(before_screens=bs, after_screens=as_), tempfile.TemporaryDirectory() as tmpdir:
                root = pathlib.Path(tmpdir)
                before_base, after_base = self._make_simple_dirs(
                    root, {"s": before_png}, {"s": after_png}, before_screens=bs, after_screens=as_
                )
                out = root / "out"
                proc = self._run(before_base, after_base, out)
                self.assertEqual(proc.returncode, 0, proc.stderr)
                manifest = json.loads((out / "before-after-manifest.json").read_text(encoding="utf-8"))
                before_dir = pathlib.Path(manifest["before_dir"])
                after_dir = pathlib.Path(manifest["after_dir"])
                self.assertEqual(before_dir.name == "screens", bs)
                self.assertEqual(after_dir.name == "screens", as_)

    def test_dimension_mismatch_end_to_end(self) -> None:
        before_big = _make_png(800, 480, bytes([0, 0, 0]) * (800 * 480))
        after_small = _make_png(400, 240, bytes([255, 255, 255]) * (400 * 240))
        before_16 = _make_png(16, 16, bytes([0, 0, 0]) * (16 * 16))
        after_8 = _make_png(8, 12, bytes([255, 255, 255]) * (8 * 12))
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            before_dir = root / "before"
            after_dir = root / "after"
            before_dir.mkdir()
            after_dir.mkdir()
            (before_dir / "big.png").write_bytes(before_big)
            (after_dir / "big.png").write_bytes(after_small)
            (before_dir / "small.png").write_bytes(before_16)
            (after_dir / "small.png").write_bytes(after_8)
            out = root / "out"
            proc = self._run(before_dir, after_dir, out)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            manifest = json.loads((out / "before-after-manifest.json").read_text(encoding="utf-8"))
            by_shot = {s["shot"]: s for s in manifest["shots"]}
            self.assertEqual(by_shot["big"]["status"], "modified")
            self.assertEqual(by_shot["big"]["changed_pixels"], 800 * 480)
            self.assertEqual(by_shot["big"]["changed_pct"], 100.0)
            self.assertEqual(by_shot["small"]["status"], "modified")
            self.assertEqual(by_shot["small"]["changed_pixels"], 16 * 16)
            self.assertEqual(by_shot["small"]["changed_pct"], 100.0)

    def test_rows_per_sheet_invalid_exits_2(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            before = root / "before"
            after = root / "after"
            before.mkdir()
            after.mkdir()
            for val in (0, -3):
                out = root / f"out{val}"
                proc = self._run(before, after, out, ["--rows-per-sheet", str(val)])
                self.assertEqual(proc.returncode, 2)
                self.assertNotIn("Traceback", proc.stderr)

    def test_empty_dirs_exit_0_zero_sheets(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            before = root / "before"
            after = root / "after"
            before.mkdir()
            after.mkdir()
            out = root / "out"
            proc = self._run(before, after, out)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            manifest = json.loads((out / "before-after-manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["counts"]["sheets"], 0)
            self.assertEqual(manifest["counts"]["rendered_rows"], 0)
            self.assertFalse(any(out.glob("before-after-*.png")))

    def test_missing_dirs_exit_1_no_traceback(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            before = root / "no-before"
            after = root / "no-after"
            out = root / "out"
            proc = self._run(before, after, out)
            self.assertEqual(proc.returncode, 1)
            self.assertNotIn("Traceback", proc.stderr)

    def test_corrupt_png_exit_1_no_traceback(self) -> None:
        w, h = 800, 480
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            before = root / "before"
            after = root / "after"
            before.mkdir()
            after.mkdir()
            (before / "shot.png").write_bytes(b"not a png")
            (after / "shot.png").write_bytes(_make_png(w, h, bytes([1, 2, 3]) * (w * h)))
            out = root / "out"
            proc = self._run(before, after, out)
            self.assertEqual(proc.returncode, 1)
            self.assertNotIn("Traceback", proc.stderr)


if __name__ == "__main__":
    unittest.main()
