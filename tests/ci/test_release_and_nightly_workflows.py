#!/usr/bin/env python3
"""Executable forensic workflow tests for nightly-hardening.yml and release.yml."""

from __future__ import annotations

import pathlib
import re
import unittest
from typing import Any

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
WORKFLOWS_DIR = REPO_ROOT / ".github" / "workflows"
NIGHTLY_WORKFLOW_PATH = WORKFLOWS_DIR / "nightly-hardening.yml"
RELEASE_WORKFLOW_PATH = WORKFLOWS_DIR / "release.yml"

EXPECTED_CI_HOST_IMAGE = "ghcr.io/labestiaroot/livesp16-ci-host:ubuntu-24.04"
EXPECTED_ARMEL_TOOLCHAIN_IMAGE = "ghcr.io/labestiaroot/livesp16-toolchain:v2-gcc13"
EXPECTED_CCACHE_ACTION = "hendrikmuhs/ccache-action@v1.2"


def _parse_scalar(value: str) -> Any:
    stripped = value.strip()
    if stripped == "true":
        return True
    if stripped == "false":
        return False
    if (
        len(stripped) >= 2
        and stripped[0] == stripped[-1]
        and stripped[0] in ("'", '"')
    ):
        return stripped[1:-1]
    return stripped


def _parse_workflow_fallback(text: str) -> dict[str, Any]:
    """Deterministic stdlib parser for GitHub Actions workflow structures."""
    permissions: dict[str, Any] = {}
    concurrency: dict[str, Any] = {}
    jobs: dict[str, dict[str, Any]] = {}

    top_section: str | None = None
    current_job: str | None = None
    job_section: str | None = None
    current_step: dict[str, Any] | None = None
    step_section: str | None = None
    step_with_block_key: str | None = None

    for raw_line in text.splitlines():
        if not raw_line.strip() or raw_line.lstrip().startswith("#"):
            continue
        indent = len(raw_line) - len(raw_line.lstrip(" "))
        stripped = raw_line.strip()

        if indent == 0:
            key, sep, _ = stripped.partition(":")
            top_section = key.strip() if sep else None
            current_job = None
            job_section = None
            current_step = None
            step_section = None
            step_with_block_key = None
            continue

        if top_section == "permissions" and indent == 2:
            key, sep, val = stripped.partition(":")
            if sep:
                permissions[key.strip()] = _parse_scalar(val)
            continue

        if top_section == "concurrency" and indent == 2:
            key, sep, val = stripped.partition(":")
            if sep:
                concurrency[key.strip()] = _parse_scalar(val)
            continue

        if top_section != "jobs":
            continue

        if indent == 2 and stripped.endswith(":") and not stripped.startswith("-"):
            current_job = stripped[:-1].strip()
            jobs[current_job] = {
                "container": {},
                "continue-on-error": False,
                "steps": [],
            }
            job_section = None
            current_step = None
            step_section = None
            step_with_block_key = None
            continue

        if current_job is None:
            continue

        job = jobs[current_job]

        if indent == 4 and not stripped.startswith("-"):
            key, sep, val = stripped.partition(":")
            key = key.strip()
            val = val.strip()
            current_step = None
            step_section = None
            step_with_block_key = None
            if key == "container":
                job_section = "container"
                if val:
                    job["container"] = _parse_scalar(val)
            elif key == "continue-on-error" and sep:
                job["continue-on-error"] = _parse_scalar(val)
                job_section = None
            elif key == "steps":
                job_section = "steps"
            else:
                job_section = None
            continue

        if job_section == "container" and indent == 6:
            key, sep, val = stripped.partition(":")
            if sep and isinstance(job["container"], dict):
                job["container"][key.strip()] = _parse_scalar(val)
            continue

        if job_section != "steps":
            continue

        if indent == 6 and stripped.startswith("- "):
            current_step = {
                "name": None,
                "uses": None,
                "if": None,
                "continue-on-error": False,
                "with": {},
                "env": {},
                "run": "",
            }
            job["steps"].append(current_step)
            step_section = None
            step_with_block_key = None
            rest = stripped[2:].strip()
            k, sep, v = rest.partition(":")
            if sep:
                k_clean = k.strip()
                v_clean = v.strip()
                if k_clean in ("name", "uses", "if", "continue-on-error"):
                    current_step[k_clean] = _parse_scalar(v_clean)
                elif k_clean == "run":
                    if v_clean and v_clean not in ("|", ">", "|-", ">-"):
                        current_step["run"] += v_clean + "\n"
                    step_section = "run"
            continue

        if current_step is None:
            continue

        if indent == 8 and not (step_section == "run"):
            key, sep, val = stripped.partition(":")
            key = key.strip()
            val = val.strip()
            step_with_block_key = None
            if key in ("name", "uses", "if", "continue-on-error") and sep:
                current_step[key] = _parse_scalar(val)
                step_section = None
            elif key == "with" and sep:
                step_section = "with"
            elif key == "env" and sep:
                step_section = "env"
            elif key == "run" and sep:
                if val and val not in ("|", ">", "|-", ">-"):
                    current_step["run"] += val + "\n"
                step_section = "run"
            else:
                step_section = None
            continue

        if step_section == "run" and indent == 8:
            # New step property terminates multiline run block.
            key, sep, val = stripped.partition(":")
            key_clean = key.strip()
            if sep and key_clean in (
                "name",
                "uses",
                "if",
                "continue-on-error",
                "with",
                "env",
                "id",
                "shell",
                "working-directory",
                "timeout-minutes",
            ):
                val_clean = val.strip()
                if key_clean in ("name", "uses", "if", "continue-on-error"):
                    current_step[key_clean] = _parse_scalar(val_clean)
                    step_section = None
                elif key_clean == "with":
                    step_section = "with"
                elif key_clean == "env":
                    step_section = "env"
                else:
                    step_section = None
                continue

        if indent >= 10:
            if step_section == "env":
                ek, sep, ev = stripped.partition(":")
                if sep:
                    current_step["env"][ek.strip()] = _parse_scalar(ev)
            elif step_section == "with":
                if indent == 10:
                    wk, sep, wv = stripped.partition(":")
                    if sep:
                        wk_clean = wk.strip()
                        wv_clean = wv.strip()
                        if wv_clean in ("|", ">", "|-", ">-"):
                            current_step["with"][wk_clean] = ""
                            step_with_block_key = wk_clean
                        else:
                            current_step["with"][wk_clean] = _parse_scalar(wv_clean)
                            step_with_block_key = None
                elif step_with_block_key is not None:
                    current_step["with"][step_with_block_key] += stripped + "\n"
            elif step_section == "run":
                current_step["run"] += stripped + "\n"

    return {
        "permissions": permissions,
        "concurrency": concurrency,
        "jobs": jobs,
    }


def _load_workflow(path: pathlib.Path) -> tuple[dict[str, Any], str]:
    raw = path.read_text(encoding="utf-8")
    try:
        import yaml  # type: ignore[import-not-found]
    except ImportError:
        return _parse_workflow_fallback(raw), raw
    data = yaml.safe_load(raw)
    if not isinstance(data, dict) or "jobs" not in data:
        raise AssertionError(
            f"Parsed workflow YAML {path.name} missing top-level 'jobs' mapping"
        )
    return data, raw


def _get_container_image(job_cfg: dict[str, Any]) -> str | None:
    container = job_cfg.get("container")
    if isinstance(container, str):
        return container
    if isinstance(container, dict):
        image = container.get("image")
        return str(image) if image is not None else None
    return None


def _is_continue_on_error_true(value: Any) -> bool:
    if isinstance(value, bool):
        return value
    if isinstance(value, str):
        return value.strip().lower() == "true"
    return False


def _step_has_ccache_compress_enabled(step: dict[str, Any]) -> bool:
    env = step.get("env") or {}
    if isinstance(env, dict) and "CCACHE_COMPRESS" in env:
        if str(env["CCACHE_COMPRESS"]).strip() == "1":
            return True
    run_cmd = str(step.get("run", ""))
    return bool(re.search(r"\bCCACHE_COMPRESS=1\b", run_cmd))


class TestNightlyHardeningWorkflow(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.workflow, cls.raw = _load_workflow(NIGHTLY_WORKFLOW_PATH)
        cls.jobs: dict[str, dict[str, Any]] = cls.workflow["jobs"]

    def test_top_level_concurrency_cancels_in_progress(self) -> None:
        concurrency = self.workflow.get("concurrency")
        self.assertIsInstance(
            concurrency,
            dict,
            msg="nightly-hardening.yml must define top-level concurrency mapping",
        )
        self.assertTrue(
            bool(str(concurrency.get("group", "")).strip()),
            msg="nightly-hardening.yml concurrency.group must be non-empty",
        )
        self.assertIs(
            concurrency.get("cancel-in-progress"),
            True,
            msg="nightly-hardening.yml concurrency.cancel-in-progress must be true",
        )

    def test_single_consolidated_hardening_sweep_job_compiles_headless(self) -> None:
        self.assertNotIn("fuzz-sweep", self.jobs)
        self.assertNotIn("hardening-and-chaos", self.jobs)
        self.assertEqual(
            list(self.jobs.keys()),
            ["hardening-sweep"],
            msg="Expected exactly one consolidated job 'hardening-sweep'",
        )

        headless_build_jobs = [
            job_name
            for job_name, job_cfg in self.jobs.items()
            if any(
                isinstance(step, dict)
                and "cmake --build --preset headless" in str(step.get("run", ""))
                for step in (job_cfg.get("steps") or [])
            )
        ]
        self.assertEqual(
            headless_build_jobs,
            ["hardening-sweep"],
            msg="Exactly one job ('hardening-sweep') must compile headless",
        )

    def test_uses_ci_host_container_image(self) -> None:
        image = _get_container_image(self.jobs["hardening-sweep"])
        self.assertEqual(image, EXPECTED_CI_HOST_IMAGE)

    def test_ccache_v1_2_max_size_restore_keys_and_compression(self) -> None:
        unpinned_v1 = re.findall(
            r"hendrikmuhs/ccache-action@v1(?!\.2\b)[^\s]*", self.raw
        )
        self.assertEqual(
            unpinned_v1,
            [],
            msg=f"Found legacy ccache-action@v1 reference(s): {unpinned_v1}",
        )

        steps = self.jobs["hardening-sweep"].get("steps") or []
        ccache_steps = [
            step
            for step in steps
            if isinstance(step, dict)
            and str(step.get("uses", "")).startswith("hendrikmuhs/ccache-action@")
        ]
        self.assertEqual(
            len(ccache_steps),
            1,
            msg="Expected exactly one ccache-action step in hardening-sweep",
        )
        ccache_step = ccache_steps[0]
        self.assertEqual(ccache_step.get("uses"), EXPECTED_CCACHE_ACTION)
        ccache_with = ccache_step.get("with") or {}
        self.assertEqual(str(ccache_with.get("max-size", "")).strip(), "2G")
        self.assertTrue(
            bool(str(ccache_with.get("restore-keys", "")).strip()),
            msg="ccache-action step must configure non-empty restore-keys",
        )

        build_steps = [
            step
            for step in steps
            if isinstance(step, dict)
            and "cmake --build" in str(step.get("run", ""))
        ]
        self.assertEqual(len(build_steps), 1)
        build_env = build_steps[0].get("env") or {}
        self.assertEqual(str(build_env.get("CCACHE_COMPRESS", "")).strip(), "1")
        self.assertEqual(str(build_env.get("CCACHE_COMPRESSLEVEL", "")).strip(), "6")

    def test_runs_both_sweeps_with_ulimit_and_uploads_both_artifacts_always(self) -> None:
        steps = self.jobs["hardening-sweep"].get("steps") or []

        fuzz_steps = [
            step
            for step in steps
            if isinstance(step, dict)
            and "ctest --preset headless" in str(step.get("run", ""))
            and "-R fuzz" in str(step.get("run", ""))
        ]
        self.assertEqual(
            len(fuzz_steps),
            1,
            msg="Expected one ctest step running '-R fuzz'",
        )
        self.assertIn("ulimit -c 0", str(fuzz_steps[0].get("run", "")))

        hardening_steps = [
            step
            for step in steps
            if isinstance(step, dict)
            and "ctest --preset headless" in str(step.get("run", ""))
            and "-R '(hardening|chaos|mutation|governor|xy_perform)'"
            in str(step.get("run", ""))
        ]
        self.assertEqual(
            len(hardening_steps),
            1,
            msg="Expected one ctest step running '-R (hardening|chaos|mutation|governor|xy_perform)'",
        )
        self.assertIn("ulimit -c 0", str(hardening_steps[0].get("run", "")))

        upload_by_name: dict[str, dict[str, Any]] = {}
        for step in steps:
            if not isinstance(step, dict):
                continue
            if not str(step.get("uses", "")).startswith("actions/upload-artifact@"):
                continue
            artifact_name = str((step.get("with") or {}).get("name", "")).strip()
            if artifact_name:
                upload_by_name[artifact_name] = step

        for expected_artifact in ("diag-nightly-fuzz", "diag-nightly-hardening"):
            with self.subTest(artifact=expected_artifact):
                self.assertIn(expected_artifact, upload_by_name)
                self.assertEqual(
                    str(upload_by_name[expected_artifact].get("if", "")).strip(),
                    "always()",
                )

    def test_zero_continue_on_error_true(self) -> None:
        for job_name, job_cfg in self.jobs.items():
            self.assertFalse(
                _is_continue_on_error_true(job_cfg.get("continue-on-error")),
                msg=f"Job '{job_name}' must not set continue-on-error: true",
            )
            for idx, step in enumerate(job_cfg.get("steps") or []):
                if not isinstance(step, dict):
                    continue
                self.assertFalse(
                    _is_continue_on_error_true(step.get("continue-on-error")),
                    msg=f"Job '{job_name}' step #{idx} must not set continue-on-error: true",
                )


class TestReleaseWorkflow(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.workflow, cls.raw = _load_workflow(RELEASE_WORKFLOW_PATH)
        cls.jobs: dict[str, dict[str, Any]] = cls.workflow["jobs"]

    def test_top_level_permissions_include_contents_and_packages_read(self) -> None:
        permissions = self.workflow.get("permissions")
        self.assertIsInstance(
            permissions,
            dict,
            msg="release.yml must define top-level permissions mapping",
        )
        self.assertEqual(permissions.get("contents"), "read")
        self.assertEqual(permissions.get("packages"), "read")

    def test_build_armel_pulls_prebuilt_toolchain_without_docker_buildx(self) -> None:
        self.assertIn("build-armel", self.jobs)
        steps = self.jobs["build-armel"].get("steps") or []

        uses_list = [
            str(step.get("uses", ""))
            for step in steps
            if isinstance(step, dict) and step.get("uses")
        ]
        for forbidden_action in (
            "docker/build-push-action",
            "docker/setup-buildx-action",
        ):
            with self.subTest(forbidden_action=forbidden_action):
                self.assertFalse(
                    any(u.startswith(forbidden_action) for u in uses_list),
                    msg=f"build-armel must not use {forbidden_action}",
                )

        pulls_toolchain = any(
            isinstance(step, dict)
            and f"docker pull {EXPECTED_ARMEL_TOOLCHAIN_IMAGE}"
            in str(step.get("run", ""))
            for step in steps
        )
        self.assertTrue(
            pulls_toolchain,
            msg=f"build-armel must pull {EXPECTED_ARMEL_TOOLCHAIN_IMAGE}",
        )

    def test_build_linux_and_clang_tidy_use_ci_host_container_and_no_apt_get(self) -> None:
        for job_name in ("build-linux", "clang-tidy"):
            with self.subTest(job=job_name):
                self.assertIn(job_name, self.jobs)
                job_cfg = self.jobs[job_name]
                self.assertEqual(
                    _get_container_image(job_cfg),
                    EXPECTED_CI_HOST_IMAGE,
                )
                for idx, step in enumerate(job_cfg.get("steps") or []):
                    if not isinstance(step, dict):
                        continue
                    self.assertNotIn(
                        "apt-get",
                        str(step.get("run", "")),
                        msg=f"Job '{job_name}' step #{idx} must not invoke apt-get",
                    )

    def test_ccache_v1_2_settings_and_build_step_compression(self) -> None:
        unpinned_v1 = re.findall(
            r"hendrikmuhs/ccache-action@v1(?!\.2\b)[^\s]*", self.raw
        )
        self.assertEqual(
            unpinned_v1,
            [],
            msg=f"Found legacy ccache-action@v1 reference(s): {unpinned_v1}",
        )

        ccache_step_count = 0
        build_step_count = 0
        for job_name, job_cfg in self.jobs.items():
            for idx, step in enumerate(job_cfg.get("steps") or []):
                if not isinstance(step, dict):
                    continue
                uses = str(step.get("uses", ""))
                if uses.startswith("hendrikmuhs/ccache-action@"):
                    ccache_step_count += 1
                    with self.subTest(job=job_name, ccache_step=idx):
                        self.assertEqual(uses, EXPECTED_CCACHE_ACTION)
                        step_with = step.get("with") or {}
                        self.assertEqual(
                            str(step_with.get("max-size", "")).strip(),
                            "2G",
                        )
                        self.assertTrue(
                            bool(str(step_with.get("restore-keys", "")).strip()),
                            msg=f"{job_name} ccache step #{idx} missing restore-keys",
                        )

                if "cmake --build" in str(step.get("run", "")):
                    build_step_count += 1
                    with self.subTest(job=job_name, build_step=idx):
                        self.assertTrue(
                            _step_has_ccache_compress_enabled(step),
                            msg=f"{job_name} build step #{idx} must set CCACHE_COMPRESS=1",
                        )

        self.assertGreaterEqual(ccache_step_count, 4)
        self.assertGreaterEqual(build_step_count, 3)

    def test_zero_continue_on_error_true(self) -> None:
        for job_name, job_cfg in self.jobs.items():
            self.assertFalse(
                _is_continue_on_error_true(job_cfg.get("continue-on-error")),
                msg=f"Job '{job_name}' must not set continue-on-error: true",
            )
            for idx, step in enumerate(job_cfg.get("steps") or []):
                if not isinstance(step, dict):
                    continue
                self.assertFalse(
                    _is_continue_on_error_true(step.get("continue-on-error")),
                    msg=f"Job '{job_name}' step #{idx} must not set continue-on-error: true",
                )


class TestFallbackWorkflowParser(unittest.TestCase):
    def test_fallback_parser_extracts_key_invariants(self) -> None:
        nightly = _parse_workflow_fallback(
            NIGHTLY_WORKFLOW_PATH.read_text(encoding="utf-8")
        )
        self.assertIs(nightly["concurrency"].get("cancel-in-progress"), True)
        self.assertEqual(list(nightly["jobs"].keys()), ["hardening-sweep"])
        self.assertEqual(
            _get_container_image(nightly["jobs"]["hardening-sweep"]),
            EXPECTED_CI_HOST_IMAGE,
        )

        release = _parse_workflow_fallback(
            RELEASE_WORKFLOW_PATH.read_text(encoding="utf-8")
        )
        self.assertEqual(release["permissions"].get("contents"), "read")
        self.assertEqual(release["permissions"].get("packages"), "read")
        self.assertEqual(
            _get_container_image(release["jobs"]["build-linux"]),
            EXPECTED_CI_HOST_IMAGE,
        )
        self.assertEqual(
            _get_container_image(release["jobs"]["clang-tidy"]),
            EXPECTED_CI_HOST_IMAGE,
        )


if __name__ == "__main__":
    unittest.main()
