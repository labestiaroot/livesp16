#!/usr/bin/env python3
"""Executable CLI tests for tools/lint/check-include-cycles.py."""

from __future__ import annotations

import pathlib
import subprocess
import sys
import tempfile
import unittest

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


if __name__ == "__main__":
    unittest.main()
