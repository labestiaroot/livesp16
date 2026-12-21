#!/usr/bin/env python3
"""Forensic unit and CLI tests for scripts/usb-smoke.py."""

import contextlib
import importlib.util
import io
import math
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import types
import unittest
from unittest import mock
import wave

REPO_ROOT = Path(__file__).resolve().parents[2]
SCRIPT_PATH = REPO_ROOT / "scripts" / "usb-smoke.py"


def load_usb_smoke():
    """Load scripts/usb-smoke.py as a module."""
    spec = importlib.util.spec_from_file_location("usb_smoke_mod", SCRIPT_PATH)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def stereo_tone(freq: float, *, rate: int = 44100, frames: int = 4410, amp: float = 0.5, lead_silence: int = 0) -> list[float]:
    """Generate interleaved stereo float samples with optional leading silence."""
    buf: list[float] = [0.0] * (lead_silence * 2)
    for i in range(frames):
        val = amp * math.sin(math.tau * freq * i / rate)
        buf.extend((val, val))
    return buf


class _FakeEmu:
    def __init__(self, *, starting: bool = False, home: str = "/tmp/djs-home", log_seq=None, runner_seq=None, sh_override=None):
        self.manage_bench = True
        self.prelude = ""
        self._starting = starting
        self._home = home
        self._log_seq = list(log_seq or [])
        self._runner_seq = list(runner_seq or [])
        self._sh_override = sh_override
        self.commands: list[str] = []
        self.started = False
        self.stopped = False

    def starting(self) -> bool:
        return self._starting

    def start(self) -> None:
        self.started = True

    def stop(self) -> None:
        self.stopped = True

    def sh(self, script: str):
        self.commands.append(script)
        if self._sh_override is not None:
            return self._sh_override(script)
        if 'printf "%s" "$DJS_HOME"' in script:
            return 0, self._home
        if "bootmenu.log" in script and "[ ! -f" in script:
            if self._log_seq:
                return 0, self._log_seq.pop(0)
            return 0, "doc: resumed /root/data/livesp16/Projects/USB smoke.sixteen"
        if "run.log" in script and "[ ! -f" in script:
            if self._runner_seq:
                return 0, self._runner_seq.pop(0)
            return 0, ""
        if "cat " in script and "run.log" in script:
            return 0, "runner ok"
        if "cat " in script and "bootmenu.log" in script:
            return 0, "bootmenu ok"
        return 0, ""


class _FakeSession:
    def __init__(self, *, port: int, tones: list[float] | None = None, phone_levels: tuple[float, float] = (0.05, 0.4), main_levels: tuple[float, float] = (0.5, 0.5)):
        self.port = port
        self.tones = tones
        self.phone_levels = phone_levels
        self.main_levels = main_levels
        self.out_calls: list[int] = []
        self.sent: list[str] = []
        self.pumps: list[float] = []
        self.pads_pressed: list[tuple[int, float]] = []
        self.closed = False
        self._hp_idx = 0

    def out(self, idx: int) -> None:
        self.out_calls.append(idx)

    def send(self, cmd: str) -> None:
        self.sent.append(cmd)

    def pump(self, secs: float) -> None:
        self.pumps.append(secs)

    def pad(self, idx: int, hold: float = 0.08) -> None:
        self.pads_pressed.append((idx, hold))

    def record(self, _secs: float, action):
        action()
        last_pad = self.pads_pressed[-1][0]
        hz = self.tones[last_pad] if self.tones else (300 + 100 * last_pad)
        return stereo_tone(hz, frames=4410, lead_silence=100)

    def record_both(self, _secs: float, action):
        action()
        m = self.main_levels[self._hp_idx]
        p = self.phone_levels[self._hp_idx]
        self._hp_idx += 1
        return [m, -m], [p, -p]

    def close(self) -> None:
        self.closed = True


class TestUsbSmokeUnit(unittest.TestCase):
    """Direct function-level tests for scripts/usb-smoke.py."""

    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = load_usb_smoke()

    def test_make_samples_creates_16_valid_wavs(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            data = Path(tmp) / "data"
            self.mod.make_samples(data)
            for pad, expected_hz in enumerate(self.mod.FREQUENCIES, 1):
                wav_path = data / "Samples" / f"pad-{pad}.wav"
                self.assertTrue(wav_path.is_file())
                with wave.open(str(wav_path), "rb") as wav:
                    self.assertEqual(wav.getnchannels(), 1)
                    self.assertEqual(wav.getsampwidth(), 2)
                    self.assertEqual(wav.getframerate(), self.mod.RATE)
                    n = wav.getnframes()
                    self.assertEqual(n, self.mod.RATE // 5)
                    raw = struct.unpack(f"<{n}h", wav.readframes(n))
                stereo = []
                for sample in raw:
                    norm = sample / 32768.0
                    stereo.extend((norm, norm))
                self.assertEqual(self.mod.identify(stereo, 0), expected_hz)

    def test_identify_valid_silent_and_unexpected_tones(self) -> None:
        self.assertEqual(self.mod.identify(stereo_tone(300, lead_silence=200), 0), 300)
        self.assertEqual(self.mod.identify(stereo_tone(1800, lead_silence=50), 1), 1800)

        with self.assertRaisesRegex(RuntimeError, "No audible sample on MAIN"):
            self.mod.identify([0.0] * 1000, 0)

        with self.assertRaisesRegex(RuntimeError, "No audible sample on MAIN"):
            self.mod.identify(stereo_tone(400, frames=500), 0)

        with self.assertRaisesRegex(RuntimeError, "Unexpected tone on MAIN"):
            self.mod.identify(stereo_tone(350, frames=4410), 0)

    def test_check_headphone_level_pass_and_failures(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            saved: list[str] = []

            def save_wav(path: str, _samples) -> None:
                saved.append(Path(path).name)

            good = _FakeSession(port=7301, main_levels=(0.5, 0.52), phone_levels=(0.05, 0.35))
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                self.mod.check_headphone_level(good, save_wav, out)
            self.assertEqual(saved, ["phones-256.wav", "phones-1023.wav"])
            self.assertEqual(good.sent, ["word 0x5c 256", "word 0x5c 1023"])
            self.assertIn("Headphone knob adjusts PHONES", buf.getvalue())

            silent_main = _FakeSession(port=7301, main_levels=(0.001, 0.001), phone_levels=(0.1, 0.5))
            with self.assertRaisesRegex(RuntimeError, "Missing MAIN or PHONES signal"):
                self.mod.check_headphone_level(silent_main, save_wav, out)

            main_drift = _FakeSession(port=7301, main_levels=(0.5, 0.8), phone_levels=(0.05, 0.4))
            with self.assertRaisesRegex(RuntimeError, "did not change PHONES independently"):
                self.mod.check_headphone_level(main_drift, save_wav, out)

            phones_flat = _FakeSession(port=7301, main_levels=(0.5, 0.5), phone_levels=(0.1, 0.2))
            with self.assertRaisesRegex(RuntimeError, "did not change PHONES independently"):
                self.mod.check_headphone_level(phones_flat, save_wav, out)

    def test_command_success_and_error_messages(self) -> None:
        emu_ok = _FakeEmu(sh_override=lambda _s: (0, "ok-out"))
        self.assertEqual(self.mod.command(emu_ok, "echo hi"), "ok-out")

        emu_msg = _FakeEmu(sh_override=lambda _s: (2, " boom \n"))
        with self.assertRaisesRegex(RuntimeError, "^boom$"):
            self.mod.command(emu_msg, "bad")

        emu_empty = _FakeEmu(sh_override=lambda _s: (7, "  "))
        with self.assertRaisesRegex(RuntimeError, "Emulator command exited with status 7"):
            self.mod.command(emu_empty, "bad")

    def test_wait_for_project_resume_errors_and_timeout(self) -> None:
        emu_resumed = _FakeEmu(log_seq=["booting...", "doc: resumed /root/data/livesp16/Projects/USB smoke.sixteen"])
        with mock.patch.object(self.mod.time, "sleep") as sleep_mock:
            self.mod.wait_for_project(emu_resumed, "/u/bootmenu.log", "/r/run.log")
        self.assertEqual(sleep_mock.call_count, 1)
        self.assertIn("[ ! -f /u/bootmenu.log ] || cat /u/bootmenu.log", emu_resumed.commands[0])
        self.assertIn("[ ! -f /r/run.log ] || cat /r/run.log", emu_resumed.commands[1])

        emu_redir = _FakeEmu(log_seq=[""], runner_seq=["could not redirect /root/data"])
        with self.assertRaisesRegex(RuntimeError, "could not redirect data"):
            self.mod.wait_for_project(emu_redir, "/u/bootmenu.log", "/r/run.log")

        emu_exit_log = _FakeEmu(log_seq=["runner: livesp16 exited"], runner_seq=[""])
        with self.assertRaisesRegex(RuntimeError, "livesp16 exited before resuming"):
            self.mod.wait_for_project(emu_exit_log, "/u/bootmenu.log", "/r/run.log")

        emu_exit_run = _FakeEmu(log_seq=[""], runner_seq=["runner: livesp16 exited"])
        with self.assertRaisesRegex(RuntimeError, "livesp16 exited before resuming"):
            self.mod.wait_for_project(emu_exit_run, "/u/bootmenu.log", "/r/run.log")

        emu_timeout = _FakeEmu(log_seq=[""], runner_seq=[""])
        with mock.patch.object(self.mod.time, "monotonic", side_effect=[0.0, 91.0]):
            with self.assertRaisesRegex(RuntimeError, "Timed out waiting for livesp16"):
                self.mod.wait_for_project(emu_timeout, "/u/bootmenu.log", "/r/run.log")

    def _make_args(self, root: Path, *, unit: str = "sp16", slot: int = 78) -> types.SimpleNamespace:
        out = root / "out"
        out.mkdir(exist_ok=True)
        return types.SimpleNamespace(
            emulator=root / "emu",
            bootmenu=root / "autoexec.bin",
            binary=root / "livesp16",
            fixture=root / "fixture",
            unit=unit,
            slot=slot,
            out=out,
        )

    def test_run_sp16_and_djs1000_happy_paths_and_lambda_capture(self) -> None:
        for unit in ("sp16", "djs1000"):
            with self.subTest(unit=unit), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                args = self._make_args(root, unit=unit, slot=78)
                data = root / "data"
                data.mkdir()
                emu = _FakeEmu(home=str(root / "home"))
                sessions: list[_FakeSession] = []
                saved_wavs: list[str] = []

                def make_session(port: int) -> _FakeSession:
                    s = _FakeSession(port=port)
                    sessions.append(s)
                    return s

                start_mod = types.SimpleNamespace(Emulator=lambda *_a, **_kw: emu)
                buf = io.StringIO()
                with (
                    mock.patch.object(self.mod.socket, "create_connection", side_effect=OSError("refused")),
                    mock.patch.dict(self.mod.os.environ, {}, clear=False),
                    contextlib.redirect_stdout(buf),
                ):
                    self.mod.run(args, start_mod, make_session, lambda p, _s: saved_wavs.append(Path(p).name), data)

                self.assertTrue(emu.started and emu.stopped)
                self.assertIn("default=livesp16", "\n".join(emu.commands))
                self.assertIn("/livesp16-data/livesp16", "\n".join(emu.commands))
                self.assertTrue(sessions[0].closed)
                self.assertEqual([idx for idx, _ in sessions[0].pads_pressed[:16]], list(range(16)))
                if unit == "sp16":
                    self.assertEqual(sessions[0].out_calls, [0])
                    self.assertEqual(len(saved_wavs), 16)
                else:
                    self.assertEqual(sessions[0].out_calls, [])
                    self.assertIn("phones-1023.wav", saved_wavs)
                self.assertEqual((args.out / "bootmenu.log").read_text(encoding="utf-8"), "bootmenu ok")
                self.assertEqual((args.out / "runner.log").read_text(encoding="utf-8"), "runner ok")

    def test_run_guards_and_error_cleanup(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            args = self._make_args(root)
            data = root / "data"
            data.mkdir()

            busy_emu = _FakeEmu(starting=True)
            with self.assertRaisesRegex(RuntimeError, "already has a running session"):
                self.mod.run(args, types.SimpleNamespace(Emulator=lambda *_a, **_kw: busy_emu), _FakeSession, lambda *_a: None, data)
            self.assertFalse(busy_emu.stopped)

            port_emu = _FakeEmu()
            fake_conn = mock.MagicMock()
            with mock.patch.object(self.mod.socket, "create_connection", return_value=fake_conn):
                with self.assertRaisesRegex(RuntimeError, "already in use"):
                    self.mod.run(args, types.SimpleNamespace(Emulator=lambda *_a, **_kw: port_emu), _FakeSession, lambda *_a: None, data)
            fake_conn.close.assert_called_once()
            self.assertFalse(port_emu.stopped)

            def sh_no_runner(script: str):
                if 'printf "%s" "$DJS_HOME"' in script:
                    return 0, str(root / "home")
                if "bootmenu.log" in script and "[ ! -f" in script:
                    return 0, "doc: resumed /root/data/livesp16/Projects/USB smoke.sixteen"
                if "run.log" in script and "2>/dev/null" in script:
                    return 1, ""
                if "cat " in script and "bootmenu.log" in script:
                    return 0, "saved bootmenu"
                return 0, ""

            mismatch_emu = _FakeEmu(sh_override=sh_no_runner)
            bad_tones = [900] + [300 + 100 * i for i in range(1, 16)]
            with mock.patch.object(self.mod.socket, "create_connection", side_effect=OSError("closed")):
                with self.assertRaisesRegex(RuntimeError, "Pad 1: expected 300 Hz"):
                    self.mod.run(
                        args,
                        types.SimpleNamespace(Emulator=lambda *_a, **_kw: mismatch_emu),
                        lambda port: _FakeSession(port=port, tones=bad_tones),
                        lambda *_a: None,
                        data,
                    )
            self.assertTrue(mismatch_emu.stopped)
            self.assertEqual((args.out / "bootmenu.log").read_text(encoding="utf-8"), "saved bootmenu")
            self.assertFalse((args.out / "runner.log").exists())

    def test_main_in_process_full_happy_path_and_error_exits(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            emu_dir = root / "emu"
            (emu_dir / "tools").mkdir(parents=True)
            (emu_dir / "start.py").write_text(
                """class Emulator:
    def __init__(self, *_a, **_kw):
        self.manage_bench = True
        self.prelude = ""
    def starting(self):
        return False
    def start(self):
        pass
    def stop(self):
        pass
    def sh(self, script):
        if 'DJS_HOME' in script:
            return 0, "/tmp/fake-home"
        if 'bootmenu.log' in script and '[ ! -f' in script:
            return 0, "doc: resumed /root/data/livesp16/Projects/USB smoke.sixteen"
        if 'run.log' in script and '[ ! -f' in script:
            return 0, ""
        return 0, "log"
""",
                encoding="utf-8",
            )
            (emu_dir / "tools" / "session.py").write_text(
                """import math
class Session:
    def __init__(self, port):
        self.port = port
        self._pad = 0
    def out(self, _idx):
        pass
    def pad(self, idx, hold=0.08):
        self._pad = idx
    def record(self, _secs, action):
        action()
        hz = 300 + 100 * self._pad
        buf = []
        for i in range(4410):
            v = 0.5 * math.sin(math.tau * hz * i / 44100)
            buf.extend((v, v))
        return buf
    def close(self):
        pass
def save_wav(path, _sound):
    from pathlib import Path
    Path(path).write_bytes(b"WAV")
""",
                encoding="utf-8",
            )
            bootmenu = root / "autoexec.bin"
            binary = root / "livesp16"
            fixture = root / "fixture.sh"
            bootmenu.write_bytes(b"BM")
            binary.write_bytes(b"BIN")
            fixture.write_text("#!/usr/bin/env bash\nexit 0\n", encoding="utf-8", newline="\n")
            fixture.chmod(0o755)
            out_dir = root / "out"

            saved_path = list(sys.path)
            saved_mods = {k: sys.modules.get(k) for k in ("start", "session")}
            try:
                sys.modules.pop("start", None)
                sys.modules.pop("session", None)
                with (
                    mock.patch.object(sys, "platform", "linux"),
                    mock.patch.object(sys, "argv", ["usb-smoke.py", str(emu_dir), str(bootmenu), str(binary), str(fixture), "--slot", "78", "--out", str(out_dir)]),
                    mock.patch.object(self.mod.socket, "create_connection", side_effect=OSError("closed")),
                    contextlib.redirect_stdout(io.StringIO()),
                ):
                    self.mod.main()
                self.assertEqual(len(list(out_dir.glob("pad-*.wav"))), 16)
                self.assertTrue((out_dir / "bootmenu.log").is_file())

                with (
                    mock.patch.object(sys, "platform", "linux"),
                    mock.patch.object(sys, "argv", ["usb-smoke.py", str(emu_dir), str(bootmenu), str(binary), str(fixture), "--slot", "78", "--out", str(out_dir)]),
                    contextlib.redirect_stderr(io.StringIO()),
                ):
                    with self.assertRaises(SystemExit) as cm:
                        self.mod.main()
                self.assertEqual(cm.exception.code, 1)

                with (
                    mock.patch.object(sys, "platform", "win32"),
                    mock.patch.object(sys, "argv", ["usb-smoke.py", str(emu_dir), str(bootmenu), str(binary), str(fixture), "--slot", "78", "--out", str(root / "out2")]),
                    contextlib.redirect_stderr(io.StringIO()),
                ):
                    with self.assertRaises(SystemExit) as cm:
                        self.mod.main()
                self.assertEqual(cm.exception.code, 2)
            finally:
                sys.path[:] = saved_path
                for name, prev in saved_mods.items():
                    if prev is None:
                        sys.modules.pop(name, None)
                    else:
                        sys.modules[name] = prev


class TestUsbSmokeCli(unittest.TestCase):
    """Subprocess CLI contract tests for scripts/usb-smoke.py."""

    def _run_cli(self, args: list[str]) -> subprocess.CompletedProcess[str]:
        return subprocess.run([sys.executable, str(SCRIPT_PATH), *args], capture_output=True, text=True, timeout=15, check=False)

    def test_help_mentions_livesp16(self) -> None:
        res = self._run_cli(["--help"])
        self.assertEqual(res.returncode, 0)
        self.assertIn("SP16:LIVE", res.stdout)
        self.assertIn("livesp16", res.stdout)

    def test_invalid_slots_and_missing_files_exit_2(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            emu = root / "emu"
            emu.mkdir()
            (emu / "start.py").write_text("", encoding="utf-8")
            bm = root / "bm"
            bi = root / "bi"
            fx = root / "fx"
            for p in (bm, bi, fx):
                p.write_text("", encoding="utf-8")

            for bad_slot in ("-1", "22001", "10", "20", "30"):
                with self.subTest(slot=bad_slot):
                    res = self._run_cli([str(emu), str(bm), str(bi), str(fx), "--slot", bad_slot, "--out", str(root / "o")])
                    self.assertEqual(res.returncode, 2)
                    self.assertIn("choose a slot between 0 and 22000", res.stderr)

            (emu / "start.py").unlink()
            res_missing = self._run_cli([str(emu), str(bm), str(bi), str(fx), "--slot", "78", "--out", str(root / "o")])
            self.assertEqual(res_missing.returncode, 2)
            self.assertIn("missing", res_missing.stderr)

    def test_failing_fixture_exits_1(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            emu = root / "emu"
            (emu / "tools").mkdir(parents=True)
            (emu / "start.py").write_text("", encoding="utf-8")
            (emu / "tools" / "session.py").write_text("class Session: pass\ndef save_wav(p, s): pass\n", encoding="utf-8")
            bm = root / "bm"
            bi = root / "bi"
            fx = root / "fx.sh"
            bm.write_bytes(b"BM")
            bi.write_bytes(b"BIN")
            fx.write_text("#!/usr/bin/env bash\nexit 9\n", encoding="utf-8", newline="\n")
            fx.chmod(0o755)
            res = self._run_cli([str(emu), str(bm), str(bi), str(fx), "--slot", "78", "--out", str(root / "out")])
            self.assertEqual(res.returncode, 1)
            self.assertIn("returned non-zero exit status 9", res.stderr)


if __name__ == "__main__":
    unittest.main()
