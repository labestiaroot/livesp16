#!/usr/bin/env python3
"""Executable CLI tests for tools/lint/lint-mvvm.py (PR-F5 MVVM lint gate)."""

from __future__ import annotations

import pathlib
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
LINT_SCRIPT = REPO_ROOT / "tools" / "lint" / "lint-mvvm.py"
FOO_SCREEN = "src/gui/screens/foo/FooScreen.cpp"
BOOTSTRAP = "src/app/Bootstrap.cpp"


def _run_lint(root: pathlib.Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(LINT_SCRIPT), "--root", str(root)],
        cwd=str(REPO_ROOT),
        shell=False,
        capture_output=True,
        text=True,
        check=False,
    )


def _write(root: pathlib.Path, rel: str, content: str) -> pathlib.Path:
    path = root / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8")
    return path


class LintMvvmTestCase(unittest.TestCase):
    """Shared temporary-repository harness for lint-mvvm CLI runs."""

    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name)

    def write(self, rel: str, content: str) -> pathlib.Path:
        return _write(self.root, rel, content)

    def run_lint(self) -> subprocess.CompletedProcess[str]:
        return _run_lint(self.root)

    def assert_clean(self, proc: subprocess.CompletedProcess[str]) -> None:
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("0 findings", proc.stdout)

    def assert_finding(
        self, proc: subprocess.CompletedProcess[str], rule: str
    ) -> None:
        self.assertEqual(proc.returncode, 1, msg=proc.stdout + proc.stderr)
        self.assertIn(rule, proc.stdout)


class TestCleanTree(LintMvvmTestCase):
    def test_clean_synthetic_tree_passes(self) -> None:
        self.write(
            FOO_SCREEN,
            "// Foo screen\n"
            "namespace gui::screens::foo {\n"
            "void FooScreen::draw() {}\n"
            "}  // namespace gui::screens::foo\n",
        )
        self.write(
            "src/gui/screens/foo/FooScreen.h",
            "#pragma once\n"
            "namespace gui::screens::foo {\n"
            "class FooScreen {\n"
            " public:\n"
            "  void draw();\n"
            "};\n"
            "}  // namespace gui::screens::foo\n",
        )
        self.write(
            BOOTSTRAP,
            '#include "app/Bootstrap.h"\n'
            "int bootstrap() { return 0; }\n",
        )

        self.assert_clean(self.run_lint())


class TestRule1MutableStatic(LintMvvmTestCase):
    def test_mutable_static_variable_is_flagged(self) -> None:
        self.write(FOO_SCREEN, "static int counter = 0;\n")

        self.assert_finding(self.run_lint(), "zero-mutable-static")

    def test_nested_template_mutable_static_is_flagged(self) -> None:
        self.write(FOO_SCREEN, "static std::vector<std::vector<int>> cache;\n")

        self.assert_finding(self.run_lint(), "zero-mutable-static")

    def test_parenthesized_non_literal_static_is_flagged(self) -> None:
        self.write(FOO_SCREEN, "static int x(kDefault);\n")

        self.assert_finding(self.run_lint(), "zero-mutable-static")

    def test_allowed_static_forms_pass(self) -> None:
        cases = {
            "constexpr": "static constexpr int kFoo = 1;\n",
            "const_pointer": 'static const char* const kBar = "x";\n',
            "function": "static void helper() {}\n",
            "function_with_param": "static void helper(int x) {}\n",
            "function_decl_const_ref": "static int fn(const int& a);\n",
            "static_assert": "static_assert(true);\n",
            "static_cast": "int converted = static_cast<int>(1.0f);\n",
            "mvvm_ok_override": (
                "static int cached = 0;  // mvvm-ok: cached UI-thread state\n"
            ),
        }
        for name, source in cases.items():
            with self.subTest(case=name):
                self.write(FOO_SCREEN, source)
                self.assert_clean(self.run_lint())


class TestRule2EngineAppInclude(LintMvvmTestCase):
    def test_engine_and_app_includes_are_flagged(self) -> None:
        cases = {
            "engine": '#include "engine/Engine.h"\n',
            "app": '#include "app/Bootstrap.h"\n',
        }
        for name, source in cases.items():
            with self.subTest(case=name):
                self.write(FOO_SCREEN, source)
                self.assert_finding(self.run_lint(), "no-engine-app-include")


class TestRule3GodFileCap(LintMvvmTestCase):
    def test_screen_over_800_lines_is_flagged(self) -> None:
        self.write(
            "src/gui/screens/big/BigScreen.cpp",
            "\n".join(f"// filler line {i}" for i in range(805)) + "\n",
        )

        self.assert_finding(self.run_lint(), "god-file-cap")


class TestRule4RawMeterBus(LintMvvmTestCase):
    def test_raw_meter_bus_string_literal_is_flagged(self) -> None:
        self.write(FOO_SCREEN, 'auto meter = Meter::bus("master");\n')

        self.assert_finding(self.run_lint(), "no-raw-meter-bus")


class TestRealRepository(unittest.TestCase):
    def test_repository_root_is_clean(self) -> None:
        proc = _run_lint(REPO_ROOT)
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("0 findings", proc.stdout)


if __name__ == "__main__":
    unittest.main()
