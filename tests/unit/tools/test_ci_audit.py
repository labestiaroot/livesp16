#!/usr/bin/env python3
"""Forensic unit tests for the hybrid CI/CD infrastructure (SPEC-E1A-01..10, SPEC-E1B-08..13).

Covers:
  - scripts/ci-audit.sh hygiene, syntax, CLI validation, --lint, --armel-opt, --rt-audit
  - scripts/ci-audit.sh --clang-tidy --exclude-from / --exclude-db / --keep-going / --changed-only
  - --changed-only delta selection: single TU, module header fan-out, full-sweep fallbacks, docs-only
  - 2-tier .clang-tidy YAML configuration hierarchy
  - CMakePresets.json (headless-tsan, headless-relsan)
  - CMakeLists.txt APP_TSAN / APP_SANITIZERS FATAL_ERROR configure guards
  - .github/workflows/ci.yml and release.yml structural, timeout, blocking & env-binding invariants
  - Removal of .github/clang-tidy-wave2-excludes.txt and full clang-tidy blocking promotion (Wave 2B)
  - Clean-room INV-FW-03 hygiene across the CI/CD tooling artifacts
"""

from __future__ import annotations

import json
import os
import pathlib
import platform
import re
import shutil
import subprocess
import tempfile
import unittest

try:
    import yaml  # type: ignore[import-untyped]
except ImportError:  # pragma: no cover - fallback when pyyaml is absent
    yaml = None  # type: ignore[assignment]


REPO_ROOT = pathlib.Path(
    os.environ.get("APP_SOURCE_DIR", pathlib.Path(__file__).resolve().parents[3])
).resolve()
CI_AUDIT = REPO_ROOT / "scripts" / "ci-audit.sh"
CMAKE_PRESETS = REPO_ROOT / "CMakePresets.json"
CI_YML = REPO_ROOT / ".github" / "workflows" / "ci.yml"
RELEASE_YML = REPO_ROOT / ".github" / "workflows" / "release.yml"
CLANG_TIDY_ROOT = REPO_ROOT / ".clang-tidy"
CLANG_TIDY_WAVE2_EXCLUDES = REPO_ROOT / ".github" / "clang-tidy-wave2-excludes.txt"
CLANG_TIDY_RT_MODULES = ("dsp", "engine", "fx", "midi")


def run_cmd(
    cmd: list[str], cwd: pathlib.Path | None = None, env: dict[str, str] | None = None
) -> subprocess.CompletedProcess[str]:
    merged_env = os.environ.copy()
    if env:
        merged_env.update(env)
    return subprocess.run(
        cmd,
        cwd=str(cwd or REPO_ROOT),
        env=merged_env,
        capture_output=True,
        text=True,
        errors="replace",
        check=False,
    )


def find_host_cxx() -> str | None:
    for candidate in ("g++", "clang++", "c++"):
        found = shutil.which(candidate)
        if found:
            return found
    return None


def parse_simple_clang_tidy_yaml(text: str) -> dict[str, object]:
    """Minimal key parser used only if PyYAML is not installed."""
    if yaml is not None:
        loaded = yaml.safe_load(text)
        assert isinstance(loaded, dict)
        return loaded
    result: dict[str, object] = {}
    for line in text.splitlines():
        stripped = line.strip()
        if not stripped or stripped in ("---", "...") or stripped.startswith("#"):
            continue
        if ":" in stripped and not stripped.startswith("-"):
            key, val = stripped.split(":", 1)
            val = val.strip().strip("'\"")
            if val.lower() == "true":
                result[key.strip()] = True
            elif val.lower() == "false":
                result[key.strip()] = False
            else:
                result[key.strip()] = val
    return result


class CiAuditScriptTests(unittest.TestCase):
    def test_script_hygiene_and_bash_syntax(self) -> None:
        self.assertTrue(CI_AUDIT.is_file(), f"Missing {CI_AUDIT}")
        raw = CI_AUDIT.read_bytes()
        self.assertNotIn(b"\r", raw, "scripts/ci-audit.sh must use LF line endings")
        self.assertTrue(os.access(CI_AUDIT, os.X_OK), "scripts/ci-audit.sh must be executable")
        text = raw.decode("utf-8")
        self.assertIn("set -euo pipefail", text)

        # Verify no freesp16/deck:: path or project references in comments/headers.
        # Note: lines checking compiled ELFs for legacy symbol leakage intentionally match those tokens.
        for lineno, line in enumerate(text.splitlines(), 1):
            stripped = line.strip()
            if stripped.startswith("#"):
                self.assertNotIn("freesp16", stripped.lower(), f"Comment line {lineno} mentions freesp16")
                self.assertNotIn("deck::", stripped, f"Comment line {lineno} mentions deck::")

        if shutil.which("bash"):
            res = run_cmd(["bash", "-n", str(CI_AUDIT)])
            self.assertEqual(res.returncode, 0, f"bash -n failed: {res.stderr}")

    def test_help_exits_zero(self) -> None:
        res = run_cmd([str(CI_AUDIT), "--help"])
        self.assertEqual(
            res.returncode,
            0,
            f"ci-audit.sh --help must exit 0 (got {res.returncode}): {res.stdout}{res.stderr}",
        )
        self.assertIn("Usage:", res.stdout + res.stderr)

    def test_cli_rejects_unknown_flags_and_bad_arity(self) -> None:
        for argv in (
            [],
            ["--unknown-flag"],
            ["--lint", "extra"],
            ["--armel-opt"],
            ["--armel-opt", "/nonexistent/build_dir"],
            ["--rt-audit"],
            ["--rt-audit", "/nonexistent/build_dir"],
            ["--clang-tidy", "/nonexistent/build_dir", "--invalid-subflag"],
            ["--all", "/nonexistent/build_dir", "--invalid-subflag"],
        ):
            res = run_cmd([str(CI_AUDIT), *argv])
            self.assertNotEqual(res.returncode, 0, f"Expected failure for args {argv}")

    def test_lint_passes_on_repo(self) -> None:
        env = {"CI_AUDIT_REQUIRE_SHELLCHECK": "0"} if shutil.which("shellcheck") is None else None
        res = run_cmd([str(CI_AUDIT), "--lint"], env=env)
        self.assertEqual(res.returncode, 0, f"--lint failed:\n{res.stdout}\n{res.stderr}")
        self.assertIn("ci-audit: --lint PASS", res.stdout)

    def test_armel_opt_positive_and_negative_fixtures(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            bdir = pathlib.Path(tmp)
            db = bdir / "compile_commands.json"

            # Missing compile_commands.json -> non-zero
            missing = run_cmd([str(CI_AUDIT), "--armel-opt", str(bdir)])
            self.assertNotEqual(missing.returncode, 0)

            # Empty src/ entries (only tests/ and third_party/) -> non-zero
            db.write_text(
                json.dumps(
                    [
                        {
                            "directory": str(bdir),
                            "command": "g++ -O0 -c tests/foo.cpp -o foo.o",
                            "file": str(REPO_ROOT / "tests" / "foo.cpp"),
                        },
                        {
                            "directory": str(bdir),
                            "command": "cc -O0 -c third_party/zlib/z.c -o z.o",
                            "file": str(REPO_ROOT / "third_party" / "zlib" / "z.c"),
                        },
                    ]
                ),
                encoding="utf-8",
            )
            empty_src = run_cmd([str(CI_AUDIT), "--armel-opt", str(bdir)])
            self.assertNotEqual(empty_src.returncode, 0, "Empty src/ entries must fail --armel-opt")

            # Valid -O2 and -O3 on src/, even when tests/ has -O0 -> exit 0
            db.write_text(
                json.dumps(
                    [
                        {
                            "directory": str(bdir),
                            "command": "arm-linux-gnueabi-g++ -O2 -Wall -c src/dsp/Filters.cpp -o Filters.cpp.o",
                            "file": str(REPO_ROOT / "src" / "dsp" / "Filters.cpp"),
                        },
                        {
                            "directory": str(bdir),
                            "arguments": [
                                "arm-linux-gnueabi-g++",
                                "-O2",
                                "-O3",
                                "-c",
                                str(REPO_ROOT / "src" / "engine" / "Engine.cpp"),
                            ],
                            "file": str(REPO_ROOT / "src" / "engine" / "Engine.cpp"),
                        },
                        {
                            "directory": str(bdir),
                            "command": "arm-linux-gnueabi-g++ -O0 -c tests/unit/test_foo.cpp -o test_foo.o",
                            "file": str(REPO_ROOT / "tests" / "unit" / "test_foo.cpp"),
                        },
                    ]
                ),
                encoding="utf-8",
            )
            ok = run_cmd([str(CI_AUDIT), "--armel-opt", str(bdir)])
            self.assertEqual(ok.returncode, 0, f"Expected --armel-opt PASS:\n{ok.stdout}\n{ok.stderr}")
            self.assertIn("H-4 PASS", ok.stdout)

            # Negative cases: -O0, -O1, -Os, -O2 overridden by -O0, missing -O*
            for bad_flags in ("-O0", "-O1", "-Os", "-O2 -O0", "-Wall"):
                db.write_text(
                    json.dumps(
                        [
                            {
                                "directory": str(bdir),
                                "command": f"arm-linux-gnueabi-g++ {bad_flags} -c src/dsp/Filters.cpp -o Filters.cpp.o",
                                "file": str(REPO_ROOT / "src" / "dsp" / "Filters.cpp"),
                            }
                        ]
                    ),
                    encoding="utf-8",
                )
                bad = run_cmd([str(CI_AUDIT), "--armel-opt", str(bdir)])
                self.assertNotEqual(bad.returncode, 0, f"Expected --armel-opt FAIL for flags '{bad_flags}'")

    def test_rt_audit_refuses_asan_cache(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            bdir = pathlib.Path(tmp)
            (bdir / "CMakeCache.txt").write_text("APP_SANITIZERS:BOOL=ON\n", encoding="utf-8")
            (bdir / "src").mkdir()
            res = run_cmd([str(CI_AUDIT), "--rt-audit", str(bdir)])
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("ASan-instrumented", res.stderr)

    def test_rt_audit_synthetic_elf_pass_and_leak_detection(self) -> None:
        cxx = find_host_cxx()
        ar = shutil.which("ar")
        if not (cxx and ar and shutil.which("nm") and shutil.which("readelf") and shutil.which("objdump")):
            self.skipTest("host C++ compiler / binutils not available in PATH")

        def compile_obj(src_code: str, cpp_path: pathlib.Path, obj_path: pathlib.Path) -> None:
            cpp_path.parent.mkdir(parents=True, exist_ok=True)
            obj_path.parent.mkdir(parents=True, exist_ok=True)
            cpp_path.write_text(src_code, encoding="utf-8")
            res = run_cmd([cxx, "-O2", "-c", str(cpp_path), "-o", str(obj_path)])
            self.assertEqual(res.returncode, 0, f"compile failed for {cpp_path}: {res.stderr}")

        def make_archive(objs: list[pathlib.Path], archive: pathlib.Path) -> None:
            archive.parent.mkdir(parents=True, exist_ok=True)
            if archive.exists():
                archive.unlink()
            res = run_cmd([ar, "rcs", str(archive), *[str(o) for o in objs]])
            self.assertEqual(res.returncode, 0, f"ar failed for {archive}: {res.stderr}")

        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            src_tmp = root / "inputs"
            bdir = root / "build"
            bdir.mkdir(parents=True, exist_ok=True)
            src_build = bdir / "src"
            (bdir / "CMakeCache.txt").write_text(
                "APP_PLATFORM:STRING=linux\nCMAKE_BUILD_TYPE:STRING=Release\nAPP_SANITIZERS:BOOL=OFF\n",
                encoding="utf-8",
            )

            # Build clean pure DSP kernels + 6 UI-isolated RT libs + plugin + base + main exe
            dsp_objs = []
            for name, fn_name in (
                ("Filters.cpp", "process"),
                ("Oscillator.cpp", "render"),
                ("Ramps.cpp", "step"),
                ("StretchKernels.cpp", "apply"),
            ):
                obj = src_build / "dsp" / (name + ".o")
                compile_obj(
                    f"namespace dsp {{ struct K_{fn_name} {{ __attribute__((noinline)) float {fn_name}(float x); }}; "
                    f"float K_{fn_name}::{fn_name}(float x) {{ return x * 0.5f; }} }}\n"
                    f"float call_{fn_name}(float x) {{ dsp::K_{fn_name} k; return k.{fn_name}(x); }}\n",
                    src_tmp / name,
                    obj,
                )
                dsp_objs.append(obj)
            make_archive(dsp_objs, src_build / "dsp" / "libapp_dsp.a")

            fx_obj = src_build / "fx" / "FxProcessor.cpp.o"
            compile_obj(
                "namespace fx { struct FxProcessor { __attribute__((noinline)) float process(float x); }; "
                "float FxProcessor::process(float x) { return x + 1.0f; } }\n"
                "float call_fx(float x) { fx::FxProcessor p; return p.process(x); }\n",
                src_tmp / "FxProcessor.cpp",
                fx_obj,
            )
            make_archive([fx_obj], src_build / "fx" / "libapp_fx.a")

            eng_obj = src_build / "engine" / "Engine.cpp.o"
            compile_obj(
                "namespace engine { struct Engine { __attribute__((noinline)) float processBlock(float x); }; "
                "float Engine::processBlock(float x) { return x * 2.0f; } }\n"
                "float call_eng(float x) { engine::Engine e; return e.processBlock(x); }\n",
                src_tmp / "Engine.cpp",
                eng_obj,
            )
            make_archive([eng_obj], src_build / "engine" / "libapp_engine.a")

            plug_obj = src_build / "plugin" / "PluginEffect.cpp.o"
            compile_obj(
                "namespace plugin { struct PluginEffect { __attribute__((noinline)) float process(float x); }; "
                "float PluginEffect::process(float x) { return x; } }\n"
                "float call_plug(float x) { plugin::PluginEffect p; return p.process(x); }\n",
                src_tmp / "PluginEffect.cpp",
                plug_obj,
            )
            make_archive([plug_obj], src_build / "plugin" / "libapp_plugin.a")

            midi_obj = src_build / "midi" / "Midi.cpp.o"
            compile_obj("namespace midi { int poll() { return 0; } }\n", src_tmp / "Midi.cpp", midi_obj)
            make_archive([midi_obj], src_build / "midi" / "libapp_midi.a")

            sync_obj = src_build / "sync" / "Sync.cpp.o"
            compile_obj("namespace sync { int tick() { return 1; } }\n", src_tmp / "Sync.cpp", sync_obj)
            make_archive([sync_obj], src_build / "sync" / "libapp_sync.a")

            audio_obj = src_build / "audio" / "Audio.cpp.o"
            compile_obj(
                "namespace audio { struct Audio { __attribute__((noinline)) float processBlock(float x); }; "
                "float Audio::processBlock(float x) { return x; } }\n"
                "float call_audio(float x) { audio::Audio a; return a.processBlock(x); }\n",
                src_tmp / "Audio.cpp",
                audio_obj,
            )
            make_archive([audio_obj], src_build / "audio" / "libapp_audio.a")

            base_obj = src_build / "base" / "Base.cpp.o"
            compile_obj("namespace base { int ok() { return 1; } }\n", src_tmp / "Base.cpp", base_obj)
            make_archive([base_obj], src_build / "base" / "libapp_base.a")

            app_cpp = src_tmp / "main.cpp"
            app_cpp.write_text(
                "float call_process(float); float call_render(float); float call_step(float); "
                "float call_apply(float); float call_fx(float); float call_eng(float); "
                "float call_plug(float); float call_audio(float);\n"
                "int main() { return (int)(call_process(1) + call_render(1) + call_step(1) + "
                "call_apply(1) + call_fx(1) + call_eng(1) + call_plug(1) + call_audio(1)); }\n",
                encoding="utf-8",
            )
            exe = src_build / "app" / "livesp16"
            exe.parent.mkdir(parents=True, exist_ok=True)
            link = run_cmd(
                [
                    cxx,
                    "-O2",
                    str(app_cpp),
                    str(src_build / "dsp" / "libapp_dsp.a"),
                    str(src_build / "fx" / "libapp_fx.a"),
                    str(src_build / "engine" / "libapp_engine.a"),
                    str(src_build / "plugin" / "libapp_plugin.a"),
                    str(src_build / "midi" / "libapp_midi.a"),
                    str(src_build / "sync" / "libapp_sync.a"),
                    str(src_build / "audio" / "libapp_audio.a"),
                    str(src_build / "base" / "libapp_base.a"),
                    "-o",
                    str(exe),
                ]
            )
            self.assertEqual(link.returncode, 0, f"link failed: {link.stderr}")

            # 1. Clean synthetic build must PASS --rt-audit
            clean_res = run_cmd([str(CI_AUDIT), "--rt-audit", str(bdir)])
            self.assertEqual(clean_res.returncode, 0, f"Clean synthetic --rt-audit failed:\n{clean_res.stdout}\n{clean_res.stderr}")
            self.assertIn("0 violations", clean_res.stdout)

            # 2. Inject gui:: leak into libapp_midi.a -> must FAIL
            bad_midi_obj = src_build / "midi" / "Midi.cpp.o"
            compile_obj(
                "namespace gui { void badDraw() {} }\nnamespace midi { void leak() { gui::badDraw(); } }\n",
                src_tmp / "MidiBad.cpp",
                bad_midi_obj,
            )
            make_archive([bad_midi_obj], src_build / "midi" / "libapp_midi.a")
            leak_gui = run_cmd([str(CI_AUDIT), "--rt-audit", str(bdir)])
            self.assertNotEqual(leak_gui.returncode, 0, "gui:: symbol inside libapp_midi.a must fail --rt-audit")
            self.assertIn("UI-ISOLATION", leak_gui.stderr)

            # Restore clean midi archive
            compile_obj("namespace midi { int poll() { return 0; } }\n", src_tmp / "Midi.cpp", bad_midi_obj)
            make_archive([bad_midi_obj], src_build / "midi" / "libapp_midi.a")

            # 3. EmbeddedAtlas symbol hygiene: livesp16_atlas_0625_* passes, freesp16_atlas_0625_* fails [LEGACY-SYMBOL]
            compile_obj(
                "extern \"C\" {\n"
                "extern const unsigned char livesp16_atlas_0625_begin[4] = {1, 2, 3, 4};\n"
                "extern const unsigned char livesp16_atlas_0625_end[4] = {0, 0, 0, 0};\n"
                "}\n"
                "namespace base { int ok() { return livesp16_atlas_0625_begin[0]; } }\n",
                src_tmp / "BaseLivesp16Atlas.cpp",
                base_obj,
            )
            make_archive([base_obj], src_build / "base" / "libapp_base.a")
            clean_atlas = run_cmd([str(CI_AUDIT), "--rt-audit", str(bdir)])
            self.assertEqual(clean_atlas.returncode, 0, f"livesp16_atlas_0625_* must pass --rt-audit:\n{clean_atlas.stderr}")
            self.assertIn("0 violations", clean_atlas.stdout)

            compile_obj(
                "extern \"C\" {\n"
                "extern const unsigned char freesp16_atlas_0625_begin[4] = {1, 2, 3, 4};\n"
                "}\n"
                "namespace base { int ok() { return freesp16_atlas_0625_begin[0]; } }\n",
                src_tmp / "BaseLegacyAtlas.cpp",
                base_obj,
            )
            make_archive([base_obj], src_build / "base" / "libapp_base.a")
            leak_atlas = run_cmd([str(CI_AUDIT), "--rt-audit", str(bdir)])
            self.assertNotEqual(leak_atlas.returncode, 0, "freesp16_atlas_0625_begin in libapp_base.a must fail --rt-audit")
            self.assertIn("[LEGACY-SYMBOL]", leak_atlas.stderr)
            self.assertIn("freesp16_atlas_0625_begin", leak_atlas.stderr)

            # 4. Inject legacy freesp16 namespace symbol into libapp_base.a -> must FAIL
            compile_obj(
                "namespace freesp16 { int oldFn() { return 42; } }\n",
                src_tmp / "BaseBad.cpp",
                base_obj,
            )
            make_archive([base_obj], src_build / "base" / "libapp_base.a")
            leak_legacy = run_cmd([str(CI_AUDIT), "--rt-audit", str(bdir)])
            self.assertNotEqual(leak_legacy.returncode, 0, "freesp16 symbol in libapp_base.a must fail --rt-audit")
            self.assertIn("LEGACY-SYMBOL", leak_legacy.stderr)

            # Restore clean base archive
            compile_obj("namespace base { int ok() { return 1; } }\n", src_tmp / "Base.cpp", base_obj)
            make_archive([base_obj], src_build / "base" / "libapp_base.a")

            # 5. Inject malloc() into RT hot path dsp::K_process::process -> must FAIL
            compile_obj(
                "#include <cstdlib>\n"
                "extern void sink_ptr(void*);\n"
                "namespace dsp { struct K_process { __attribute__((noinline)) float process(float x); }; "
                "float K_process::process(float x) { void* p = std::malloc(16); sink_ptr(p); return x; } }\n"
                "float call_process(float x) { dsp::K_process k; return k.process(x); }\n",
                src_tmp / "FiltersBad.cpp",
                src_build / "dsp" / "Filters.cpp.o",
            )
            leak_malloc = run_cmd([str(CI_AUDIT), "--rt-audit", str(bdir)])
            self.assertNotEqual(leak_malloc.returncode, 0, "malloc inside dsp::process must fail --rt-audit")

    def test_wave2_excludes_manifest_is_removed(self) -> None:
        """PR-E1B-3: the Wave 2 exclusion manifest is deleted and unreferenced by CI."""
        self.assertFalse(
            CLANG_TIDY_WAVE2_EXCLUDES.exists(),
            f"{CLANG_TIDY_WAVE2_EXCLUDES} must be removed once all 19 modules are clang-tidy clean",
        )
        for wf_path in (CI_YML, RELEASE_YML):
            text = wf_path.read_text(encoding="utf-8")
            self.assertNotIn(
                "clang-tidy-wave2-excludes",
                text,
                f"{wf_path.name} still references the removed Wave 2 exclusion manifest",
            )
        self.assertFalse(
            [p.name for p in CLANG_TIDY_WAVE2_EXCLUDES.parent.glob("*wave2*")],
            "No stale Wave 2 exclusion artifacts may remain under .github/",
        )

    def test_clang_tidy_exclude_from_and_exclude_db_cli(self) -> None:
        if platform.system() != "Linux":
            self.skipTest("ci-audit.sh --clang-tidy CLI tests run on Linux/WSL2")

        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            fake_bin = root / "bin"
            fake_bin.mkdir()
            log_file = root / "invoked.log"
            fake_ct = fake_bin / "clang-tidy"
            fake_ct.write_text(
                "#!/usr/bin/env python3\n"
                "import os, pathlib, sys\n"
                "log = pathlib.Path(os.environ['FAKE_CT_LOG'])\n"
                "with log.open('a', encoding='utf-8') as fh:\n"
                "    fh.write(sys.argv[-1] + '\\n')\n"
                "sys.exit(int(os.environ.get('FAKE_CT_RC', '0')))\n",
                encoding="utf-8",
            )
            fake_ct.chmod(0o755)

            bdir = root / "build_a"
            bdir.mkdir()
            tu_engine = str(REPO_ROOT / "src" / "engine" / "Engine.cpp")
            tu_dsp = str(REPO_ROOT / "src" / "dsp" / "Filters.cpp")
            tu_services = str(REPO_ROOT / "src" / "services" / "ProjectStore.cpp")
            tu_domain = str(REPO_ROOT / "src" / "domain" / "PatternOps.cpp")
            tu_gui = str(REPO_ROOT / "src" / "gui" / "Window.cpp")
            tu_test = str(REPO_ROOT / "tests" / "unit" / "model" / "test_model.cpp")

            def write_db(path: pathlib.Path, files: list[str]) -> None:
                path.write_text(
                    json.dumps(
                        [
                            {
                                "directory": str(path.parent),
                                "command": f"clang++ -std=c++20 -c {f} -o obj.o",
                                "file": f,
                            }
                            for f in files
                        ]
                    ),
                    encoding="utf-8",
                )

            write_db(
                bdir / "compile_commands.json",
                [tu_engine, tu_dsp, tu_services, tu_domain, tu_gui, tu_test],
            )

            env = {
                "PATH": f"{fake_bin}:{os.environ.get('PATH', '')}",
                "FAKE_CT_LOG": str(log_file),
            }

            # 1. Missing --exclude-from / --exclude-db files or bad arity fail non-zero
            for bad_args in (
                ["--clang-tidy", str(bdir), "--exclude-from"],
                ["--clang-tidy", str(bdir), "--exclude-from", str(root / "does-not-exist.txt")],
                ["--clang-tidy", str(bdir), "--exclude-db"],
                ["--clang-tidy", str(bdir), "--exclude-db", str(root / "does-not-exist.json")],
            ):
                bad = run_cmd([str(CI_AUDIT), *bad_args], env=env)
                self.assertNotEqual(bad.returncode, 0, f"Expected non-zero for {bad_args}")

            # 2. --exclude-from skips matching prefixes while ignoring comments and blank lines
            exc_file = root / "excludes.txt"
            exc_file.write_text(
                "# Comment line\n\n  ./src/services/  \n/src/domain/\nsrc/gui/\n",
                encoding="utf-8",
            )
            res = run_cmd([str(CI_AUDIT), "--clang-tidy", str(bdir), "--exclude-from", str(exc_file)], env=env)
            self.assertEqual(res.returncode, 0, f"--exclude-from failed:\n{res.stdout}\n{res.stderr}")
            self.assertIn("excluded 3 via --exclude-from", res.stdout)
            self.assertIn("auditing 2 src/ translation unit(s)", res.stdout)
            invoked = sorted(log_file.read_text(encoding="utf-8").splitlines())
            self.assertEqual(invoked, sorted([tu_engine, tu_dsp]))

            # 3. Filtering out all TUs via --exclude-from alone must fail non-zero
            all_exc = root / "exclude-all.txt"
            all_exc.write_text("src/\n", encoding="utf-8")
            empty_res = run_cmd(
                [str(CI_AUDIT), "--clang-tidy", str(bdir), "--exclude-from", str(all_exc)],
                env=env,
            )
            self.assertNotEqual(empty_res.returncode, 0, "Filtering out all TUs must fail non-zero")
            self.assertIn("no src/ translation units left", empty_res.stderr)

            # 4. --exclude-db deduplicates TUs already present in another compile_commands.json
            other_db = root / "other_compile_commands.json"
            write_db(other_db, [tu_engine, str(REPO_ROOT / "src" / "base" / "Log.cpp")])
            log_file.unlink()
            dedup = run_cmd(
                [
                    str(CI_AUDIT),
                    "--clang-tidy",
                    str(bdir),
                    "--exclude-from",
                    str(exc_file),
                    "--exclude-db",
                    str(other_db),
                ],
                env=env,
            )
            self.assertEqual(dedup.returncode, 0, f"--exclude-db failed:\n{dedup.stdout}\n{dedup.stderr}")
            self.assertIn("excluded 3 via --exclude-from, skipped 1 already in --exclude-db", dedup.stdout)
            self.assertIn("auditing 1 src/ translation unit(s)", dedup.stdout)
            self.assertEqual(log_file.read_text(encoding="utf-8").splitlines(), [tu_dsp])

            # 5. --exclude-db covering all remaining TUs exits 0 cleanly (0/0 clean)
            full_other_db = root / "full_other_compile_commands.json"
            write_db(full_other_db, [tu_engine, tu_dsp])
            log_file.unlink()
            zero_left = run_cmd(
                [
                    str(CI_AUDIT),
                    "--clang-tidy",
                    str(bdir),
                    "--exclude-from",
                    str(exc_file),
                    "--exclude-db",
                    str(full_other_db),
                ],
                env=env,
            )
            self.assertEqual(zero_left.returncode, 0, f"Full --exclude-db dedup failed:\n{zero_left.stdout}\n{zero_left.stderr}")
            self.assertIn("PASS (0/0 clean", zero_left.stdout)
            self.assertFalse(log_file.exists())


class ClangTidyChangedOnlyTests(unittest.TestCase):
    """PR-E1B-3 `--clang-tidy --changed-only <base_ref>` delta selection over ephemeral git repos.

    Each test builds a throwaway repository that mirrors `REPO_ROOT` layout (the audit script is
    copied to `<fixture>/scripts/ci-audit.sh`, so the script resolves the fixture as its repo root),
    commits a base state, then commits exactly one delta and runs the real audit script against a
    synthetic `compile_commands.json` with a logging `clang-tidy` stub on PATH.
    """

    TU_SOURCES = {
        "src/dsp/Filters.cpp": "namespace dsp { int filters() { return 1; } }\n",
        "src/dsp/Oscillator.cpp": "namespace dsp { int oscillator() { return 2; } }\n",
        "src/engine/Engine.cpp": "namespace engine { int engine() { return 3; } }\n",
    }
    SUPPORT_FILES = {
        "src/dsp/Filters.h": "#pragma once\nnamespace dsp { int filters(); }\n",
        "src/base/Log.h": "#pragma once\nnamespace base { int log(); }\n",
        "docs/GUIDE.md": "# Fixture guide\n",
        ".clang-tidy": "---\nChecks: '-*'\nWarningsAsErrors: '*'\n",
        "CMakeLists.txt": "# fixture root\n",
    }

    def setUp(self) -> None:
        if platform.system() != "Linux":
            self.skipTest("--changed-only git fixtures run on Linux/WSL2")
        for tool in ("git", "bash", "python3"):
            if not shutil.which(tool):
                self.skipTest(f"{tool} is required for --changed-only fixtures")

        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = pathlib.Path(self._tmp.name).resolve()

        self.repo = self.root / "repo"
        (self.repo / "scripts").mkdir(parents=True)
        self.script = self.repo / "scripts" / "ci-audit.sh"
        shutil.copy2(CI_AUDIT, self.script)
        self.script.chmod(0o755)

        for rel, content in {**self.TU_SOURCES, **self.SUPPORT_FILES}.items():
            path = self.repo / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(content, encoding="utf-8")

        self._git("init", "-q")
        self._git("config", "user.email", "qa@example.invalid")
        self._git("config", "user.name", "QA Fixture")
        self._git("add", "-A")
        self._git("commit", "-q", "-m", "fixture base")
        self.base_ref = self._git("rev-parse", "HEAD").stdout.strip()
        self.assertRegex(self.base_ref, r"^[0-9a-f]{40}$", "git fixture base ref must be a full SHA")

        self.build = self.root / "build"
        self.build.mkdir()
        self.db = self.build / "compile_commands.json"
        self.db.write_text(
            json.dumps(
                [
                    {
                        "directory": str(self.build),
                        "command": f"clang++ -std=c++20 -c {self.repo / rel} -o obj.o",
                        "file": str(self.repo / rel),
                    }
                    for rel in self.TU_SOURCES
                ]
            ),
            encoding="utf-8",
        )

        fake_bin = self.root / "bin"
        fake_bin.mkdir()
        self.log = self.root / "clang-tidy.log"
        fake_ct = fake_bin / "clang-tidy"
        fake_ct.write_text(
            "#!/usr/bin/env python3\n"
            "import os, pathlib, sys\n"
            "with pathlib.Path(os.environ['FAKE_CT_LOG']).open('a', encoding='utf-8') as fh:\n"
            "    fh.write(sys.argv[-1] + '\\n')\n"
            "sys.exit(0)\n",
            encoding="utf-8",
        )
        fake_ct.chmod(0o755)
        self.env = {
            "PATH": f"{fake_bin}:{os.environ.get('PATH', '')}",
            "FAKE_CT_LOG": str(self.log),
        }

    def _git(self, *args: str) -> subprocess.CompletedProcess[str]:
        res = run_cmd(["git", *args], cwd=self.repo)
        if res.returncode != 0:
            self.fail(f"git {' '.join(args)} failed: {res.stdout}{res.stderr}")
        return res

    def _commit_change(self, rel: str, content: str) -> None:
        """Reset to the base commit, then create exactly one delta commit for `rel`."""
        self._git("reset", "-q", "--hard", self.base_ref)
        target = self.repo / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(content, encoding="utf-8")
        self._git("add", "-A")
        self._git("commit", "-q", "-m", f"change {rel}")

    def _invoked_tus(self) -> list[str]:
        if not self.log.exists():
            return []
        return sorted(self.log.read_text(encoding="utf-8").splitlines())

    def _run_changed_only(self) -> subprocess.CompletedProcess[str]:
        if self.log.exists():
            self.log.unlink()
        return run_cmd(
            ["bash", str(self.script), "--clang-tidy", str(self.build), "--changed-only", self.base_ref],
            env=self.env,
        )

    def _tu(self, rel: str) -> str:
        return str(self.repo / rel)

    def test_single_changed_source_runs_only_that_tu(self) -> None:
        self._commit_change("src/dsp/Filters.cpp", "namespace dsp { int filters() { return 42; } }\n")
        res = self._run_changed_only()
        self.assertEqual(res.returncode, 0, f"--changed-only single TU failed:\n{res.stdout}\n{res.stderr}")
        self.assertIn("auditing 1 src/ translation unit(s)", res.stdout)
        self.assertIn("1 changed TU(s)", res.stdout)
        self.assertIn("ci-audit: --clang-tidy PASS (1/1 clean)", res.stdout)
        self.assertEqual(self._invoked_tus(), [self._tu("src/dsp/Filters.cpp")])

    def test_changed_header_expands_to_full_module(self) -> None:
        self._commit_change(
            "src/dsp/Filters.h",
            "#pragma once\nnamespace dsp { int filters(); int extra(); }\n",
        )
        res = self._run_changed_only()
        self.assertEqual(res.returncode, 0, f"--changed-only header fan-out failed:\n{res.stdout}\n{res.stderr}")
        self.assertIn("auditing 2 src/ translation unit(s)", res.stdout)
        self.assertIn("2 changed TU(s)", res.stdout)
        self.assertEqual(
            self._invoked_tus(),
            sorted([self._tu("src/dsp/Filters.cpp"), self._tu("src/dsp/Oscillator.cpp")]),
        )

    def test_config_and_base_header_changes_trigger_full_sweep(self) -> None:
        cases = (
            (
                ".clang-tidy",
                "---\nChecks: '-*'\nWarningsAsErrors: '*'\nHeaderFilterRegex: 'src/.*'\n",
                "global config change",
            ),
            (
                "src/base/Log.h",
                "#pragma once\nnamespace base { int log(); int extra(); }\n",
                "src/base/ header change",
            ),
        )
        for rel, content, reason in cases:
            with self.subTest(changed=rel):
                self._commit_change(rel, content)
                res = self._run_changed_only()
                self.assertEqual(
                    res.returncode,
                    0,
                    f"--changed-only {rel} full sweep failed:\n{res.stdout}\n{res.stderr}",
                )
                self.assertIn("auditing 3 src/ translation unit(s)", res.stdout)
                self.assertIn(f"full sweep ({reason})", res.stdout)
                self.assertEqual(self._invoked_tus(), sorted(self._tu(r) for r in self.TU_SOURCES))

    def test_docs_only_change_reports_zero_changed_tus(self) -> None:
        self._commit_change("docs/GUIDE.md", "# Fixture guide\n\nDocumentation only.\n")
        res = self._run_changed_only()
        self.assertEqual(res.returncode, 0, f"docs-only --changed-only must exit 0:\n{res.stdout}\n{res.stderr}")
        self.assertIn("ci-audit: --clang-tidy PASS (0 changed TUs)", res.stdout)
        self.assertEqual(self._invoked_tus(), [], "clang-tidy must not run for a docs-only change")

    def test_changed_only_missing_base_ref_exits_2(self) -> None:
        for argv in (
            ["--clang-tidy", str(self.build), "--changed-only"],
            ["--clang-tidy", str(self.build), "--changed-only", ""],
        ):
            with self.subTest(argv=argv):
                res = run_cmd(["bash", str(self.script), *argv], env=self.env)
                self.assertEqual(res.returncode, 2, f"Expected exit 2 for {argv}: {res.stdout}{res.stderr}")
                self.assertIn("--changed-only requires a base git ref", res.stderr)


class ClangTidyConfigTests(unittest.TestCase):
    def test_root_and_rt_tier_clang_tidy_configs(self) -> None:
        self.assertTrue(CLANG_TIDY_ROOT.is_file(), f"Missing {CLANG_TIDY_ROOT}")
        root_text = CLANG_TIDY_ROOT.read_text(encoding="utf-8")
        self.assertNotIn("freesp16", root_text.lower())
        self.assertNotIn("deck::", root_text)

        root_cfg = parse_simple_clang_tidy_yaml(root_text)
        self.assertEqual(root_cfg.get("WarningsAsErrors"), "*")
        self.assertEqual(root_cfg.get("FormatStyle"), "none")

        header_regex = str(root_cfg.get("HeaderFilterRegex", ""))
        self.assertTrue(header_regex, "HeaderFilterRegex must be set in root .clang-tidy")
        compiled = re.compile(header_regex)
        for mod in (
            "base", "hal", "core", "dsp", "fx", "engine", "model", "params",
            "edit", "presets", "midi", "sync", "audio", "plugin", "domain",
            "services", "surface", "viewmodel", "gui", "platform", "app",
        ):
            self.assertRegex(f"src/{mod}/Foo.h", compiled, f"HeaderFilterRegex must match src/{mod}/")
        self.assertIsNone(compiled.search("third_party/clap/include/clap/clap.h"))

        for mod in CLANG_TIDY_RT_MODULES:
            tier2 = REPO_ROOT / "src" / mod / ".clang-tidy"
            self.assertTrue(tier2.is_file(), f"Missing {tier2}")
            t_text = tier2.read_text(encoding="utf-8")
            self.assertNotIn("freesp16", t_text.lower())
            self.assertNotIn("deck::", t_text)
            t_cfg = parse_simple_clang_tidy_yaml(t_text)
            self.assertIs(t_cfg.get("InheritParentConfig"), True, f"{tier2} must set InheritParentConfig: true")
            checks = str(t_cfg.get("Checks", ""))
            self.assertIn("bugprone-narrowing-conversions", checks)
            self.assertIn("clang-analyzer-security.FloatLoopCounter", checks)


class CMakePresetsAndGuardsTests(unittest.TestCase):
    def test_cmake_presets_tsan_and_relsan(self) -> None:
        self.assertTrue(CMAKE_PRESETS.is_file(), f"Missing {CMAKE_PRESETS}")
        data = json.loads(CMAKE_PRESETS.read_text(encoding="utf-8"))

        cfg_map = {p["name"]: p for p in data.get("configurePresets", [])}
        bld_map = {p["name"]: p for p in data.get("buildPresets", [])}
        tst_map = {p["name"]: p for p in data.get("testPresets", [])}

        for preset_name in ("headless-tsan", "headless-relsan"):
            self.assertIn(preset_name, cfg_map, f"Missing configurePreset {preset_name}")
            self.assertIn(preset_name, bld_map, f"Missing buildPreset {preset_name}")
            self.assertIn(preset_name, tst_map, f"Missing testPreset {preset_name}")
            self.assertEqual(bld_map[preset_name].get("configurePreset"), preset_name)
            self.assertEqual(tst_map[preset_name].get("configurePreset"), preset_name)

        tsan_vars = cfg_map["headless-tsan"].get("cacheVariables", {})
        self.assertEqual(tsan_vars.get("APP_PLATFORM"), "headless")
        self.assertEqual(tsan_vars.get("CMAKE_BUILD_TYPE"), "RelWithDebInfo")
        self.assertEqual(tsan_vars.get("APP_TSAN"), "ON")
        self.assertEqual(tsan_vars.get("APP_SANITIZERS"), "OFF")
        self.assertEqual(tsan_vars.get("APP_RT_CHECKS"), "OFF")

        relsan_vars = cfg_map["headless-relsan"].get("cacheVariables", {})
        self.assertEqual(relsan_vars.get("APP_PLATFORM"), "headless")
        self.assertEqual(relsan_vars.get("CMAKE_BUILD_TYPE"), "RelWithDebInfo")
        self.assertEqual(relsan_vars.get("APP_TSAN"), "OFF")
        self.assertEqual(relsan_vars.get("APP_SANITIZERS"), "ON")
        self.assertEqual(relsan_vars.get("APP_RT_CHECKS"), "ON")

    def test_cmake_tsan_and_sanitizer_fatal_error_guards(self) -> None:
        if platform.system() != "Linux":
            self.skipTest("CMake Linux host guards run on Linux/WSL2")
        cmake_bin = shutil.which("cmake")
        ninja_bin = shutil.which("ninja")
        cxx_bin = find_host_cxx()
        if not (cmake_bin and ninja_bin and cxx_bin):
            self.skipTest("cmake / ninja / host C++ compiler required for configure guard test")

        cases = [
            (
                "tsan_with_sanitizers",
                ["-DAPP_PLATFORM=headless", "-DAPP_TSAN=ON", "-DAPP_SANITIZERS=ON"],
                "mutually exclusive",
            ),
            (
                "tsan_with_rt_checks",
                ["-DAPP_PLATFORM=headless", "-DAPP_TSAN=ON", "-DAPP_RT_CHECKS=ON"],
                "mutually exclusive",
            ),
            (
                "tsan_on_imx6",
                ["-DAPP_PLATFORM=imx6", "-DAPP_TSAN=ON"],
                "imx6",
            ),
            (
                "sanitizers_on_imx6",
                ["-DAPP_PLATFORM=imx6", "-DAPP_SANITIZERS=ON"],
                "imx6",
            ),
        ]

        for label, flags, expected_substr in cases:
            with self.subTest(guard=label), tempfile.TemporaryDirectory() as tmp:
                res = run_cmd(
                    [cmake_bin, "-S", str(REPO_ROOT), "-B", tmp, "-G", "Ninja", *flags]
                )
                self.assertNotEqual(
                    res.returncode,
                    0,
                    f"Guard {label} unexpectedly configured successfully!",
                )
                combined = res.stdout + "\n" + res.stderr
                self.assertIn(expected_substr, combined, f"Guard {label} missing '{expected_substr}'")


class WorkflowInvariantsTests(unittest.TestCase):
    def _load_yaml(self, path: pathlib.Path) -> dict:
        self.assertTrue(path.is_file(), f"Missing workflow {path}")
        if yaml is None:
            self.skipTest("PyYAML (python3-yaml) required for workflow YAML AST parsing")
        parsed = yaml.safe_load(path.read_text(encoding="utf-8"))
        self.assertIsInstance(parsed, dict)
        return parsed

    def test_all_jobs_have_bounded_timeout_minutes(self) -> None:
        for wf_path in (CI_YML, RELEASE_YML):
            wf = self._load_yaml(wf_path)
            jobs = wf.get("jobs", {})
            self.assertTrue(jobs, f"{wf_path.name} has no jobs")
            for job_id, job in jobs.items():
                timeout = job.get("timeout-minutes")
                self.assertIsInstance(
                    timeout,
                    int,
                    f"{wf_path.name} job '{job_id}' missing integer timeout-minutes",
                )
                self.assertFalse(isinstance(timeout, bool), f"{wf_path.name} job '{job_id}' bool timeout")
                self.assertGreater(timeout, 0, f"{wf_path.name} job '{job_id}' timeout <= 0")
                self.assertLessEqual(timeout, 120, f"{wf_path.name} job '{job_id}' timeout > 120")

    def test_ci_blocking_gates_and_diagnostic_isolation(self) -> None:
        ci = self._load_yaml(CI_YML)
        jobs = ci["jobs"]

        self.assertEqual(
            ci.get("defaults", {}).get("run", {}).get("shell"),
            "bash",
            "ci.yml must set defaults.run.shell to bash",
        )

        blocking_jobs = (
            "clang-compile-gate",
            "armel-build",
            "armel-qemu",
            "relsan-build",
            "relsan",
            "tsan",
            "clang-tidy",
            "build",
            "lint",
            "bench",
            "sdk",
            "ci-gate",
        )
        for job_id in blocking_jobs:
            self.assertIn(job_id, jobs, f"Missing blocking job '{job_id}' in ci.yml")
            self.assertIsNot(
                jobs[job_id].get("continue-on-error", False),
                True,
                f"Blocking job '{job_id}' must not set continue-on-error: true",
            )
            for step in jobs[job_id].get("steps", []):
                step_name = step.get("name", "")
                self.assertIsNot(
                    step.get("continue-on-error", False),
                    True,
                    f"Blocking job '{job_id}' step '{step_name}' must not set continue-on-error: true",
                )

        # Standalone rt-audit job was folded into build (linux-clang) and bench (linux-release)
        self.assertNotIn("rt-audit", jobs, "Standalone rt-audit job must be removed from ci.yml")

        build_rt_steps = [
            s for s in jobs["build"].get("steps", [])
            if "./scripts/ci-audit.sh --rt-audit build/linux-clang" in str(s.get("run", ""))
        ]
        self.assertEqual(
            len(build_rt_steps),
            1,
            "build job must run './scripts/ci-audit.sh --rt-audit build/linux-clang'",
        )
        self.assertIsNot(build_rt_steps[0].get("continue-on-error", False), True)
        build_rt_uploads = [
            s for s in jobs["build"].get("steps", [])
            if s.get("with", {}).get("name") == "diag-rt-audit-linux-clang"
        ]
        self.assertEqual(len(build_rt_uploads), 1, "build job must upload 'diag-rt-audit-linux-clang'")
        self.assertIn("always()", str(build_rt_uploads[0].get("if", "")))
        self.assertIsNot(build_rt_uploads[0].get("continue-on-error", False), True)

        bench_rt_steps = [
            s for s in jobs["bench"].get("steps", [])
            if "./scripts/ci-audit.sh --rt-audit build/linux-release" in str(s.get("run", ""))
        ]
        self.assertEqual(
            len(bench_rt_steps),
            1,
            "bench job must run './scripts/ci-audit.sh --rt-audit build/linux-release'",
        )
        self.assertIsNot(bench_rt_steps[0].get("continue-on-error", False), True)
        bench_rt_uploads = [
            s for s in jobs["bench"].get("steps", [])
            if s.get("with", {}).get("name") == "diag-rt-audit-linux-release"
        ]
        self.assertEqual(len(bench_rt_uploads), 1, "bench job must upload 'diag-rt-audit-linux-release'")
        self.assertEqual(bench_rt_uploads[0].get("if"), "always()")
        self.assertIsNot(bench_rt_uploads[0].get("continue-on-error", False), True)

        # armel-build RT-audit step must exist and remain strictly blocking
        armel_rt_steps = [
            s for s in jobs["armel-build"].get("steps", [])
            if "ELF RT audit" in s.get("name", "")
        ]
        self.assertEqual(len(armel_rt_steps), 1, "armel-build job must have ELF RT audit step")
        self.assertIsNot(armel_rt_steps[0].get("continue-on-error", False), True)

        # tsan must split timing-sensitive midi/sync tests from parallel ctest sweep
        tsan_run_step = next(
            (s for s in jobs["tsan"].get("steps", []) if s.get("name") == "Run ThreadSanitizer unit tests"),
            None,
        )
        self.assertIsNotNone(tsan_run_step, "tsan job missing 'Run ThreadSanitizer unit tests' step")
        tsan_run_body = str(tsan_run_step.get("run", ""))
        self.assertIn('-LE "^unit:(midi|sync)$"', tsan_run_body)
        self.assertIn('-L "^unit:(midi|sync)$"', tsan_run_body)

        build_presets = jobs["build"]["strategy"]["matrix"]["preset"]
        self.assertEqual(build_presets, ["linux-gcc", "linux-clang", "headless"])
        ubsan_steps = [
            s for s in jobs["build"]["steps"]
            if "halt_on_error=1" in str(s.get("env", {}).get("UBSAN_OPTIONS", ""))
        ]
        self.assertGreaterEqual(len(ubsan_steps), 2, "build job must set UBSAN_OPTIONS with halt_on_error=1")

        self.assertEqual(
            sorted(jobs["publish-nightly"].get("needs")),
            sorted(["lint", "armel-build"]),
            "publish-nightly must gate only on lint and armel-build (full matrix is gated by ci-gate on PRs and daily schedule)",
        )
        self.assertEqual(len(jobs["publish-nightly"].get("needs", [])), 2)

        # Artifact uploads remain active on always() for promoted + diagnostic jobs
        artifact_jobs = {
            "tsan": "diag-tsan",
            "clang-tidy": "diag-clang-tidy",
            "relsan": "relsan-log-shard-${{ matrix.shard }}",
        }
        for job_id, artifact_name in artifact_jobs.items():
            self.assertIn(job_id, jobs, f"Missing job '{job_id}' in ci.yml")
            job = jobs[job_id]
            uploads = [
                s for s in job.get("steps", [])
                if s.get("with", {}).get("name") == artifact_name
            ]
            self.assertEqual(len(uploads), 1, f"Job '{job_id}' must upload '{artifact_name}'")
            self.assertEqual(uploads[0].get("if"), "always()")

        # PR-E1B-3 (Wave 2B): clang-tidy is one unified blocking sweep -- no exclusion manifest,
        # no --keep-going, no Wave 2 diagnostic step.
        ct_job = jobs["clang-tidy"]
        self.assertEqual(ct_job.get("name"), "clang-tidy")
        self.assertIsNot(
            ct_job.get("continue-on-error", False),
            True,
            "clang-tidy job must be strictly blocking (no continue-on-error)",
        )
        ct_steps = ct_job.get("steps", [])
        for step in ct_steps:
            step_label = str(step.get("name", ""))
            self.assertIsNot(
                step.get("continue-on-error", False),
                True,
                f"clang-tidy step '{step_label}' must not set continue-on-error: true",
            )
            run_body = str(step.get("run", ""))
            self.assertNotIn("--keep-going", run_body, f"clang-tidy step '{step_label}' must not use --keep-going")
            self.assertNotIn(
                "clang-tidy-wave2-excludes",
                run_body,
                f"clang-tidy step '{step_label}' must not reference the removed Wave 2 manifest",
            )
            self.assertNotIn("--exclude-from", run_body, f"clang-tidy step '{step_label}' must not exclude modules")

        self.assertFalse(
            [s for s in ct_steps if "Wave 2" in str(s.get("name", ""))],
            "PR-E1B-3 deletes the Wave 2 diagnostic clang-tidy step",
        )

        # --changed-only needs the full history to resolve origin/<base_ref>
        self.assertEqual(
            ct_steps[0].get("with", {}).get("fetch-depth"),
            0,
            "clang-tidy job must fetch full history for --changed-only base ref resolution",
        )

        sweep_steps = [s for s in ct_steps if "./scripts/ci-audit.sh --clang-tidy" in str(s.get("run", ""))]
        self.assertEqual(
            len(sweep_steps),
            1,
            "clang-tidy job must run exactly one unified blocking sweep step",
        )
        sweep_step = sweep_steps[0]
        sweep_run = str(sweep_step.get("run", ""))
        self.assertIn(
            './scripts/ci-audit.sh --clang-tidy build/linux-clang --changed-only "origin/${BASE_REF}"',
            sweep_run,
            "PR clang-tidy must delta-audit linux-clang against origin/<base_ref>",
        )
        self.assertIn(
            './scripts/ci-audit.sh --clang-tidy build/headless --changed-only "origin/${BASE_REF}"',
            sweep_run,
            "PR clang-tidy must delta-audit headless against origin/<base_ref>",
        )
        self.assertIn("./scripts/ci-audit.sh --clang-tidy build/linux-clang 2>&1", sweep_run)
        self.assertIn("./scripts/ci-audit.sh --clang-tidy build/headless", sweep_run)
        self.assertIn("--exclude-db build/linux-clang/compile_commands.json", sweep_run)
        self.assertIn('if [ "$EVENT_NAME" = "pull_request" ]', sweep_run)
        self.assertEqual(
            sweep_step.get("env", {}).get("BASE_REF"),
            "${{ github.base_ref }}",
            "clang-tidy BASE_REF must be bound via env:, not raw expression interpolation",
        )

        self.assertGreaterEqual(jobs["relsan"]["timeout-minutes"], 55)

        # armel-build step also uploads diag-rt-audit-armel
        armel_uploads = [
            s for s in jobs["armel-build"]["steps"]
            if s.get("with", {}).get("name") == "diag-rt-audit-armel"
        ]
        self.assertEqual(len(armel_uploads), 1)
        self.assertEqual(armel_uploads[0].get("if"), "always()")

    def test_no_continue_on_error_anywhere(self) -> None:
        """AC-E1B-13: both blocking workflows are strictly fail-closed."""
        for wf_path in (CI_YML, RELEASE_YML):
            wf = self._load_yaml(wf_path)
            for job_id, job in wf.get("jobs", {}).items():
                self.assertIsNot(
                    job.get("continue-on-error", False),
                    True,
                    f"{wf_path.name} job '{job_id}' must not set continue-on-error: true",
                )
                for step in job.get("steps", []):
                    self.assertIsNot(
                        step.get("continue-on-error", False),
                        True,
                        f"{wf_path.name} job '{job_id}' step '{step.get('name', '')}' "
                        "must not set continue-on-error: true",
                    )

    def test_release_workflow_binds_version_via_env(self) -> None:
        rel = self._load_yaml(RELEASE_YML)
        jobs = rel["jobs"]
        for expected_job in ("verify", "build-armel", "build-linux", "clang-tidy", "publish"):
            self.assertIn(expected_job, jobs)
            self.assertIsNot(jobs[expected_job].get("continue-on-error", False), True)
            for step in jobs[expected_job].get("steps", []):
                self.assertIsNot(step.get("continue-on-error", False), True)

        armel_runs = "\n".join(str(s.get("run", "")) for s in jobs["build-armel"].get("steps", []))
        self.assertIn("./scripts/ci-audit.sh --rt-audit build/unit-armel", armel_runs)

        linux_runs = "\n".join(str(s.get("run", "")) for s in jobs["build-linux"].get("steps", []))
        self.assertIn("./scripts/ci-audit.sh --rt-audit build/linux-release", linux_runs)

        # PR-E1B-3: full blocking clang-tidy sweep gates publish.
        self.assertIn(
            "clang-tidy",
            jobs["publish"].get("needs", []),
            "release publish must require the blocking clang-tidy job",
        )
        ct_job = jobs["clang-tidy"]
        self.assertIsNot(ct_job.get("continue-on-error", False), True)
        self.assertIn("verify", ct_job.get("needs", []))
        ct_runs = "\n".join(str(s.get("run", "")) for s in ct_job.get("steps", []))
        self.assertIn("./scripts/ci-audit.sh --clang-tidy build/linux-clang", ct_runs)
        self.assertIn("./scripts/ci-audit.sh --clang-tidy build/headless", ct_runs)
        self.assertIn("--exclude-db build/linux-clang/compile_commands.json", ct_runs)
        self.assertNotIn("--keep-going", ct_runs)
        self.assertNotIn("--exclude-from", ct_runs)

        raw_expr_re = re.compile(r"\$\{\{\s*(?:steps\.meta\.outputs\.|needs\.verify\.outputs\.|inputs\.)")
        for job_id, job in jobs.items():
            for step in job.get("steps", []):
                run_body = step.get("run", "")
                if run_body:
                    self.assertIsNone(
                        raw_expr_re.search(run_body),
                        f"release.yml {job_id}/{step.get('name', '')} must bind outputs/inputs via env:, not raw ${{ ... }} in run:",
                    )

        verify_steps = jobs["verify"]["steps"]
        check_step = next(s for s in verify_steps if "check-release.py --verify" in s.get("run", ""))
        self.assertEqual(
            check_step.get("env", {}).get("VERSION"),
            "${{ steps.meta.outputs.version }}",
        )


class CleanRoomHygieneTests(unittest.TestCase):
    def test_inv_fw_03_no_private_ips_or_host_paths_in_e1a_files(self) -> None:
        targets = [
            CI_AUDIT,
            CMAKE_PRESETS,
            CLANG_TIDY_ROOT,
            CI_YML,
            RELEASE_YML,
            *(REPO_ROOT / "src" / m / ".clang-tidy" for m in CLANG_TIDY_RT_MODULES),
        ]
        private_ip_re = re.compile(r"\b(?:192\.168\.\d+\.\d+|10\.\d+\.\d+\.\d+|172\.(?:1[6-9]|2\d|3[01])\.\d+\.\d+)\b")
        host_path_re = re.compile(r"(?:(?:^|[\s\"'(=])[A-Za-z]:\\(?![sdwSW]\b)|/home/[A-Za-z0-9_.-]+/)")
        for path in targets:
            text = path.read_text(encoding="utf-8")
            self.assertIsNone(private_ip_re.search(text), f"INV-FW-03 private IP leak in {path}")
            self.assertIsNone(host_path_re.search(text), f"INV-FW-03 host path leak in {path}")


if __name__ == "__main__":
    unittest.main()
