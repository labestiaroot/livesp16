#!/usr/bin/env python3
"""Focused behavioral and structural tests for deployment and CI shell scripts."""

import hashlib
import json
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import wave


REPO_ROOT = Path(__file__).resolve().parents[2]
TIMEOUT_SEC = 30
TEST_NET_IP = "192.0.2.10"
DOC_DEFAULT_IP = "169.254.16.16"
CORE_UTILS = (
    "awk", "cat", "chmod", "cp", "dirname", "grep",
    "mkdir", "mktemp", "mv", "rm", "sha256sum", "sync",
)


def _write_exec(path, content):
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    with target.open("w", encoding="utf-8", newline="\n") as fh:
        fh.write(content)
    target.chmod(0o755)
    return target


def _write_py_exec(path, body):
    return _write_exec(path, f"#!{sys.executable}\n{body}")


def _stage_script(tmp_root, rel_path):
    dst = Path(tmp_root) / rel_path
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(REPO_ROOT / rel_path, dst)
    dst.chmod(0o755)
    return dst


def _sha256_file(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest().lower()


def _make_armel_elf(path, size=70000, e_machine=40, ei_class=1, ei_data=1, magic=b"\x7fELF"):
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    buf = bytearray(size)
    buf[: len(magic)] = magic
    if size >= 20:
        buf[4], buf[5] = ei_class, ei_data
        buf[18:20] = struct.pack("<H", e_machine)
    target.write_bytes(bytes(buf))
    target.chmod(0o755)
    return target


def _write_wav(path, freq=440.0, amp=4096, duration=2.0, rate=48000, stereo_match=True):
    target = Path(path)
    target.parent.mkdir(parents=True, exist_ok=True)
    frames = bytearray()
    for i in range(int(round(rate * duration))):
        sample = max(-32768, min(32767, int(round(amp * math.sin(2.0 * math.pi * freq * i / rate)))))
        frames.extend(struct.pack("<hh", sample, sample if stereo_match else -sample))
    with wave.open(str(target), "wb") as wav:
        wav.setnchannels(2)
        wav.setsampwidth(2)
        wav.setframerate(rate)
        wav.writeframes(bytes(frames))
    return target


def _run(cmd, cwd=None, env=None):
    return subprocess.run(
        [str(x) for x in cmd],
        cwd=str(cwd) if cwd else None,
        env=env,
        capture_output=True,
        text=True,
        timeout=TIMEOUT_SEC,
        check=False,
    )


def _read_jsonl(path):
    target = Path(path)
    if not target.exists():
        return []
    return [json.loads(line) for line in target.read_text(encoding="utf-8").splitlines() if line.strip()]


def _env_with_bin(bin_dir, extra=None):
    env = os.environ.copy()
    env.pop("SP16_BUILD_ROOT", None)
    env["PATH"] = f"{bin_dir}{os.pathsep}{env.get('PATH', '')}"
    if extra:
        env.update(extra)
    return env


def _build_minimal_bin(target_dir, include=(), exclude=()):
    bin_dir = Path(target_dir)
    bin_dir.mkdir(parents=True, exist_ok=True)
    excluded = set(exclude)
    for name in list(CORE_UTILS) + list(include):
        if name in excluded:
            continue
        found = shutil.which(name)
        if found and not (bin_dir / name).exists():
            (bin_dir / name).symlink_to(found)
    return bin_dir


def _make_gh_stub(bin_dir):
    return _write_py_exec(
        Path(bin_dir) / "gh",
        """import json, os, shutil, sys
from pathlib import Path
args = sys.argv[1:]
if os.environ.get("MOCK_GH_LOG"):
    with open(os.environ["MOCK_GH_LOG"], "a", encoding="utf-8") as fh:
        fh.write(json.dumps(args) + "\\n")
if os.environ.get("MOCK_GH_FAIL") == "1":
    sys.stderr.write("unexpected gh call\\n"); sys.exit(99)
opt = lambda f: args[args.index(f) + 1]
if args[:2] == ["release", "download"]:
    dest = Path(opt("--dir")); dest.mkdir(parents=True, exist_ok=True)
    bk, sk = ("MOCK_GH_BM_BIN", "MOCK_GH_BM_SUMS") if "autoexec.bin" in args else ("MOCK_GH_BIN", "MOCK_GH_SUMS")
    nm = "autoexec.bin" if "autoexec.bin" in args else "livesp16"
    shutil.copy2(os.environ[bk], dest / nm); shutil.copy2(os.environ[sk], dest / "SHA256SUMS"); sys.exit(0)
if args[:2] == ["release", "list"]:
    t = os.environ.get("MOCK_GH_RELEASE_TAG", "")
    if t: print(t)
    sys.exit(0)
if args[:2] == ["release", "view"]:
    print(os.environ.get("MOCK_GH_BM_TAG", "v1.3.0")); sys.exit(0)
if args[:2] == ["run", "list"]:
    r = os.environ.get("MOCK_GH_RUN_ID", "")
    if r: print(r)
    sys.exit(0)
if args[:2] == ["run", "download"]:
    dest = Path(opt("--dir")); dest.mkdir(parents=True, exist_ok=True)
    shutil.copy2(os.environ["MOCK_GH_BIN"], dest / "livesp16"); sys.exit(0)
sys.stderr.write(f"unhandled gh args: {args}\\n"); sys.exit(2)
""",
    )


def _make_ssh_stub(bin_dir):
    return _write_py_exec(
        Path(bin_dir) / "ssh",
        """import json, os, sys
from pathlib import Path
args = sys.argv[1:]
if os.environ.get("MOCK_SSH_LOG"):
    with open(os.environ["MOCK_SSH_LOG"], "a", encoding="utf-8") as fh:
        fh.write(json.dumps(args) + "\\n")
cmd = args[-1] if args else ""
if cmd.startswith("ctl update "):
    Path(os.environ["MOCK_SSH_STDIN_OUT"]).write_bytes(sys.stdin.buffer.read())
    print("update-ok"); sys.exit(0)
if cmd == "ctl status":
    print("status-ok"); sys.exit(0)
if "ctl log 15" in cmd:
    print("post-ok"); sys.exit(0)
sys.stderr.write(f"unexpected ssh cmd: {cmd}\\n"); sys.exit(2)
""",
    )


class TestDeploySp16Sh(unittest.TestCase):
    def _stage(self, tmp):
        script = _stage_script(tmp, "scripts/deploy-sp16.sh")
        elf = _make_armel_elf(Path(tmp) / "fixtures/livesp16")
        bin_dir = Path(tmp) / "bin"
        bin_dir.mkdir(parents=True, exist_ok=True)
        return script, elf, bin_dir

    def test_help_and_unknown_option(self):
        with tempfile.TemporaryDirectory() as tmp:
            script, _, _ = self._stage(tmp)
            for flag in ("-h", "--help"):
                res = _run(["bash", script, flag])
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertIn("Usage: scripts/deploy-sp16.sh", res.stdout)
            res = _run(["bash", script, "--unknown-flag"])
            self.assertEqual(res.returncode, 2)
            self.assertIn("Unknown option: --unknown-flag", res.stderr)

    def test_require_opt_val_all_value_flags(self):
        flags = (
            "--mode", "--source", "--channel", "--tag", "--run-id", "--branch", "--repo",
            "--bootmenu-repo", "--local-path", "--slot", "--usb-mount", "--host", "--user", "--ssh-key",
        )
        with tempfile.TemporaryDirectory() as tmp:
            script, _, _ = self._stage(tmp)
            for flag in flags:
                with self.subTest(flag=flag):
                    res = _run(["bash", script, flag])
                    self.assertEqual(res.returncode, 2)
                    self.assertIn(f"Error: {flag} requires a value.", res.stderr)

    def test_invalid_mode_source_channel(self):
        with tempfile.TemporaryDirectory() as tmp:
            script, _, _ = self._stage(tmp)
            cases = (
                ([], "Error: --mode usb|ssh is required."),
                (["--mode", "serial"], "Error: --mode usb|ssh is required."),
                (["--mode", "usb", "--source", "ftp"], "Error: invalid --source 'ftp'."),
                (["--mode", "usb", "--source", "local", "--channel", "beta"], "Error: invalid --channel 'beta'"),
            )
            for args, expected in cases:
                with self.subTest(args=args):
                    res = _run(["bash", script] + args)
                    self.assertEqual(res.returncode, 2)
                    self.assertIn(expected, res.stderr)

    def test_slot_validation_rejects_bad_and_newline(self):
        with tempfile.TemporaryDirectory() as tmp:
            script, elf, bin_dir = self._stage(tmp)
            usb = Path(tmp) / "usb"
            usb.mkdir()
            for bad in (".", "..", "../escape", "a..b", "a/b", "-bad", "", "has space", "valid\n/evil"):
                with self.subTest(slot=bad):
                    res = _run(["bash", script, "--mode", "usb", "--source", "local", "--local-path", elf, "--slot", bad])
                    self.assertEqual(res.returncode, 2)
                    self.assertIn("Error: invalid --slot", res.stderr)
            for good in ("livesp16", "slot_1.2-rc1"):
                res = _run(["bash", script, "--mode", "usb", "--source", "local", "--local-path", elf, "--usb-mount", usb, "--slot", good, "--dry-run"])
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertIn(f"/{good}'", res.stdout)
            _make_ssh_stub(bin_dir)
            res = _run(
                ["bash", script, "--mode", "ssh", "--source", "local", "--local-path", elf, "--slot", "valid\n/evil", "--host", TEST_NET_IP, "--dry-run"],
                env=_env_with_bin(bin_dir),
            )
            self.assertEqual(res.returncode, 2, res.stdout)
            self.assertIn("Error: invalid --slot", res.stderr)

    def test_missing_binary_default_local_path_and_elf_checks(self):
        with tempfile.TemporaryDirectory() as tmp:
            script, _, _ = self._stage(tmp)
            usb = Path(tmp) / "usb"
            usb.mkdir()
            res = _run(["bash", script, "--mode", "usb", "--source", "local", "--local-path", Path(tmp) / "absent", "--usb-mount", usb])
            self.assertEqual(res.returncode, 1)
            self.assertIn("binary not found", res.stderr)
            bad_cases = (
                ("tiny", _make_armel_elf(Path(tmp) / "tiny", size=1024), "too small"),
                ("magic", _make_armel_elf(Path(tmp) / "magic", magic=b"NOPE"), "not a 32-bit little-endian ELF"),
                ("class64", _make_armel_elf(Path(tmp) / "class64", ei_class=2), "not a 32-bit little-endian ELF"),
                ("be", _make_armel_elf(Path(tmp) / "be", ei_data=2), "not a 32-bit little-endian ELF"),
                ("x86_64", _make_armel_elf(Path(tmp) / "x86_64", e_machine=62), "not an ARM ELF"),
            )
            for label, path, msg in bad_cases:
                with self.subTest(case=label):
                    res = _run(["bash", script, "--mode", "usb", "--source", "local", "--local-path", path, "--usb-mount", usb])
                    self.assertEqual(res.returncode, 1)
                    self.assertIn(msg, res.stderr)
            default_bin = Path(tmp) / "deliverables/unit-armel/livesp16"
            _make_armel_elf(default_bin)
            res = _run(["bash", script, "--mode", "usb", "--source", "local", "--usb-mount", usb, "--dry-run"])
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertIn(str(default_bin), res.stdout)

    def test_channel_twl_and_dev_slot_defaults(self):
        with tempfile.TemporaryDirectory() as tmp:
            script, elf, _ = self._stage(tmp)
            usb = Path(tmp) / "usb"
            usb.mkdir()
            for extra, expected in (
                (["--channel", "twl"], "/livesp16-twl'"),
                (["--channel", "twl", "--dev"], "/livesp16-twl-dev'"),
                (["--channel", "base", "--dev"], "/livesp16-dev'"),
                (["--channel", "twl", "--slot", "custom-slot"], "/custom-slot'"),
            ):
                with self.subTest(extra=extra):
                    res = _run(["bash", script, "--mode", "usb", "--source", "local", "--local-path", elf, "--usb-mount", usb, "--dry-run"] + extra)
                    self.assertEqual(res.returncode, 0, res.stderr)
                    self.assertIn(expected, res.stdout)

    def test_usb_mount_atomic_copy_and_sha_mismatch(self):
        with tempfile.TemporaryDirectory() as tmp:
            script, elf, bin_dir = self._stage(tmp)
            res = _run(["bash", script, "--mode", "usb", "--source", "local", "--local-path", elf])
            self.assertEqual(res.returncode, 2)
            self.assertIn("--usb-mount <dir> is required", res.stderr)
            res = _run(["bash", script, "--mode", "usb", "--source", "local", "--local-path", elf, "--usb-mount", Path(tmp) / "missing"])
            self.assertEqual(res.returncode, 1)
            self.assertIn("USB mount directory not found", res.stderr)
            usb = Path(tmp) / "usb"
            usb.mkdir()
            res = _run(["bash", script, "--mode", "usb", "--source", "local", "--local-path", elf, "--usb-mount", usb, "--dry-run"])
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertIn("[DRY-RUN]", res.stdout)
            self.assertFalse((usb / "livesp16").exists())
            res = _run(["bash", script, "--mode", "usb", "--source", "local", "--local-path", elf, "--usb-mount", usb])
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(_sha256_file(usb / "livesp16"), _sha256_file(elf))
            self.assertFalse((usb / "livesp16.tmp").exists())
            (usb / "livesp16").unlink()
            real_sha = shutil.which("sha256sum")
            _write_py_exec(
                bin_dir / "sha256sum",
                f"""import subprocess, sys
if sys.argv[1].endswith(".tmp"):
    print("0" * 64 + "  " + sys.argv[1]); sys.exit(0)
sys.exit(subprocess.run([{real_sha!r}] + sys.argv[1:], timeout=30, check=False).returncode)
""",
            )
            res = _run(["bash", script, "--mode", "usb", "--source", "local", "--local-path", elf, "--usb-mount", usb], env=_env_with_bin(bin_dir))
            self.assertEqual(res.returncode, 1)
            self.assertIn("USB write verification failed!", res.stderr)
            self.assertFalse((usb / "livesp16.tmp").exists())
            self.assertFalse((usb / "livesp16").exists())

    def test_usb_with_bootmenu_paths_and_mismatch(self):
        with tempfile.TemporaryDirectory() as tmp:
            script, elf, bin_dir = self._stage(tmp)
            _make_gh_stub(bin_dir)
            bm_bin = Path(tmp) / "fixtures/autoexec.bin"
            bm_bin.write_bytes(b"BM" * 512)
            bm_sums = Path(tmp) / "fixtures/bm-SHA256SUMS"
            bm_sums.write_text(f"{_sha256_file(bm_bin)}  autoexec.bin\n", encoding="utf-8")
            gh_log = Path(tmp) / "gh.jsonl"
            usb = Path(tmp) / "usb"
            usb.mkdir()
            env_base = {"MOCK_GH_LOG": str(gh_log), "MOCK_GH_BM_TAG": "v1.3.0", "MOCK_GH_BM_BIN": str(bm_bin), "MOCK_GH_BM_SUMS": str(bm_sums)}
            res = _run(
                ["bash", script, "--mode", "usb", "--source", "local", "--local-path", elf, "--usb-mount", usb, "--with-bootmenu", "--dry-run"],
                env=_env_with_bin(bin_dir, {**env_base, "MOCK_GH_FAIL": "1"}),
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertIn("autoexec.bin missing", res.stdout)
            self.assertEqual(_read_jsonl(gh_log), [])
            res = _run(
                ["bash", script, "--mode", "usb", "--source", "local", "--local-path", elf, "--usb-mount", usb, "--with-bootmenu"],
                env=_env_with_bin(bin_dir, env_base),
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(_sha256_file(usb / "autoexec.bin"), _sha256_file(bm_bin))
            self.assertFalse((usb / "autoexec.bin.tmp").exists())
            self.assertEqual(len(_read_jsonl(gh_log)), 2)
            gh_log.unlink()
            res = _run(
                ["bash", script, "--mode", "usb", "--source", "local", "--local-path", elf, "--usb-mount", usb, "--with-bootmenu"],
                env=_env_with_bin(bin_dir, {**env_base, "MOCK_GH_FAIL": "1"}),
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(_read_jsonl(gh_log), [])
            (usb / "autoexec.bin").unlink()
            real_sha = shutil.which("sha256sum")
            _write_py_exec(
                bin_dir / "sha256sum",
                f"""import subprocess, sys
if sys.argv[1].endswith("autoexec.bin.tmp"):
    print("f" * 64 + "  " + sys.argv[1]); sys.exit(0)
sys.exit(subprocess.run([{real_sha!r}] + sys.argv[1:], timeout=30, check=False).returncode)
""",
            )
            res = _run(
                ["bash", script, "--mode", "usb", "--source", "local", "--local-path", elf, "--usb-mount", usb, "--with-bootmenu"],
                env=_env_with_bin(bin_dir, env_base),
            )
            self.assertEqual(res.returncode, 1)
            self.assertIn("autoexec.bin USB write verification failed", res.stderr)
            self.assertFalse((usb / "autoexec.bin.tmp").exists())
            self.assertFalse((usb / "autoexec.bin").exists())

    def test_source_nightly_release_and_artifact(self):
        with tempfile.TemporaryDirectory() as tmp:
            script, elf, bin_dir = self._stage(tmp)
            _make_gh_stub(bin_dir)
            usb = Path(tmp) / "usb"
            usb.mkdir()
            valid_sums = Path(tmp) / "fixtures/SHA256SUMS"
            valid_sums.write_text(f"{_sha256_file(elf)} *./livesp16\n", encoding="utf-8")
            missing_sums = Path(tmp) / "fixtures/SHA256SUMS.missing"
            missing_sums.write_text(f"{'a' * 64}  otherbin\n", encoding="utf-8")
            bad_sums = Path(tmp) / "fixtures/SHA256SUMS.bad"
            bad_sums.write_text(f"{'b' * 64}  livesp16\n", encoding="utf-8")
            gh_log = Path(tmp) / "gh.jsonl"
            base = {"MOCK_GH_LOG": str(gh_log), "MOCK_GH_BIN": str(elf), "MOCK_GH_SUMS": str(valid_sums)}
            cmd = ["bash", script, "--mode", "usb", "--usb-mount", usb, "--dry-run"]
            res = _run(cmd + ["--source", "nightly", "--channel", "twl"], env=_env_with_bin(bin_dir, base))
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(_read_jsonl(gh_log)[0][2], "nightly-twl")
            res = _run(cmd + ["--source", "nightly"], env=_env_with_bin(bin_dir, {**base, "MOCK_GH_SUMS": str(missing_sums)}))
            self.assertEqual(res.returncode, 1)
            self.assertIn("missing from", res.stderr)
            res = _run(cmd + ["--source", "nightly"], env=_env_with_bin(bin_dir, {**base, "MOCK_GH_SUMS": str(bad_sums)}))
            self.assertEqual(res.returncode, 1)
            self.assertIn("SHA-256 mismatch", res.stderr)
            gh_log.unlink()
            res = _run(cmd + ["--source", "release", "--tag", "v2.0.0"], env=_env_with_bin(bin_dir, base))
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual([c[:3] for c in _read_jsonl(gh_log)], [["release", "download", "v2.0.0"]])
            gh_log.unlink()
            res = _run(cmd + ["--source", "release"], env=_env_with_bin(bin_dir, {**base, "MOCK_GH_RELEASE_TAG": "v1.5.0"}))
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual([c[:2] for c in _read_jsonl(gh_log)], [["release", "list"], ["release", "download"]])
            res = _run(cmd + ["--source", "release"], env=_env_with_bin(bin_dir, {**base, "MOCK_GH_RELEASE_TAG": ""}))
            self.assertEqual(res.returncode, 1)
            self.assertIn("no stable release found", res.stderr)
            gh_log.unlink()
            res = _run(cmd + ["--source", "artifact", "--run-id", "4242"], env=_env_with_bin(bin_dir, base))
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(_read_jsonl(gh_log)[0][:3], ["run", "download", "4242"])
            gh_log.unlink()
            res = _run(cmd + ["--source", "artifact", "--channel", "twl"], env=_env_with_bin(bin_dir, {**base, "MOCK_GH_RUN_ID": "777"}))
            self.assertEqual(res.returncode, 0, res.stderr)
            calls = _read_jsonl(gh_log)
            self.assertEqual(calls[0][calls[0].index("--branch") + 1], "two-layer")
            self.assertEqual(calls[1][2], "777")
            res = _run(cmd + ["--source", "artifact"], env=_env_with_bin(bin_dir, {**base, "MOCK_GH_RUN_ID": ""}))
            self.assertEqual(res.returncode, 1)
            self.assertIn("no successful ci.yml run found", res.stderr)

    def test_ssh_dry_run_and_three_call_happy_path(self):
        with tempfile.TemporaryDirectory() as tmp:
            script, elf, bin_dir = self._stage(tmp)
            _make_ssh_stub(bin_dir)
            ssh_log, stdin_out = Path(tmp) / "ssh.jsonl", Path(tmp) / "streamed.bin"
            env = _env_with_bin(bin_dir, {"SP16_IP": TEST_NET_IP, "MOCK_SSH_LOG": str(ssh_log), "MOCK_SSH_STDIN_OUT": str(stdin_out)})
            res = _run(["bash", script, "--mode", "ssh", "--source", "local", "--local-path", elf, "--user", "deploy", "--ssh-key", "/tmp/k", "--dry-run"], env=env)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertIn(f'-i /tmp/k deploy@{TEST_NET_IP} "ctl update livesp16"', res.stdout)
            self.assertEqual(_read_jsonl(ssh_log), [])
            env_def = {k: v for k, v in env.items() if k != "SP16_IP"}
            res_def = _run(["bash", script, "--mode", "ssh", "--source", "local", "--local-path", elf, "--dry-run"], env=env_def)
            self.assertEqual(res_def.returncode, 0, res_def.stderr)
            self.assertIn(f"root@{DOC_DEFAULT_IP}", res_def.stdout)
            res = _run(["bash", script, "--mode", "ssh", "--source", "local", "--local-path", elf, "--host", TEST_NET_IP, "--ssh-key", "/tmp/k"], env=env)
            self.assertEqual(res.returncode, 0, res.stderr)
            calls = _read_jsonl(ssh_log)
            self.assertEqual(len(calls), 3)
            self.assertEqual([c[-1] for c in calls], ["ctl status", "ctl update livesp16", "ctl status && ctl log 15"])
            self.assertIn("-i", calls[1])
            self.assertEqual(_sha256_file(stdin_out), _sha256_file(elf))

    def test_missing_required_commands_minimal_path(self):
        with tempfile.TemporaryDirectory() as tmp:
            script, elf, _ = self._stage(tmp)
            usb = Path(tmp) / "usb"
            usb.mkdir()
            bash = shutil.which("bash")
            cases = (
                ("no_gh", ("python3",), ("gh",), ["--mode", "usb", "--source", "nightly", "--usb-mount", usb], "'gh' is required on PATH."),
                ("no_py", (), ("python3",), ["--mode", "usb", "--source", "local", "--local-path", elf, "--usb-mount", usb], "'python3' is required on PATH."),
                ("no_ssh", ("python3",), ("ssh",), ["--mode", "ssh", "--source", "local", "--local-path", elf], "'ssh' is required on PATH."),
            )
            for name, inc, exc, args, expected in cases:
                with self.subTest(case=name):
                    bdir = _build_minimal_bin(Path(tmp) / name, include=inc, exclude=exc)
                    res = _run([bash, script] + args, env={"PATH": str(bdir)})
                    self.assertEqual(res.returncode, 1)
                    self.assertIn(expected, res.stderr)


class TestDeploySp16Ps1(unittest.TestCase):
    def setUp(self):
        self.ps1_path = REPO_ROOT / "scripts/deploy-sp16.ps1"
        self.text = self.ps1_path.read_text(encoding="utf-8")

    def test_strict_mode_and_error_action_stop(self):
        self.assertIn("Set-StrictMode -Version Latest", self.text)
        self.assertIn("$ErrorActionPreference = 'Stop'", self.text)

    def test_validate_set_contracts(self):
        self.assertRegex(self.text, r"\[ValidateSet\('usb',\s*'ssh'\)\]\s*\[string\]\$Mode")
        self.assertRegex(self.text, r"\[ValidateSet\('nightly',\s*'release',\s*'artifact',\s*'local'\)\]\s*\[string\]\$Source")
        self.assertRegex(self.text, r"\[ValidateSet\('base',\s*'twl'\)\]\s*\[string\]\$Channel")

    def test_assert_valid_slot_hardening_and_ordering(self):
        for needle in ("[string]::IsNullOrEmpty($Name)", "$Name.Contains('..')", "$Name.StartsWith('-')", "$Name -notmatch '^[A-Za-z0-9._-]+$'"):
            self.assertIn(needle, self.text)
        self.assertLess(self.text.index("Assert-ValidSlot -Name $Slot"), self.text.index("$StageDir = Join-Path"))

    def test_format_win_arg_escaping(self):
        self.assertRegex(self.text, r"function Format-WinArg")
        self.assertIn("if ($Arg -eq '') { return '\"\"' }", self.text)
        self.assertIn("-replace '(\\\\*)\"', '$1$1\\\"'", self.text)
        self.assertIn("-replace '(\\\\+)$', '$1$1'", self.text)

    def test_usb_eject_trailing_backslash_before_parsename(self):
        norm_idx = self.text.index("$driveForShell = if ($DriveRoot.EndsWith('\\')) { $DriveRoot } else { \"$DriveRoot\\\" }")
        parse_idx = self.text.index("$item = $ns.ParseName($driveForShell)")
        eject_idx = self.text.index("$item.InvokeVerb('Eject')")
        self.assertLess(norm_idx, parse_idx)
        self.assertLess(parse_idx, eject_idx)

    def test_ssh_async_stderr_ordering(self):
        order = [
            "$proc.StandardInput.BaseStream.Close()",
            "$stderrTask = $proc.StandardError.ReadToEndAsync()",
            "$stdout = $proc.StandardOutput.ReadToEnd()",
            "$proc.WaitForExit()",
            "$stderr = $stderrTask.GetAwaiter().GetResult()",
        ]
        idxs = [self.text.index(tok) for tok in order]
        self.assertEqual(idxs, sorted(idxs))

    def test_elf_and_sha256_checks(self):
        for needle in ("$info.Length -lt 65536", "0x7F", "0x45", "0x4C", "0x46", "$header[4] -ne 1", "$header[5] -ne 1", "$eMachine -ne 40"):
            self.assertIn(needle, self.text)
        self.assertIn("Get-FileHash -LiteralPath $ActualPath -Algorithm SHA256", self.text)
        self.assertIn(r"^\s*([0-9a-fA-F]{64})\s+\*?(.+?)\s*$", self.text)

    def test_fat32_system_drive_and_atomic_cleanup(self):
        for needle in (
            "if ($norm -eq 'C:')",
            "if ($match[0].FileSystem -ne 'FAT32')",
            "Remove-Item -LiteralPath $bmTmp -Force",
            "Remove-Item -LiteralPath $TmpPath -Force",
            "Move-Item -LiteralPath $TmpPath -Destination $DestPath -Force",
            "Remove-Item -LiteralPath $StageDir -Recurse -Force",
        ):
            self.assertIn(needle, self.text)

    @unittest.skipUnless(shutil.which("pwsh"), "pwsh not installed")
    def test_pwsh_live_rejects_traversal_slot(self):
        res = _run(["pwsh", "-NoProfile", "-NonInteractive", "-File", self.ps1_path, "-Mode", "ssh", "-Source", "local", "-Slot", "../bad"])
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("Invalid slot name", res.stderr + res.stdout)


class TestArmelCheckAndGlibc(unittest.TestCase):
    def _stage(self, tmp):
        root = Path(tmp)
        script = _stage_script(root, "scripts/armel-check.sh")
        glibc = _stage_script(root, "toolchain/check-glibc.sh")
        bin_dir, inner_bin = root / "bin", root / "inner_bin"
        bin_dir.mkdir(parents=True)
        inner_bin.mkdir(parents=True)
        _write_py_exec(
            bin_dir / "docker",
            """import json, os, subprocess, sys
args, mounts, denv, i = sys.argv[1:], {}, {}, 1
while i < len(args):
    tok = args[i]
    if tok == "--rm": i += 1
    elif tok == "-v":
        h, c = args[i + 1].split(":", 1); mounts[c] = h; i += 2
    elif tok == "-w": i += 2
    elif tok == "-e":
        k, v = args[i + 1].split("=", 1); denv[k] = v; i += 2
    else: break
image, cmd = args[i], args[i + 1:]
if os.environ.get("MOCK_DOCKER_LOG"):
    with open(os.environ["MOCK_DOCKER_LOG"], "a", encoding="utf-8") as fh:
        fh.write(json.dumps({"image": image, "mounts": mounts, "env": denv, "cmd": cmd}) + "\\n")
if os.environ.get("MOCK_DOCKER_SKIP_EXEC") == "1": sys.exit(0)
cenv = {**os.environ, **denv, "PATH": os.environ["MOCK_INNER_BIN"] + os.pathsep + os.environ.get("PATH", "")}
for var in ("ARMEL_BUILD_DIR", "UNIT_BUILD_DIR"):
    if cenv.get(var) == "/b" and "/b" in mounts:
        cenv[var] = mounts["/b"]
sys.exit(subprocess.run(cmd, cwd=mounts["/w"], env=cenv, timeout=30, check=False).returncode)
""",
        )
        _write_exec(inner_bin / "chown", "#!/bin/sh\nexit 0\n")
        _write_exec(inner_bin / "nproc", "#!/bin/sh\necho 2\n")
        _write_py_exec(inner_bin / "cmake", 'import json, os, sys\nopen(os.environ["MOCK_CMAKE_LOG"], "a").write(json.dumps(sys.argv[1:]) + "\\n")\n')
        _write_py_exec(inner_bin / "ccache", 'import json, os, sys\nopen(os.environ["MOCK_CCACHE_LOG"], "a").write(json.dumps(sys.argv[1:]) + "\\n")\n')
        _write_py_exec(
            inner_bin / "arm-linux-gnueabi-readelf",
            """import json, os, sys
if os.environ.get("MOCK_READELF_LOG"):
    open(os.environ["MOCK_READELF_LOG"], "a").write(json.dumps(sys.argv[1:]) + "\\n")
if os.environ.get("MOCK_MISSING_BIN") == "1":
    sys.stderr.write("readelf: missing\\n"); sys.exit(1)
if "-l" in sys.argv: print("      [Requesting program interpreter: /lib/ld-linux.so.3]")
elif "-d" in sys.argv: print(" 0x00000001 (NEEDED) Shared library: [libc.so.6]")
""",
        )
        _write_py_exec(
            inner_bin / "arm-linux-gnueabi-objdump",
            """import os, sys
if os.environ.get("MOCK_MISSING_BIN") == "1":
    sys.stderr.write("objdump: missing\\n"); sys.exit(1)
for ver in os.environ.get("MOCK_GLIBC_VERSIONS", "GLIBC_2.4,GLIBC_2.13").split(","):
    print(f"00000000 DF *UND* 00000000 {ver} sym")
""",
        )
        _write_py_exec(
            inner_bin / "qemu-arm",
            """import json, os, sys
from pathlib import Path
targs = sys.argv[3:] if len(sys.argv) >= 3 and sys.argv[1] == "-L" else sys.argv[1:]
name = Path(targs[0]).name if targs else ""
open(os.environ["MOCK_QEMU_LOG"], "a").write(json.dumps({"name": name, "bench_exists": Path("/tmp/bench").is_dir()}) + "\\n")
if name == "livesp16": print("boot-summary-ok"); sys.exit(0)
if name == "bench_project": sys.exit(int(os.environ.get("MOCK_BENCH_PROJECT_RC", "0")))
if name in ("bench_fx", "bench_engine"):
    print("BENCH case 1.23"); sys.exit(int(os.environ.get(f"MOCK_{name.upper()}_RC", "0")))
if name == os.environ.get("MOCK_FAIL_TEST", ""): print("assertion failed"); sys.exit(1)
if name == os.environ.get("MOCK_NO_SUMMARY_TEST", ""): print("ran silently"); sys.exit(0)
print("All tests passed (1 assertion in 1 test case)")
""",
        )
        return root, script, glibc, bin_dir, inner_bin

    def _base_env(self, root, bin_dir, inner_bin, extra=None):
        vals = {
            "MOCK_INNER_BIN": str(inner_bin),
            "MOCK_DOCKER_LOG": str(root / "docker.jsonl"),
            "MOCK_CMAKE_LOG": str(root / "cmake.jsonl"),
            "MOCK_CCACHE_LOG": str(root / "ccache.jsonl"),
            "MOCK_READELF_LOG": str(root / "readelf.jsonl"),
            "MOCK_QEMU_LOG": str(root / "qemu.jsonl"),
        }
        if extra:
            vals.update(extra)
        return _env_with_bin(bin_dir, vals)

    def _make_bins(self, root, names):
        for rel in names:
            _write_exec(root / rel, "#!/bin/sh\nexit 0\n")

    def test_armel_check_cli_flags_and_overrides(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, script, _, bin_dir, inner_bin = self._stage(tmp)
            env = self._base_env(root, bin_dir, inner_bin, {"MOCK_DOCKER_SKIP_EXEC": "1"})
            res = _run(["bash", script, "--help"], env=env)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertIn("scripts/armel-check.sh", res.stdout)
            for shard in ("0/2", "3/2", "1/0", "a/2", "1/b"):
                res = _run(["bash", script, "--shard", shard], env=env)
                self.assertEqual(res.returncode, 2)
                self.assertIn("invalid shard", res.stderr)
            for flag in ("--image", "--shard"):
                res = _run(["bash", script, flag], env=env)
                self.assertNotEqual(res.returncode, 0)
                self.assertIn(f"missing value for {flag}", res.stderr)
            res = _run(["bash", script, "img-one:1", "img-two:2"], env=env)
            self.assertEqual(res.returncode, 2)
            self.assertIn("unexpected argument: img-two:2", res.stderr)
            res = _run(["bash", script, "--image", "flag:1", "pos:2"], env=env)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(_read_jsonl(root / "docker.jsonl")[-1]["image"], "pos:2")

    def test_armel_check_build_only_ccache_and_glibc_filtering(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, script, _, bin_dir, inner_bin = self._stage(tmp)
            self._make_bins(
                root,
                (
                    "build/armel-headless/src/app/livesp16",
                    "build/armel-headless/tests/tests_alpha",
                    "build/armel-headless/tests/tests_beta.cmake",
                    "build/armel-headless/tests/golden/tests_golden",
                ),
            )
            nonexec = root / "build/armel-headless/tests/tests_nonexec"
            nonexec.write_text("no exec\n", encoding="utf-8")
            nonexec.chmod(0o644)
            ccache_dir = root / "ccache-host"
            res = _run(
                ["bash", script, "--build-only", "--image", "custom-img:v9"],
                env=self._base_env(root, bin_dir, inner_bin, {"CCACHE_HOST_DIR": str(ccache_dir)}),
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            dcall = _read_jsonl(root / "docker.jsonl")[0]
            self.assertEqual(dcall["image"], "custom-img:v9")
            self.assertEqual(dcall["mounts"].get("/ccache"), str(ccache_dir))
            self.assertIn("-DCMAKE_C_COMPILER_LAUNCHER=ccache", _read_jsonl(root / "cmake.jsonl")[0])
            self.assertEqual(_read_jsonl(root / "ccache.jsonl"), [["-s"]])
            self.assertEqual(
                [c[-1] for c in _read_jsonl(root / "readelf.jsonl") if "-l" in c],
                [
                    "build/armel-headless/src/app/livesp16",
                    "build/armel-headless/tests/tests_alpha",
                    "build/armel-headless/tests/golden/tests_golden",
                ],
            )
            self.assertEqual(_read_jsonl(root / "qemu.jsonl"), [])
            res_fail = _run(
                ["bash", script, "--build-only"],
                env=self._base_env(root, bin_dir, inner_bin, {"MOCK_GLIBC_VERSIONS": "GLIBC_2.13,GLIBC_2.17"}),
            )
            self.assertEqual(res_fail.returncode, 1)
            self.assertIn("TOO NEW for glibc 2.13:", res_fail.stdout)
            self.assertIn("GLIBC_2.17", res_fail.stdout)

    def test_armel_check_test_only_shards_and_failures(self):
        bench_dir = Path("/tmp/bench")
        had_bench = bench_dir.exists()
        try:
            with tempfile.TemporaryDirectory() as tmp:
                root, script, _, bin_dir, inner_bin = self._stage(tmp)
                self._make_bins(
                    root,
                    (
                        "build/armel-headless/src/app/livesp16",
                        "build/armel-headless/tests/tests_0",
                        "build/armel-headless/tests/tests_1",
                        "build/armel-headless/tests/tests_skip.cmake",
                        "build/armel-headless/tests/golden/tests_golden",
                    ),
                )
                env = self._base_env(root, bin_dir, inner_bin)
                res1 = _run(["bash", script, "--test-only", "--shard", "1/2"], env=env)
                self.assertEqual(res1.returncode, 0, res1.stderr + res1.stdout)
                self.assertIn("shard 1/2 running 2/3 test binaries", res1.stdout)
                self.assertIn("1 lines", res1.stdout)
                qcalls1 = _read_jsonl(root / "qemu.jsonl")
                names1 = [c["name"] for c in qcalls1]
                self.assertEqual(sorted(names1[:2]), ["tests_0", "tests_golden"])
                self.assertTrue(next(c for c in qcalls1 if c["name"] == "bench_project")["bench_exists"])
                (root / "qemu.jsonl").unlink()
                res2 = _run(["bash", script, "--test-only", "--shard", "2/2"], env=env)
                self.assertEqual(res2.returncode, 0, res2.stderr + res2.stdout)
                self.assertIn("shard 2/2 running 1/3 test binaries", res2.stdout)
                self.assertEqual([c["name"] for c in _read_jsonl(root / "qemu.jsonl")], ["tests_1"])
                for shard, extra, expected in (
                    ("2/2", {"MOCK_FAIL_TEST": "tests_1"}, "FAIL (rc=1)"),
                    ("2/2", {"MOCK_NO_SUMMARY_TEST": "tests_1"}, "FAIL (rc=0)"),
                    ("1/2", {"MOCK_BENCH_PROJECT_RC": "2"}, ""),
                ):
                    with self.subTest(extra=extra):
                        r = _run(["bash", script, "--test-only", "--shard", shard], env=self._base_env(root, bin_dir, inner_bin, extra))
                        self.assertEqual(r.returncode, 1)
                        if expected:
                            self.assertIn(expected, r.stdout)
        finally:
            for log_file in (Path("/tmp/bench_fx.txt"), Path("/tmp/bench_engine.txt")):
                if log_file.exists():
                    log_file.unlink()
            if not had_bench and bench_dir.exists():
                shutil.rmtree(bench_dir)

    def test_check_glibc_direct_pass_fail_and_missing_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, _, glibc, _, inner_bin = self._stage(tmp)
            sample = root / "sample"
            sample.write_bytes(b"ELF")
            res_usage = _run(["sh", glibc], env=_env_with_bin(inner_bin))
            self.assertEqual(res_usage.returncode, 1)
            self.assertIn("Usage:", res_usage.stderr)
            res_ok = _run(["sh", glibc, sample], env=_env_with_bin(inner_bin, {"MOCK_GLIBC_VERSIONS": "GLIBC_2.2.5,GLIBC_2.13"}))
            self.assertEqual(res_ok.returncode, 0, res_ok.stderr)
            self.assertIn("interpreter: /lib/ld-linux.so.3", res_ok.stdout)
            self.assertIn("needs: libc.so.6", res_ok.stdout)
            self.assertIn("glibc symbol versions: ok (<= 2.13)", res_ok.stdout)
            res_bad = _run(["sh", glibc, sample], env=_env_with_bin(inner_bin, {"MOCK_GLIBC_VERSIONS": "GLIBC_2.13,GLIBC_2.17,GLIBC_2.34"}))
            self.assertEqual(res_bad.returncode, 1)
            self.assertIn("GLIBC_2.17", res_bad.stdout)
            res_missing = _run(
                ["sh", glibc, root / "nonexistent_arm_bin"],
                env=_env_with_bin(inner_bin, {"MOCK_MISSING_BIN": "1"}),
            )
            self.assertNotEqual(res_missing.returncode, 0)
            self.assertEqual(res_missing.returncode, 1)
            self.assertIn("Error: file not found or not readable:", res_missing.stderr)
            self.assertNotIn("ok (<= 2.13)", res_missing.stdout)
            res_objdump_fail = _run(
                ["sh", glibc, sample],
                env=_env_with_bin(inner_bin, {"MOCK_MISSING_BIN": "1"}),
            )
            self.assertEqual(res_objdump_fail.returncode, 1)
            self.assertIn("Error: arm-linux-gnueabi-objdump failed for:", res_objdump_fail.stderr)

    @staticmethod
    def _install_plugin_readelf_stub(bin_dir):
        body = """import json, os, sys
if os.environ.get("MOCK_PLUGIN_READELF_LOG"):
    with open(os.environ["MOCK_PLUGIN_READELF_LOG"], "a", encoding="utf-8") as fh:
        fh.write(json.dumps(sys.argv[1:]) + "\\n")
args = sys.argv[1:]
if "-h" in args:
    abi = "hard-float ABI" if os.environ.get("MOCK_PLUGIN_HARDFLOAT") == "1" else "soft-float ABI"
    print("ELF Header:")
    print("  Class:                             ELF32")
    print("  Type:                              DYN (Shared object file)")
    print("  Machine:                           ARM")
    print(f"  Flags:                             0x5000200, Version5 EABI, {abi}")
elif "--dyn-syms" in args:
    print("     1: 00001000     4 OBJECT  GLOBAL DEFAULT   12 clap_entry")
    if os.environ.get("MOCK_PLUGIN_EXTRA_EXPORT") == "1":
        print("     2: 00001010     4 FUNC    GLOBAL DEFAULT   12 leaked_sym")
elif "-d" in args:
    print(" 0x00000001 (NEEDED) Shared library: [libc.so.6]")
    if os.environ.get("MOCK_PLUGIN_LIBSTDCXX") == "1":
        print(" 0x00000001 (NEEDED) Shared library: [libstdc++.so.6]")
elif "-V" in args:
    for ver in os.environ.get("MOCK_PLUGIN_GLIBC", "GLIBC_2.4,GLIBC_2.13").split(","):
        if ver:
            print(f"  0x0010:   Name: {ver}  Flags: none  Version: 2")
"""
        _write_py_exec(Path(bin_dir) / "arm-linux-gnueabi-readelf", body)
        _write_py_exec(Path(bin_dir) / "readelf", body)

    def test_check_glibc_allow_shared_plugin_delegates_to_check_plugin(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            glibc = _stage_script(root, "toolchain/check-glibc.sh")
            _stage_script(root, "sdk/sp16-clap/check-plugin.sh")
            plugin_bin = root / "plugin_bin"
            plugin_bin.mkdir()
            self._install_plugin_readelf_stub(plugin_bin)
            _write_exec(
                plugin_bin / "arm-linux-gnueabi-objdump",
                "#!/bin/sh\necho 'unexpected objdump call' >&2\nexit 99\n",
            )
            plugin = root / "fx.clap"
            plugin.write_bytes(b"\x7fELF")
            rlog = root / "plugin_readelf.jsonl"

            res_usage = _run(["sh", glibc, "--allow-shared-plugin"], env=_env_with_bin(plugin_bin))
            self.assertEqual(res_usage.returncode, 1)
            self.assertIn("Usage:", res_usage.stderr)

            res_missing = _run(
                ["sh", glibc, "--allow-shared-plugin", root / "missing.clap"],
                env=_env_with_bin(plugin_bin),
            )
            self.assertEqual(res_missing.returncode, 1)
            self.assertIn("Error: file not found or not readable:", res_missing.stderr)

            res_ok = _run(
                ["sh", glibc, "--allow-shared-plugin", plugin],
                env=_env_with_bin(plugin_bin, {"MOCK_PLUGIN_READELF_LOG": str(rlog)}),
            )
            self.assertEqual(res_ok.returncode, 0, res_ok.stdout + res_ok.stderr)
            self.assertIn(f"ok: {plugin}", res_ok.stdout)
            flags_seen = {call[0] for call in _read_jsonl(rlog)}
            self.assertTrue({"-h", "--dyn-syms", "-d", "-V"}.issubset(flags_seen))

            res_fail = _run(
                ["sh", glibc, "--allow-shared-plugin", plugin],
                env=_env_with_bin(plugin_bin, {"MOCK_PLUGIN_EXTRA_EXPORT": "1"}),
            )
            self.assertEqual(res_fail.returncode, 1)
            self.assertIn("FAIL: exports more than clap_entry:", res_fail.stdout)

    def test_check_plugin_zero_args_and_three_part_glibc_versions(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            check_plugin = _stage_script(root, "sdk/sp16-clap/check-plugin.sh")
            plugin_bin = root / "plugin_bin"
            plugin_bin.mkdir()
            self._install_plugin_readelf_stub(plugin_bin)
            plugin = root / "synth.clap"
            plugin.write_bytes(b"\x7fELF")

            for argv in ([], [""]):
                with self.subTest(argv=argv):
                    res = _run(["sh", check_plugin] + argv, env=_env_with_bin(plugin_bin))
                    self.assertEqual(res.returncode, 2)
                    self.assertIn("usage:", res.stderr)
                    self.assertNotIn("unbound", res.stderr.lower())
                    self.assertNotIn("not set", res.stderr.lower())

            for allowed in ("GLIBC_2.13", "GLIBC_2.13.0", "GLIBC_2.4,GLIBC_2.13,GLIBC_2.13.0"):
                with self.subTest(allowed=allowed):
                    res = _run(
                        ["sh", check_plugin, plugin, "--unit"],
                        env=_env_with_bin(plugin_bin, {"MOCK_PLUGIN_GLIBC": allowed}),
                    )
                    self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
                    self.assertIn(f"ok: {plugin}", res.stdout)

            for rejected in ("GLIBC_2.13.1", "GLIBC_2.13.10", "GLIBC_2.14", "GLIBC_3.0"):
                with self.subTest(rejected=rejected):
                    res = _run(
                        ["sh", check_plugin, plugin, "--unit"],
                        env=_env_with_bin(plugin_bin, {"MOCK_PLUGIN_GLIBC": f"GLIBC_2.13,{rejected}"}),
                    )
                    self.assertEqual(res.returncode, 1)
                    self.assertIn("FAIL: needs glibc symbols newer than 2.13:", res.stdout)
                    self.assertIn(rejected, res.stdout)

    def test_sp16_build_root_override_armel_check_and_unit_build(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, armel_script, _, bin_dir, inner_bin = self._stage(tmp)
            unit_script = _stage_script(root, "scripts/unit-build.sh")
            out_root = Path(tmp) / "custom-builds"

            expected_armel = out_root / "livesp16" / "armel-headless"
            _write_exec(expected_armel / "src/app/livesp16", "#!/bin/sh\nexit 0\n")
            _write_exec(expected_armel / "tests/tests_ok", "#!/bin/sh\nexit 0\n")
            res_armel = _run(
                ["bash", armel_script, "--build-only"],
                env=self._base_env(root, bin_dir, inner_bin, {"SP16_BUILD_ROOT": str(out_root)}),
            )
            self.assertEqual(res_armel.returncode, 0, res_armel.stdout + res_armel.stderr)
            dcall = _read_jsonl(root / "docker.jsonl")[-1]
            self.assertEqual(dcall["mounts"].get("/b"), str(expected_armel))
            self.assertEqual(dcall["env"].get("ARMEL_BUILD_DIR"), "/b")
            cmake_calls = _read_jsonl(root / "cmake.jsonl")
            self.assertEqual(
                cmake_calls[0],
                [
                    "--preset",
                    "armel-headless",
                    "-B",
                    str(expected_armel),
                    f"-DAPP_DELIVERABLES_DIR={expected_armel}/deliverables/armel-headless",
                ],
            )
            self.assertEqual(cmake_calls[1], ["--build", str(expected_armel)])
            self.assertEqual(
                [c[-1] for c in _read_jsonl(root / "readelf.jsonl") if "-l" in c],
                [f"{expected_armel}/src/app/livesp16", f"{expected_armel}/tests/tests_ok"],
            )

            livesp16_root = Path(tmp) / "named-builds" / "livesp16"
            res_armel_named = _run(
                ["bash", armel_script, "--build-only"],
                env=self._base_env(
                    root,
                    bin_dir,
                    inner_bin,
                    {"SP16_BUILD_ROOT": f"{livesp16_root}/", "MOCK_DOCKER_SKIP_EXEC": "1"},
                ),
            )
            self.assertEqual(res_armel_named.returncode, 0, res_armel_named.stderr)
            self.assertEqual(_read_jsonl(root / "docker.jsonl")[-1]["mounts"].get("/b"), str(livesp16_root / "armel-headless"))
            self.assertTrue((livesp16_root / "armel-headless").is_dir())

            for log_name in ("docker.jsonl", "cmake.jsonl", "readelf.jsonl"):
                (root / log_name).unlink()

            expected_unit = out_root / "livesp16" / "unit-armel"
            _write_exec(expected_unit / "src/app/livesp16", "#!/bin/sh\nexit 0\n")
            res_unit = _run(
                ["bash", unit_script, "unit-img:v1", "-j2"],
                env=self._base_env(root, bin_dir, inner_bin, {"SP16_BUILD_ROOT": str(out_root)}),
            )
            self.assertEqual(res_unit.returncode, 0, res_unit.stdout + res_unit.stderr)
            udcall = _read_jsonl(root / "docker.jsonl")[-1]
            self.assertEqual(udcall["image"], "unit-img:v1")
            self.assertEqual(udcall["mounts"].get("/b"), str(expected_unit))
            self.assertEqual(udcall["env"].get("UNIT_BUILD_DIR"), "/b")
            self.assertEqual(udcall["env"].get("JOBS"), "-j2")
            ucmake = _read_jsonl(root / "cmake.jsonl")
            self.assertEqual(
                ucmake[0],
                [
                    "--preset",
                    "unit-armel",
                    "-B",
                    str(expected_unit),
                    f"-DAPP_DELIVERABLES_DIR={expected_unit}/deliverables/unit-armel",
                ],
            )
            self.assertEqual(ucmake[1], ["--build", str(expected_unit), "--", "-j2"])
            self.assertEqual(
                [c[-1] for c in _read_jsonl(root / "readelf.jsonl") if "-l" in c],
                [f"{expected_unit}/src/app/livesp16"],
            )

            res_unit_named = _run(
                ["bash", unit_script],
                env=self._base_env(
                    root,
                    bin_dir,
                    inner_bin,
                    {"SP16_BUILD_ROOT": str(livesp16_root), "MOCK_DOCKER_SKIP_EXEC": "1"},
                ),
            )
            self.assertEqual(res_unit_named.returncode, 0, res_unit_named.stderr)
            self.assertEqual(_read_jsonl(root / "docker.jsonl")[-1]["mounts"].get("/b"), str(livesp16_root / "unit-armel"))
            self.assertTrue((livesp16_root / "unit-armel").is_dir())


class TestSmokeBootSh(unittest.TestCase):
    def _stage(self, tmp):
        root = Path(tmp)
        script = _stage_script(root, "scripts/smoke-boot.sh")
        exe = _write_py_exec(
            root / "livesp16-stub",
            """import json, os, shutil, sys
args = sys.argv[1:]
if os.environ.get("MOCK_ARGS_LOG"):
    open(os.environ["MOCK_ARGS_LOG"], "w", encoding="utf-8").write(json.dumps(args))
for arg in args:
    if arg.startswith("--audio_device=file:") and os.environ.get("MOCK_WAV"):
        shutil.copy2(os.environ["MOCK_WAV"], arg.split(":", 1)[1])
sys.exit(int(os.environ.get("MOCK_EXIT", "0")))
""",
        )
        return root, script, exe

    def test_missing_arg_and_exit_code_propagation(self):
        with tempfile.TemporaryDirectory() as tmp:
            _, script, exe = self._stage(tmp)
            res = _run(["bash", script])
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("usage: scripts/smoke-boot.sh", res.stderr)
            self.assertEqual(_run(["bash", script, exe], env=_env_with_bin(tmp, {"MOCK_EXIT": "42"})).returncode, 42)

    def test_valid_wav_and_extra_args(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, script, exe = self._stage(tmp)
            wav = _write_wav(root / "ok.wav", freq=440.0, amp=4096, duration=2.0)
            args_log = root / "args.json"
            res = _run(["bash", script, exe, "--foo=1", "--bar=baz"], env=_env_with_bin(tmp, {"MOCK_WAV": str(wav), "MOCK_ARGS_LOG": str(args_log)}))
            self.assertEqual(res.returncode, 0, res.stderr + res.stdout)
            for tok in ("439.5 Hz", "-18.06 dBFS", "L==R True"):
                self.assertIn(tok, res.stdout)
            argv = json.loads(args_log.read_text(encoding="utf-8"))
            for tok in ("--test_tone=440", "--foo=1", "--bar=baz"):
                self.assertIn(tok, argv)

    def test_wav_failure_modes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, script, exe = self._stage(tmp)
            cases = (
                ("empty_steady", _write_wav(root / "short_slice.wav", duration=0.1), "steady slice empty", True),
                ("silent", _write_wav(root / "silent.wav", amp=0, duration=2.0), "silent audio (peak == 0)", True),
                ("wrong_freq", _write_wav(root / "freq.wav", freq=660.0, amp=4096, duration=2.0), "659.5 Hz", False),
                ("wrong_gain", _write_wav(root / "gain.wav", freq=440.0, amp=16384, duration=2.0), "-6.02 dBFS", False),
                ("short_duration", _write_wav(root / "short.wav", freq=440.0, amp=4096, duration=1.0), "48000 frames", False),
                ("stereo_mismatch", _write_wav(root / "lr.wav", freq=440.0, amp=4096, duration=2.0, stereo_match=False), "L==R False", False),
            )
            for label, wav, expected, in_stderr in cases:
                with self.subTest(case=label):
                    res = _run(["bash", script, exe], env=_env_with_bin(tmp, {"MOCK_WAV": str(wav)}))
                    self.assertEqual(res.returncode, 1)
                    self.assertIn(expected, res.stderr if in_stderr else res.stdout)


class TestEmuSmokeSh(unittest.TestCase):
    @staticmethod
    def _passing_log(main_pcm="ak4458audio,0"):
        return "\n".join([
            "/dev/subucom_spi0.1: reply #1",
            "display X11 800x480",
            f"snd_pcm_open(hw:{main_pcm}, playback) -> null = 0",
            "snd_pcm_open(hw:ak4452audio,0, playback) -> null = 0",
            "input: turn sel 3",
            "input: press usb.stop",
            "input: press pad.4 900",
            "input: release pad.4",
            "input: touch strip 40 (source 3)",
            "input: release strip 90 (source 3)",
            "POWER key: saving, then standby",
            "standby: everything written and checked",
            "the standby receipt exists",
            "audio: stopped after 120 periods, 0 xruns",
            "app: quit (standby)",
            "exit status 76",
        ]) + "\n"

    def _stage(self, tmp):
        root = Path(tmp) / "repo"
        script = _stage_script(root, "scripts/emu-smoke.sh")
        _write_exec(root / "build/unit-armel/src/app/livesp16", "#!/bin/sh\nexit 0\n")
        emu = Path(tmp) / "emu"
        (emu / "shim").mkdir(parents=True)
        (emu / "shim/djsdev.c").write_text("/* stub */\n", encoding="utf-8")
        bin_dir = Path(tmp) / "bin"
        bin_dir.mkdir(parents=True)
        _write_py_exec(
            bin_dir / "docker",
            """import json, os, subprocess, sys
from pathlib import Path
args, mounts, denv, i = sys.argv[1:], {}, {}, 1
while i < len(args):
    tok = args[i]
    if tok == "--rm": i += 1
    elif tok == "-v":
        parts = args[i + 1].split(":"); mounts[parts[1]] = parts[0]; i += 2
    elif tok == "-e":
        k, v = args[i + 1].split("=", 1); denv[k] = v; i += 2
    else: break
image, payload = args[i], args[-1]
open(os.environ["MOCK_DOCKER_LOG"], "a", encoding="utf-8").write(json.dumps({"image": image, "mounts": mounts, "env": denv}) + "\\n")
if os.environ.get("MOCK_EMU_RUN_INNER") == "1":
    sb = Path(os.environ["MOCK_EMU_SANDBOX"])
    for sub in ("out", "tmp", "root/data", "mnt/emmc", "media/usb1", "bootmenu-power"):
        (sb / sub).mkdir(parents=True, exist_ok=True)
    rewritten = (
        payload.replace("/tmp/bootmenu-power", str(sb / "bootmenu-power"))
        .replace("/tmp/.X11-unix/X77", str(sb / "X77"))
        .replace("/root/data", str(sb / "root/data"))
        .replace("/mnt/emmc", str(sb / "mnt/emmc"))
        .replace("/media/usb1", str(sb / "media/usb1"))
        .replace("/out", str(sb / "out"))
        .replace("/emu", mounts["/emu"])
        .replace("/w/build/", mounts["/w"] + "/build/")
        .replace("cd /tmp", f"cd {sb / 'tmp'}")
    )
    cenv = {**os.environ, **denv, "PATH": os.environ["MOCK_INNER_BIN"]}
    sys.exit(subprocess.run(["bash", "-ec", rewritten], env=cenv, timeout=30, check=False).returncode)
out_dir = Path(mounts["/out"]); out_dir.mkdir(parents=True, exist_ok=True)
if os.environ.get("MOCK_EMU_LOG_TEXT") is not None:
    (out_dir / "run.log").write_text(os.environ["MOCK_EMU_LOG_TEXT"], encoding="utf-8")
if os.environ.get("MOCK_EMU_WRITE_SCREEN", "1") == "1":
    (out_dir / "screen.xwd").write_bytes(b"XWD" * 16)
""",
        )
        return root, script, emu, bin_dir

    def test_preflight_validation_errors(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, script, emu, bin_dir = self._stage(tmp)
            env = _env_with_bin(bin_dir, {"MOCK_DOCKER_LOG": str(Path(tmp) / "docker.jsonl")})
            res = _run(["bash", script], env=env)
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("usage: scripts/emu-smoke.sh", res.stderr)
            res = _run(["bash", script, emu], env={**env, "EMU_UNIT": "other"})
            self.assertEqual(res.returncode, 2)
            self.assertIn("EMU_UNIT must be sp16 or djs1000", res.stderr)
            (emu / "shim/djsdev.c").unlink()
            res = _run(["bash", script, emu], env=env)
            self.assertEqual(res.returncode, 1)
            self.assertIn("no shim/djsdev.c", res.stderr)
            (root / "build/unit-armel/src/app/livesp16").unlink()
            res = _run(["bash", script, emu], env=env)
            self.assertEqual(res.returncode, 1)
            self.assertIn("no unit build", res.stderr)

    def test_sp16_and_djs1000_happy_paths_and_log_failures(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, script, emu, bin_dir = self._stage(tmp)
            dlog = Path(tmp) / "docker.jsonl"
            for unit, profile, usb_stop, main_pcm, out_name in (
                ("sp16", "1", "tap 5 6", "ak4458audio,0", "emu-smoke"),
                ("djs1000", "0", "tap 1 0", "ak4452audio,1", "emu-smoke-djs1000"),
            ):
                with self.subTest(unit=unit):
                    env = _env_with_bin(
                        bin_dir,
                        {"EMU_UNIT": unit, "EMU_APP_ARGS": "--audio_inputs=-1 --extra=ok", "MOCK_DOCKER_LOG": str(dlog), "MOCK_EMU_LOG_TEXT": self._passing_log(main_pcm)},
                    )
                    res = _run(["bash", script, emu, "5", "my-emu:1"], env=env)
                    self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
                    self.assertIn("ok    the screen was saved", res.stdout)
                    call = _read_jsonl(dlog)[-1]
                    self.assertEqual((call["image"], call["env"]["UNIT"], call["env"]["PROFILE"], call["env"]["USB_STOP"]), ("my-emu:1", unit, profile, usb_stop))
                    self.assertEqual(call["env"]["APP_ARGS"], "--audio_inputs=-1 --extra=ok")
                    self.assertEqual(Path(call["mounts"]["/out"]), root / "build" / out_name)
            for label, extra, expected in (
                ("no_screen", {"MOCK_EMU_LOG_TEXT": self._passing_log(), "MOCK_EMU_WRITE_SCREEN": "0"}, "FAIL  no screen"),
                ("xruns", {"MOCK_EMU_LOG_TEXT": self._passing_log().replace("0 xruns", "2 xruns")}, "FAIL  the audio loop ran, no xruns"),
                ("extra_exit", {"MOCK_EMU_LOG_TEXT": self._passing_log() + "exit status 0\n"}, "FAIL  exit status 76\nexit status 0"),
            ):
                with self.subTest(case=label):
                    stale_screen = root / "build/emu-smoke/screen.xwd"
                    if stale_screen.exists():
                        stale_screen.unlink()
                    res = _run(["bash", script, emu], env=_env_with_bin(bin_dir, {"MOCK_DOCKER_LOG": str(dlog), **extra}))
                    self.assertEqual(res.returncode, 1)
                    self.assertIn(expected, res.stdout)

    def test_inner_payload_xvfb_missing_non76_exits_and_app_args(self):
        with tempfile.TemporaryDirectory() as tmp:
            _, script, emu, bin_dir = self._stage(tmp)
            dlog, sb, qlog = Path(tmp) / "docker.jsonl", Path(tmp) / "sandbox", Path(tmp) / "qemu_args.json"
            inner_no_xvfb = _build_minimal_bin(Path(tmp) / "inner_no_xvfb", include=("bash",), exclude=("Xvfb",))
            _write_exec(inner_no_xvfb / "chown", "#!/bin/sh\nexit 0\n")
            _write_exec(inner_no_xvfb / "arm-linux-gnueabi-gcc", "#!/bin/sh\nexit 0\n")
            res = _run(
                ["bash", script, emu],
                env=_env_with_bin(bin_dir, {"MOCK_DOCKER_LOG": str(dlog), "MOCK_EMU_RUN_INNER": "1", "MOCK_EMU_SANDBOX": str(sb), "MOCK_INNER_BIN": str(inner_no_xvfb)}),
            )
            self.assertEqual(res.returncode, 1)
            self.assertIn("Rebuild the toolchain image with Xvfb", res.stderr)
            inner_ok = _build_minimal_bin(Path(tmp) / "inner_ok", include=("bash", "seq", "sleep", "kill", "true"))
            _write_exec(inner_ok / "chown", "#!/bin/sh\nexit 0\n")
            _write_exec(inner_ok / "arm-linux-gnueabi-gcc", "#!/bin/sh\nexit 0\n")
            _write_exec(inner_ok / "Xvfb", f"#!/bin/sh\n: > {sb / 'X77'}\nexit 0\n")
            _write_py_exec(
                inner_ok / "qemu-arm",
                'import json, os, sys\nopen(os.environ["MOCK_EMU_QEMU_LOG"], "w").write(json.dumps(sys.argv[1:]))\nsys.exit(int(os.environ["MOCK_EMU_QEMU_RC"]))\n',
            )
            for app_rc, expected_rc in (("0", 1), ("42", 42)):
                with self.subTest(app_rc=app_rc):
                    env = _env_with_bin(
                        bin_dir,
                        {
                            "EMU_APP_ARGS": "--audio_inputs=-1 --extra=ok",
                            "MOCK_DOCKER_LOG": str(dlog),
                            "MOCK_EMU_RUN_INNER": "1",
                            "MOCK_EMU_SANDBOX": str(sb),
                            "MOCK_INNER_BIN": str(inner_ok),
                            "MOCK_EMU_QEMU_LOG": str(qlog),
                            "MOCK_EMU_QEMU_RC": app_rc,
                        },
                    )
                    res = _run(["bash", script, emu], env=env)
                    self.assertEqual(res.returncode, expected_rc)
                    self.assertIn(f"exited with status {app_rc} (expected 76 for standby)", res.stderr)
                    self.assertEqual(json.loads(qlog.read_text(encoding="utf-8"))[-2:], ["--audio_inputs=-1", "--extra=ok"])


class TestCaptureDocsMediaSh(unittest.TestCase):
    def _stage(self, tmp, build_dir="custom-build"):
        root = Path(tmp) / "repo"
        script = _stage_script(root, "scripts/capture-docs-media.sh")
        bin_dir, alt_bin, tools_dir = Path(tmp) / "bin", Path(tmp) / "alt_bin", root / build_dir / "tools"
        for d in (bin_dir, alt_bin, tools_dir):
            d.mkdir(parents=True)
        calls_log, autosave_log = Path(tmp) / "calls.jsonl", Path(tmp) / "autosave.jsonl"

        def _logger_stub(path, tag, extra=""):
            return _write_py_exec(
                path,
                f"import json, os, sys\nfrom pathlib import Path\nopen({str(calls_log)!r}, 'a').write(json.dumps({{'tool': {tag!r}, 'args': sys.argv[1:]}}) + '\\n')\n{extra}",
            )

        _logger_stub(bin_dir / "cmake", "cmake", "rc = int(os.environ.get('MOCK_CMAKE_RC', '0'))\nif rc: sys.exit(rc)\n")
        _write_exec(bin_dir / "python3", "#!/bin/sh\necho 'trap: bare python3 called' >&2\nexit 99\n")
        custom_py = _logger_stub(
            alt_bin / "custom-python",
            "custom-python",
            "m = os.environ.get('MOCK_PY_FAIL_MATCH', '')\nif m and any(m in a for a in sys.argv[1:]): sys.exit(int(os.environ.get('MOCK_PY_FAIL_RC', '1')))\n",
        )
        _logger_stub(
            tools_dir / "sp16live-demo-project",
            "demo-project",
            "data = Path(sys.argv[1])\nopen(os.environ['MOCK_AUTOSAVE_LOG'], 'a').write(json.dumps((data / 'System/autosave/dirty.flag').exists()) + '\\n')\n(data / 'System/autosave').mkdir(parents=True, exist_ok=True)\n",
        )
        _logger_stub(
            tools_dir / "sp16live-media-capture",
            "media-capture",
            "if 'stills.capture' in sys.argv:\n    d = Path(sys.argv[sys.argv.index('--data') + 1]) / 'System/autosave'\n    d.mkdir(parents=True, exist_ok=True)\n    (d / 'dirty.flag').write_text('stale\\n')\n",
        )
        return script, bin_dir, custom_py, calls_log, autosave_log

    def test_full_pipeline_honors_python_sizes_and_resets_autosave(self):
        with tempfile.TemporaryDirectory() as tmp:
            script, bin_dir, custom_py, calls_log, autosave_log = self._stage(tmp)
            env = _env_with_bin(bin_dir, {"BUILD_DIR": "custom-build", "JOBS": "2", "PYTHON": str(custom_py), "MOCK_AUTOSAVE_LOG": str(autosave_log)})
            res = _run(["bash", script], env=env)
            self.assertEqual(res.returncode, 0, res.stderr)
            calls = _read_jsonl(calls_log)
            self.assertEqual(
                [c["tool"] for c in calls],
                ["cmake", "cmake", "custom-python", "demo-project", "media-capture", "demo-project", "media-capture", "custom-python"],
            )
            self.assertIn("2", calls[1]["args"])
            self.assertIn("tools/demo/synth-samples.py", calls[2]["args"][0])
            self.assertIn("1280x768", calls[4]["args"])
            self.assertIn("800x480", calls[6]["args"])
            self.assertIn("tools/media/compose-media.py", calls[7]["args"][0])
            self.assertEqual(_read_jsonl(autosave_log), [False, False])

    def test_skip_build_and_skip_compose(self):
        with tempfile.TemporaryDirectory() as tmp:
            script, bin_dir, custom_py, calls_log, autosave_log = self._stage(tmp)
            env = _env_with_bin(
                bin_dir,
                {"BUILD_DIR": "custom-build", "SKIP_BUILD": "1", "SKIP_COMPOSE": "1", "PYTHON": str(custom_py), "MOCK_AUTOSAVE_LOG": str(autosave_log)},
            )
            res = _run(["bash", script], env=env)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertIn("capture-docs-media: raw frames in custom-build/raw", res.stdout)
            tools = [c["tool"] for c in _read_jsonl(calls_log)]
            self.assertNotIn("cmake", tools)
            self.assertEqual((tools.count("custom-python"), tools.count("media-capture")), (1, 2))
            self.assertEqual(_read_jsonl(autosave_log), [False, False])

    def test_cmake_and_python_failure_propagation(self):
        with tempfile.TemporaryDirectory() as tmp:
            script, bin_dir, custom_py, calls_log, autosave_log = self._stage(tmp)
            base = {"BUILD_DIR": "custom-build", "PYTHON": str(custom_py), "MOCK_AUTOSAVE_LOG": str(autosave_log)}
            res = _run(["bash", script], env=_env_with_bin(bin_dir, {**base, "MOCK_CMAKE_RC": "17"}))
            self.assertEqual(res.returncode, 17)
            self.assertEqual([c["tool"] for c in _read_jsonl(calls_log)], ["cmake"])
            calls_log.unlink()
            res = _run(["bash", script], env=_env_with_bin(bin_dir, {**base, "MOCK_PY_FAIL_MATCH": "synth-samples.py", "MOCK_PY_FAIL_RC": "19"}))
            self.assertEqual(res.returncode, 19)
            self.assertEqual([c["tool"] for c in _read_jsonl(calls_log)], ["cmake", "cmake", "custom-python"])
            calls_log.unlink()
            res = _run(["bash", script], env=_env_with_bin(bin_dir, {**base, "MOCK_PY_FAIL_MATCH": "compose-media.py", "MOCK_PY_FAIL_RC": "23"}))
            self.assertEqual(res.returncode, 23)
            self.assertEqual([c["tool"] for c in _read_jsonl(calls_log)].count("media-capture"), 2)


if __name__ == "__main__":
    unittest.main()
