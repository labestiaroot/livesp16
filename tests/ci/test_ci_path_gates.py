#!/usr/bin/env python3
"""Executable forensic unit, CLI, and workflow-structure tests for CI path gates."""

from __future__ import annotations

import importlib.util
import json
import os
import pathlib
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
from types import ModuleType
from typing import Any
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
SCRIPT_PATH = REPO_ROOT / "scripts" / "ci-path-gates.py"
WORKFLOW_PATH = REPO_ROOT / ".github" / "workflows" / "ci.yml"

EXPECTED_GATE_KEYS: tuple[str, ...] = (
    "run_cpp",
    "run_bench",
    "run_rt_tsan",
    "run_relsan",
    "run_armel_build",
    "run_armel_qemu",
    "run_sdk",
    "run_clang_tidy",
)


def _load_path_gates_module() -> ModuleType:
    spec = importlib.util.spec_from_file_location("ci_path_gates", SCRIPT_PATH)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Unable to load module spec from {SCRIPT_PATH}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _parse_github_output(text: str) -> dict[str, str]:
    parsed: dict[str, str] = {}
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        key, sep, val = line.partition("=")
        if not sep:
            raise AssertionError(f"Malformed GITHUB_OUTPUT line: {raw_line!r}")
        parsed[key] = val
    return parsed


def _parse_inline_list(value: str) -> list[str]:
    stripped = value.strip()
    if stripped.startswith("[") and stripped.endswith("]"):
        inner = stripped[1:-1].strip()
        if not inner:
            return []
        return [item.strip().strip("'\"") for item in inner.split(",") if item.strip()]
    return [stripped.strip("'\"")] if stripped else []


def _parse_workflow_fallback(text: str) -> dict[str, Any]:
    """Deterministic stdlib parser for GitHub Actions on/jobs/needs/if/outputs/steps."""
    on_cfg: dict[str, Any] = {}
    jobs: dict[str, dict[str, Any]] = {}
    in_on = False
    in_schedule = False
    in_jobs = False
    current_job: str | None = None
    section: str | None = None
    current_step: dict[str, Any] | None = None
    in_step_env = False

    for raw_line in text.splitlines():
        if not raw_line.strip() or raw_line.lstrip().startswith("#"):
            continue
        indent = len(raw_line) - len(raw_line.lstrip(" "))
        stripped = raw_line.strip()

        if indent == 0:
            in_on = stripped == "on:"
            in_schedule = False
            in_jobs = stripped == "jobs:"
            current_job = None
            section = None
            current_step = None
            in_step_env = False
            continue

        if in_on:
            if indent == 2 and stripped.endswith(":") and not stripped.startswith("-"):
                in_schedule = stripped == "schedule:"
                if in_schedule:
                    on_cfg.setdefault("schedule", [])
                continue
            if in_schedule and indent == 4 and stripped.startswith("- "):
                rest = stripped[2:].strip()
                k, sep, v = rest.partition(":")
                if sep and k.strip() == "cron":
                    on_cfg.setdefault("schedule", []).append(
                        {"cron": v.strip().strip("'\"")}
                    )
            continue

        if not in_jobs:
            continue

        if indent == 2 and stripped.endswith(":") and not stripped.startswith("-"):
            current_job = stripped[:-1].strip()
            jobs[current_job] = {"outputs": {}, "needs": [], "if": None, "steps": []}
            section = None
            current_step = None
            in_step_env = False
            continue

        if current_job is None:
            continue

        job = jobs[current_job]

        if indent == 4 and not stripped.startswith("-"):
            key, _, val = stripped.partition(":")
            key = key.strip()
            val = val.strip()
            current_step = None
            in_step_env = False
            if key == "outputs":
                section = "outputs"
            elif key == "needs":
                if val:
                    job["needs"] = _parse_inline_list(val)
                    section = None
                else:
                    section = "needs"
            elif key == "if":
                job["if"] = val
                section = None
            elif key == "steps":
                section = "steps"
            else:
                section = None
            continue

        if section == "outputs" and indent == 6:
            key, sep, val = stripped.partition(":")
            if sep:
                job["outputs"][key.strip()] = val.strip()
            continue

        if section == "needs" and indent == 6 and stripped.startswith("- "):
            job["needs"].append(stripped[2:].strip().strip("'\""))
            continue

        if section == "steps":
            if indent == 6 and stripped.startswith("- "):
                current_step = {"uses": None, "env": {}, "run": ""}
                job["steps"].append(current_step)
                in_step_env = False
                rest = stripped[2:].strip()
                k, sep, v = rest.partition(":")
                if sep and k.strip() == "uses":
                    current_step["uses"] = v.strip().strip("'\"")
            elif current_step is not None and indent == 8:
                key, sep, val = stripped.partition(":")
                key = key.strip()
                val = val.strip()
                if key == "uses" and sep:
                    current_step["uses"] = val.strip("'\"")
                    in_step_env = False
                elif key == "env" and sep:
                    in_step_env = True
                elif key == "run" and sep:
                    current_step["run"] += val + "\n"
                    in_step_env = False
                else:
                    in_step_env = False
            elif current_step is not None and indent >= 10:
                if in_step_env:
                    ek, sep, ev = stripped.partition(":")
                    if sep:
                        current_step["env"][ek.strip()] = ev.strip().strip("'\"")
                else:
                    current_step["run"] += stripped + "\n"

    return {"on": on_cfg, "jobs": jobs}


def _load_workflow_structure() -> dict[str, Any]:
    raw = WORKFLOW_PATH.read_text(encoding="utf-8")
    try:
        import yaml  # type: ignore[import-not-found]
    except ImportError:
        return _parse_workflow_fallback(raw)
    data = yaml.safe_load(raw)
    if not isinstance(data, dict) or "jobs" not in data:
        raise AssertionError("Parsed workflow YAML missing top-level 'jobs' mapping")
    return data


def _normalize_needs(needs_value: Any) -> list[str]:
    if needs_value is None:
        return []
    if isinstance(needs_value, str):
        return [needs_value]
    if isinstance(needs_value, list):
        return [str(x) for x in needs_value]
    raise AssertionError(f"Unexpected needs type: {type(needs_value).__name__}")


class TestClassifyChangedFiles(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_path_gates_module()

    def _expected(self, **overrides: bool) -> dict[str, bool]:
        base = {key: False for key in EXPECTED_GATE_KEYS}
        base.update(overrides)
        return base

    def _all_true(self) -> dict[str, bool]:
        return {key: True for key in EXPECTED_GATE_KEYS}

    def test_gate_keys_contract(self) -> None:
        self.assertEqual(tuple(self.mod.GATE_KEYS), EXPECTED_GATE_KEYS)

    def test_non_pr_events_enable_all_gates(self) -> None:
        for event_name in ("push", "workflow_dispatch", "schedule", ""):
            with self.subTest(event_name=event_name):
                self.assertEqual(
                    self.mod.classify_changed_files(["docs/README.md"], event_name),
                    self._all_true(),
                )
                self.assertEqual(
                    self.mod.classify_changed_files([], event_name),
                    self._all_true(),
                )

    def test_push_nightly_fastpath_refs_enable_only_armel_build(self) -> None:
        expected_fastpath = {
            key: (key == "run_armel_build") for key in self.mod.GATE_KEYS
        }
        for ref_name in ("two-layer", "main"):
            with self.subTest(ref_name=ref_name):
                self.assertEqual(
                    self.mod.classify_changed_files([], "push", ref_name),
                    expected_fastpath,
                )

    def test_push_other_or_empty_ref_enables_all_gates(self) -> None:
        for ref_name in ("v2/topic", ""):
            with self.subTest(ref_name=ref_name):
                self.assertEqual(
                    self.mod.classify_changed_files([], "push", ref_name),
                    self.mod._all_true_gates(),
                )

    def test_schedule_and_workflow_dispatch_on_fastpath_ref_enable_all_gates(
        self,
    ) -> None:
        for event_name in ("schedule", "workflow_dispatch"):
            for ref_name in ("two-layer", "main"):
                with self.subTest(event_name=event_name, ref_name=ref_name):
                    self.assertEqual(
                        self.mod.classify_changed_files([], event_name, ref_name),
                        self.mod._all_true_gates(),
                    )

    def test_global_failsafe_triggers_enable_all_gates(self) -> None:
        triggers = (
            "CMakeLists.txt",
            "CMakePresets.json",
            "toolchain/cross.cmake",
            "third_party/clap/x.h",
            "cmake/foo.cmake",
            ".github/workflows/ci.yml",
            "scripts/ci-path-gates.py",
            "scripts/ci-audit.sh",
            "scripts/armel-check.sh",
        )
        for trigger in triggers:
            with self.subTest(trigger=trigger):
                self.assertEqual(
                    self.mod.classify_changed_files([trigger], "pull_request"),
                    self._all_true(),
                )
                self.assertEqual(
                    self.mod.classify_changed_files(
                        ["src/ui/Theme.hpp", trigger], "pull_request"
                    ),
                    self._all_true(),
                )

    def test_non_failsafe_script_does_not_trigger_all_gates(self) -> None:
        self.assertEqual(
            self.mod.classify_changed_files(["scripts/other-helper.sh"], "pull_request"),
            self._expected(),
        )

    def test_ui_only_pr(self) -> None:
        gates = self.mod.classify_changed_files(
            ["src/ui/screens/MainScreen.cpp", "src/ui/Theme.hpp"],
            "pull_request",
        )
        self.assertEqual(
            gates,
            self._expected(
                run_cpp=True,
                run_armel_build=True,
                run_clang_tidy=True,
            ),
        )

    def test_dsp_engine_hot_path_pr(self) -> None:
        gates = self.mod.classify_changed_files(
            ["src/engine/AudioEngine.cpp"],
            "pull_request",
        )
        self.assertEqual(
            gates,
            self._expected(
                run_cpp=True,
                run_bench=True,
                run_rt_tsan=True,
                run_relsan=True,
                run_armel_build=True,
                run_armel_qemu=True,
                run_clang_tidy=True,
                run_sdk=False,
            ),
        )

    def test_plugin_pr_enables_sdk_and_hot_path_gates(self) -> None:
        gates = self.mod.classify_changed_files(
            ["src/plugin/ClapHost.cpp"],
            "pull_request",
        )
        for key in (
            "run_cpp",
            "run_bench",
            "run_rt_tsan",
            "run_relsan",
            "run_armel_build",
            "run_sdk",
            "run_clang_tidy",
        ):
            with self.subTest(gate=key):
                self.assertTrue(gates[key])

    def test_plugin_pr_enables_armel_qemu(self) -> None:
        """src/plugin/ and tests/unit/plugin/ must trigger run_armel_qemu."""
        for path in ("src/plugin/ClapHost.cpp", "tests/unit/plugin/test_clap.cpp"):
            with self.subTest(path=path):
                gates = self.mod.classify_changed_files([path], "pull_request")
                self.assertTrue(gates["run_armel_qemu"])

    def test_sdk_only_pr(self) -> None:
        gates = self.mod.classify_changed_files(
            ["sdk/sp16-clap/example.cpp"],
            "pull_request",
        )
        self.assertEqual(gates, self._expected(run_sdk=True))

    def test_scripts_tools_tests_ci_only_pr(self) -> None:
        gates = self.mod.classify_changed_files(
            ["tools/release/check-release.py", "tests/ci/test_ci_path_gates.py"],
            "pull_request",
        )
        self.assertEqual(gates, self._expected())

    def test_chaos_test_file_gates(self) -> None:
        gates = self.mod.classify_changed_files(
            ["tests/chaos/test_chaos_arm_memory_order.cpp"],
            "pull_request",
        )
        self.assertEqual(
            gates,
            self._expected(
                run_cpp=True,
                run_bench=False,
                run_rt_tsan=True,
                run_relsan=True,
                run_armel_build=True,
                run_armel_qemu=True,
                run_sdk=False,
                run_clang_tidy=False,
            ),
        )

    def test_fuzz_test_file_gates(self) -> None:
        gates = self.mod.classify_changed_files(
            ["tests/fuzz/test_fuzz_corpus.cpp"],
            "pull_request",
        )
        self.assertEqual(
            gates,
            self._expected(
                run_cpp=True,
                run_bench=False,
                run_rt_tsan=False,
                run_relsan=True,
                run_armel_build=True,
                run_armel_qemu=True,
                run_sdk=False,
                run_clang_tidy=False,
            ),
        )

    def test_midi_sync_platform_app_gates(self) -> None:
        for path in ("src/midi/MidiIn.cpp", "src/sync/Clock.cpp"):
            with self.subTest(path=path):
                self.assertEqual(
                    self.mod.classify_changed_files([path], "pull_request"),
                    self._expected(
                        run_cpp=True,
                        run_rt_tsan=True,
                        run_armel_build=True,
                        run_clang_tidy=True,
                        run_bench=False,
                        run_relsan=False,
                        run_armel_qemu=False,
                        run_sdk=False,
                    ),
                )

        for path in ("src/platform/Display.cpp", "src/app/Main.cpp"):
            with self.subTest(path=path):
                self.assertEqual(
                    self.mod.classify_changed_files([path], "pull_request"),
                    self._expected(
                        run_cpp=True,
                        run_rt_tsan=True,
                        run_armel_build=True,
                        run_clang_tidy=True,
                        run_bench=False,
                        run_relsan=False,
                        run_armel_qemu=True,
                        run_sdk=False,
                    ),
                )

        combined = self.mod.classify_changed_files(
            ["src/midi/MidiIn.cpp", "src/platform/Display.cpp"],
            "pull_request",
        )
        self.assertEqual(
            combined,
            self._expected(
                run_cpp=True,
                run_rt_tsan=True,
                run_armel_build=True,
                run_armel_qemu=True,
                run_clang_tidy=True,
                run_bench=False,
                run_relsan=False,
                run_sdk=False,
            ),
        )

    def test_path_normalization_windows_and_dot_slash(self) -> None:
        self.assertEqual(
            self.mod.classify_changed_files([r"src\ui\foo.cpp"], "pull_request"),
            self.mod.classify_changed_files(["src/ui/foo.cpp"], "pull_request"),
        )
        self.assertEqual(
            self.mod.classify_changed_files(["./src/dsp/filter.cpp"], "pull_request"),
            self.mod.classify_changed_files(["src/dsp/filter.cpp"], "pull_request"),
        )
        self.assertEqual(
            self.mod.classify_changed_files(
                [r".\.\toolchain\cross.cmake"], "pull_request"
            ),
            self._all_true(),
        )


class TestCiPathGatesCli(unittest.TestCase):
    def _run_cli(
        self,
        args: list[str],
        env_overrides: dict[str, str],
    ) -> tuple[subprocess.CompletedProcess[str], str, str]:
        with tempfile.TemporaryDirectory() as tmpdir:
            tmp = pathlib.Path(tmpdir)
            out_file = tmp / "github_output.txt"
            sum_file = tmp / "github_summary.md"

            env = os.environ.copy()
            for k in (
                "EVENT_NAME",
                "REF_NAME",
                "GITHUB_REF_NAME",
                "REPO",
                "PR_NUMBER",
                "GH_TOKEN",
            ):
                env.pop(k, None)
            env["GITHUB_OUTPUT"] = str(out_file)
            env["GITHUB_STEP_SUMMARY"] = str(sum_file)
            env.update(env_overrides)

            proc = subprocess.run(
                [sys.executable, str(SCRIPT_PATH), *args],
                cwd=str(REPO_ROOT),
                env=env,
                shell=False,
                capture_output=True,
                text=True,
                check=False,
            )
            out_text = out_file.read_text(encoding="utf-8") if out_file.exists() else ""
            sum_text = sum_file.read_text(encoding="utf-8") if sum_file.exists() else ""
            return proc, out_text, sum_text

    def test_cli_pull_request_ui_files_outputs_and_summary(self) -> None:
        proc, out_text, sum_text = self._run_cli(
            ["--event", "pull_request", "--files", "src/ui/foo.cpp"],
            {},
        )
        self.assertEqual(proc.returncode, 0, msg=proc.stderr)
        parsed = _parse_github_output(out_text)
        self.assertEqual(
            parsed,
            {
                "run_cpp": "true",
                "run_bench": "false",
                "run_rt_tsan": "false",
                "run_relsan": "false",
                "run_armel_build": "true",
                "run_armel_qemu": "false",
                "run_sdk": "false",
                "run_clang_tidy": "true",
            },
        )
        self.assertIn("### CI path gates", sum_text)
        self.assertIn("| Gate | Enabled |", sum_text)
        for key, val in parsed.items():
            self.assertIn(f"| `{key}` | `{val}` |", sum_text)

    def test_cli_push_event_enables_all_gates(self) -> None:
        proc, out_text, sum_text = self._run_cli(["--event", "push"], {})
        self.assertEqual(proc.returncode, 0, msg=proc.stderr)
        parsed = _parse_github_output(out_text)
        self.assertEqual(parsed, {key: "true" for key in EXPECTED_GATE_KEYS})
        self.assertIn("### CI path gates", sum_text)
        self.assertIn("- Event: `push`", sum_text)

    def test_cli_push_nightly_fastpath_refs_output_and_summary(self) -> None:
        expected_output = {
            key: ("true" if key == "run_armel_build" else "false")
            for key in EXPECTED_GATE_KEYS
        }
        cases = (
            ("two-layer", ["--event", "push", "--ref-name", "two-layer"], {}),
            ("main", [], {"EVENT_NAME": "push", "REF_NAME": "main"}),
        )
        for ref_name, args, env_overrides in cases:
            with self.subTest(ref_name=ref_name, args=args, env=env_overrides):
                proc, out_text, sum_text = self._run_cli(args, env_overrides)
                self.assertEqual(proc.returncode, 0, msg=proc.stderr)
                parsed = _parse_github_output(out_text)
                self.assertEqual(parsed, expected_output)
                self.assertIn("### CI path gates", sum_text)
                self.assertIn("- Event: `push`", sum_text)
                self.assertIn(f"- Ref: `{ref_name}`", sum_text)
                for key, val in expected_output.items():
                    self.assertIn(f"| `{key}` | `{val}` |", sum_text)

    def test_cli_failsafe_when_repo_or_pr_missing(self) -> None:
        proc, out_text, sum_text = self._run_cli([], {"EVENT_NAME": "pull_request"})
        self.assertEqual(proc.returncode, 0, msg=proc.stderr)
        parsed = _parse_github_output(out_text)
        self.assertEqual(parsed, {key: "true" for key in EXPECTED_GATE_KEYS})
        self.assertIn("Fail-safe triggered", sum_text)
        self.assertIn("ci-path-gates fail-safe:", proc.stderr)

    def test_cli_failsafe_when_gh_command_fails(self) -> None:
        with tempfile.TemporaryDirectory() as fake_bin:
            bin_dir = pathlib.Path(fake_bin)
            site_dir = bin_dir / "sitecustomize_dir"
            site_dir.mkdir()
            (site_dir / "sitecustomize.py").write_text(
                "import sys, os\n"
                "if 'gh' in os.path.basename(sys.executable).lower():\n"
                "    sys.stderr.write('simulated gh outage\\n')\n"
                "    sys.stdout.flush()\n"
                "    os._exit(1)\n",
                encoding="utf-8",
            )
            if os.name == "nt":
                # subprocess.run(["gh"], shell=False) cannot execute .cmd stubs on
                # Windows, so plant a real PE image named gh.exe at the front of PATH;
                # a real gh.exe later on PATH must never be reached.
                shutil.copy2(sys.executable, bin_dir / "gh.exe")
            else:
                fake_gh = bin_dir / "gh"
                fake_gh.write_text(
                    "#!/bin/sh\necho 'simulated gh outage' >&2\nexit 1\n",
                    encoding="utf-8",
                )
                fake_gh.chmod(
                    fake_gh.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH
                )

            proc, out_text, sum_text = self._run_cli(
                [],
                {
                    "EVENT_NAME": "pull_request",
                    "REPO": "labestiaroot/livesp16",
                    "PR_NUMBER": "999999",
                    "PATH": f"{fake_bin}{os.pathsep}{os.environ.get('PATH', '')}",
                    "PYTHONPATH": f"{site_dir}{os.pathsep}{os.environ.get('PYTHONPATH', '')}",
                },
            )
            self.assertEqual(proc.returncode, 0, msg=proc.stderr)
            parsed = _parse_github_output(out_text)
            self.assertEqual(parsed, {key: "true" for key in EXPECTED_GATE_KEYS})
            self.assertIn("Fail-safe triggered", sum_text)
            self.assertIn("CalledProcessError", sum_text)


class TestCiWorkflowStructure(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_path_gates_module()
        cls.workflow = _load_workflow_structure()
        cls.jobs: dict[str, dict[str, Any]] = cls.workflow["jobs"]
        cls.workflow_raw = WORKFLOW_PATH.read_text(encoding="utf-8")

    def test_lint_outputs_match_script_gate_keys_exactly(self) -> None:
        self.assertIn("lint", self.jobs)
        lint_outputs = self.jobs["lint"].get("outputs")
        self.assertIsInstance(lint_outputs, dict)
        self.assertEqual(set(lint_outputs.keys()), set(self.mod.GATE_KEYS))
        for key in self.mod.GATE_KEYS:
            self.assertIn(f"steps.path-gates.outputs.{key}", str(lint_outputs[key]))

    def test_standalone_rt_audit_removed_and_not_in_publish_nightly(self) -> None:
        self.assertNotIn("rt-audit", self.jobs)
        self.assertIn("publish-nightly", self.jobs)
        publish_needs = _normalize_needs(self.jobs["publish-nightly"].get("needs"))
        self.assertNotIn("rt-audit", publish_needs)

    def test_relsan_split_into_build_and_sharded_test(self) -> None:
        self.assertIn("relsan-build", self.jobs)
        self.assertIn("relsan", self.jobs)
        relsan_needs = _normalize_needs(self.jobs["relsan"].get("needs"))
        self.assertIn("relsan-build", relsan_needs)

    def test_armel_build_not_blocked_by_clang_compile_gate(self) -> None:
        self.assertIn("armel-build", self.jobs)
        armel_needs = _normalize_needs(self.jobs["armel-build"].get("needs"))
        self.assertIn("lint", armel_needs)
        self.assertNotIn("clang-compile-gate", armel_needs)

    def test_ci_gate_always_runs_and_covers_all_ci_jobs(self) -> None:
        self.assertIn("ci-gate", self.jobs)
        ci_gate = self.jobs["ci-gate"]
        self.assertEqual(str(ci_gate.get("if", "")).strip(), "always()")

        ci_gate_needs = set(_normalize_needs(ci_gate.get("needs")))
        expected_ci_jobs = {
            name for name in self.jobs.keys() if name not in ("ci-gate", "publish-nightly", "fuzz-nightly")
        }
        self.assertEqual(ci_gate_needs, expected_ci_jobs)

    def test_fuzz_nightly_job_gated_to_schedule_or_dispatch(self) -> None:
        self.assertIn("fuzz-nightly", self.jobs)
        ci_gate_needs = set(_normalize_needs(self.jobs["ci-gate"].get("needs")))
        self.assertNotIn("fuzz-nightly", ci_gate_needs)
        condition = str(self.jobs["fuzz-nightly"].get("if", ""))
        self.assertIn("schedule", condition)
        self.assertIn("workflow_dispatch", condition)

    def test_ccache_action_v1_2_and_compression_configured(self) -> None:
        unpinned_v1 = re.findall(r"hendrikmuhs/ccache-action@v1(?!\.2\b)[^\s]*", self.workflow_raw)
        self.assertEqual(
            unpinned_v1,
            [],
            msg=f"Found legacy ccache-action@v1 reference(s): {unpinned_v1}",
        )

        ccache_jobs: list[str] = []
        for job_name, job_cfg in self.jobs.items():
            steps = job_cfg.get("steps") or []
            uses_ccache = any(
                isinstance(step, dict)
                and str(step.get("uses", "")).startswith("hendrikmuhs/ccache-action@v1.2")
                for step in steps
            )
            if not uses_ccache:
                continue
            ccache_jobs.append(job_name)
            has_compress = any(
                isinstance(step, dict)
                and (
                    "CCACHE_COMPRESS" in (step.get("env") or {})
                    or "CCACHE_COMPRESS=" in str(step.get("run", ""))
                )
                for step in steps
            )
            self.assertTrue(
                has_compress,
                msg=f"Job '{job_name}' uses ccache-action@v1.2 without configuring CCACHE_COMPRESS",
            )
        self.assertGreater(len(ccache_jobs), 0, msg="Expected at least one job using ccache-action@v1.2")

    def test_nightly_schedule_publish_needs_and_lint_ref_name_wiring(self) -> None:
        on_cfg = self.workflow.get("on")
        if on_cfg is None:
            on_cfg = self.workflow.get(True)
        self.assertIsInstance(on_cfg, dict, msg="Workflow missing top-level 'on' mapping")
        schedule = on_cfg.get("schedule")
        self.assertIsInstance(schedule, list, msg="Workflow missing 'on.schedule' list")
        crons = [
            item.get("cron")
            for item in schedule
            if isinstance(item, dict) and isinstance(item.get("cron"), str)
        ]
        self.assertIn("0 4 * * *", crons)

        self.assertIn("publish-nightly", self.jobs)
        publish_needs = _normalize_needs(self.jobs["publish-nightly"].get("needs"))
        self.assertEqual(publish_needs, ["lint", "armel-build"])

        self.assertIn("lint", self.jobs)
        lint_steps = self.jobs["lint"].get("steps") or []
        gate_steps = [
            step
            for step in lint_steps
            if isinstance(step, dict)
            and "scripts/ci-path-gates.py" in str(step.get("run", ""))
        ]
        self.assertEqual(
            len(gate_steps),
            1,
            msg="Expected exactly one lint step invoking scripts/ci-path-gates.py",
        )
        gate_step = gate_steps[0]
        step_env = gate_step.get("env") or {}
        step_run = str(gate_step.get("run", ""))
        self.assertIn("REF_NAME", step_env)
        self.assertIn("github.ref_name", str(step_env["REF_NAME"]))
        self.assertIn("--ref-name", step_run)
        self.assertIn("REF_NAME", step_run)


class TestRegexAdditions(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_path_gates_module()

    def test_audio_services_base_and_test_paths(self) -> None:
        cases = {
            "src/audio/Engine.cpp": {
                "run_cpp": True, "run_bench": True, "run_rt_tsan": True,
                "run_relsan": True, "run_armel_build": True, "run_armel_qemu": True,
                "run_sdk": False, "run_clang_tidy": True,
            },
            "src/services/Svc.cpp": {
                "run_cpp": True, "run_bench": True, "run_rt_tsan": False,
                "run_relsan": False, "run_armel_build": True, "run_armel_qemu": False,
                "run_sdk": False, "run_clang_tidy": True,
            },
            "src/base/Log.cpp": {
                "run_cpp": True, "run_bench": False, "run_rt_tsan": True,
                "run_relsan": True, "run_armel_build": True, "run_armel_qemu": True,
                "run_sdk": False, "run_clang_tidy": True,
            },
            "tests/unit/audio/test_audio.cpp": {
                "run_cpp": True, "run_bench": False, "run_rt_tsan": True,
                "run_relsan": True, "run_armel_build": True, "run_armel_qemu": True,
                "run_sdk": False, "run_clang_tidy": False,
            },
            "tests/unit/base/test_base.cpp": {
                "run_cpp": True, "run_bench": False, "run_rt_tsan": True,
                "run_relsan": True, "run_armel_build": True, "run_armel_qemu": True,
                "run_sdk": False, "run_clang_tidy": False,
            },
            "tests/unit/base_os/test_os.cpp": {
                "run_cpp": True, "run_bench": False, "run_rt_tsan": True,
                "run_relsan": True, "run_armel_build": True, "run_armel_qemu": True,
                "run_sdk": False, "run_clang_tidy": False,
            },
            "tests/bench/bench.cpp": {
                "run_cpp": True, "run_bench": True, "run_rt_tsan": False,
                "run_relsan": False, "run_armel_build": True, "run_armel_qemu": False,
                "run_sdk": False, "run_clang_tidy": False,
            },
            "tests/golden/g1.cpp": {
                "run_cpp": True, "run_bench": False, "run_rt_tsan": False,
                "run_relsan": False, "run_armel_build": True, "run_armel_qemu": True,
                "run_sdk": False, "run_clang_tidy": False,
            },
            ".clang-tidy": {
                "run_cpp": False, "run_bench": False, "run_rt_tsan": False,
                "run_relsan": False, "run_armel_build": False, "run_armel_qemu": False,
                "run_sdk": False, "run_clang_tidy": True,
            },
        }
        for path, expected in cases.items():
            with self.subTest(path=path):
                self.assertEqual(self.mod.classify_changed_files([path], "pull_request"), expected)

    def test_clang_tidy_extensions(self) -> None:
        exts = [".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx"]
        for ext in exts:
            with self.subTest(ext=ext):
                gates = self.mod.classify_changed_files([f"src/foo/bar{ext}"], "pull_request")
                self.assertTrue(gates["run_clang_tidy"], ext)


class TestFetchPrFiles(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_path_gates_module()

    def test_slurped_nested_list(self) -> None:
        payload = [[{"filename": "a.cpp"}, {"filename": "b.cpp"}], [{"filename": "c.cpp"}]]
        fake = subprocess.CompletedProcess(args=["gh"], returncode=0, stdout=json.dumps(payload), stderr="")
        with mock.patch.object(self.mod.subprocess, "run", return_value=fake):
            files = self.mod.fetch_pr_files("repo/x", "123")
        self.assertEqual(files, ["a.cpp", "b.cpp", "c.cpp"])

    def test_flat_list(self) -> None:
        payload = [{"filename": "a.cpp"}, {"filename": "b.cpp"}]
        fake = subprocess.CompletedProcess(args=["gh"], returncode=0, stdout=json.dumps(payload), stderr="")
        with mock.patch.object(self.mod.subprocess, "run", return_value=fake):
            files = self.mod.fetch_pr_files("repo/x", "123")
        self.assertEqual(files, ["a.cpp", "b.cpp"])

    def test_non_list_json_raises(self) -> None:
        fake = subprocess.CompletedProcess(args=["gh"], returncode=0, stdout=json.dumps({"x": 1}), stderr="")
        with mock.patch.object(self.mod.subprocess, "run", return_value=fake):
            with self.assertRaises(ValueError):
                self.mod.fetch_pr_files("repo/x", "123")

    def test_malformed_item_in_nested_page_raises(self) -> None:
        payload = [[{"filename": "a.cpp"}, {"nope": True}]]
        fake = subprocess.CompletedProcess(args=["gh"], returncode=0, stdout=json.dumps(payload), stderr="")
        with mock.patch.object(self.mod.subprocess, "run", return_value=fake):
            with self.assertRaises(ValueError):
                self.mod.fetch_pr_files("repo/x", "123")

    def test_malformed_item_in_flat_list_raises(self) -> None:
        payload = [{"filename": "a.cpp"}, "bad"]
        fake = subprocess.CompletedProcess(args=["gh"], returncode=0, stdout=json.dumps(payload), stderr="")
        with mock.patch.object(self.mod.subprocess, "run", return_value=fake):
            with self.assertRaises(ValueError):
                self.mod.fetch_pr_files("repo/x", "123")

    def test_unexpected_entry_type_raises(self) -> None:
        payload = ["just-a-string"]
        fake = subprocess.CompletedProcess(args=["gh"], returncode=0, stdout=json.dumps(payload), stderr="")
        with mock.patch.object(self.mod.subprocess, "run", return_value=fake):
            with self.assertRaises(ValueError):
                self.mod.fetch_pr_files("repo/x", "123")

    def test_empty_repo_or_pr_number_raises(self) -> None:
        with self.assertRaises(ValueError):
            self.mod.fetch_pr_files("", "123")
        with self.assertRaises(ValueError):
            self.mod.fetch_pr_files("repo/x", "")


class TestWriteHelpers(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = _load_path_gates_module()

    def test_write_github_output_empty_path_noop(self) -> None:
        gates = {k: True for k in self.mod.GATE_KEYS}
        # Should not raise
        self.mod._write_github_output("", gates)

    def test_write_step_summary_empty_path_noop(self) -> None:
        gates = {k: True for k in self.mod.GATE_KEYS}
        self.mod._write_step_summary("", "pull_request", gates, 0, None, "main")


class TestMainExtra(unittest.TestCase):
    def test_main_github_ref_name_fallback_and_empty_paths(self) -> None:
        # Use subprocess CLI to exercise env fallback and empty output/summary paths
        env = os.environ.copy()
        for k in ("EVENT_NAME", "REF_NAME", "GITHUB_REF_NAME", "REPO", "PR_NUMBER", "GH_TOKEN", "GITHUB_OUTPUT", "GITHUB_STEP_SUMMARY"):
            env.pop(k, None)
        env["EVENT_NAME"] = "push"
        env["GITHUB_REF_NAME"] = "main"
        env["GITHUB_OUTPUT"] = ""
        env["GITHUB_STEP_SUMMARY"] = ""
        proc = subprocess.run(
            [sys.executable, str(SCRIPT_PATH)],
            cwd=str(REPO_ROOT),
            env=env,
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
        self.assertIn("ref=main", proc.stdout)
        # only run_armel_build true for push+main
        self.assertIn("run_armel_build=true", proc.stdout)
        self.assertIn("run_cpp=false", proc.stdout)

    def test_cli_failsafe_when_gh_emits_corrupt_json(self) -> None:
        with tempfile.TemporaryDirectory() as fake_bin:
            bin_dir = pathlib.Path(fake_bin)
            site_dir = bin_dir / "sitecustomize_dir"
            site_dir.mkdir()
            (site_dir / "sitecustomize.py").write_text(
                "import sys, os\n"
                "if 'gh' in os.path.basename(sys.executable).lower():\n"
                "    sys.stdout.write('{not-json')\n"
                "    sys.stdout.flush()\n"
                "    os._exit(0)\n",
                encoding="utf-8",
            )
            if os.name == "nt":
                fake_gh = bin_dir / "gh.exe"
                shutil.copy2(sys.executable, fake_gh)
            else:
                fake_gh = bin_dir / "gh"
                fake_gh.write_text("#!/bin/sh\nprintf '%s' '{not-json'\n", encoding="utf-8")
                fake_gh.chmod(fake_gh.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)

            env = os.environ.copy()
            for k in ("EVENT_NAME", "REF_NAME", "GITHUB_REF_NAME", "REPO", "PR_NUMBER", "GH_TOKEN"):
                env.pop(k, None)
            env["EVENT_NAME"] = "pull_request"
            env["REPO"] = "labestiaroot/livesp16"
            env["PR_NUMBER"] = "1"
            env["PATH"] = f"{fake_bin}{os.pathsep}{os.environ.get('PATH', '')}"
            env["PYTHONPATH"] = f"{site_dir}{os.pathsep}{os.environ.get('PYTHONPATH', '')}"
            with tempfile.TemporaryDirectory() as tmpdir:
                out_file = pathlib.Path(tmpdir) / "out.txt"
                sum_file = pathlib.Path(tmpdir) / "sum.md"
                env["GITHUB_OUTPUT"] = str(out_file)
                env["GITHUB_STEP_SUMMARY"] = str(sum_file)
                proc = subprocess.run(
                    [sys.executable, str(SCRIPT_PATH)],
                    cwd=str(REPO_ROOT),
                    env=env,
                    capture_output=True,
                    text=True,
                    check=False,
                )
                out_text = out_file.read_text(encoding="utf-8")
                sum_text = sum_file.read_text(encoding="utf-8")

        self.assertEqual(proc.returncode, 0, msg=proc.stderr)
        parsed = _parse_github_output(out_text)
        self.assertEqual(parsed, {key: "true" for key in EXPECTED_GATE_KEYS})
        self.assertIn("Fail-safe triggered", sum_text)
        self.assertIn("ci-path-gates fail-safe:", proc.stderr)


if __name__ == "__main__":
    unittest.main()
