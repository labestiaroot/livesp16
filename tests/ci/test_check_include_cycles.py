#!/usr/bin/env python3
"""Executable CLI tests for tools/lint/check-include-cycles.py."""

from __future__ import annotations

import importlib.util
import pathlib
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
script = str(REPO_ROOT / "tools" / "lint" / "check-include-cycles.py")


class TestCheckIncludeCycles(unittest.TestCase):
    def _run(self, root: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [sys.executable, script, "--root", root],
            capture_output=True,
            text=True,
            check=False,
        )

    def test_acyclic_header_graph_exits_zero(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            src = pathlib.Path(tmpdir) / "src"
            src.mkdir()
            (src / "C.h").write_text("", encoding="utf-8")
            (src / "B.h").write_text('#include "C.h"\n', encoding="utf-8")
            (src / "A.h").write_text('#include "B.h"\n', encoding="utf-8")

            proc = self._run(tmpdir)
            self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
            self.assertIn("0 cycles", proc.stdout + proc.stderr)

    def test_direct_two_node_intra_module_cycle(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            foo = pathlib.Path(tmpdir) / "src" / "foo"
            foo.mkdir(parents=True)
            (foo / "A.h").write_text('#include "foo/B.h"\n', encoding="utf-8")
            (foo / "B.h").write_text('#include "foo/A.h"\n', encoding="utf-8")

            proc = self._run(tmpdir)
            self.assertEqual(proc.returncode, 1, msg=proc.stdout + proc.stderr)
            output = proc.stdout + proc.stderr
            self.assertIn("A.h", output)
            self.assertIn("B.h", output)

    def test_transitive_three_node_cycle(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            src = pathlib.Path(tmpdir) / "src"
            src.mkdir()
            (src / "C.h").write_text('#include "A.h"\n', encoding="utf-8")
            (src / "B.h").write_text('#include "C.h"\n', encoding="utf-8")
            (src / "A.h").write_text('#include "B.h"\n', encoding="utf-8")

            proc = self._run(tmpdir)
            self.assertEqual(proc.returncode, 1, msg=proc.stdout + proc.stderr)
            output = proc.stdout + proc.stderr
            self.assertIn("A.h", output)
            self.assertIn("B.h", output)
            self.assertIn("C.h", output)

    def test_commented_out_include_line_does_not_trigger(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            src = pathlib.Path(tmpdir) / "src"
            src.mkdir()
            (src / "A.h").write_text("// #include \"B.h\"\n", encoding="utf-8")
            (src / "B.h").write_text('#include "A.h"\n', encoding="utf-8")

            proc = self._run(tmpdir)
            self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
            self.assertIn("0 cycles", proc.stdout + proc.stderr)

    def test_commented_out_include_block_does_not_trigger(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            src = pathlib.Path(tmpdir) / "src"
            src.mkdir()
            (src / "A.h").write_text("/* #include \"B.h\" */\n", encoding="utf-8")
            (src / "B.h").write_text('#include "A.h"\n', encoding="utf-8")

            proc = self._run(tmpdir)
            self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
            self.assertIn("0 cycles", proc.stdout + proc.stderr)

    def test_real_repository_root_passes(self) -> None:
        proc = self._run(str(REPO_ROOT))
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("0 cycles", proc.stdout + proc.stderr)


def _load_module():
    spec = importlib.util.spec_from_file_location("check_include_cycles", REPO_ROOT / "tools" / "lint" / "check-include-cycles.py")
    if spec is None or spec.loader is None:
        raise RuntimeError("Unable to load check-include-cycles.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class TestCheckIncludeCyclesExpanded(unittest.TestCase):
    def _run(self, root: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [sys.executable, script, "--root", root],
            capture_output=True,
            text=True,
            check=False,
        )

    def test_hpp_and_inc_cycles_and_mixed_cycle(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            src = pathlib.Path(tmpdir) / "src"
            src.mkdir()
            # .hpp cycle
            (src / "A.hpp").write_text('#include "B.hpp"\n', encoding="utf-8")
            (src / "B.hpp").write_text('#include "A.hpp"\n', encoding="utf-8")
            proc = self._run(tmpdir)
            self.assertEqual(proc.returncode, 1, msg=proc.stdout + proc.stderr)
            self.assertIn("A.hpp", proc.stdout)
            self.assertIn("B.hpp", proc.stdout)

        with tempfile.TemporaryDirectory() as tmpdir:
            src = pathlib.Path(tmpdir) / "src"
            src.mkdir()
            # .inc cycle
            (src / "A.inc").write_text('#include "B.inc"\n', encoding="utf-8")
            (src / "B.inc").write_text('#include "A.inc"\n', encoding="utf-8")
            proc = self._run(tmpdir)
            self.assertEqual(proc.returncode, 1, msg=proc.stdout + proc.stderr)
            self.assertIn("A.inc", proc.stdout)

        with tempfile.TemporaryDirectory() as tmpdir:
            src = pathlib.Path(tmpdir) / "src"
            src.mkdir()
            # mixed .h -> .hpp -> .inc -> .h
            (src / "A.h").write_text('#include "B.hpp"\n', encoding="utf-8")
            (src / "B.hpp").write_text('#include "C.inc"\n', encoding="utf-8")
            (src / "C.inc").write_text('#include "A.h"\n', encoding="utf-8")
            proc = self._run(tmpdir)
            self.assertEqual(proc.returncode, 1, msg=proc.stdout + proc.stderr)
            out = proc.stdout + proc.stderr
            self.assertIn("A.h", out)
            self.assertIn("B.hpp", out)
            self.assertIn("C.inc", out)

    def test_digit_separator_and_unterminated_apostrophe_preceding_line(self) -> None:
        mod = _load_module()
        # digit separator should not confuse stripping
        src = "int x = 1'000;\n#include \"B.h\"\n"
        cleaned = mod.strip_comments(src)
        self.assertIn('#include "B.h"', cleaned)
        # unterminated quote or apostrophe in comment on preceding line must not swallow next line
        src2 = "char c = '\\'';\n#include \"B.h\"\n"
        cleaned2 = mod.strip_comments(src2)
        self.assertIn('#include "B.h"', cleaned2)
        src3 = 'const char* bad = "unterminated\n#include "B.h"\n'
        cleaned3 = mod.strip_comments(src3)
        self.assertIn('#include "B.h"', cleaned3)
        src4 = "// don't break\n#include \"B.h\"\n"
        cleaned4 = mod.strip_comments(src4)
        self.assertIn('#include "B.h"', cleaned4)

    def test_raw_string_fake_include_behavior_and_multiline_block_ignored(self) -> None:
        # Actual behavior: strip_comments preserves raw string bodies, so an #include-like
        # line inside a raw string is still seen by INCLUDE_RE (script limitation).
        with tempfile.TemporaryDirectory() as tmpdir:
            src = pathlib.Path(tmpdir) / "src"
            src.mkdir()
            (src / "A.h").write_text(
                'const char* s = R"(\n#include "B.h"\n)";\n',
                encoding="utf-8",
            )
            (src / "B.h").write_text('#include "A.h"\n', encoding="utf-8")
            proc = self._run(tmpdir)
            self.assertEqual(proc.returncode, 1, msg=proc.stdout + proc.stderr)

        with tempfile.TemporaryDirectory() as tmpdir:
            src = pathlib.Path(tmpdir) / "src"
            src.mkdir()
            (src / "A.h").write_text("/*\n#include \"B.h\"\n*/\n", encoding="utf-8")
            (src / "B.h").write_text('#include "A.h"\n', encoding="utf-8")
            proc = self._run(tmpdir)
            self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)

    def test_self_include_cycle_and_multiple_disjoint_cycles_sorted(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            src = pathlib.Path(tmpdir) / "src"
            src.mkdir()
            (src / "Self.h").write_text('#include "Self.h"\n', encoding="utf-8")
            proc = self._run(tmpdir)
            self.assertEqual(proc.returncode, 1, msg=proc.stdout + proc.stderr)
            self.assertIn("Self.h", proc.stdout)

        with tempfile.TemporaryDirectory() as tmpdir:
            src = pathlib.Path(tmpdir) / "src"
            (src / "b").mkdir(parents=True)
            (src / "a").mkdir(parents=True)
            # two disjoint cycles
            (src / "b" / "B1.h").write_text('#include "b/B2.h"\n', encoding="utf-8")
            (src / "b" / "B2.h").write_text('#include "b/B1.h"\n', encoding="utf-8")
            (src / "a" / "A1.h").write_text('#include "a/A2.h"\n', encoding="utf-8")
            (src / "a" / "A2.h").write_text('#include "a/A1.h"\n', encoding="utf-8")
            proc = self._run(tmpdir)
            self.assertEqual(proc.returncode, 1, msg=proc.stdout + proc.stderr)
            # output should contain both cycles; sorted by SCC sort (lexicographic)
            out_lines = [line for line in proc.stdout.splitlines() if "->" in line]
            self.assertEqual(len(out_lines), 2)
            self.assertIn("a/A1.h", out_lines[0])
            self.assertIn("b/B1.h", out_lines[1])

    def test_missing_src_exits_2(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            proc = self._run(tmpdir)
        self.assertEqual(proc.returncode, 2, msg=proc.stdout + proc.stderr)
        self.assertIn("src directory not found", proc.stderr)

    def test_include_escaping_src_and_non_header_ignored(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            src = root / "src"
            src.mkdir()
            (root / "outside.h").write_text('#include "src/A.h"\n', encoding="utf-8")
            (src / "A.h").write_text('#include "../outside.h"\n', encoding="utf-8")
            # non-header include target
            (src / "C.cpp").write_text("int x;\n", encoding="utf-8")
            (src / "B.h").write_text('#include "C.cpp"\n', encoding="utf-8")
            proc = self._run(tmpdir)
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)

    def test_resolve_include_oserror_and_lookup_order(self) -> None:
        mod = _load_module()
        with tempfile.TemporaryDirectory() as tmpdir:
            root = pathlib.Path(tmpdir)
            src = root / "src"
            (src / "sub").mkdir(parents=True)
            header = src / "sub" / "A.h"
            header.write_text("", encoding="utf-8")
            target = src / "sub" / "B.h"
            target.write_text("", encoding="utf-8")

            # slash vs non-slash lookup order
            # no-slash: tries header.parent / inc then src / inc
            (src / "B.h").write_text("", encoding="utf-8")
            found = mod.resolve_include(header, "B.h", src)
            self.assertIsNotNone(found)
            self.assertEqual(found.resolve(), target.resolve())

            # with slash: tries src/inc then header.parent/inc
            (src / "sub2").mkdir(parents=True)
            (src / "sub2" / "C.h").write_text("", encoding="utf-8")
            found2 = mod.resolve_include(header, "sub2/C.h", src)
            self.assertIsNotNone(found2)
            self.assertEqual(found2.resolve(), (src / "sub2" / "C.h").resolve())

            # OSError path
            real_resolve = pathlib.Path.resolve

            def boom(self, *args, **kwargs):
                if self.name == "Boom.h":
                    raise OSError("boom")
                return real_resolve(self, *args, **kwargs)

            with mock.patch.object(pathlib.Path, "resolve", boom):
                res = mod.resolve_include(header, "Boom.h", src)
            self.assertIsNone(res)

    def test_find_cycle_in_scc_direct(self) -> None:
        mod = _load_module()
        # 1-node self cycle
        self.assertEqual(mod.find_cycle_in_scc(["A"], {"A": ["A"]}), ["A", "A"])
        # 2-node
        adj2 = {"A": ["B"], "B": ["A"]}
        self.assertEqual(mod.find_cycle_in_scc(["A", "B"], adj2), ["A", "B", "A"])
        # multi-node shortest path (A->B->A is shorter than A->C->B->A when A starts)
        adj3 = {"A": ["B", "C"], "B": ["A"], "C": ["B"]}
        cycle = mod.find_cycle_in_scc(["A", "B", "C"], adj3)
        self.assertEqual(cycle, ["A", "B", "A"])
        # fallback edge (no path back to start through SCC neighbors except direct? craft case)
        # make scc contain nodes but no route back to start; function should return [start,start]
        adj_fb = {"A": ["B"], "B": [], "C": ["A"]}
        # only B reachable from A, and B has no edges to A
        self.assertEqual(mod.find_cycle_in_scc(["A", "B"], adj_fb), ["A", "A"])

    def test_strip_comments_direct(self) -> None:
        mod = _load_module()
        # line comment
        self.assertEqual(mod.strip_comments('int x; // hi\n'), 'int x; \n')
        # inline block
        self.assertEqual(mod.strip_comments('a/*b*/c'), 'a c')
        # multiline block newline preservation
        self.assertEqual(mod.strip_comments('a/*\n\n*/b'), 'a\n\nb')
        # string/char preserved
        src = 'const char* s = "// not"; char c = \'"\';\n'
        cleaned = mod.strip_comments(src)
        self.assertIn('"// not"', cleaned)
        # raw string preserved
        raw = 'R"(/* not comment */ // nope)"\n'
        cleaned_raw = mod.strip_comments(raw)
        self.assertIn("/* not comment */", cleaned_raw)
        # digit separator preserved
        cleaned_num = mod.strip_comments("int x = 1'000;\n")
        self.assertIn("1'000", cleaned_num)


if __name__ == "__main__":
    unittest.main()
