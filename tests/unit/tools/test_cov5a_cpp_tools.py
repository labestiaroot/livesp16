#!/usr/bin/env python3
"""PR-COV-5A Pass 2 QA: black-box subprocess tests for sixteen-dump and usb-smoke-project.

Exercises valid round-trips, recovery/warning/note/read-only diagnostics, invalid CLI args,
corrupted bundles, non-directory/file-collision targets, and broken-pipe / EPIPE handling
without touching /dev/*, /sys/*, or /proc/*.
"""

from __future__ import annotations

import json
import os
import pathlib
import signal
import struct
import subprocess
import sys
import tempfile
import unittest


def find_tool(bin_dir: pathlib.Path, name: str) -> pathlib.Path:
    for rel in (pathlib.Path("tools") / name, pathlib.Path("tools") / f"{name}.exe"):
        candidate = bin_dir / rel
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return candidate
    for candidate in sorted(bin_dir.rglob(name)):
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return candidate
    raise AssertionError(
        f"Required tool binary '{name}' not found under APP_BINARY_DIR={bin_dir} "
        f"(expected {bin_dir / 'tools' / name})"
    )


def run_tool(exe: pathlib.Path, args: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(exe), *args],
        capture_output=True,
        text=True,
        errors="replace",
        timeout=15,
        check=False,
    )


def crc32c(data: bytes) -> int:
    crc = 0xFFFFFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (0x82F63B78 ^ (crc >> 1)) if (crc & 1) else (crc >> 1)
    return crc ^ 0xFFFFFFFF


def _cbor_read_arg(buf: bytes, pos: int, ai: int) -> tuple[int, int]:
    if ai < 24:
        return ai, pos
    if ai == 24:
        return buf[pos], pos + 1
    if ai == 25:
        return struct.unpack_from(">H", buf, pos)[0], pos + 2
    if ai == 26:
        return struct.unpack_from(">I", buf, pos)[0], pos + 4
    if ai == 27:
        return struct.unpack_from(">Q", buf, pos)[0], pos + 8
    raise ValueError(f"Unsupported CBOR additional info: {ai}")


def cbor_decode(buf: bytes, pos: int = 0) -> tuple[object, int]:
    initial = buf[pos]
    major = initial >> 5
    ai = initial & 0x1F
    pos += 1
    if major == 0:
        return _cbor_read_arg(buf, pos, ai)
    if major == 1:
        val, pos = _cbor_read_arg(buf, pos, ai)
        return -1 - val, pos
    if major == 2:
        length, pos = _cbor_read_arg(buf, pos, ai)
        return buf[pos : pos + length], pos + length
    if major == 3:
        length, pos = _cbor_read_arg(buf, pos, ai)
        return buf[pos : pos + length].decode("utf-8"), pos + length
    if major == 4:
        count, pos = _cbor_read_arg(buf, pos, ai)
        items = []
        for _ in range(count):
            item, pos = cbor_decode(buf, pos)
            items.append(item)
        return items, pos
    if major == 5:
        count, pos = _cbor_read_arg(buf, pos, ai)
        mapping: dict[object, object] = {}
        for _ in range(count):
            key, pos = cbor_decode(buf, pos)
            val, pos = cbor_decode(buf, pos)
            mapping[key] = val
        return mapping, pos
    if major == 7:
        if ai == 20:
            return False, pos
        if ai == 21:
            return True, pos
        if ai == 22:
            return None, pos
        if ai == 25:
            return struct.unpack_from(">e", buf, pos)[0], pos + 2
        if ai == 26:
            return struct.unpack_from(">f", buf, pos)[0], pos + 4
        if ai == 27:
            return struct.unpack_from(">d", buf, pos)[0], pos + 8
    raise ValueError(f"Unsupported CBOR item: major={major}, ai={ai}")


def _cbor_head(major: int, val: int) -> bytes:
    prefix = major << 5
    if val < 24:
        return bytes([prefix | val])
    if val <= 0xFF:
        return struct.pack(">BB", prefix | 24, val)
    if val <= 0xFFFF:
        return struct.pack(">BH", prefix | 25, val)
    if val <= 0xFFFFFFFF:
        return struct.pack(">BI", prefix | 26, val)
    return struct.pack(">BQ", prefix | 27, val)


def cbor_encode(obj: object) -> bytes:
    if isinstance(obj, bool):
        return bytes([0xF5 if obj else 0xF4])
    if obj is None:
        return bytes([0xF6])
    if isinstance(obj, int):
        if obj >= 0:
            return _cbor_head(0, obj)
        return _cbor_head(1, -1 - obj)
    if isinstance(obj, float):
        return struct.pack(">Bd", 0xFB, obj)
    if isinstance(obj, bytes):
        return _cbor_head(2, len(obj)) + obj
    if isinstance(obj, str):
        raw = obj.encode("utf-8")
        return _cbor_head(3, len(raw)) + raw
    if isinstance(obj, list):
        return _cbor_head(4, len(obj)) + b"".join(cbor_encode(x) for x in obj)
    if isinstance(obj, dict):
        return _cbor_head(5, len(obj)) + b"".join(
            cbor_encode(k) + cbor_encode(v) for k, v in obj.items()
        )
    raise TypeError(f"Unsupported CBOR encode type: {type(obj).__name__}")


def assert_no_crash(case: unittest.TestCase, rc: int) -> None:
    for sig_name in ("SIGABRT", "SIGSEGV", "SIGBUS", "SIGFPE"):
        sig = getattr(signal, sig_name, None)
        if sig is not None:
            case.assertNotEqual(rc, -sig, f"Process terminated by {sig_name}")


class Cov5aCppToolsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        raw_bin = os.environ.get("APP_BINARY_DIR", "")
        if not raw_bin:
            raise AssertionError("APP_BINARY_DIR must be set (standalone runs exit 77 via __main__)")
        cls.bin_dir = pathlib.Path(raw_bin).resolve()
        cls.sixteen_dump = find_tool(cls.bin_dir, "sixteen-dump")
        cls.usb_smoke = find_tool(cls.bin_dir, "usb-smoke-project")

        cls._tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls._tmp.cleanup)
        cls.root = pathlib.Path(cls._tmp.name)

        cls.valid_data = cls.root / "valid-data"
        res = run_tool(cls.usb_smoke, [str(cls.valid_data)])
        if res.returncode != 0:
            raise AssertionError(
                f"usb-smoke-project failed on valid temp dir (rc={res.returncode}): {res.stderr}"
            )
        cls.valid_bundle = cls.valid_data / "System" / "resume.sixteen"

    def test_usb_smoke_creates_expected_livesp16_structure(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            data_dir = pathlib.Path(tmp) / "nested" / "data dir"
            res = run_tool(self.usb_smoke, [str(data_dir)])
            self.assertEqual(res.returncode, 0, f"stderr: {res.stderr}")

            system_dir = data_dir / "System"
            resume_cbor = system_dir / "resume.cbor"
            bundle_dir = system_dir / "resume.sixteen"
            self.assertTrue(system_dir.is_dir())
            self.assertTrue(resume_cbor.is_file())
            self.assertTrue(bundle_dir.is_dir())
            self.assertTrue((bundle_dir / "manifest.cbor").is_file())

            raw = resume_cbor.read_bytes()
            self.assertIn(b"/root/data/livesp16/Projects/USB smoke.sixteen", raw)

            dumped = run_tool(self.sixteen_dump, [str(bundle_dir)])
            self.assertEqual(dumped.returncode, 0, f"stderr: {dumped.stderr}")
            parsed = json.loads(dumped.stdout)
            self.assertIsInstance(parsed, dict)
            self.assertIn("pad-1.wav", dumped.stdout)
            self.assertIn("pad-16.wav", dumped.stdout)

    def test_usb_smoke_cli_and_filesystem_error_paths(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = pathlib.Path(tmp)

            # argc < 2, argc > 2, empty argv[1]
            for argv in ([], [str(base / "a"), str(base / "b")], [""]):
                with self.subTest(argv=argv):
                    res = run_tool(self.usb_smoke, argv)
                    assert_no_crash(self, res.returncode)
                    self.assertEqual(res.returncode, 2, f"stderr: {res.stderr}")
                    self.assertIn("usage: usb-smoke-project", res.stderr)

            # Target path is an existing regular file (fails deterministically even as UID 0).
            blocker_file = base / "not-a-dir"
            blocker_file.write_bytes(b"blocker")
            res_file = run_tool(self.usb_smoke, [str(blocker_file)])
            assert_no_crash(self, res_file.returncode)
            self.assertEqual(res_file.returncode, 1)
            self.assertTrue(res_file.stderr.strip())

            # <data>/System exists as a regular file (create_directories fails even as UID 0).
            bad_sys = base / "bad-sys"
            bad_sys.mkdir()
            (bad_sys / "System").write_bytes(b"blocker")
            res_sys = run_tool(self.usb_smoke, [str(bad_sys)])
            assert_no_crash(self, res_sys.returncode)
            self.assertEqual(res_sys.returncode, 1)
            self.assertTrue(res_sys.stderr.strip())

            # <data>/System/resume.cbor is a directory (atomic rename fails even as UID 0 -> markLoaded error).
            bad_resume = base / "bad-resume"
            (bad_resume / "System" / "resume.cbor").mkdir(parents=True)
            res_resume = run_tool(self.usb_smoke, [str(bad_resume)])
            assert_no_crash(self, res_resume.returncode)
            self.assertEqual(res_resume.returncode, 1)
            self.assertTrue(res_resume.stderr.strip())

            # Non-root read-only parent check (skipped cleanly when running as root UID 0).
            if hasattr(os, "geteuid") and os.geteuid() != 0:
                ro_parent = base / "ro-parent"
                ro_parent.mkdir()
                ro_parent.chmod(0o555)
                try:
                    res_ro = run_tool(self.usb_smoke, [str(ro_parent / "data")])
                    assert_no_crash(self, res_ro.returncode)
                    self.assertEqual(res_ro.returncode, 1)
                    self.assertTrue(res_ro.stderr.strip())
                finally:
                    ro_parent.chmod(0o755)

    def test_sixteen_dump_valid_sparse_and_full_outputs(self) -> None:
        sparse = run_tool(self.sixteen_dump, [str(self.valid_bundle)])
        self.assertEqual(sparse.returncode, 0, f"stderr: {sparse.stderr}")
        self.assertIsInstance(json.loads(sparse.stdout), dict)
        self.assertIn("pad-1.wav", sparse.stdout)
        self.assertIn("pad-16.wav", sparse.stdout)

        full_after = run_tool(self.sixteen_dump, [str(self.valid_bundle), "--full"])
        self.assertEqual(full_after.returncode, 0, f"stderr: {full_after.stderr}")
        self.assertIsInstance(json.loads(full_after.stdout), dict)
        self.assertGreater(len(full_after.stdout), len(sparse.stdout))

        full_before = run_tool(self.sixteen_dump, ["--full", str(self.valid_bundle)])
        self.assertEqual(full_before.returncode, 0, f"stderr: {full_before.stderr}")
        self.assertEqual(full_before.stdout, full_after.stdout)

    def test_sixteen_dump_reports_recovery_warning_unknown_and_readonly(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            bundle = pathlib.Path(tmp) / "diag.sixteen"
            bundle.mkdir()
            for child in self.valid_bundle.iterdir():
                (bundle / child.name).write_bytes(child.read_bytes())

            # Inject an unknown tag (999) into project.cbor and update manifest schema -> 99, drop scene-16.cbor.
            proj_raw = (bundle / "project.cbor").read_bytes()
            proj_obj, end_pos = cbor_decode(proj_raw)
            self.assertEqual(end_pos, len(proj_raw))
            assert isinstance(proj_obj, dict)
            proj_obj[999] = 42
            new_proj = cbor_encode(proj_obj)
            (bundle / "project.cbor").write_bytes(new_proj)

            man_raw = (bundle / "manifest.cbor").read_bytes()
            man_obj, man_end = cbor_decode(man_raw)
            self.assertEqual(man_end, len(man_raw))
            assert isinstance(man_obj, dict)
            man_obj[2] = 99
            chunks = man_obj[4]
            assert isinstance(chunks, list)
            updated_chunks = []
            for entry in chunks:
                assert isinstance(entry, dict)
                if entry.get(1) == "scene-16.cbor":
                    continue
                if entry.get(1) == "project.cbor":
                    entry[3] = len(new_proj)
                    entry[4] = crc32c(new_proj)
                updated_chunks.append(entry)
            man_obj[4] = updated_chunks
            (bundle / "manifest.cbor").write_bytes(cbor_encode(man_obj))

            # Add an orphaned AtomicWriter staging folder to trigger recovery output on stderr.
            staging = pathlib.Path(tmp) / "diag.sixteen.tmp-1234-deadbeef"
            staging.mkdir()
            (staging / "partial").write_bytes(b"incomplete")

            res = run_tool(self.sixteen_dump, [str(bundle)])
            self.assertEqual(res.returncode, 0, f"stderr: {res.stderr}")
            self.assertIsInstance(json.loads(res.stdout), dict)
            self.assertIn("recovery:", res.stderr)
            self.assertIn("warning:", res.stderr)
            self.assertIn("note:", res.stderr)
            self.assertIn("read-only:", res.stderr)
            self.assertFalse(staging.exists())

    def test_sixteen_dump_adversarial_cli_and_corrupt_inputs(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = pathlib.Path(tmp)

            for argv in (
                [],
                ["--full"],
                ["--unknown"],
                ["-"],
                [str(self.valid_bundle), "--unknown"],
                [str(self.valid_bundle), str(self.valid_bundle)],
            ):
                with self.subTest(argv=argv):
                    res = run_tool(self.sixteen_dump, argv)
                    assert_no_crash(self, res.returncode)
                    self.assertEqual(res.returncode, 2, f"stderr: {res.stderr}")
                    self.assertIn("usage: sixteen-dump", res.stderr)

            # Empty path argument and nonexistent path fail with exit 1.
            for path_arg in ("", str(base / "does-not-exist.sixteen")):
                with self.subTest(path_arg=path_arg):
                    res = run_tool(self.sixteen_dump, [path_arg])
                    assert_no_crash(self, res.returncode)
                    self.assertEqual(res.returncode, 1)
                    self.assertIn("sixteen-dump:", res.stderr)

            # Garbage regular file, truncated manifest, wrong-format manifest.
            garbage_file = base / "garbage.sixteen"
            garbage_file.write_bytes(b"\xff\x00not-a-bundle")
            trunc_dir = base / "trunc.sixteen"
            trunc_dir.mkdir()
            (trunc_dir / "manifest.cbor").write_bytes(b"\xa4\x01\x63ab")
            wrong_dir = base / "wrong.sixteen"
            wrong_dir.mkdir()
            (wrong_dir / "manifest.cbor").write_bytes(cbor_encode({1: "other-format", 2: 1}))

            for bad_path in (garbage_file, trunc_dir, wrong_dir):
                with self.subTest(bad_path=bad_path.name):
                    res = run_tool(self.sixteen_dump, [str(bad_path)])
                    assert_no_crash(self, res.returncode)
                    self.assertEqual(res.returncode, 1)
                    self.assertIn("sixteen-dump:", res.stderr)

    def test_sixteen_dump_broken_pipe_epipe_and_sigpipe(self) -> None:
        if not hasattr(signal, "SIGPIPE"):
            self.skipTest("SIGPIPE not available on this platform")

        # 1. SIGPIPE ignored -> fputs/fflush returns EPIPE and main() exits 1 with write error.
        r_fd, w_fd = os.pipe()
        os.close(r_fd)
        try:
            proc = subprocess.Popen(
                [str(self.sixteen_dump), "--full", str(self.valid_bundle)],
                stdout=w_fd,
                stderr=subprocess.PIPE,
                preexec_fn=lambda: signal.signal(signal.SIGPIPE, signal.SIG_IGN),
            )
        finally:
            os.close(w_fd)
        _, stderr_bytes = proc.communicate(timeout=15)
        stderr_text = stderr_bytes.decode("utf-8", errors="replace")
        assert_no_crash(self, proc.returncode)
        self.assertEqual(proc.returncode, 1, f"Expected exit 1 on EPIPE, got {proc.returncode}: {stderr_text}")
        self.assertIn("sixteen-dump: write error", stderr_text)

        # 2. Default SIGPIPE disposition with early stdout close -> non-zero exit, never SIGABRT/SIGSEGV.
        proc2 = subprocess.Popen(
            [str(self.sixteen_dump), "--full", str(self.valid_bundle)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        assert proc2.stdout is not None
        proc2.stdout.close()
        proc2.communicate(timeout=15)
        assert_no_crash(self, proc2.returncode)
        self.assertNotEqual(proc2.returncode, 0, "Expected non-zero exit on closed stdout")


if __name__ == "__main__":
    if not os.environ.get("APP_BINARY_DIR"):
        sys.exit(77)
    unittest.main()
