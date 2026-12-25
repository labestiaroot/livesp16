#!/usr/bin/env python3
"""Executable CLI and unit tests for tools/lint/check-docs-sync.py."""

from __future__ import annotations

import importlib.util
import json
import pathlib
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
SCRIPT_PATH = REPO_ROOT / "tools" / "lint" / "check-docs-sync.py"

BASE_COMMIT = "abc123def456"

BASE_METRICS = {
    "dagModules": 3,
    "baselineManifestCommit": BASE_COMMIT,
    "sourceFiles": 10,
    "cppFiles": 4,
    "headerFiles": 6,
    "testFiles": 7,
    "totalLoc": 1234,
    "functionsCount": 20,
    "classesCount": 5,
    "callgraphEdges": 30,
    "dagViolations": 0,
    "rtLintFindings": 0,
    "screensCount": 2,
    "uniqueScreenIds": 21,
    "registeredPopups": 1,
    "registeredParams": 12,
    "hwXrefsCount": 13,
}

BASE_CHANGELOG = """# Changelog

All notable changes are documented here.

## [Unreleased]

### Added
- Added a new feature (#123).

### Fixed
- Fixed a regression (#124).

## [0.0.1] - 2026-01-01

### Added
- Initial release.

[Unreleased]: https://example.com/compare/v0.0.1...HEAD
[0.0.1]: https://example.com/releases/tag/v0.0.1
"""

BASE_INDEX = """# Atlas Index

| Metric | Value |
| :--- | :--- |
| dagModules | 3 |
| sourceFiles | 10 |
| cppFiles | 4 |
| headerFiles | 6 |
| testFiles | 7 |
| totalLoc | 1,234 |
| functionsCount | 20 |
| classesCount | 5 |
| callgraphEdges | 30 |
| dagViolations | 0 |
| rtLintFindings | 0 |
| screensCount | 2 |
| uniqueScreenIds | 21 |
| registeredPopups | 1 |
| registeredParams | 12 |
| hwXrefsCount | 13 |
| baselineManifestCommit | abc123def456 |
"""


def _load_module():
    spec = importlib.util.spec_from_file_location("check_docs_sync", SCRIPT_PATH)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Unable to load module spec from {SCRIPT_PATH}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _legacy_name() -> str:
    return "free" + "sp16"


def _deprecated_pascal_name() -> str:
    return "Live" + "Sixteen"


def _deprecated_spaced_name() -> str:
    return "Live" + " " + "Sixteen"


def _base_atlas_data() -> dict:
    return {
        "schemaVersion": "2.0.0",
        "gitCommit": BASE_COMMIT,
        "metrics": dict(BASE_METRICS),
        "screens": [{"id": "home"}, {"id": "mixer"}],
        "popups": [{"id": "copy"}],
    }


def _matching_manifest() -> dict:
    return {"gitCommit": BASE_COMMIT, "metrics": dict(BASE_METRICS)}


def _write(root: pathlib.Path, rel: str, content: str) -> pathlib.Path:
    path = root / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8")
    return path


class TestHelpers(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_module()

    def test_extract_pr_tokens(self) -> None:
        tokens = self.mod.extract_pr_tokens(
            "Fixes #12 and #123, duplicate #12, and PR #99."
        )
        self.assertEqual(tokens, {"12", "123", "99"})
        # A trailing non-boundary suffix is not a standalone token.
        self.assertEqual(self.mod.extract_pr_tokens("#123abc"), set())

    def test_changelog_active_text(self) -> None:
        text = "## [Unreleased]\n- new\n## [0.2.3] - old\n- old\n"
        active = self.mod.changelog_active_text(text)
        self.assertEqual(active, "## [Unreleased]\n- new\n")
        self.assertEqual(self.mod.changelog_active_text("no cutoff"), "no cutoff")

    def test_strip_ignored_markdown(self) -> None:
        text = (
            "visible [ok](guide.md)\n"
            "<!-- [hidden](missing-comment.md) -->\n"
            "```md\n[hidden](missing-fence.md)\n```\n"
        )
        stripped = self.mod.strip_ignored_markdown(text)
        self.assertIn("visible [ok](guide.md)", stripped)
        self.assertNotIn("missing-comment.md", stripped)
        self.assertNotIn("missing-fence.md", stripped)

    def test_manifest_metric_lookup(self) -> None:
        self.assertEqual(self.mod.manifest_metric({"metrics": {"sourceFiles": 1}}, "sourceFiles"), 1)
        self.assertEqual(self.mod.manifest_metric({"sourceFiles": 2}, "sourceFiles"), 2)
        self.assertEqual(
            self.mod.manifest_metric(
                {
                    "totals": {
                        "srcFiles": 3,
                        "srcByExt": {"cpp": 4, "h": 5},
                        "edgesCount": 6,
                        "popupsCount": 7,
                    },
                    "counts": {"modules": 8},
                },
                "sourceFiles",
            ),
            3,
        )
        self.assertEqual(
            self.mod.manifest_metric({"totals": {"srcByExt": {"cpp": 4}}}, "cppFiles"), 4
        )
        self.assertEqual(
            self.mod.manifest_metric({"totals": {"edgesCount": 6}}, "callgraphEdges"), 6
        )
        self.assertEqual(
            self.mod.manifest_metric({"totals": {"popupsCount": 7}}, "registeredPopups"), 7
        )
        self.assertEqual(self.mod.manifest_metric({"counts": {"modules": 8}}, "dagModules"), 8)
        self.assertIsNone(self.mod.manifest_metric({"totals": {"srcFiles": 3}}, "totals"))

    def test_normalize_git_path(self) -> None:
        self.assertEqual(self.mod.normalize_git_path("a\\b\\c.py"), "a/b/c.py")
        with mock.patch.object(self.mod.sys, "platform", "linux"):
            self.assertEqual(
                self.mod.normalize_git_path("C:\\Users\\demo\\repo"),
                "/mnt/c/Users/demo/repo",
            )
            self.assertEqual(
                self.mod.normalize_git_path("D:/work/repo"),
                "/mnt/d/work/repo",
            )
        with mock.patch.object(self.mod.sys, "platform", "win32"):
            self.assertEqual(
                self.mod.normalize_git_path("C:\\Users\\demo\\repo"),
                "C:/Users/demo/repo",
            )


class DocsSyncFixtureTestCase(unittest.TestCase):
    """Shared isolated git-repository fixture for check-docs-sync CLI tests."""

    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name)

        self.write("CHANGELOG.md", BASE_CHANGELOG)
        self.write("README.md", "# Fixture\n\nSee [guide](docs/guide.md).\n")
        self.write(
            "docs/guide.md",
            "# Guide\n\nSee [README](../README.md) and [section](#section).\n",
        )
        self.write_json("docs/atlas/livesp16-atlas-index.json", _base_atlas_data())
        self.write("docs/atlas/INDEX.md", BASE_INDEX)

        self._git("init", "-q")
        self._git("config", "user.email", "test@example.com")
        self._git("config", "user.name", "Test User")
        self._git("config", "commit.gpgsign", "false")
        self.commit("chore: initial fixture")

    def _git(self, *args: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            ["git", *args],
            cwd=str(self.root),
            capture_output=True,
            text=True,
            check=True,
        )

    def write(self, rel: str, content: str) -> pathlib.Path:
        return _write(self.root, rel, content)

    def read(self, rel: str) -> str:
        return (self.root / rel).read_text(encoding="utf-8")

    def write_json(self, rel: str, data: dict) -> pathlib.Path:
        return self.write(rel, json.dumps(data, indent=2) + "\n")

    def read_json(self, rel: str) -> dict:
        return json.loads(self.read(rel))

    def commit(self, message: str) -> None:
        self._git("add", "-A")
        self._git("commit", "-q", "-m", message)

    def empty_commit(self, message: str) -> None:
        self._git("commit", "-q", "--allow-empty", "-m", message)

    def head_sha(self) -> str:
        return self._git("rev-parse", "HEAD").stdout.strip()

    def run_gate(self, *args: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [
                sys.executable,
                str(SCRIPT_PATH),
                "--repo-root",
                str(self.root),
                *args,
            ],
            cwd=str(REPO_ROOT),
            capture_output=True,
            text=True,
            check=False,
        )

    def run_json(self, *args: str) -> tuple[subprocess.CompletedProcess[str], dict]:
        proc = self.run_gate("--json", *args)
        return proc, json.loads(proc.stdout)

    def assert_clean(self, proc: subprocess.CompletedProcess[str]) -> None:
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)

    def assert_fails(
        self, proc: subprocess.CompletedProcess[str], *needles: str
    ) -> None:
        self.assertEqual(proc.returncode, 1, msg=proc.stdout + proc.stderr)
        for needle in needles:
            self.assertIn(needle, proc.stdout, msg=proc.stdout + proc.stderr)

    def insert_before_001(self, block: str) -> None:
        text = self.read("CHANGELOG.md")
        updated = text.replace("## [0.0.1] - 2026-01-01", block + "## [0.0.1] - 2026-01-01")
        self.write("CHANGELOG.md", updated)


class TestHappyPath(DocsSyncFixtureTestCase):
    def test_text_mode_ok(self) -> None:
        proc = self.run_gate()
        self.assert_clean(proc)
        self.assertIn("check-docs-sync: OK", proc.stdout)

    def test_json_ok_true(self) -> None:
        proc, data = self.run_json()
        self.assert_clean(proc)
        self.assertTrue(data["ok"])
        self.assertEqual(data["errors"], [])
        self.assertEqual(data["manifest"], "skipped")

    def test_happy_path_with_pr_tokens_in_git_log(self) -> None:
        self.empty_commit("feat: add feature (#123, #124)")
        proc, data = self.run_json()
        self.assert_clean(proc)
        self.assertTrue(data["ok"])

    def test_matching_manifest_checked(self) -> None:
        manifest = self.root / "manifest.json"
        self.write_json("manifest.json", _matching_manifest())
        proc, data = self.run_json(
            "--manifest", str(manifest), "--require-manifest"
        )
        self.assert_clean(proc)
        self.assertTrue(data["ok"])
        self.assertEqual(data["manifest"], "checked")

    def test_default_manifest_location_checked(self) -> None:
        self.write_json(
            "dist/livesp16-atlas/index/livesp16-manifest.json",
            _matching_manifest(),
        )
        proc, data = self.run_json("--require-manifest")
        self.assert_clean(proc)
        self.assertTrue(data["ok"])
        self.assertEqual(data["manifest"], "checked")


class TestPrTokenCheck(DocsSyncFixtureTestCase):
    def test_missing_pr_token_fails(self) -> None:
        self.empty_commit("feat: undocumented change (#999)")
        proc = self.run_gate()
        self.assert_fails(proc, "missing PR tokens: #999", "#999")

    def test_multiple_missing_tokens_reported_sorted(self) -> None:
        self.empty_commit("fix: two undocumented changes (#20) (#3)")
        proc = self.run_gate()
        self.assert_fails(proc, "missing PR tokens: #3, #20")

    def test_word_boundary_prevents_prefix_match(self) -> None:
        text = self.read("CHANGELOG.md")
        text = text.replace(
            "- Added a new feature (#123).",
            "- Added a new feature (#123) and note (#999).",
        )
        self.write("CHANGELOG.md", text)
        self.empty_commit("fix: token (#99)")
        proc = self.run_gate()
        self.assert_fails(proc, "missing PR tokens: #99")


class TestChangelogStructure(DocsSyncFixtureTestCase):
    def test_changelog_missing_fails(self) -> None:
        (self.root / "CHANGELOG.md").unlink()
        proc = self.run_gate()
        self.assert_fails(proc, "CHANGELOG.md missing")

    def test_missing_title_fails(self) -> None:
        self.write("CHANGELOG.md", BASE_CHANGELOG.replace("# Changelog\n", "", 1))
        proc = self.run_gate()
        self.assert_fails(proc, "missing '# Changelog' title")

    def test_first_block_must_be_unreleased(self) -> None:
        self.write(
            "CHANGELOG.md",
            "# Changelog\n\n"
            "## [0.0.1] - 2026-01-01\n\n"
            "### Added\n"
            "- Initial release.\n\n"
            "## [Unreleased]\n\n"
            "### Added\n"
            "- New feature (#123).\n\n"
            "[Unreleased]: https://example.com/u\n"
            "[0.0.1]: https://example.com/0\n",
        )
        proc = self.run_gate()
        self.assert_fails(proc, "first version block must be '## [Unreleased]'")

    def test_missing_unreleased_link_reference_fails(self) -> None:
        text = self.read("CHANGELOG.md").replace(
            "[Unreleased]: https://example.com/compare/v0.0.1...HEAD\n", ""
        )
        self.write("CHANGELOG.md", text)
        proc = self.run_gate()
        self.assert_fails(proc, "missing [Unreleased] link reference at bottom")

    def test_missing_001_link_reference_fails(self) -> None:
        text = self.read("CHANGELOG.md").replace(
            "[0.0.1]: https://example.com/releases/tag/v0.0.1\n", ""
        )
        self.write("CHANGELOG.md", text)
        proc = self.run_gate()
        self.assert_fails(proc, "missing [0.0.1] link reference at bottom")

    def test_no_001_block_does_not_require_001_reference(self) -> None:
        self.write(
            "CHANGELOG.md",
            "# Changelog\n\n"
            "## [Unreleased]\n\n"
            "### Added\n"
            "- New feature (#123).\n\n"
            "[Unreleased]: https://example.com/u\n",
        )
        proc = self.run_gate()
        self.assert_clean(proc)

    def test_unreleased_requires_subsection(self) -> None:
        self.write(
            "CHANGELOG.md",
            "# Changelog\n\n"
            "## [Unreleased]\n\n"
            "## [0.0.1] - 2026-01-01\n\n"
            "### Added\n"
            "- Initial release.\n\n"
            "[Unreleased]: https://example.com/u\n"
            "[0.0.1]: https://example.com/0\n",
        )
        proc = self.run_gate()
        self.assert_fails(
            proc, "'## [Unreleased]' must contain at least one '###' subsection"
        )

    def test_unreleased_empty_subsection_fails(self) -> None:
        self.insert_before_001("### Security\n\n")
        proc = self.run_gate()
        self.assert_fails(proc, "empty '### Security' subsection in ## [Unreleased]")

    def test_unreleased_bullet_outside_heading_fails(self) -> None:
        text = self.read("CHANGELOG.md").replace(
            "## [Unreleased]\n", "## [Unreleased]\n\n- stray bullet\n", 1
        )
        self.write("CHANGELOG.md", text)
        proc = self.run_gate()
        self.assert_fails(proc, "sits outside a '###' heading")

    def test_duplicate_fixed_subsection_fails(self) -> None:
        text = self.read("CHANGELOG.md").replace(
            "### Fixed\n- Fixed a regression (#124).\n",
            "### Fixed\n- Fixed a regression (#124).\n\n### Fixed\n- Another fix.\n",
            1,
        )
        self.write("CHANGELOG.md", text)
        proc = self.run_gate()
        self.assert_fails(proc, "duplicate '### Fixed' in block ## [Unreleased]")

    def test_duplicate_changed_subsection_fails(self) -> None:
        self.insert_before_001(
            "### Changed\n- First change.\n\n"
            "### Changed\n- Second change.\n\n"
        )
        proc = self.run_gate()
        self.assert_fails(proc, "duplicate '### Changed' in block ## [Unreleased]")

    def test_invalid_kac_subsection_in_active_fails(self) -> None:
        self.insert_before_001("### Improved\n- Something improved.\n\n")
        proc = self.run_gate()
        self.assert_fails(
            proc, "invalid KaC subsection '### Improved' in block ## [Unreleased]"
        )

    def test_historical_block_allows_non_kac_subsection(self) -> None:
        self.insert_before_001(
            "## [0.2.3] - 2026-01-01\n\n"
            "### Upstream Notes\n"
            "- Imported from upstream.\n\n"
        )
        proc = self.run_gate()
        self.assert_clean(proc)


class TestAntiDump(DocsSyncFixtureTestCase):
    def test_nine_pr_tokens_on_one_line_fails(self) -> None:
        text = self.read("CHANGELOG.md").replace(
            "- Added a new feature (#123).",
            "- Batch: (#1) (#2) (#3) (#4) (#5) (#6) (#7) (#8) (#9)",
        )
        self.write("CHANGELOG.md", text)
        proc = self.run_gate()
        self.assert_fails(proc, "line packs 9 PR tokens (max 8)")

    def test_eight_pr_tokens_on_one_line_passes(self) -> None:
        text = self.read("CHANGELOG.md").replace(
            "- Added a new feature (#123).",
            "- Batch: (#1) (#2) (#3) (#4) (#5) (#6) (#7) (#8)",
        )
        self.write("CHANGELOG.md", text)
        proc = self.run_gate()
        self.assert_clean(proc)

    def test_pr_coverage_index_phrase_fails(self) -> None:
        text = self.read("CHANGELOG.md").replace(
            "- Added a new feature (#123).",
            "- Added a new feature (#123).\n- See PR coverage index for details.",
        )
        self.write("CHANGELOG.md", text)
        proc = self.run_gate()
        self.assert_fails(proc, "lazy 'PR coverage index' shortcut is forbidden")

    def test_historical_section_allows_dense_pr_line(self) -> None:
        self.insert_before_001(
            "## [0.2.3] - 2026-01-01\n\n"
            "### Changed\n"
            "- Historical batch: (#1) (#2) (#3) (#4) (#5) (#6) (#7) (#8) (#9)\n\n"
        )
        proc = self.run_gate()
        self.assert_clean(proc)


class TestAtlasParity(DocsSyncFixtureTestCase):
    def test_index_stale_source_files_fails(self) -> None:
        index = self.read("docs/atlas/INDEX.md").replace(
            "| sourceFiles | 10 |", "| sourceFiles | 11 |"
        )
        self.write("docs/atlas/INDEX.md", index)
        proc = self.run_gate()
        self.assert_fails(proc, "INDEX.md: missing value for sourceFiles (10)")

    def test_index_numeric_boundary_rejects_partial_match(self) -> None:
        index = self.read("docs/atlas/INDEX.md").replace(
            "| sourceFiles | 10 |", "| sourceFiles | 103 |"
        )
        self.write("docs/atlas/INDEX.md", index)
        proc = self.run_gate()
        self.assert_fails(proc, "INDEX.md: missing value for sourceFiles (10)")

    def test_index_stale_screens_count_fails(self) -> None:
        index = self.read("docs/atlas/INDEX.md").replace(
            "| screensCount | 2 |", "| screensCount | 99 |"
        )
        self.write("docs/atlas/INDEX.md", index)
        proc = self.run_gate()
        self.assert_fails(proc, "INDEX.md: missing value for screensCount (2)")

    def test_index_stale_registered_popups_fails(self) -> None:
        index = self.read("docs/atlas/INDEX.md").replace(
            "| registeredPopups | 1 |", "| registeredPopups | 99 |"
        )
        self.write("docs/atlas/INDEX.md", index)
        proc = self.run_gate()
        self.assert_fails(proc, "INDEX.md: missing value for registeredPopups (1)")

    def test_index_stale_baseline_manifest_commit_fails(self) -> None:
        index = self.read("docs/atlas/INDEX.md").replace(BASE_COMMIT, "zzz999")
        self.write("docs/atlas/INDEX.md", index)
        proc = self.run_gate()
        self.assert_fails(
            proc, f"INDEX.md: missing baselineManifestCommit value ({BASE_COMMIT})"
        )

    def test_atlas_screens_count_mismatch_fails(self) -> None:
        data = self.read_json("docs/atlas/livesp16-atlas-index.json")
        data["screens"] = data["screens"][:1]
        self.write_json("docs/atlas/livesp16-atlas-index.json", data)
        proc = self.run_gate()
        self.assert_fails(proc, "atlas: screensCount 2 != len(screens) 1")

    def test_atlas_popups_count_mismatch_fails(self) -> None:
        data = self.read_json("docs/atlas/livesp16-atlas-index.json")
        data["popups"] = []
        self.write_json("docs/atlas/livesp16-atlas-index.json", data)
        proc = self.run_gate()
        self.assert_fails(proc, "atlas: registeredPopups 1 != len(popups) 0")

    def test_missing_atlas_json_fails(self) -> None:
        (self.root / "docs" / "atlas" / "livesp16-atlas-index.json").unlink()
        proc = self.run_gate()
        self.assert_fails(proc, "atlas index json missing")

    def test_invalid_atlas_json_fails(self) -> None:
        self.write("docs/atlas/livesp16-atlas-index.json", "{not valid json")
        proc = self.run_gate()
        self.assert_fails(proc, "atlas index json parse error")

    def test_missing_index_md_fails(self) -> None:
        (self.root / "docs" / "atlas" / "INDEX.md").unlink()
        proc = self.run_gate()
        self.assert_fails(proc, "INDEX.md missing")

    def test_cmake_atlas_version_mismatch_and_match(self) -> None:
        self.write(
            "CMakeLists.txt",
            "cmake_minimum_required(VERSION 3.20)\n"
            "# project(livesp16 VERSION 9.9.9)\n"
            "project(livesp16 VERSION 1.0.0 LANGUAGES C CXX)\n",
        )
        data = self.read_json("docs/atlas/livesp16-atlas-index.json")
        data["version"] = "0.0.1"
        self.write_json("docs/atlas/livesp16-atlas-index.json", data)
        proc_bad = self.run_gate()
        self.assert_fails(proc_bad, "atlas version mismatch: doc=0.0.1 cmake=1.0.0")

        data["version"] = "1.0.0"
        self.write_json("docs/atlas/livesp16-atlas-index.json", data)
        proc_ok = self.run_gate()
        self.assert_clean(proc_ok)


class TestManifestParity(DocsSyncFixtureTestCase):
    def test_manifest_git_commit_mismatch_fails(self) -> None:
        manifest = _matching_manifest()
        manifest["gitCommit"] = "deadbeef0000"
        path = self.write_json("manifest.json", manifest)
        proc = self.run_gate("--manifest", str(path), "--require-manifest")
        self.assert_fails(
            proc, f"manifest gitCommit mismatch: doc={BASE_COMMIT} manifest=deadbeef0000"
        )

    def test_manifest_baseline_commit_mismatch_fails(self) -> None:
        data = self.read_json("docs/atlas/livesp16-atlas-index.json")
        data["metrics"]["baselineManifestCommit"] = "base99999999"
        self.write_json("docs/atlas/livesp16-atlas-index.json", data)
        index = self.read("docs/atlas/INDEX.md").replace(BASE_COMMIT, "base99999999")
        self.write("docs/atlas/INDEX.md", index)
        path = self.write_json("manifest.json", _matching_manifest())
        proc = self.run_gate("--manifest", str(path), "--require-manifest")
        self.assert_fails(
            proc,
            "manifest baselineManifestCommit mismatch: "
            f"doc=base99999999 manifest={BASE_COMMIT}",
        )

    def test_manifest_totals_style_mismatch_fails(self) -> None:
        manifest = {
            "gitCommit": BASE_COMMIT,
            "totals": {
                "srcFiles": 999,
                "srcByExt": {"cpp": 4, "h": 6},
                "testFiles": 7,
                "totalLoc": 1234,
                "functionsCount": 20,
                "classesCount": 5,
                "edgesCount": 30,
                "dagViolations": 0,
                "rtLintFindings": 0,
                "screensCount": 2,
                "popupsCount": 1,
                "paramsCount": 12,
                "hwXrefsCount": 13,
            },
            "counts": {"modules": 3},
        }
        path = self.write_json("manifest.json", manifest)
        proc = self.run_gate("--manifest", str(path), "--require-manifest")
        self.assert_fails(proc, "manifest sourceFiles mismatch: doc=10 manifest=999")

    def test_manifest_totals_style_matching_passes(self) -> None:
        manifest = {
            "gitCommit": BASE_COMMIT,
            "totals": {
                "srcFiles": 10,
                "srcByExt": {"cpp": 4, "h": 6},
                "testFiles": 7,
                "totalLoc": 1234,
                "functionsCount": 20,
                "classesCount": 5,
                "edgesCount": 30,
                "dagViolations": 0,
                "rtLintFindings": 0,
                "screensCount": 2,
                "popupsCount": 1,
                "paramsCount": 12,
                "hwXrefsCount": 13,
            },
            "counts": {"modules": 3},
        }
        path = self.write_json("manifest.json", manifest)
        proc, data = self.run_json(
            "--manifest", str(path), "--require-manifest"
        )
        self.assert_clean(proc)
        self.assertTrue(data["ok"])
        self.assertEqual(data["manifest"], "checked")

    def test_manifest_nested_metrics_mismatch_fails(self) -> None:
        manifest = _matching_manifest()
        manifest["metrics"]["cppFiles"] = 99
        path = self.write_json("manifest.json", manifest)
        proc = self.run_gate("--manifest", str(path), "--require-manifest")
        self.assert_fails(proc, "manifest cppFiles mismatch: doc=4 manifest=99")

    def test_require_manifest_missing_default_fails(self) -> None:
        proc = self.run_gate("--require-manifest")
        self.assert_fails(proc, "manifest required but not found")

    def test_require_manifest_missing_explicit_path_fails(self) -> None:
        missing = self.root / "missing-manifest.json"
        proc = self.run_gate(
            "--manifest", str(missing), "--require-manifest"
        )
        self.assert_fails(proc, f"manifest not found: {missing}")

    def test_explicit_missing_manifest_without_require_skipped(self) -> None:
        missing = self.root / "missing-manifest.json"
        proc, data = self.run_json("--manifest", str(missing))
        self.assert_clean(proc)
        self.assertTrue(data["ok"])
        self.assertEqual(data["manifest"], "skipped")

    def test_absent_default_manifest_without_require_passes(self) -> None:
        proc, data = self.run_json()
        self.assert_clean(proc)
        self.assertTrue(data["ok"])
        self.assertEqual(data["manifest"], "skipped")

    def test_manifest_parse_error_fails(self) -> None:
        path = self.write("bad-manifest.json", "{not valid json")
        proc = self.run_gate("--manifest", str(path))
        self.assert_fails(proc, "manifest parse error")

    def test_umbrella_parent_fallback_manifest_discovered(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            umbrella = pathlib.Path(tmp)
            repo = umbrella / "projects" / "livesp16"
            _write(repo, "CHANGELOG.md", BASE_CHANGELOG)
            _write(repo, "README.md", "# Fixture\n\nSee [guide](docs/guide.md).\n")
            _write(
                repo,
                "docs/guide.md",
                "# Guide\n\nSee [README](../README.md) and [section](#section).\n",
            )
            _write(
                repo,
                "docs/atlas/livesp16-atlas-index.json",
                json.dumps(_base_atlas_data(), indent=2) + "\n",
            )
            _write(repo, "docs/atlas/INDEX.md", BASE_INDEX)
            subprocess.run(["git", "init", "-q"], cwd=str(repo), check=True, capture_output=True)
            subprocess.run(["git", "config", "user.email", "test@example.com"], cwd=str(repo), check=True, capture_output=True)
            subprocess.run(["git", "config", "user.name", "Test User"], cwd=str(repo), check=True, capture_output=True)
            subprocess.run(["git", "config", "commit.gpgsign", "false"], cwd=str(repo), check=True, capture_output=True)
            subprocess.run(["git", "add", "-A"], cwd=str(repo), check=True, capture_output=True)
            subprocess.run(["git", "commit", "-q", "-m", "chore: init"], cwd=str(repo), check=True, capture_output=True)

            self.assertFalse(
                (repo / "dist" / "livesp16-atlas" / "index" / "livesp16-manifest.json").exists()
            )
            umbrella_manifest = _write(
                umbrella,
                "dist/livesp16-atlas/index/livesp16-manifest.json",
                json.dumps(_matching_manifest(), indent=2) + "\n",
            )

            proc = subprocess.run(
                [
                    sys.executable,
                    str(SCRIPT_PATH),
                    "--repo-root",
                    str(repo),
                    "--require-manifest",
                    "--json",
                ],
                cwd=str(REPO_ROOT),
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
            data = json.loads(proc.stdout)
            self.assertTrue(data["ok"])
            self.assertEqual(data["manifest"], "checked")

            drifted = _matching_manifest()
            drifted["metrics"]["sourceFiles"] = 999
            umbrella_manifest.write_text(json.dumps(drifted, indent=2) + "\n", encoding="utf-8")
            proc_drift = subprocess.run(
                [sys.executable, str(SCRIPT_PATH), "--repo-root", str(repo)],
                cwd=str(REPO_ROOT),
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(proc_drift.returncode, 1, msg=proc_drift.stdout + proc_drift.stderr)
            self.assertIn("manifest sourceFiles mismatch: doc=10 manifest=999", proc_drift.stdout)


class TestLinks(DocsSyncFixtureTestCase):
    def test_broken_link_in_docs_fails(self) -> None:
        text = self.read("docs/guide.md") + "\n[broken](missing.md)\n"
        self.write("docs/guide.md", text)
        proc = self.run_gate()
        self.assert_fails(proc, "broken link in docs/guide.md: missing.md")

    def test_broken_link_in_readme_fails(self) -> None:
        self.write("README.md", "# Fixture\n\n[broken](missing-readme.md)\n")
        proc = self.run_gate()
        self.assert_fails(proc, "broken link in README.md: missing-readme.md")

    def test_broken_link_in_nested_doc_reports_relative_path(self) -> None:
        self.write(
            "docs/sub/nested.md",
            "# Nested\n\n[broken](../missing.md)\n",
        )
        proc = self.run_gate()
        self.assert_fails(
            proc, "broken link in docs/sub/nested.md: ../missing.md"
        )

    def test_valid_relative_links_and_fragments_queries_pass(self) -> None:
        self.write(
            "docs/guide.md",
            "# Guide\n\n"
            "[readme](../README.md)\n"
            "[guide](guide.md)\n"
            "[self](guide.md#section)\n"
            "[query](guide.md?raw=1)\n"
            "[angle](<guide.md>)\n",
        )
        proc = self.run_gate()
        self.assert_clean(proc)

    def test_external_anchor_and_absolute_links_pass(self) -> None:
        self.write(
            "docs/guide.md",
            "# Guide\n\n"
            "[https](https://example.com/x)\n"
            "[http](http://example.com/x)\n"
            "[mail](mailto:test@example.com)\n"
            "[data](data:text/plain,hello)\n"
            "[anchor](#section)\n"
            "[absolute](/missing-absolute.md)\n",
        )
        proc = self.run_gate()
        self.assert_clean(proc)

    def test_links_inside_html_comments_ignored(self) -> None:
        text = (
            self.read("docs/guide.md")
            + "\n<!-- [broken](missing-comment.md) -->\n"
            + "<!--\n[broken](missing-multiline-comment.md)\n-->\n"
        )
        self.write("docs/guide.md", text)
        proc = self.run_gate()
        self.assert_clean(proc)

    def test_links_inside_code_fences_ignored(self) -> None:
        text = (
            self.read("docs/guide.md")
            + "\n```md\n[broken](missing-fence.md)\n```\n"
        )
        self.write("docs/guide.md", text)
        proc = self.run_gate()
        self.assert_clean(proc)

    def test_escaping_repo_relative_link_ignored(self) -> None:
        text = self.read("docs/guide.md") + "\n[outside](../../outside.md)\n"
        self.write("docs/guide.md", text)
        proc = self.run_gate()
        self.assert_clean(proc)


class TestNaming(DocsSyncFixtureTestCase):
    def test_deprecated_pascal_name_in_docs_fails(self) -> None:
        text = self.read("docs/guide.md") + f"\nMention {_deprecated_pascal_name()}.\n"
        self.write("docs/guide.md", text)
        proc = self.run_gate()
        self.assert_fails(proc, "deprecated PascalCase naming in docs/guide.md")

    def test_deprecated_pascal_name_in_readme_fails(self) -> None:
        self.write(
            "README.md",
            f"# Fixture\n\nMention {_deprecated_pascal_name()}.\n",
        )
        proc = self.run_gate()
        self.assert_fails(proc, "deprecated PascalCase naming in README.md")

    def test_legacy_name_in_docs_fails(self) -> None:
        text = self.read("docs/guide.md") + f"\nMention {_legacy_name()}.\n"
        self.write("docs/guide.md", text)
        proc = self.run_gate()
        self.assert_fails(proc, "prohibited legacy project naming in docs/guide.md")

    def test_legacy_name_in_readme_fails(self) -> None:
        self.write("README.md", f"# Fixture\n\nMention {_legacy_name()}.\n")
        proc = self.run_gate()
        self.assert_fails(proc, "prohibited legacy project naming in README.md")

    def test_legacy_name_in_active_changelog_fails(self) -> None:
        text = self.read("CHANGELOG.md").replace(
            "- Added a new feature (#123).",
            f"- Added a new feature (#123).\n- Mention {_legacy_name()}.",
        )
        self.write("CHANGELOG.md", text)
        proc = self.run_gate()
        self.assert_fails(
            proc, "prohibited legacy project naming in active CHANGELOG.md sections"
        )

    def test_pascal_name_in_active_changelog_fails(self) -> None:
        text = self.read("CHANGELOG.md").replace(
            "- Added a new feature (#123).",
            f"- Added a new feature (#123).\n- Mention {_deprecated_spaced_name()}.",
        )
        self.write("CHANGELOG.md", text)
        proc = self.run_gate()
        self.assert_fails(
            proc, "deprecated PascalCase naming in active CHANGELOG.md sections"
        )

    def test_legacy_name_in_historical_changelog_allowed(self) -> None:
        self.insert_before_001(
            "## [0.2.3] - 2026-01-01\n\n"
            "### Changed\n"
            f"- Historical mention of {_legacy_name()}.\n\n"
        )
        proc = self.run_gate()
        self.assert_clean(proc)

    def test_legacy_name_in_inception_and_verification_allowed(self) -> None:
        self.write(
            "docs/00-inception/history.md",
            f"# History\n\nArchived mention of {_legacy_name()}.\n",
        )
        self.write(
            "docs/02-verification/history.md",
            f"# Verification\n\nArchived mention of {_legacy_name()}.\n",
        )
        proc = self.run_gate()
        self.assert_clean(proc)

    def test_pascal_name_in_historical_docs_still_fails(self) -> None:
        self.write(
            "docs/00-inception/history.md",
            f"# History\n\nMention {_deprecated_pascal_name()}.\n",
        )
        proc = self.run_gate()
        self.assert_fails(
            proc, "deprecated PascalCase naming in docs/00-inception/history.md"
        )


class TestPrBase(DocsSyncFixtureTestCase):
    def test_src_change_without_changelog_fails(self) -> None:
        base = self.head_sha()
        self.write("src/foo.cpp", "int foo() { return 1; }\n")
        self.commit("feat: change source")
        proc = self.run_gate("--pr-base", base)
        self.assert_fails(
            proc, "--pr-base: src/ changed but CHANGELOG.md not in diff"
        )

    def test_src_change_with_changelog_passes(self) -> None:
        base = self.head_sha()
        self.write("src/foo.cpp", "int foo() { return 1; }\n")
        text = self.read("CHANGELOG.md").replace(
            "- Added a new feature (#123).",
            "- Added a new feature (#123).\n- Updated source.",
        )
        self.write("CHANGELOG.md", text)
        self.commit("feat: update source and changelog")
        proc = self.run_gate("--pr-base", base)
        self.assert_clean(proc)
        self.assertIn("check-docs-sync: OK", proc.stdout)

    def test_docs_only_change_without_changelog_passes(self) -> None:
        base = self.head_sha()
        self.write("docs/new-guide.md", "# New Guide\n\nContent.\n")
        self.commit("docs: add guide")
        proc = self.run_gate("--pr-base", base)
        self.assert_clean(proc)

    def test_changelog_only_change_passes(self) -> None:
        base = self.head_sha()
        text = self.read("CHANGELOG.md").replace(
            "- Added a new feature (#123).",
            "- Added a new feature (#123).\n- Changelog-only edit.",
        )
        self.write("CHANGELOG.md", text)
        self.commit("docs: update changelog")
        proc = self.run_gate("--pr-base", base)
        self.assert_clean(proc)

    def test_header_change_without_changelog_fails(self) -> None:
        base = self.head_sha()
        self.write("src/foo.h", "#pragma once\n")
        self.commit("feat: change header")
        proc = self.run_gate("--pr-base", base)
        self.assert_fails(
            proc, "--pr-base: src/ changed but CHANGELOG.md not in diff"
        )

    def test_invalid_pr_base_fails(self) -> None:
        proc = self.run_gate("--pr-base", "deadbeefdeadbeefdeadbeefdeadbeefdeadbeef")
        self.assert_fails(proc, "--pr-base: failed to diff")


class TestLiveRepository(unittest.TestCase):
    def test_real_repo_passes(self) -> None:
        proc = subprocess.run(
            [
                sys.executable,
                str(SCRIPT_PATH),
                "--repo-root",
                str(REPO_ROOT),
            ],
            cwd=str(REPO_ROOT),
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("check-docs-sync: OK", proc.stdout)

    def test_real_repo_json_ok(self) -> None:
        proc = subprocess.run(
            [
                sys.executable,
                str(SCRIPT_PATH),
                "--repo-root",
                str(REPO_ROOT),
                "--json",
            ],
            cwd=str(REPO_ROOT),
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        data = json.loads(proc.stdout)
        self.assertTrue(data["ok"])
        self.assertEqual(data["errors"], [])


if __name__ == "__main__":
    unittest.main()
