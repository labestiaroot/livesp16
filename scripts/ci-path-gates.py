#!/usr/bin/env python3
"""Classify changed files into CI job domain gates with fail-safe defaults."""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys

GATE_KEYS: tuple[str, ...] = (
    "run_cpp",
    "run_bench",
    "run_rt_tsan",
    "run_relsan",
    "run_armel_build",
    "run_armel_qemu",
    "run_sdk",
    "run_clang_tidy",
)

NIGHTLY_FASTPATH_REFS: tuple[str, ...] = ("main", "two-layer")

GLOBAL_FAILSAFE_RE = re.compile(
    r"^(CMakeLists\.txt|CMakePresets\.json|toolchain/|third_party/|cmake/"
    r"|\.github/workflows/ci\.yml|scripts/ci-path-gates\.py|scripts/ci-audit\.sh"
    r"|scripts/armel-check\.sh)$"
)
GLOBAL_FAILSAFE_PREFIXES: tuple[str, ...] = (
    "toolchain/",
    "third_party/",
    "cmake/",
)

DOMAIN_REGEXES: dict[str, re.Pattern[str]] = {
    "run_cpp": re.compile(r"^(src/|tests/(?!ci/))"),
    "run_bench": re.compile(
        r"^(src/(engine|dsp|fx|plugin|core|io|audio|services)/|tests/bench/)"
    ),
    "run_rt_tsan": re.compile(
        r"^(src/(engine|dsp|fx|plugin|midi|sync|io|platform|app|audio|base)/"
        r"|tests/(unit/(engine|dsp|fx|plugin|midi|sync|io|platform|app|audio|base|base_os)|chaos)/)"
    ),
    "run_relsan": re.compile(
        r"^(src/(engine|dsp|fx|plugin|core|io|audio|base)/"
        r"|tests/(unit/(audio|base|base_os)|chaos|fuzz)/)"
    ),
    "run_armel_build": re.compile(r"^(src/|tests/(?!ci/))"),
    "run_armel_qemu": re.compile(
        r"^(src/(engine|dsp|fx|plugin|core|io|platform|app|audio|base)/"
        r"|tests/(unit/(engine|dsp|fx|plugin|core|io|platform|app|audio|base|base_os)|golden|chaos|fuzz)/)"
    ),
    "run_sdk": re.compile(r"^(sdk/|src/plugin/)"),
    "run_clang_tidy": re.compile(
        r"^(src/.*\.(c|cc|cpp|cxx|h|hh|hpp|hxx)|\.clang-tidy)$"
    ),
}


def _all_true_gates() -> dict[str, bool]:
    return {key: True for key in GATE_KEYS}


def _normalize_path(path: str) -> str:
    norm = path.replace("\\", "/")
    while norm.startswith("./"):
        norm = norm[2:]
    return norm


def classify_changed_files(
    files: list[str], event_name: str, ref_name: str = ""
) -> dict[str, bool]:
    """Return CI gate booleans for changed file paths and GitHub event name."""
    if event_name == "push" and ref_name in NIGHTLY_FASTPATH_REFS:
        return {key: (key == "run_armel_build") for key in GATE_KEYS}
    if event_name != "pull_request":
        return _all_true_gates()

    normalized = [_normalize_path(f) for f in files]
    for path in normalized:
        if GLOBAL_FAILSAFE_RE.match(path) or path.startswith(GLOBAL_FAILSAFE_PREFIXES):
            return _all_true_gates()

    return {
        key: any(DOMAIN_REGEXES[key].search(path) is not None for path in normalized)
        for key in GATE_KEYS
    }


def fetch_pr_files(repo: str, pr_number: str) -> list[str]:
    """Fetch changed PR filenames via GitHub CLI without shell invocation."""
    if not repo or not pr_number:
        raise ValueError("REPO and PR_NUMBER must be set for pull_request event")
    res = subprocess.run(
        [
            "gh",
            "api",
            "--paginate",
            "--slurp",
            f"repos/{repo}/pulls/{pr_number}/files",
        ],
        shell=False,
        check=True,
        capture_output=True,
        text=True,
    )
    payload = json.loads(res.stdout)
    if not isinstance(payload, list):
        raise ValueError(
            f"Expected JSON array from gh api, got {type(payload).__name__}"
        )

    filenames: list[str] = []
    for entry in payload:
        if isinstance(entry, list):
            for item in entry:
                if not isinstance(item, dict) or not isinstance(
                    item.get("filename"), str
                ):
                    raise ValueError(
                        "Unexpected file entry structure in slurped gh api page"
                    )
                filenames.append(item["filename"])
        elif isinstance(entry, dict):
            if not isinstance(entry.get("filename"), str):
                raise ValueError("Unexpected file entry structure in gh api array")
            filenames.append(entry["filename"])
        else:
            raise ValueError(
                f"Unexpected entry type in gh api output: {type(entry).__name__}"
            )
    return filenames


def _write_github_output(output_path: str, gates: dict[str, bool]) -> None:
    if not output_path:
        return
    with open(output_path, "a", encoding="utf-8", newline="\n") as fh:
        for key in GATE_KEYS:
            val = "true" if gates[key] else "false"
            fh.write(f"{key}={val}\n")


def _write_step_summary(
    summary_path: str,
    event_name: str,
    gates: dict[str, bool],
    file_count: int | None,
    failsafe_reason: str | None,
    ref_name: str = "",
) -> None:
    if not summary_path:
        return
    lines = [
        "### CI path gates",
        "",
        f"- Event: `{event_name or '<unset>'}`",
        f"- Ref: `{ref_name or '<unset>'}`",
    ]
    if file_count is not None:
        lines.append(f"- Changed files inspected: `{file_count}`")
    if failsafe_reason:
        lines.append(
            f"- Fail-safe triggered (all gates enabled): `{failsafe_reason}`"
        )
    lines.extend(
        [
            "",
            "| Gate | Enabled |",
            "| :--- | :--- |",
        ]
    )
    for key in GATE_KEYS:
        val = "true" if gates[key] else "false"
        lines.append(f"| `{key}` | `{val}` |")
    lines.append("")
    with open(summary_path, "a", encoding="utf-8", newline="\n") as fh:
        fh.write("\n".join(lines) + "\n")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Compute CI path gates.")
    parser.add_argument(
        "--files",
        nargs="*",
        default=None,
        help="Explicit changed file paths (skips gh api call).",
    )
    parser.add_argument(
        "--event",
        default=None,
        help="Event name override (defaults to EVENT_NAME env var).",
    )
    parser.add_argument(
        "--ref-name",
        default=None,
        help="Git ref name override (defaults to REF_NAME or GITHUB_REF_NAME env var).",
    )
    args = parser.parse_args(argv)

    event_name = (
        args.event if args.event is not None else os.environ.get("EVENT_NAME", "")
    )
    ref_name = (
        args.ref_name
        if args.ref_name is not None
        else os.environ.get("REF_NAME", os.environ.get("GITHUB_REF_NAME", ""))
    ).strip()
    repo = os.environ.get("REPO", "").strip()
    pr_number = os.environ.get("PR_NUMBER", "").strip()
    output_path = os.environ.get("GITHUB_OUTPUT", "")
    summary_path = os.environ.get("GITHUB_STEP_SUMMARY", "")

    failsafe_reason: str | None = None
    file_count: int | None = None

    try:
        if args.files is not None:
            files = list(args.files)
        elif event_name == "pull_request":
            files = fetch_pr_files(repo, pr_number)
        else:
            files = []
        file_count = len(files)
        gates = classify_changed_files(files, event_name, ref_name)
    except Exception as exc:
        failsafe_reason = f"{type(exc).__name__}: {exc}"
        print(f"ci-path-gates fail-safe: {failsafe_reason}", file=sys.stderr)
        gates = _all_true_gates()

    _write_github_output(output_path, gates)
    _write_step_summary(
        summary_path, event_name, gates, file_count, failsafe_reason, ref_name
    )

    summary_kv = " ".join(
        f"{key}={'true' if gates[key] else 'false'}" for key in GATE_KEYS
    )
    print(
        f"ci-path-gates: event={event_name or '<unset>'} "
        f"ref={ref_name or '<unset>'} {summary_kv}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
