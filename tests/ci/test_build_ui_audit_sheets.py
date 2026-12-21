#!/usr/bin/env python3
"""Executable tests for tools/media/build-ui-audit-sheets.py."""

from __future__ import annotations

import contextlib
import importlib.util
import io
import json
import math
import pathlib
import subprocess
import sys
import tempfile
import types
import unittest
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
SCRIPT_PATH = REPO_ROOT / "tools" / "media" / "build-ui-audit-sheets.py"
HAS_PIL = importlib.util.find_spec("PIL") is not None


def _load_module(allow_pil_stub: bool = False):
    """Load build-ui-audit-sheets.py; stub top-level PIL import only when Pillow is absent."""
    saved: dict[str, object] = {}
    injected = False
    if not HAS_PIL and allow_pil_stub:
        injected = True
        for key in ("PIL", "PIL.Image", "PIL.ImageDraw", "PIL.ImageFont"):
            if key in sys.modules:
                saved[key] = sys.modules[key]
        pil = types.ModuleType("PIL")
        pil.Image = types.SimpleNamespace()
        pil.ImageDraw = types.SimpleNamespace()
        pil.ImageFont = types.SimpleNamespace(FreeTypeFont=object)
        sys.modules["PIL"] = pil
        sys.modules["PIL.Image"] = pil.Image
        sys.modules["PIL.ImageDraw"] = pil.ImageDraw
        sys.modules["PIL.ImageFont"] = pil.ImageFont
    try:
        spec = importlib.util.spec_from_file_location("build_ui_audit_sheets", SCRIPT_PATH)
        if spec is None or spec.loader is None:
            raise RuntimeError(f"Unable to load module spec from {SCRIPT_PATH}")
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        return mod
    finally:
        if injected:
            for key in ("PIL", "PIL.Image", "PIL.ImageDraw", "PIL.ImageFont"):
                if key in saved:
                    sys.modules[key] = saved[key]  # type: ignore[assignment]
                else:
                    sys.modules.pop(key, None)


def _write_ppm(path: pathlib.Path, width: int = 800, height: int = 480, rgb: tuple[int, int, int] = (24, 48, 96)) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    header = f"P6\n{width} {height}\n255\n".encode("ascii")
    row = bytes(rgb) * width
    path.write_bytes(header + row * height)


def _all_sheet_shots(mod) -> list[str]:
    names: list[str] = []
    seen: set[str] = set()
    for _filename, _title, _cols, shot_names in mod.SHEETS:
        for name in shot_names:
            if name not in seen:
                seen.add(name)
                names.append(name)
    return names


def _build_full_capture_text(mod, skip_screen: str | None = None, drop_shot: str | None = None) -> tuple[str, list[str]]:
    lines = ["# synthetic capture covering all 53 screens and all sheet shots"]
    shots: list[str] = []
    for idx, screen_id in enumerate(mod.ALL_53_SCREENS):
        if screen_id == skip_screen:
            continue
        shot_name = f"cov-{idx:02d}"
        lines.append(f"open {screen_id}")
        lines.append(f"shot {shot_name}")
        shots.append(shot_name)
    lines.append("home")
    for name in _all_sheet_shots(mod):
        if name == drop_shot:
            continue
        lines.append(f"shot {name}")
        shots.append(name)
    return "\n".join(lines) + "\n", shots


class TestBuildUiAuditSheetsPure(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module(allow_pil_stub=True)

    def test_constants_and_sheet_layout_invariants(self) -> None:
        self.assertEqual(len(self.mod.ALL_53_SCREENS), 53)
        self.assertEqual(len(set(self.mod.ALL_53_SCREENS)), 53)
        self.assertEqual(len(self.mod.SHEETS), 8)
        filenames = [entry[0] for entry in self.mod.SHEETS]
        self.assertEqual(len(set(filenames)), 8)
        self.assertIn("sheet-07-bars-and-chrome-atlas.png", filenames)
        for filename, title, cols, names in self.mod.SHEETS:
            self.assertTrue(filename.endswith(".png"))
            self.assertTrue(title)
            self.assertGreater(cols, 0)
            self.assertGreater(len(names), 0)
            self.assertEqual(len(names), len(set(names)))
            # Expected grid row count math matches build_grid_sheet.
            self.assertGreaterEqual(math.ceil(len(names) / cols), 1)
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
            for ch in color:
                self.assertGreaterEqual(ch, 0)
                self.assertLessEqual(ch, 255)

    def test_parse_capture_tracks_open_expect_home_comments_and_blanks(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            cap = pathlib.Path(tmpdir) / "sample.capture"
            cap.write_text(
                "# header comment\n"
                "\n"
                "shot default-home\n"
                "open mixer  # inline comment\n"
                "shot mixer-1\n"
                "expect utility.info\n"
                "shot util-info\n"
                "home\n"
                "shot back-home\n"
                "open\n"
                "expect\n"
                "shot\n"
                "noop ignored\n",
                encoding="utf-8",
            )
            parsed = self.mod.parse_capture(cap)
        self.assertEqual(
            parsed,
            [
                ("default-home", "home"),
                ("mixer-1", "mixer"),
                ("util-info", "utility.info"),
                ("back-home", "home"),
            ],
        )

    def test_main_requires_all_cli_arguments(self) -> None:
        stderr = io.StringIO()
        with mock.patch.object(sys, "argv", ["build-ui-audit-sheets.py"]), contextlib.redirect_stderr(stderr):
            with self.assertRaises(SystemExit) as ctx:
                self.mod.main()
        self.assertEqual(ctx.exception.code, 2)
        self.assertIn("--raw", stderr.getvalue())

    def test_main_reports_missing_screens_without_touching_raw_dir(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            cap = root / "partial.capture"
            cap.write_text("open home\nshot only-home\n", encoding="utf-8")
            raw = root / "raw"
            out = root / "out"
            stderr = io.StringIO()
            with (
                mock.patch.object(
                    sys,
                    "argv",
                    ["build-ui-audit-sheets.py", "--raw", str(raw), "--capture", str(cap), "--out", str(out)],
                ),
                contextlib.redirect_stderr(stderr),
            ):
                rc = self.mod.main()
            self.assertEqual(rc, 1)
            self.assertIn("52/53 ScreenSpec IDs missing", stderr.getvalue())
            self.assertFalse(out.exists())

    def test_main_missing_screen_in_full_capture_fails_before_conversion(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            text, _shots = _build_full_capture_text(self.mod, skip_screen="utility.keyboardMap")
            cap = root / "missing_one.capture"
            cap.write_text(text, encoding="utf-8")
            stderr = io.StringIO()
            with (
                mock.patch.object(
                    sys,
                    "argv",
                    [
                        "build-ui-audit-sheets.py",
                        "--raw",
                        str(root / "raw"),
                        "--capture",
                        str(cap),
                        "--out",
                        str(root / "out"),
                    ],
                ),
                contextlib.redirect_stderr(stderr),
            ):
                rc = self.mod.main()
        self.assertEqual(rc, 1)
        self.assertIn("1/53 ScreenSpec IDs missing", stderr.getvalue())
        self.assertIn("utility.keyboardMap", stderr.getvalue())

    def test_main_missing_sheet_shot_returns_error(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            raw = root / "raw"
            out = root / "out"
            cap = root / "missing_shot.capture"
            text, shots = _build_full_capture_text(self.mod, drop_shot="core-home-global")
            cap.write_text(text, encoding="utf-8")
            fake_meta = {
                name: {
                    "name": name,
                    "screen_id": "home",
                    "width": 800,
                    "height": 480,
                    "file": f"screens/{name}.png",
                }
                for name in shots
            }
            stderr = io.StringIO()
            with (
                mock.patch.object(self.mod, "convert_ppms", return_value=fake_meta),
                mock.patch.object(
                    sys,
                    "argv",
                    ["build-ui-audit-sheets.py", "--raw", str(raw), "--capture", str(cap), "--out", str(out)],
                ),
                contextlib.redirect_stderr(stderr),
            ):
                rc = self.mod.main()
        self.assertEqual(rc, 1)
        self.assertIn("core-home-global", stderr.getvalue())

    def test_grid_and_bars_sheet_math_matches_expected_output_size(self) -> None:
        if not HAS_PIL:
            self.skipTest("Pillow (PIL) is not installed")
        mod = _load_module(allow_pil_stub=False)
        from PIL import Image

        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            raw = root / "raw"
            out = root / "out"
            screens_dir = out / "screens"
            text, shots = _build_full_capture_text(mod)
            cap = root / "all.capture"
            cap.write_text(text, encoding="utf-8")
            for idx, name in enumerate(shots):
                _write_ppm(raw / f"{name}.ppm", width=800, height=480, rgb=((idx * 7) % 256, 64, 128))
            parsed = mod.parse_capture(cap)
            meta = mod.convert_ppms(raw, screens_dir, parsed)
            self.assertEqual(len(meta), len(shots))
            sample_meta = meta[shots[0]]
            self.assertEqual(sample_meta["width"], 800)
            self.assertEqual(sample_meta["height"], 480)
            self.assertTrue((screens_dir / f"{shots[0]}.png").is_file())

            grid_out = out / "sheet-grid.png"
            first_sheet = mod.SHEETS[0]
            mod.build_grid_sheet(first_sheet[1], first_sheet[2], first_sheet[3], screens_dir, meta, grid_out)
            with Image.open(grid_out) as im:
                cols = first_sheet[2]
                rows = math.ceil(len(first_sheet[3]) / cols)
                expected_w = 28 * 2 + cols * 560 + (cols - 1) * 20
                expected_h = 68 + 28 + rows * (336 + 54) + (rows - 1) * 20 + 28
                self.assertEqual(im.size, (expected_w, expected_h))

            bars_out = out / "sheet-bars.png"
            bars_sheet = mod.SHEETS[6]
            mod.build_bars_atlas_sheet(bars_sheet[1], bars_sheet[3], screens_dir, meta, bars_out)
            with Image.open(bars_out) as im:
                self.assertEqual(im.width, 28 * 2 + 5 * 480 + 4 * 18)
                self.assertGreater(im.height, 1000)

    def test_convert_ppms_missing_file_raises(self) -> None:
        if not HAS_PIL:
            self.skipTest("Pillow (PIL) is not installed")
        mod = _load_module(allow_pil_stub=False)
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            with self.assertRaises(FileNotFoundError):
                mod.convert_ppms(root / "raw", root / "screens", [("absent", "home")])

    def test_load_font_fallback(self) -> None:
        if not HAS_PIL:
            self.skipTest("Pillow (PIL) is not installed")
        mod = _load_module(allow_pil_stub=False)
        font = mod.load_font("does-not-exist.ttf", 14)
        self.assertIsNotNone(font)

    def test_cli_end_to_end_generates_manifest_and_all_8_sheets(self) -> None:
        if not HAS_PIL:
            self.skipTest("Pillow (PIL) is not installed")
        mod = _load_module(allow_pil_stub=False)
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            raw = root / "raw"
            out = root / "out"
            cap = root / "all.capture"
            text, shots = _build_full_capture_text(mod)
            cap.write_text(text, encoding="utf-8")
            for name in shots:
                _write_ppm(raw / f"{name}.ppm", width=800, height=480)
            proc = subprocess.run(
                [sys.executable, str(SCRIPT_PATH), "--raw", str(raw), "--capture", str(cap), "--out", str(out)],
                cwd=str(REPO_ROOT),
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
            self.assertIn("53/53 screens covered", proc.stdout)
            manifest = json.loads((out / "audit-manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["resolution"], "800x480")
            self.assertEqual(manifest["screens_covered"], 53)
            self.assertEqual(manifest["missing_screens"], [])
            self.assertEqual(len(manifest["sheets"]), 8)
            for filename, _title, _cols, _names in mod.SHEETS:
                self.assertTrue((out / filename).is_file())


if __name__ == "__main__":
    unittest.main()
