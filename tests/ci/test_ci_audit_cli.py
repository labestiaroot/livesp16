#!/usr/bin/env python3
"""Forensic CLI and branch-coverage tests for scripts/ci-audit.sh."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

REPO_ROOT = Path(__file__).resolve().parents[2]
CI_AUDIT_SH = REPO_ROOT / "scripts" / "ci-audit.sh"


def write_exec(path: Path, content: str) -> Path:
    """Write an LF-terminated executable script."""
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8", newline="\n")
    path.chmod(0o755)
    return path


def make_minimal_path(target_dir: Path, exclude: set[str], extra_bins: dict[str, str] | None = None) -> str:
    """Create an isolated PATH directory symlinking core tools except excluded ones."""
    tools = [
        "bash", "cat", "dirname", "env", "find", "grep", "python3", "rm",
        "sed", "sh", "sort", "tr", "git",
    ]
    for name in tools:
        if name in exclude:
            continue
        found = shutil.which(name)
        if found:
            link = target_dir / name
            if not link.exists():
                link.symlink_to(found)
    if extra_bins:
        for name, body in extra_bins.items():
            write_exec(target_dir / name, body)
    return str(target_dir)


def run_ci(script: Path, args: list[str], *, env: dict[str, str] | None = None, timeout: int = 20) -> subprocess.CompletedProcess[str]:
    """Run scripts/ci-audit.sh with deterministic env and timeout."""
    return subprocess.run(
        ["bash", str(script), *args],
        env=env,
        capture_output=True,
        text=True,
        timeout=timeout,
        check=False,
    )


def make_temp_repo(root: Path, *, fail_lint_tool: str = "") -> tuple[Path, Path]:
    """Create a temp repository layout mirroring ci-audit.sh dependencies."""
    repo = root / "repo"
    (repo / "scripts").mkdir(parents=True)
    (repo / "toolchain").mkdir(parents=True)
    script = repo / "scripts" / "ci-audit.sh"
    shutil.copy2(CI_AUDIT_SH, script)
    script.chmod(0o755)
    (repo / "toolchain" / "dummy.sh").write_text("#!/bin/sh\nexit 0\n", encoding="utf-8", newline="\n")

    log_file = root / "lint.log"
    tools = [
        "tools/lint/check-deps.py",
        "tools/lint/check-include-cycles.py",
        "tools/lint/lint-specifics.py",
        "tools/lint/rt-lint.py",
        "tools/lint/lint-mvvm.py",
        "tools/lint/check-docs-sync.py",
        "tools/release/test_release_tools.py",
    ]
    for rel in tools:
        p = repo / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        rc = 5 if fail_lint_tool and rel.endswith(fail_lint_tool) else 0
        p.write_text(
            f"from pathlib import Path\nimport sys\nwith open({str(log_file)!r}, 'a', encoding='utf-8') as f: f.write({rel!r} + '\\n')\nsys.exit({rc})\n",
            encoding="utf-8",
            newline="\n",
        )
    return script, log_file


def make_rt_build(build_dir: Path, *, cache_text: str = "", include_audio_lib: bool = True, include_dsp_tu: bool = True, include_exe: bool = False) -> None:
    """Create a fake build tree layout expected by --rt-audit."""
    src = build_dir / "src"
    for mod in ("dsp", "fx", "engine", "plugin", "audio", "midi", "sync", "base"):
        (src / mod).mkdir(parents=True, exist_ok=True)
    for mod in ("dsp", "fx", "engine", "plugin", "audio"):
        (src / mod / f"{mod}.cpp.o").write_bytes(b"OBJ")
    for tu in ("Filters.cpp.o", "Oscillator.cpp.o", "Ramps.cpp.o", "StretchKernels.cpp.o"):
        if not include_dsp_tu and tu == "Ramps.cpp.o":
            continue
        (src / "dsp" / tu).write_bytes(b"DSP")
    for mod in ("dsp", "fx", "engine", "midi", "sync", "audio", "base", "plugin"):
        if not include_audio_lib and mod == "audio":
            continue
        (src / mod / f"libapp_{mod}.a").write_bytes(b"LIB")
    if include_exe:
        (src / "app").mkdir(parents=True, exist_ok=True)
        (src / "app" / "livesp16").write_bytes(b"EXE")
    if cache_text:
        (build_dir / "CMakeCache.txt").write_text(cache_text, encoding="utf-8", newline="\n")


def install_rt_stubs(stubs: Path, *, arm_prefix: bool = False, lto: bool = False, asan: bool = False, forbidden_audio_call: bool = False, ui_leak: bool = False, empty_lib: str = "", legacy_sym: bool = False, objdump_fail: bool = False, nm_fail_lib: str = "", zero_bucket: str = "", missing_lto_member: bool = False, lto_dsp_bad: bool = False) -> None:
    """Install stub nm/gcc-nm/readelf/objdump matching non-LTO and Slim-LTO modes."""
    prefix = "arm-linux-gnueabi-" if arm_prefix else ""
    readelf_body = f"""#!/usr/bin/env bash
if [ "$1" = "-h" ]; then
  echo "Machine: {'ARM' if arm_prefix else 'Advanced Micro Devices X86-64'}"
  exit 0
fi
if [ "$1" = "-S" ]; then
  echo "{'  [1] .gnu.lto_inline' if lto else '  [1] .text'}"
  exit 0
fi
exit 0
"""
    nm_body = f"""#!/usr/bin/env bash
target="${{@: -1}}"
if [ "$1" = "-u" ]; then
  {"echo '                 U __asan_init'" if asan else "echo '                 U memcpy'"}
  exit 0
fi
if [ "$1" = "-uC" ]; then
  {"echo '                 U gui::Widget::draw()'" if ui_leak else "echo '                 U sinf'"}
  exit 0
fi
if [ -n "{nm_fail_lib}" ] && [[ "$target" == *"{nm_fail_lib}" ]]; then
  echo "nm boom" >&2
  exit 1
fi
if [ -n "{empty_lib}" ] && [[ "$target" == *"{empty_lib}" ]]; then
  exit 0
fi
if [[ "$target" == *"libapp_dsp.a" ]] && [ "{1 if lto else 0}" = "1" ]; then
  for tu in Filters.cpp.o Oscillator.cpp.o Ramps.cpp.o StretchKernels.cpp.o; do
    if [ "{1 if missing_lto_member else 0}" = "1" ] && [ "$tu" = "Ramps.cpp.o" ]; then continue; fi
    echo "$tu:"
    if [ "{1 if lto_dsp_bad else 0}" = "1" ] && [ "$tu" = "Filters.cpp.o" ]; then
      echo "                 U malloc"
      echo "                 U XOpenDisplay"
    else
      echo "00000000 T dsp::kernel()"
    fi
  done
  exit 0
fi
if [[ "$target" == *"libapp_base.a" ]] && [ "{1 if legacy_sym else 0}" = "1" ]; then
  echo "00000000 T deck::Legacy::run()"
  exit 0
fi
echo "00000000 T ok_symbol()"
exit 0
"""
    bucket_fns = []
    for name, sig in (
        ("engine", "engine::Engine::process()"),
        ("dsp", "dsp::Osc::step()"),
        ("fx", "fx::Reverb::render()"),
        ("plugin", "plugin::InstanceProcess::process()"),
        ("audio", "audio::Bus<float>::process()"),
    ):
        if name == zero_bucket:
            continue
        extra_line = ""
        if name == "audio" and forbidden_audio_call:
            extra_line = (
                "  10: bl 20 <malloc@plt>\n"
                if lto
                else "  10: R_X86_64_PLT32 malloc\n"
            )
        elif name == "audio" and lto:
            extra_line = "  10: bl 20 <dsp::Filter<float>::reset()>\n"
        bucket_fns.append(f"00000000 <{sig}>:\n{extra_line}  14: ret\n")
    dis_text = "".join(bucket_fns)
    objdump_body = f"""#!/usr/bin/env bash
if [ "{1 if objdump_fail else 0}" = "1" ]; then
  echo "objdump boom" >&2
  exit 1
fi
cat <<'DIS'
{dis_text}DIS
exit 0
"""
    for tool in ("readelf", "nm", "objdump"):
        write_exec(stubs / f"{prefix}{tool}", {"readelf": readelf_body, "nm": nm_body, "objdump": objdump_body}[tool])
        if arm_prefix:
            write_exec(stubs / tool, {"readelf": readelf_body, "nm": nm_body, "objdump": objdump_body}[tool])
    write_exec(stubs / f"{prefix}gcc-nm", nm_body)
    if arm_prefix:
        write_exec(stubs / "gcc-nm", nm_body)


class TestCiAuditCliArgsAndLint(unittest.TestCase):
    """CLI validation and --lint mode tests for scripts/ci-audit.sh."""

    def test_help_unknown_and_arity_errors(self) -> None:
        self.assertEqual(run_ci(CI_AUDIT_SH, []).returncode, 2)
        h = run_ci(CI_AUDIT_SH, ["--help"])
        self.assertEqual(h.returncode, 0)
        self.assertIn("scripts/ci-audit.sh --lint", h.stdout)
        self.assertEqual(run_ci(CI_AUDIT_SH, ["-h"]).returncode, 0)
        self.assertEqual(run_ci(CI_AUDIT_SH, ["--help", "extra"]).returncode, 2)
        self.assertEqual(run_ci(CI_AUDIT_SH, ["--lint", "extra"]).returncode, 2)
        self.assertEqual(run_ci(CI_AUDIT_SH, ["--armel-opt"]).returncode, 2)
        self.assertEqual(run_ci(CI_AUDIT_SH, ["--rt-audit"]).returncode, 2)
        self.assertEqual(run_ci(CI_AUDIT_SH, ["--clang-tidy"]).returncode, 2)
        self.assertEqual(run_ci(CI_AUDIT_SH, ["--all"]).returncode, 2)
        self.assertEqual(run_ci(CI_AUDIT_SH, ["--all", "/tmp", "--bad"]).returncode, 2)
        unk = run_ci(CI_AUDIT_SH, ["--nope"])
        self.assertEqual(unk.returncode, 2)
        self.assertIn("unknown option '--nope'", unk.stderr)

    def test_lint_with_and_without_shellcheck_and_tool_failure(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            script, log = make_temp_repo(root)
            stubs = root / "bin"
            stubs.mkdir()
            sc_log = root / "sc.log"
            write_exec(stubs / "shellcheck", f'#!/usr/bin/env bash\necho "$*" > "{sc_log}"\nexit 0\n')
            res = run_ci(script, ["--lint"], env={**os.environ, "PATH": f"{stubs}:{os.environ['PATH']}"})
            self.assertEqual(res.returncode, 0, res.stderr + res.stdout)
            self.assertIn("--lint PASS", res.stdout)
            self.assertEqual(len(log.read_text(encoding="utf-8").splitlines()), 7)
            self.assertIn("dummy.sh", sc_log.read_text(encoding="utf-8"))

            no_sc_dir = root / "no_sc"
            no_sc_dir.mkdir()
            no_sc_path = make_minimal_path(no_sc_dir, {"shellcheck"})
            warn_res = run_ci(script, ["--lint"], env={"PATH": no_sc_path, "CI_AUDIT_REQUIRE_SHELLCHECK": "0"})
            self.assertEqual(warn_res.returncode, 0, warn_res.stderr)
            self.assertIn("skipping shellcheck", warn_res.stderr)

            req_res = run_ci(script, ["--lint"], env={"PATH": no_sc_path, "CI_AUDIT_REQUIRE_SHELLCHECK": "1"})
            self.assertEqual(req_res.returncode, 1)
            self.assertIn("shellcheck required", req_res.stderr)

            bad_script, _ = make_temp_repo(root / "bad", fail_lint_tool="rt-lint.py")
            fail_res = run_ci(bad_script, ["--lint"], env={"PATH": no_sc_path})
            self.assertEqual(fail_res.returncode, 5)

    def test_lint_fails_when_ci_true_and_shellcheck_missing(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            script, _ = make_temp_repo(root)
            no_sc_dir = root / "no_sc"
            no_sc_dir.mkdir()
            no_sc_path = make_minimal_path(no_sc_dir, {"shellcheck"})

            ci_res = run_ci(script, ["--lint"], env={"PATH": no_sc_path, "CI": "true"})
            self.assertNotEqual(ci_res.returncode, 0)
            self.assertEqual(ci_res.returncode, 1)
            self.assertIn("shellcheck required", ci_res.stderr)
            self.assertIn("CI=true", ci_res.stderr)

            non_ci_res = run_ci(script, ["--lint"], env={"PATH": no_sc_path, "CI": "false"})
            self.assertEqual(non_ci_res.returncode, 0, non_ci_res.stderr)
            self.assertIn("skipping shellcheck", non_ci_res.stderr)


class TestCiAuditArmelOpt(unittest.TestCase):
    """Tests for scripts/ci-audit.sh --armel-opt."""

    def test_armel_opt_validation_pass_and_failures(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self.assertEqual(run_ci(CI_AUDIT_SH, ["--armel-opt", str(root / "missing")]).returncode, 2)

            bdir = root / "build"
            bdir.mkdir()
            miss = run_ci(CI_AUDIT_SH, ["--armel-opt", str(bdir)])
            self.assertEqual(miss.returncode, 1)
            self.assertIn("missing compile_commands.json", miss.stderr)

            db = bdir / "compile_commands.json"
            db.write_text(json.dumps([{"file": "third_party/foo.cpp", "command": "cc -O0 foo.cpp"}]), encoding="utf-8")
            empty = run_ci(CI_AUDIT_SH, ["--armel-opt", str(bdir)])
            self.assertEqual(empty.returncode, 1)
            self.assertIn("no src/ compile_commands entries found", empty.stderr)

            db.write_text(json.dumps([
                {"file": str(REPO_ROOT / "src/a.cpp"), "command": "cc -O0 -O2 -c a.cpp"},
                {"file": "src/b.cpp", "arguments": ["cc", "-O3", "-c", "b.cpp"]},
                {"file": "tests/t.cpp", "command": "cc -O0 -c t.cpp"},
            ]), encoding="utf-8")
            ok = run_ci(CI_AUDIT_SH, ["--armel-opt", str(bdir)])
            self.assertEqual(ok.returncode, 0, ok.stderr)
            self.assertIn("H-4 PASS: all 2 src/ units", ok.stdout)

            db.write_text(json.dumps([
                {"file": "src/a.cpp", "command": "cc -O2 -Os -c a.cpp"},
                {"file": "src/b.cpp", "command": "cc -c b.cpp"},
            ]), encoding="utf-8")
            bad = run_ci(CI_AUDIT_SH, ["--armel-opt", str(bdir)])
            self.assertEqual(bad.returncode, 1)
            self.assertIn("2 unit(s) missing effective -O2/-O3", bad.stderr)


class TestCiAuditRtAudit(unittest.TestCase):
    """Tests for scripts/ci-audit.sh --rt-audit (non-LTO and Slim-LTO)."""

    def test_rt_audit_sanitizers_missing_src_and_missing_tools(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self.assertEqual(run_ci(CI_AUDIT_SH, ["--rt-audit", str(root / "nope")]).returncode, 2)

            b_san = root / "b_san"
            make_rt_build(b_san, cache_text="APP_SANITIZERS:BOOL=ON\n")
            res_san = run_ci(CI_AUDIT_SH, ["--rt-audit", str(b_san)])
            self.assertEqual(res_san.returncode, 1)
            self.assertIn("APP_SANITIZERS=ON", res_san.stderr)

            b_nosrc = root / "b_nosrc"
            b_nosrc.mkdir()
            stubs = root / "bin"
            stubs.mkdir()
            install_rt_stubs(stubs)
            res_ns = run_ci(CI_AUDIT_SH, ["--rt-audit", str(b_nosrc)], env={**os.environ, "PATH": f"{stubs}:{os.environ['PATH']}"})
            self.assertEqual(res_ns.returncode, 1)
            self.assertIn("missing src build output directory", res_ns.stderr)

            no_bu = root / "no_bu"
            no_bu.mkdir()
            min_path = make_minimal_path(no_bu, {"nm", "readelf", "objdump"})
            b_ok = root / "b_ok"
            make_rt_build(b_ok)
            res_nb = run_ci(CI_AUDIT_SH, ["--rt-audit", str(b_ok)], env={"PATH": min_path})
            self.assertEqual(res_nb.returncode, 1)
            self.assertIn("required binutils tool not found", res_nb.stderr)

    def test_rt_audit_non_lto_pass_and_all_failure_classes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            stubs = root / "bin"
            stubs.mkdir()
            bdir = root / "build"
            make_rt_build(bdir)
            env = {**os.environ, "PATH": f"{stubs}:{os.environ['PATH']}"}

            install_rt_stubs(stubs)
            ok = run_ci(CI_AUDIT_SH, ["--rt-audit", str(bdir)], env=env)
            self.assertEqual(ok.returncode, 0, ok.stderr + ok.stdout)
            self.assertIn("app_audio", ok.stdout)
            self.assertIn("ci-audit: --rt-audit PASS (0 violations)", ok.stdout)

            cases = [
                ("asan_obj", {"asan": True}, "__asan_ symbols present"),
                ("audio_forbidden_reloc", {"forbidden_audio_call": True}, "[RT-OBJ:audio::]"),
                ("ui_leak", {"ui_leak": True}, "[PURE-DSP]"),
                ("empty_lib", {"empty_lib": "libapp_audio.a"}, "Empty symbol table"),
                ("legacy_sym", {"legacy_sym": True}, "[LEGACY-SYMBOL]"),
                ("objdump_fail", {"objdump_fail": True}, "objdump failed"),
                ("nm_fail", {"nm_fail_lib": "libapp_midi.a"}, "nm boom"),
                ("zero_bucket", {"zero_bucket": "audio"}, "Bucket 'audio::' matched 0"),
            ]
            for name, kw, expected in cases:
                with self.subTest(case=name):
                    install_rt_stubs(stubs, **kw)
                    res = run_ci(CI_AUDIT_SH, ["--rt-audit", str(bdir)], env=env)
                    self.assertEqual(res.returncode, 1)
                    self.assertIn(expected, res.stderr)

            install_rt_stubs(stubs)
            b_no_audio = root / "b_no_audio"
            make_rt_build(b_no_audio, include_audio_lib=False)
            self.assertIn("libapp_audio.a", run_ci(CI_AUDIT_SH, ["--rt-audit", str(b_no_audio)], env=env).stderr)

            b_no_tu = root / "b_no_tu"
            make_rt_build(b_no_tu, include_dsp_tu=False)
            self.assertIn("Ramps.cpp.o", run_ci(CI_AUDIT_SH, ["--rt-audit", str(b_no_tu)], env=env).stderr)

    def test_rt_audit_slim_lto_arm_pass_and_nested_template_call(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            stubs = root / "bin"
            stubs.mkdir()
            bdir = root / "armel-build"
            make_rt_build(bdir, cache_text="APP_PLATFORM:STRING=imx6\nAPP_LTO:BOOL=ON\n", include_exe=True)
            env = {**os.environ, "PATH": f"{stubs}:{os.environ['PATH']}"}

            install_rt_stubs(stubs, arm_prefix=True, lto=True)
            ok = run_ci(CI_AUDIT_SH, ["--rt-audit", str(bdir)], env=env)
            self.assertEqual(ok.returncode, 0, ok.stderr + ok.stdout)
            self.assertIn("Slim-LTO (arch=arm)", ok.stdout)

            install_rt_stubs(stubs, arm_prefix=True, lto=True, forbidden_audio_call=True)
            bad = run_ci(CI_AUDIT_SH, ["--rt-audit", str(bdir)], env=env)
            self.assertEqual(bad.returncode, 1)
            self.assertIn("[RT-LTO:audio::] audio::Bus<float>::process()", bad.stderr)
            self.assertIn("malloc@plt", bad.stderr)

            install_rt_stubs(stubs, arm_prefix=True, lto=True, missing_lto_member=True, lto_dsp_bad=True)
            bad_dsp = run_ci(CI_AUDIT_SH, ["--rt-audit", str(bdir)], env=env)
            self.assertEqual(bad_dsp.returncode, 1)
            self.assertIn("Missing pure DSP member 'Ramps.cpp.o'", bad_dsp.stderr)
            self.assertIn("references UI/OS symbol", bad_dsp.stderr)


class TestCiAuditClangTidyAndAll(unittest.TestCase):
    """Tests for scripts/ci-audit.sh --clang-tidy and --all."""

    def test_clang_tidy_flags_excludes_changed_only_and_failures(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            script, _ = make_temp_repo(root)
            repo = script.parent.parent
            bdir = root / "build"
            bdir.mkdir()
            stubs = root / "bin"
            stubs.mkdir()

            self.assertEqual(run_ci(script, ["--clang-tidy", str(root / "missing")]).returncode, 2)
            for bad_args in (
                ["--clang-tidy", str(bdir), "--exclude-from"],
                ["--clang-tidy", str(bdir), "--exclude-from", str(root / "nope")],
                ["--clang-tidy", str(bdir), "--exclude-db"],
                ["--clang-tidy", str(bdir), "--exclude-db", str(root / "nope")],
                ["--clang-tidy", str(bdir), "--changed-only"],
                ["--clang-tidy", str(bdir), "--bogus"],
            ):
                self.assertEqual(run_ci(script, bad_args).returncode, 2)

            self.assertIn("missing compile_commands.json", run_ci(script, ["--clang-tidy", str(bdir)]).stderr)

            db = bdir / "compile_commands.json"
            db.write_text(json.dumps([{"file": str(repo / "third_party/x.cpp"), "command": "cc -c x.cpp"}]), encoding="utf-8")
            write_exec(stubs / "clang-tidy", "#!/usr/bin/env bash\nexit 0\n")
            env = {**os.environ, "PATH": f"{stubs}:{os.environ['PATH']}"}
            self.assertIn("no src/ translation units found", run_ci(script, ["--clang-tidy", str(bdir)], env=env).stderr)

            min_no_ct = root / "no_ct"
            min_no_ct.mkdir()
            no_ct_path = make_minimal_path(min_no_ct, {"clang-tidy"})
            self.assertIn("clang-tidy not found", run_ci(script, ["--clang-tidy", str(bdir)], env={"PATH": no_ct_path}).stderr)

            tu_dsp = repo / "src" / "dsp" / "Osc.cpp"
            tu_eng = repo / "src" / "engine" / "Eng.cpp"
            tu_dsp.parent.mkdir(parents=True)
            tu_eng.parent.mkdir(parents=True)
            tu_dsp.write_text("int a;\n", encoding="utf-8")
            tu_eng.write_text("int b;\n", encoding="utf-8")
            db.write_text(json.dumps([
                {"file": str(tu_dsp), "command": "cc -c Osc.cpp"},
                {"file": str(tu_eng), "command": "cc -c Eng.cpp"},
            ]), encoding="utf-8")

            ok = run_ci(script, ["--clang-tidy", str(bdir)], env=env)
            self.assertEqual(ok.returncode, 0, ok.stderr + ok.stdout)
            self.assertIn("PASS (2/2 clean)", ok.stdout)

            excl = root / "excl.txt"
            excl.write_text("# comment\n./src/engine/\n", encoding="utf-8")
            ok_ex = run_ci(script, ["--clang-tidy", str(bdir), "--exclude-from", str(excl)], env=env)
            self.assertEqual(ok_ex.returncode, 0, ok_ex.stderr)
            self.assertIn("excluded 1 via --exclude-from", ok_ex.stdout)

            excl_all = root / "excl_all.txt"
            excl_all.write_text("src/\n", encoding="utf-8")
            self.assertEqual(run_ci(script, ["--clang-tidy", str(bdir), "--exclude-from", str(excl_all)], env=env).returncode, 1)

            excl_db = root / "covered.json"
            excl_db.write_text(json.dumps([{"file": str(tu_dsp), "command": "cc -c Osc.cpp"}]), encoding="utf-8")
            ok_edb = run_ci(script, ["--clang-tidy", str(bdir), "--exclude-db", str(excl_db)], env=env)
            self.assertEqual(ok_edb.returncode, 0, ok_edb.stderr)
            self.assertIn("skipped 1 already in --exclude-db", ok_edb.stdout)

            excl_db_all = root / "covered_all.json"
            excl_db_all.write_text(db.read_text(encoding="utf-8"), encoding="utf-8")
            ok_edb0 = run_ci(script, ["--clang-tidy", str(bdir), "--exclude-db", str(excl_db_all)], env=env)
            self.assertEqual(ok_edb0.returncode, 0, ok_edb0.stderr)
            self.assertIn("PASS (0/0 clean", ok_edb0.stdout)

            write_exec(
                stubs / "git",
                """#!/usr/bin/env bash
if [ "${FAKE_GIT_MODE:-}" = "fail" ]; then exit 128; fi
printf '%s\\n' "${FAKE_GIT_CHANGED:-}"
exit 0
""",
            )
            cases = [
                ("fail", "", "unresolved base ref, full sweep"),
                ("ok", "src/dsp/.clang-tidy", "full sweep (global config change)"),
                ("ok", "src/engine/.clang-tidy", "full sweep (global config change)"),
                ("ok", "src/fx/.clang-tidy", "full sweep (global config change)"),
                ("ok", "src/midi/.clang-tidy", "full sweep (global config change)"),
                ("ok", "src/base/Common.h", "src/base/ header change"),
                ("ok", "src/dsp/Osc.h", "1 changed TU(s)"),
                ("ok", "src/engine/Eng.cpp", "1 changed TU(s)"),
                ("ok", "docs/README.md", "PASS (0 changed TUs)"),
            ]
            for git_mode, changed, expected in cases:
                with self.subTest(changed=changed or git_mode):
                    res = run_ci(script, ["--clang-tidy", str(bdir), "--changed-only", "origin/main"], env={**env, "FAKE_GIT_MODE": git_mode, "FAKE_GIT_CHANGED": changed})
                    self.assertEqual(res.returncode, 0, res.stderr + res.stdout)
                    self.assertIn(expected, res.stdout)

            write_exec(stubs / "clang-tidy", '#!/usr/bin/env bash\necho "lint err on ${@: -1}"\nexit 1\n')
            ff = run_ci(script, ["--clang-tidy", str(bdir)], env=env)
            self.assertEqual(ff.returncode, 1)
            self.assertIn("clang-tidy FAIL on", ff.stderr)

            kg = run_ci(script, ["--clang-tidy", str(bdir), "--keep-going"], env=env)
            self.assertEqual(kg.returncode, 1)
            self.assertIn("2/2 file(s) with findings", kg.stderr)

    def test_all_mode_runs_suite_and_gates_armel_opt_on_imx6_release(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            script, _ = make_temp_repo(root)
            repo = script.parent.parent
            stubs = root / "bin"
            stubs.mkdir()
            install_rt_stubs(stubs)
            write_exec(stubs / "clang-tidy", "#!/usr/bin/env bash\nexit 0\n")
            write_exec(stubs / "shellcheck", "#!/usr/bin/env bash\nexit 0\n")

            b_host = root / "b_host"
            make_rt_build(b_host, cache_text="APP_PLATFORM:STRING=headless\nCMAKE_BUILD_TYPE:STRING=Debug\n")
            tu = repo / "src" / "a.cpp"
            tu.parent.mkdir(parents=True)
            tu.write_text("int a;\n", encoding="utf-8")
            (b_host / "compile_commands.json").write_text(json.dumps([{"file": str(tu), "command": "cc -O0 -c a.cpp"}]), encoding="utf-8")
            env = {**os.environ, "PATH": f"{stubs}:{os.environ['PATH']}"}
            res_host = run_ci(script, ["--all", str(b_host), "--keep-going"], env=env)
            self.assertEqual(res_host.returncode, 0, res_host.stderr + res_host.stdout)
            self.assertNotIn("--armel-opt", res_host.stdout)
            self.assertIn("keep-going=1", res_host.stdout)

            install_rt_stubs(stubs, arm_prefix=True)
            b_imx = root / "b_imx"
            make_rt_build(b_imx, cache_text="APP_PLATFORM:STRING=imx6\nCMAKE_BUILD_TYPE:STRING=Release\n")
            (b_imx / "compile_commands.json").write_text(json.dumps([{"file": str(tu), "command": "cc -O2 -c a.cpp"}]), encoding="utf-8")
            res_imx = run_ci(script, ["--all", str(b_imx)], env=env)
            self.assertEqual(res_imx.returncode, 0, res_imx.stderr + res_imx.stdout)
            self.assertIn("--armel-opt", res_imx.stdout)
            self.assertIn("H-4 PASS", res_imx.stdout)


if __name__ == "__main__":
    unittest.main()
