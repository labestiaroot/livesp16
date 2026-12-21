#!/usr/bin/env python3
"""Executable tests for tools/lint/check-deps.py."""

from __future__ import annotations

import importlib.util
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
SCRIPT_PATH = REPO_ROOT / "tools" / "lint" / "check-deps.py"


def _load_module(path: pathlib.Path = SCRIPT_PATH):
    spec = importlib.util.spec_from_file_location("check_deps", path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Unable to load module spec from {path}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _copy_script_to_temp(tmp: pathlib.Path) -> pathlib.Path:
    dst = tmp / "tools" / "lint" / "check-deps.py"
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


class TestCheckDepsConstants(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def test_scan_exts_exact(self) -> None:
        self.assertEqual(
            self.mod.SCAN_EXTS,
            (".h", ".hpp", ".c", ".cc", ".cpp", ".cxx", ".inc", ".def"),
        )

    def test_os_subdirs_exact(self) -> None:
        self.assertEqual(
            self.mod.OS_SUBDIRS,
            ("linux", "posix", "windows", "macos", "android"),
        )


class TestModuleOf(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def test_all_os_subdirs(self) -> None:
        for os_name in ("linux", "posix", "windows", "macos", "android"):
            with self.subTest(os_name=os_name):
                self.assertEqual(
                    self.mod.module_of(f"platform/shared/{os_name}/File.cpp"),
                    f"platform/shared/{os_name}",
                )

    def test_longest_prefix_cases(self) -> None:
        cases = {
            "platform/shared/Foo.h": "platform/shared",
            "platform/shared/other/Foo.h": "platform/shared",
            "platform/sp16/Foo.h": "platform/sp16",
            "platform/Foo.h": "platform/Foo.h",
            "platform": "platform",
            "base/os/Time.h": "base/os",
            "base/Log.h": "base",
            "dsp/Osc.h": "dsp",
        }
        for rel, expected in cases.items():
            with self.subTest(rel=rel):
                self.assertEqual(self.mod.module_of(rel), expected)


class TestAllowed(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def test_every_rule_entry_allowed_and_forbidden_edges(self) -> None:
        # For every source module rule, each listed target is allowed (exact and child path).
        for src_module, targets in self.mod.RULES.items():
            for target in targets:
                with self.subTest(src=src_module, target=target, kind="exact"):
                    self.assertTrue(self.mod.allowed(src_module, target))
                with self.subTest(src=src_module, target=target, kind="child"):
                    self.assertTrue(self.mod.allowed(src_module, target + "/Child.h"))

        # Own-module always allowed
        self.assertTrue(self.mod.allowed("base", "base"))
        self.assertTrue(self.mod.allowed("engine", "engine/Sub.h"))

        # Forbidden edges (representative, but real)
        self.assertFalse(self.mod.allowed("dsp", "engine/Engine.h"))
        self.assertFalse(self.mod.allowed("base", "hal/Hal.h"))
        self.assertFalse(self.mod.allowed("hal", "dsp/Osc.h"))
        self.assertFalse(self.mod.allowed("platform/shared", "engine/Engine.h"))
        self.assertFalse(self.mod.allowed("platform/sp16", "engine/Engine.h"))

        # base/os special rule
        self.assertTrue(self.mod.allowed("base/os", "base/os/Time.h"))
        self.assertTrue(self.mod.allowed("base/os", "base/Compiler.h"))
        self.assertTrue(self.mod.allowed("base/os", "base/Result.h"))
        self.assertFalse(self.mod.allowed("base/os", "base/Log.h"))
        self.assertFalse(self.mod.allowed("base/os", "hal/Hal.h"))

        # platform/* rule applies to platform/<p> (not shared)
        self.assertTrue(self.mod.allowed("platform/sp16", "platform/shared/Thing.h"))
        self.assertTrue(self.mod.allowed("platform/sp16", "hal/Hal.h"))
        self.assertTrue(self.mod.allowed("platform/sp16", "base/Log.h"))
        self.assertFalse(self.mod.allowed("platform/sp16", "services/Svc.h"))

    def test_platform_shared_blocks_all_os_subdirs_exact_and_prefix(self) -> None:
        for os_name in ("linux", "posix", "windows", "macos", "android"):
            with self.subTest(os_name=os_name, kind="exact"):
                self.assertFalse(self.mod.allowed("platform/shared", f"platform/shared/{os_name}"))
            with self.subTest(os_name=os_name, kind="prefix"):
                self.assertFalse(self.mod.allowed("platform/shared", f"platform/shared/{os_name}/Foo.h"))

    def test_platform_shared_blocks_cross_os_includes(self) -> None:
        self.assertFalse(self.mod.allowed("platform/shared/linux", "platform/shared/windows"))
        self.assertFalse(self.mod.allowed("platform/shared/linux", "platform/shared/windows/WinFile.h"))
        self.assertFalse(self.mod.allowed("platform/shared/windows", "platform/shared/linux/PosixFile.h"))
        self.assertTrue(self.mod.allowed("platform/shared/linux", "platform/shared/linux/Local.h"))


class TestStripComments(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def test_line_comment_removed(self) -> None:
        src = '#include "ok.h" // #include "bad.h"\n'
        stripped = self.mod.strip_comments(src)
        self.assertIn('#include "ok.h"', stripped)
        self.assertNotIn("bad.h", stripped)

    def test_inline_block_comment_before_include(self) -> None:
        src = '/* lead */ #include "a.h"\n'
        stripped = self.mod.strip_comments(src)
        self.assertIn('#include "a.h"', stripped)
        self.assertNotIn("lead", stripped)

    def test_multiline_block_comment(self) -> None:
        src = '/*\n#include "bad.h"\n*/\n#include "good.h"\n'
        stripped = self.mod.strip_comments(src)
        self.assertNotIn("bad.h", stripped)
        self.assertIn('#include "good.h"', stripped)

    def test_strings_preserved(self) -> None:
        src = 'const char* s = "// not comment";\n#include "ok.h"\n'
        stripped = self.mod.strip_comments(src)
        self.assertIn('"// not comment"', stripped)
        self.assertIn('#include "ok.h"', stripped)

    def test_raw_strings_preserved(self) -> None:
        src = 'const char* s = R"(#include "bad.h")";\n#include "ok.h"\n'
        stripped = self.mod.strip_comments(src)
        self.assertIn('R"(#include "bad.h")"', stripped)
        self.assertIn('#include "ok.h"', stripped)

    def test_cpp_digit_separator_preserved(self) -> None:
        src = "int x = 1'000;\n#include \"ok.h\"\n"
        stripped = self.mod.strip_comments(src)
        self.assertIn("1'000", stripped)
        self.assertIn('#include "ok.h"', stripped)


class TestResolveInclude(unittest.TestCase):
    def test_angle_std_sys_ignored(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            mod = _load_module(script)
            self.assertIsNone(mod.resolve_include("engine/E.cpp", "vector", True))
            self.assertIsNone(mod.resolve_include("engine/E.cpp", "sys/types.h", True))

    def test_angle_src_prefix_resolved(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            mod = _load_module(script)
            self.assertEqual(
                mod.resolve_include("engine/E.cpp", "engine/Thing.h", True),
                "engine/Thing.h",
            )

    def test_no_slash_sibling_ignored(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            mod = _load_module(script)
            self.assertIsNone(mod.resolve_include("engine/E.cpp", "Thing.h", False))

    def test_dot_and_dotdot_relative(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            mod = _load_module(script)
            self.assertEqual(
                mod.resolve_include("engine/sub/E.cpp", "../Thing.h", False),
                "engine/Thing.h",
            )
            self.assertEqual(
                mod.resolve_include("engine/sub/E.cpp", "./Thing.h", False),
                "engine/sub/Thing.h",
            )

    def test_backslash_normalized(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            mod = _load_module(script)
            # quoted include with backslash and relative
            self.assertEqual(
                mod.resolve_include("engine/sub/E.cpp", "..\\Thing.h", False),
                "engine/Thing.h",
            )

    def test_local_subdir_file_existence(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            (root / "src" / "engine" / "sub").mkdir(parents=True)
            (root / "src" / "engine" / "sub" / "Local.h").write_text("", encoding="utf-8")
            mod = _load_module(script)
            # when file exists under rel_dir, resolves to rel_dir/inc
            self.assertEqual(
                mod.resolve_include("engine/E.cpp", "sub/Local.h", False),
                "engine/sub/Local.h",
            )
            # when file does not exist, falls back to normpath(inc) (src-root relative)
            self.assertEqual(
                mod.resolve_include("engine/E.cpp", "sub/Missing.h", False),
                "sub/Missing.h",
            )

    def test_platform_shared_resolves_os_subdirs_even_if_missing(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            mod = _load_module(script)
            for os_name in ("linux", "posix", "windows", "macos", "android"):
                with self.subTest(os_name=os_name):
                    got = mod.resolve_include(
                        "platform/shared/Shared.cpp",
                        f"{os_name}/Impl.h",
                        False,
                    )
                    self.assertEqual(got, f"platform/shared/{os_name}/Impl.h")


class TestCheckDepsCli(unittest.TestCase):
    def test_clean_temp_repo_passes(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, "src/base/Log.h", "#pragma once\n")
            _write(root, "src/engine/Engine.h", '#pragma once\n#include "base/Log.h"\n')
            proc = _run_cli(script, cwd=root)
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("check-deps: ok", proc.stdout)

    def test_all_8_extensions_with_lead_block_comment_before_include(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, "src/engine/Engine.h", "#pragma once\n")
            exts = (".h", ".hpp", ".c", ".cc", ".cpp", ".cxx", ".inc", ".def")
            for i, ext in enumerate(exts):
                _write(
                    root,
                    f"src/dsp/F{i}{ext}",
                    '/* lead */ #include "engine/Engine.h"\n',
                )
            proc = _run_cli(script, cwd=root)
        self.assertEqual(proc.returncode, 1, msg=proc.stdout + proc.stderr)
        for i, ext in enumerate(exts):
            self.assertIn(f"src/dsp/F{i}{ext}:1:", proc.stdout)
        self.assertIn(f"{len(exts)} forbidden include(s)", proc.stderr)

    def test_forbidden_angle_and_relative_includes_detected(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, "src/base/Log.h", "#pragma once\n")
            _write(root, "src/engine/Engine.h", "#pragma once\n")
            # dsp including engine is forbidden (angle)
            _write(root, "src/dsp/Osc.cpp", '#include <engine/Engine.h>\n')
            # relative forbidden include
            _write(root, "src/dsp/Osc2.cpp", '#include "../engine/Engine.h"\n')
            proc = _run_cli(script, cwd=root)
        self.assertEqual(proc.returncode, 1, msg=proc.stdout + proc.stderr)
        self.assertIn("may not include", proc.stdout)
        self.assertIn("engine/Engine.h", proc.stdout)

    def test_platform_shared_blocks_all_5_os_subdirs(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            for os_name in ("linux", "posix", "windows", "macos", "android"):
                _write(root, f"src/platform/shared/{os_name}/Impl.h", "#pragma once\n")
            # platform/shared file includes each os subdir
            includes = "\n".join(
                f'#include "{os_name}/Impl.h"' for os_name in ("linux", "posix", "windows", "macos", "android")
            )
            _write(root, "src/platform/shared/Shared.cpp", includes + "\n")
            proc = _run_cli(script, cwd=root)
        self.assertEqual(proc.returncode, 1, msg=proc.stdout + proc.stderr)
        # all 5 should be reported
        for os_name in ("linux", "posix", "windows", "macos", "android"):
            self.assertIn(os_name, proc.stdout)

    def test_platform_shared_linux_cannot_include_windows(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, "src/platform/shared/windows/WinImpl.h", "#pragma once\n")
            _write(
                root,
                "src/platform/shared/linux/LinuxImpl.cpp",
                '#include "../windows/WinImpl.h"\n',
            )
            proc = _run_cli(script, cwd=root)
        self.assertEqual(proc.returncode, 1, msg=proc.stdout + proc.stderr)
        self.assertIn("platform/shared/linux/LinuxImpl.cpp:1:", proc.stdout)
        self.assertIn("platform/shared/windows/WinImpl.h", proc.stdout)

    def test_real_repo_passes(self) -> None:
        proc = _run_cli(SCRIPT_PATH, cwd=REPO_ROOT)
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("check-deps: ok", proc.stdout)


if __name__ == "__main__":
    unittest.main()
