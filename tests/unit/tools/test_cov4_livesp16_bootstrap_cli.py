#!/usr/bin/env python3
"""PR-COV-4 Pass 2 QA: black-box CLI tests for the livesp16 binary bootstrap paths.

Exercises argument parsing, --help/-h, --list_audio/--list_midi, offline and WAV file
audio rendering, offscreen PPM screenshot + dev console + debug log file, --config
loading/missing/env-override (LIVESP16_DEV_MODE=0), and --clap-probe error handling.
"""

from __future__ import annotations

import os
import pathlib
import re
import signal
import struct
import subprocess
import sys
import tempfile
import unittest


def find_livesp16(bin_dir: pathlib.Path) -> pathlib.Path:
    for rel in (pathlib.Path("src") / "app" / "livesp16", pathlib.Path("src") / "app" / "livesp16.exe"):
        candidate = bin_dir / rel
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return candidate
    raise AssertionError(
        f"Required binary 'livesp16' not found under APP_BINARY_DIR={bin_dir} "
        f"(expected {bin_dir / 'src' / 'app' / 'livesp16'})"
    )


def find_resources_dir() -> pathlib.Path:
    src_env = os.environ.get("APP_SOURCE_DIR", "")
    if src_env:
        candidate = pathlib.Path(src_env).resolve() / "resources"
        if candidate.is_dir():
            return candidate
    return pathlib.Path(__file__).resolve().parents[3] / "resources"


def assert_no_crash(case: unittest.TestCase, rc: int) -> None:
    for sig_name in ("SIGABRT", "SIGSEGV", "SIGBUS", "SIGFPE", "SIGILL"):
        sig = getattr(signal, sig_name, None)
        if sig is not None:
            case.assertNotEqual(rc, -sig, f"Process terminated by {sig_name}")


def parse_wav_chunks(data: bytes) -> dict[str, bytes]:
    if len(data) < 12 or data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise AssertionError(f"Invalid RIFF/WAVE header (len={len(data)}, head={data[:12]!r})")
    chunks: dict[str, bytes] = {}
    pos = 12
    while pos + 8 <= len(data):
        cid = data[pos : pos + 4].decode("ascii", errors="replace")
        csize = struct.unpack_from("<I", data, pos + 4)[0]
        pos += 8
        chunks[cid] = data[pos : pos + csize]
        pos += csize + (csize & 1)
    return chunks


class Livesp16BootstrapCliTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        raw_bin = os.environ.get("APP_BINARY_DIR", "")
        if not raw_bin:
            raise AssertionError("APP_BINARY_DIR must be set (standalone runs exit 77 via __main__)")
        cls.bin_dir = pathlib.Path(raw_bin).resolve()
        cls.exe = find_livesp16(cls.bin_dir)
        cls.resources_dir = find_resources_dir()

    def run_app(
        self,
        args: list[str],
        *,
        stdin_text: str | None = None,
        extra_env: dict[str, str] | None = None,
        timeout: int = 25,
    ) -> subprocess.CompletedProcess[str]:
        env = os.environ.copy()
        env.pop("BOOTMENU_APP_ID", None)
        env.pop("BOOTMENU_STICK", None)
        env.pop("LIVESP16_DEV_MODE", None)
        env.pop("LIVESP16_CONSOLE", None)
        if extra_env:
            env.update(extra_env)
        return subprocess.run(
            [str(self.exe), *args],
            input=stdin_text,
            capture_output=True,
            text=True,
            errors="replace",
            env=env,
            shell=False,
            timeout=timeout,
            check=False,
        )

    def test_help_and_invalid_arguments(self) -> None:
        # Bootstrap.cpp prints usage() to stdout and exits 0 for --help / -h.
        for flag in ("--help", "-h"):
            with self.subTest(flag=flag):
                res = self.run_app([flag])
                assert_no_crash(self, res.returncode)
                self.assertEqual(res.returncode, 0, f"stderr: {res.stderr}")
                self.assertIn("usage: livesp16", res.stdout)

        # Main.cpp rejects malformed positional / empty-key args with exit 2 and usage on stderr.
        for bad in ("not_a_flag", "=value", ""):
            with self.subTest(arg=bad):
                res = self.run_app([bad])
                assert_no_crash(self, res.returncode)
                self.assertEqual(res.returncode, 2, f"stderr: {res.stderr}")
                self.assertIn("Bad argument", res.stderr)
                self.assertIn("usage: livesp16", res.stderr)

    def test_list_audio_and_list_midi(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            data_dir = pathlib.Path(tmp) / "data"
            res_audio = self.run_app([f"--data_root={data_dir}", "--log_file=0", "--list_audio=1"])
            assert_no_crash(self, res_audio.returncode)
            self.assertEqual(res_audio.returncode, 0, f"stderr: {res_audio.stderr}")
            self.assertIn("null", res_audio.stdout)
            self.assertIn("offline", res_audio.stdout)
            self.assertIn("file", res_audio.stdout)

            res_midi = self.run_app([f"--data_root={data_dir}", "--log_file=0", "--list_midi=1"])
            assert_no_crash(self, res_midi.returncode)
            self.assertEqual(res_midi.returncode, 0, f"stderr: {res_midi.stderr}")

    def test_offline_smoke_run(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            data_dir = pathlib.Path(tmp) / "data"
            res = self.run_app(
                [
                    "--run_seconds=0.1",
                    "--audio_device=offline",
                    f"--data_root={data_dir}",
                    "--log_file=0",
                    "--resume=0",
                    "--autosave=0",
                ]
            )
            assert_no_crash(self, res.returncode)
            self.assertEqual(res.returncode, 0, f"stderr: {res.stderr}")

    def test_file_audio_device_writes_valid_wav(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = pathlib.Path(tmp)
            data_dir = base / "data"
            out_wav = base / "out.wav"
            res = self.run_app(
                [
                    "--run_seconds=0.1",
                    f"--audio_device=file:{out_wav}",
                    "--test_tone=440",
                    f"--data_root={data_dir}",
                    "--gui=0",
                    "--midi=0",
                    "--plugins=0",
                    "--document=0",
                    "--log_file=0",
                ]
            )
            assert_no_crash(self, res.returncode)
            self.assertEqual(res.returncode, 0, f"stderr: {res.stderr}")
            self.assertTrue(out_wav.is_file(), "Expected WAV output file to be created")
            raw = out_wav.read_bytes()
            self.assertGreater(len(raw), 44, f"Expected WAV larger than 44-byte header, got {len(raw)} bytes")
            chunks = parse_wav_chunks(raw)
            self.assertIn("fmt ", chunks)
            self.assertIn("data", chunks)
            self.assertGreater(len(chunks["data"]), 0, "Expected non-empty WAV data payload")

    def test_screenshot_console_and_debug_log(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = pathlib.Path(tmp)
            data_dir = base / "data"
            shot_ppm = base / "frame.ppm"
            log_file = base / "app.log"
            args = [
                "--run_seconds=0.1",
                "--audio_device=null",
                "--display=offscreen",
                f"--data_root={data_dir}",
                f"--screenshot={shot_ppm}",
                "--dev_mode=1",
                "--console=1",
                f"--log_file={log_file}",
                "--log_level=debug",
            ]
            if (self.resources_dir / "atlas").is_dir():
                args.append(f"--resources={self.resources_dir}")

            res = self.run_app(args, stdin_text="help\nquit\n")
            assert_no_crash(self, res.returncode)
            self.assertEqual(res.returncode, 0, f"stderr: {res.stderr}")

            if "no window:" in res.stderr:
                self.assertIn("WARN gui: screenshot", res.stderr)
            else:
                self.assertTrue(shot_ppm.is_file(), f"Expected screenshot at {shot_ppm}; stderr: {res.stderr}")
                ppm = shot_ppm.read_bytes()
                match = re.match(rb"P6\s+(\d+)\s+(\d+)\s+(\d+)\s", ppm)
                self.assertIsNotNone(match, f"Unexpected PPM header: {ppm[:32]!r}")
                assert match is not None
                width = int(match.group(1))
                height = int(match.group(2))
                maxval = int(match.group(3))
                self.assertEqual((width, height, maxval), (800, 480, 255))
                self.assertEqual(len(ppm) - match.end(), 800 * 480 * 3, "Unexpected PPM pixel payload length")

            self.assertTrue(log_file.is_file(), "Expected debug log file to be created")
            log_text = log_file.read_text(encoding="utf-8", errors="replace")
            self.assertGreater(len(log_text.strip()), 0, "Expected non-empty debug log file")
            self.assertIn("livesp16", log_text)

    def test_config_valid_missing_and_env_dev_mode_override(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = pathlib.Path(tmp)
            data_dir = base / "data"
            cfg_log = base / "cfg.log"
            valid_cfg = base / "test.conf"
            valid_cfg.write_text(
                "\n".join(
                    [
                        "# Valid test configuration",
                        "run_seconds=0.05",
                        "audio_device=offline",
                        f"data_root={data_dir}",
                        "gui=0",
                        "midi=0",
                        "plugins=0",
                        "document=0",
                        "theme=light",
                        f"log_file={cfg_log}",
                        "log_level=debug",
                    ]
                )
                + "\n",
                encoding="utf-8",
            )

            res_ok = self.run_app([f"--config={valid_cfg}"])
            assert_no_crash(self, res_ok.returncode)
            self.assertEqual(res_ok.returncode, 0, f"stderr: {res_ok.stderr}")
            self.assertTrue(cfg_log.is_file())
            self.assertGreater(cfg_log.stat().st_size, 0)

            missing_cfg = base / "does-not-exist.conf"
            res_missing = self.run_app([f"--config={missing_cfg}"])
            assert_no_crash(self, res_missing.returncode)
            self.assertEqual(res_missing.returncode, 2, f"stderr: {res_missing.stderr}")
            self.assertIn(str(missing_cfg), res_missing.stderr)

            lock_cfg = base / "lock.conf"
            lock_cfg.write_text(
                "\n".join(
                    [
                        "run_seconds=0.1",
                        "audio_device=null",
                        f"data_root={data_dir}",
                        "gui=0",
                        "midi=0",
                        "plugins=0",
                        "document=0",
                        "log_file=0",
                        "dev_mode=1",
                        "console=1",
                    ]
                )
                + "\n",
                encoding="utf-8",
            )
            res_locked = self.run_app(
                [f"--config={lock_cfg}"],
                stdin_text="help\nquit\n",
                extra_env={"LIVESP16_DEV_MODE": "0"},
            )
            assert_no_crash(self, res_locked.returncode)
            self.assertEqual(res_locked.returncode, 0, f"stderr: {res_locked.stderr}")
            self.assertNotIn("list the commands", res_locked.stdout)
            self.assertNotIn("bye", res_locked.stdout)

    def test_clap_probe_error_paths(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = pathlib.Path(tmp)

            for argv in (["--clap-probe"], ["--clap-probe", "only-one"], ["--clap-probe", "a", "b", "c"]):
                with self.subTest(argv=argv):
                    res = self.run_app(argv)
                    assert_no_crash(self, res.returncode)
                    self.assertEqual(res.returncode, 2, f"stderr: {res.stderr}")

            missing_clap = base / "missing.clap"
            result_txt = base / "probe-result.txt"
            res_missing = self.run_app(["--clap-probe", str(missing_clap), str(result_txt)])
            assert_no_crash(self, res_missing.returncode)
            self.assertEqual(res_missing.returncode, 0, f"stderr: {res_missing.stderr}")
            self.assertTrue(result_txt.is_file())
            report = result_txt.read_text(encoding="utf-8", errors="replace")
            self.assertTrue(report.startswith("sp16-clap-probe\t1\n"), f"Unexpected probe header: {report!r}")
            self.assertIn("error\t", report)
            self.assertTrue(report.endswith("end\n"), f"Unexpected probe trailer: {report!r}")

            parent_file = base / "not-a-dir"
            parent_file.write_text("x", encoding="utf-8")
            unwritable = parent_file / "out.txt"
            res_bad_out = self.run_app(["--clap-probe", str(missing_clap), str(unwritable)])
            assert_no_crash(self, res_bad_out.returncode)
            self.assertEqual(res_bad_out.returncode, 3, f"stderr: {res_bad_out.stderr}")


if __name__ == "__main__":
    if not os.environ.get("APP_BINARY_DIR"):
        sys.exit(77)
    unittest.main()
