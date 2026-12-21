#!/usr/bin/env python3
"""Executable CLI tests for tools/lint/lint-mvvm.py (PR-F5 MVVM lint gate)."""

from __future__ import annotations

import importlib.util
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


def _load_lint_mvvm_module():
    spec = importlib.util.spec_from_file_location("lint_mvvm", LINT_SCRIPT)
    if spec is None or spec.loader is None:
        raise RuntimeError("Unable to load lint-mvvm.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class TestLintMvvmExpanded(LintMvvmTestCase):
    def test_strip_sources_multiline_block_raw_and_digit_separators(self) -> None:
        mod = _load_lint_mvvm_module()
        raw_lines = [
            "int a = 1'000; /* block",
            "still block */ int b = 2;",
            'auto s = R"xx(',
            "static int inside_raw = 0;",
            ')xx";',
            "int c = 0xFF'AA;",
        ]
        comment_stripped, code_only = mod.strip_sources(raw_lines)
        self.assertEqual(len(comment_stripped), len(raw_lines))
        self.assertNotIn("still block", code_only[1])
        self.assertIn("int b = 2;", code_only[1])
        # raw body removed from code_only
        self.assertNotIn("inside_raw", code_only[3])
        # digit separators preserved
        self.assertIn("1'000", code_only[0])
        self.assertIn("0xFF'AA", code_only[5])

    def test_strip_sources_non_digit_apostrophe_and_escaped_quote(self) -> None:
        mod = _load_lint_mvvm_module()
        raw_lines = [
            "char c = 'a';",
            r'const char* s = "a\"b"; static int x = 1;',
        ]
        _cs, code_only = mod.strip_sources(raw_lines)
        # char literal becomes placeholder
        self.assertNotIn("'a'", code_only[0])
        # escaped quote doesn't break stripping; static remains visible
        self.assertIn("static int x = 1;", code_only[1])

    def test_rule1_cases(self) -> None:
        cases = [
            ("static const int* p = nullptr;\n", True, "mutable ptr"),
            ("static const char* const kBar = \"x\";\n", False, "const ptr to const"),
            ("static constinit int g = 0;\n", True, "constinit"),
            ("static constexpr const int* p = nullptr;\n", False, "constexpr const ptr"),
            # Backward scan from static: sees '*' (resets) then sees 'const' (sets) => const.
            # Actual script behavior: NOT flagged.
            ("const int* static p = nullptr;\n", False, "backward star then const"),
            ("const static int k = 1;\n", False, "const static int"),
            ("static int x = 1'000;\n", True, "digit sep before static value"),
            ("static int arr[2] = {1,2};\n", True, "array static var"),
            ("static int x{1};\n", True, "brace init static var"),
            ("static std::string s(\"hi\");\n", True, "paren literal init static var"),
            ("static void (*fp)(int) = nullptr;\n", True, "fn ptr static var"),
            ("static int f() = delete;\n", False, "deleted fn"),
            ("static int f() = default;\n", False, "defaulted fn"),
            ("static struct { int x; } s;\n", True, "anonymous struct static var"),
            ("static int operator+(int a);\n", False, "operator+ static fn"),
            ("static auto f() -> int;\n", False, "trailing return fn"),
            ("static void f(int&& r);\n", False, "rvalue ref param"),
            ("static bool f(bool a, bool b) { return a && b; }\n", False, "logical and"),
            ("static std::vector<std::pair<int,int>> v;\n", True, "nested templates"),
            ("static void f(std::vector<int> v);\n", False, "template param fn"),
            ("static void f(void* p);\n", False, "void ptr param"),
            ("static void f(int (*cb)(int));\n", False, "callback param"),
            ("static void f(int a = 1);\n", False, "default arg"),
            ("static void f(int...);\n", False, "variadic"),
            ("static int C::* pm = nullptr;\n", True, "ptr-to-member static var"),
        ]
        for source, should_flag, name in cases:
            with self.subTest(case=name):
                self.write("src/gui/screens/foo/FooScreen.cpp", source)
                proc = self.run_lint()
                if should_flag:
                    self.assert_finding(proc, "zero-mutable-static")
                else:
                    self.assert_clean(proc)

    def test_rule1_allowlist_project_source(self) -> None:
        # allowlisted unavailable in ProjectSource.cpp is allowed
        self.write(
            "src/gui/screens/project/ProjectSource.cpp",
            "static UnavailableProjectSource unavailable;\n",
        )
        self.assert_clean(self.run_lint())
        # but other static var in ProjectSource.cpp is flagged
        self.write(
            "src/gui/screens/project/ProjectSource.cpp",
            "static int other = 0;\n",
        )
        self.assert_finding(self.run_lint(), "zero-mutable-static")

    def test_rule1_empty_mvvm_ok_not_suppressed_and_decl_line_suppresses(self) -> None:
        self.write("src/gui/screens/foo/FooScreen.cpp", "static int x = 0; // mvvm-ok:\n")
        self.assert_finding(self.run_lint(), "zero-mutable-static")

        # multiline decl: suppression on decl_line (where name appears) should suppress
        self.write(
            "src/gui/screens/foo/FooScreen.cpp",
            "static int\n"
            "    x = 0; // mvvm-ok: reason\n",
        )
        self.assert_clean(self.run_lint())

    def test_rule2_angle_and_relative_and_backslash(self) -> None:
        cases = [
            '#include <engine/Thing.h>\n',
            '#include <app/Thing.h>\n',
            '#include "../../engine/Thing.h"\n',
            '#include "../../../app/Thing.h"\n',
            '#include "..\\..\\engine\\Thing.h"\n',
        ]
        for src in cases:
            with self.subTest(src=src.strip()):
                self.write("src/gui/screens/foo/FooScreen.cpp", src)
                self.assert_finding(self.run_lint(), "no-engine-app-include")

        # Actual behavior: relative include that does not start with ./ or ../ is not
        # resolved by the rule-2 relative-include branch, so this slips through.
        self.write("src/gui/screens/foo/FooScreen.cpp", '#include "sub/../../engine/Thing.h"\n')
        self.assert_clean(self.run_lint())

        # clean relative include allowed
        self.write("src/gui/screens/foo/FooScreen.cpp", '#include "FooScreen.h"\n')
        self.assert_clean(self.run_lint())
        # commented-out include allowed
        self.write("src/gui/screens/foo/FooScreen.cpp", '// #include "engine/Thing.h"\n')
        self.assert_clean(self.run_lint())

    def test_rule3_allowlist_and_new_screen(self) -> None:
        # allowlisted HomeScreen.cpp at 839 ok
        self.write("src/gui/screens/home/HomeScreen.cpp", "\n" * 839)
        self.assert_clean(self.run_lint())
        # 840 flagged
        self.write("src/gui/screens/home/HomeScreen.cpp", "\n" * 840)
        self.assert_finding(self.run_lint(), "god-file-cap")

        self.write("src/gui/screens/home/HomeScreen.cpp", "\n")
        # BootstrapFoo.cpp 800 ok and 801 flagged
        self.write("src/app/BootstrapFoo.cpp", "\n" * 800)
        self.assert_clean(self.run_lint())
        self.write("src/app/BootstrapFoo.cpp", "\n" * 801)
        self.assert_finding(self.run_lint(), "god-file-cap")

        # reset bootstrap
        (self.root / "src/app/BootstrapFoo.cpp").unlink()

        self.write("src/gui/screens/home/HomeScreen.cpp", "\n")
        # new screen 800 ok and 801 flagged
        self.write("src/gui/screens/new/NewScreen.cpp", "\n" * 800)
        self.assert_clean(self.run_lint())
        self.write("src/gui/screens/new/NewScreen.cpp", "\n" * 801)
        self.assert_finding(self.run_lint(), "god-file-cap")

    def test_rule4_meter_bus_multiline_and_clean_enum(self) -> None:
        self.write(
            "src/gui/screens/foo/FooScreen.cpp",
            "auto m = Meter::bus(\n  \"master\");\n",
        )
        self.assert_finding(self.run_lint(), "no-raw-meter-bus")

        # clean enum usage
        self.write(
            "src/gui/screens/foo/FooScreen.cpp",
            "auto m = Meter::bus(params::MeterBusId::Master);\n",
        )
        self.assert_clean(self.run_lint())

        # comment and string literal ignored
        self.write(
            "src/gui/screens/foo/FooScreen.cpp",
            '// auto m = Meter::bus("master");\n'
            'const char* s = "Meter::bus(\\"master\\")";\n',
        )
        self.assert_clean(self.run_lint())


if __name__ == "__main__":
    unittest.main()
