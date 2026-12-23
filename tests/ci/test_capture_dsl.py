#!/usr/bin/env python3
"""Capture DSL audit for tools/media/all-screens-and-bars.capture (PR-B2 Pass 2).

Static-but-executable tooling checks (allowed under the Zero Static-String rule: this is a
Python tooling test, not a C++ behaviour test):

* every verb is a documented capture-media verb with its required arguments;
* shot names are unique and well formed;
* ``catalog`` is invoked;
* every ScreenSpec in ALL_46_SCREENS (including xyfx and device.fx) is covered;
* every shot referenced by SHEETS is emitted by the capture or rendered by sp16live-ui-sheet.
"""

from __future__ import annotations

import importlib.util
import pathlib
import re
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
BUILD_SCRIPT = REPO_ROOT / "tools" / "media" / "build-ui-audit-sheets.py"
CAPTURE_PATH = REPO_ROOT / "tools" / "media" / "all-screens-and-bars.capture"

# Verbs understood by tools/media/capture-media.cpp -> (min args, max args, None or a validator).
VERBS: dict[str, tuple[int, int | None, str | None]] = {
    "press": (1, 1, None),
    "down": (1, 1, None),
    "up": (1, 1, None),
    "turn": (2, 2, "int2"),
    "tap": (2, 2, "int2"),
    "wait": (1, 1, "int1"),
    "samples": (0, 0, None),
    "expect": (1, 2, None),
    "catalog": (0, 0, None),
    "effect": (2, 2, "effect"),
    "presetbrowser": (0, 0, None),
    "shot": (1, 1, None),
    "burst": (1, None, None),
    "level": (0, 0, None),
    "open": (1, 1, None),
    "popup": (1, 1, None),
    "dismiss": (0, 1, None),
    "back": (0, 0, None),
    "home": (0, 0, None),
    "track": (1, 1, "int1"),
    "cmd": (1, None, None),
    "param": (3, 3, "param"),
    "toast": (1, None, None),
    "caution": (1, None, None),
    "clearcaution": (1, 1, None),
    "dspload": (2, 2, "dspload"),
    "padmute": (1, 1, None),
    "dialog": (1, None, None),
    "message": (1, None, None),
    "progress": (1, None, None),
}

# sp16live-ui-sheet (tools/media/ui-sheets.cpp) renders exactly these standalone atlas sheets.
UI_SHEET_OUTPUTS = frozenset({"icon-effects-sheet", "icon-glyphs-sheet"})
SHOT_NAME = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]*$")


def _load_build_module():
    spec = importlib.util.spec_from_file_location("build_ui_audit_sheets_dsl", BUILD_SCRIPT)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Unable to load module spec from {BUILD_SCRIPT}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _capture_lines() -> list[tuple[int, list[str]]]:
    lines: list[tuple[int, list[str]]] = []
    for number, raw in enumerate(CAPTURE_PATH.read_text(encoding="utf-8").splitlines(), start=1):
        text = raw.split("#", 1)[0].strip()
        if text:
            lines.append((number, text.split()))
    return lines


class TestCaptureDsl(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_build_module()
        cls.lines = _capture_lines()
        cls.verbs = [words[0] for _number, words in cls.lines]
        cls.shots = [words[1] for _number, words in cls.lines if words[0] == "shot"]

    def test_capture_file_is_not_empty(self) -> None:
        self.assertGreater(len(self.lines), 400)
        self.assertGreater(len(self.shots), 100)

    def test_catalog_verb_is_invoked(self) -> None:
        self.assertIn("catalog", self.verbs)
        self.assertEqual(self.verbs.count("catalog"), 1)

    def test_every_verb_is_known_and_well_formed(self) -> None:
        for number, words in self.lines:
            verb, args = words[0], words[1:]
            self.assertIn(verb, VERBS, f"line {number}: unknown DSL verb {verb!r}")
            minimum, maximum, validator = VERBS[verb]
            self.assertGreaterEqual(len(args), minimum, f"line {number}: {verb} needs >= {minimum} args")
            if maximum is not None:
                self.assertLessEqual(len(args), maximum, f"line {number}: {verb} takes <= {maximum} args")
            if validator == "int1":
                self.assertEqual(args[0], str(int(args[0])), f"line {number}: {verb} wants an int")
            elif validator == "int2":
                self.assertEqual(args[0], str(int(args[0])), f"line {number}: {verb} wants int x")
                self.assertEqual(args[1], str(int(args[1])), f"line {number}: {verb} wants int y")
            elif validator == "effect":
                self.assertEqual(args[0], str(int(args[0])), f"line {number}: effect wants a slot index")
                self.assertTrue(args[1], f"line {number}: effect wants an id")
            elif validator == "param":
                self.assertEqual(args[1], str(int(args[1])), f"line {number}: param wants an int scope")
                float(args[2])  # value: raises on garbage
            elif validator == "dspload":
                float(args[0])
                self.assertEqual(args[1], str(int(args[1])), f"line {number}: dspload wants int xruns")

    def test_shot_names_are_unique_and_well_formed(self) -> None:
        self.assertEqual(len(self.shots), len(set(self.shots)), "duplicate shot names")
        for name in self.shots:
            self.assertRegex(name, SHOT_NAME)

    def test_every_46_screen_is_covered_and_xyfx_is_opened(self) -> None:
        text = CAPTURE_PATH.read_text(encoding="utf-8")
        shots, covered, _popups, _effects = self.mod.parse_capture_details(CAPTURE_PATH)
        self.assertTrue(shots)
        self.assertEqual(set(self.mod.ALL_46_SCREENS) - covered, set())
        opened = {words[1] for _number, words in self.lines if words[0] == "open"}
        self.assertIn("xyfx", opened)
        self.assertIn("open xyfx", text)
        self.assertIn("device.fx", opened)
        # No screen id outside the catalogue (typo gate).
        self.assertEqual(opened - set(self.mod.ALL_46_SCREENS), set())

    def test_every_screen_context_is_a_known_screen(self) -> None:
        current = "home"
        known = set(self.mod.ALL_46_SCREENS)
        for number, words in self.lines:
            if words[0] == "open" or (words[0] == "expect" and len(words) >= 2 and words[1] != "popup"):
                current = words[1]
            elif words[0] == "home":
                current = "home"
            elif words[0] == "shot":
                self.assertIn(current, known, f"line {number}: shot {words[1]} under unknown screen {current}")

    def test_every_sheet_shot_is_emitted_or_atlas_rendered(self) -> None:
        emitted = set(self.shots)
        for filename, _title, _cols, names in self.mod.SHEETS:
            for name in names:
                if name.startswith(self.mod.ATLAS_PREFIX):
                    stem = name[len(self.mod.ATLAS_PREFIX) :]
                    self.assertIn(stem, UI_SHEET_OUTPUTS, f"{filename}: unknown atlas shot {name}")
                else:
                    self.assertIn(name, emitted, f"{filename}: {name} is never emitted by the capture DSL")

    def test_every_capture_effect_is_on_the_fx_visuals_sheet(self) -> None:
        effect_ids = [words[2] for _number, words in self.lines if words[0] == "effect"]
        self.assertGreaterEqual(len(effect_ids), 24)
        self.assertEqual(len(set(effect_ids)), 24)
        sheet9 = set(self.mod.SHEETS[8][3])
        for effect_id in set(effect_ids):
            self.assertIn(f"fx-{effect_id}", sheet9)

    def test_popup_and_effect_coverage_parse(self) -> None:
        _shots, _screens, popups, effects = self.mod.parse_capture_details(CAPTURE_PATH)
        self.assertEqual(len(popups), 44)
        self.assertEqual(len(effects), 24)
        self.assertNotIn("scene.bpmPrompt", popups)


if __name__ == "__main__":
    unittest.main()
