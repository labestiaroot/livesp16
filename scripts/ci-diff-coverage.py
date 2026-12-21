#!/usr/bin/env python3
"""Compute PR diff line coverage from git diff and llvm-cov export JSON."""

from __future__ import annotations

import argparse
import json
import math
import pathlib
import posixpath
import re
import subprocess
import sys
from typing import Iterable

HUNK_RE = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@")


def repo_root() -> pathlib.Path:
    res = subprocess.run(
        ["git", "rev-parse", "--show-toplevel"],
        capture_output=True,
        text=True,
        check=False,
    )
    if res.returncode == 0 and res.stdout.strip():
        return pathlib.Path(res.stdout.strip()).resolve()
    return pathlib.Path.cwd().resolve()


def _unquote_git_path(raw: str) -> str:
    if len(raw) >= 2 and raw.startswith('"') and raw.endswith('"'):
        inner = raw[1:-1]
        buf = bytearray()
        i = 0
        n = len(inner)
        escapes = {
            "a": 7, "b": 8, "f": 12, "n": 10, "r": 13, "t": 9, "v": 11,
            "\\": ord("\\"), '"': ord('"'),
        }
        while i < n:
            ch = inner[i]
            if ch == "\\" and i + 1 < n:
                nxt = inner[i + 1]
                if nxt in escapes:
                    buf.append(escapes[nxt])
                    i += 2
                    continue
                if "0" <= nxt <= "7":
                    oct_m = re.match(r"[0-7]{1,3}", inner[i + 1 : i + 4])
                    if oct_m:
                        buf.append(int(oct_m.group(0), 8) & 0xFF)
                        i += 1 + len(oct_m.group(0))
                        continue
            buf.extend(ch.encode("utf-8"))
            i += 1
        return buf.decode("utf-8", errors="replace")
    return raw


def parse_diff_changed_lines(base_ref: str, root: pathlib.Path) -> dict[str, set[int]]:
    cmd = ["git", "diff", "--unified=0", f"{base_ref}...HEAD", "--", "src/"]
    res = subprocess.run(cmd, cwd=root, capture_output=True, text=True, check=False)
    if res.returncode != 0:
        raise RuntimeError(f"git diff failed ({res.returncode}): {res.stderr.strip()}")

    changed: dict[str, set[int]] = {}
    current_file: str | None = None

    for line in res.stdout.splitlines():
        if line.startswith("+++ "):
            target = _unquote_git_path(line[4:].strip())
            if target == "/dev/null":
                current_file = None
            else:
                if target.startswith("b/"):
                    target = target[2:]
                current_file = target.replace("\\", "/")
            continue
        if current_file is None:
            continue
        match = HUNK_RE.match(line)
        if not match:
            continue
        start = int(match.group(1))
        count = int(match.group(2)) if match.group(2) is not None else 1
        if count <= 0:
            continue
        lines_set = changed.setdefault(current_file, set())
        lines_set.update(range(start, start + count))

    return {k: v for k, v in changed.items() if v}


def _is_code_line(file_lines_cache: dict[str, list[str]], root: pathlib.Path, rel_path: str, lineno: int) -> bool:
    lines = file_lines_cache.get(rel_path)
    if lines is None:
        disk_path = root / rel_path
        if disk_path.is_file():
            lines = disk_path.read_text(encoding="utf-8", errors="replace").splitlines()
        else:
            lines = []
        file_lines_cache[rel_path] = lines
    if lineno < 1 or lineno > len(lines):
        return True
    stripped = lines[lineno - 1].strip()
    if not stripped:
        return False
    if stripped.startswith("//") or stripped.startswith("/*") or stripped.startswith("*/") or stripped == "*":
        return False
    return True


def _normalize_cov_path(raw: str, root_posix: str) -> str:
    norm = posixpath.normpath(raw.replace("\\", "/"))
    prefix = root_posix.rstrip("/") + "/"
    if norm.startswith(prefix):
        return norm[len(prefix):]
    idx = norm.rfind("/src/")
    if idx != -1:
        return norm[idx + 1:]
    while norm.startswith("./"):
        norm = norm[2:]
    return norm


def evaluate_segments_for_lines(
    segments: Iterable[list],
    target_lines: set[int],
    file_lines_cache: dict[str, list[str]],
    root: pathlib.Path,
    rel_path: str,
) -> tuple[set[int], set[int]]:
    parsed = []
    for seg in segments:
        if len(seg) < 5:
            continue
        s_line = int(seg[0])
        s_col = int(seg[1])
        s_count = int(seg[2])
        has_count = bool(seg[3])
        is_gap = bool(seg[5]) if len(seg) > 5 else False
        parsed.append((s_line, s_col, s_count, has_count, is_gap))
    parsed.sort(key=lambda item: (item[0], item[1]))

    executable: set[int] = set()
    covered: set[int] = set()

    idx = 0
    n_segs = len(parsed)
    active: tuple[int, int, int, bool, bool] | None = None

    for lineno in sorted(target_lines):
        while idx < n_segs and (parsed[idx][0] < lineno or (parsed[idx][0] == lineno and parsed[idx][1] == 1)):
            active = parsed[idx]
            idx += 1

        line_segs = []
        scan = idx
        while scan < n_segs and parsed[scan][0] == lineno:
            line_segs.append(parsed[scan])
            scan += 1

        entered_exec = active is not None and active[3] and not active[4]
        non_gap_line_segs = [s for s in line_segs if s[3] and not s[4]]

        if non_gap_line_segs:
            executable.add(lineno)
            if any(s[2] > 0 for s in non_gap_line_segs):
                covered.add(lineno)
        elif entered_exec and _is_code_line(file_lines_cache, root, rel_path, lineno):
            executable.add(lineno)
            if active is not None and active[2] > 0:
                covered.add(lineno)

        if line_segs:
            active = line_segs[-1]
            idx = scan

    return executable, covered


def load_cov_map(
    cov_json_path: pathlib.Path,
    changed_lines: dict[str, set[int]],
    root: pathlib.Path,
) -> dict[str, tuple[set[int], set[int]]]:
    payload = json.loads(cov_json_path.read_text(encoding="utf-8"))
    root_posix = root.as_posix()
    file_lines_cache: dict[str, list[str]] = {}
    results: dict[str, tuple[set[int], set[int]]] = {
        rel: (set(), set()) for rel in changed_lines
    }

    for entry in payload.get("data", []):
        for file_rec in entry.get("files", []):
            rel = _normalize_cov_path(str(file_rec.get("filename", "")), root_posix)
            if rel not in changed_lines:
                continue
            exec_lines, cov_lines = evaluate_segments_for_lines(
                file_rec.get("segments", []),
                changed_lines[rel],
                file_lines_cache,
                root,
                rel,
            )
            prev_exec, prev_cov = results[rel]
            prev_exec.update(exec_lines)
            prev_cov.update(cov_lines)

    return results


def write_summary(summary_path: pathlib.Path | None, text: str) -> None:
    print(text, end="" if text.endswith("\n") else "\n")
    if summary_path is not None:
        summary_path.parent.mkdir(parents=True, exist_ok=True)
        with summary_path.open("a", encoding="utf-8") as fh:
            fh.write(text)
            if not text.endswith("\n"):
                fh.write("\n")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Compute PR diff line coverage using git diff and llvm-cov export JSON."
    )
    parser.add_argument("--base", default="origin/two-layer", help="Base git ref for diff (default: origin/two-layer)")
    parser.add_argument("--cov-json", type=pathlib.Path, default=None, help="Path to llvm-cov export --format=text JSON")
    parser.add_argument("--summary", type=pathlib.Path, default=None, help="Optional Markdown summary file (append)")
    parser.add_argument("--fail-under", type=float, default=0.0, help="Minimum required diff coverage %% (default: 0.0 = informative)")
    args = parser.parse_args(argv)
    if not math.isfinite(args.fail_under) or not (0.0 <= args.fail_under <= 100.0):
        parser.error("--fail-under must be a finite number between 0.0 and 100.0")

    root = repo_root()
    changed_lines = parse_diff_changed_lines(args.base, root)

    if not changed_lines:
        md = "### PR Diff Coverage (`llvm-cov`)\n\nNo `src/` lines changed in diff (skipped).\n\n"
        write_summary(args.summary, md)
        return 0

    if args.cov_json is None:
        rows = [
            f"| `{rel}` | n/a | n/a | {len(lines)} | n/a |"
            for rel, lines in sorted(changed_lines.items())
        ]
        md = "\n".join([
            "### PR Diff Coverage (`llvm-cov`)",
            "",
            "Coverage JSON not provided (`--cov-json` omitted).",
            "",
            "| File | Covered | Executable Changed | Diff Lines | Coverage |",
            "| :--- | ---: | ---: | ---: | ---: |",
            *rows,
            "",
        ])
        write_summary(args.summary, md)
        if args.fail_under > 0.0:
            print(
                "diff-coverage FAIL: --cov-json is required when --fail-under > 0",
                file=sys.stderr,
            )
            return 1
        return 0

    if not args.cov_json.is_file():
        print(f"diff-coverage FAIL: coverage JSON not found: {args.cov_json}", file=sys.stderr)
        return 1

    cov_map = load_cov_map(args.cov_json, changed_lines, root)

    total_cov = 0
    total_exec = 0
    total_diff = 0
    rows = []

    for rel in sorted(changed_lines):
        diff_cnt = len(changed_lines[rel])
        exec_set, cov_set = cov_map[rel]
        exec_cnt = len(exec_set)
        cov_cnt = len(cov_set)
        total_diff += diff_cnt
        total_exec += exec_cnt
        total_cov += cov_cnt
        pct_str = f"{(cov_cnt / exec_cnt * 100.0):.1f}%" if exec_cnt > 0 else "N/A"
        rows.append(f"| `{rel}` | {cov_cnt} | {exec_cnt} | {diff_cnt} | {pct_str} |")

    if total_exec > 0:
        total_pct = total_cov / total_exec * 100.0
        total_pct_str = f"{total_pct:.1f}%"
    else:
        total_pct = 100.0
        total_pct_str = "N/A (0 executable lines)"

    rows.append(f"| **Total** | **{total_cov}** | **{total_exec}** | **{total_diff}** | **{total_pct_str}** |")

    md = "\n".join([
        "### PR Diff Coverage (`llvm-cov`)",
        "",
        "| File | Covered | Executable Changed | Diff Lines | Coverage |",
        "| :--- | ---: | ---: | ---: | ---: |",
        *rows,
        "",
    ])
    write_summary(args.summary, md)

    if args.fail_under > 0.0:
        if total_exec > 0 and total_pct < args.fail_under:
            print(
                f"diff-coverage FAIL: {total_pct:.1f}% < --fail-under {args.fail_under:.1f}%",
                file=sys.stderr,
            )
            return 1
        if total_exec == 0:
            code_cache: dict[str, list[str]] = {}
            has_code_changes = any(
                _is_code_line(code_cache, root, rel, ln)
                for rel, lns in changed_lines.items()
                for ln in lns
            )
            if has_code_changes:
                print(
                    "diff-coverage FAIL: 0 executable lines matched in coverage JSON for changed code lines",
                    file=sys.stderr,
                )
                return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
