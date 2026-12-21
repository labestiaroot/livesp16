#!/usr/bin/env python3
"""Executable tests for tools/lint/lint-specifics.py."""

from __future__ import annotations

import importlib.util
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
SCRIPT_PATH = REPO_ROOT / "tools" / "lint" / "lint-specifics.py"


def _load_module(path: pathlib.Path = SCRIPT_PATH):
    spec = importlib.util.spec_from_file_location("lint_specifics", path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Unable to load module spec from {path}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _copy_script_to_temp(tmp: pathlib.Path) -> pathlib.Path:
    dst = tmp / "tools" / "lint" / "lint-specifics.py"
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(SCRIPT_PATH, dst)
    return dst


def _run_cli(script: pathlib.Path, cwd: pathlib.Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(script)],
        cwd=str(cwd) if cwd is not None else str(script.parents[2]),
        capture_output=True,
        text=True,
        check=False,
    )


def _write(root: pathlib.Path, rel: str, content: str) -> pathlib.Path:
    path = root / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8")
    return path


class TestOsFolder(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def test_boundaries(self) -> None:
        cases = {
            "base/os/file.cpp": False,
            "base/os/linux/file.cpp": True,
            "platform/file.cpp": False,
            "platform/linux/file.cpp": True,
            "platform/shared/file.cpp": False,
            "platform/shared/other/file.cpp": False,
        }
        for os_name in ("linux", "posix", "windows", "macos", "android"):
            cases[f"platform/shared/{os_name}/file.cpp"] = True
        for rel, expected in cases.items():
            with self.subTest(rel=rel):
                self.assertEqual(self.mod.os_folder(rel), expected)


class TestStripLineAndCode(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def test_multiline_block_comment_state(self) -> None:
        state: dict = {}
        _, code1 = self.mod.strip_line("int a; /* start", state)
        self.assertIn("int a;", code1)
        self.assertNotIn("start", code1)
        self.assertTrue(state.get("block"))
        _, code2 = self.mod.strip_line("still comment */ int b;", state)
        self.assertNotIn("still comment", code2)
        self.assertIn("int b;", code2)
        self.assertFalse(state.get("block"))

    def test_string_escapes(self) -> None:
        state: dict = {}
        _, code = self.mod.strip_line(r'const char* s = "a\"b"; int x = 1;', state)
        self.assertIn("int x = 1;", code)
        # string literal content removed from code view
        self.assertNotIn(r'a\"b', code)

    def test_single_line_raw_string_with_delimiter(self) -> None:
        state: dict = {}
        _, code = self.mod.strip_line('auto s = R"delim(hello "world")delim"; int x = 1;', state)
        self.assertIn("int x = 1;", code)
        self.assertNotIn("hello", code)
        self.assertIsNone(state.get("raw_delim"))

    def test_multiline_raw_string_with_delimiter(self) -> None:
        state: dict = {}
        _, code1 = self.mod.strip_line('auto s = R"delim(hello', state)
        self.assertEqual(state.get("raw_delim"), "delim")
        self.assertNotIn("hello", code1)
        _, code2 = self.mod.strip_line('world)delim"; int y = 2;', state)
        self.assertIsNone(state.get("raw_delim"))
        self.assertIn("int y = 2;", code2)
        self.assertNotIn("world", code2)

    def test_digit_separators_preserved(self) -> None:
        state: dict = {}
        _, code = self.mod.strip_line("int x = 1'000 + 0xFF'AA;", state)
        self.assertIn("1'000", code)
        self.assertIn("0xFF'AA", code)
        self.assertEqual(self.mod.strip_code("int x = 1'000;", {}), "int x = 1'000;")

    def test_is_digit_separator_edge_cases(self) -> None:
        f = self.mod._is_digit_separator
        self.assertTrue(f("1'0", 1))
        self.assertTrue(f("0xF'F", 3))
        self.assertFalse(f("'a'", 0))   # char literal context not a separator
        self.assertFalse(f("a'b", 1))   # not hex/dec digit prefix in number context
        self.assertFalse(f("1'", 1))    # out of range on right
        self.assertFalse(f("'0", 0))    # out of range on left


class TestLintSpecificsCli(unittest.TestCase):
    def test_clean_tree(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            # std headers
            _write(root, "src/engine/E.cpp", "#include <vector>\n#include <string>\nint f() { return 0; }\n")
            # zlib.h vendored allowed anywhere
            _write(root, "src/engine/Z.cpp", "#include <zlib.h>\n")
            # intrinsics in base/simd allowed
            _write(root, "src/base/simd/Simd.cpp", "#include <arm_neon.h>\n#include <emmintrin.h>\n")
            # clap and sixteen only in plugin
            _write(root, "src/plugin/Host.cpp", "#include <clap/clap.h>\n#include <sixteen/sixteen.h>\n")
            # count-exempt files
            _write(root, "src/base/Limits.h", "static constexpr int k = 16;\nint a[16];\n")
            _write(root, "src/hal/Controls.h", 'static constexpr int n = 6;\nconst char* k = "ext.foo";\n')
            # os folder allows os headers/macros
            _write(root, "src/base/os/linux/Os.cpp", "#include <unistd.h>\n#ifdef __linux__\n#endif\n")
            _write(root, "src/platform/shared/linux/P.cpp", "#include <pthread.h>\n#ifdef __ANDROID__\n#endif\n")
            # shifts/float/arrow not flagged
            _write(
                root,
                "src/engine/Math.cpp",
                "int g(int x) {\n"
                "  int y = x << 8;\n"
                "  float z = 1.16f;\n"
                "  struct S { int m; }; S s{0}; S* p = &s; return p->m + y;\n"
                "}\n",
            )
            # comments/strings ignored
            _write(
                root,
                "src/engine/Comments.cpp",
                '#include <vector>\n// #include <unistd.h>\n/* #include <windows.h> */\n'
                'const char* s = "#include <sys/foo.h>";\nconst char* k = "not.ext";\n',
            )
            # lint-ok with reason suppresses
            _write(
                root,
                "src/engine/Ok.cpp",
                "#include <unistd.h> // lint-ok: needed for test\n",
            )
            # .hpp skipped by scanner
            _write(
                root,
                "src/engine/Bad.hpp",
                "#include <unistd.h>\n",
            )
            proc = _run_cli(script, cwd=root)
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("lint-specifics: ok", proc.stdout)

    def test_flags_os_header_angle(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, "src/engine/E.cpp", "#include <unistd.h>\n")
            proc = _run_cli(script, cwd=root)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("os-header", proc.stdout)
        self.assertIn("unistd.h", proc.stdout)

    def test_flags_intrinsics_outside_simd(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, "src/engine/E.cpp", "#include <arm_neon.h>\n")
            proc = _run_cli(script, cwd=root)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("os-header", proc.stdout)
        self.assertIn("arm_neon.h", proc.stdout)

    def test_flags_clap_outside_plugin(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, "src/engine/E.cpp", "#include <clap/clap.h>\n")
            proc = _run_cli(script, cwd=root)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("os-header", proc.stdout)
        self.assertIn("clap/clap.h", proc.stdout)

    def test_flags_quoted_unistd_pthread_sys(self) -> None:
        for header in ('"unistd.h"', '"pthread.h"', '"sys/types.h"'):
            with self.subTest(header=header):
                with tempfile.TemporaryDirectory() as tmpdir:
                    root = pathlib.Path(tmpdir)
                    script = _copy_script_to_temp(root)
                    _write(root, "src/engine/E.cpp", f"#include {header}\n")
                    proc = _run_cli(script, cwd=root)
                self.assertNotEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
                self.assertIn("os-header", proc.stdout)

    def test_flags_os_macro(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, "src/engine/E.cpp", "#ifdef __linux__\n#endif\n")
            proc = _run_cli(script, cwd=root)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("os-macro", proc.stdout)
        self.assertIn("__linux__", proc.stdout)

    def test_flags_arch_macro_outside_base(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, "src/engine/E.cpp", "#ifdef __x86_64__\n#endif\n")
            proc = _run_cli(script, cwd=root)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("arch-macro", proc.stdout)

    def test_base_arch_macro_allowed(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, "src/base/Arch.h", "#ifdef __aarch64__\n#endif\n")
            proc = _run_cli(script, cwd=root)
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)

    def test_flags_count_lt_16_and_array_6(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, "src/engine/E.cpp", "int f(int x) { return x < 16; }\nint a[6];\n")
            proc = _run_cli(script, cwd=root)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("count", proc.stdout)
        self.assertIn("16", proc.stdout)
        self.assertIn("6", proc.stdout)

    def test_flags_scope_pack_shift_and_mask(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, "src/engine/E.cpp", "int f(int s, int t) { return (s << 4) | t; }\nint g(int x){ return x & 0x0f; }\n")
            proc = _run_cli(script, cwd=root)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("scope-pack", proc.stdout)

    def test_flags_ext_key_and_native_with_trailing_comment(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(
                root,
                "src/engine/E.cpp",
                'const char* a = "ext.foo"; // trailing comment\n'
                'const char* b = "native.bar";\n',
            )
            proc = _run_cli(script, cwd=root)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("ext-key", proc.stdout)
        self.assertIn('"ext.f', proc.stdout)
        self.assertIn('"native.b', proc.stdout)

    def test_empty_lint_ok_not_suppressed(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, "src/engine/E.cpp", "#include <unistd.h> // lint-ok:\n")
            proc = _run_cli(script, cwd=root)
        self.assertNotEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("os-header", proc.stdout)

    def test_platform_shared_flagged_for_os_header(self) -> None:
        # platform/shared itself is OS-neutral (os_folder False)
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, "src/platform/shared/P.cpp", "#include <unistd.h>\n")
            proc = _run_cli(script, cwd=root)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("os-header", proc.stdout)

    def test_valid_lint_ok_suppressed(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, "src/engine/E.cpp", '#ifdef __x86_64__ // lint-ok: reason\n#endif\n')
            proc = _run_cli(script, cwd=root)
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)

    def test_multiline_raw_string_ext_key_is_flagged_by_current_scanner(self) -> None:
        # Actual behavior: ext-key is checked on comment_stripped, which preserves raw string
        # bodies, so an ext-key token inside a multiline raw string is reported.
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(
                root,
                "src/engine/E.cpp",
                'const char* s = R"tag(\n'
                '"ext.fake"\n'
                ')tag";\n',
            )
            proc = _run_cli(script, cwd=root)
        self.assertNotEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("ext-key", proc.stdout)

    def test_lead_block_comment_before_include(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            # Lead block comment is stripped; the include remains and is still linted.
            _write(root, "src/engine/E.cpp", "/* lead */ #include <unistd.h>\n")
            proc = _run_cli(script, cwd=root)
        self.assertNotEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("os-header", proc.stdout)

    def test_real_repo_passes(self) -> None:
        proc = _run_cli(SCRIPT_PATH, cwd=REPO_ROOT)
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("lint-specifics: ok", proc.stdout)


if __name__ == "__main__":
    unittest.main()
