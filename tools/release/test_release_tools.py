#!/usr/bin/env python3
"""Unit tests for tools/release/changelog.py and tools/release/check-release.py."""

from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

RELEASE_DIR = Path(__file__).resolve().parent
REPO_ROOT = RELEASE_DIR.parent.parent
CHANGELOG_PY = RELEASE_DIR / "changelog.py"
CHECK_RELEASE_PY = RELEASE_DIR / "check-release.py"


def run_tool(script: Path, *args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(script), *args],
        capture_output=True,
        text=True,
        check=False,
    )


class ReleaseToolsTest(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp_dir = Path(self._tmp.name)
        self.cmake = self.tmp_dir / "CMakeLists.txt"
        self.changelog = self.tmp_dir / "CHANGELOG.md"

    def tearDown(self) -> None:
        self._tmp.cleanup()

    def write_fixtures(self, cmake_ver: str, changelog_text: str) -> None:
        self.cmake.write_text(
            f"cmake_minimum_required(VERSION 3.25)\nproject(livesp16 VERSION {cmake_ver} LANGUAGES C CXX)\n",
            encoding="utf-8",
        )
        self.changelog.write_text(changelog_text, encoding="utf-8")

    def test_exact_match_and_changelog_extraction(self) -> None:
        self.write_fixtures(
            "0.2.0",
            "# Changelog\n\n## [Unreleased]\n\n## [0.2.0] - 2026-12-04\n\n### Added\n- CD pipeline\n\n## [0.1.0] - 2026-11-01\n- Initial\n",
        )
        res = run_tool(
            CHECK_RELEASE_PY,
            "--verify",
            "v0.2.0",
            "--cmake",
            str(self.cmake),
            "--changelog",
            str(self.changelog),
        )
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("version=0.2.0 (cmake=0.2.0)", res.stdout)

        notes = run_tool(CHANGELOG_PY, "--file", str(self.changelog), "v0.2.0")
        self.assertEqual(notes.returncode, 0, notes.stderr)
        self.assertIn("- CD pipeline", notes.stdout)
        self.assertNotIn("- Initial", notes.stdout)

    def test_prerelease_fallback_to_base_changelog(self) -> None:
        self.write_fixtures(
            "0.2.0",
            "# Changelog\n\n## [0.2.0] - 2026-12-04\n- Candidate changes\n",
        )
        res = run_tool(
            CHECK_RELEASE_PY,
            "--verify",
            "0.2.0-rc.1",
            "--cmake",
            str(self.cmake),
            "--changelog",
            str(self.changelog),
        )
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("version=0.2.0-rc.1 (cmake=0.2.0)", res.stdout)

        notes = run_tool(
            CHANGELOG_PY,
            "--file",
            str(self.changelog),
            "--allow-base-fallback",
            "0.2.0-rc.1",
        )
        self.assertEqual(notes.returncode, 0, notes.stderr)
        self.assertIn("- Candidate changes", notes.stdout)

    def test_version_mismatch_fails(self) -> None:
        self.write_fixtures(
            "0.0.1",
            "# Changelog\n\n## [0.2.0] - 2026-12-04\n- Something\n",
        )
        res = run_tool(
            CHECK_RELEASE_PY,
            "--verify",
            "v0.2.0",
            "--cmake",
            str(self.cmake),
            "--changelog",
            str(self.changelog),
        )
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("Version mismatch", res.stderr)

    def test_missing_or_empty_changelog_fails(self) -> None:
        self.write_fixtures(
            "0.2.0",
            "# Changelog\n\n## [0.2.0] - 2026-12-04\n\n## [0.1.0]\n- Old\n",
        )
        empty_res = run_tool(
            CHECK_RELEASE_PY,
            "--verify",
            "0.2.0",
            "--cmake",
            str(self.cmake),
            "--changelog",
            str(self.changelog),
        )
        self.assertNotEqual(empty_res.returncode, 0)

        missing_res = run_tool(
            CHANGELOG_PY,
            "--file",
            str(self.changelog),
            "--check",
            "0.9.9",
        )
        self.assertNotEqual(missing_res.returncode, 0)

    def test_invalid_semver_fails(self) -> None:
        self.write_fixtures("0.2.0", "## [0.2.0]\n- ok\n")
        res = run_tool(
            CHECK_RELEASE_PY,
            "--verify",
            "nightly",
            "--cmake",
            str(self.cmake),
            "--changelog",
            str(self.changelog),
        )
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("Invalid SemVer", res.stderr)

    def test_print_version_real_repo(self) -> None:
        res = run_tool(
            CHECK_RELEASE_PY,
            "--print-version",
            "--cmake",
            str(REPO_ROOT / "CMakeLists.txt"),
        )
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertRegex(res.stdout.strip(), r"^[0-9]+\.[0-9]+\.[0-9]+$")


if __name__ == "__main__":
    unittest.main()
