#!/usr/bin/env python3
"""Executable tests for tools/lint/rt-lint.py."""

from __future__ import annotations

import importlib.util
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
SCRIPT_PATH = REPO_ROOT / "tools" / "lint" / "rt-lint.py"


def _load_module(path: pathlib.Path = SCRIPT_PATH):
    spec = importlib.util.spec_from_file_location("rt_lint", path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Unable to load module spec from {path}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _copy_script_to_temp(tmp: pathlib.Path) -> pathlib.Path:
    dst = tmp / "tools" / "lint" / "rt-lint.py"
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(SCRIPT_PATH, dst)
    return dst


def _run_cli(script: pathlib.Path, args: list[str] | None = None, cwd: pathlib.Path | None = None) -> subprocess.CompletedProcess[str]:
    cmd = [sys.executable, str(script)]
    if args:
        cmd.extend(args)
    return subprocess.run(
        cmd,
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


def _git(repo: pathlib.Path, *args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(["git", *args], cwd=repo, capture_output=True, text=True, check=True)


class TestRtLintStrip(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def test_comments_and_multiline_block(self) -> None:
        state = {"block": False}
        self.assertEqual(self.mod.strip("int a; // comment", state).strip(), "int a;")
        state = {"block": False}
        out1 = self.mod.strip("int a; /* start", state)
        self.assertIn("int a;", out1)
        self.assertTrue(state["block"])
        out2 = self.mod.strip("still hidden */ int b;", state)
        self.assertFalse(state["block"])
        self.assertIn("int b;", out2)
        self.assertNotIn("hidden", out2)

    def test_escaped_quotes_in_string_and_char(self) -> None:
        state = {"block": False}
        out = self.mod.strip(r'''const char* s = "a\"b"; const char c = '\''; int x = 1;''', state)
        self.assertIn("int x = 1;", out)
        self.assertNotIn("a\\\"b", out)

    def test_digit_separators_and_edge_cases(self) -> None:
        state = {"block": False}
        out = self.mod.strip("int x = 1'000 + 0xAB'CD;", state)
        self.assertIn("1'000", out)
        self.assertIn("0xAB'CD", out)
        f = self.mod._is_digit_separator
        self.assertTrue(f("1'0", 1))
        self.assertFalse(f("'a'", 0))
        self.assertFalse(f("1'", 1))
        self.assertFalse(f("'0", 0))


class TestRtLintCliRules(unittest.TestCase):
    def _assert_detected(self, code: str, expected_fragment: str, rel: str = "src/engine/E.cpp") -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, rel, code)
            proc = _run_cli(script, [rel], cwd=root)
        self.assertNotEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn(expected_fragment, proc.stdout + proc.stderr)

    def test_detects_every_rule(self) -> None:
        cases = [
            ("void* p = new int(1);\n", "operator new"),
            ("void f(int* p) { delete p; }\n", "operator delete"),
            ("void* p = malloc(8);\n", "C allocation"),
            ("void* p = calloc(1,8);\n", "C allocation"),
            ("void* p = realloc(p,16);\n", "C allocation"),
            ("void f(void* p) { free(p); }\n", "C allocation"),
            ("auto p = std::make_unique<int>(1);\n", "make_unique/make_shared"),
            ("auto p = std::make_shared<int>(1);\n", "make_unique/make_shared"),
            ("void f(std::vector<int>& v){ v.push_back(1); }\n", "container growth"),
            ("void f(std::vector<int>& v){ v.emplace_back(1); }\n", "container growth"),
            ("void f(std::vector<int>& v){ v.resize(1); }\n", "container growth"),
            ("void f(std::vector<int>& v){ v.insert(v.begin(),1); }\n", "container growth"),
            ("void f(std::vector<int>& v){ v.reserve(1); }\n", "container growth"),
            ("void f(std::vector<int>& v){ v.emplace(v.begin(),1); }\n", "container growth"),
            ("void f(std::vector<int>* v){ v->push_back(1); }\n", "container growth"),
            ("void f(std::vector<int>* v){ v->emplace_back(1); }\n", "container growth"),
            ("void f(std::vector<int>* v){ v->resize(1); }\n", "container growth"),
            ("void f(std::vector<int>* v){ v->insert(v->begin(),1); }\n", "container growth"),
            ("void f(std::vector<int>* v){ v->reserve(1); }\n", "container growth"),
            ("void f(std::vector<int>* v){ v->emplace(v->begin(),1); }\n", "container growth"),
            ("std::string s;\n", "std::string"),
            ("std::wstring s;\n", "std::string"),
            ("std::function<void()> f;\n", "std::function"),
            ("std::mutex m;\n", "lock"),
            ("std::recursive_mutex m;\n", "lock"),
            ("std::shared_mutex m;\n", "lock"),
            ("std::condition_variable cv;\n", "lock"),
            ("std::lock_guard<std::mutex> g(m);\n", "lock"),
            ("std::unique_lock<std::mutex> g(m);\n", "lock"),
            ("std::scoped_lock g(m);\n", "lock"),
            ("void f(){ printf(\"x\"); }\n", "logging / console I/O"),
            ("void f(){ fprintf(stderr,\"x\"); }\n", "logging / console I/O"),
            ("void f(){ puts(\"x\"); }\n", "logging / console I/O"),
            ("void f(){ fputs(\"x\", stdout); }\n", "logging / console I/O"),
            ("void f(){ perror(\"x\"); }\n", "logging / console I/O"),
            ("void f(){ std::cout << 1; }\n", "logging / console I/O"),
            ("void f(){ std::cerr << 1; }\n", "logging / console I/O"),
            ("void f(){ std::clog << 1; }\n", "logging / console I/O"),
            ("void f(){ fopen(\"a\",\"r\"); }\n", "file I/O"),
            ("void f(FILE* f){ fwrite(\"a\",1,1,f); }\n", "file I/O"),
            ("void f(FILE* f){ fread(nullptr,1,1,f); }\n", "file I/O"),
            ("void f(FILE* f){ fclose(f); }\n", "file I/O"),
            ("std::ofstream o;\n", "file I/O"),
            ("std::ifstream i;\n", "file I/O"),
            ("std::fstream io;\n", "file I/O"),
            ("void f(){ throw 1; }\n", "throw"),
        ]
        for code, fragment in cases:
            with self.subTest(fragment=fragment, code=code.strip()):
                self._assert_detected(code, fragment)

    def test_exemptions(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(
                root,
                "src/engine/E.cpp",
                "struct S { S() = delete; void operator delete(void*) = delete; };\n"
                "std::string_view sv;\n"
                "std::wstring_view wsv;\n"
                "int x = 1'000;\n"
                "// new delete malloc throw std::string std::mutex printf fopen\n"
                "/* std::function std::cout std::ofstream throw */\n"
                'const char* s = "new delete malloc throw std::string std::mutex printf fopen";\n'
                "void* p = new int(1); // rt-ok: reason\n",
            )
            proc = _run_cli(script, ["src/engine/E.cpp"], cwd=root)
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)

    def test_empty_rt_ok_not_suppressed(self) -> None:
        self._assert_detected("void* p = new int(1); // rt-ok:\n", "operator new")

    def test_eq_delete_and_delete_expr_same_line_flagged(self) -> None:
        self._assert_detected(
            "struct S { S() = delete; }; void f(int* p) { delete p; }\n",
            "operator delete",
        )

    def test_operator_delete_eq_delete_allowed(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(
                root,
                "src/engine/E.cpp",
                "struct S { void operator delete(void*) = delete; void operator delete[](void*) = delete; };\n",
            )
            proc = _run_cli(script, ["src/engine/E.cpp"], cwd=root)
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("0 findings", proc.stdout)


class TestRtLintCliPathsAndModes(unittest.TestCase):
    def test_realtime_contract_excluded_non_rt_dir_and_txt_excluded(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            # excluded by name
            _write(root, "src/base/rt/RealtimeContract.cpp", "void* p = new int(1);\n")
            # non-RT dir not scanned by default
            _write(root, "src/ui/Widget.cpp", "void* p = new int(1);\n")
            # .txt excluded
            _write(root, "src/engine/notes.txt", "new delete throw\n")
            proc = _run_cli(script, cwd=root)
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("0 findings", proc.stdout)

    def test_all_six_extensions_scanned(self) -> None:
        for ext in (".h", ".hpp", ".c", ".cc", ".cpp", ".inc"):
            with self.subTest(ext=ext):
                with tempfile.TemporaryDirectory() as tmpdir:
                    root = pathlib.Path(tmpdir)
                    script = _copy_script_to_temp(root)
                    _write(root, f"src/engine/F{ext}", "void* p = new int(1);\n")
                    proc = _run_cli(script, cwd=root)
                self.assertNotEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
                self.assertIn("operator new", proc.stdout)

    def test_realtime_paths_scanned_by_default(self) -> None:
        # audio/bridge, plugin/clap/InstanceProcess.cpp, Events.h, plugin/adapters
        paths = [
            "src/audio/bridge/B.cpp",
            "src/plugin/clap/InstanceProcess.cpp",
            "src/plugin/clap/Events.h",
            "src/plugin/adapters/A.cpp",
        ]
        for rel in paths:
            with self.subTest(rel=rel):
                with tempfile.TemporaryDirectory() as tmpdir:
                    root = pathlib.Path(tmpdir)
                    script = _copy_script_to_temp(root)
                    _write(root, rel, "void* p = new int(1);\n")
                    proc = _run_cli(script, cwd=root)
                self.assertNotEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
                self.assertIn("operator new", proc.stdout)

    def test_message_thread_skipped_by_default_but_checked_when_explicit(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            rel = "src/plugin/MessageThread.cpp"
            _write(root, rel, "void* p = new int(1);\n")

            proc_default = _run_cli(script, cwd=root)
            self.assertEqual(proc_default.returncode, 0, msg=proc_default.stdout + proc_default.stderr)

            proc_rel = _run_cli(script, [rel], cwd=root)
            self.assertNotEqual(proc_rel.returncode, 0, msg=proc_rel.stdout + proc_rel.stderr)
            self.assertIn("operator new", proc_rel.stdout)

            abs_path = str(root / rel)
            proc_abs = _run_cli(script, [abs_path], cwd=root)
            self.assertNotEqual(proc_abs.returncode, 0, msg=proc_abs.stdout + proc_abs.stderr)
            self.assertIn("operator new", proc_abs.stdout)

    def test_fallback_rglob_without_git(self) -> None:
        # No .git dir: realtime_files() falls back to rglob
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, "src/engine/E.cpp", "void* p = new int(1);\n")
            proc = _run_cli(script, cwd=root)
        self.assertNotEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("operator new", proc.stdout)

    def test_git_ls_files_path_with_temp_git_init(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            script = _copy_script_to_temp(root)
            _write(root, "src/engine/E.cpp", "void* p = new int(1);\n")
            _git(root, "init")
            _git(root, "config", "user.email", "test@example.com")
            _git(root, "config", "user.name", "Test User")
            _git(root, "add", "-A")
            # tracked file should be found
            proc = _run_cli(script, cwd=root)
        self.assertNotEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("operator new", proc.stdout)

    def test_real_repo_passes(self) -> None:
        proc = _run_cli(SCRIPT_PATH, cwd=REPO_ROOT)
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("0 findings", proc.stdout)


if __name__ == "__main__":
    unittest.main()
