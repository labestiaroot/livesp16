#!/usr/bin/env python3
"""Executable tests for scripts/ci-diff-coverage.py."""

from __future__ import annotations

import importlib.util
import io
import json
import pathlib
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
SCRIPT_PATH = REPO_ROOT / "scripts" / "ci-diff-coverage.py"


def _load_module():
    spec = importlib.util.spec_from_file_location("ci_diff_coverage", SCRIPT_PATH)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Unable to load module spec from {SCRIPT_PATH}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _run_cli(args: list[str], cwd: pathlib.Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(SCRIPT_PATH), *args],
        cwd=str(cwd) if cwd is not None else str(REPO_ROOT),
        capture_output=True,
        text=True,
        check=False,
    )


def _git(repo: pathlib.Path, *args: str, check: bool = True) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        ["git", *args],
        cwd=repo,
        capture_output=True,
        text=True,
        check=check,
    )


def _init_git_repo(repo: pathlib.Path) -> None:
    _git(repo, "init")
    _git(repo, "config", "user.email", "test@example.com")
    _git(repo, "config", "user.name", "Test User")
    _git(repo, "config", "core.quotepath", "true")


class TestUnquoteGitPath(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def test_plain_path_returned_as_is(self) -> None:
        self.assertEqual(self.mod._unquote_git_path("src/foo.cpp"), "src/foo.cpp")

    def test_double_quoted_path_unquotes(self) -> None:
        self.assertEqual(self.mod._unquote_git_path('"src/foo bar.cpp"'), "src/foo bar.cpp")

    def test_escapes_are_decoded(self) -> None:
        quoted = r'"a\"b\\c\n\t\r\f\v\b\a"'
        self.assertEqual(self.mod._unquote_git_path(quoted), 'a"b\\c\n\t\r\f\v\b\a')

    def test_octal_utf8_is_decoded(self) -> None:
        # U+00E9 'é' is UTF-8 C3 A9 -> octal 303 251
        quoted = r'"src/caf\303\251.cpp"'
        self.assertEqual(self.mod._unquote_git_path(quoted), "src/café.cpp")

    def test_invalid_utf8_byte_uses_replacement(self) -> None:
        quoted = r'"bad\377.txt"'
        self.assertEqual(self.mod._unquote_git_path(quoted), "bad\ufffd.txt")

    def test_unknown_escape_is_kept_literally(self) -> None:
        quoted = r'"foo\qbar"'
        self.assertEqual(self.mod._unquote_git_path(quoted), r"foo\qbar")


class TestNormalizeCovPath(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def test_strips_root_prefix(self) -> None:
        root = "/repo/root"
        self.assertEqual(
            self.mod._normalize_cov_path("/repo/root/src/a.cpp", root),
            "src/a.cpp",
        )

    def test_uses_nested_src_rfind(self) -> None:
        root = "/other/root"
        self.assertEqual(
            self.mod._normalize_cov_path("/build/src/gen/src/real.cpp", root),
            "src/real.cpp",
        )

    def test_backslashes_normalized(self) -> None:
        root = "C:/repo"
        self.assertEqual(
            self.mod._normalize_cov_path(r"C:\repo\src\mod\x.cpp", root),
            "src/mod/x.cpp",
        )

    def test_repeated_dot_slash_stripped(self) -> None:
        root = "/repo"
        self.assertEqual(
            self.mod._normalize_cov_path("././src/a.cpp", root),
            "src/a.cpp",
        )

    def test_unrelated_relative_path_normalized(self) -> None:
        root = "/repo"
        self.assertEqual(
            self.mod._normalize_cov_path("foo/../bar.cpp", root),
            "bar.cpp",
        )

    def test_dotdot_normalization(self) -> None:
        root = "/repo"
        self.assertEqual(
            self.mod._normalize_cov_path("src/a/../b/c.cpp", root),
            "src/b/c.cpp",
        )


class TestRepoRoot(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def test_fallback_when_git_fails(self) -> None:
        fake = subprocess.CompletedProcess(args=["git"], returncode=128, stdout="", stderr="boom")
        with mock.patch.object(self.mod.subprocess, "run", return_value=fake) as run_mock:
            with mock.patch.object(self.mod.pathlib.Path, "cwd", return_value=pathlib.Path("/tmp/fallback")):
                result = self.mod.repo_root()
        self.assertEqual(result, pathlib.Path("/tmp/fallback").resolve())
        run_mock.assert_called_once()

    def test_fallback_when_git_stdout_empty(self) -> None:
        fake = subprocess.CompletedProcess(args=["git"], returncode=0, stdout="  \n", stderr="")
        with mock.patch.object(self.mod.subprocess, "run", return_value=fake):
            with mock.patch.object(self.mod.pathlib.Path, "cwd", return_value=pathlib.Path("/tmp/empty")):
                result = self.mod.repo_root()
        self.assertEqual(result, pathlib.Path("/tmp/empty").resolve())

    def test_uses_git_toplevel_when_available(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            repo = pathlib.Path(tmpdir) / "repo"
            repo.mkdir()
            fake = subprocess.CompletedProcess(args=["git"], returncode=0, stdout=str(repo) + "\n", stderr="")
            with mock.patch.object(self.mod.subprocess, "run", return_value=fake):
                result = self.mod.repo_root()
        self.assertEqual(result, repo.resolve())


class TestParseDiffChangedLines(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def test_real_temp_git_repo(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            _init_git_repo(root)
            (root / "src").mkdir()
            (root / "other").mkdir()
            (root / "src" / "keep.cpp").write_text("int a() { return 1; }\n", encoding="utf-8")
            (root / "src" / "del.cpp").write_text("void gone();\n", encoding="utf-8")
            (root / "src" / "space file.cpp").write_text("int s() { return 0; }\n", encoding="utf-8")
            (root / "src" / "café.cpp").write_text("int u() { return 0; }\n", encoding="utf-8")
            (root / "other" / "x.txt").write_text("x\n", encoding="utf-8")
            _git(root, "add", "-A")
            _git(root, "commit", "-m", "init")
            base = _git(root, "rev-parse", "HEAD").stdout.strip()

            # modify keep.cpp, delete del.cpp, add new files, modify non-src
            (root / "src" / "keep.cpp").write_text(
                "int a() { return 1; }\nint b() { return 2; }\n", encoding="utf-8"
            )
            (root / "src" / "del.cpp").unlink()
            (root / "src" / "space file.cpp").write_text(
                "int s() { return 0; }\nint t() { return 3; }\n", encoding="utf-8"
            )
            (root / "src" / "café.cpp").write_text(
                "int u() { return 0; }\nint v() { return 4; }\n", encoding="utf-8"
            )
            (root / "src" / "new.cpp").write_text("int n() { return 5; }\n", encoding="utf-8")
            (root / "other" / "x.txt").write_text("x\ny\n", encoding="utf-8")
            _git(root, "add", "-A")
            _git(root, "commit", "-m", "change")

            changed = self.mod.parse_diff_changed_lines(base, root)

        self.assertIn("src/keep.cpp", changed)
        self.assertIn(2, changed["src/keep.cpp"])
        self.assertIn("src/new.cpp", changed)
        self.assertEqual(changed["src/new.cpp"], {1})
        self.assertNotIn("src/del.cpp", changed)  # deleted -> /dev/null, count 0
        self.assertIn("src/space file.cpp", changed)
        self.assertIn("src/café.cpp", changed)
        # non-src ignored
        self.assertFalse(any(k.startswith("other/") for k in changed))

    def test_mocked_single_line_hunk_no_comma(self) -> None:
        diff = (
            "diff --git a/src/a.cpp b/src/a.cpp\n"
            "--- a/src/a.cpp\n"
            "+++ b/src/a.cpp\n"
            "@@ -0,0 +5 @@\n"
            "+line\n"
        )
        fake = subprocess.CompletedProcess(args=[], returncode=0, stdout=diff, stderr="")
        with mock.patch.object(self.mod.subprocess, "run", return_value=fake):
            changed = self.mod.parse_diff_changed_lines("base", pathlib.Path("/tmp"))
        self.assertEqual(changed, {"src/a.cpp": {5}})

    def test_zero_count_hunk_ignored(self) -> None:
        diff = (
            "+++ b/src/a.cpp\n"
            "@@ -1,2 +3,0 @@\n"
        )
        fake = subprocess.CompletedProcess(args=[], returncode=0, stdout=diff, stderr="")
        with mock.patch.object(self.mod.subprocess, "run", return_value=fake):
            changed = self.mod.parse_diff_changed_lines("base", pathlib.Path("/tmp"))
        self.assertEqual(changed, {})

    def test_orphan_hunk_before_header_ignored(self) -> None:
        diff = "@@ -0,0 +1,2 @@\n+orphan\n"
        fake = subprocess.CompletedProcess(args=[], returncode=0, stdout=diff, stderr="")
        with mock.patch.object(self.mod.subprocess, "run", return_value=fake):
            changed = self.mod.parse_diff_changed_lines("base", pathlib.Path("/tmp"))
        self.assertEqual(changed, {})

    def test_empty_diff_returns_empty(self) -> None:
        fake = subprocess.CompletedProcess(args=[], returncode=0, stdout="", stderr="")
        with mock.patch.object(self.mod.subprocess, "run", return_value=fake):
            changed = self.mod.parse_diff_changed_lines("base", pathlib.Path("/tmp"))
        self.assertEqual(changed, {})

    def test_invalid_base_ref_raises_runtime_error(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            _init_git_repo(root)
            (root / "src").mkdir()
            (root / "src" / "a.cpp").write_text("int x;\n", encoding="utf-8")
            _git(root, "add", "-A")
            _git(root, "commit", "-m", "init")
            with self.assertRaises(RuntimeError) as ctx:
                self.mod.parse_diff_changed_lines("no-such-ref-xyz", root)
        self.assertIn("git diff failed", str(ctx.exception))


class TestIsCodeLine(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def test_classifies_lines(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            rel = "src/x.cpp"
            p = root / "src"
            p.mkdir()
            (p / "x.cpp").write_text(
                "\n"
                "// comment\n"
                "/* block */\n"
                "*/\n"
                "*\n"
                "int y = 1;\n",
                encoding="utf-8",
            )
            cache: dict[str, list[str]] = {}
            self.assertFalse(self.mod._is_code_line(cache, root, rel, 1))  # blank
            self.assertFalse(self.mod._is_code_line(cache, root, rel, 2))  # //
            self.assertFalse(self.mod._is_code_line(cache, root, rel, 3))  # /*
            self.assertFalse(self.mod._is_code_line(cache, root, rel, 4))  # */
            self.assertFalse(self.mod._is_code_line(cache, root, rel, 5))  # *
            self.assertTrue(self.mod._is_code_line(cache, root, rel, 6))   # code
            # out of range -> True
            self.assertTrue(self.mod._is_code_line(cache, root, rel, 999))
            self.assertTrue(self.mod._is_code_line(cache, root, rel, 0))
            # cache was populated
            self.assertIn(rel, cache)

    def test_missing_file_treated_as_code(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            cache: dict[str, list[str]] = {}
            self.assertTrue(self.mod._is_code_line(cache, root, "src/missing.cpp", 1))
            self.assertEqual(cache["src/missing.cpp"], [])


class TestEvaluateSegmentsForLines(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def test_short_segment_ignored_and_unsorted_input(self) -> None:
        # short segment (<5 fields) should be ignored; unsorted input should be handled
        segments = [
            [5, 1, 1, True, False, False],  # line 5 covered
            [1, 2, 3],  # short, ignored
            [2, 1, 0, True, False, False],  # line 2 uncovered
        ]
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            (root / "src").mkdir()
            (root / "src" / "f.cpp").write_text("a\nb\nc\nd\ne\n", encoding="utf-8")
            cache: dict[str, list[str]] = {}
            ex, cov = self.mod.evaluate_segments_for_lines(
                segments, {2, 5}, cache, root, "src/f.cpp"
            )
        self.assertEqual(ex, {2, 5})
        self.assertEqual(cov, {5})

    def test_active_count_gt_zero_does_not_mask_non_gap_uncovered_line(self) -> None:
        # active comes from line 1 col 1 with count 5 (covered). line 2 has a non-gap
        # segment with count 0; it must be executable but NOT covered.
        segments = [
            [1, 1, 5, True, False, False],
            [2, 1, 0, True, False, False],
        ]
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            (root / "src").mkdir()
            (root / "src" / "f.cpp").write_text("int a=1;\nint b=2;\n", encoding="utf-8")
            cache: dict[str, list[str]] = {}
            ex, cov = self.mod.evaluate_segments_for_lines(
                segments, {2}, cache, root, "src/f.cpp"
            )
        self.assertIn(2, ex)
        self.assertNotIn(2, cov)

    def test_gap_segment_active_excludes_line(self) -> None:
        # active is a gap region -> entered_exec False, no line segs => not executable
        segments = [
            [1, 1, 1, True, False, True],  # gap
        ]
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            (root / "src").mkdir()
            (root / "src" / "f.cpp").write_text("int a=1;\nint b=2;\n", encoding="utf-8")
            cache: dict[str, list[str]] = {}
            ex, cov = self.mod.evaluate_segments_for_lines(
                segments, {2}, cache, root, "src/f.cpp"
            )
        self.assertNotIn(2, ex)
        self.assertNotIn(2, cov)

    def test_partial_branch_with_gap_and_hit_on_same_line(self) -> None:
        # line has a gap seg and a hit (non-gap, count>0) seg; hit should make it covered
        segments = [
            [1, 1, 0, True, False, True],   # gap at col 1
            [1, 5, 3, True, False, False],  # non-gap hit at col 5
        ]
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            (root / "src").mkdir()
            (root / "src" / "f.cpp").write_text("int a=1;\n", encoding="utf-8")
            cache: dict[str, list[str]] = {}
            ex, cov = self.mod.evaluate_segments_for_lines(
                segments, {1}, cache, root, "src/f.cpp"
            )
        self.assertEqual(ex, {1})
        self.assertEqual(cov, {1})

    def test_col1_segment_activates_line(self) -> None:
        # col==1 segment should become active for that line (and be considered)
        segments = [
            [3, 1, 2, True, False, False],
        ]
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            (root / "src").mkdir()
            (root / "src" / "f.cpp").write_text("a\nb\nc\nd\n", encoding="utf-8")
            cache: dict[str, list[str]] = {}
            ex, cov = self.mod.evaluate_segments_for_lines(
                segments, {3}, cache, root, "src/f.cpp"
            )
        self.assertEqual(ex, {3})
        self.assertEqual(cov, {3})

    def test_active_non_gap_exec_line_counted_when_code(self) -> None:
        # active is covered non-gap, no line segments for target line -> uses active
        segments = [
            [1, 1, 1, True, False, False],
            [10, 1, 0, False, False, False],  # moves active later
        ]
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            (root / "src").mkdir()
            (root / "src" / "f.cpp").write_text("a\nb\nc\n", encoding="utf-8")
            cache: dict[str, list[str]] = {}
            ex, cov = self.mod.evaluate_segments_for_lines(
                segments, {2}, cache, root, "src/f.cpp"
            )
        self.assertEqual(ex, {2})
        self.assertEqual(cov, {2})


class TestLoadCovMap(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def test_multiple_data_files_merged_and_unrelated_ignored(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            (root / "src").mkdir()
            (root / "src" / "a.cpp").write_text("int a() { return 1; }\nint b() { return 2; }\n", encoding="utf-8")
            (root / "src" / "b.cpp").write_text("int c() { return 3; }\n", encoding="utf-8")
            payload = {
                "data": [
                    {
                        "files": [
                            {
                                "filename": str(root / "src" / "a.cpp"),
                                "segments": [[1, 1, 1, True, False, False], [2, 1, 0, True, False, False]],
                            },
                            {
                                "filename": str(root / "src" / "nope.cpp"),
                                "segments": [[1, 1, 1, True, False, False]],
                            },
                        ]
                    },
                    {
                        "files": [
                            {
                                "filename": str(root / "src" / "a.cpp"),
                                "segments": [[2, 1, 1, True, False, False]],
                            },
                            {
                                "filename": str(root / "src" / "b.cpp"),
                                "segments": [[1, 1, 1, True, False, False]],
                            },
                        ]
                    },
                ]
            }
            cov_path = root / "cov.json"
            cov_path.write_text(json.dumps(payload), encoding="utf-8")
            changed = {"src/a.cpp": {1, 2}, "src/b.cpp": {1}}
            result = self.mod.load_cov_map(cov_path, changed, root)

        self.assertIn("src/a.cpp", result)
        ex_a, cov_a = result["src/a.cpp"]
        self.assertEqual(ex_a, {1, 2})
        self.assertEqual(cov_a, {1, 2})  # merged from second entry
        ex_b, cov_b = result["src/b.cpp"]
        self.assertEqual(ex_b, {1})
        self.assertEqual(cov_b, {1})
        # unrelated not present
        self.assertNotIn("src/nope.cpp", result)

    def test_missing_keys_yield_empty_sets(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            cov_path = root / "cov.json"
            cov_path.write_text("{}", encoding="utf-8")
            result = self.mod.load_cov_map(cov_path, {"src/a.cpp": {1}}, root)
        self.assertEqual(result["src/a.cpp"], (set(), set()))

    def test_corrupt_json_raises(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            cov_path = root / "cov.json"
            cov_path.write_text("{not json", encoding="utf-8")
            with self.assertRaises(json.JSONDecodeError):
                self.mod.load_cov_map(cov_path, {"src/a.cpp": {1}}, root)


class TestWriteSummary(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def test_creates_parent_dirs_appends_and_single_trailing_newline(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            summary = pathlib.Path(tmpdir) / "nested" / "dir" / "summary.md"
            out = io.StringIO()
            with redirect_stdout(out):
                self.mod.write_summary(summary, "first")
            self.assertEqual(out.getvalue(), "first\n")
            self.assertTrue(summary.exists())
            self.assertEqual(summary.read_text(encoding="utf-8"), "first\n")

            out2 = io.StringIO()
            with redirect_stdout(out2):
                self.mod.write_summary(summary, "second\n")
            self.assertEqual(out2.getvalue(), "second\n")
            # appended, and only single trailing newline total for second block
            self.assertEqual(summary.read_text(encoding="utf-8"), "first\nsecond\n")

    def test_none_summary_only_prints(self) -> None:
        out = io.StringIO()
        with redirect_stdout(out):
            self.mod.write_summary(None, "hello")
        self.assertEqual(out.getvalue(), "hello\n")


class TestMainCli(unittest.TestCase):
    def _make_repo_with_change(self) -> tuple[tempfile.TemporaryDirectory[str], pathlib.Path, str]:
        td = tempfile.TemporaryDirectory()
        root = pathlib.Path(td.name)
        _init_git_repo(root)
        (root / "src").mkdir()
        # base file with 2 code lines
        (root / "src" / "a.cpp").write_text("int a() { return 1; }\n", encoding="utf-8")
        _git(root, "add", "-A")
        _git(root, "commit", "-m", "init")
        base = _git(root, "rev-parse", "HEAD").stdout.strip()
        # change: add second line (so diff has 2 lines total? line 1 changed context not included; new line 2 added)
        (root / "src" / "a.cpp").write_text(
            "int a() { return 1; }\nint b() { return 2; }\n",
            encoding="utf-8",
        )
        _git(root, "add", "-A")
        _git(root, "commit", "-m", "update")
        return td, root, base

    def _write_cov(self, root: pathlib.Path, filename: str, segments: list[list]) -> pathlib.Path:
        payload = {"data": [{"files": [{"filename": filename, "segments": segments}]}]}
        cov_path = root / "cov.json"
        cov_path.write_text(json.dumps(payload), encoding="utf-8")
        return cov_path

    def test_fail_under_validation_rejects_bad_values(self) -> None:
        bad_values = ["-0.1", "100.1", "nan", "inf", "-inf"]
        for val in bad_values:
            with self.subTest(val=val):
                proc = _run_cli([f"--fail-under={val}"])
                self.assertEqual(proc.returncode, 2, msg=proc.stdout + proc.stderr)
                self.assertIn("must be a finite number", proc.stderr)

    def test_unknown_cli_flag_exits_2(self) -> None:
        proc = _run_cli(["--nope"])
        self.assertEqual(proc.returncode, 2, msg=proc.stdout + proc.stderr)

    def test_empty_diff_exits_0(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            _init_git_repo(root)
            (root / "src").mkdir()
            (root / "src" / "a.cpp").write_text("int a() { return 1; }\n", encoding="utf-8")
            _git(root, "add", "-A")
            _git(root, "commit", "-m", "init")
            base = _git(root, "rev-parse", "HEAD").stdout.strip()
            # no changes after base
            proc = _run_cli(["--base", base], cwd=root)
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("No `src/` lines changed in diff", proc.stdout)

    def test_missing_cov_json_fail_under_zero(self) -> None:
        td, root, base = self._make_repo_with_change()
        self.addCleanup(td.cleanup)
        proc = _run_cli(["--base", base, "--fail-under", "0"], cwd=root)
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("Coverage JSON not provided", proc.stdout)

    def test_missing_cov_json_fail_under_positive(self) -> None:
        td, root, base = self._make_repo_with_change()
        self.addCleanup(td.cleanup)
        proc = _run_cli(["--base", base, "--fail-under", "1"], cwd=root)
        self.assertEqual(proc.returncode, 1, msg=proc.stdout + proc.stderr)
        self.assertIn("--cov-json is required", proc.stderr)

    def test_nonexistent_cov_json_fails(self) -> None:
        td, root, base = self._make_repo_with_change()
        self.addCleanup(td.cleanup)
        proc = _run_cli(["--base", base, "--cov-json", str(root / "nope.json")], cwd=root)
        self.assertEqual(proc.returncode, 1, msg=proc.stdout + proc.stderr)
        self.assertIn("coverage JSON not found", proc.stderr)

    def test_exact_boundary_pass_and_fail(self) -> None:
        td, root, base = self._make_repo_with_change()
        self.addCleanup(td.cleanup)
        # Changed file has line 2 added (1 line). To get 50%, we need 2 executable lines in target.
        # Make diff include 2 lines by changing both lines.
        (root / "src" / "a.cpp").write_text(
            "int a() { return 11; }\nint b() { return 22; }\n",
            encoding="utf-8",
        )
        _git(root, "add", "-A")
        _git(root, "commit", "-m", "update2")
        # now diff from base has 2 changed lines (1 and 2)
        # coverage: line 1 covered, line 2 not covered => 50%
        cov_path = self._write_cov(
            root,
            str(root / "src" / "a.cpp"),
            [
                [1, 1, 1, True, False, False],
                [2, 1, 0, True, False, False],
            ],
        )
        proc_pass = _run_cli(
            ["--base", base, "--cov-json", str(cov_path), "--fail-under", "50"], cwd=root
        )
        self.assertEqual(proc_pass.returncode, 0, msg=proc_pass.stdout + proc_pass.stderr)
        self.assertIn("50.0%", proc_pass.stdout)

        proc_fail = _run_cli(
            ["--base", base, "--cov-json", str(cov_path), "--fail-under", "50.1"], cwd=root
        )
        self.assertEqual(proc_fail.returncode, 1, msg=proc_fail.stdout + proc_fail.stderr)
        self.assertIn("diff-coverage FAIL", proc_fail.stderr)

    def test_zero_exec_with_code_lines_and_fail_under_positive(self) -> None:
        td, root, base = self._make_repo_with_change()
        self.addCleanup(td.cleanup)
        # cov json has no segments for the changed file -> 0 executable
        cov_path = self._write_cov(root, str(root / "src" / "a.cpp"), [])
        proc = _run_cli(
            ["--base", base, "--cov-json", str(cov_path), "--fail-under", "1"], cwd=root
        )
        self.assertEqual(proc.returncode, 1, msg=proc.stdout + proc.stderr)
        self.assertIn("0 executable lines matched", proc.stderr)

    def test_zero_exec_with_comment_blank_only_and_fail_under_positive(self) -> None:
        # make a diff that only adds comment/blank lines
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            _init_git_repo(root)
            (root / "src").mkdir()
            (root / "src" / "a.cpp").write_text("int a() { return 1; }\n", encoding="utf-8")
            _git(root, "add", "-A")
            _git(root, "commit", "-m", "init")
            base = _git(root, "rev-parse", "HEAD").stdout.strip()
            (root / "src" / "a.cpp").write_text(
                "int a() { return 1; }\n\n// comment\n/* block */\n",
                encoding="utf-8",
            )
            _git(root, "add", "-A")
            _git(root, "commit", "-m", "update")
            cov_path = self._write_cov(root, str(root / "src" / "a.cpp"), [])
            proc = _run_cli(
                ["--base", base, "--cov-json", str(cov_path), "--fail-under", "10"], cwd=root
            )
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)

    def test_zero_exec_fail_under_zero(self) -> None:
        td, root, base = self._make_repo_with_change()
        self.addCleanup(td.cleanup)
        cov_path = self._write_cov(root, str(root / "src" / "a.cpp"), [])
        proc = _run_cli(
            ["--base", base, "--cov-json", str(cov_path), "--fail-under", "0"], cwd=root
        )
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("N/A (0 executable lines)", proc.stdout)

    def test_corrupt_json_nonzero(self) -> None:
        td, root, base = self._make_repo_with_change()
        self.addCleanup(td.cleanup)
        cov_path = root / "cov.json"
        cov_path.write_text("{broken", encoding="utf-8")
        proc = _run_cli(["--base", base, "--cov-json", str(cov_path)], cwd=root)
        self.assertNotEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)

    def test_summary_file_written(self) -> None:
        td, root, base = self._make_repo_with_change()
        self.addCleanup(td.cleanup)
        summary = root / "out" / "summary.md"
        proc = _run_cli(["--base", base, "--summary", str(summary)], cwd=root)
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertTrue(summary.exists())
        content = summary.read_text(encoding="utf-8")
        self.assertIn("PR Diff Coverage", content)


if __name__ == "__main__":
    unittest.main()
