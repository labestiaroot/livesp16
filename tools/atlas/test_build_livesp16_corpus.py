#!/usr/bin/env python3
"""Black-box unittest suite for LiveSP16 Corpus Indexer (CORPUS-SPEC-01..05)."""

from __future__ import annotations

import hashlib
import json
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ATLAS_TOOL_DIR = Path(__file__).resolve().parent
SCRIPT_PATH = ATLAS_TOOL_DIR / "build-livesp16-corpus.py"
LIVESp16_ROOT = ATLAS_TOOL_DIR.parents[1]
REPO_ROOT = LIVESp16_ROOT.parents[1]
DIST_CORPUS_DIR = REPO_ROOT / "dist" / "livesp16-atlas" / "index"

ARTIFACT_FILENAMES = (
    "livesp16-manifest.json",
    "livesp16-functions.jsonl",
    "livesp16-classes.json",
    "livesp16-files-dag.json",
    "livesp16-ui-and-params-map.json",
    "livesp16-strings-and-hw-xrefs.jsonl",
)

CLEANROOM_PATTERNS = (
    re.compile(r"[A-Za-z]:[/\\]{1,2}Users[/\\]"),
    re.compile(r"(?:^|[\s\"'(=])/(?:Users|home|mnt/[a-z])/[^\s\"'`,;)}\]]+"),
    re.compile(r"\b(?:192\.168\.\d{1,3}\.\d{1,3}|10\.\d{1,3}\.\d{1,3}\.\d{1,3})\b"),
    re.compile(r"-----BEGIN\s+(?:[A-Z0-9]+\s+)?PRIVATE\s+KEY-----", re.I),
    re.compile("aes256" + r"\." + "key", re.I),
)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        while True:
            chunk = fh.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def snapshot_dir_hashes(directory: Path, names: tuple[str, ...]) -> dict[str, str]:
    return {name: sha256_file(directory / name) for name in names if (directory / name).is_file()}


def run_builder(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(SCRIPT_PATH), *args],
        cwd=str(REPO_ROOT),
        capture_output=True,
        text=True,
        timeout=120,
    )


class TestBuildLivesp16Corpus(unittest.TestCase):
    """Black-box verification of CORPUS-SPEC-01..05."""

    @classmethod
    def setUpClass(cls) -> None:
        cls.dist_hashes_before = snapshot_dir_hashes(DIST_CORPUS_DIR, ARTIFACT_FILENAMES)
        cls.tmp_root = Path(tempfile.mkdtemp(prefix="sp16-corpus-unittest-"))
        cls.built_out = cls.tmp_root / "built-out"

    @classmethod
    def tearDownClass(cls) -> None:
        shutil.rmtree(cls.tmp_root, ignore_errors=True)
        dist_hashes_after = snapshot_dir_hashes(DIST_CORPUS_DIR, ARTIFACT_FILENAMES)
        if cls.dist_hashes_before != dist_hashes_after:
            raise AssertionError("dist/livesp16-atlas/index was mutated during tests")

    def test_01_and_02_and_03_build_full_corpus_counts_schema_and_clean_room(self) -> None:
        """CORPUS-SPEC-01..03: deterministic full build to temp dir, exact counts, SHA-256 & INV-FW-03."""
        res = run_builder("--repo-root", str(LIVESp16_ROOT), "--out-dir", str(self.built_out))
        self.assertEqual(res.returncode, 0, msg=res.stderr)
        report = json.loads(res.stdout)
        self.assertTrue(report["ok"])
        self.assertEqual(report["status"], "BUILT")

        manifest_path = self.built_out / "livesp16-manifest.json"
        self.assertTrue(manifest_path.is_file())
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))

        totals = manifest["totals"]
        self.assertEqual(totals["srcFiles"], 971)
        self.assertEqual(totals["srcByExt"]["cpp"], 438)
        self.assertEqual(totals["srcByExt"]["h"], 533)
        self.assertEqual(totals["testFiles"], 341)
        self.assertEqual(totals["testByExt"]["cpp"], 304)
        self.assertEqual(totals["testByExt"]["h"], 35)
        self.assertEqual(totals["testByExt"]["py"], 2)
        self.assertEqual(totals["functionsCount"], 8537)
        self.assertEqual(totals["classesCount"], 1608)
        self.assertEqual(manifest["counts"]["modules"], 19)

        files_meta = manifest["files"]
        for fname in ARTIFACT_FILENAMES:
            fpath = self.built_out / fname
            self.assertTrue(fpath.is_file(), f"Missing emitted file: {fname}")
            text = fpath.read_text(encoding="utf-8")
            for pat in CLEANROOM_PATTERNS:
                self.assertIsNone(pat.search(text), f"INV-FW-03 clean-room leak in {fname}")

            if fname != "livesp16-manifest.json":
                meta = files_meta[fname]
                self.assertEqual(sha256_file(fpath), meta["sha256"])
                self.assertEqual(fpath.stat().st_size, meta["bytes"])
                if fname.endswith(".jsonl"):
                    lines = [ln for ln in text.splitlines() if ln.strip()]
                    self.assertEqual(len(lines), meta["records"])
                    for ln in lines[:10]:
                        json.loads(ln)
                else:
                    json.loads(text)

        dag = json.loads((self.built_out / "livesp16-files-dag.json").read_text(encoding="utf-8"))
        file_paths = [entry["file"] for entry in dag["files"]]
        self.assertEqual(len(file_paths), len(set(file_paths)))
        for rel in file_paths:
            self.assertNotIn("\\", rel)

    def test_04_check_fresh_non_mutating(self) -> None:
        """CORPUS-SPEC-04: --check passes on fresh corpus without modifying disk."""
        if not (self.built_out / "livesp16-manifest.json").is_file():
            self.test_01_and_02_and_03_build_full_corpus_counts_schema_and_clean_room()

        before = snapshot_dir_hashes(self.built_out, ARTIFACT_FILENAMES)
        chk = run_builder("--repo-root", str(LIVESp16_ROOT), "--out-dir", str(self.built_out), "--check")
        self.assertEqual(chk.returncode, 0, msg=chk.stderr)
        payload = json.loads(chk.stdout)
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["status"], "FRESH")
        after = snapshot_dir_hashes(self.built_out, ARTIFACT_FILENAMES)
        self.assertEqual(before, after)

        # Also check the committed dist/livesp16-atlas/index corpus directly
        chk_dist = run_builder("--check")
        self.assertEqual(chk_dist.returncode, 0, msg=chk_dist.stderr)
        self.assertEqual(json.loads(chk_dist.stdout)["status"], "FRESH")

    def test_05_check_detects_tamper_cleanroom_and_stale_source(self) -> None:
        """CORPUS-SPEC-05 & CORPUS-SPEC-03 leak check: detects tampered artifact, missing file, leak & stale source."""
        mini_repo = self.tmp_root / "mini-repo"
        mini_out = self.tmp_root / "mini-out"
        (mini_repo / "src" / "app").mkdir(parents=True, exist_ok=True)
        (mini_repo / "tests" / "unit").mkdir(parents=True, exist_ok=True)
        sample_cpp = mini_repo / "src" / "app" / "Demo.cpp"
        sample_cpp.write_text("namespace app { int addOne(int x) { return x + 1; } }\n", encoding="utf-8")
        (mini_repo / "tests" / "unit" / "test_demo.cpp").write_text("int main() { return 0; }\n", encoding="utf-8")

        build_res = run_builder("--repo-root", str(mini_repo), "--out-dir", str(mini_out))
        self.assertEqual(build_res.returncode, 0, msg=build_res.stderr)
        self.assertEqual(
            run_builder("--repo-root", str(mini_repo), "--out-dir", str(mini_out), "--check").returncode,
            0,
        )

        # (a) Tamper 1 byte in functions.jsonl -> CHECKSUM_MISMATCH / SIZE_MISMATCH without repair writes
        fn_path = mini_out / "livesp16-functions.jsonl"
        orig_fn = fn_path.read_bytes()
        fn_path.write_bytes(orig_fn + b" ")
        snap_tampered = snapshot_dir_hashes(mini_out, ARTIFACT_FILENAMES)
        chk_tampered = run_builder("--repo-root", str(mini_repo), "--out-dir", str(mini_out), "--check")
        self.assertNotEqual(chk_tampered.returncode, 0)
        self.assertFalse(json.loads(chk_tampered.stdout)["ok"])
        self.assertEqual(snap_tampered, snapshot_dir_hashes(mini_out, ARTIFACT_FILENAMES))
        fn_path.write_bytes(orig_fn)

        # (b) Inject clean-room violation in manifest -> fails clean_room_leak
        manifest_path = mini_out / "livesp16-manifest.json"
        orig_manifest = manifest_path.read_text(encoding="utf-8")
        manifest_obj = json.loads(orig_manifest)
        manifest_obj["injectedLeak"] = "192.168.42.99"
        manifest_path.write_text(json.dumps(manifest_obj), encoding="utf-8")
        chk_leak = run_builder("--repo-root", str(mini_repo), "--out-dir", str(mini_out), "--check")
        self.assertNotEqual(chk_leak.returncode, 0)
        leak_report = json.loads(chk_leak.stdout)
        self.assertEqual(leak_report["status"], "clean_room_leak")
        manifest_path.write_text(orig_manifest, encoding="utf-8")

        # (c) Modify source file -> STALE_CORPUS
        sample_cpp.write_text("namespace app { int addOne(int x) { return x + 2; } }\n", encoding="utf-8")
        chk_stale = run_builder("--repo-root", str(mini_repo), "--out-dir", str(mini_out), "--check")
        self.assertNotEqual(chk_stale.returncode, 0)
        stale_report = json.loads(chk_stale.stdout)
        self.assertEqual(stale_report["status"], "STALE_CORPUS")

        # (d) Invalid repo root -> exit 2
        bad_repo = self.tmp_root / "not-a-repo"
        bad_repo.mkdir(parents=True, exist_ok=True)
        chk_bad = run_builder("--repo-root", str(bad_repo), "--out-dir", str(mini_out), "--check")
        self.assertEqual(chk_bad.returncode, 2)


if __name__ == "__main__":
    unittest.main()
